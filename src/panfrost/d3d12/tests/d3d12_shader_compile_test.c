/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-DXIL-LOWER、D12-DXIL-HOOK
 *
 * 绑定布局与编译接入的 PC 单测（meson test，只 x64 host）：在假 kmod 设备上建
 * 内部逻辑设备，建四套描述符集布局，把语料经翻译入口译成 SPIR-V，再经
 * panvk_d3d12_internal_shader_compile 交给 PanVK 编译。
 *
 * 覆盖：
 *   1. 四套描述符集布局能建、能拆、能重建：第 0 套是 1,000,000 个可变类型的
 *      CBV/SRV/UAV 槽（UBO、SSBO、两种 texel 缓冲、两种图像），第 1 套是 4080
 *      个采样器，第 2 套是 1 个 SSBO，第 3 套是静态采样器集合（2032 个绑定、
 *      每个绑定 1 个采样器）。1,000,000 这一套由 PanVK 的
 *      GetDescriptorSetLayoutSupport 在编译之前核对，建布局成功即表示它被接受。
 *      第 3 套另读布局结构核对：绑定 i 的描述符下标是 i，即集合内存的
 *      i × 32 字节（PanVK 的一个描述符 32 字节）。
 *   2. 两个空程序（cs_empty 与 DXIL 入口函数名为 cs 的 cs_entry_cs）不带根签名
 *      编译成功，二进制 0 字节、工作组 1×1×1；后者交给编译入口的是 SPIR-V 的
 *      入口名 main。mesa 的 Valhall 打包器有意让空程序保持零字节
 *      （bifrost/valhall/va_pack.c 的 bi_pack_valhall：空程序可以整个省掉，填成
 *      一条全零的指令反而会触发编码错误），PanVK 也不上传空的代码块。
 *   3. 带资源的语料各配一个覆盖它的根签名，在假 kmod 设备上编成非空的 Mali
 *      二进制（`binary_size > 0`），工作组按语料表：根 UAV、根 CBV、根常量、
 *      表里的结构化 SRV、原始 UAV、类型化 UAV、带计数器的结构化 UAV、space1
 *      的无界数组，以及波操作（cs_wave，8×8×1）与 64 位整数（cs_int64，
 *      1×1×1）；带静态采样器的 cs_static_sample（纹理经描述符表进第 0 套，静态
 *      采样器进第 3 套的绑定 0）。根签名用 C 结构建
 *      （`d3d12_root_signature_create`），推常量字节数
 *      按它的布局交给编译入口。资源到绑定的映射规则见 `d3d12_dxil_bindings.h`，
 *      拒绝的用例在翻译单测里。
 *   3c. 着色器模型 6.x 的语料（sm6_wave_match、sm6_wave_multiprefix、sm6_fp16、
 *      sm6_dot4add、sm6_int64_atomic、sm6_wavesize16）按内部设备启用的着色器能力
 *      翻译，六份都经 PanVK 编成非空的 Mali 二进制；sm6_wavesize32 被翻译入口按
 *      波大小要求拒绝（GPU 的固定子组宽是 16），没有码流交给编译入口。
 *      sm6_wave_ops32、sm6_wave_ops16、sm6_wave_ops64、sm6_quad_ops 与
 *      sm6_quad_ops64 是波操作与四元组操作的全集（32 位、16 位、64 位元素类型），
 *      五份同样编成非空的 Mali 二进制；能力检查按模块声明的 GroupNonUniform
 *      各项能力与 Float16、Int16、Int64 判定，五份都不缺项。
 *      高级纹理操作的六个变体（16 位与 64 位元素的原始 gather、立方体与二维数组
 *      的 SampleCmpLevel、三维纹理 Load 与二维数组 SampleLevel 的可编程偏移、有符
 *      号整数纹理的采样）同样按内部设备启用的能力翻译并编成非空的 Mali 二进制。
 *   3d. 动态资源的四份语料（sm66_heap_srv_uav、sm66_heap_cbv_typed、
 *      sm66_heap_sampler、sm66_heap_counter）：根签名只带两个直接索引标志，
 *      资源取自堆本身，四份都经 PanVK 编成非空的 Mali 二进制；资源变量落在
 *      第 0、1、2 套。
 *   3e. 着色器模型 6.9 的三份语料（sm69_isspecial_f16、sm69_vec4_native、
 *   3e. 着色器模型 6.9 的三份语料（sm69_isspecial_f16、sm69_vec4_native、
 *      sm69_long_vector8）：按内部设备启用的着色器能力翻译，三份都经 PanVK 编成
 *      非空的 Mali 二进制，工作组 16×1×1；第三份译出的 SPIR-V 声明能力 5425
 *      （LongVectorEXT），内部设备随 VK_EXT_shader_long_vector 启用 longVector，
 *      同一份编码两次都编出。另建一台不启用长向量的内部设备（物理设备的扩展与
 *      特性报告暂时改为不报告）：着色器能力为假与 4，同一份码流在译成 NIR 之前
 *      被拒绝，返回 VK_ERROR_FEATURE_NOT_PRESENT、不交出对象，两次都拒绝、原因
 *      行只写第一次。
 *   3e2. 类型化资源上 64 位原子的五份语料（sm66_typed_i64_tex2d、_tex2darray、
 *      _tex3d、_buf 与 _cmpxchg，资源格式 R32G32_UINT）：译出的 SPIR-V 声明
 *      Int64ImageEXT、图像格式是 R64ui，经 PanVK 编成非空的 Mali 二进制；内部
 *      逻辑设备的 shaderImageInt64Atomics 临时置假时，同一码流按能力核对被拒绝。
 *   3f. 运行时现编的 GEMM（d3d12_test_gemm.h：自写 HLSL 经本机 fxc 编成 cs_5_0
 *      的 DXBC，再经本机 dxilconv 转成 cs_6_0 的 DXIL，含 udiv；本机缺这两个 DLL
 *      时只写一行 SKIP，不计失败）：DXIL 经计算入口、DXBC 的令牌流经 DXBC 入口
 *      各译一次，在与开发板上 DirectML 的 GEMM 同形的根签名（u0 起 4 个 UAV 的表
 *      加 b0 的 60 个根常量）下经 PanVK 编成非空的 Mali 二进制，工作组 16×8×1，
 *      共享内存不少于 4096 字节。
 *   4. 参数不合法（空设备、空输出、空指针、非计算阶段、坏的 SPIR-V 头、空的或
 *      缺一套的布局）在进编译器之前被拒绝，返回 VK_ERROR_INITIALIZATION_FAILED，
 *      对象没有交出去。
 *   5. 拆掉布局、着色器、逻辑设备、物理设备与实例之后，假传输的分配数与销毁数
 *      相等：编译期间上传的代码块与描述符 BO 等经 destroy_allocation2 收回，
 *      没有泄漏。
 *   6. 开发板的建管线状态路径（pfnCreatePipelineState；开发板实测：运行时建设备时
 *      在建成计算着色器之后调用它，入口名 cs 交给编译入口后探针以 0x80000003
 *      退出）：设备对象就地构造，四套绑定布局经真的后端表入口建出，cs_empty
 *      （888 字节，DXIL 入口名 main）与 cs_entry_cs（884 字节，DXIL 入口名 cs，
 *      管线状态交给编译入口的是 SPIR-V 的 main）各建成一次，摘要为工作组
 *      1×1×1、二进制 0 字节；拆着色器与拆管线状态按开发板实测的次序。
 *   7. 经后端表的编译入口注入一个码流里没有的入口名 nope：返回 E_FAIL、不交出
 *      对象、进程不中断，同一码流用 main 仍能编出。cs_entry_cs 译出的码流交入
 *      DXIL 一侧的入口名 cs 同样返回 E_FAIL（SPIR-V 里只有 main），用 main 编出。名字原样交给
 *      vk_spirv_to_nir；它的 vtn_fail 在调试版会先把进程停在断点上（开发板实测
 *      0x80000003），PanVK 一侧的编译入口设了 skip_os_break_in_debug_build，
 *      因此返回空而不中断。
 *   8. 直接把 nope 传入 PanVK 一侧的编译入口：返回 VK_ERROR_UNKNOWN、不交出
 *      对象，进程继续，同一码流用 main 仍能编出。
 *   9. 图形编译入口收到换算不出的拓扑类型（补片 4、表外 99）与采样数（3）：
 *      后端写出 D3D12 的原值，PanVK 一侧按非法值拒绝，返回 E_FAIL、不交出对象。
 *  10. 码流声明的 SPIR-V 能力按内部逻辑设备的启用状态判定：描述符、地址、
 *      内存模型与既有能力放行，未启用及物理设备也不报告的能力拒绝；
 *      FragmentFullyCoveredEXT 另覆盖完整编译入口。
 *  11. 序列化往返（模块文档 docs/d3d12/cache/shader-cache/）：cs_empty 编出的着色器
 *      经 PanVK 一侧的序列化入口写出运行时的字节（头 80 字节加阶段号、编译环境
 *      与各变体），读回的对象再序列化一次，字节与第一次相同；末尾截掉 1 字节与
 *      长度 0 的输入按运行时的头核对失败，不交出对象、不崩溃。
 *  12. 反汇编参数（模块文档 docs/d3d12/integration/capture-replay/）：同一条计算
 *      语料（cs_wave，根 UAV u0，二进制非空）分别以 capture_ir 为假与为真编译，用
 *      记录型的 struct panvk_d3d12_comment_sink 调
 *      panvk_d3d12_internal_pipeline_describe：前者 assembly 回调收到 NULL，后者
 *      收到非空文本；两次都有一行段头与统计。
 *
 * 不支持的分支（GetDescriptorSetLayoutSupport 回 false）没有注入手段：核对在
 * 真的 PanVK 逻辑设备上按固定的四套取值进行，本测试改不了 PanVK 的回答，也不
 * 能另造一个不支持可变类型描述符的设备。那一分支只在开发板或别的 GPU 上出现，
 * 日志写出套号、类型与个数。
 *
 * 翻译入口的日志走丢弃钩子，不写真实日志文件。末行 RESULT PASS，退出码非 0
 * 表示失败。
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_root_signature.h"
#include "d3d12_shader.h"
#include "d3d12_shader_backend.h"
#include "d3d12_shader_dxbc.h"
#include "d3d12_shader_dxil.h"
#include "d3d12_test_gemm.h"

#include "compiler/nir/nir.h"
#include "compiler/spirv/spirv.h"
#include "util/format/u_format.h"

#include <stdint.h>

/* 序列化往返的用例把序列化字节装在 blob 里（PanVK 一侧的入口写这个缓冲）。 */
#include "util/blob.h"
#include "util/ralloc.h"

#include "d3d12_fake_kmod.h"

#include "panvk_d3d12.h"

/* 第 3 套布局的绑定与描述符下标核对读 PanVK 的布局结构；该头不定义 PAN_ARCH
 * 即报错，本测试与 panvk_d3d12_gfx_shader.c 同取 10（meson.build）。读的字段
 * （binding_count、desc_count、bindings[].desc_idx）不含按架构展开的成员。 */
#include "panvk_descriptor_set_layout.h"
#include "panvk_device.h"
#include "panvk_physical_device.h"
#include "pan_model.h"

static int failures;

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 状态里有 1 MiB 的假映射区，放静态区不放栈上。 */
static struct d3d12_fake_kmod fk;

/* 根签名的私有内存与句柄：一次只建一个，编译完立即拆。 */
#define RSIG_PRIV_BYTES 8192

static union {
   unsigned char bytes[RSIG_PRIV_BYTES];
   void *p;
   long long ll;
   double d;
} rsig_priv;

/* 根签名带静态采样器时建立要用设备编码并经后端表建集合：用假运行时的设备
 * （d3d12_fake_rt_test_device，装好的假后端表；与 PanVK 一侧的内部设备互不相
 * 干），可写映射在 main 里打开。 */
static D3D12DDI_HDEVICE
rsig_device(void)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = d3d12_fake_rt_test_device();
   return hDevice;
}

static D3D12DDI_HROOTSIGNATURE
rsig_handle(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature;

   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = rsig_priv.bytes;
   return hRootSignature;
}

static const struct d3d12_root_signature *
rsig_create_flags(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count,
                  const D3D12DDI_STATIC_SAMPLER_0100 *static_samplers,
                  UINT static_count, D3D12DDI_ROOT_SIGNATURE_FLAGS flags);

static const struct d3d12_root_signature *
rsig_create(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count,
            const D3D12DDI_STATIC_SAMPLER_0100 *static_samplers,
            UINT static_count)
{
   return rsig_create_flags(params, count, static_samplers, static_count,
                            D3D12DDI_ROOT_SIGNATURE_FLAG_NONE);
}

static const struct d3d12_root_signature *
rsig_create_flags(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count,
                  const D3D12DDI_STATIC_SAMPLER_0100 *static_samplers,
                  UINT static_count, D3D12DDI_ROOT_SIGNATURE_FLAGS flags)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = count;
   rs.pRootParameters = params;
   rs.NumStaticSamplers = static_count;
   rs.pStaticSamplers = static_samplers;
   rs.Flags = flags;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   memset(rsig_priv.bytes, 0x5a, sizeof(rsig_priv.bytes));
   if (d3d12_root_signature_create(rsig_device(), &args, rsig_handle()) != S_OK)
      return NULL;
   return (const struct d3d12_root_signature *)rsig_priv.bytes;
}

static void
rsig_destroy(void)
{
   d3d12_root_signature_destroy(rsig_device(), rsig_handle());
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

/* 开发板实测的一份 ShaderCodeHash（与翻译单测同一份），配 cs_empty 用。 */
static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

/* cs_wave 等语料没有开发板实测哈希。运行时总会交来 16 字节
 * 哈希（为空时程序头一读就被拒绝），这里用全 0，只求与运行时的调用形状相同。 */
static const unsigned char zero_hash[D3D12_DXIL_SHADER_HASH_BYTES] = { 0 };

static void
log_discard(const char *line, void *user)
{
   (void)line;
   (void)user;
}

/* ---- 开发板的建管线状态路径：真的 PanVK 编译接入 --------------------------
 *
 * 开发板实测：运行时建设备时调用 pfnCreatePipelineState，路径是从着色器对象取
 * 代码 → 翻译 → 设备后端表的 shader_compile（真的 PanVK 编译接入）→ 编译结果
 * 进入管线状态；入口名 cs 传入编译入口后，探针以 0x80000003 退出。这里的设备
 * 对象就地构造（仅编译接入用到的字段有取值），四套绑定布局经真的后端表入口
 * （d3d12_device_panvk.c 的 d3d12_device_backend_panvk）建出与收回，kmod 设备
 * 采用公共的假 kmod 设备。用例：
 *   - 语料的 cs_empty（888 字节，入口名 main）经 pfnCreatePipelineState 建成；
 *   - 向编译入口注入一个码流里没有的入口名，断言写原因、返回错误、进程不中断。
 */

/* 真的后端表（d3d12_device_panvk.c 定义，d3d12_device.c 以同一写法引用）。 */
extern const struct d3d12_device_backend d3d12_device_backend_panvk;

/* 就地构造的设备对象与三份私有内存。逻辑设备由 main 建好后放进 pso_ldev。 */
static struct d3d12_device pso_dev;
static struct panvk_device *pso_ldev;
static _Alignas(8) unsigned char pso_rs_mem[4096];
static _Alignas(8) unsigned char pso_shader_mem[4096];
static _Alignas(8) unsigned char pso_pso_mem[256];

/* 核心层回调的错误记录：建成路径上不该发生。 */
static int pso_error_count;

static VOID APIENTRY CALLBACK
pso_set_error_cb(D3D10DDI_HRTDEVICE hRTDevice, HRESULT hr)
{
   (void)hRTDevice;
   (void)hr;
   pso_error_count++;
}

/* 日志收集：建成行与拒绝的原文在这里断言。 */
static char pso_log[16 * 1024];
static size_t pso_log_len;

static void
pso_sink(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (pso_log_len + n + 1 <= sizeof(pso_log)) {
      memcpy(pso_log + pso_log_len, line, n + 1);
      pso_log_len += n;
   }
}

static void
pso_log_begin(void)
{
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(pso_sink, NULL);
   pso_log[0] = '\0';
   pso_log_len = 0;
}

static void
pso_log_end(void)
{
   d3d12_log_set_sink(log_discard, NULL);
}

static int
pso_log_contains(const char *sub)
{
   return strstr(pso_log, sub) != NULL;
}

/* 设备对象与四套绑定布局（真的第五步入口建出、真的收回）。 */
static bool
pso_device_build(void)
{
   D3D12DDI_HRTDEVICE hrt;

   memset(&pso_dev, 0, sizeof(pso_dev));
   memset(&hrt, 0, sizeof(hrt));
   hrt.handle = (void *)0x11223344;
   pso_dev.hRTDevice = hrt;
   pso_dev.um_callbacks.pfnSetErrorCb = pso_set_error_cb;
   pso_dev.backend = &d3d12_device_backend_panvk;
   pso_dev.logical_device = pso_ldev;
   return d3d12_device_backend_panvk.binding_layouts_create(&pso_dev) == S_OK;
}

static void
pso_device_teardown(void)
{
   struct d3d12_device_live_counts live;

   d3d12_device_live_objects(&pso_dev, &live);
   CHECK(live.pipeline_states == 0, "no pipeline state left on the device");
   CHECK(live.shaders == 0, "no shader object left on the device");
   d3d12_device_backend_panvk.binding_layouts_destroy(&pso_dev);
}

static D3D12DDI_HDEVICE
pso_device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &pso_dev;
   return h;
}

static void
pso_case_begin(void)
{
   pso_error_count = 0;
   memset(pso_rs_mem, 0xcd, sizeof(pso_rs_mem));
   memset(pso_shader_mem, 0xcd, sizeof(pso_shader_mem));
   memset(pso_pso_mem, 0xcd, sizeof(pso_pso_mem));
   pso_log_begin();
}

/* 开发板实测的空根签名：Version=1_2 (0x3)、NumParameters=0、
 * NumStaticSamplers=0、Flags=0x00000000、NodeMask=1。建在 pso_rs_mem 上。 */
static D3D12DDI_HROOTSIGNATURE
pso_create_root_signature(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 desc;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   D3D12DDI_HROOTSIGNATURE h;
   SIZE_T size;

   memset(&desc, 0, sizeof(desc));
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &desc;
   args.NodeMask = 1;
   size = d3d12_root_signature_calc_private_size(pso_device_handle(), &args);
   CHECK(size > 0 && size <= sizeof(pso_rs_mem),
         "root signature private size is within the test buffer");
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pso_rs_mem;
   if (d3d12_root_signature_create(pso_device_handle(), &args, h) != S_OK) {
      CHECK(false, "root signature created");
      memset(&h, 0, sizeof(h));
      return h;
   }
   CHECK(pso_error_count == 0, "root signature creation reported no error");
   return h;
}

/* 开发板实测的建着色器参数：语料的码流（空程序 cs_empty 或 cs_entry_cs）、实测
 * 哈希、两份 0 项的签名。建在 pso_shader_mem 上。 */
static D3D12DDI_HSHADER
pso_create_shader(D3D12DDI_HROOTSIGNATURE hRootSignature,
                  const struct d3d12_dxil_corpus_entry *cs)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDI_HSHADER h;
   SIZE_T size;

   memset(&sig, 0, sizeof(sig));
   memset(&args, 0, sizeof(args));
   args.hRootSignature = hRootSignature;
   args.pShaderCode = (const UINT *)cs->code;
   args.IOSignatures.Standard = &sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   memcpy(args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   size = d3d12_shader_calc_private_size(pso_device_handle(), &args);
   CHECK(size > 0 && size <= sizeof(pso_shader_mem),
         "shader private size is within the test buffer");
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = pso_shader_mem;
   d3d12_shader_create_compute(pso_device_handle(), &args, h);
   CHECK(pso_error_count == 0, "compute shader creation reported no error");
   return h;
}

/* 开发板实测的建管线状态参数：hComputeShader 非空，其余五个着色器、混合、
 * 光栅化、深度模板、元素布局、网格与放大着色器的句柄为 NULL；SampleMask=
 * 0xffffffff、IBStripCutValue=0、PrimitiveTopologyType=0、NumRenderTargets=0、
 * RTVFormats 全 0、DSVFormat=0、SampleDesc=1/0、NodeMask=0x1、
 * LibraryReference.hLibrary=NULL、PipelineIndex=0、ViewInstanceCount=0、
 * Flags=0x0。 */
static D3D12DDIARG_CREATE_PIPELINE_STATE_0099
pso_board_args(D3D12DDI_HSHADER hShader, D3D12DDI_HROOTSIGNATURE hRootSignature)
{
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;

   memset(&args, 0, sizeof(args));
   args.hComputeShader = hShader;
   args.hRootSignature = hRootSignature;
   args.SampleMask = 0xffffffff;
   args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   args.PrimitiveTopologyType = D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED;
   args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   args.SampleDesc.Count = 1;
   args.NodeMask = 0x1;
   args.ViewInstancingDesc.ViewInstanceCount = 0;
   args.Flags = D3D12DDI_PIPELINE_STATE_FLAG_NONE;
   return args;
}

/* 空程序经 pfnCreatePipelineState 在真的编译接入上建成：编译结果的工作组
 * 1×1×1、空程序的二进制 0 字节；按开发板实测的次序建着色器 → 建管线状态 →
 * 拆着色器 → 拆管线状态。cs_empty 的 DXIL 入口名是 main；cs_entry_cs 的是 cs，
 * 管线状态交给编译入口的是 SPIR-V 的 main，vk_spirv_to_nir 按它找得到入口点
 * 才能建成。bytes 是语料的字节数。 */
static void
case_pso_path_board(enum d3d12_dxil_corpus_id id, unsigned bytes)
{
   const struct d3d12_dxil_corpus_entry *cs = &d3d12_dxil_corpus[id];
   D3D12DDI_HROOTSIGNATURE h_rs;
   D3D12DDI_HSHADER h_shader;
   D3D12DDIARG_CREATE_PIPELINE_STATE_0099 args;
   D3D12DDI_HPIPELINESTATE h_pso;
   D3D12DDI_HRTPIPELINESTATE h_rt_pso;
   struct d3d12_device_live_counts live;
   struct d3d12_pipeline_info info;
   char want[320];
   char what[128];

   printf("-- %s through pfnCreatePipelineState\n", cs->name);
   snprintf(what, sizeof(what), "%s is %u bytes", cs->name, bytes);
   CHECK(cs->size == bytes, what);
   pso_case_begin();
   CHECK(pso_device_build(), "four binding layouts built via the real backend");
   h_rs = pso_create_root_signature();
   h_shader = pso_create_shader(h_rs, cs);
   args = pso_board_args(h_shader, h_rs);
   memset(&h_pso, 0, sizeof(h_pso));
   h_pso.pDrvPrivate = pso_pso_mem;
   memset(&h_rt_pso, 0, sizeof(h_rt_pso));
   h_rt_pso.handle = (void *)0x1234;
   CHECK(d3d12_pipeline_calc_private_size(pso_device_handle(), &args) ==
            d3d12_pipeline_private_size(),
         "pipeline state private size is the object header");

   snprintf(what, sizeof(what),
            "%s built through pfnCreatePipelineState on the real compile hook",
            cs->name);
   CHECK(d3d12_pipeline_create(pso_device_handle(), &args, h_pso, h_rt_pso) ==
            S_OK,
         what);
   CHECK(pso_error_count == 0, "creation reported no error to the core layer");
   d3d12_device_live_objects(&pso_dev, &live);
   CHECK(live.pipeline_states == 1, "one pipeline state is live");
   CHECK(live.shaders == 1, "one shader object is live");

   /* 建成行：哈希是开发板实测的那一份；两份语料都是空函数，二进制 0 字节、
    * 工作组 1×1×1、共享内存 0。 */
   snprintf(want, sizeof(want),
            "pfnCreatePipelineState: pipeline state %p created: CS sm 6.0, "
            "hash 29a4312707fb6d52260225ae95006af0, workgroup 1x1x1, shared 0 "
            "bytes, binary 0 bytes, push 0 dwords, resources srv=0 uav=0 cbv=0 "
            "sampler=0, translate ",
            (void *)pso_pso_mem);
   CHECK(pso_log_contains(want), "created line has the board values");

   CHECK(d3d12_pipeline_get_info((const struct d3d12_pipeline *)pso_pso_mem,
                                 &info),
         "summary readable");
   CHECK(info.program_version == 0x00050060u,
         "program version is cs_6_0");
   CHECK(info.workgroup[0] == 1 && info.workgroup[1] == 1 &&
            info.workgroup[2] == 1,
         "workgroup is 1x1x1");
   CHECK(info.binary_size == 0, "empty program stays a zero-byte binary");
   CHECK(info.shared_size == 0, "no workgroup memory");
   CHECK(info.push_constant_dwords == 0, "no push constants");

   /* 开发板实测的次序：管线状态建成之后立即拆着色器对象，随后拆管线状态。 */
   d3d12_shader_destroy(pso_device_handle(), h_shader);
   d3d12_device_live_objects(&pso_dev, &live);
   CHECK(live.shaders == 0, "shader object destroyed first");
   d3d12_pipeline_destroy(pso_device_handle(), h_pso);
   d3d12_device_live_objects(&pso_dev, &live);
   CHECK(live.pipeline_states == 0, "pipeline state destroyed");
   pso_device_teardown();
   pso_log_end();
}

/* 注入一个码流里没有的入口名：编译入口返回错误、不交出对象、进程不中断；同一
 * 入口用码流里的名字仍能编出。 */
static void
case_pso_path_wrong_entry(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   const struct d3d12_dxil_corpus_entry *cs_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ENTRY_CS];
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   struct d3d12_device_shader_info info;
   void *shader = NULL;
   HRESULT hr;
   const char *reason;

   pso_case_begin();
   CHECK(pso_device_build(), "four binding layouts built via the real backend");

   /* cs_empty 翻译出的 SPIR-V：码流里的入口点是 main（翻译库 emit_entry_point 固定写
    * main），注入的名字是 nope。 */
   reason = d3d12_dxil_program_read(cs->code, cs->size,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &prog);
   CHECK(reason == NULL, "cs_empty program header read");
   reason = d3d12_shader_dxil_translate(&prog, NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.spirv_size >= 20,
         "cs_empty translated to SPIR-V");

   hr = d3d12_device_backend_panvk.shader->shader_compile(
      &pso_dev, out.spirv, out.spirv_size, "nope", 0, &shader, &info);
   /* 名字交到 vk_spirv_to_nir：它找不到入口点即以 vtn_fail 终止解析，调试版
    * 不停在断点上（skip_os_break_in_debug_build），PanVK 一侧回
    * VK_ERROR_UNKNOWN，后端折算成 E_FAIL。原因行由 PanVK 一侧写（mesa 日志），
    * 不进前端的日志钩子。 */
   CHECK(hr == E_FAIL, "wrong entry name returns E_FAIL without a debug break");
   CHECK(shader == NULL, "no shader object is handed out");

   /* 进程没有中断：用码流里的入口名编译仍然成功。 */
   shader = NULL;
   hr = d3d12_device_backend_panvk.shader->shader_compile(
      &pso_dev, out.spirv, out.spirv_size, "main", 0, &shader, &info);
   CHECK(hr == S_OK && shader != NULL,
         "the same code stream compiles with the module's entry point");
   CHECK(info.binary_size == 0, "empty program compiles to zero bytes");
   d3d12_device_backend_panvk.shader->shader_destroy(&pso_dev, shader);
   d3d12_shader_dxil_output_free(&out);

   /* cs_entry_cs：DXIL 一侧的入口名是 cs，翻译库写进码流的仍是 main。把翻译报告
    * 的 DXIL 名字交给编译入口找不到入口点，返回 E_FAIL；用码流里的 main 编出。 */
   memset(&out, 0, sizeof(out));
   reason = d3d12_dxil_program_read(cs_entry->code, cs_entry->size,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &prog);
   CHECK(reason == NULL, "cs_entry_cs program header read");
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate(&prog, NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.spirv_size >= 20,
         "cs_entry_cs translated to SPIR-V");
   CHECK(out.entry_point != NULL && strcmp(out.entry_point, "cs") == 0,
         "the translation reports the DXIL entry name cs");
   if (reason == NULL && out.spirv != NULL) {
      shader = NULL;
      hr = d3d12_device_backend_panvk.shader->shader_compile(
         &pso_dev, out.spirv, out.spirv_size, "cs", 0, &shader, &info);
      CHECK(hr == E_FAIL && shader == NULL,
            "the DXIL entry name cs is not in the SPIR-V module: E_FAIL");
      shader = NULL;
      hr = d3d12_device_backend_panvk.shader->shader_compile(
         &pso_dev, out.spirv, out.spirv_size, "main", 0, &shader, &info);
      CHECK(hr == S_OK && shader != NULL,
            "cs_entry_cs compiles with the SPIR-V entry name main");
      if (shader != NULL)
         d3d12_device_backend_panvk.shader->shader_destroy(&pso_dev, shader);
   }
   d3d12_shader_dxil_output_free(&out);

   pso_device_teardown();
   pso_log_end();
}

/* 图形编译入口收到换算不出的取值：拓扑类型表外（99）换成
 * VK_PRIMITIVE_TOPOLOGY_MAX_ENUM，采样数 3 换成 0，后端写出 D3D12 的原值，PanVK
 * 一侧按非法值拒绝，返回 E_FAIL。拓扑类型补片（4）换成 VK_PRIMITIVE_TOPOLOGY_
 * PATCH_LIST 交给 PanVK：没有外壳与域两段的编译不接受它，同样回 E_FAIL，原因行
 * 由 PanVK 一侧写出（不进前端的日志钩子，log 取 NULL 不核）。PanVK 一侧在解析
 * 码流之前就核对状态，码流取 cs_empty 译出的 SPIR-V 即可。 */
static void
case_gfx_bad_state(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   static const struct {
      uint32_t topology_type;
      uint32_t sample_count;
      const char *log; /* NULL：原因行由 PanVK 一侧写出，不进前端的日志钩子 */
      const char *what;
   } cases[] = {
      { 4u, 1u, NULL,
        "patch topology type reaches PanVK as PATCH_LIST and is rejected "
        "without the tessellation stages" },
      { 99u, 1u, "PrimitiveTopologyType=99 has no Vulkan topology",
        "topology type 99 is rejected with its D3D12 value" },
      { 3u, 3u, "SampleDesc.Count=3 is not 1, 2, 4, 8 or 16",
        "sample count 3 is rejected with its D3D12 value" },
   };
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   struct d3d12_device_gfx_shader_info info;
   const char *reason;
   unsigned i;

   memset(&out, 0, sizeof(out));
   pso_case_begin();
   CHECK(pso_device_build(), "four binding layouts built via the real backend");
   reason = d3d12_dxil_program_read(cs->code, cs->size,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &prog);
   CHECK(reason == NULL, "cs_empty program header read");
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate(&prog, NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL, "cs_empty translated to SPIR-V");
   for (i = 0; reason == NULL && i < sizeof(cases) / sizeof(cases[0]); i++) {
      void *vs = NULL;
      void *ps = NULL;
      HRESULT hr;

      hr = d3d12_device_backend_panvk.shader->gfx_shader_compile(
         &pso_dev, out.spirv, out.spirv_size,
         D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT,
         /* 放大与网格、外壳与域、几何段与片元段都不给：只有顶点段的图形
          * 管线。 */
         NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0,
         NULL, NULL, 0, NULL,
         0, cases[i].topology_type, 0, NULL, 0,
         cases[i].sample_count, 0, false, false, NULL, NULL, false, false, 0,
         NULL, 0, &vs, NULL, NULL, NULL, NULL,
         NULL, &ps, &info);
      CHECK(hr == E_FAIL && vs == NULL && ps == NULL, cases[i].what);
      CHECK(cases[i].log == NULL || pso_log_contains(cases[i].log),
            cases[i].what);
   }
   d3d12_shader_dxil_output_free(&out);
   pso_device_teardown();
   pso_log_end();
}

/* 直接把码流里没有的入口名传入 PanVK 一侧的编译入口：
 * vk_spirv_to_nir 以 vtn_fail 终止解析。skip_os_break_in_debug_build 为真时
 * 它返回 NULL，编译入口返回 VK_ERROR_UNKNOWN、不交出对象，进程继续；为假时
 * 调试版停在断点上（0x80000003），本用例之后的输出都不会出现。 */
static void
case_direct_wrong_entry(struct panvk_device *ldev,
                        const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   struct panvk_d3d12_shader_info info;
   struct panvk_shader *shader = NULL;
   const char *reason;
   VkResult result;

   memset(&out, 0, sizeof(out));
   memset(&info, 0, sizeof(info));
   reason = d3d12_dxil_program_read(cs->code, cs->size,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &prog);
   CHECK(reason == NULL, "cs_empty program header read");
   if (reason != NULL)
      return;
   reason = d3d12_shader_dxil_translate(&prog, NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL, "cs_empty translated to SPIR-V");
   if (reason != NULL || out.spirv == NULL) {
      d3d12_shader_dxil_output_free(&out);
      return;
   }

   /* 进程若停在调试中断上，标准输出缓冲里的行不会写出。因此，进入编译器之前
    * 先刷新，日志停在这一步之前的最后一行。 */
   fflush(stdout);
   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size, "nope",
      layouts, 0, false, &shader, &info);
   CHECK(result == VK_ERROR_UNKNOWN,
         "SPIR-V to NIR failure returns VK_ERROR_UNKNOWN without a debug break");
   CHECK(shader == NULL, "no shader object is handed out on the parse failure");

   /* 进程继续：同一码流用码流里的入口名仍能编出。 */
   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size, "main",
      layouts, 0, false, &shader, &info);
   CHECK(result == VK_SUCCESS && shader != NULL,
         "the process continues: the module's entry point still compiles");
   if (shader != NULL)
      panvk_d3d12_internal_shader_destroy(ldev, shader);
   d3d12_shader_dxil_output_free(&out);
}

/* 码流声明了内部逻辑设备未启用、物理设备也不报告的 SPIR-V 能力：把 cs_empty
 * 译出的码流里第一条 OpCapability 的操作数改成 FragmentFullyCoveredEXT（5265，像素着色器读 SV_InnerCoverage 时
 * 翻译库声明的能力；它要 VK_EXT_conservative_rasterization，PanVK 不报告）。
 * PanVK 一侧的编译入口在译成 NIR 之前拒绝，返回 VK_ERROR_FEATURE_NOT_PRESENT、
 * 不交出对象；经后端表时折成 E_NOTIMPL。原码流仍然编出。 */
#define SPIRV_OP_CAPABILITY 17u
#define SPIRV_CAPABILITY_FRAGMENT_FULLY_COVERED 5265u

static void
case_unsupported_capability(struct panvk_device *ldev,
                            const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   struct panvk_d3d12_shader_info info;
   struct panvk_shader *shader = NULL;
   uint32_t *words;
   size_t count;
   size_t i;
   bool patched = false;
   const char *reason;
   VkResult result;

   memset(&out, 0, sizeof(out));
   reason = d3d12_dxil_program_read(cs->code, cs->size,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &prog);
   CHECK(reason == NULL, "cs_empty program header read");
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate(&prog, NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL, "cs_empty translated to SPIR-V");
   if (reason != NULL || out.spirv == NULL) {
      d3d12_shader_dxil_output_free(&out);
      return;
   }

   /* 原码流：全部能力都由设备报告，仍然编出。 */
   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size, "main",
      layouts, 0, false, &shader, &info);
   CHECK(result == VK_SUCCESS && shader != NULL,
         "the module's own capabilities are all reported by the device");
   if (shader != NULL)
      panvk_d3d12_internal_shader_destroy(ldev, shader);
   shader = NULL;

   words = out.spirv;
   count = out.spirv_size / 4;
   for (i = 5; i + 1 < count;) {
      const uint32_t wc = words[i] >> 16;

      if (wc == 0 || (words[i] & 0xffffu) != SPIRV_OP_CAPABILITY)
         break;
      words[i + 1] = SPIRV_CAPABILITY_FRAGMENT_FULLY_COVERED;
      patched = true;
      break;
   }
   CHECK(patched, "the first instruction of the module is OpCapability");

   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size, "main",
      layouts, 0, false, &shader, &info);
   CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && shader == NULL,
         "an unreported capability returns VK_ERROR_FEATURE_NOT_PRESENT");
   d3d12_shader_dxil_output_free(&out);
}

/* 能力检查按内部逻辑设备启用的特性与扩展判定，属性与核心版本仍按物理设备。
 * 在 cs_empty 码流的头之后插入一条能力；能力本身与执行模型无关，这里只核对前半段
 * 收不收它。放行之后译成 NIR 可以因这条人为插入的能力返回 VK_ERROR_UNKNOWN，
 * 只有 VK_ERROR_FEATURE_NOT_PRESENT 表示能力检查拒绝。
 *
 * enabled 为真的一项是否放行，还要看 follows 指的那一项特性：几何、细分与变换
 * 反馈的能力只在物理设备报了几何着色器开关时可用（三者同一个开关），按内部逻辑
 * 设备实际启用的特性判，不写死。 */
enum capability_follows {
   CAP_FOLLOW_NONE,
   CAP_FOLLOW_GEOMETRY,           /* geometryShader 一组 */
   CAP_FOLLOW_TESSELLATION,       /* tessellationShader */
   CAP_FOLLOW_POINT_SIZE,         /* shaderTessellationAndGeometryPointSize */
   CAP_FOLLOW_MULTIVIEW,          /* multiview */
   CAP_FOLLOW_TRANSFORM_FEEDBACK, /* transformFeedback */
   CAP_FOLLOW_GEOMETRY_STREAMS,   /* geometryStreams */
};

struct capability_case {
   const char *name;
   uint32_t value;
   bool enabled;
   enum capability_follows follows;
};

static bool
capability_follow_enabled(const struct panvk_device *ldev,
                          enum capability_follows follows)
{
   switch (follows) {
   case CAP_FOLLOW_GEOMETRY:
      return ldev->vk.enabled_features.geometryShader;
   case CAP_FOLLOW_TESSELLATION:
      return ldev->vk.enabled_features.tessellationShader;
   case CAP_FOLLOW_POINT_SIZE:
      return ldev->vk.enabled_features.shaderTessellationAndGeometryPointSize;
   case CAP_FOLLOW_MULTIVIEW:
      return ldev->vk.enabled_features.multiview;
   case CAP_FOLLOW_TRANSFORM_FEEDBACK:
      return ldev->vk.enabled_features.transformFeedback;
   case CAP_FOLLOW_GEOMETRY_STREAMS:
      return ldev->vk.enabled_features.geometryStreams;
   default:
      return true;
   }
}

static void
case_enabled_capability_matrix(struct panvk_device *ldev)
{
   static const struct capability_case cases[] = {
      { "ImageGatherExtended", 25, true, CAP_FOLLOW_NONE },
      { "SampledCubeArray", 45, true, CAP_FOLLOW_NONE },
      { "UniformBufferArrayDynamicIndexing", 28, true, CAP_FOLLOW_NONE },
      { "SampledImageArrayDynamicIndexing", 29, true, CAP_FOLLOW_NONE },
      { "StorageBufferArrayDynamicIndexing", 30, true, CAP_FOLLOW_NONE },
      { "StorageImageArrayDynamicIndexing", 31, true, CAP_FOLLOW_NONE },
      { "DrawParameters", 4427, true, CAP_FOLLOW_NONE },
      { "RuntimeDescriptorArray", 5302, true, CAP_FOLLOW_NONE },
      { "UniformTexelBufferArrayDynamicIndexing", 5304, true, CAP_FOLLOW_NONE },
      { "StorageTexelBufferArrayDynamicIndexing", 5305, true, CAP_FOLLOW_NONE },
      { "UniformBufferArrayNonUniformIndexing", 5306, true, CAP_FOLLOW_NONE },
      { "SampledImageArrayNonUniformIndexing", 5307, true, CAP_FOLLOW_NONE },
      { "StorageBufferArrayNonUniformIndexing", 5308, true, CAP_FOLLOW_NONE },
      { "StorageImageArrayNonUniformIndexing", 5309, true, CAP_FOLLOW_NONE },
      { "UniformTexelBufferArrayNonUniformIndexing", 5311, true, CAP_FOLLOW_NONE },
      { "StorageTexelBufferArrayNonUniformIndexing", 5312, true, CAP_FOLLOW_NONE },
      { "PhysicalStorageBufferAddresses", 5347, true, CAP_FOLLOW_NONE },
      { "VulkanMemoryModel", 5345, true, CAP_FOLLOW_NONE },
      { "ShaderViewportIndexLayerEXT", 5254, true, CAP_FOLLOW_GEOMETRY },
      { "Geometry", 2, true, CAP_FOLLOW_GEOMETRY },
      { "MultiViewport", 57, true, CAP_FOLLOW_GEOMETRY },
      { "ShaderViewportIndex", 70, true, CAP_FOLLOW_GEOMETRY },
      { "ShaderLayer", 69, true, CAP_FOLLOW_GEOMETRY },
      { "TessellationPointSize", 23, true, CAP_FOLLOW_POINT_SIZE },
      { "GeometryPointSize", 24, true, CAP_FOLLOW_POINT_SIZE },
      { "Float16", 9, true, CAP_FOLLOW_NONE },
      { "Int64", 11, true, CAP_FOLLOW_NONE },
      { "Int16", 22, true, CAP_FOLLOW_NONE },
      { "Int8", 39, true, CAP_FOLLOW_NONE },
      { "Int64Atomics", 12, true, CAP_FOLLOW_NONE },
      { "StorageBuffer16BitAccess", 4433, true, CAP_FOLLOW_NONE },
      { "UniformAndStorageBuffer16BitAccess", 4434, true, CAP_FOLLOW_NONE },
      { "StorageBuffer8BitAccess", 4448, true, CAP_FOLLOW_NONE },
      { "UniformAndStorageBuffer8BitAccess", 4449, true, CAP_FOLLOW_NONE },
      { "DemoteToHelperInvocation", 5379, true, CAP_FOLLOW_NONE },
      { "DotProduct", 6019, true, CAP_FOLLOW_NONE },
      { "DotProductInput4x8BitPacked", 6018, true, CAP_FOLLOW_NONE },
      { "GroupNonUniformQuad", 68, true, CAP_FOLLOW_NONE },
      { "StencilExportEXT", 5013, true, CAP_FOLLOW_NONE },
      /* MultiView 由内部逻辑设备的 multiview 决定：视图实例化启用它之后放行。 */
      { "MultiView", 4439, true, CAP_FOLLOW_MULTIVIEW },
      { "StorageInputOutput16", 4436, false, CAP_FOLLOW_NONE },
      { "FloatControls2", 6029, false, CAP_FOLLOW_NONE },
      /* 计算导数、四元组控制与可写多重采样存储图像：内部设备启用
       * computeDerivativeGroupLinear/Quads、shaderQuadControl 与
       * shaderStorageImageMultisample 之后放行。 */
      { "ComputeDerivativeGroupLinearKHR", 5350, true, CAP_FOLLOW_NONE },
      { "ComputeDerivativeGroupQuadsKHR", 5288, true, CAP_FOLLOW_NONE },
      { "QuadControlKHR", 5087, true, CAP_FOLLOW_NONE },
      { "StorageImageMultisample", 27, true, CAP_FOLLOW_NONE },
      { "Tessellation", 3, true, CAP_FOLLOW_TESSELLATION },
      /* 两项由内部逻辑设备的 transformFeedback、geometryStreams 决定（vk.xml 的
       * spirvcapability 一节，均要求 VK_EXT_transform_feedback）。 */
      { "TransformFeedback", 53, true, CAP_FOLLOW_TRANSFORM_FEEDBACK },
      { "GeometryStreams", 54, true, CAP_FOLLOW_GEOMETRY_STREAMS },
      { "FragmentFullyCoveredEXT", 5265, false, CAP_FOLLOW_NONE },
      { "Float64", 10, false, CAP_FOLLOW_NONE },
      { "MinLod", 42, false, CAP_FOLLOW_NONE },
   };
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   memset(&out, 0, sizeof(out));
   reason = d3d12_dxil_program_read(cs->code, cs->size,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &prog);
   CHECK(reason == NULL, "capability matrix: cs_empty program header read");
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate(&prog, NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL,
         "capability matrix: cs_empty translated to SPIR-V");
   if (reason != NULL || out.spirv == NULL) {
      d3d12_shader_dxil_output_free(&out);
      return;
   }

   printf("  info capability matrix geometry branch: %s, tessellation "
          "branch: %s\n",
          ldev->vk.enabled_features.geometryShader ? "enabled" : "disabled",
          ldev->vk.enabled_features.tessellationShader ? "enabled"
                                                       : "disabled");

   /* 不取驱动的启用表、按开关本身的语义另算一份期望：几何着色器、细分与变换
    * 反馈（transformFeedback、geometryStreams 及其扩展 VK_EXT_transform_feedback）
    * 在 v10 上随 RK_VK_GS 走，取 "0" 时关闭，其余（含不设）打开；其它架构不报
    * （panvk_vX_physical_device.c 的 panvk_gs_enabled_init）。内部逻辑设备的
    * 启用表是物理设备报告与名单的交集，这几项因此都应等于这份期望。 */
   const char *gs_env = getenv("RK_VK_GS");
   const unsigned arch = pan_arch(
      to_panvk_physical_device(ldev->vk.physical)->kmod.dev->props.gpu_id);
   const bool gs_switch =
      arch == 10 && !(gs_env != NULL && strcmp(gs_env, "0") == 0);
   char switch_what[160];

   snprintf(switch_what, sizeof(switch_what),
            "geometryShader and tessellationShader are %u with v%u and "
            "RK_VK_GS=%s",
            (unsigned)gs_switch, arch, gs_env != NULL ? gs_env : "unset");
   CHECK(ldev->vk.enabled_features.geometryShader == gs_switch &&
            ldev->vk.enabled_features.tessellationShader == gs_switch,
         switch_what);
   snprintf(switch_what, sizeof(switch_what),
            "transformFeedback and geometryStreams are %u with v%u and "
            "RK_VK_GS=%s",
            (unsigned)gs_switch, arch, gs_env != NULL ? gs_env : "unset");
   CHECK(ldev->vk.enabled_features.transformFeedback == gs_switch &&
            ldev->vk.enabled_features.geometryStreams == gs_switch,
         switch_what);
   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const bool expected =
         cases[i].enabled && capability_follow_enabled(ldev, cases[i].follows);
      const size_t patched_size = out.spirv_size + 8;
      uint32_t *patched = malloc(patched_size);
      struct nir_shader *nir = NULL;
      char what[192];
      VkResult result;

      CHECK(patched != NULL, "capability matrix allocation");
      if (patched == NULL)
         continue;
      memcpy(patched, out.spirv, 20);
      patched[5] = 0x00020011u;
      patched[6] = cases[i].value;
      memcpy(patched + 7, (const uint8_t *)out.spirv + 20,
             out.spirv_size - 20);

      result = panvk_d3d12_shader_spirv_to_nir(
         ldev, VK_SHADER_STAGE_COMPUTE_BIT, patched, patched_size, "main",
         NULL, &nir);
      snprintf(what, sizeof(what), "%s (%u): expected %s, VkResult %d",
               cases[i].name, cases[i].value,
               expected ? "accepted" : "VK_ERROR_FEATURE_NOT_PRESENT",
               (int)result);
      CHECK(expected ? result != VK_ERROR_FEATURE_NOT_PRESENT
                     : result == VK_ERROR_FEATURE_NOT_PRESENT && nir == NULL,
            what);
      /* Tessellation、TransformFeedback 与 GeometryStreams 另按开关本身判：
       * 开着时必须放行，关着时必须拒绝。 */
      if (cases[i].follows == CAP_FOLLOW_TESSELLATION ||
          cases[i].follows == CAP_FOLLOW_TRANSFORM_FEEDBACK ||
          cases[i].follows == CAP_FOLLOW_GEOMETRY_STREAMS) {
         snprintf(what, sizeof(what),
                  "%s (%u) follows the RK_VK_GS switch (%s): VkResult %d",
                  cases[i].name, cases[i].value, gs_switch ? "on" : "off",
                  (int)result);
         CHECK(gs_switch == (result != VK_ERROR_FEATURE_NOT_PRESENT), what);
      }
      if (expected && result == VK_ERROR_UNKNOWN)
         printf("  info %s passed the capability check; NIR translation "
                "rejected the synthetic module\n",
                cases[i].name);
      if (result == VK_SUCCESS)
         ralloc_free(nir);

      /* 被拒绝的同一能力第二次调用仍拒绝；日志按能力编号只写第一次。
       * StorageInputOutput16 不在内部设备的启用名单里，哪台设备上都拒绝。 */
      if (!expected && cases[i].value == 4436) {
         nir = NULL;
         result = panvk_d3d12_shader_spirv_to_nir(
            ldev, VK_SHADER_STAGE_COMPUTE_BIT, patched, patched_size, "main",
            NULL, &nir);
         CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && nir == NULL,
               "StorageInputOutput16 is rejected again without another reason "
               "line");
         if (result == VK_SUCCESS)
            ralloc_free(nir);
      }
      free(patched);
   }
   d3d12_shader_dxil_output_free(&out);
}

static bool
layouts_built(const struct panvk_d3d12_binding_layouts *layouts)
{
   for (uint32_t i = 0; i < PANVK_D3D12_BINDING_LAYOUT_COUNT; i++) {
      if (layouts->set_layouts[i] == VK_NULL_HANDLE)
         return false;
   }
   return true;
}

static bool
layouts_cleared(const struct panvk_d3d12_binding_layouts *layouts)
{
   for (uint32_t i = 0; i < PANVK_D3D12_BINDING_LAYOUT_COUNT; i++) {
      if (layouts->set_layouts[i] != VK_NULL_HANDLE)
         return false;
   }
   return true;
}

/* 翻译一条语料并编译。调用方始终把设备的四套布局交进编译入口；根签名可以为空
 * （空程序不需要推常量），带了根签名时按它的布局交出推常量字节数。
 * caps 是设备上判定的着色器能力，传给带能力的翻译入口；为空时不带能力，原有语料
 * 的翻译与编出结果不变。
 *
 * 交给编译入口的入口名是 SPIR-V 模块里的那个：翻译库发出码流时统一写成
 * "main"（dxil_converter.cpp 的 emit_entry_point），与 DXIL 的入口名无关。翻译
 * 入口另报告编译后的入口名，那是 DXIL 一侧的名字（cs_entry_cs 为 "cs"，其余
 * 单入口的计算语料为 "main"），仅写入日志，管线状态不保存它，也不是 SPIR-V 的
 * 入口名。 */
static void
compile_entry(struct panvk_device *ldev,
              const struct panvk_d3d12_binding_layouts *layouts,
              const struct d3d12_dxil_corpus_entry *e,
              const unsigned char *hash,
              const struct d3d12_root_signature *rs, int empty,
              const struct d3d12_shader_caps *caps)
{
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   struct panvk_shader *shader = NULL;
   struct panvk_d3d12_shader_info info;
   const char *reason;
   char what[112];
   unsigned push_bytes = 0;
   VkResult result;

   memset(&out, 0, sizeof(out));
   memset(&info, 0, sizeof(info));
   if (rs != NULL) {
      struct d3d12_root_signature_layout layout;

      memset(&layout, 0, sizeof(layout));
      d3d12_root_signature_get_layout(rs, &layout);
      push_bytes = layout.push_constant_dwords * 4u;
   }

   reason = d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                    hash, &prog);
   CHECK(reason == NULL, "corpus program header read");
   if (reason != NULL) {
      printf("  info %s: %s\n", e->name, reason);
      return;
   }

   reason = d3d12_shader_dxil_translate_caps(&prog, rs, caps, &out);
   snprintf(what, sizeof(what), "DXIL translated to SPIR-V: %s", e->name);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL, what);
   if (reason != NULL || out.spirv == NULL) {
      if (reason != NULL)
         printf("  info %s: %s\n", e->name, reason);
      d3d12_shader_dxil_output_free(&out);
      return;
   }

   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size, "main",
      layouts, push_bytes, false, &shader, &info);
   snprintf(what, sizeof(what), "SPIR-V compiled to a PanVK shader object: %s",
            e->name);
   CHECK(result == VK_SUCCESS && shader != NULL, what);
   if (result == VK_SUCCESS && shader != NULL) {
      if (empty) {
         /* 空函数在 Valhall 上就编出 0 字节：打包器有意省掉空程序，PanVK 的
          * panvk_shader_upload 见到 0 就不上传代码块。 */
         CHECK(info.binary_size == 0,
               "empty program stays a zero-byte Mali binary");
      } else {
         snprintf(what, sizeof(what),
                  "resource shader compiles to a non-empty Mali binary: %s",
                  e->name);
         CHECK(info.binary_size > 0, what);
      }
      snprintf(what, sizeof(what),
               "workgroup size is the declared %ux%ux%u: %s", e->workgroup_x,
               e->workgroup_y, e->workgroup_z, e->name);
      CHECK(info.workgroup_x == e->workgroup_x &&
               info.workgroup_y == e->workgroup_y &&
               info.workgroup_z == e->workgroup_z, what);
      snprintf(what, sizeof(what), "no workgroup memory is reported: %s",
               e->name);
      CHECK(info.shared_size == 0, what);
      printf("  info %s: binary %u bytes, workgroup %ux%ux%u, shared %u bytes, "
             "push %u bytes\n",
             e->name, info.binary_size, info.workgroup_x, info.workgroup_y,
             info.workgroup_z, info.shared_size, push_bytes);

      /* 着色器摘要（panvk_d3d12_internal_shader_summary）：前端从缓存读回的对象
       * 只经它取量，读法必须与编译入口交出的 out_info 相同；顶点与片元的各位在
       * 计算阶段保持为 0。 */
      struct panvk_d3d12_shader_summary summary;
      memset(&summary, 0xa5, sizeof(summary));
      panvk_d3d12_internal_shader_summary(shader, &summary);
      snprintf(what, sizeof(what),
               "shader summary matches the compile info: %s", e->name);
      CHECK(summary.stage == MESA_SHADER_COMPUTE &&
               summary.binary_size == info.binary_size &&
               summary.workgroup_x == info.workgroup_x &&
               summary.workgroup_y == info.workgroup_y &&
               summary.workgroup_z == info.workgroup_z &&
               summary.shared_size == info.shared_size &&
               summary.vertex_software_binary_size == 0 &&
               !summary.vertex_writes_point_size &&
               !summary.fragment_writes_depth &&
               !summary.fragment_writes_coverage, what);

      /* 空着色器：摘要整份清零；输出为空时什么也不做。 */
      memset(&summary, 0xa5, sizeof(summary));
      panvk_d3d12_internal_shader_summary(NULL, &summary);
      CHECK(summary.stage == 0 && summary.binary_size == 0 &&
               summary.varyings_output[0].format == 0 &&
               !summary.fragment_writes_depth,
            "shader summary of a NULL shader is all zero");
      panvk_d3d12_internal_shader_summary(shader, NULL);
   }

   if (shader != NULL)
      panvk_d3d12_internal_shader_destroy(ldev, shader);
   d3d12_shader_dxil_output_free(&out);
}

/* 建一个根签名、编译一条语料、再拆掉根签名。参数与范围的内存在调用方栈上。 */
static void
compile_with_root(struct panvk_device *ldev,
                  const struct panvk_d3d12_binding_layouts *layouts,
                  const struct d3d12_dxil_corpus_entry *e,
                  const unsigned char *hash,
                  D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count)
{
   const struct d3d12_root_signature *rs;
   char what[96];

   rs = rsig_create(params, count, NULL, 0);
   snprintf(what, sizeof(what), "root signature created for %s", e->name);
   CHECK(rs != NULL, what);
   if (rs == NULL)
      return;
   compile_entry(ldev, layouts, e, hash, rs, 0, NULL);
   rsig_destroy();
}

/* 运行时现编的 GEMM 计算着色器（d3d12_test_gemm.h）：dxilconv 转出的 DXIL 程序
 * （运行时由 SM 5 DXBC 转出、驱动在 pfnCreateComputeShader 收到的那种字节）与
 * DXBC 容器的 SHEX 令牌流各译一次、编一次。根签名与开发板上 DirectML 的 GEMM
 * 同形：u0 起 4 个 UAV 的描述符表加 b0 的 60 个根常量。两份都编成非空的 Mali
 * 二进制，工作组 16×8×1，共享内存不少于两段组共享内存的 2048 + 2048 字节。 */
static void
compile_board_spirv(struct panvk_device *ldev,
                    const struct panvk_d3d12_binding_layouts *layouts,
                    const char *name, const struct d3d12_shader_dxil_output *out,
                    unsigned push_bytes)
{
   struct panvk_shader *shader = NULL;
   struct panvk_d3d12_shader_info info;
   char what[128];
   VkResult result;

   memset(&info, 0, sizeof(info));
   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, out->spirv, out->spirv_size, "main",
      layouts, push_bytes, false, &shader, &info);
   snprintf(what, sizeof(what), "SPIR-V compiled to a PanVK shader object: %s",
            name);
   CHECK(result == VK_SUCCESS && shader != NULL, what);
   if (result != VK_SUCCESS || shader == NULL)
      return;
   snprintf(what, sizeof(what),
            "non-empty Mali binary, workgroup 16x8x1, shared >= 4096 bytes: %s",
            name);
   CHECK(info.binary_size > 0 && info.workgroup_x == 16 &&
            info.workgroup_y == 8 && info.workgroup_z == 1 &&
            info.shared_size >= 4096, what);
   printf("  info %s: binary %u bytes, workgroup %ux%ux%u, shared %u bytes, "
          "push %u bytes\n",
          name, info.binary_size, info.workgroup_x, info.workgroup_y,
          info.workgroup_z, info.shared_size, push_bytes);
   panvk_d3d12_internal_shader_destroy(ldev, shader);
}

static void
case_board_gemm(struct panvk_device *ldev,
                const struct panvk_d3d12_binding_layouts *layouts)
{
   struct d3d12_test_gemm gemm;
   char why[256];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   struct d3d12_root_signature_layout layout;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_info sinfo;
   struct d3d12_shader_dxil_output out;
   const struct d3d12_root_signature *rs;
   const unsigned char *token = NULL;
   unsigned token_size = 0;
   const char *reason;

   if (!d3d12_test_gemm_build(&gemm, why, sizeof(why))) {
      printf("  SKIP 3f GEMM built at run time: %s\n", why);
      return;
   }
   printf("  info 3f GEMM: fxc cs_5_0 container %u bytes, dxilconv cs_6_0 "
          "program %u bytes\n",
          (unsigned)gemm.dxbc_size, (unsigned)gemm.dxil_size);

   range_init(&range, D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   table_param(&params[0], &range, 1);
   root_constants_param(&params[1], 0, 0, 60);
   rs = rsig_create(params, 2, NULL, 0);
   CHECK(rs != NULL, "root signature created for the GEMM");
   if (rs == NULL) {
      d3d12_test_gemm_free(&gemm);
      return;
   }
   memset(&layout, 0, sizeof(layout));
   d3d12_root_signature_get_layout(rs, &layout);

   memset(&out, 0, sizeof(out));
   reason = d3d12_dxil_program_read(gemm.dxil, (unsigned)gemm.dxil_size,
                                    D3D12_DXIL_SHADER_COMPUTE, gemm.hash, &prog);
   CHECK(reason == NULL, "GEMM DXIL program header read");
   if (reason == NULL) {
      reason = d3d12_shader_dxil_translate(&prog, rs, &out);
      CHECK(reason == NULL && out.spirv != NULL,
            "GEMM DXIL translated to SPIR-V");
      if (reason == NULL && out.spirv != NULL)
         compile_board_spirv(ldev, layouts, "gemm DXIL", &out,
                             layout.push_constant_dwords * 4u);
      d3d12_shader_dxil_output_free(&out);
   }

   /* DXBC 容器里找 SHEX 部件：着色器对象存的是这段令牌流。 */
   CHECK(d3d12_test_dxbc_find_part(gemm.dxbc, gemm.dxbc_size, "SHEX", &token,
                                   &token_size),
         "GEMM DXBC container has a SHEX part");
   if (token != NULL) {
      memset(&sinfo, 0, sizeof(sinfo));
      sinfo.kind = D3D12_DXIL_SHADER_COMPUTE;
      memcpy(&sinfo.program_version, token, 4);
      sinfo.bytecode = D3D12_DXBC_BYTECODE_DXBC;
      sinfo.code = token;
      sinfo.code_size = token_size;
      memcpy(sinfo.hash.Hash, gemm.hash, sizeof(gemm.hash));
      reason = d3d12_dxil_program_read(token, token_size,
                                       D3D12_DXIL_SHADER_COMPUTE, gemm.hash,
                                       &prog);
      CHECK(reason == NULL, "GEMM DXBC token stream read");
      if (reason == NULL) {
         reason = d3d12_shader_dxbc_translate(&prog, &sinfo, rs, &out);
         CHECK(reason == NULL && out.spirv != NULL,
               "GEMM DXBC translated to SPIR-V");
         if (reason == NULL && out.spirv != NULL)
            compile_board_spirv(ldev, layouts, "gemm DXBC", &out,
                                layout.push_constant_dwords * 4u);
         d3d12_shader_dxil_output_free(&out);
      }
   }
   rsig_destroy();
   d3d12_test_gemm_free(&gemm);
}

/* SPIR-V 指令流的两项核对。码流按字节读，不要求对齐；头 5 个字之后逐条按字数走，
 * 字数为 0 或越过末尾即停。spirv_declares_capability 找一条 OpCapability（操作码
 * 17）的操作数等于 capability；spirv_declares_image_format 找一条 OpTypeImage
 * （操作码 25，至少 9 个字，第 8 个字是图像格式操作数）的格式等于 format。 */
static uint32_t
spirv_word(const void *spirv, size_t index)
{
   uint32_t word;

   memcpy(&word, (const uint8_t *)spirv + index * 4, sizeof(word));
   return word;
}

static bool
spirv_find_operand(const void *spirv, size_t size, uint32_t opcode,
                   uint32_t min_words, uint32_t operand, uint32_t value)
{
   const size_t words = size / 4;

   for (size_t i = 5; i < words;) {
      const uint32_t word = spirv_word(spirv, i);
      const uint32_t count = word >> 16;

      if (count == 0 || i + count > words)
         return false;
      if ((word & 0xffffu) == opcode && count >= min_words &&
          spirv_word(spirv, i + operand) == value)
         return true;
      i += count;
   }
   return false;
}

static bool
spirv_declares_capability(const void *spirv, size_t size, uint32_t capability)
{
   return spirv_find_operand(spirv, size, SpvOpCapability, 2, 1, capability);
}

static bool
spirv_declares_image_format(const void *spirv, size_t size, uint32_t format)
{
   return spirv_find_operand(spirv, size, SpvOpTypeImage, 9, 8, format);
}

/* sm68_cmp_clamp：带 Clamp 参数的扩展比较采样（cs_6_8）。翻译成功，SPIR-V 声明
 * 能力 MinLod（42）；PanVK 报 shaderResourceMinLod=false，内部设备未启用这项
 * 能力，能力检查拒绝并写一行原因。这一份不放进真后端编译的清单：带 Clamp 的
 * 采样属于 D3D 的平铺资源层级 2，本驱动的 TiledResourcesTier 为 0。
 *
 * 先于能力矩阵调用：拒绝行按能力编号只写第一次，这一行要由真实语料写出。 */
#define SPIRV_CAPABILITY_MIN_LOD 42u

static void
case_sm68_cmp_clamp_reject(struct panvk_device *ldev)
{
   const struct d3d12_dxil_corpus_entry *e =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM68_CMP_CLAMP];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[3];
   /* 语料的资源：t1 的纹理、u0 的 UAV、b0 的常量缓冲与 s0 的比较采样器。 */
   static const D3D12DDI_STATIC_SAMPLER_0100 static_sampler = {
      .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR,
      .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .MaxAnisotropy = 1,
      .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_LESS_EQUAL,
      .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
      .MinLOD = 0.0f,
      .MaxLOD = 3.402823466e+38f,
      .ShaderRegister = 0,
      .RegisterSpace = 0,
      .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .Flags = D3D12DDI_SAMPLER_FLAG_NONE,
   };
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   const struct d3d12_root_signature *rs;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   struct nir_shader *nir = NULL;
   const char *reason;
   VkResult result = VK_ERROR_UNKNOWN;

   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "shader caps read from the internal logical device for "
         "sm68_cmp_clamp");

   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 1);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
   range_init(&ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 1);
   table_param(&params[0], ranges, 3);
   rs = rsig_create(params, 1, &static_sampler, 1);
   CHECK(rs != NULL, "root signature for sm68_cmp_clamp created");
   if (rs == NULL)
      return;

   memset(&out, 0, sizeof(out));
   reason = d3d12_dxil_program_read(e->code, e->size,
                                    D3D12_DXIL_SHADER_COMPUTE, zero_hash, &prog);
   CHECK(reason == NULL, "sm68_cmp_clamp program header read");
   if (reason == NULL) {
      reason = d3d12_shader_dxil_translate_caps(&prog, rs, &caps, &out);
      CHECK(reason == NULL && out.spirv != NULL,
            "sm68_cmp_clamp translated to SPIR-V");
      if (reason == NULL && out.spirv != NULL) {
         CHECK(spirv_declares_capability(out.spirv, out.spirv_size,
                                         SPIRV_CAPABILITY_MIN_LOD),
               "sm68_cmp_clamp declares OpCapability MinLod (42)");
         result = panvk_d3d12_shader_spirv_to_nir(
            ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size,
            "main", NULL, &nir);
         CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && nir == NULL,
               "sm68_cmp_clamp rejected by the capability check on MinLod");
         if (result == VK_SUCCESS)
            ralloc_free(nir);
         printf("  info sm68_cmp_clamp: capability check VkResult %d "
                "(expected %d, MinLod)\n", (int)result,
                (int)VK_ERROR_FEATURE_NOT_PRESENT);
      }
   }
   d3d12_shader_dxil_output_free(&out);
   rsig_destroy();
}

/* 着色器模型 6.x 的语料：按内部设备实际启用的着色器能力（后端表的 shader_caps
 * 一项，真的 PanVK 报告）翻译，除 [WaveSize(32)] 一份外都经 PanVK 编出。根签名
 * 覆盖语料的资源：SRV t0～t1、UAV u0～u1、CBV b0 与两个静态采样器 s0、s1。
 *
 * 这一节同时守住"能力位不能报真得过头"：某一份编不出来时，说明对应的能力位在
 * PanVK 上不能按真报，回执要写出该份的语料名与原因行。 */
static void
case_sm6_corpus(struct panvk_device *ldev,
                const struct panvk_d3d12_binding_layouts *layouts)
{
   static const enum d3d12_dxil_corpus_id ids[] = {
      D3D12_DXIL_CORPUS_SM6_WAVE_MATCH,
      D3D12_DXIL_CORPUS_SM6_WAVE_MULTIPREFIX,
      D3D12_DXIL_CORPUS_SM6_FP16,
      D3D12_DXIL_CORPUS_SM6_DOT4ADD,
      D3D12_DXIL_CORPUS_SM6_INT64_ATOMIC,
      D3D12_DXIL_CORPUS_SM6_WAVESIZE16,
      /* 6.6～6.8：计算导数（一维与二维工作组）、四元组表决、打包与解包、
       * IsHelperLane、高级纹理操作、多重采样纹理的 UAV 与扩展的比较采样。 */
      D3D12_DXIL_CORPUS_SM66_DERIV_1D,
      D3D12_DXIL_CORPUS_SM66_DERIV_2D,
      D3D12_DXIL_CORPUS_SM66_PACK,
      D3D12_DXIL_CORPUS_SM66_HELPER_CS,
      D3D12_DXIL_CORPUS_SM67_QUAD_VOTE,
      D3D12_DXIL_CORPUS_SM67_TEXOPS,
      D3D12_DXIL_CORPUS_SM67_MSAA_UAV,
      D3D12_DXIL_CORPUS_SM68_CMP,
      /* 扩展比较采样的另外三份：二维数组、立方体与常量/变量偏移。带 Clamp
       * 参数的一份不在这里，能力检查拒绝，见 case_sm68_cmp_clamp_reject。 */
      D3D12_DXIL_CORPUS_SM68_CMP_ARRAY,
      D3D12_DXIL_CORPUS_SM68_CMP_CUBE,
      D3D12_DXIL_CORPUS_SM68_CMP_OFFSET,
      /* 波操作与四元组操作的全集：32 位、16 位、64 位元素类型，四元组的
       * 32 位与 16 位一组、64 位一组。 */
      D3D12_DXIL_CORPUS_SM6_WAVE_OPS32,
      D3D12_DXIL_CORPUS_SM6_WAVE_OPS16,
      D3D12_DXIL_CORPUS_SM6_WAVE_OPS64,
      D3D12_DXIL_CORPUS_SM6_QUAD_OPS,
      D3D12_DXIL_CORPUS_SM6_QUAD_OPS64,
      /* 高级纹理操作的六个变体：16 位与 64 位元素的原始 gather、立方体与二维
       * 数组的 SampleCmpLevel、三维纹理 Load 与二维数组 SampleLevel 的可编程偏移
       * 与有符号整数纹理的采样。 */
      D3D12_DXIL_CORPUS_SM67_GATHER_RAW16,
      D3D12_DXIL_CORPUS_SM67_GATHER_RAW64,
      D3D12_DXIL_CORPUS_SM67_CMP_LEVEL_CUBE,
      D3D12_DXIL_CORPUS_SM67_CMP_LEVEL_ARRAY,
      D3D12_DXIL_CORPUS_SM67_OFFSET_3D,
      D3D12_DXIL_CORPUS_SM67_OFFSET_ARRAY,
      D3D12_DXIL_CORPUS_SM67_INT_SAMPLE_SINT,
   };
   const struct d3d12_dxil_corpus_entry *wavesize32 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM6_WAVESIZE32];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[4];
   static const D3D12DDI_STATIC_SAMPLER_0100 static_samplers[2] = {
      {
         .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR,
         .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
         .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
         .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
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
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   const struct d3d12_root_signature *rs;
   unsigned i;

   /* 能力从真的后端表取：设备对象就地构造，逻辑设备是 main 建好的内部设备。 */
   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "shader caps read from the internal logical device");
   CHECK(caps.shader_float16 && caps.shader_int16 &&
            caps.storage_buffer_16bit_access && caps.shader_integer_dot_product &&
            caps.shader_denorm_preserve_float32,
         "the internal device enables what the 6.x corpus needs (float16, "
         "int16, 16-bit storage, integer dot product, denorm preserve)");
   CHECK(caps.compute_derivative_group_linear &&
            caps.compute_derivative_group_quads && caps.shader_quad_control &&
            caps.shader_maximal_reconvergence,
         "the internal device enables the compute derivative groups, quad "
         "control and maximal reconvergence");

   /* 一张表覆盖 SRV t0～t1、UAV u0～u1 与 CBV b0；两个静态采样器覆盖 s0、s1。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 2);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 2);
   range_init(&ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 1);
   table_param(&params[0], ranges, 3);
   rs = rsig_create(params, 1, static_samplers, 2);
   CHECK(rs != NULL, "root signature for the 6.x corpus created");
   if (rs == NULL)
      return;
   for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
      compile_entry(ldev, layouts, &d3d12_dxil_corpus[ids[i]], zero_hash, rs, 0,
                    &caps);
   }

   /* [WaveSize(32)]：GPU 的子组宽固定为 16，翻译入口在编译之后拒绝，没有 SPIR-V
    * 交给编译入口（管线状态按这个失败回 E_INVALIDARG）。 */
   {
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      const char *reason;

      memset(&out, 0, sizeof(out));
      reason = d3d12_dxil_program_read(wavesize32->code, wavesize32->size,
                                       D3D12_DXIL_SHADER_COMPUTE, zero_hash,
                                       &prog);
      CHECK(reason == NULL, "sm6_wavesize32 program header read");
      if (reason == NULL) {
         reason = d3d12_shader_dxil_translate_caps(&prog, rs, &caps, &out);
         CHECK(reason != NULL && out.spirv == NULL &&
                  strstr(reason, "requires wave size 32") != NULL,
               "sm6_wavesize32 rejected by the wave size check");
         if (reason != NULL)
            printf("  info sm6_wavesize32: %s\n", reason);
      }
      d3d12_shader_dxil_output_free(&out);
   }
   rsig_destroy();
}

/* 动态资源的四份语料（shader model 6.6 的 cs_6_6）：根签名只带两个直接索引
 * 标志（0xC00），资源取自堆本身（第 0 套的 CBV/SRV/UAV、第 1 套的采样器与
 * 第 2 套的辅助数组），四份都经 PanVK 编成非空的 Mali 二进制。 */
static void
case_sm66_heap_corpus(struct panvk_device *ldev,
                      const struct panvk_d3d12_binding_layouts *layouts)
{
   static const enum d3d12_dxil_corpus_id ids[] = {
      D3D12_DXIL_CORPUS_SM66_HEAP_SRV_UAV,
      D3D12_DXIL_CORPUS_SM66_HEAP_CBV_TYPED,
      D3D12_DXIL_CORPUS_SM66_HEAP_SAMPLER,
      D3D12_DXIL_CORPUS_SM66_HEAP_COUNTER,
   };
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   const struct d3d12_root_signature *rs;
   unsigned i;

   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "shader caps read from the internal logical device for the heap "
         "corpus");

   rs = rsig_create_flags(
      NULL, 0, NULL, 0,
      D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
         D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED);
   CHECK(rs != NULL, "root signature with the two direct index flags created");
   if (rs == NULL)
      return;
   for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
      compile_entry(ldev, layouts, &d3d12_dxil_corpus[ids[i]], zero_hash, rs, 0,
                    &caps);
   }
   rsig_destroy();
}

/* 着色器模型 6.9 的三份语料：16 位特殊值判断、四分量原生向量与八分量长向量都经
 * PanVK 编成非空的 Mali 二进制。长向量的 SPIR-V 声明能力 5425（LongVectorEXT），
 * 内部设备随 VK_EXT_shader_long_vector 启用 longVector，能力核对放行；同一份编码
 * 调两次都编出。
 *
 * 另建一台不启用长向量的内部设备（把物理设备对 VK_EXT_shader_long_vector 与
 * longVector 的报告暂时改为不报告，即不报告该扩展的物理设备）：同一份码流被能力
 * 核对拒绝，返回与其它未启用能力相同的 VK_ERROR_FEATURE_NOT_PRESENT、不交出对象，
 * 调两次都拒绝；原因行按能力编号去重，只写第一次（走 mesa 日志，测试的日志钩子
 * 收不到这一行）。 */
static void
case_sm69_corpus(struct panvk_physical_device *phys, struct panvk_device *ldev,
                 const struct panvk_d3d12_binding_layouts *layouts)
{
   static const enum d3d12_dxil_corpus_id ids[] = {
      D3D12_DXIL_CORPUS_SM69_ISSPECIAL_F16,
      D3D12_DXIL_CORPUS_SM69_VEC4_NATIVE,
   };
   const struct d3d12_dxil_corpus_entry *lv8 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM69_LONG_VECTOR8];
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   const struct d3d12_root_signature *rs;
   unsigned i;
   unsigned pass;

   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "shader caps read from the internal logical device for the 6.9 "
         "corpus");
   CHECK(caps.shader_float16 && caps.shader_int16 &&
            caps.storage_buffer_16bit_access,
         "the internal device enables the native 16-bit operations the 6.9 "
         "corpus needs");
   CHECK(caps.long_vector && caps.max_vector_components == 1024,
         "the internal device enables longVector with 1024 vector components");

   /* 三份语料都读 t0、写 u0：两个根描述符覆盖它们，长向量的翻译也用它。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 0, 0);
   root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   rs = rsig_create(params, 2, NULL, 0);
   CHECK(rs != NULL, "root signature for the 6.9 corpus created");
   if (rs == NULL)
      return;
   for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
      compile_entry(ldev, layouts, &d3d12_dxil_corpus[ids[i]], zero_hash, rs, 0,
                    &caps);
   }

   /* 长向量：翻译成功，编译入口放行，编成非空的 Mali 二进制；工作组是 HLSL 的
    * [numthreads(16, 1, 1)]。同一份调两次，两次都编出。 */
   for (pass = 0; pass < 2; pass++)
      compile_entry(ldev, layouts, lv8, zero_hash, rs, 0, &caps);

   /* 不启用长向量的内部设备：物理设备不报告 VK_EXT_shader_long_vector（特性一并
    * 改为不报告），另建一台。扩展与 longVector 都不启用，着色器能力回到假与 4；
    * 同一份码流被能力核对拒绝。 */
   {
      bool *const ext_reported =
         &phys->vk.supported_extensions.EXT_shader_long_vector;
      bool *const feature_reported = &phys->vk.supported_features.longVector;
      const bool ext_before = *ext_reported;
      const bool feature_before = *feature_reported;
      struct panvk_device *ldev2 = NULL;
      struct panvk_d3d12_binding_layouts layouts2;
      struct d3d12_device dev2;
      struct d3d12_shader_caps caps2;
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      struct panvk_d3d12_shader_info info;
      struct panvk_shader *shader = NULL;
      const char *reason;
      VkResult result;

      CHECK(ext_before && feature_before,
            "precondition: the physical device reports "
            "VK_EXT_shader_long_vector and longVector");
      memset(&layouts2, 0, sizeof(layouts2));
      memset(&out, 0, sizeof(out));
      *ext_reported = false;
      *feature_reported = false;
      result = panvk_d3d12_internal_logical_device_create(phys, &ldev2);
      CHECK(result == VK_SUCCESS && ldev2 != NULL,
            "internal logical device built when the physical device does not "
            "report VK_EXT_shader_long_vector");
      if (ldev2 == NULL)
         goto restore;
      CHECK(!ldev2->vk.enabled_extensions.EXT_shader_long_vector &&
               !ldev2->vk.enabled_features.longVector,
            "neither VK_EXT_shader_long_vector nor longVector is enabled");
      result = panvk_d3d12_internal_binding_layouts_create(ldev2, &layouts2);
      CHECK(result == VK_SUCCESS && layouts_built(&layouts2),
            "four binding layouts created on the device without long vectors");
      if (result != VK_SUCCESS)
         goto destroy;

      memset(&dev2, 0, sizeof(dev2));
      memset(&caps2, 0, sizeof(caps2));
      dev2.backend = &d3d12_device_backend_panvk;
      dev2.logical_device = ldev2;
      CHECK(d3d12_device_backend_panvk.shader_caps(&dev2, &caps2) &&
               !caps2.long_vector && caps2.max_vector_components == 4,
            "the device without long vectors reports long_vector false and 4 "
            "vector components");

      CHECK(d3d12_dxil_program_read(lv8->code, lv8->size,
                                    D3D12_DXIL_SHADER_COMPUTE, zero_hash,
                                    &prog) == NULL,
            "sm69_long_vector8 program header read");
      reason = d3d12_shader_dxil_translate_caps(&prog, rs, &caps2, &out);
      CHECK(reason == NULL && out.spirv != NULL,
            "sm69_long_vector8 translated to SPIR-V");
      if (reason == NULL && out.spirv != NULL) {
         for (pass = 0; pass < 2; pass++) {
            memset(&info, 0, sizeof(info));
            shader = NULL;
            result = panvk_d3d12_internal_shader_compile(
               ldev2, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size,
               "main", &layouts2, 0, false, &shader, &info);
            CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && shader == NULL,
                  "the long vector module is rejected with "
                  "VK_ERROR_FEATURE_NOT_PRESENT and no object when longVector "
                  "is not enabled");
            if (shader != NULL)
               panvk_d3d12_internal_shader_destroy(ldev2, shader);
         }
         printf("  info sm69_long_vector8: capability 5425 rejected before "
                "translation to NIR on the device without long vectors, "
                "twice\n");
      }
      d3d12_shader_dxil_output_free(&out);
   destroy:
      panvk_d3d12_internal_binding_layouts_destroy(ldev2, &layouts2);
      panvk_d3d12_internal_logical_device_destroy(ldev2);
   restore:
      *ext_reported = ext_before;
      *feature_reported = feature_before;
   }
   rsig_destroy();
}

/* 手写的普通 R64ui UAV 码流：SPIR-V 1.3，声明 OpCapability Int64ImageEXT 与
 * SPV_EXT_shader_image_int64，一个 set 0、binding 0 的 u64image2D（OpTypeImage
 * 的格式操作数是 R64ui），在 ivec2(0, 0) 上做一次 imageLoad，再把读到的值写回
 * ivec2(0, 1)（写回使读取不被死代码消除）。由 Vulkan SDK 1.4.363.0 的
 * glslangValidator 按 vulkan1.1 编出，spirv-opt --strip-debug 去掉调试名，共
 * 166 个字。GLSL 如下：
 *
 *   #version 450
 *   #extension GL_ARB_gpu_shader_int64 : require
 *   #extension GL_EXT_shader_image_int64 : require
 *   layout(local_size_x = 1) in;
 *   layout(set = 0, binding = 0, r64ui) uniform u64image2D img;
 *   void main()
 *   {
 *      u64vec4 v = imageLoad(img, ivec2(0, 0));
 *      imageStore(img, ivec2(0, 1), v);
 *   }
 *
 * 第 9 代起 Mali 的 R64 存储图像按 RG32UI 别名有存储格式，读写由
 * pan_nir_lower_image_64bit 降到按纹素地址的 64 位全局访问，因此这份码流经
 * PanVK 编成 Mali 二进制。D3D12 前端的 R32G32_UINT 类型化 UAV 走的是同一条路径：
 * 前端仍然按 R32G32_UINT 写纹理与纹素缓冲描述符，它与 R64_UINT 在 Mali 上是同一个
 * 硬件格式 RG32UI，纹素缓冲步长同为 8 字节；着色器一侧由翻译库声明 R64ui，PanVK 按
 * 着色器里的格式做 64 位读写与原子。因此 GPU 支持 shaderImageInt64Atomics 且报出的
 * 最高一档不低于 6.6 时，前端报 AtomicInt64OnTypedResource 为真（d3d12_caps.c 的
 * caps_shader）。 */
static const uint32_t r64_load_spirv[] = {
   0x07230203u, 0x00010300u, 0x0008000bu, 0x0000001bu, 0x00000000u, 0x00020011u,
   0x00000001u, 0x00020011u, 0x0000000bu, 0x00020011u, 0x00001398u, 0x0008000au,
   0x5f565053u, 0x5f545845u, 0x64616873u, 0x695f7265u, 0x6567616du, 0x746e695fu,
   0x00003436u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu,
   0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0005000fu, 0x00000005u,
   0x00000004u, 0x6e69616du, 0x00000000u, 0x00060010u, 0x00000004u, 0x00000011u,
   0x00000001u, 0x00000001u, 0x00000001u, 0x00040047u, 0x0000000cu, 0x00000021u,
   0x00000000u, 0x00040047u, 0x0000000cu, 0x00000022u, 0x00000000u, 0x00040047u,
   0x0000001au, 0x0000000bu, 0x00000019u, 0x00020013u, 0x00000002u, 0x00030021u,
   0x00000003u, 0x00000002u, 0x00040015u, 0x00000006u, 0x00000040u, 0x00000000u,
   0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u,
   0x00000007u, 0x00000007u, 0x00090019u, 0x0000000au, 0x00000006u, 0x00000001u,
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000002u, 0x00000028u, 0x00040020u,
   0x0000000bu, 0x00000000u, 0x0000000au, 0x0004003bu, 0x0000000bu, 0x0000000cu,
   0x00000000u, 0x00040015u, 0x0000000eu, 0x00000020u, 0x00000001u, 0x00040017u,
   0x0000000fu, 0x0000000eu, 0x00000002u, 0x0004002bu, 0x0000000eu, 0x00000010u,
   0x00000000u, 0x0005002cu, 0x0000000fu, 0x00000011u, 0x00000010u, 0x00000010u,
   0x0004002bu, 0x0000000eu, 0x00000014u, 0x00000001u, 0x0005002cu, 0x0000000fu,
   0x00000015u, 0x00000010u, 0x00000014u, 0x00040015u, 0x00000017u, 0x00000020u,
   0x00000000u, 0x00040017u, 0x00000018u, 0x00000017u, 0x00000003u, 0x0004002bu,
   0x00000017u, 0x00000019u, 0x00000001u, 0x0006002cu, 0x00000018u, 0x0000001au,
   0x00000019u, 0x00000019u, 0x00000019u, 0x00050036u, 0x00000002u, 0x00000004u,
   0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x0004003bu, 0x00000008u,
   0x00000009u, 0x00000007u, 0x0004003du, 0x0000000au, 0x0000000du, 0x0000000cu,
   0x00050062u, 0x00000007u, 0x00000012u, 0x0000000du, 0x00000011u, 0x0003003eu,
   0x00000009u, 0x00000012u, 0x0004003du, 0x0000000au, 0x00000013u, 0x0000000cu,
   0x0004003du, 0x00000007u, 0x00000016u, 0x00000009u, 0x00040063u, 0x00000013u,
   0x00000015u, 0x00000016u, 0x000100fdu, 0x00010038u,
};

/* NIR 里的 R64_UINT 图像变量个数。 */
static unsigned
nir_r64_image_count(nir_shader *nir)
{
   unsigned count = 0;

   nir_foreach_variable_with_modes(var, nir, nir_var_image) {
      if (var->data.image.format == PIPE_FORMAT_R64_UINT)
         count++;
   }
   return count;
}

/* NIR 里 64 位整数、操作是或的图像原子个数（deref 与非 deref 两种写法都算）。 */
static unsigned
nir_64bit_image_or_count(nir_shader *nir)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;

            if (instr->type != nir_instr_type_intrinsic)
               continue;
            intr = nir_instr_as_intrinsic(instr);
            if ((intr->intrinsic != nir_intrinsic_image_atomic &&
                 intr->intrinsic != nir_intrinsic_image_deref_atomic) ||
                nir_intrinsic_atomic_op(intr) != nir_atomic_op_ior ||
                intr->def.bit_size != 64)
               continue;
            count++;
         }
      }
   }
   return count;
}

/* 采样器反馈的编译：cs_feedback_level 按 MipRegionUsed 的反馈纹理数组写，另一
 * 份是手写的普通 R64ui UAV 码流（对它做 imageLoad）。这里断言两点：NIR 里的
 * 图像变量是 R64_UINT，写入是一次 64 位整数原子或（deref 与非 deref 两种写法
 * 都算）；两份都经 PanVK 编成非空的 Mali 二进制。码流里图像格式是 R64ui、驱动
 * 不改写它，这两点的依据在翻译库发出的码流与设备对 64 位图像原子的报告，不在
 * 本测试。 */
static void
case_feedback_corpus(struct panvk_device *ldev,
                     const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_FEEDBACK_LEVEL];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDI_STATIC_SAMPLER_0100 sampler;
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   const struct d3d12_root_signature *rs;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   struct nir_shader *nir = NULL;
   struct panvk_shader *shader = NULL;
   struct panvk_d3d12_shader_info info;
   const char *reason;
   VkResult result;

   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "shader caps read from the internal logical device for the feedback "
         "corpus");
   CHECK(caps.shader_image_int64_atomics,
         "the internal device enables 64-bit image atomics: the feedback "
         "texture is an R64ui storage image");

   /* 反馈纹理只能经描述符表进堆：SRV 表 t0 给配对纹理，UAV 表 u0 给反馈纹理，
   * 采样器 s0 按静态采样器给。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
   table_param(&params[0], &ranges[0], 1);
   table_param(&params[1], &ranges[1], 1);
   memset(&sampler, 0, sizeof(sampler));
   sampler.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   sampler.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   sampler.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   sampler.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   sampler.MaxAnisotropy = 1;
   sampler.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   sampler.BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK;
   sampler.MinLOD = 0.0f;
   sampler.MaxLOD = 3.402823466e+38f;
   sampler.ShaderRegister = 0;
   sampler.RegisterSpace = 0;
   sampler.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   sampler.Flags = D3D12DDI_SAMPLER_FLAG_NONE;
   rs = rsig_create(params, 2, &sampler, 1);
   CHECK(rs != NULL, "root signature for the feedback corpus created");
   if (rs == NULL)
      return;

   /* 反馈语料经翻译与 PanVK 编成 Mali 二进制。 */
   compile_entry(ldev, layouts, cs, zero_hash, rs, 0, &caps);

   /* NIR 的形态：R64_UINT 的图像变量与 64 位整数原子或。 */
   memset(&out, 0, sizeof(out));
   reason = d3d12_dxil_program_read(cs->code, cs->size, D3D12_DXIL_SHADER_COMPUTE,
                                    zero_hash, &prog);
   CHECK(reason == NULL, "cs_feedback_level program header read");
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate_caps(&prog, rs, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL,
         "cs_feedback_level translated to SPIR-V");
   if (reason == NULL && out.spirv != NULL) {
      result = panvk_d3d12_shader_spirv_to_nir(
         ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size, "main",
         NULL, &nir);
      CHECK(result == VK_SUCCESS && nir != NULL,
            "cs_feedback_level translated to NIR");
      if (nir != NULL) {
         const unsigned images = nir_r64_image_count(nir);
         const unsigned ors = nir_64bit_image_or_count(nir);

         CHECK(images == 1,
               "the feedback texture stays one R64_UINT image variable");
         CHECK(ors >= 1,
               "each feedback write is a 64-bit image atomic or");
         printf("  info cs_feedback_level NIR: R64_UINT images %u, 64-bit image "
                "ors %u\n", images, ors);
         ralloc_free(nir);
      }
   }
   d3d12_shader_dxil_output_free(&out);

   /* 手写的普通 R64ui UAV 码流（对它做 imageLoad）编成 Mali 二进制：第 9 代起
    * 的 R64 读由 pan_nir_lower_image_64bit 降到 64 位全局访问。 */
   nir = NULL;
   result = panvk_d3d12_shader_spirv_to_nir(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, r64_load_spirv,
      sizeof(r64_load_spirv), "main", NULL, &nir);
   CHECK(result == VK_SUCCESS && nir != NULL,
         "the hand-written R64ui UAV stream translated to NIR");
   if (nir != NULL) {
      CHECK(nir_r64_image_count(nir) == 1,
            "the hand-written stream keeps one R64_UINT image variable");
      ralloc_free(nir);
   }

   memset(&info, 0, sizeof(info));
   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, r64_load_spirv,
      sizeof(r64_load_spirv), "main", layouts, 0, false, &shader, &info);
   CHECK(result == VK_SUCCESS && shader != NULL,
         "the hand-written R64ui UAV imageLoad stream compiles on PanVK");
   if (result == VK_SUCCESS && shader != NULL) {
      CHECK(info.binary_size > 0,
            "the R64ui imageLoad stream compiles to a non-empty Mali binary");
      CHECK(info.workgroup_x == 1 && info.workgroup_y == 1 &&
               info.workgroup_z == 1,
            "the R64ui imageLoad stream keeps the declared 1x1x1 workgroup");
      printf("  info r64_load: binary %u bytes, workgroup %ux%ux%u\n",
             info.binary_size, info.workgroup_x, info.workgroup_y,
             info.workgroup_z);
      panvk_d3d12_internal_shader_destroy(ldev, shader);
   }
   rsig_destroy();
}

/* 类型化资源上 64 位原子的五份语料（cs_6_6，16×1×1）：D3D12 规定这类资源的格式是
 * R32G32_UINT，DXIL 里分量类型写 u32；翻译库一律把它声明成 R64ui 的存储图像并加
 * Int64ImageEXT（dxil_converter.cpp 的 UAV 图像格式一段）。每份核对：翻译成功，
 * SPIR-V 声明 Int64ImageEXT（5016）且有一个格式为 R64ui（40）的 OpTypeImage；
 * 经 PanVK 编成非空的 Mali 二进制（compile_entry 写出二进制字节数）。
 *
 * 另把内部逻辑设备启用表里的 shaderImageInt64Atomics 临时置假，模拟不支持图像
 * 64 位原子的设备：sm66_typed_i64_tex2d 的码流按能力核对被拒绝，返回
 * VK_ERROR_FEATURE_NOT_PRESENT、不交出对象（原因行由 mesa 日志写出，写明
 * OpCapability Int64ImageEXT (5016)）；之后恢复启用值，同一码流仍然编出。 */
static void
case_typed_i64_corpus(struct panvk_device *ldev,
                      const struct panvk_d3d12_binding_layouts *layouts)
{
   static const enum d3d12_dxil_corpus_id ids[] = {
      D3D12_DXIL_CORPUS_SM66_TYPED_I64_TEX2D,
      D3D12_DXIL_CORPUS_SM66_TYPED_I64_TEX2DARRAY,
      D3D12_DXIL_CORPUS_SM66_TYPED_I64_TEX3D,
      D3D12_DXIL_CORPUS_SM66_TYPED_I64_BUF,
      D3D12_DXIL_CORPUS_SM66_TYPED_I64_CMPXCHG,
   };
   const struct d3d12_dxil_corpus_entry *tex2d =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM66_TYPED_I64_TEX2D];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   const struct d3d12_root_signature *rs;
   unsigned i;

   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "shader caps read from the internal logical device for the typed "
         "64-bit atomic corpus");
   CHECK(caps.shader_image_int64_atomics,
         "the internal device enables 64-bit image atomics for typed UAVs");

   /* 五份的资源是 u0 的类型化 UAV，比较交换一份另有 u1 的原始 UAV：一张 UAV 表
    * 覆盖 u0～u1。 */
   range_init(&range, D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 2);
   table_param(&params[0], &range, 1);
   rs = rsig_create(params, 1, NULL, 0);
   CHECK(rs != NULL, "root signature for the typed 64-bit atomic corpus "
                     "created");
   if (rs == NULL)
      return;

   for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[ids[i]];
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      const char *reason;
      char what[160];

      memset(&out, 0, sizeof(out));
      reason = d3d12_dxil_program_read(e->code, e->size,
                                       D3D12_DXIL_SHADER_COMPUTE, zero_hash,
                                       &prog);
      snprintf(what, sizeof(what), "%s program header read", e->name);
      CHECK(reason == NULL, what);
      if (reason == NULL)
         reason = d3d12_shader_dxil_translate_caps(&prog, rs, &caps, &out);
      snprintf(what, sizeof(what), "%s translated to SPIR-V", e->name);
      CHECK(reason == NULL && out.spirv != NULL, what);
      if (reason != NULL)
         printf("  info %s: %s\n", e->name, reason);
      if (reason == NULL && out.spirv != NULL) {
         const bool cap = spirv_declares_capability(
            out.spirv, out.spirv_size, SpvCapabilityInt64ImageEXT);
         const bool fmt = spirv_declares_image_format(
            out.spirv, out.spirv_size, SpvImageFormatR64ui);

         snprintf(what, sizeof(what),
                  "%s: SPIR-V declares Int64ImageEXT (%u) and an R64ui (%u) "
                  "image type",
                  e->name, (unsigned)SpvCapabilityInt64ImageEXT,
                  (unsigned)SpvImageFormatR64ui);
         CHECK(cap && fmt, what);
         printf("  info %s SPIR-V: %zu bytes, Int64ImageEXT %s, R64ui image "
                "%s\n",
                e->name, out.spirv_size, cap ? "yes" : "no",
                fmt ? "yes" : "no");
      }
      d3d12_shader_dxil_output_free(&out);

      compile_entry(ldev, layouts, e, zero_hash, rs, 0, &caps);
   }

   /* 不支持图像 64 位原子的设备：码流声明的 Int64ImageEXT 由
    * shaderImageInt64Atomics 打开（Vulkan 规范的 SPIR-V 能力表），启用值为假时
    * 编译入口按能力核对拒绝。 */
   {
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      struct panvk_d3d12_shader_info info;
      struct panvk_shader *shader = NULL;
      const bool saved = ldev->vk.enabled_features.shaderImageInt64Atomics;
      const char *reason;
      VkResult result;

      memset(&out, 0, sizeof(out));
      reason = d3d12_dxil_program_read(tex2d->code, tex2d->size,
                                       D3D12_DXIL_SHADER_COMPUTE, zero_hash,
                                       &prog);
      if (reason == NULL)
         reason = d3d12_shader_dxil_translate_caps(&prog, rs, &caps, &out);
      CHECK(reason == NULL && out.spirv != NULL,
            "sm66_typed_i64_tex2d translated for the disabled-feature case");
      if (reason == NULL && out.spirv != NULL) {
         ldev->vk.enabled_features.shaderImageInt64Atomics = false;
         memset(&info, 0, sizeof(info));
         result = panvk_d3d12_internal_shader_compile(
            ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size,
            "main", layouts, 0, false, &shader, &info);
         ldev->vk.enabled_features.shaderImageInt64Atomics = saved;
         CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && shader == NULL,
               "without shaderImageInt64Atomics the typed 64-bit atomic "
               "module is rejected with VK_ERROR_FEATURE_NOT_PRESENT and no "
               "object");
         printf("  info sm66_typed_i64_tex2d with shaderImageInt64Atomics "
                "disabled: VkResult %d\n",
                (int)result);
         if (shader != NULL) {
            panvk_d3d12_internal_shader_destroy(ldev, shader);
            shader = NULL;
         }

         /* 恢复启用值之后同一码流仍然编出：上面的拒绝只来自这一项特性。 */
         memset(&info, 0, sizeof(info));
         result = panvk_d3d12_internal_shader_compile(
            ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size,
            "main", layouts, 0, false, &shader, &info);
         CHECK(result == VK_SUCCESS && shader != NULL && info.binary_size > 0,
               "with shaderImageInt64Atomics restored the same module "
               "compiles to a non-empty Mali binary");
         if (shader != NULL)
            panvk_d3d12_internal_shader_destroy(ldev, shader);
      }
      d3d12_shader_dxil_output_free(&out);
   }
   rsig_destroy();
}

/* 序列化往返（模块文档 docs/d3d12/cache/shader-cache/）：cs_empty 编出的着色器经
 * PanVK 一侧的序列化入口写出运行时的字节（头 80 字节：魔数 MesaVkShaderBin、
 * driverID、shaderBinaryUUID、版本、长度、SHA1；后面是阶段号、编译环境与各变体）。
 * 读回的对象再序列化一次，字节与第一次相同——说明读回时写出的每一项都填了回去。
 * 末尾截掉 1 字节的输入按运行时的头里的长度核对失败（VK_ERROR_INCOMPATIBLE_
 * SHADER_BINARY_EXT），长度 0 的输入在入口自己那里就被拒绝；两次都不交出对象、
 * 不崩溃。只量长度的定长 blob 也拒一次，长度不动。 */
/* 用例 12 的记录型 sink：数三个回调各被调了几次，记 assembly 收到空的次数与
 * 文本的总字节数。 */
struct capture_comment_record {
   unsigned stages;
   unsigned stats;
   unsigned assemblies;
   unsigned assembly_null;
   size_t assembly_bytes;
};

static void
capture_comment_stage(void *context, const char *name, uint64_t hash)
{
   (void)name;
   (void)hash;
   ((struct capture_comment_record *)context)->stages++;
}

static void
capture_comment_stat(void *context, const char *name, const char *value)
{
   (void)name;
   (void)value;
   ((struct capture_comment_record *)context)->stats++;
}

static void
capture_comment_assembly(void *context, const char *text)
{
   struct capture_comment_record *rec = context;

   rec->assemblies++;
   if (text == NULL)
      rec->assembly_null++;
   else
      rec->assembly_bytes += strlen(text);
}

/* 用例 12：同一条 cs_wave 的 SPIR-V 以 capture_ir 为假、为真各编一次，经管线一节
 * 的 describe 取回：为假时 assembly 收到 NULL，为真时收到非空文本。 */
static void
case_capture_ir_describe(struct panvk_device *ldev,
                         const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct d3d12_dxil_corpus_entry *e =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_WAVE];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   const struct d3d12_root_signature *rs;
   struct d3d12_root_signature_layout layout;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;
   unsigned pass;

   memset(&out, 0, sizeof(out));
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   rs = rsig_create(params, 1, NULL, 0);
   CHECK(rs != NULL, "root signature created for the capture_ir case");
   if (rs == NULL)
      return;
   memset(&layout, 0, sizeof(layout));
   d3d12_root_signature_get_layout(rs, &layout);

   reason = d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                    zero_hash, &prog);
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate_caps(&prog, rs, NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL,
         "cs_wave translated to SPIR-V for the capture_ir case");
   if (reason != NULL || out.spirv == NULL)
      goto done;

   for (pass = 0; pass < 2; pass++) {
      const bool capture_ir = pass == 1;
      struct panvk_shader *shader = NULL;
      struct panvk_d3d12_shader_info info;
      struct capture_comment_record rec;
      struct panvk_d3d12_comment_stage stage;
      struct panvk_d3d12_comment_pipeline pipeline;
      struct panvk_d3d12_comment_sink sink;
      VkResult result;

      memset(&info, 0, sizeof(info));
      memset(&rec, 0, sizeof(rec));
      result = panvk_d3d12_internal_shader_compile(
         ldev, VK_SHADER_STAGE_COMPUTE_BIT, out.spirv, out.spirv_size, "main",
         layouts, layout.push_constant_dwords * 4u, capture_ir, &shader, &info);
      CHECK(result == VK_SUCCESS && shader != NULL && info.binary_size > 0,
            capture_ir ? "cs_wave compiles with capture_ir true"
                       : "cs_wave compiles with capture_ir false");
      if (result != VK_SUCCESS || shader == NULL)
         continue;

      stage.name = "compute";
      stage.hash = 0x0123456789abcdefull;
      stage.shader = shader;
      pipeline.stage_count = 1;
      pipeline.stages = &stage;
      sink.context = &rec;
      sink.stage = capture_comment_stage;
      sink.stat = capture_comment_stat;
      sink.assembly = capture_comment_assembly;
      result = panvk_d3d12_internal_pipeline_describe(ldev, &pipeline, &sink);
      CHECK(result == VK_SUCCESS && rec.stages == 1 && rec.stats > 0 &&
               rec.assemblies == 1,
            "pipeline describe reports one stage with statistics and one "
            "assembly callback");
      if (capture_ir) {
         CHECK(rec.assembly_null == 0 && rec.assembly_bytes > 0,
               "capture_ir true: the assembly callback receives non-empty "
               "text");
      } else {
         CHECK(rec.assembly_null == 1 && rec.assembly_bytes == 0,
               "capture_ir false: the assembly callback receives NULL");
      }
      printf("  info capture_ir %s: binary %u bytes, %u statistics, %u "
             "assembly bytes\n",
             capture_ir ? "true" : "false", info.binary_size, rec.stats,
             (unsigned)rec.assembly_bytes);
      panvk_d3d12_internal_shader_destroy(ldev, shader);
   }

done:
   d3d12_shader_dxil_output_free(&out);
   rsig_destroy();
}

static void
case_serialize_round_trip(struct panvk_device *ldev,
                          const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output dxil_out;
   struct panvk_d3d12_shader_info info;
   struct panvk_shader *shader = NULL;
   struct panvk_shader *read_back = NULL;
   struct blob first, second;
   const char *reason;
   VkResult result;

   memset(&dxil_out, 0, sizeof(dxil_out));
   memset(&info, 0, sizeof(info));
   blob_init(&first);
   blob_init(&second);

   reason = d3d12_dxil_program_read(cs->code, cs->size,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &prog);
   CHECK(reason == NULL, "cs_empty program header read");
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate(&prog, NULL, &dxil_out);
   CHECK(reason == NULL && dxil_out.spirv != NULL, "cs_empty translated to SPIR-V");
   if (reason != NULL || dxil_out.spirv == NULL) {
      d3d12_shader_dxil_output_free(&dxil_out);
      goto done;
   }

   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, dxil_out.spirv, dxil_out.spirv_size,
      "main", layouts, 0, false, &shader, &info);
   CHECK(result == VK_SUCCESS && shader != NULL,
         "cs_empty compiled to a PanVK shader object");
   d3d12_shader_dxil_output_free(&dxil_out);
   if (result != VK_SUCCESS || shader == NULL)
      goto done;

   /* 参数：空设备、空着色器、空 blob 各拒一次，blob 的长度都不动。 */
   result = panvk_d3d12_shader_serialize(NULL, shader, &first);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && first.size == 0,
         "serialize rejects a null device");
   result = panvk_d3d12_shader_serialize(ldev, NULL, &first);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && first.size == 0,
         "serialize rejects a null shader");
   result = panvk_d3d12_shader_serialize(ldev, shader, NULL);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "serialize rejects a null blob");

   /* 只量长度的定长 blob（数据指针为空）：没有地方可写，按失败处理，blob 的
    * 长度不动（入口在留出空间之前就拒绝，进来是什么长度就是什么长度）。 */
   {
      struct blob measure;

      blob_init_fixed(&measure, NULL, SIZE_MAX);
      result = panvk_d3d12_shader_serialize(ldev, shader, &measure);
      CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY && measure.size == 0,
            "serialize rejects a measure-only fixed blob and leaves its size");
      blob_finish(&measure);
   }

   result = panvk_d3d12_shader_serialize(ldev, shader, &first);
   CHECK(result == VK_SUCCESS && first.size > 0,
         "the compiled shader serializes to bytes");
   /* 运行时的头 80 字节之后还有阶段号、编译环境与变体：整份不会只剩个头。 */
   CHECK(first.size > 80,
         "the serialized bytes carry more than the runtime header");
   if (result != VK_SUCCESS || first.size <= 80)
      goto done;

   result = panvk_d3d12_shader_deserialize(ldev, first.data, first.size,
                                           &read_back);
   CHECK(result == VK_SUCCESS && read_back != NULL,
         "the serialized bytes read back to a new shader object");
   if (result != VK_SUCCESS || read_back == NULL) {
      read_back = NULL;
      goto done;
   }

   result = panvk_d3d12_shader_serialize(ldev, read_back, &second);
   CHECK(result == VK_SUCCESS && second.size == first.size &&
            memcmp(second.data, first.data, first.size) == 0,
         "the read-back shader serializes to the same bytes");
   panvk_d3d12_internal_shader_destroy(ldev, read_back);
   read_back = NULL;

   /* 末尾截掉 1 字节：运行时的头里记着长度，长度与码流不符即回
    * VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT（SHA1 与头里的魔数、UUID、版本都对得
    * 上，另三项不符时也是这一码），不往下读、不交出对象。 */
   result = panvk_d3d12_shader_deserialize(ldev, first.data, first.size - 1,
                                           &read_back);
   CHECK(result == VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT &&
            read_back == NULL,
         "a binary cut by one byte is rejected with "
         "VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT");

   result = panvk_d3d12_shader_deserialize(ldev, first.data, 0, &read_back);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && read_back == NULL,
         "an empty binary is rejected without an object");

done:
   if (read_back != NULL)
      panvk_d3d12_internal_shader_destroy(ldev, read_back);
   if (shader != NULL)
      panvk_d3d12_internal_shader_destroy(ldev, shader);
   blob_finish(&first);
   blob_finish(&second);
}

int
main(void)
{
   struct panvk_instance *instance = NULL;
   struct panvk_physical_device *phys = NULL;
   struct panvk_device *ldev = NULL;
   struct panvk_d3d12_binding_layouts layouts;
   struct pan_kmod_dev *preset;
   VkResult result;

   memset(&layouts, 0, sizeof(layouts));
   d3d12_log_set_sink(log_discard, NULL);
   d3d12_fake_backend_install();
   d3d12_fake_backend_set_writable_mapping(1);
   d3d12_fake_kmod_init(&fk);
   fk.props = true;

   printf("D12-DXIL-LOWER: binding layouts and shader compile on the internal "
          "logical device\n");

   preset = d3d12_fake_kmod_build_dev(&fk, &fk.full_xport);
   CHECK(preset != NULL, "preset kmod device with real DEV_QUERY replies");
   if (preset == NULL)
      goto out;

   result = panvk_d3d12_internal_instance_create(&instance);
   CHECK(result == VK_SUCCESS && instance != NULL, "internal instance created");
   if (instance == NULL)
      goto out;

   result = panvk_d3d12_internal_physical_device_create(instance, preset, &phys);
   CHECK(result == VK_SUCCESS && phys != NULL, "internal physical device built");
   if (phys == NULL)
      goto out;

   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   CHECK(result == VK_SUCCESS && ldev != NULL, "internal logical device built");
   if (ldev == NULL)
      goto out;

   /* 1. 四套布局：第 0 套的 1,000,000 个可变类型描述符由 PanVK 的
    *    GetDescriptorSetLayoutSupport 核对，建成功即表示被接受。 */
   result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
   CHECK(result == VK_SUCCESS && layouts_built(&layouts),
         "four binding layouts created: 1,000,000 mutable heap slots, "
         "4080 samplers, one SSBO, 2032 static sampler slots");
   printf("  info layouts: heap %s, samplers %s, auxiliary %s, static %s\n",
          layouts.set_layouts[0] != VK_NULL_HANDLE ? "built" : "missing",
          layouts.set_layouts[1] != VK_NULL_HANDLE ? "built" : "missing",
          layouts.set_layouts[2] != VK_NULL_HANDLE ? "built" : "missing",
          layouts.set_layouts[3] != VK_NULL_HANDLE ? "built" : "missing");
   if (result != VK_SUCCESS)
      goto out;

   /* 1b. 第 3 套布局的绑定与描述符下标：每个绑定装 1 个采样器，绑定 i 的描述符
    *     下标是 i——描述符下标按绑定次序累加（panvk_vX_descriptor_set_layout.c
    *     的 desc_idx），单个采样器的 stride 是 1（panvk_get_desc_stride），一个
    *     描述符 32 字节（PANVK_DESCRIPTOR_SIZE），绑定 i 的描述符因此在集合内存
    *     的第 i × 32 字节。读的是布局结构，集合本身由建集合一侧建立。 */
   {
      const struct panvk_descriptor_set_layout *s3 =
         to_panvk_descriptor_set_layout(
            vk_descriptor_set_layout_from_handle(layouts.set_layouts[3]));
      bool idx_ok = s3 != NULL && s3->binding_count == 2032 &&
                    s3->desc_count == 2032;

      CHECK(idx_ok, "the static sampler layout holds 2032 bindings and "
                    "2032 descriptors");
      CHECK(PANVK_DESCRIPTOR_SIZE == 32, "one PanVK descriptor is 32 bytes");
      if (idx_ok) {
         for (uint32_t i = 0; i < s3->binding_count; i++) {
            if (s3->bindings[i].type != VK_DESCRIPTOR_TYPE_SAMPLER ||
                s3->bindings[i].desc_count != 1 ||
                s3->bindings[i].desc_idx != i) {
               idx_ok = false;
               break;
            }
         }
         CHECK(idx_ok, "binding i holds one sampler at descriptor index i "
                       "(byte i x 32 in the set memory)");
         printf("  info static layout: bindings[0].desc_idx %u, "
                "bindings[2031].desc_idx %u\n",
                s3->bindings[0].desc_idx, s3->bindings[2031].desc_idx);
      }
   }

   /* 2. 两条空语料各译一次、编一次：不带根签名，二进制 0 字节。cs_entry_cs 的
    *    DXIL 入口名是 cs，编译入口按 SPIR-V 的 main 查找。 */
   compile_entry(ldev, &layouts,
                 &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY], zero_hash,
                 NULL, 1, NULL);
   compile_entry(ldev, &layouts,
                 &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ENTRY_CS], board_hash,
                 NULL, 1, NULL);

   /* 3. 带资源的语料各配一个覆盖它的根签名，编成非空的 Mali 二进制。 */
   {
      D3D12DDI_ROOT_PARAMETER_0013 params[2];
      D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];

      /* 根 UAV：cs_root_uav_raw 写 u0。 */
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      compile_with_root(ldev, &layouts,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW],
                        zero_hash, params, 1);

      /* 根 CBV 加根 UAV：cs_root_cbv 读 b0、写 u0。 */
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 0);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      compile_with_root(ldev, &layouts,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CBV],
                        zero_hash, params, 2);

      /* 根常量加根 UAV：cs_root_constants 读 b0 的四个字、写 u0。 */
      root_constants_param(&params[0], 0, 0, 4);
      root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      compile_with_root(
         ldev, &layouts, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS],
         zero_hash, params, 2);

      /* 表里的结构化 SRV t0 与原始 UAV u0：一张表两个范围。 */
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
      range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
      table_param(&params[0], ranges, 2);
      compile_with_root(
         ldev, &layouts, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED],
         zero_hash, params, 1);

      /* 表里的原始 UAV u0。 */
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
      table_param(&params[0], ranges, 1);
      compile_with_root(ldev, &layouts,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_RAW],
                        zero_hash, params, 1);

      /* 表里的类型化 UAV u0。 */
      compile_with_root(ldev, &layouts,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_TYPED],
                        zero_hash, params, 1);

      /* 表里的结构化 UAV u0，带计数器（IncrementCounter）：计数器地址从辅助
       * 数组（第 2 套 0 号）的 16～23 字节读，偏移从同一下标的 8～15 字节读。 */
      compile_with_root(ldev, &layouts,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_COUNTER],
                        zero_hash, params, 1);

      /* space0 的原始 UAV u0 与 space1 的无界 SRV t0；无界范围排在最后。 */
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
      range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 1,
                 D3D12_RSIG_APPEND);
      table_param(&params[0], ranges, 2);
      compile_with_root(
         ldev, &layouts, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_UNBOUNDED],
         zero_hash, params, 1);

      /* 波操作：cs_wave 写 u0，工作组 8×8×1。 */
      root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
      compile_with_root(ldev, &layouts,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_WAVE],
                        zero_hash, params, 1);

      /* 64 位整数：cs_int64 的加、乘与移位读 u0、写 u0，工作组 1×1×1。 */
      compile_with_root(ldev, &layouts,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_INT64],
                        zero_hash, params, 1);

      /* 静态采样器：cs_static_sample 的纹理 t0 经描述符表进第 0 套堆，采样器 s0
       * 按静态采样器先于表匹配，进第 3 套的绑定 0（序号 0）。采样结果写回 u0。
       * 限制：开发板尚无实测的静态采样器参数，这里按 DDI 头的枚举给一组常用的
       * 线性采样取值（可见性 ALL；Flags 为 NONE）。 */
      static const D3D12DDI_STATIC_SAMPLER_0100 static_sampler = {
         .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR,
         .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
         .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
         .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
         .MipLODBias = 0.0f,
         .MaxAnisotropy = 1,
         .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER,
         .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
         .MinLOD = 0.0f,
         .MaxLOD = 3.402823466e+38f, /* d3d12.h 的 D3D12_FLOAT32_MAX。 */
         .ShaderRegister = 0,
         .RegisterSpace = 0,
         .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
         .Flags = D3D12DDI_SAMPLER_FLAG_NONE,
      };
      range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
      range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
      table_param(&params[0], ranges, 2);
      {
         const struct d3d12_root_signature *rs =
            rsig_create(params, 1, &static_sampler, 1);

         CHECK(rs != NULL,
               "root signature with one static sampler created");
         if (rs != NULL) {
            compile_entry(ldev, &layouts,
                          &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_STATIC_SAMPLE],
                          zero_hash, rs, 0, NULL);
            rsig_destroy();
         }
      }
   }

   /* 3. 参数不合法：在进编译器之前拒绝。 */
   {
      struct panvk_shader *shader = NULL;
      struct panvk_d3d12_shader_info info;
      struct panvk_d3d12_binding_layouts bad;
      const uint32_t bad_spirv[5] = { 0xdeadbeefu, 0, 0, 0, 0 };

      memset(&info, 0, sizeof(info));
      memset(&bad, 0, sizeof(bad));

      result = panvk_d3d12_internal_binding_layouts_create(NULL, &bad);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "binding layouts create rejects a null device");

      result = panvk_d3d12_internal_binding_layouts_create(ldev, NULL);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "binding layouts create rejects a null output");

      result = panvk_d3d12_internal_shader_compile(
         NULL, VK_SHADER_STAGE_COMPUTE_BIT, bad_spirv, sizeof(bad_spirv),
         "main", &layouts, 0, false, &shader, &info);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED && shader == NULL,
            "null device rejected before the compiler");

      result = panvk_d3d12_internal_shader_compile(
         ldev, VK_SHADER_STAGE_COMPUTE_BIT, bad_spirv, sizeof(bad_spirv),
         "main", NULL, 0, false, &shader, &info);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED && shader == NULL,
            "null binding layouts rejected before the compiler");

      /* 三个句柄全空的结构同样不合法：与缺一套同理，在进编译器之前拒绝。
       * 这里的 bad 还是上面的全零结构，没有被任何一次调用写过。 */
      result = panvk_d3d12_internal_shader_compile(
         ldev, VK_SHADER_STAGE_COMPUTE_BIT, bad_spirv, sizeof(bad_spirv),
         "main", &bad, 0, false, &shader, &info);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED && shader == NULL,
            "all-empty binding layouts rejected before the compiler");

      /* 四套里缺一套也拒绝：编译按四套算描述符集的信息，缺一套会读到空指针。 */
      bad = layouts;
      bad.set_layouts[2] = VK_NULL_HANDLE;
      result = panvk_d3d12_internal_shader_compile(
         ldev, VK_SHADER_STAGE_COMPUTE_BIT, bad_spirv, sizeof(bad_spirv),
         "main", &bad, 0, false, &shader, &info);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED && shader == NULL,
            "incomplete binding layouts rejected before the compiler");

      /* 第 3 套缺也拒绝：静态采样器那一套同样是四套之一。 */
      bad = layouts;
      bad.set_layouts[3] = VK_NULL_HANDLE;
      result = panvk_d3d12_internal_shader_compile(
         ldev, VK_SHADER_STAGE_COMPUTE_BIT, bad_spirv, sizeof(bad_spirv),
         "main", &bad, 0, false, &shader, &info);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED && shader == NULL,
            "incomplete binding layouts rejected before the compiler "
            "(static sampler set missing)");

      result = panvk_d3d12_internal_shader_compile(
         ldev, VK_SHADER_STAGE_VERTEX_BIT, bad_spirv, sizeof(bad_spirv),
         "main", &layouts, 0, false, &shader, &info);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED && shader == NULL,
            "non-compute stage rejected");

      result = panvk_d3d12_internal_shader_compile(
         ldev, VK_SHADER_STAGE_COMPUTE_BIT, bad_spirv, sizeof(bad_spirv),
         "main", &layouts, 0, false, &shader, &info);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED && shader == NULL,
            "SPIR-V without the magic word rejected");
   }

   /* 3b. 开发板的建管线状态路径：真的 PanVK 编译接入加公共的假 kmod 设备；
    *     最后一条绕过码流守卫，直接核对编译入口的解析失败不中断进程。 */
   pso_ldev = ldev;
   case_pso_path_board(D3D12_DXIL_CORPUS_CS_EMPTY, 888);
   case_pso_path_board(D3D12_DXIL_CORPUS_CS_ENTRY_CS, 884);
   case_pso_path_wrong_entry();
   case_gfx_bad_state();
   case_direct_wrong_entry(ldev, &layouts);
   /* 带 Clamp 参数的比较采样：能力检查因 MinLod 拒绝，先于能力矩阵调用，让
    * 拒绝行由真实语料写出。 */
   case_sm68_cmp_clamp_reject(ldev);
   case_unsupported_capability(ldev, &layouts);
   case_enabled_capability_matrix(ldev);

   /* 3c. 着色器模型 6.x 的语料：按内部设备启用的能力翻译并编译。 */
   case_sm6_corpus(ldev, &layouts);
   /* 3c2. 动态资源的四份语料：根签名带两个直接索引标志，资源取自堆本身。 */
   case_sm66_heap_corpus(ldev, &layouts);
    /* 3c3. 着色器模型 6.9 的三份语料：三份都编成 Mali 二进制；不启用长向量的
     *      内部设备上长向量被拒绝。 */
    case_sm69_corpus(phys, ldev, &layouts);
    /* 3c3b. 采样器反馈的计算语料与手写的 R64ui UAV 码流：两者都编成 Mali
     *      二进制，反馈纹理在 NIR 里是 R64_UINT 的图像变量与 64 位原子或。 */
    case_feedback_corpus(ldev, &layouts);
   /* 3c3c. 类型化资源上 64 位原子的五份语料：SPIR-V 是 R64ui 图像与
    *      Int64ImageEXT，经 PanVK 编成 Mali 二进制；关掉 shaderImageInt64Atomics
    *      时按能力核对拒绝。 */
   case_typed_i64_corpus(ldev, &layouts);
   /* 3c4. 开发板取回的 DirectML GEMM（SM 5 DXBC 与运行时转出的 DXIL 两份原件）
    *      经两个翻译入口译成 SPIR-V，再经 PanVK 编成 Mali 二进制。 */
   case_board_gemm(ldev, &layouts);

   /* 3d. 序列化往返：编出的着色器写出运行时的字节，读回后再写出同样的字节；
    *     末尾截掉 1 字节与长度 0 的输入都按未命中处理。 */
   case_serialize_round_trip(ldev, &layouts);

   /* 3e. 反汇编参数：capture_ir 为假时取回的段没有反汇编，为真时有。 */
   case_capture_ir_describe(ldev, &layouts);

   /* 4. 四套能拆，拆完句柄清空；再建一次仍然成功，重复操作不留状态。 */
   panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
   CHECK(layouts_cleared(&layouts), "destroy clears the four layout handles");
   result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
   CHECK(result == VK_SUCCESS && layouts_built(&layouts),
         "four binding layouts rebuilt after destroy");
   panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
   CHECK(layouts_cleared(&layouts), "rebuilt layouts destroyed");

out:
   d3d12_fake_rt_test_device_release();
   panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
   panvk_d3d12_internal_logical_device_destroy(ldev);
   panvk_d3d12_internal_physical_device_destroy(phys);
   panvk_d3d12_internal_instance_destroy(instance);

   /* 5. 内核分配没有泄漏：建了多少就销毁多少。 */
   CHECK(fk.allocs > 0, "compiling uploaded allocations through the transport");
   CHECK(fk.allocs == fk.alloc_frees,
         "transport allocation count equals free count after teardown");
   printf("  info transport allocations: %d created, %d destroyed\n",
          fk.allocs, fk.alloc_frees);

   printf("RESULT %s\n", failures == 0 ? "PASS" : "FAIL");
   return failures == 0 ? 0 : 1;
}
