/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-GSH-COMP、D12-DXIL-HOOK、D12-GSH-PSSV
 *
 * 图形各段编译的 PC 单测（meson test，只 x64 host）：在假 kmod 设备上建内部
 * 逻辑设备与四套描述符集布局，把图形语料经翻译入口译成 SPIR-V，再经
 * panvk_d3d12_internal_gfx_shader_compile 交给 PanVK 一起编译（必要时链接）。
 *
 * 覆盖：
 *   1. 同形顶点着色器单独编（开发板实测的内部顶点着色器是 vs_6_0、1064 字节、
 *      没有输入、一个 SV_Position 输出；语料里 dxc 编出的同形程序 1108 字节）。
 *      没有片元段，对应开发板运行时建的内部图形管线（拓扑为点、没有渲染目标、
 *      采样数 1）。核对两段输出、摘要的 has_fragment 与点大小一位。
 *   2. 顶点加常量颜色像素两段一起编：两段都在、链接位交给编译器、摘要给出两段
 *      的二进制字节数。管线状态取三角形拓扑、一个 R8G8B8A8_UNORM 渲染目标、
 *      采样数 1。
 *   3. 点图元变体：同一条顶点着色器按点与三角形两种拓扑各编一次，二进制字节数
 *      相同。点拓扑不改变编出的程序：点大小不在编译里补，PanVK 绘制点图元时按
 *      顶点段的 writes_point_size 判缺省值（为假时取 1.0）。
 *   3b. 带静态采样器的像素着色器：采样器按根签名的静态采样器进第 3 套的绑定
 *       0，纹理经描述符表进第 0 套堆，两段编出非空二进制。
 *   3c. 片元段的五项摘要（写深度、写模板、写覆盖、按采样执行、提前深度测试）：
 *       像素系统值的语料各编一次，五项与预期相同（写深度三种写法只置一位，
 *       读 SV_Coverage 的输入与 discard 不置一位）；只有顶点段时五项全假。
 *   3d. 写内存的两个阶段（D12-PSO-UAVS）：顶点段写 RWByteAddressBuffer 并做一次
 *       原子加，像素段写 RWTexture2D。摘要的顶点段写内存、软件变体、设备特性与
 *       片元段写内存四位各按预期；关掉 vertexPipelineStoresAndAtomics 的设备上
 *       写内存一位照实为真、特性一位为假、软件变体不编。
 *   3e. 填充模式：报告 fillModeNonSolid 的设备上，不写内存的顶点段在实心的管线
 *       状态下不编软件变体，线框时编一份。
 *   3f. 几何段（D12-GTS）：顶点、几何、片元三段一起编并链接，三个对象都非空；
 *       几何段用一份最小直通几何着色器的 SPIR-V（文件内的
 *       gfx_gs_passthrough_spirv）。几何段为空时与当前实现一致：上面的两段用例各编
 *       一次。报告里没有 geometryShader 的设备上同一组三段按能力拒绝
 *       （VK_ERROR_FEATURE_NOT_PRESENT），不交对象。
 *   3g. 外壳与域两段（D12-GTS-TESS）：顶点、外壳、域、片元四段一起编并链接，
 *       四个对象都非空，拓扑是补丁列表；再加几何段编五段。外壳用四边形域的
 *       4 进 4 出一份（整数划分、顺时针三角；SPIR-V 输入在
 *       d3d12_tess_spirv.h，划分与绕向按 GLSL 写在域段，编译把两段的执行模式
 *       取并集），核对域段变体的细分信息（四边形域、相等间隔即整数划分、
 *       顺时针）与外壳变体记下的输出控制点数 4。一份输出 0 个控制点的外壳
 *       （hs_cp0，OutputVertices 补成 0）编得出，编出的对象记 1（入口在译成
 *       NIR 之后改为 1，控制点阶段不写输出）。只给外壳或只给域一段按参数
 *       拒绝；报告里没有 tessellationShader 的设备上同一组四段按能力拒绝。
 *   3h. 细分之后的图元号：用 vkgeom 细分组的着色器（d3d12_tess_primid_spirv.h）
 *       编顶点、外壳、域、片元四段。片元段读 gl_PrimitiveID 时域段的硬件变体
 *       写补丁号（outputs_written 带 PRIMITIVE_ID 一位，片元段摘要的
 *       reads_primitive_id 为真）；片元段不读时不写，域段二进制打印字节数与
 *       散列供改动前后比对；没有片元段时按读处理，写补丁号并编过后端。补丁号的
 *       写与位置的写落在同一个驱动位置时，后端把两条并成一条四分量写，在
 *       PRIMITIVE_ID 输出写的断言上中止进程，这一项编得过即说明两条不同槽。
 *   3i. 流输出表（D12-GTS-SO）：前端换好的表交给编译入口之后，最后一个光栅化前的
 *       阶段（这里是顶点段）挂出 nir_xfb_info，摘要的流输出表项数与表相同，顶点段
 *       多编一份软件变体；不带表时两条路径都表明没有流输出。构建函数另外按下文
 *       三个用例的项、缓冲、流、步长直接核对，
 *       并核未写的输出被丢项、NIR 已带流输出信息与裁剪个数不符两处被拒绝。同一张
 *       表交给细分四段时施加在域段（有域段而没有几何段）：域段挂一个流输出输出，
 *       摘要的项数为 1，顶点段不带流输出。
 *   3j. 视图实例化按视图选视口（D12-X12-VINST）：管线状态的视口表让每个视图带自己
 *       的视口号。四个输入（单视图、两个视图没有视口表、探针 vinst_vp 的管线状态、
 *       同两个视图视口表反过来）各按生产入口（d3d12_shader_panvk.c 交给 PanVK 的
 *       视图掩码与两条特化常量）编两遍。设备不按视图取视口号时（Vulkan 驱动建的
 *       设备）视口变换读 0 号视口的系统值，顶点二进制与加这一项之前逐字节相同；
 *       按视图取时（D3D12 的内部设备）视口表非 0 的两个输入改读视口数组，两个方向
 *       相反的视口表编出的二进制不同。
 *   3k. 深度范围测试的片元序言（D12-ADV）：常量颜色像素在 depth_bounds 为真、采样数
 *       1 时加一次深度输入附件读（不带 InputAttachmentIndex 的 SUBPASS 图像，结果
 *       为 float）与一次 demote；采样数 4 时四次 SUBPASS_MS 读、新写一份覆盖掩码并
 *       在另一次 demote，摘要的 outputs_written 含覆盖掩码；写 SV_Coverage 的像素
 *       把原值改成 iand；[earlydepthstencil] 的像素在深度写打开时摘要去掉提前深度
 *       测试并把去掉一位记真，深度写关闭与 depth_bounds 为假时保留；没有像素着色器
 *       时补编一份只有序言的空片元着色器（摘要 has_fragment 为真、三项全假）；采样数
 *       1 与 4 的整条编译各成功一次。
 *   3l. 深度范围变体不引用描述符集：输入附件的静态目标按映射的各种取值（D3D12
 *       编译入口给的映射、"不用"与"不带下标"两个特殊取值）各查一次；开发板实测
 *       的深度范围管线状态（Z32_FLOAT、单采样、深度写关、常量颜色像素）与多重
 *       采样 4、没有像素着色器两组整条编译，编出的片元变体用到的集为空、与同一
 *       输入不开深度范围时相同，input_attachment_read 的第 0 位为 1（深度读的
 *       记账还在）；不开深度范围的对照变体不读输入附件、不引用描述符集。
 *   3m. 16 位运算的语料六份（fp16_*）：按内部设备的着色器能力翻译（与生产路径
 *       相同，原生 16 位选项打开），SPIR-V 声明 Float16 能力；min16float 与
 *       float16_t 两对顶点加像素各编一条管线，图像读改写的像素段配 gfx_vs_position
 *       编一条，计算的一份单独编，各段都编出非空的二进制。每个变体打印二进制的
 *       XXH64，与 PAN_NIR_DUMP_DIR 转储的文件名相同，统计脚本按它把语料名对上
 *       转储。
 *   3n. 图形阶段波操作的语料五份（sm60_wave_*）：按内部设备的着色器能力翻译，在
 *       真后端编出非空的 Mali 二进制。顶点段的两份（sm60_wave_vs 与写 UAV 的
 *       sm60_wave_vs_uav）与域段 sm60_wave_ds 的 uses_lane_ops 为真、带非空的软件
 *       变体，不带波操作的 gfx_vs_position 与 gfx_ds_tri_integer_cw 为假；外壳段
 *       sm60_wave_hs 编出非空二进制；几何段 sm60_wave_gs 从主 GS 向 rast 段每次
 *       调用转交 1 个字，gfx_gs_passthrough 转交 0 个字、主 GS 为空。几何链不可用的设备上
 *       （subgroupSupportedStages 不含顶点阶段等五项按 RK_VK_GS=0 的报告取）
 *       sm60_wave_vs 仍然编出、uses_lane_ops 为假、不编软件变体，降级原因一行
 *       全文只写一次，第二次编译只写计数（截获 stderr 核对）。各变体按
 *       "info wave binary" 打印 XXH64，与 PAN_NIR_DUMP_DIR 的转储对上。
 *   3o. 16 位 mediump varying 与两段配对：fp16_vs_min16 分别与 fp16_ps_min16、
 *       fp16_ps_float 一起编，前一对的 COLOR0 槽两段都是 16 位、后一对都是 32 位；
 *       交叉配对按着色器缓存的判定都是 SLOT_WIDTH（case_vary16_pairing）。不降的
 *       三种情形各编一例：fp16_vs_min16 不带像素段单独编，各变体的二进制与配
 *       fp16_ps_float 时相同；批里有几何段 fp16_gs_min16 时两段都没有 16 位槽；
 *       fp16_vs_min16_uv 配 fp16_ps_min16_uv 时，当采样坐标的 TEXCOORD0 与按
 *       noperspective 插值读的 COLOR1 保持 32 位，只有 COLOR0 是 16 位。
 *   4. 参数与状态不合法在进编译器之前拒绝：空设备、空或缺少一套的布局、空状态、
 *      空顶点码流、片元段的两项只给一项、没有细分段时的补片拓扑、渲染目标
 *      个数超过 8、采样数 32；渲染目标格式为 VK_FORMAT_UNDEFINED（空附件）与
 *      采样数 16 照编。
 *   5. 码流头不合法（魔数不符、字节数不是 4 的倍数）与码流截断（只留 SPIR-V 头、
 *      没有入口点）各拒绝一次；后者返回 VK_ERROR_UNKNOWN 且不中断进程。
 *   6. 拆掉编出的各段着色器、布局、逻辑设备、物理设备与实例之后，假传输的分配数与
 *      销毁数相等。
 *
 * 启用特性：带裁剪与剔除距离的顶点着色器（gfx_vs_clip）在启用
 * 特性传进编译之后，顶点编出的固定槽 varying 掩码含距离两个槽、距离个数各 1，
 * 与常量颜色像素链接时片元段的裁剪/剔除距离检查编进程序（can_discard 为真）；
 * 同样的两段编在报告里没有这两项特性的设备上时片元段没有检查（can_discard 为
 * 假），差距只来自启用特性。
 *
 * 图形 SPIR-V 用翻译入口现译：顶点与像素各一份，位置号用变体键的点/三角形
 * 两种取值。翻译入口的日志走丢弃钩子，不写真实日志文件。
 *
 * 末行 RESULT PASS，退出码非 0 表示失败。
 */

#include <io.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_cache_rules.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_gfx_shader_key.h"
#include "d3d12_root_signature.h"
#include "d3d12_log.h"
/* 视图实例化的两个特化常量号（D3D12_VINST_SPEC_ID_*）。 */
#include "d3d12_device.h"
#include "d3d12_shader_backend.h"
#include "d3d12_shader_dxil.h"
#include "d3d12_tess_primid_spirv.h"
#include "d3d12_tess_spirv.h"

#include "d3d12_fake_kmod.h"

/* 流输出表的用例手工造 NIR（nir_builder 与 glsl 类型），NIR 的编译选项取 PanVK
 * 按架构的那一份（pan_compiler.h）。nir_builder.h 的 nir_build_deref_follower 在
 * clang-cl 的 -Wmisleading-indentation 下报一条警告（上游代码，不改），包含它时关掉
 * 这一条，本测试仍按 0 警告编。 */
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#endif
#include "compiler/nir/nir_builder.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif
#include "compiler/nir/nir_xfb_info.h"
#include "compiler/nir/nir.h"
#include "util/blob.h"
#include "util/format/u_format.h"
#include "pan_compiler.h"

#include "panvk_d3d12.h"

/* 启用特性的差分要读物理设备的报告（supported_features）。 */
#include "panvk_physical_device.h"

/* 视图实例化的用例按设备的"按视图取视口号"一位各编一遍（panvk_device.h）。 */
#include "panvk_device.h"

/* 编出的变体与它的 pan_shader_info（固定槽 varying 掩码、距离个数、片元段的
 * can_discard）在 panvk_shader.h 里；该头不定义 PAN_ARCH 即报错，本测试与
 * panvk_d3d12_gfx_shader.c 同取 10（meson.build）。panvk_macros.h 要先于它：
 * panvk_shader.h 经 panvk_cmd_push_constant.h 用到 panvk_per_arch，而那个宏
 * 定义在 panvk_macros.h 里，libpanvk 的编译单元先包含它，本文件照做。 */
#include "panvk_macros.h"
#include "panvk_shader.h"

/* 16 位 mediump varying 的用例按驱动绘制时的同一取法算内部几何着色器的 16 位槽
 * 掩码（panvk_io16_slots_from_varyings）。 */
#include "panvk_io16.h"

/* 16 位语料的用例按 XXH64 打印各变体的二进制散列，与 PAN_NIR_DUMP_DIR 转储的
 * 文件名同一算法（pan_nir_dump.c）。xxhash 在 mesa 里只有头文件，照
 * panvk_vX_shader.c 的写法先定义 XXH_INLINE_ALL，把实现展开在本编译单元里。 */
#define XXH_INLINE_ALL
#include "util/xxhash.h"

/* 片元段的重心坐标降低探测（case_barycentrics）：复刻 panvk_vX_shader.c 的片元
 * 一支的次序，读 panvk_nir_lower_fs_bary.h 的入口。 */
#include "panvk_nir_lower_fs_bary.h"
#include "compiler/glsl_types.h"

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

/* 真的后端表（d3d12_device_panvk.c 定义）：只用来读内部设备的着色器能力。 */
extern const struct d3d12_device_backend d3d12_device_backend_panvk;

/* 编译入口把每图元像素输入标进像素段 NIR 的那一步（panvk_d3d12_gfx_shader.c）。
 * 内部接口头不声明它，单测直接调用来核对 NIR 变量上的 data.per_primitive：编译
 * 入口交回之后 NIR 已由 PanVK 的编译框架释放，只能在这一步上核对。 */
extern unsigned
panvk_d3d12_gfx_mark_primitive_inputs(
   struct nir_shader *frag,
   const struct panvk_d3d12_gfx_primitive_input *inputs, uint32_t count);

/* 图形语料没有实测的代码哈希（运行时总会交来 16 字节），传全 0。 */
static const unsigned char zero_hash[D3D12_DXIL_SHADER_HASH_BYTES] = { 0 };

static void
log_discard(const char *line, void *user)
{
   (void)line;
   (void)user;
}

/* ---- 静态采样器的根签名 ------------------------------------------------
 *
 * 一个静态采样器（s0、space0、可见性 ALL）与一张 SRV 表（t0）：gfx_ps_sampler
 * 的采样器按静态采样器先于表匹配，进第 3 套的绑定 0；纹理经表进第 0 套堆。
 * 静态采样器参数按 DDI 头的枚举给一组常用的线性
 * 采样取值（Flags 为 NONE，MaxLOD 用 D3D12_FLOAT32_MAX 的取值）。根签名建在与
 * 计算编译单测相同的小句柄上。 */
#define RSIG_PRIV_BYTES 8192

static union {
   unsigned char bytes[RSIG_PRIV_BYTES];
   void *p;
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

static const D3D12DDI_STATIC_SAMPLER_0100 gfx_static_sampler = {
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

static const struct d3d12_root_signature *
gfx_rsig_create(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   range.NumDescriptors = 1;
   range.BaseShaderRegister = 0;
   range.RegisterSpace = 0;
   range.Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range.OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(&param, 0, sizeof(param));
   param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param.DescriptorTable.NumDescriptorRanges = 1;
   param.DescriptorTable.pDescriptorRanges = &range;
   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 1;
   rs.pRootParameters = &param;
   rs.NumStaticSamplers = 1;
   rs.pStaticSamplers = &gfx_static_sampler;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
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
gfx_rsig_destroy(void)
{
   d3d12_root_signature_destroy(rsig_device(), rsig_handle());
}

/* ---- 写内存两个阶段的根签名 --------------------------------------------
 *
 * 一张 UAV 表（u0、space0、1 个描述符、可见性 ALL）：写内存的顶点与像素着色器
 * 各用一次。没有静态采样器，建立时不碰后端表的集合入口。根签名建在单独的小句柄
 * 上，与上面带静态采样器的那一份互不干扰。 */
static union {
   unsigned char bytes[RSIG_PRIV_BYTES];
   void *p;
} rsig_uav_priv;

static D3D12DDI_HROOTSIGNATURE
rsig_uav_handle(void)
{
   D3D12DDI_HROOTSIGNATURE hRootSignature;

   memset(&hRootSignature, 0, sizeof(hRootSignature));
   hRootSignature.pDrvPrivate = rsig_uav_priv.bytes;
   return hRootSignature;
}

static const struct d3d12_root_signature *
gfx_uav_rsig_create(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   D3D12DDI_ROOT_PARAMETER_0013 param;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   range.NumDescriptors = 1;
   range.BaseShaderRegister = 0;
   range.RegisterSpace = 0;
   range.Flags = D3D12DDI_DESCRIPTOR_RANGE_FLAG_0013_NONE;
   range.OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(&param, 0, sizeof(param));
   param.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   param.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   param.DescriptorTable.NumDescriptorRanges = 1;
   param.DescriptorTable.pDescriptorRanges = &range;
   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 1;
   rs.pRootParameters = &param;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   memset(rsig_uav_priv.bytes, 0x5a, sizeof(rsig_uav_priv.bytes));
   if (d3d12_root_signature_create(rsig_device(), &args, rsig_uav_handle()) !=
       S_OK)
      return NULL;
   return (const struct d3d12_root_signature *)rsig_uav_priv.bytes;
}

static void
gfx_uav_rsig_destroy(void)
{
   d3d12_root_signature_destroy(rsig_device(), rsig_uav_handle());
}

/* 采样器反馈的根签名：SRV 表 t0（配对的纹理）、UAV 表 u0（反馈纹理）与静态
 * 采样器 s0。反馈纹理与其它 UAV 纹理一样只能经描述符表进堆，因此 u0 不能写成
 * 根 UAV。 */
static const struct d3d12_root_signature *
gfx_feedback_rsig_create(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(ranges, 0, sizeof(ranges));
   ranges[0].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   ranges[0].NumDescriptors = 1;
   ranges[0].BaseShaderRegister = 0;
   ranges[0].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   ranges[1].RangeType = D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   ranges[1].NumDescriptors = 1;
   ranges[1].BaseShaderRegister = 0;
   ranges[1].OffsetInDescriptorsFromTableStart = D3D12_RSIG_APPEND;
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[0].DescriptorTable.NumDescriptorRanges = 1;
   params[0].DescriptorTable.pDescriptorRanges = &ranges[0];
   params[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[1].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   params[1].DescriptorTable.NumDescriptorRanges = 1;
   params[1].DescriptorTable.pDescriptorRanges = &ranges[1];
   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = 2;
   rs.pRootParameters = params;
   rs.NumStaticSamplers = 1;
   rs.pStaticSamplers = &gfx_static_sampler;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   memset(rsig_priv.bytes, 0x5a, sizeof(rsig_priv.bytes));
   if (d3d12_root_signature_create(rsig_device(), &args, rsig_handle()) != S_OK)
      return NULL;
   return (const struct d3d12_root_signature *)rsig_priv.bytes;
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

/* 最小几何着色器：把输入的三角形原样输出（输出顶点位置取 gl_in[] 的
 * gl_Position，输出拓扑三角形条带、最多 3 个顶点）。SPIR-V 由 Vulkan SDK
 * 1.4.363.0 的 glslangValidator 编出（-V --target-env vulkan1.1），再用
 * spirv-opt --strip-debug 去掉调试名，共 932 字节（233 个字）。GLSL 如下：
 *
 *   #version 450
 *   layout(triangles) in;
 *   layout(triangle_strip, max_vertices = 3) out;
 *   void main()
 *   {
 *      for (int i = 0; i < 3; i++) {
 *         gl_Position = gl_in[i].gl_Position;
 *         EmitVertex();
 *      }
 *      EndPrimitive();
 *   }
 *
 * 图形语料里还没有几何着色器（几何阶段由翻译库一侧补），本文件先用这一份。 */
static const uint32_t gfx_gs_passthrough_spirv[] = {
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

/* 一次图形翻译：读程序头、装变体键、经图形翻译入口译成 SPIR-V。失败时打印
 * 原因并计数。 */
static bool
gfx_translate(const struct d3d12_dxil_corpus_entry *e, unsigned stage,
              bool point_topology, const struct d3d12_root_signature *rs,
              struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program prog;
   struct d3d12_gfx_shader_key key;
   const char *reason;

   memset(out, 0, sizeof(*out));
   d3d12_gfx_shader_key_init(&key, stage, point_topology);

   reason = d3d12_dxil_program_read(e->code, e->size, e->kind, zero_hash, &prog);
   if (reason != NULL) {
      printf("  FAIL graphics corpus header read %s: %s\n", e->name, reason);
      failures++;
      return false;
   }

   /* 开发板实测的内部顶点着色器程序头是 vs_6_0（0x00010060）。语料里 dxc 编出
    * 的同形程序必须是同一个程序版本；6.8 的起点顶点号语料按 vs_6_8 编。 */
   if (stage == D3D12_GFX_SHADER_VERTEX &&
       strncmp(e->name, "sm68_", 5) != 0)
      CHECK(prog.program_version == 0x00010060u,
            "the vertex program version is the board's 0x00010060 (vs_6_0)");
   printf("  info %s: %u bytes, program version 0x%08x\n", e->name, e->size,
          prog.program_version);

   reason = d3d12_shader_dxil_translate_gfx(&prog, rs,
                                            key.dual_source_blending,
                                            key.sample_count, out);
   if (reason != NULL || out->spirv == NULL || out->entry_point == NULL) {
      printf("  FAIL translate_gfx %s: %s\n", e->name,
             reason != NULL ? reason : "(reason is NULL but no SPIR-V)");
      d3d12_shader_dxil_output_free(out);
      failures++;
      return false;
   }
   return true;
}

/* ---- 着色器缓存的两段配对 ---------------------------------------------- */

/* 同一次链接编出的顶点加像素段（没有外壳、域与几何段，即着色器缓存会存的那一
 * 类）都按着色器缓存存入时的同一条路取配对记录，再按两段都命中时的同一条路
 * 判相容：判定必须相容。核过的对数在 main 的末尾打印。 */
static unsigned pair_checked;

static bool
pair_interface(struct panvk_device *ldev, struct panvk_shader *vs,
               struct panvk_shader *ps, struct d3d12_cache_stage_interface *out)
{
   struct d3d12_device dev;

   memset(&dev, 0, sizeof(dev));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   memset(out, 0, sizeof(*out));
   return d3d12_device_backend_panvk.shader->gfx_shader_pair_interface(&dev, vs, ps,
                                                               out) == S_OK;
}

/* 存缓存时顶点段的配对记录：有片元段时种类 FIXED、掩码取片元段的，没有时种类
 * DYNAMIC（d3d12_pipeline_gfx.c 的存缓存一段同一取法）。 */
static struct d3d12_cache_pair_record
pair_record_of(const struct d3d12_cache_stage_interface *iface)
{
   struct d3d12_cache_pair_record record;

   record.kind = iface->has_pixel ? D3D12_CACHE_PAIR_VERTEX_FIXED
                                  : D3D12_CACHE_PAIR_VERTEX_DYNAMIC;
   record.noperspective = iface->has_pixel ? iface->pixel_noperspective : 0u;
   return record;
}

static void
pair_check_linked(struct panvk_device *ldev, struct panvk_shader *vs,
                  struct panvk_shader *ps, const char *name)
{
   struct d3d12_cache_stage_interface iface;
   struct d3d12_cache_pair_record record;
   struct d3d12_cache_pair_result r;
   char what[160];

   if (vs == NULL)
      return;
   snprintf(what, sizeof(what), "pair %s: the interface of the linked pair is "
            "readable", name);
   CHECK(pair_interface(ldev, vs, ps, &iface), what);
   record = pair_record_of(&iface);
   r = d3d12_cache_pair_check(&record, &iface);
   snprintf(what, sizeof(what), "pair %s: the pair compiled together is "
            "compatible (%s, slot %u, %u/%u)", name,
            d3d12_cache_pair_check_name(r.check), r.slot, r.vertex_value,
            r.pixel_value);
   CHECK(r.check == D3D12_CACHE_PAIR_OK, what);
   printf("  info pair %s: vertex writes 0x%08x, pixel reads 0x%08x, pixel "
          "noperspective 0x%x, record kind %u\n",
          name, iface.vertex_written, iface.pixel_read,
          iface.pixel_noperspective, record.kind);
   pair_checked++;
}

/* 从语料译出顶点与可选的片元段，连同给定的外壳与域、几何段码流（可为空）交给
 * 图形编译入口。entry 名一律用 SPIR-V 模块里的那个（翻译库发出码流时统一写成
 * main）。外壳与域的输出句柄可以为 NULL（不关心这两段的调用方）。xfb 是流输出表，
 * 没有流输出时传空。 */
static VkResult
gfx_compile_stages(const struct d3d12_dxil_corpus_entry *vs_entry,
                   const struct d3d12_dxil_corpus_entry *ps_entry,
                   bool point_topology,
                   const struct panvk_d3d12_gfx_state *state,
                   const struct panvk_d3d12_xfb_plan *xfb,
                   struct panvk_device *ldev,
                   const struct panvk_d3d12_binding_layouts *layouts,
                   const struct d3d12_root_signature *rs,
                   uint32_t push_constant_size, const void *hs_spirv,
                   size_t hs_spirv_size, const void *tes_spirv,
                   size_t tes_spirv_size, const void *gs_spirv,
                   size_t gs_spirv_size, struct panvk_shader **vs_out,
                   struct panvk_shader **hs_out, struct panvk_shader **tes_out,
                   struct panvk_shader **gs_out,
                   struct panvk_shader **ps_out,
                   struct panvk_d3d12_gfx_shader_info *info_out)
{
   struct d3d12_shader_dxil_output vs, ps;
   VkResult result;
   char what[96];

   *vs_out = NULL;
   *ps_out = NULL;
   if (gs_out != NULL)
      *gs_out = NULL;
   memset(info_out, 0, sizeof(*info_out));

   snprintf(what, sizeof(what), "graphics DXIL translated to SPIR-V: %s",
            vs_entry->name);
   if (!gfx_translate(vs_entry, D3D12_GFX_SHADER_VERTEX, point_topology, rs,
                      &vs)) {
      CHECK(false, what);
      return VK_ERROR_UNKNOWN;
   }
   CHECK(true, what);

   memset(&ps, 0, sizeof(ps));
   if (ps_entry != NULL) {
      snprintf(what, sizeof(what), "graphics DXIL translated to SPIR-V: %s",
               ps_entry->name);
      if (!gfx_translate(ps_entry, D3D12_GFX_SHADER_PIXEL, point_topology,
                         rs, &ps)) {
         CHECK(false, what);
         d3d12_shader_dxil_output_free(&vs);
         return VK_ERROR_UNKNOWN;
      }
      CHECK(true, what);
   }

   struct panvk_shader *hull_out = NULL;
   struct panvk_shader *domain_out = NULL;
   struct panvk_shader *geometry_out = NULL;

   result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
      vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL,
      0, NULL, hs_spirv, hs_spirv_size,
      hs_spirv != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, tes_spirv,
      tes_spirv_size,
      tes_spirv != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, gs_spirv,
      gs_spirv_size,
      gs_spirv != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, ps.spirv,
      ps.spirv_size,
      ps_entry != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, layouts,
      push_constant_size, state, xfb, 0, NULL, 0, NULL, false, vs_out, NULL, NULL,
      &hull_out, &domain_out, &geometry_out, ps_out, info_out);

   if (hs_out != NULL)
      *hs_out = hull_out;
   if (tes_out != NULL)
      *tes_out = domain_out;
   if (gs_out != NULL)
      *gs_out = geometry_out;

   /* 着色器缓存只存没有外壳、域、几何段与流输出的两段。 */
   if (result == VK_SUCCESS && hs_spirv == NULL && tes_spirv == NULL &&
       gs_spirv == NULL && xfb == NULL) {
      snprintf(what, sizeof(what), "%s+%s", vs_entry->name,
               ps_entry != NULL ? ps_entry->name : "(none)");
      pair_check_linked(ldev, *vs_out, *ps_out, what);
   }

   d3d12_shader_dxil_output_free(&vs);
   d3d12_shader_dxil_output_free(&ps);
   return result;
}

/* 两段与三段之外没有外壳、域与几何段时的入口：与没有细分、几何着色器时完全
 * 相同（交空码流）。 */
static VkResult
gfx_compile(const struct d3d12_dxil_corpus_entry *vs_entry,
            const struct d3d12_dxil_corpus_entry *ps_entry,
            bool point_topology, const struct panvk_d3d12_gfx_state *state,
            struct panvk_device *ldev,
            const struct panvk_d3d12_binding_layouts *layouts,
            const struct d3d12_root_signature *rs,
            uint32_t push_constant_size, struct panvk_shader **vs_out,
            struct panvk_shader **ps_out,
            struct panvk_d3d12_gfx_shader_info *info_out)
{
   return gfx_compile_stages(vs_entry, ps_entry, point_topology, state, NULL,
                             ldev, layouts, rs, push_constant_size, NULL, 0,
                             NULL, 0, NULL, 0, vs_out, NULL, NULL, NULL, ps_out,
                             info_out);
}

/* 销毁没有外壳、域与几何段的两个对象：单测里多数用例只编顶点与片元，其余
 * 三段按空指针交下去。 */
static void
gfx_shader_destroy(struct panvk_device *ldev, struct panvk_shader *vs,
                   struct panvk_shader *ps)
{
   panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, NULL, NULL,
      NULL, ps);
}

/* 直接交码流的编译（不译语料），没有外壳、域与几何段：拒绝用例按这一份签名
 * 逐项试参数。外壳、域与几何段的输出句柄是本函数内的局部量，不交回调用方。 */
static VkResult
gfx_compile_raw(struct panvk_device *ldev, const void *vs_spirv,
                size_t vs_spirv_size, const char *vs_entry,
                const void *ps_spirv, size_t ps_spirv_size,
                const char *ps_entry,
                const struct panvk_d3d12_binding_layouts *layouts,
                uint32_t push_constant_size,
                const struct panvk_d3d12_gfx_state *state,
                struct panvk_shader **out_vs, struct panvk_shader **out_ps,
                struct panvk_d3d12_gfx_shader_info *info_out)
{
   struct panvk_shader *hull_out = NULL;
   struct panvk_shader *domain_out = NULL;
   struct panvk_shader *geometry_out = NULL;

   return panvk_d3d12_internal_gfx_shader_compile(ldev, vs_spirv,
      vs_spirv_size, vs_entry, NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL,
      NULL, 0, NULL, NULL, 0, NULL, ps_spirv, ps_spirv_size, ps_entry, layouts,
      push_constant_size, state, NULL, 0, NULL, 0, NULL, false, out_vs, NULL, NULL,
      &hull_out, &domain_out, &geometry_out, out_ps, info_out);
}

/* 片元段的降低探测要用 nir_lower_io 的类型尺寸回调：与 panvk_vX_shader.c 的同名
 * 函数相同（每个 varying 占的属性槽数），测试里另起一个名字。 */
static int
bary_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 复刻片元段的降低次序（panvk_vX_shader.c 的片元一支：取两项输入、分配槽表、
 * 声明槽、分配驱动位置、nir_lower_io、最后换成 varying 读）并数降低后剩下的
 * 重心坐标读与按顶点读的条数。两项都应为 0：读重心坐标的片元段经降级后
 * 不再留下 load_barycentric_coord_*，按顶点读的 load_input_vertex 也换成平直读。
 * 返回假表示复刻没走通（SPIR-V 转 NIR 失败或槽不够），调用方按失败核对。 */
static bool
bary_lower_probe(struct panvk_device *ldev, const void *spirv, size_t size,
                 unsigned *bary_left, unsigned *per_vertex_left)
{
   struct nir_shader *nir = NULL;
   struct poly_bary_slots slots;
   unsigned missing = 0;
   bool reads;
   uint64_t per_vertex;

   *bary_left = 0;
   *per_vertex_left = 0;
   if (panvk_d3d12_shader_spirv_to_nir(
          ldev, VK_SHADER_STAGE_FRAGMENT_BIT, spirv, size,
          D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, &nir) != VK_SUCCESS ||
       nir == NULL)
      return false;

   reads = panvk_nir_fs_reads_bary(nir);
   per_vertex = panvk_nir_fs_per_vertex_slots(nir);
   if (!panvk_bary_assign_slots(0, 0, per_vertex, reads, &slots, &missing)) {
      ralloc_free(nir);
      return false;
   }
   if (reads || per_vertex != 0) {
      panvk_bary_declare_inputs(nir, &slots);
      nir_assign_io_var_locations(nir, nir_var_shader_in);
      NIR_PASS(_, nir, nir_lower_var_copies);
      NIR_PASS(_, nir, nir_lower_indirect_derefs_to_if_else_trees,
               nir_var_shader_in | nir_var_shader_out, UINT32_MAX);
      NIR_PASS(_, nir, nir_lower_io, nir_var_shader_in | nir_var_shader_out,
               bary_type_size,
               nir_lower_io_use_interpolated_input_intrinsics);
      (void)panvk_nir_lower_fs_bary(nir, &slots);
   }

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;

            if (instr->type != nir_instr_type_intrinsic)
               continue;
            intr = nir_instr_as_intrinsic(instr);
            switch (intr->intrinsic) {
            case nir_intrinsic_load_barycentric_coord_pixel:
            case nir_intrinsic_load_barycentric_coord_centroid:
            case nir_intrinsic_load_barycentric_coord_sample:
            case nir_intrinsic_load_barycentric_coord_at_sample:
            case nir_intrinsic_load_barycentric_coord_at_offset:
               (*bary_left)++;
               break;
            case nir_intrinsic_load_input_vertex:
            case nir_intrinsic_load_per_vertex_input:
               (*per_vertex_left)++;
               break;
            default:
               break;
            }
         }
      }
   }
   ralloc_free(nir);
   return true;
}

/* 开发板实测的内部图形管线：只有顶点着色器、没有渲染目标与深度、采样数 1、
 * 拓扑为点。这条管线必须编成，且编出的两段摘要里片元段为缺省。 */
static void
case_vertex_only(struct panvk_device *ldev,
                 const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
      .render_target_count = 0,
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   result = gfx_compile(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                        NULL, true, &state, ldev, layouts, NULL, 0, &vs,
                        &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL, "vertex-only pipeline compiles");
   if (result == VK_SUCCESS && vs != NULL) {
      CHECK(ps == NULL, "vertex-only pipeline hands out no fragment object");
      CHECK(!info.has_fragment, "vertex-only summary has no fragment stage");
      CHECK(info.stage_mask == 0x1fu,
            "a vertex pipeline binds descriptor sets and push constants to "
            "ALL_GRAPHICS (0x1f)");
      CHECK(info.fragment_binary_size == 0,
            "vertex-only summary reports a zero-byte fragment stage");
      CHECK(!info.vertex_writes_point_size,
            "the vertex stage does not write a point size");
      CHECK(!info.fragment_writes_depth && !info.fragment_writes_stencil &&
               !info.fragment_writes_coverage && !info.fragment_sample_shading &&
               !info.fragment_early_fragment_tests,
            "vertex-only summary has none of the fragment summary bits");
      printf("  info vertex-only: vertex binary %u bytes, shared %u bytes, "
             "fragment %s\n",
             info.vertex_binary_size, info.vertex_shared_size,
             info.has_fragment ? "present" : "absent");

      gfx_shader_destroy(ldev, vs, ps);
   }
}

/* 顶点加常量颜色像素：两段一起编并链接，摘要给出两段的二进制字节数。 */
static void
case_vertex_fragment(struct panvk_device *ldev,
                     const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   result = gfx_compile(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                        false, &state, ldev, layouts, NULL, 0, &vs, &ps,
                        &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "vertex and constant-color fragment compile and link together");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      CHECK(info.has_fragment, "linked summary has the fragment stage");
      CHECK(info.fragment_binary_size > 0,
            "the constant-color fragment compiles to a non-empty binary");
      CHECK(!info.vertex_writes_point_size,
            "the linked vertex stage does not write a point size");
      printf("  info vertex+fragment: vertex %u bytes, fragment %u bytes, "
             "shared %u/%u bytes\n",
             info.vertex_binary_size, info.fragment_binary_size,
             info.vertex_shared_size, info.fragment_shared_size);

      gfx_shader_destroy(ldev, vs, ps);
   }
}

/* 着色器模型 6.7 与 6.8 的图形语料：sm68_start_vs 读起点顶点号与起点实例号
 * （SV_StartVertexLocation 与 SV_StartInstanceLocation，翻译成 BaseVertex 与
 * BaseInstance 内建输入，模块声明 DrawParameters 能力），sm67_helper_ps 带
 * [WaveOpsIncludeHelperLanes] 并做四元组表决。两段拼成一条管线，经内部设备编出：
 * 能力检查不报缺项时编成，片元段写出非空的二进制。 */
static void
case_sm6_gfx_corpus(struct panvk_device *ldev,
                    const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R32G32_UINT },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   result = gfx_compile(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM68_START_VS],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_HELPER_PS], false, &state, ldev,
      layouts, NULL, 0, &vs, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "sm68_start_vs and sm67_helper_ps compile and link together");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      CHECK(info.has_fragment, "linked summary has the fragment stage");
      CHECK(info.vertex_binary_size > 0 && info.fragment_binary_size > 0,
            "both 6.7/6.8 programs compile to non-empty binaries");
      printf("  info sm6 graphics corpus: vertex %u bytes, fragment %u bytes\n",
             info.vertex_binary_size, info.fragment_binary_size);
      gfx_shader_destroy(ldev, vs, ps);
   }
}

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

/* 采样器反馈的像素语料（ps_feedback，SM 6.5）：读 t0 的纹理、按 TEXCOORD0 写
 * u0 的 MinMip 反馈纹理，并返回采样结果。反馈纹理在翻译库的码流里是声明
 * Int64ImageEXT 的 R64ui 存储图像（第 9 代起的设备报 VK_EXT_shader_image_atomic_
 * int64 与 shaderImageInt64Atomics），写入是一次 64 位整数原子或；驱动不改写
 * 图像格式，NIR 里是 R64_UINT 的图像变量。与 gfx_vs_interp_two 拼成一条管线：
 * 顶点段写 TEXCOORD0，片元段读它，两段经内部设备编成非空的二进制。 */
static void
case_ps_feedback(struct panvk_device *ldev,
                 const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   const struct d3d12_dxil_corpus_entry *ps_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_FEEDBACK];
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   const struct d3d12_root_signature *rs;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output vs, ps;
   struct nir_shader *nir = NULL;
   struct panvk_shader *out_vs = NULL, *out_hull = NULL, *out_domain = NULL,
                       *out_geometry = NULL, *out_ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   const char *reason;
   VkResult result;

   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "shader caps read from the internal logical device for the feedback "
         "pixel shader");
   CHECK(caps.shader_image_int64_atomics,
         "the internal device enables 64-bit image atomics: the feedback "
         "texture is an R64ui storage image");

   rs = gfx_feedback_rsig_create();
   CHECK(rs != NULL,
         "root signature with the SRV and UAV tables and the static sampler "
         "created for ps_feedback");
   if (rs == NULL)
      return;

   memset(&vs, 0, sizeof(vs));
   if (!gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO],
                      D3D12_GFX_SHADER_VERTEX, false, rs, &vs)) {
      gfx_rsig_destroy();
      return;
   }
   memset(&ps, 0, sizeof(ps));
   reason = d3d12_dxil_program_read(ps_entry->code, ps_entry->size,
                                    ps_entry->kind, zero_hash, &prog);
   CHECK(reason == NULL, "ps_feedback program header read");
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate_gfx_caps(&prog, rs, &caps, false, 1,
                                                    NULL, &ps);
   CHECK(reason == NULL && ps.spirv != NULL,
         "ps_feedback translated to SPIR-V with the device's shader caps");
   if (reason != NULL || ps.spirv == NULL) {
      printf("  info ps_feedback: %s\n",
             reason != NULL ? reason : "(reason is NULL but no SPIR-V)");
      d3d12_shader_dxil_output_free(&vs);
      gfx_rsig_destroy();
      return;
   }

   /* NIR 的形态：R64_UINT 的图像变量与 64 位整数原子或。 */
   result = panvk_d3d12_shader_spirv_to_nir(
      ldev, VK_SHADER_STAGE_FRAGMENT_BIT, ps.spirv, ps.spirv_size,
      D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, &nir);
   CHECK(result == VK_SUCCESS && nir != NULL, "ps_feedback translated to NIR");
   if (nir != NULL) {
      const unsigned images = nir_r64_image_count(nir);
      const unsigned ors = nir_64bit_image_or_count(nir);

      CHECK(images == 1,
            "the feedback texture stays one R64_UINT image variable");
      CHECK(ors >= 1, "each feedback write is a 64-bit image atomic or");
      printf("  info ps_feedback NIR: R64_UINT images %u, 64-bit image ors "
             "%u\n", images, ors);
      ralloc_free(nir);
   }

   memset(&info, 0, sizeof(info));
   result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
      vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL,
      0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, ps.spirv,
      ps.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state,
      NULL, 0, NULL, 0, NULL, false, &out_vs, NULL, NULL, &out_hull, &out_domain,
      &out_geometry, &out_ps, &info);
   CHECK(result == VK_SUCCESS && out_vs != NULL && out_ps != NULL,
         "the feedback pixel shader links and compiles with gfx_vs_interp_two");
   if (result == VK_SUCCESS && out_vs != NULL && out_ps != NULL) {
      CHECK(info.has_fragment, "linked summary has the fragment stage");
      CHECK(info.fragment_binary_size > 0,
            "the feedback pixel shader compiles to a non-empty binary");
      printf("  info ps_feedback: vertex %u bytes, fragment %u bytes\n",
             info.vertex_binary_size, info.fragment_binary_size);
      pair_check_linked(ldev, out_vs, out_ps, "gfx_vs_interp_two+ps_feedback");
   }
   if (out_vs != NULL || out_ps != NULL)
      panvk_d3d12_internal_gfx_shader_destroy(ldev, out_vs, NULL, NULL,
         out_hull, out_domain, out_geometry, out_ps);
   d3d12_shader_dxil_output_free(&vs);
   d3d12_shader_dxil_output_free(&ps);
   gfx_rsig_destroy();
}

/* ---- 16 位运算的语料 ---------------------------------------------------- */

/* SPIR-V 的 OpCapability（操作码 17）里有没有给定的能力。码流已由翻译库核过，
 * 这里只按字数前进；字数为 0 的指令说明码流坏了，停止并返回假。 */
static bool
spirv_has_capability(const void *spirv, size_t size, uint32_t capability)
{
   const uint32_t *w = spirv;
   const size_t count = size / 4;

   for (size_t i = 5; i < count;) {
      const uint32_t words = w[i] >> 16;
      const uint32_t op = w[i] & 0xffffu;

      if (words == 0)
         return false;
      if (op == 17u && i + 1 < count && w[i + 1] == capability)
         return true;
      i += words;
   }
   return false;
}

#define SPIRV_CAPABILITY_FLOAT16 9u

/* 按内部设备的着色器能力翻译一份语料：计算语料走计算入口，其余走图形入口（双源
 * 混合为假、采样数 1），与生产路径一样带能力。want_float16 为真时，翻译成功后核对
 * SPIR-V 声明 Float16：原生 16 位选项打开后 min16float 与 float16_t 都保持 16 位。
 * 不含 16 位运算的语料（fp16_ps_float）传假。 */
static bool
caps_translate(const struct d3d12_dxil_corpus_entry *e,
               const struct d3d12_root_signature *rs,
               const struct d3d12_shader_caps *caps, bool want_float16,
               struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program prog;
   const char *reason;
   char what[112];

   memset(out, 0, sizeof(*out));
   reason = d3d12_dxil_program_read(e->code, e->size, e->kind, zero_hash, &prog);
   snprintf(what, sizeof(what), "%s program header read", e->name);
   CHECK(reason == NULL, what);
   if (reason != NULL) {
      printf("  info %s: %s\n", e->name, reason);
      return false;
   }
   if (e->kind == D3D12_DXIL_SHADER_COMPUTE)
      reason = d3d12_shader_dxil_translate_caps(&prog, rs, caps, out);
   else
      reason = d3d12_shader_dxil_translate_gfx_caps(&prog, rs, caps, false, 1,
                                                    NULL, out);
   snprintf(what, sizeof(what),
            "%s translated to SPIR-V with the device's shader caps", e->name);
   CHECK(reason == NULL && out->spirv != NULL, what);
   if (reason != NULL || out->spirv == NULL) {
      printf("  info %s: %s\n", e->name,
             reason != NULL ? reason : "(reason is NULL but no SPIR-V)");
      d3d12_shader_dxil_output_free(out);
      return false;
   }
   if (want_float16) {
      snprintf(what, sizeof(what), "%s: the SPIR-V declares Float16", e->name);
      CHECK(spirv_has_capability(out->spirv, out->spirv_size,
                                 SPIRV_CAPABILITY_FLOAT16),
            what);
   }
   return true;
}

static bool
fp16_translate(const struct d3d12_dxil_corpus_entry *e,
               const struct d3d12_root_signature *rs,
               const struct d3d12_shader_caps *caps,
               struct d3d12_shader_dxil_output *out)
{
   return caps_translate(e, rs, caps, true, out);
}

/* 打印一个着色器对象各个非空变体的字节数与 XXH64。变体号是对象里的下标（顶点段
 * 0 是硬件变体），阶段名与 PAN_NIR_DUMP_DIR 的 index.txt 第二列相同。 */
static void
fp16_print_variants(const char *name, struct panvk_shader *shader)
{
   unsigned index = 0;

   panvk_shader_foreach_variant(shader, variant) {
      if (variant->bin_size > 0) {
         printf("  info fp16 binary %s variant %u %s: %u bytes, xxh64 "
                "%016llx\n",
                name, index, mesa_shader_stage_name(variant->info.stage),
                variant->bin_size,
                (unsigned long long)XXH64(variant->bin_ptr, variant->bin_size,
                                          0));
      }
      index++;
   }
}

/* 一对顶点加像素语料编一条管线（渲染目标 R16G16B16A16_SFLOAT），两段都编出非空
 * 的二进制，再按变体打印散列。 */
static void
fp16_compile_pair(struct panvk_device *ldev,
                  const struct panvk_d3d12_binding_layouts *layouts,
                  const struct d3d12_root_signature *rs,
                  const struct d3d12_shader_caps *caps,
                  const struct d3d12_dxil_corpus_entry *vs_entry,
                  const struct d3d12_dxil_corpus_entry *ps_entry)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R16G16B16A16_SFLOAT },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct d3d12_shader_dxil_output vs, ps;
   struct panvk_shader *out_vs = NULL, *out_hull = NULL, *out_domain = NULL,
                       *out_geometry = NULL, *out_ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;
   char what[112];

   if (!fp16_translate(vs_entry, rs, caps, &vs))
      return;
   if (!fp16_translate(ps_entry, rs, caps, &ps)) {
      d3d12_shader_dxil_output_free(&vs);
      return;
   }

   memset(&info, 0, sizeof(info));
   result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
      vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL,
      0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, ps.spirv,
      ps.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state,
      NULL, 0, NULL, 0, NULL, false, &out_vs, NULL, NULL, &out_hull, &out_domain,
      &out_geometry, &out_ps, &info);
   snprintf(what, sizeof(what), "%s and %s compile and link together",
            vs_entry->name, ps_entry->name);
   CHECK(result == VK_SUCCESS && out_vs != NULL && out_ps != NULL, what);
   if (result == VK_SUCCESS && out_vs != NULL && out_ps != NULL) {
      snprintf(what, sizeof(what),
               "%s and %s compile to non-empty binaries", vs_entry->name,
               ps_entry->name);
      CHECK(info.has_fragment && info.vertex_binary_size > 0 &&
               info.fragment_binary_size > 0,
            what);
      printf("  info %s + %s: vertex %u bytes, fragment %u bytes\n",
             vs_entry->name, ps_entry->name, info.vertex_binary_size,
             info.fragment_binary_size);
      snprintf(what, sizeof(what), "%s+%s", vs_entry->name, ps_entry->name);
      pair_check_linked(ldev, out_vs, out_ps, what);
      fp16_print_variants(vs_entry->name, out_vs);
      fp16_print_variants(ps_entry->name, out_ps);
   }
   if (out_vs != NULL || out_ps != NULL)
      panvk_d3d12_internal_gfx_shader_destroy(ldev, out_vs, NULL, NULL,
         out_hull, out_domain, out_geometry, out_ps);
   d3d12_shader_dxil_output_free(&vs);
   d3d12_shader_dxil_output_free(&ps);
}

/* 16 位运算的语料六份：min16float 与 float16_t 两对顶点加像素用 t0 的纹理与静态
 * 采样器 s0 的根签名（gfx_rsig_create）；图像读改写的像素段（配 gfx_vs_position）
 * 与计算的一份用带 t0、u0 两张表的根签名（gfx_feedback_rsig_create）。 */
static void
case_fp16_corpus(struct panvk_device *ldev,
                 const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct d3d12_dxil_corpus_entry *cs_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_CS_PACKED];
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   const struct d3d12_root_signature *rs;
   struct d3d12_shader_dxil_output cs;
   struct panvk_shader *shader = NULL;
   struct panvk_d3d12_shader_info info;
   VkResult result;

   printf("  -- 16-bit corpus (fp16_*) --\n");
   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "shader caps read from the internal logical device for the 16-bit "
         "corpus");
   CHECK(caps.shader_float16 && caps.shader_int16 &&
            caps.storage_buffer_16bit_access,
         "the internal device enables float16, int16 and 16-bit storage: the "
         "translator keeps min16float and float16_t at 16 bits");

   rs = gfx_rsig_create();
   CHECK(rs != NULL,
         "root signature with the SRV table and the static sampler created "
         "for the 16-bit pairs");
   if (rs != NULL) {
      fp16_compile_pair(ldev, layouts, rs, &caps,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_VS_MIN16],
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_PS_MIN16]);
      fp16_compile_pair(ldev, layouts, rs, &caps,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_VS_HALF],
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_PS_HALF]);
      gfx_rsig_destroy();
   }

   rs = gfx_feedback_rsig_create();
   CHECK(rs != NULL,
         "root signature with the SRV and UAV tables created for the 16-bit "
         "image and compute corpus");
   if (rs == NULL)
      return;

   /* 图像读改写：顶点段 gfx_vs_position 不含 16 位运算，只译不核 Float16。 */
   {
      struct panvk_d3d12_gfx_state state = {
         .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
         .render_target_count = 1,
         .render_target_formats = { VK_FORMAT_R32G32B32A32_SFLOAT },
         .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
         .alpha_to_coverage_enable = false,
      };
      const struct d3d12_dxil_corpus_entry *ps_entry =
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_PS_IMAGE];
      struct d3d12_shader_dxil_output vs, ps;
      struct panvk_shader *out_vs = NULL, *out_hull = NULL, *out_domain = NULL,
                          *out_geometry = NULL, *out_ps = NULL;
      struct panvk_d3d12_gfx_shader_info ginfo;

      if (gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                        D3D12_GFX_SHADER_VERTEX, false, rs, &vs)) {
         if (fp16_translate(ps_entry, rs, &caps, &ps)) {
            memset(&ginfo, 0, sizeof(ginfo));
            result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
               vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0,
               NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0,
               NULL, ps.spirv, ps.spirv_size,
               D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state, NULL,
               0, NULL, 0, NULL, false, &out_vs, NULL, NULL, &out_hull, &out_domain,
               &out_geometry, &out_ps, &ginfo);
            CHECK(result == VK_SUCCESS && out_vs != NULL && out_ps != NULL,
                  "fp16_ps_image compiles and links with gfx_vs_position");
            if (result == VK_SUCCESS && out_vs != NULL && out_ps != NULL) {
               CHECK(ginfo.has_fragment && ginfo.fragment_binary_size > 0,
                     "fp16_ps_image compiles to a non-empty binary");
               printf("  info gfx_vs_position + fp16_ps_image: vertex %u "
                      "bytes, fragment %u bytes\n",
                      ginfo.vertex_binary_size, ginfo.fragment_binary_size);
               pair_check_linked(ldev, out_vs, out_ps,
                                 "gfx_vs_position+fp16_ps_image");
               fp16_print_variants(ps_entry->name, out_ps);
            }
            if (out_vs != NULL || out_ps != NULL)
               panvk_d3d12_internal_gfx_shader_destroy(ldev, out_vs, NULL,
                  NULL, out_hull, out_domain, out_geometry, out_ps);
            d3d12_shader_dxil_output_free(&ps);
         }
         d3d12_shader_dxil_output_free(&vs);
      }
   }

   /* 计算的一份：工作组 16x1x1，没有根常量。 */
   if (fp16_translate(cs_entry, rs, &caps, &cs)) {
      memset(&info, 0, sizeof(info));
      result = panvk_d3d12_internal_shader_compile(
         ldev, VK_SHADER_STAGE_COMPUTE_BIT, cs.spirv, cs.spirv_size,
         D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, false, &shader, &info);
      CHECK(result == VK_SUCCESS && shader != NULL,
            "fp16_cs_packed compiles to a PanVK shader object");
      if (result == VK_SUCCESS && shader != NULL) {
         CHECK(info.binary_size > 0 && info.workgroup_x == 16 &&
                  info.workgroup_y == 1 && info.workgroup_z == 1,
               "fp16_cs_packed compiles to a non-empty binary with the "
               "declared 16x1x1 workgroup");
         printf("  info fp16_cs_packed: binary %u bytes\n", info.binary_size);
         fp16_print_variants(cs_entry->name, shader);
         panvk_d3d12_internal_shader_destroy(ldev, shader);
      }
      d3d12_shader_dxil_output_free(&cs);
   }
   gfx_rsig_destroy();
}

/* ---- 图形阶段的波操作 -------------------------------------------------- */

/* mesa 的日志（util/log.c 的文件 logger）写到 stderr。降级原因一行要数出现的次数：
 * 把 fd 2 临时换到一个临时文件，结束时读回。 */
static FILE *log_cap_file;
static int log_cap_saved_fd = -1;
static char log_cap_buf[16384];

static bool
log_capture_begin(void)
{
   fflush(stderr);
   log_cap_saved_fd = _dup(_fileno(stderr));
   log_cap_file = tmpfile();
   if (log_cap_file == NULL || log_cap_saved_fd < 0) {
      if (log_cap_file != NULL)
         fclose(log_cap_file);
      if (log_cap_saved_fd >= 0)
         _close(log_cap_saved_fd);
      log_cap_file = NULL;
      log_cap_saved_fd = -1;
      return false;
   }
   _dup2(_fileno(log_cap_file), _fileno(stderr));
   return true;
}

static const char *
log_capture_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(log_cap_saved_fd, _fileno(stderr));
   _close(log_cap_saved_fd);
   log_cap_saved_fd = -1;

   fseek(log_cap_file, 0, SEEK_SET);
   n = fread(log_cap_buf, 1, sizeof(log_cap_buf) - 1, log_cap_file);
   log_cap_buf[n] = '\0';
   fclose(log_cap_file);
   log_cap_file = NULL;
   return log_cap_buf;
}

static unsigned
count_substr(const char *hay, const char *needle)
{
   unsigned n = 0;

   for (const char *p = strstr(hay, needle); p != NULL;
        p = strstr(p + 1, needle))
      n++;
   return n;
}

/* 内部逻辑设备上判定的着色器能力，与生产路径交给翻译库的是同一份。 */
static bool
wave_device_shader_caps(struct panvk_device *ldev,
                        struct d3d12_shader_caps *caps)
{
   struct d3d12_device dev;

   memset(&dev, 0, sizeof(dev));
   memset(caps, 0, sizeof(*caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   return d3d12_device_backend_panvk.shader_caps(&dev, caps);
}

/* 一条管线的五段语料，没有的段为空。 */
struct wave_stages {
   const struct d3d12_dxil_corpus_entry *vs;
   const struct d3d12_dxil_corpus_entry *hs;
   const struct d3d12_dxil_corpus_entry *ds;
   const struct d3d12_dxil_corpus_entry *gs;
   const struct d3d12_dxil_corpus_entry *ps;
};

/* 编出的五个对象，次序同上。 */
struct wave_objects {
   struct panvk_shader *vs, *hs, *ds, *gs, *ps;
};

/* 带设备的着色器能力翻译一段（与 d3d12_pipeline_gfx.c 的 gfx_translate 同取入口）：
 * 外壳与域走带补丁位置偏移的入口，外壳翻完交出偏移，域段交入；其余三段走
 * d3d12_shader_dxil_translate_gfx_caps。双源混合为假、采样数 1。 */
static bool
wave_translate(const struct d3d12_dxil_corpus_entry *e,
               const struct d3d12_root_signature *rs,
               const struct d3d12_shader_caps *caps,
               unsigned patch_offset_in, unsigned *patch_offset_out,
               struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program prog;
   const char *reason;
   char what[112];

   memset(out, 0, sizeof(*out));
   reason = d3d12_dxil_program_read(e->code, e->size, e->kind, zero_hash, &prog);
   if (reason == NULL) {
      if (e->kind == D3D12_DXIL_SHADER_HULL ||
          e->kind == D3D12_DXIL_SHADER_DOMAIN)
         reason = d3d12_shader_dxil_translate_gfx_caps_patch(
            &prog, rs, caps, false, 1, patch_offset_in, patch_offset_out, NULL,
            out);
      else
         reason = d3d12_shader_dxil_translate_gfx_caps(&prog, rs, caps, false,
                                                       1, NULL, out);
   }
   snprintf(what, sizeof(what),
            "%s translated to SPIR-V with the device's shader caps", e->name);
   CHECK(reason == NULL && out->spirv != NULL, what);
   if (reason != NULL || out->spirv == NULL) {
      printf("  info %s: %s\n", e->name,
             reason != NULL ? reason : "(reason is NULL but no SPIR-V)");
      d3d12_shader_dxil_output_free(out);
      return false;
   }
   return true;
}

/* 按 Vulkan 的阶段次序（顶点、外壳、域、几何、像素）各译一段，再一起交给图形编译
 * 入口。翻译失败时不编译、返回 VK_ERROR_UNKNOWN（失败已计数）。 */
static VkResult
wave_compile(struct panvk_device *ldev,
             const struct panvk_d3d12_binding_layouts *layouts,
             const struct d3d12_root_signature *rs,
             const struct d3d12_shader_caps *caps,
             const struct panvk_d3d12_gfx_state *state,
             const struct wave_stages *st, struct wave_objects *obj,
             struct panvk_d3d12_gfx_shader_info *info)
{
   const struct d3d12_dxil_corpus_entry *entries[5] = { st->vs, st->hs, st->ds,
                                                        st->gs, st->ps };
   struct d3d12_shader_dxil_output spv[5];
   unsigned patch_offset = D3D12_SHADER_DXIL_PATCH_OFFSET_NONE;
   VkResult result = VK_ERROR_UNKNOWN;
   unsigned i;

   memset(obj, 0, sizeof(*obj));
   memset(info, 0, sizeof(*info));
   memset(spv, 0, sizeof(spv));
   for (i = 0; i < 5; i++) {
      if (entries[i] == NULL)
         continue;
      if (!wave_translate(entries[i], rs, caps,
                          i == 2 ? patch_offset
                                 : D3D12_SHADER_DXIL_PATCH_OFFSET_NONE,
                          i == 1 ? &patch_offset : NULL, &spv[i]))
         goto done;
   }

#define WAVE_SPV(n)                                                           \
   spv[n].spirv, spv[n].spirv_size,                                           \
      entries[n] != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL
   result = panvk_d3d12_internal_gfx_shader_compile(ldev, WAVE_SPV(0), NULL, 0,
      NULL, NULL, 0, NULL, WAVE_SPV(1), WAVE_SPV(2), WAVE_SPV(3), WAVE_SPV(4),
      layouts, 0, state, NULL, 0, NULL, 0, NULL, false, &obj->vs, NULL, NULL,
      &obj->hs, &obj->ds, &obj->gs, &obj->ps, info);
#undef WAVE_SPV
   if (result == VK_SUCCESS && st->hs == NULL && st->ds == NULL &&
       st->gs == NULL) {
      char name[96];

      snprintf(name, sizeof(name), "%s+%s", st->vs->name,
               st->ps != NULL ? st->ps->name : "(none)");
      pair_check_linked(ldev, obj->vs, obj->ps, name);
   }

done:
   for (i = 0; i < 5; i++)
      d3d12_shader_dxil_output_free(&spv[i]);
   return result;
}

static void
wave_destroy(struct panvk_device *ldev, struct wave_objects *obj)
{
   panvk_d3d12_internal_gfx_shader_destroy(ldev, obj->vs, NULL, NULL, obj->hs,
      obj->ds, obj->gs, obj->ps);
   memset(obj, 0, sizeof(*obj));
}

/* 打印一个着色器对象各个非空变体的字节数与 XXH64（与 PAN_NIR_DUMP_DIR 转储的文件名
 * 同一算法），写法同 fp16_print_variants，行首换成 "info wave binary"。 */
static void
wave_print_variants(const char *name, struct panvk_shader *shader)
{
   unsigned index = 0;

   panvk_shader_foreach_variant(shader, variant) {
      if (variant->bin_size > 0) {
         printf("  info wave binary %s variant %u %s: %u bytes, xxh64 "
                "%016llx\n",
                name, index, mesa_shader_stage_name(variant->info.stage),
                variant->bin_size,
                (unsigned long long)XXH64(variant->bin_ptr, variant->bin_size,
                                          0));
      }
      index++;
   }
}

static const struct panvk_d3d12_gfx_state wave_tri_state = {
   .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   .render_target_count = 1,
   .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
   .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
};

/* 细分四段的编译状态：拓扑是补丁列表，与下文 gfx_tess_state 相同。 */
static const struct panvk_d3d12_gfx_state wave_patch_state = {
   .topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
   .render_target_count = 1,
   .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
   .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
};

/* 顶点段一份：编出非空的硬件变体；用了子组运算的一份 uses_lane_ops 为真并带非空的
 * 软件变体（结果取决于通道组成，改在计算上执行）。D3D12 内部设备启用了
 * geometryShader，任何顶点着色器都多编一份软件变体（邻接拓扑用），所以"编了软件
 * 变体"不能单看软件变体有没有二进制：判据是 uses_lane_ops，不带波操作的
 * gfx_vs_position 作对照，它的 uses_lane_ops 为假。 */
static void
wave_check_vertex(struct panvk_device *ldev,
                  const struct panvk_d3d12_binding_layouts *layouts,
                  const struct d3d12_root_signature *rs,
                  const struct d3d12_shader_caps *caps,
                  const struct d3d12_dxil_corpus_entry *vs_entry,
                  bool expect_lane_ops, bool expect_writes_memory)
{
   const struct wave_stages st = {
      .vs = vs_entry,
      .ps = &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
   };
   struct wave_objects obj;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;
   char what[160];

   result = wave_compile(ldev, layouts, rs, caps, &wave_tri_state, &st, &obj,
                         &info);
   snprintf(what, sizeof(what), "%s compiles with gfx_ps_constant",
            vs_entry->name);
   CHECK(result == VK_SUCCESS && obj.vs != NULL && obj.ps != NULL, what);
   if (result == VK_SUCCESS && obj.vs != NULL) {
      const struct panvk_shader_variant *sw =
         &obj.vs->variants[PANVK_VS_VARIANT_SW];

      snprintf(what, sizeof(what),
               "%s: the hardware variant is a non-empty Mali binary",
               vs_entry->name);
      CHECK(obj.vs->variants[PANVK_VS_VARIANT_HW].bin_size > 0 &&
               info.vertex_binary_size > 0,
            what);
      snprintf(what, sizeof(what), "%s: uses_lane_ops is %s", vs_entry->name,
               expect_lane_ops ? "true" : "false");
      CHECK(obj.vs->uses_lane_ops == expect_lane_ops, what);
      snprintf(what, sizeof(what),
               "%s: the software variant carries a binary", vs_entry->name);
      CHECK(info.vertex_software_variant && sw->bin_size > 0, what);
      snprintf(what, sizeof(what), "%s: writes memory is %s", vs_entry->name,
               expect_writes_memory ? "true" : "false");
      CHECK(obj.vs->writes_memory == expect_writes_memory, what);
      printf("  info %s: hardware %u bytes, software %u bytes, uses_lane_ops "
             "%d, writes memory %d\n",
             vs_entry->name, obj.vs->variants[PANVK_VS_VARIANT_HW].bin_size,
             sw->bin_size, obj.vs->uses_lane_ops ? 1 : 0,
             obj.vs->writes_memory ? 1 : 0);
      wave_print_variants(vs_entry->name, obj.vs);
   }
   wave_destroy(ldev, &obj);
}

/* 外壳与域两段：gfx_vs_patch 加外壳、域与常量颜色像素四段，拓扑补丁列表。
 * 外壳段是计算形状的阶段（一个补丁一个工作组），没有软件变体之分，只核非空的
 * 二进制；域段与顶点段同一判据（uses_lane_ops 与软件变体）。 */
static void
wave_check_tess(struct panvk_device *ldev,
                const struct panvk_d3d12_binding_layouts *layouts,
                const struct d3d12_root_signature *rs,
                const struct d3d12_shader_caps *caps,
                const struct d3d12_dxil_corpus_entry *hs_entry,
                const struct d3d12_dxil_corpus_entry *ds_entry,
                bool expect_ds_lane_ops)
{
   const struct wave_stages st = {
      .vs = &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_PATCH],
      .hs = hs_entry,
      .ds = ds_entry,
      .ps = &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
   };
   struct wave_objects obj;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;
   char what[160];

   result = wave_compile(ldev, layouts, rs, caps, &wave_patch_state, &st, &obj,
                         &info);
   snprintf(what, sizeof(what),
            "gfx_vs_patch, %s, %s and gfx_ps_constant compile together",
            hs_entry->name, ds_entry->name);
   CHECK(result == VK_SUCCESS && obj.vs != NULL && obj.hs != NULL &&
            obj.ds != NULL && obj.ps != NULL,
         what);
   if (result == VK_SUCCESS && obj.hs != NULL && obj.ds != NULL) {
      const struct panvk_shader_variant *sw =
         &obj.ds->variants[PANVK_TES_VARIANT_SW];
      unsigned hs_bytes = 0;

      panvk_shader_foreach_variant(obj.hs, variant)
         hs_bytes += variant->bin_size;
      snprintf(what, sizeof(what), "%s compiles to a non-empty Mali binary",
               hs_entry->name);
      CHECK(hs_bytes > 0, what);
      snprintf(what, sizeof(what),
               "%s: the hardware variant is a non-empty Mali binary",
               ds_entry->name);
      CHECK(obj.ds->variants[PANVK_TES_VARIANT_HW].bin_size > 0, what);
      snprintf(what, sizeof(what), "%s: uses_lane_ops is %s", ds_entry->name,
               expect_ds_lane_ops ? "true" : "false");
      CHECK(obj.ds->uses_lane_ops == expect_ds_lane_ops, what);
      if (expect_ds_lane_ops) {
         snprintf(what, sizeof(what),
                  "%s: the software variant carries a binary", ds_entry->name);
         CHECK(sw->bin_size > 0, what);
      }
      printf("  info %s: %u bytes; %s: hardware %u bytes, software %u bytes, "
             "uses_lane_ops %d\n",
             hs_entry->name, hs_bytes, ds_entry->name,
             obj.ds->variants[PANVK_TES_VARIANT_HW].bin_size, sw->bin_size,
             obj.ds->uses_lane_ops ? 1 : 0);
      wave_print_variants(hs_entry->name, obj.hs);
      wave_print_variants(ds_entry->name, obj.ds);
   }
   wave_destroy(ldev, &obj);
}

/* 几何段：gfx_vs_interp_two 加几何段与常量颜色像素三段。rast 段为每个输出顶点
 * 重新执行几何着色器，结果取决于通道组成的子组运算由主 GS 执行一次、写进转交区，
 * rast 段读回（poly_nir_lower_gs.c）；poly_gs_info::atomic_result_words 是每次调用
 * 在转交区占的字数，一条 32 位标量的结果占 1 个字。返回这个字数，编不出时返返回
 * UINT32_MAX。expect_main 为真时核对主 GS 有二进制：只把输入原样发出、没有要转交
 * 的结果的几何着色器（gfx_gs_passthrough）由 rast 段独自完成，主 GS 为空。 */
static uint32_t
wave_check_geometry(struct panvk_device *ldev,
                    const struct panvk_d3d12_binding_layouts *layouts,
                    const struct d3d12_root_signature *rs,
                    const struct d3d12_shader_caps *caps,
                    const struct d3d12_dxil_corpus_entry *gs_entry,
                    bool expect_main)
{
   const struct wave_stages st = {
      .vs = &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO],
      .gs = gs_entry,
      .ps = &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
   };
   struct wave_objects obj;
   struct panvk_d3d12_gfx_shader_info info;
   uint32_t words = UINT32_MAX;
   VkResult result;
   char what[160];

   result = wave_compile(ldev, layouts, rs, caps, &wave_tri_state, &st, &obj,
                         &info);
   snprintf(what, sizeof(what),
            "gfx_vs_interp_two, %s and gfx_ps_constant compile together",
            gs_entry->name);
   CHECK(result == VK_SUCCESS && obj.vs != NULL && obj.gs != NULL &&
            obj.ps != NULL,
         what);
   if (result == VK_SUCCESS && obj.gs != NULL) {
      snprintf(what, sizeof(what),
               "%s: the rasterization variant is a non-empty Mali binary",
               gs_entry->name);
      CHECK(obj.gs->variants[PANVK_GS_VARIANT_RAST].bin_size > 0, what);
      snprintf(what, sizeof(what), "%s: the main GS variant is %s",
               gs_entry->name,
               expect_main ? "a non-empty Mali binary" : "empty");
      CHECK((obj.gs->variants[PANVK_GS_VARIANT_MAIN].bin_size > 0) ==
               expect_main,
            what);
      words = obj.gs->gs_info.atomic_result_words;
      printf("  info %s: main GS %u bytes, rasterization %u bytes, forwarded "
             "words per invocation %u\n",
             gs_entry->name, obj.gs->variants[PANVK_GS_VARIANT_MAIN].bin_size,
             obj.gs->variants[PANVK_GS_VARIANT_RAST].bin_size, words);
      wave_print_variants(gs_entry->name, obj.gs);
   }
   wave_destroy(ldev, &obj);
   return words;
}

/* 图形阶段波操作的语料五份（sm60_wave_*）：按内部设备的着色器能力翻译（与生产路径
 * 相同），在真后端编出 Mali 二进制。设备的 subgroupSupportedStages 含顶点、外壳、
 * 域、几何四个阶段（几何链可用）。 */
static void
case_wave_corpus(struct panvk_device *ldev,
                 const struct panvk_d3d12_binding_layouts *layouts)
{
   const VkShaderStageFlags pre_raster =
      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
      VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT |
      VK_SHADER_STAGE_GEOMETRY_BIT;
   struct d3d12_shader_caps caps;
   const struct d3d12_root_signature *rs;
   uint32_t wave_words, plain_words;

   printf("  -- wave operations in the vertex, hull, domain and geometry "
          "stages (sm60_wave_*) --\n");
   CHECK(wave_device_shader_caps(ldev, &caps),
         "shader caps read from the internal logical device for the wave "
         "corpus");
   CHECK((caps.subgroup_supported_stages & pre_raster) == pre_raster,
         "the internal device reports subgroups in the vertex, hull, domain "
         "and geometry stages");
   printf("  info subgroup supported stages 0x%x\n",
          caps.subgroup_supported_stages);

   /* u0 的 UAV 表：sm60_wave_vs_uav 写它，其余几段没有资源。 */
   rs = gfx_uav_rsig_create();
   CHECK(rs != NULL, "the UAV table root signature is built for the wave "
                     "corpus");
   if (rs == NULL)
      return;

   wave_check_vertex(ldev, layouts, rs, &caps,
                     &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM60_WAVE_VS], true,
                     false);
   wave_check_vertex(ldev, layouts, rs, &caps,
                     &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM60_WAVE_VS_UAV],
                     true, true);
   wave_check_vertex(ldev, layouts, rs, &caps,
                     &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                     false, false);

   wave_check_tess(ldev, layouts, rs, &caps,
                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM60_WAVE_HS],
                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_TRI_INTEGER_CW],
                   false);
   wave_check_tess(ldev, layouts, rs, &caps,
                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_TRI_INTEGER_CW],
                   &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM60_WAVE_DS], true);

   wave_words = wave_check_geometry(
      ldev, layouts, rs, &caps,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM60_WAVE_GS], true);
   plain_words = wave_check_geometry(
      ldev, layouts, rs, &caps,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH], false);
   CHECK(wave_words == 1,
         "sm60_wave_gs forwards 1 word per invocation from the main GS to the "
         "rasterization stage (one 32-bit WaveActiveSum)");
   CHECK(plain_words == 0,
         "gfx_gs_passthrough without wave operations forwards nothing");

   gfx_uav_rsig_destroy();
}

/* 几何开关关着（开发板上 RK_VK_GS=0）时的同一份顶点着色器。物理设备的报告在建
 * 这台设备期间按 panvk_vX_physical_device.c 在几何开关关着时的取值临时改五项，建完
 * 恢复：subgroupSupportedStages 去掉顶点、外壳、域、几何四个阶段，geometryShader、
 * tessellationShader、fillModeNonSolid 与 vertexPipelineStoresAndAtomics 为假。
 * 开关在进程里只读一次（panvk_has_geometry_shaders），同一进程里无法真的切换，
 * 所以按它决定的这几项报告来造设备；编译读的正是这几项。
 *
 * 期望：sm60_wave_vs 仍然编出非空的硬件变体，uses_lane_ops 为假、不编软件变体；
 * 编译写一行降级原因（panvk_vX_shader.c 的 lane_ops_compute_route_unavailable_log），
 * 同一进程里全文只写一次，第二次只写计数。 */
static void
case_wave_without_geometry(struct panvk_physical_device *phys)
{
   const VkShaderStageFlags pre_raster =
      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
      VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT |
      VK_SHADER_STAGE_GEOMETRY_BIT;
   const VkShaderStageFlags was_stages =
      phys->vk.properties.subgroupSupportedStages;
   const bool was_gs = phys->vk.supported_features.geometryShader;
   const bool was_tess = phys->vk.supported_features.tessellationShader;
   const bool was_fill = phys->vk.supported_features.fillModeNonSolid;
   const bool was_stores =
      phys->vk.supported_features.vertexPipelineStoresAndAtomics;
   const struct d3d12_dxil_corpus_entry *vs_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM60_WAVE_VS];
   struct panvk_device *ldev = NULL;
   struct panvk_d3d12_binding_layouts layouts;
   struct d3d12_shader_caps caps;
   VkResult result;

   printf("  -- wave operations: sm60_wave_vs on a device without the "
          "geometry chain (RK_VK_GS=0) --\n");

   memset(&layouts, 0, sizeof(layouts));
   phys->vk.properties.subgroupSupportedStages = was_stages & ~pre_raster;
   phys->vk.supported_features.geometryShader = false;
   phys->vk.supported_features.tessellationShader = false;
   phys->vk.supported_features.fillModeNonSolid = false;
   phys->vk.supported_features.vertexPipelineStoresAndAtomics = false;

   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   CHECK(result == VK_SUCCESS && ldev != NULL,
         "the internal logical device builds without the geometry chain");
   if (result == VK_SUCCESS && ldev != NULL) {
      result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
      CHECK(result == VK_SUCCESS && layouts_built(&layouts),
            "binding layouts for the device without the geometry chain are "
            "built");
      CHECK(wave_device_shader_caps(ldev, &caps) &&
               (caps.subgroup_supported_stages & pre_raster) == 0,
            "the device without the geometry chain reports subgroups in no "
            "pre-rasterization stage");
      printf("  info subgroup supported stages 0x%x\n",
             caps.subgroup_supported_stages);
      if (result == VK_SUCCESS && layouts_built(&layouts)) {
         const struct wave_stages st = {
            .vs = vs_entry,
            .ps = &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
         };
         struct wave_objects obj;
         struct panvk_d3d12_gfx_shader_info info;
         const char *log = NULL;
         bool captured = log_capture_begin();

         CHECK(captured, "stderr is captured for the mesa log");
         /* 同一份顶点着色器编两次：第一次写全文，第二次只计数。 */
         for (unsigned round = 0; round < 2; round++) {
            result = wave_compile(ldev, &layouts, NULL, &caps, &wave_tri_state,
                                  &st, &obj, &info);
            if (round == 0) {
               if (captured)
                  log = log_capture_end();
               CHECK(result == VK_SUCCESS && obj.vs != NULL,
                     "sm60_wave_vs still compiles without the geometry chain");
               if (result == VK_SUCCESS && obj.vs != NULL) {
                  CHECK(obj.vs->variants[PANVK_VS_VARIANT_HW].bin_size > 0,
                        "sm60_wave_vs: the hardware variant is a non-empty "
                        "Mali binary");
                  CHECK(!obj.vs->uses_lane_ops,
                        "sm60_wave_vs: uses_lane_ops is false without the "
                        "vertex stage in subgroupSupportedStages");
                  CHECK(!info.vertex_software_variant &&
                           obj.vs->variants[PANVK_VS_VARIANT_SW].bin_size == 0,
                        "sm60_wave_vs: no software variant is compiled");
                  printf("  info sm60_wave_vs without the geometry chain: "
                         "hardware %u bytes, software %u bytes, uses_lane_ops "
                         "%d\n",
                         obj.vs->variants[PANVK_VS_VARIANT_HW].bin_size,
                         obj.vs->variants[PANVK_VS_VARIANT_SW].bin_size,
                         obj.vs->uses_lane_ops ? 1 : 0);
               }
               if (captured) {
                  printf("  info captured mesa log, first compile:\n%s", log);
                  CHECK(count_substr(log, "panvk: vertex shader 0x") == 1 &&
                           count_substr(log,
                                        "uses subgroup operations whose result "
                                        "depends on the lane layout; the "
                                        "compute route is unavailable") == 1,
                        "the first compile writes the degradation reason once");
                  captured = log_capture_begin();
                  CHECK(captured, "stderr is captured for the second compile");
               }
            } else {
               if (captured)
                  log = log_capture_end();
               CHECK(result == VK_SUCCESS && obj.vs != NULL,
                     "sm60_wave_vs compiles a second time");
               if (captured) {
                  printf("  info captured mesa log, second compile:\n%s", log);
                  CHECK(count_substr(log, "the compute route is unavailable") ==
                           0,
                        "the second compile does not repeat the full reason");
                  CHECK(count_substr(log, "compiled for the hardware vertex "
                                          "stage again, 2 times so far") == 1,
                        "the second compile writes the count line only");
               }
            }
            wave_destroy(ldev, &obj);
         }
      }
      panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
      panvk_d3d12_internal_logical_device_destroy(ldev);
   }

   phys->vk.properties.subgroupSupportedStages = was_stages;
   phys->vk.supported_features.geometryShader = was_gs;
   phys->vk.supported_features.tessellationShader = was_tess;
   phys->vk.supported_features.fillModeNonSolid = was_fill;
   phys->vk.supported_features.vertexPipelineStoresAndAtomics = was_stores;
}

/* 重心坐标的两条管线（sm61_bary_ps 与 sm61_bary_centroid_ps 各配 sm61_bary_vs）：
 * 内部设备启用了 fragmentShaderBarycentric，翻译库按 KHR 的写法译出 BaryCoordKHR、
 * BaryCoordNoPerspKHR 与 PerVertexKHR，真后端把两段编成非空的 Mali 二进制并链接
 * 成功；片元段的编译算出 reads_barycentric（绘制选路的输入）。 */
static void
case_barycentrics(struct panvk_device *ldev,
                  const struct panvk_d3d12_binding_layouts *layouts)
{
   static const enum d3d12_dxil_corpus_id ps_ids[] = {
      D3D12_DXIL_CORPUS_SM61_BARY_PS,
      D3D12_DXIL_CORPUS_SM61_BARY_CENTROID_PS,
   };
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   unsigned i;

   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "shader caps read from the internal logical device for barycentrics");
   CHECK(caps.fragment_shader_barycentric,
         "the internal device enables fragmentShaderBarycentric");

   for (i = 0; i < sizeof(ps_ids) / sizeof(ps_ids[0]); i++) {
      const struct d3d12_dxil_corpus_entry *vs_entry =
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM61_BARY_VS];
      const struct d3d12_dxil_corpus_entry *ps_entry =
         &d3d12_dxil_corpus[ps_ids[i]];
      struct d3d12_dxil_program vprog, pprog;
      struct d3d12_shader_dxil_output vs, ps;
      struct panvk_shader *out_vs = NULL, *out_hull = NULL, *out_domain = NULL,
                          *out_geometry = NULL, *out_ps = NULL;
      struct panvk_d3d12_gfx_shader_info info;
      const char *reason;
      VkResult result;

      memset(&vs, 0, sizeof(vs));
      memset(&ps, 0, sizeof(ps));
      if (d3d12_dxil_program_read(vs_entry->code, vs_entry->size,
                                  vs_entry->kind, zero_hash, &vprog) != NULL) {
         CHECK(false, "sm61_bary_vs program header read");
         continue;
      }
      if (d3d12_dxil_program_read(ps_entry->code, ps_entry->size,
                                  ps_entry->kind, zero_hash, &pprog) != NULL) {
         CHECK(false, "the barycentrics pixel program header read");
         continue;
      }
      reason = d3d12_shader_dxil_translate_gfx_caps(&vprog, NULL, &caps, false,
                                                    0u, NULL, &vs);
      CHECK(reason == NULL && vs.spirv != NULL,
            "sm61_bary_vs translated to SPIR-V with the device's shader caps");
      if (reason == NULL)
         reason = d3d12_shader_dxil_translate_gfx_caps(&pprog, NULL, &caps,
                                                       false, 1u, NULL, &ps);
      CHECK(reason == NULL && ps.spirv != NULL,
            "the barycentrics pixel shader translated to SPIR-V");
      if (reason != NULL) {
         printf("  info %s: %s\n", ps_entry->name, reason);
         d3d12_shader_dxil_output_free(&vs);
         continue;
      }

      /* 片元段经降级后不应再留下重心坐标读与按顶点读这两类 intrinsic。 */
      {
         unsigned bary_left = 0;
         unsigned per_vertex_left = 0;

         CHECK(bary_lower_probe(ldev, ps.spirv, ps.spirv_size, &bary_left,
                                &per_vertex_left),
               "the barycentrics fragment lowering sequence runs");
         CHECK(bary_left == 0 && per_vertex_left == 0,
               "no barycentric or per-vertex read is left after the lowering");
         printf("  info %s: after lowering, barycentric reads left %u, "
                "per-vertex reads left %u\n", ps_entry->name, bary_left,
                per_vertex_left);
      }

      memset(&info, 0, sizeof(info));
      result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
         vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL,
         NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, ps.spirv,
         ps.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0,
         &state, NULL, 0, NULL, 0, NULL, false, &out_vs, NULL, NULL, &out_hull,
         &out_domain, &out_geometry, &out_ps, &info);
      CHECK(result == VK_SUCCESS && out_vs != NULL && out_ps != NULL,
            "the barycentrics pixel shader links and compiles with "
            "sm61_bary_vs");
      if (result == VK_SUCCESS && out_vs != NULL && out_ps != NULL) {
         CHECK(info.has_fragment, "linked summary has the fragment stage");
         CHECK(info.vertex_binary_size > 0 && info.fragment_binary_size > 0,
               "both barycentrics stages compile to non-empty binaries");
         CHECK(out_ps->reads_barycentric,
               "the compiled pixel shader records that it reads barycentrics");
         printf("  info %s: vertex %u bytes, fragment %u bytes, reads "
                "barycentrics\n", ps_entry->name, info.vertex_binary_size,
                info.fragment_binary_size);
      }
      if (out_vs != NULL || out_ps != NULL)
         panvk_d3d12_internal_gfx_shader_destroy(ldev, out_vs, NULL, NULL,
            out_hull, out_domain, out_geometry, out_ps);
      d3d12_shader_dxil_output_free(&vs);
      d3d12_shader_dxil_output_free(&ps);
   }
}

/* 视图实例化的编译参数（D12-X12-VINST 的 PanVK 一侧）：视图掩码写进编译状态的
 * 渲染通道状态、特化信息交给各段的 spirv_to_nir；带几何段而物理设备不报
 * multiviewGeometryShader 时拒绝。单视图（掩码 0、没有特化信息）编出的顶点二进制
 * 与基线相同。 */
static void
case_view_mask_compile(struct panvk_device *ldev,
                       const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   /* 特化常量号 1（视图号表）取 0x4。 */
   const VkSpecializationMapEntry entry = {
      .constantID = 1u,
      .offset = 0,
      .size = sizeof(uint32_t),
   };
   const uint32_t view_id_map = 0x4u;
   const VkSpecializationInfo spec = {
      .mapEntryCount = 1,
      .pMapEntries = &entry,
      .dataSize = sizeof(view_id_map),
      .pData = &view_id_map,
   };
   struct d3d12_shader_dxil_output vs, ps;
   struct panvk_shader *out_vs = NULL, *out_hull = NULL, *out_domain = NULL,
                       *out_geometry = NULL, *out_ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   printf("  -- view mask and specialization info (D12-X12-VINST) --\n");

   if (!gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                      D3D12_GFX_SHADER_VERTEX, false, NULL, &vs))
      return;
   if (!gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                      D3D12_GFX_SHADER_PIXEL, false, NULL, &ps)) {
      d3d12_shader_dxil_output_free(&vs);
      return;
   }

   /* 单视图、没有特化信息：与既有调用逐条相同。 */
   memset(&info, 0, sizeof(info));
   result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
      vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL,
      0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, ps.spirv,
      ps.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state,
      NULL, 0, NULL, 0, NULL, false, &out_vs, NULL, NULL, &out_hull, &out_domain,
      &out_geometry, &out_ps, &info);
   CHECK(result == VK_SUCCESS && out_vs != NULL && out_ps != NULL,
         "the single-view compile (view mask 0, no spec info) succeeds");
   if (result == VK_SUCCESS) {
      printf("  info view mask 0: vertex binary %u bytes, fragment %u bytes\n",
             info.vertex_binary_size, info.fragment_binary_size);
      /* 同一份语料在视图掩码 0 的路径上编出的顶点二进制是 256 字节（单视图不
       * 产生额外变体），与多视图用例之前的路径一致。 */
      CHECK(info.vertex_binary_size == 256u,
            "the single-view vertex binary stays 256 bytes, the pre-change "
            "size in the baseline log");
      gfx_shader_destroy(ldev, out_vs, out_ps);
   }
   out_vs = out_ps = NULL;

   /* 两视图：视图掩码 0x3 与特化常量号 1 = 0x4 一起交。 */
   memset(&info, 0, sizeof(info));
   result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
      vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL,
      0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, ps.spirv,
      ps.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state,
      NULL, 0x3, NULL, 0, &spec, false, &out_vs, NULL, NULL, &out_hull, &out_domain,
      &out_geometry, &out_ps, &info);
   CHECK(result == VK_SUCCESS && out_vs != NULL && out_ps != NULL,
         "the two-view compile (view mask 0x3, spec constant 1 = 0x4) succeeds");
   if (result == VK_SUCCESS) {
      printf("  info view mask 0x3: vertex binary %u bytes, fragment %u "
             "bytes\n",
             info.vertex_binary_size, info.fragment_binary_size);
      gfx_shader_destroy(ldev, out_vs, out_ps);
   }
   out_vs = out_ps = NULL;

   /* 带几何段而视图掩码非 0：PanVK 在这个设备上不报 multiviewGeometryShader，
    * 编译入口拒绝并写一行原因（阶段、入口名、字段与取值）。 */
   result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
      vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL,
      0, NULL, NULL, 0, NULL, NULL, 0, NULL, gfx_gs_passthrough_spirv,
      sizeof(gfx_gs_passthrough_spirv), D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT,
      ps.spirv, ps.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0,
      &state, NULL, 0x3, NULL, 0, &spec, false, &out_vs, NULL, NULL, &out_hull,
      &out_domain, &out_geometry, &out_ps, &info);
   CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && out_vs == NULL &&
            out_hull == NULL && out_domain == NULL && out_geometry == NULL &&
            out_ps == NULL,
         "the geometry stage with view mask 0x3 is rejected (the device does "
         "not report multiviewGeometryShader)");

   d3d12_shader_dxil_output_free(&vs);
   d3d12_shader_dxil_output_free(&ps);
}

/* ---- 视图实例化按视图选视口 ------------------------------------------------
 *
 * 管线状态的视口表让每个视图带自己的视口号：翻译库在顶点段写出 ViewportIndex，
 * PanVK 按视图掩码降低多视图之后每个视图各写一份位置，位置变换要按"同一个视图写下
 * 的视口号"从视口数组取记录（片元段按 varying 里的视口号取该视口的裁剪框）。着色器
 * 记下自己读了哪些系统值（硬件变体的 fau.used_sysvals），绘制准备据此分配视口数组，
 * 这里就按它断言。
 *
 * PanVK 的这一项按设备打开（panvk_device.h 的 per_view_viewport_index）：D3D12 的
 * 内部设备打开，Vulkan 驱动建的设备不打开。每个输入因此各编两遍。不打开时编出的
 * 顶点二进制要与加这一项之前逐字节相同，散列取自那时同一输入编出的二进制：那时
 * PanVK 不认按视图的视口号写，带视口表的输入里两个视图的位置变换都读 0 号视口
 * （开发板实测：探针 vinst_vp 的第 1 层 4096 个像素里 2048 个不符）。
 */

/* 带视图实例化参数把语料的一段译成 SPIR-V。建管线状态的一段
 * （d3d12_pipeline_gfx.c 的 gfx_translate）也是这样调：根签名与着色器能力传空，不重
 * 源混合，采样数 1。 */
static bool
gfx_translate_view_instancing(
   const struct d3d12_dxil_corpus_entry *e,
   const struct d3d12_shader_dxil_view_instancing *vi,
   struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program prog;
   const char *reason;

   memset(out, 0, sizeof(*out));
   reason = d3d12_dxil_program_read(e->code, e->size, e->kind, zero_hash,
                                    &prog);
   if (reason == NULL)
      reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false,
                                                    1u, vi, out);
   if (reason != NULL || out->spirv == NULL) {
      printf("  FAIL view instancing translate %s: %s\n", e->name,
             reason != NULL ? reason : "(reason is NULL but no SPIR-V)");
      d3d12_shader_dxil_output_free(out);
      return false;
   }
   return true;
}

/* 一次编译的输入：视图掩码与两张表（与建管线状态时交给后端的
 * struct d3d12_gfx_view_instancing 相同的四个字段），以及设备不按视图取视口号时编出
 * 的顶点二进制的散列（FNV-1a，64 位）。 */
struct view_instancing_case {
   const char *name;
   struct d3d12_shader_dxil_view_instancing vi;
   uint64_t vertex_binary_fnv1a64;
};

static const struct view_instancing_case view_instancing_cases[] = {
   /* 不带视图实例化：单视图 */
   { "single view",
     { .view_mask = 0x0u },
     0xaa79a898fd8d819eull },
   /* 两个视图、位置 (0,0) 与 (0,1)：视图号表 0x4，没有视口表。探针 vinst_two 的
    * 管线状态（开发板实测建成行 vinst views=2 mask=0x3 id=0x4 vp=0x00000000
    * vp-out=0 variants=1） */
   { "two views, every view in viewport 0",
     { .view_mask = 0x3u, .view_index_to_view_id = 0x4u },
     0x47f92cd440784655ull },
   /* 探针 vinst_vp 的管线状态（开发板实测建成行 vinst views=2 mask=0x3 id=0x4
    * vp=0x00000100 vp-out=1 variants=1）：位置 (视口 0, 层 0) 与 (视口 1, 层 1)，
    * 视图 1 进 1 号视口 */
   { "vinst_vp: view 1 in viewport 1",
     { .view_mask = 0x3u, .view_index_to_view_id = 0x4u,
       .view_id_to_viewport = 0x100u, .viewport_output = true },
     0x9023f550b239faf9ull },
   /* 同两个视图反过来：视图 0 进 1 号视口、视图 1 进 0 号视口（视口表 0x1） */
   { "view 0 in viewport 1, view 1 in viewport 0",
     { .view_mask = 0x3u, .view_index_to_view_id = 0x4u,
       .view_id_to_viewport = 0x1u, .viewport_output = true },
     0x3ae6793c63c0fb15ull },
};

#define VIEW_INSTANCING_CASE_COUNT \
   (sizeof(view_instancing_cases) / sizeof(view_instancing_cases[0]))
/* 后两个输入带视口表，彼此方向相反 */
#define VIEW_INSTANCING_CASE_VP   2u
#define VIEW_INSTANCING_CASE_SWAP 3u

static uint64_t
fnv1a64(const void *data, size_t size)
{
   const unsigned char *bytes = data;
   uint64_t hash = 0xcbf29ce484222325ull;

   for (size_t i = 0; i < size; i++) {
      hash ^= bytes[i];
      hash *= 0x100000001b3ull;
   }
   return hash;
}

/* 顶点段读了哪些系统值：0 号视口的缩放与偏移，视口数组的地址与活动视口个数 */
struct vertex_sysvals {
   bool viewport_scale;
   bool viewport_offset;
   bool viewport_array_addr;
   bool viewport_array_count;
};

static struct vertex_sysvals
vertex_sysvals_used(const struct panvk_shader_variant *hw)
{
   return (struct vertex_sysvals){
      .viewport_scale = shader_uses_sysval(hw, graphics, viewport.scale),
      .viewport_offset = shader_uses_sysval(hw, graphics, viewport.offset),
      .viewport_array_addr =
         shader_uses_sysval(hw, graphics, viewport_array.addr),
      .viewport_array_count =
         shader_uses_sysval(hw, graphics, viewport_array.count),
   };
}

/* 顶点与常量颜色像素两段经生产入口编译。视图掩码与两张表的特化信息与
 * d3d12_shader_panvk.c 的 gfx_shader_compile 交给 PanVK 的相同：号 1 恒有，视口表
 * 非 0 时有号 2；视图掩码为 0 时不给特化信息。 */
static VkResult
compile_view_instancing(
   struct panvk_device *ldev,
   const struct panvk_d3d12_binding_layouts *layouts,
   const struct panvk_d3d12_gfx_state *state,
   const struct d3d12_shader_dxil_output *vs,
   const struct d3d12_shader_dxil_output *ps,
   const struct d3d12_shader_dxil_view_instancing *vi,
   struct panvk_shader **out_vs, struct panvk_shader **out_ps)
{
   const uint32_t values[2] = { vi->view_index_to_view_id,
                                vi->view_id_to_viewport };
   const VkSpecializationMapEntry entries[2] = {
      { .constantID = D3D12_VINST_SPEC_ID_VIEW_INDEX_TO_VIEW_ID,
        .offset = 0, .size = sizeof(values[0]) },
      { .constantID = D3D12_VINST_SPEC_ID_VIEW_ID_TO_VIEWPORT,
        .offset = sizeof(values[0]), .size = sizeof(values[1]) },
   };
   const VkSpecializationInfo spec = {
      .mapEntryCount = vi->viewport_output ? 2u : 1u,
      .pMapEntries = entries,
      .dataSize = sizeof(values),
      .pData = values,
   };
   const VkSpecializationInfo *spec_info =
      vi->view_mask != 0 ? &spec : NULL;
   struct panvk_shader *hull = NULL, *domain = NULL, *geometry = NULL;
   struct panvk_d3d12_gfx_shader_info info;

   memset(&info, 0, sizeof(info));
   return panvk_d3d12_internal_gfx_shader_compile(ldev, vs->spirv,
      vs->spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL,
      0, NULL, NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, ps->spirv,
      ps->spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, state,
      NULL, vi->view_mask, NULL, 0, spec_info, false, out_vs, NULL, NULL, &hull,
      &domain, &geometry, out_ps, &info);
}

static void
case_view_instancing_viewport(struct panvk_device *ldev,
                              const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   uint64_t per_view_hash[VIEW_INSTANCING_CASE_COUNT];
   char what[224];

   printf("  -- view instancing: the viewport of each view (D12-X12-VINST) "
          "--\n");

   /* 前提：D3D12 的内部设备是由 panvk_d3d12 的建设备入口建的，它打开这一项。 */
   CHECK(ldev->per_view_viewport_index,
         "the internal device built for D3D12 takes the viewport index per "
         "view");

   for (unsigned i = 0; i < VIEW_INSTANCING_CASE_COUNT; i++) {
      const struct view_instancing_case *c = &view_instancing_cases[i];
      struct d3d12_shader_dxil_output vs, ps;
      struct panvk_shader *plain_vs = NULL, *plain_ps = NULL;
      struct panvk_shader *per_view_vs = NULL, *per_view_ps = NULL;
      const struct panvk_shader_variant *hw;
      struct vertex_sysvals sysvals;
      uint64_t plain_hash = 0;
      VkResult result;

      per_view_hash[i] = 0;

      if (!gfx_translate_view_instancing(
             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], &c->vi,
             &vs))
         continue;
      if (!gfx_translate_view_instancing(
             &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], &c->vi,
             &ps)) {
         d3d12_shader_dxil_output_free(&vs);
         continue;
      }

      /* 设备不按视图取视口号：Vulkan 驱动建的设备的做法 */
      ldev->per_view_viewport_index = false;
      result = compile_view_instancing(ldev, layouts, &state, &vs, &ps,
                                       &c->vi, &plain_vs, &plain_ps);
      ldev->per_view_viewport_index = true;

      snprintf(what, sizeof(what),
               "%s: the device without per-view viewport indices compiles",
               c->name);
      CHECK(result == VK_SUCCESS && plain_vs != NULL && plain_ps != NULL,
            what);
      if (result == VK_SUCCESS && plain_vs != NULL && plain_ps != NULL) {
         hw = panvk_shader_hw_variant(plain_vs);
         sysvals = vertex_sysvals_used(hw);
         plain_hash = fnv1a64(hw->bin_ptr, hw->bin_size);

         snprintf(what, sizeof(what),
                  "%s: without per-view viewport indices the vertex stage "
                  "reads the sysvals of viewport 0 and no viewport array",
                  c->name);
         CHECK(sysvals.viewport_scale && sysvals.viewport_offset &&
                  !sysvals.viewport_array_addr &&
                  !sysvals.viewport_array_count,
               what);
         snprintf(what, sizeof(what),
                  "%s: without per-view viewport indices the vertex binary "
                  "is byte-identical to the one compiled before per-view "
                  "viewport indices existed (fnv1a64 %016llx, expected "
                  "%016llx)",
                  c->name, (unsigned long long)plain_hash,
                  (unsigned long long)c->vertex_binary_fnv1a64);
         CHECK(hw->bin_size != 0 &&
                  plain_hash == c->vertex_binary_fnv1a64,
               what);
         panvk_d3d12_internal_gfx_shader_destroy(ldev, plain_vs, NULL, NULL,
            NULL, NULL, NULL, plain_ps);
      }

      /* 设备按视图取视口号：D3D12 的内部设备的做法 */
      result = compile_view_instancing(ldev, layouts, &state, &vs, &ps,
                                       &c->vi, &per_view_vs, &per_view_ps);

      snprintf(what, sizeof(what),
               "%s: the device with per-view viewport indices compiles",
               c->name);
      CHECK(result == VK_SUCCESS && per_view_vs != NULL && per_view_ps != NULL,
            what);
      if (result == VK_SUCCESS && per_view_vs != NULL && per_view_ps != NULL) {
         hw = panvk_shader_hw_variant(per_view_vs);
         sysvals = vertex_sysvals_used(hw);
         per_view_hash[i] = fnv1a64(hw->bin_ptr, hw->bin_size);

         if (c->vi.viewport_output) {
            snprintf(what, sizeof(what),
                     "%s: the vertex stage reads the viewport array (address "
                     "and count), not the sysvals of viewport 0", c->name);
            CHECK(sysvals.viewport_array_addr && sysvals.viewport_array_count &&
                     !sysvals.viewport_scale && !sysvals.viewport_offset,
                  what);
            snprintf(what, sizeof(what),
                     "%s: the vertex binary differs from the one that keeps "
                     "every view in viewport 0", c->name);
            CHECK(per_view_hash[i] != plain_hash, what);
         } else {
            snprintf(what, sizeof(what),
                     "%s: no viewport table, the vertex stage reads the "
                     "sysvals of viewport 0 and no viewport array", c->name);
            CHECK(sysvals.viewport_scale && sysvals.viewport_offset &&
                     !sysvals.viewport_array_addr &&
                     !sysvals.viewport_array_count,
                  what);
            snprintf(what, sizeof(what),
                     "%s: no viewport table, the vertex binary is unchanged "
                     "(fnv1a64 %016llx)",
                     c->name, (unsigned long long)per_view_hash[i]);
            CHECK(per_view_hash[i] == c->vertex_binary_fnv1a64, what);
         }
         printf("  info view instancing \"%s\": vertex binary %u bytes, "
                "fnv1a64 %016llx without and %016llx with per-view viewport "
                "indices\n",
                c->name, hw->bin_size, (unsigned long long)plain_hash,
                (unsigned long long)per_view_hash[i]);
         panvk_d3d12_internal_gfx_shader_destroy(ldev, per_view_vs, NULL, NULL,
            NULL, NULL, NULL, per_view_ps);
      }

      d3d12_shader_dxil_output_free(&vs);
      d3d12_shader_dxil_output_free(&ps);
   }

   /* 视口表进入编出的程序：两个方向相反的视口表编出的二进制不同。 */
   if (per_view_hash[VIEW_INSTANCING_CASE_VP] != 0 &&
       per_view_hash[VIEW_INSTANCING_CASE_SWAP] != 0)
      CHECK(per_view_hash[VIEW_INSTANCING_CASE_VP] !=
               per_view_hash[VIEW_INSTANCING_CASE_SWAP],
            "the viewport table changes the vertex binary: view 1 in "
            "viewport 1 differs from view 1 in viewport 0");
}

/* 几何段：顶点、几何、片元三段一起编并链接。几何段用上面的最小直通几何着色器
 * （三角形进、三角形条带出），片段用常量颜色像素。给出的各段按 Vulkan 的阶段
 * 次序（顶点、几何、片元）带链接位交给编译器；顶点段的 next_stage_mask 是几何
 * 段，因此顶点段多编一份软件变体（panvk_vs_sw_variant_needed 的几何链一项）。
 * 几何段为空时与当前实现一致：case_vertex_only 与 case_vertex_fragment 交空码流
 * 各编一次，两段一路的行为不变。 */
static void
case_geometry_stage(struct panvk_device *ldev,
                    const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct panvk_shader *vs = NULL, *gs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   printf("  -- geometry stage: vertex, geometry and fragment compile together\n");

   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false, &state,
      NULL, ldev, layouts, NULL, 0, NULL, 0, NULL, 0, gfx_gs_passthrough_spirv,
      sizeof(gfx_gs_passthrough_spirv), &vs, NULL, NULL, &gs, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && gs != NULL && ps != NULL,
         "the vertex, geometry and constant-color fragment stages compile and "
         "link together");
   if (result == VK_SUCCESS && vs != NULL && gs != NULL && ps != NULL) {
      CHECK(info.has_fragment, "the three-stage summary has the fragment stage");
      CHECK(info.fragment_binary_size > 0,
            "the constant-color fragment compiles to a non-empty binary");
      CHECK(info.vertex_software_variant,
            "the vertex stage chains into the geometry stage and compiles its "
            "software variant");
      CHECK(!info.vertex_writes_point_size,
            "the three-stage vertex stage does not write a point size");
      printf("  info vertex+geometry+fragment: vertex %u bytes, fragment %u "
             "bytes, shared %u/%u bytes\n",
             info.vertex_binary_size, info.fragment_binary_size,
             info.vertex_shared_size, info.fragment_shared_size);

      panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, NULL, NULL,
         gs, ps);
   } else {
      panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, NULL, NULL,
         gs, ps);
   }
}

/* 未细分的补丁作几何段输入（D3D11.3 功能规范 11.8.1.1）：gfx_gs_patch3
 * （InputPatch<VSOut, 3>）经翻译库译成没有输入图元执行模式的 SPIR-V，编译状态给
 * 补丁列表与控制点数 3，顶点、几何、片元三段一起编并链接。控制点数与几何段对不上
 * 的三种（补丁输入却给 0、三角形输入却给 3、补丁输入配三角形列表）在进编译器之前
 * 按参数拒绝，不交对象。 */
static void
case_geometry_patch_input(struct panvk_device *ldev,
                          const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .geometry_input_patch_vertices = 3,
   };
   const struct d3d12_dxil_corpus_entry *vs_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO];
   const struct d3d12_dxil_corpus_entry *ps_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE];
   struct panvk_shader *vs = NULL, *gs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   struct d3d12_shader_dxil_output gs_spv;
   VkResult result;

   printf("  -- geometry stage with an untessellated 3-control-point patch "
          "input\n");

   if (!gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PATCH3],
                      D3D12_GFX_SHADER_GEOMETRY, false, NULL, &gs_spv))
      return;
   CHECK(gs_spv.geometry_patch_vertices == 3,
         "the patch-input geometry shader translates with 3 control points");

   /* 这份 SPIR-V 的几何段没有输入图元执行模式（Triangles、InputPoints 等都不写），
    * spirv-val 判它非法（Vulkan SDK 1.4.363 的 spirv-val 实测："Geometry execution
    * model entry points must specify exactly one of InputPoints, InputLines,
    * InputLinesAdjacency, Triangles or InputTrianglesAdjacency execution
    * modes."）；本驱动依赖
    * spirv_to_nir（vtn）不核这一条、仍然译出 NIR，info.gs.vertices_in 为 0。这里
    * 直接经 PanVK 的 D3D12 编译入口用的 panvk_d3d12_shader_spirv_to_nir 译一次，
    * 锁定这种宽松：上游 vtn 改成拒绝时本项先失败，而不是到编译入口才报"不符"。 */
   {
      nir_shader *gs_nir = NULL;
      VkResult vtn = panvk_d3d12_shader_spirv_to_nir(
         ldev, VK_SHADER_STAGE_GEOMETRY_BIT, gs_spv.spirv, gs_spv.spirv_size,
         gs_spv.entry_point, NULL, &gs_nir);

      CHECK(vtn == VK_SUCCESS && gs_nir != NULL,
            "spirv_to_nir accepts a geometry stage without an input primitive "
            "execution mode");
      if (gs_nir != NULL) {
         CHECK(gs_nir->info.gs.vertices_in == 0,
               "spirv_to_nir leaves vertices_in at 0 without an input "
               "primitive execution mode");
         CHECK(gs_nir->info.gs.output_primitive == MESA_PRIM_TRIANGLE_STRIP &&
                  gs_nir->info.gs.vertices_out == 3,
               "the patch-input geometry stage keeps its triangle strip output "
               "of 3 vertices");
         ralloc_free(gs_nir);
      }
   }

   result = gfx_compile_stages(vs_entry, ps_entry, false, &state, NULL, ldev,
                               layouts, NULL, 0, NULL, 0, NULL, 0, gs_spv.spirv,
                               gs_spv.spirv_size, &vs, NULL, NULL, &gs, &ps,
                               &info);
   CHECK(result == VK_SUCCESS && vs != NULL && gs != NULL && ps != NULL,
         "the vertex, patch-input geometry and fragment stages compile and "
         "link with the patch list topology");
   if (result == VK_SUCCESS && gs != NULL)
      CHECK(info.vertex_software_variant,
            "the vertex stage chains into the geometry stage and compiles its "
            "software variant");
   panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, NULL, NULL,
      gs, ps);
   vs = gs = ps = NULL;

   /* 补丁输入的几何段却不给控制点数。 */
   state.geometry_input_patch_vertices = 0;
   result = gfx_compile_stages(vs_entry, ps_entry, false, &state, NULL, ldev,
                               layouts, NULL, 0, NULL, 0, NULL, 0, gs_spv.spirv,
                               gs_spv.spirv_size, &vs, NULL, NULL, &gs, &ps,
                               &info);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && vs == NULL &&
            gs == NULL && ps == NULL,
         "a patch-input geometry stage without a control point count is "
         "rejected");

   /* 补丁输入配三角形列表。 */
   state.geometry_input_patch_vertices = 3;
   state.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
   result = gfx_compile_stages(vs_entry, ps_entry, false, &state, NULL, ldev,
                               layouts, NULL, 0, NULL, 0, NULL, 0, gs_spv.spirv,
                               gs_spv.spirv_size, &vs, NULL, NULL, &gs, &ps,
                               &info);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && vs == NULL &&
            gs == NULL && ps == NULL,
         "a geometry patch input with a triangle list topology is rejected");

   /* 三角形输入的几何段却给了控制点数。 */
   state.topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false, &state,
      NULL, ldev, layouts, NULL, 0, NULL, 0, NULL, 0, gfx_gs_passthrough_spirv,
      sizeof(gfx_gs_passthrough_spirv), &vs, NULL, NULL, &gs, &ps, &info);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && vs == NULL &&
            gs == NULL && ps == NULL,
         "a triangle-input geometry stage with a patch control point count is "
         "rejected");

   d3d12_shader_dxil_output_free(&gs_spv);
}

/* 带静态采样器的像素着色器：gfx_ps_sampler 的采样器 s0 按静态采样器进第 3 套
 * 的绑定 0（静态采样器先于描述符表匹配），纹理 t0 经表进第 0 套堆。与顶点段
 * 一起编并链接，片元段编成非空二进制。 */
static void
case_ps_static_sampler(struct panvk_device *ldev,
                       const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   const struct d3d12_root_signature *rs;
   VkResult result;

   rs = gfx_rsig_create();
   CHECK(rs != NULL, "root signature with one static sampler created");
   if (rs == NULL)
      return;

   result = gfx_compile(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_SAMPLER],
                        false, &state, ldev, layouts, rs, 0, &vs, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "the pixel shader with a static sampler compiles and links");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      CHECK(info.fragment_binary_size > 0,
            "the static-sampler fragment compiles to a non-empty binary");
      printf("  info ps_static_sampler: vertex %u bytes, fragment %u bytes\n",
             info.vertex_binary_size, info.fragment_binary_size);
      gfx_shader_destroy(ldev, vs, ps);
   }
   gfx_rsig_destroy();
}

/* 点图元变体：拓扑取点与三角形各编一次。编译产物与拓扑无关（点大小不在这里
 * 补，由绘制路径按 writes_point_size 判缺省值）。 */
static void
case_point_variant(struct panvk_device *ldev,
                   const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state point = {
      .topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_d3d12_gfx_state triangle = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_shader *vs_point = NULL, *ps_point = NULL;
   struct panvk_shader *vs_triangle = NULL, *ps_triangle = NULL;
   struct panvk_d3d12_gfx_shader_info point_info, triangle_info;
   VkResult point_result, triangle_result;

   point_result = gfx_compile(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], NULL, true,
      &point, ldev, layouts, NULL, 0, &vs_point, &ps_point, &point_info);
   CHECK(point_result == VK_SUCCESS && vs_point != NULL,
         "point-topology vertex shader compiles");

   triangle_result = gfx_compile(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], NULL, false,
      &triangle, ldev, layouts, NULL, 0, &vs_triangle, &ps_triangle,
      &triangle_info);
   CHECK(triangle_result == VK_SUCCESS && vs_triangle != NULL,
         "triangle-topology vertex shader compiles");

   if (point_result == VK_SUCCESS && vs_point != NULL &&
       triangle_result == VK_SUCCESS && vs_triangle != NULL) {
      CHECK(point_info.vertex_binary_size == triangle_info.vertex_binary_size,
            "the compiled vertex binary does not depend on the topology");
      CHECK(!point_info.vertex_writes_point_size &&
               !triangle_info.vertex_writes_point_size,
            "the vertex stage writes no point size in either variant");
      printf("  info point/triangle: binary %u/%u bytes\n",
             point_info.vertex_binary_size, triangle_info.vertex_binary_size);

      gfx_shader_destroy(ldev, vs_point, ps_point);
      gfx_shader_destroy(ldev, vs_triangle,
                                             ps_triangle);
   } else {
      gfx_shader_destroy(ldev, vs_point, ps_point);
      gfx_shader_destroy(ldev, vs_triangle,
                                             ps_triangle);
   }
}

/* 片元段的五项摘要（D12-GSH-PSSV）：像素系统值的语料各编一次，摘要五项与预期
 * 相同。写深度的三种写法（SV_Depth、SV_DepthGreaterEqual、SV_DepthLessEqual）
 * 只置"写深度"一位——编译结果只有这一位，不分保守方向；读 SV_Coverage 的输入
 * 与 discard 不置任何一位；不带系统值的常量颜色像素五项全假。只有顶点段时
 * 五项也全假（case_vertex_only）。
 *
 * 设备打开 multiViewport 时（内部逻辑设备按 D3D12 的多视口打开），PanVK 给每个
 * 片元着色器编进按视口号判深度的那一道，程序没写深度时补一条"深度 = 插值深度"
 * （docs/vulkan/raster/viewports/design.md），编译结果的写深度一位因此为真；只有
 * 显式要求提前深度测试的着色器例外（后端把深度写整条丢掉）。用例表里的写深度
 * 一位是程序自己的，期望值按这条规则从它推出。 */
struct fragment_summary_case {
   enum d3d12_dxil_corpus_id id;
   bool writes_depth;
   bool writes_stencil;
   bool writes_coverage;
   bool sample_shading;
   bool early_fragment_tests;
};

static void
case_fragment_summary(struct panvk_device *ldev,
                      const struct panvk_d3d12_binding_layouts *layouts)
{
   static const struct fragment_summary_case cases[] = {
      /* 原样：不带任何系统值。 */
      { D3D12_DXIL_CORPUS_GFX_PS_CONSTANT, false, false, false, false, false },
      /* 写深度的三种写法。 */
      { D3D12_DXIL_CORPUS_GFX_PS_DEPTH, true, false, false, false, false },
      { D3D12_DXIL_CORPUS_GFX_PS_DEPTH_GE, true, false, false, false, false },
      { D3D12_DXIL_CORPUS_GFX_PS_DEPTH_LE, true, false, false, false, false },
      /* 输出覆盖掩码与只读覆盖掩码。 */
      { D3D12_DXIL_CORPUS_GFX_PS_COVERAGE, false, false, true, false, false },
      { D3D12_DXIL_CORPUS_GFX_PS_COVERAGE_IN, false, false, false, false,
        false },
      /* 读 SV_SampleIndex 按采样执行。 */
      { D3D12_DXIL_CORPUS_GFX_PS_SAMPLEINDEX, false, false, false, true,
        false },
      /* 写模板参考值。 */
      { D3D12_DXIL_CORPUS_GFX_PS_STENCILREF, false, true, false, false, false },
      /* 显式要求提前深度测试。 */
      { D3D12_DXIL_CORPUS_GFX_PS_EARLYDEPTH, false, false, false, false, true },
      /* discard 不写覆盖掩码，也不算提前深度测试。 */
      { D3D12_DXIL_CORPUS_GFX_PS_DISCARD, false, false, false, false, false },
      /* 双源混合的形状：两个颜色输出也不置这五项。 */
      { D3D12_DXIL_CORPUS_GFX_PS_DUALSRC, false, false, false, false, false },
   };
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct panvk_d3d12_gfx_shader_info info;
   struct panvk_shader *vs = NULL, *ps = NULL;
   char what[128];
   VkResult result;
   const bool viewport_depth = ldev->vk.enabled_features.multiViewport;

   printf("  -- fragment summary: the pixel system-value corpus\n");
   printf("  info multiViewport %d: every fragment shader without early "
          "fragment tests writes depth when it is 1\n",
          viewport_depth ? 1 : 0);

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct d3d12_dxil_corpus_entry *ps_entry =
         &d3d12_dxil_corpus[cases[i].id];

      result = gfx_compile(
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], ps_entry,
         false, &state, ldev, layouts, NULL, 0, &vs, &ps, &info);
      if (result != VK_SUCCESS || vs == NULL || ps == NULL) {
         snprintf(what, sizeof(what), "%s: the pair compiles", ps_entry->name);
         CHECK(false, what);
         /* 编译失败时对象没有交出去；成功一半的情形也按失败收尾。 */
         gfx_shader_destroy(ldev, vs, ps);
         continue;
      }

      const bool want_depth =
         cases[i].writes_depth ||
         (viewport_depth && !cases[i].early_fragment_tests);
      snprintf(what, sizeof(what), "%s: summary writes depth %d",
               ps_entry->name, want_depth);
      CHECK(info.fragment_writes_depth == want_depth, what);
      snprintf(what, sizeof(what), "%s: summary writes stencil %d",
               ps_entry->name, cases[i].writes_stencil);
      CHECK(info.fragment_writes_stencil == cases[i].writes_stencil, what);
      snprintf(what, sizeof(what), "%s: summary writes coverage %d",
               ps_entry->name, cases[i].writes_coverage);
      CHECK(info.fragment_writes_coverage == cases[i].writes_coverage, what);
      snprintf(what, sizeof(what), "%s: summary runs per sample %d",
               ps_entry->name, cases[i].sample_shading);
      CHECK(info.fragment_sample_shading == cases[i].sample_shading, what);
      snprintf(what, sizeof(what), "%s: summary early fragment tests %d",
               ps_entry->name, cases[i].early_fragment_tests);
      CHECK(info.fragment_early_fragment_tests ==
               cases[i].early_fragment_tests, what);

      /* 摘要与编出的变体同源：五项都取自该变体的 pan_shader_info.fs。 */
      {
         const struct panvk_shader_variant *fs = panvk_shader_hw_variant(ps);

         snprintf(what, sizeof(what),
                  "%s: the summary matches the compiled variant's fs info",
                  ps_entry->name);
         CHECK(info.fragment_writes_depth == fs->info.fs.writes_depth &&
                  info.fragment_writes_stencil == fs->info.fs.writes_stencil &&
                  info.fragment_writes_coverage == fs->info.fs.writes_coverage &&
                  info.fragment_sample_shading == fs->info.fs.sample_shading &&
                  info.fragment_early_fragment_tests ==
                     fs->info.fs.early_fragment_tests,
               what);
         printf("  info %s: depth %d stencil %d coverage %d per_sample %d "
                "early %d\n",
                ps_entry->name, info.fragment_writes_depth ? 1 : 0,
                info.fragment_writes_stencil ? 1 : 0,
                info.fragment_writes_coverage ? 1 : 0,
                info.fragment_sample_shading ? 1 : 0,
                info.fragment_early_fragment_tests ? 1 : 0);
      }

      gfx_shader_destroy(ldev, vs, ps);
   }
}

/* ---- 写内存的两个阶段（D12-PSO-UAVS）--------------------------------- */

/* 内部设备是否启用了 fillModeNonSolid（经 panvk_d3d12_internal_gfx_caps 读）。
 * 内部设备同时启用 geometryShader（v10 且几何着色器开关打开时 PanVK 报告），
 * 顶点段的软件变体不看这一项也会编（邻接拓扑这一种用途）。 */
static bool
device_fill_mode_non_solid(struct panvk_device *ldev)
{
   struct panvk_d3d12_gfx_caps caps;

   memset(&caps, 0, sizeof(caps));
   return panvk_d3d12_internal_gfx_caps(ldev, &caps) && caps.fill_mode_non_solid;
}

/* 顶点段写 register(u0) 的原始 UAV 并做一次原子加，像素段写 register(u0) 的
 * RWTexture2D：两份各编一次，核对摘要的三位（顶点段写内存、顶点段的软件变体、
 * 片元段写内存）与设备特性一位。设备启用了 vertexPipelineStoresAndAtomics 时，
 * 写内存的顶点段多编一份软件变体，绘制按它改走计算路径。 */
static void
case_uav_stages(struct panvk_device *ldev,
                const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   const struct d3d12_root_signature *rs = gfx_uav_rsig_create();
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   printf("  -- uav: a vertex stage and a pixel stage that write memory\n");
   CHECK(rs != NULL, "the UAV table root signature is built");
   if (rs == NULL)
      return;

   result = gfx_compile(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_UAV],
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                        false, &state, ldev, layouts, rs, 0, &vs, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "a vertex shader writing RWByteAddressBuffer compiles");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      CHECK(info.vertex_writes_memory,
            "the summary reports that the vertex stage writes memory");
      CHECK(info.vertex_software_variant,
            "the summary reports that the vertex software variant is compiled");
      CHECK(info.vertex_stores_and_atomics,
            "the summary reports the device feature "
            "vertexPipelineStoresAndAtomics");
      CHECK(!info.fragment_writes_memory,
            "the pixel stage of the same pair does not write memory");
      CHECK(vs->variants[PANVK_VS_VARIANT_SW].bin_size != 0,
            "the software variant carries a binary");
      CHECK(vs->writes_memory,
            "PanVK records writes memory on the vertex shader object");
      printf("  info gfx_vs_uav: vertex %u bytes, software variant %u bytes, "
             "writes memory %d, feature %d\n",
             info.vertex_binary_size,
             vs->variants[PANVK_VS_VARIANT_SW].bin_size,
             info.vertex_writes_memory ? 1 : 0,
             info.vertex_stores_and_atomics ? 1 : 0);
      gfx_shader_destroy(ldev, vs, ps);
   }

   result = gfx_compile(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_UAV],
                        false, &state, ldev, layouts, rs, 0, &vs, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "a pixel shader writing RWTexture2D compiles");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      CHECK(info.fragment_writes_memory,
            "the summary reports that the pixel stage writes memory");
      /* 软件变体按 panvk_vs_sw_variant_needed 编：顶点段不写内存、填充模式是
       * 实心时，设备启用了 geometryShader（邻接拓扑可能用到）也会编一份，线框
       * 一例见 case_wireframe_variant。 */
      CHECK(!info.vertex_writes_memory && info.vertex_software_variant,
            "the vertex stage of the same pair writes no memory and has a "
            "software variant for a solid pipeline state because the device "
            "enables geometryShader");
      printf("  info gfx_ps_uav: vertex %u bytes, fragment %u bytes, fragment "
             "writes memory %d\n",
             info.vertex_binary_size, info.fragment_binary_size,
             info.fragment_writes_memory ? 1 : 0);
      gfx_shader_destroy(ldev, vs, ps);
   }

   gfx_uav_rsig_destroy();
}

/* 同样的顶点着色器编在报告里没有 vertexPipelineStoresAndAtomics 的设备上（开发板
 * 上关掉几何着色器的开关时是这一种）：摘要的写内存一位照实为真，特性一位为假，
 * 写内存不要求软件变体；填充模式是实心，也不为多边形模式编。物理设备的报告在
 * 建第二台设备期间临时改一项，建完恢复。 */
static void
case_uav_without_features(struct panvk_physical_device *phys)
{
   const bool was = phys->vk.supported_features.vertexPipelineStoresAndAtomics;
   struct panvk_device *ldev = NULL;
   struct panvk_d3d12_binding_layouts layouts;
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   memset(&layouts, 0, sizeof(layouts));
   phys->vk.supported_features.vertexPipelineStoresAndAtomics = false;

   printf("  -- uav: the same vertex shader on a device without "
          "vertexPipelineStoresAndAtomics\n");

   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   if (result == VK_SUCCESS && ldev != NULL) {
      CHECK(true, "the internal logical device builds without the writes-memory "
                  "feature reported");
      result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
      if (result == VK_SUCCESS && layouts_built(&layouts)) {
         const struct d3d12_root_signature *rs = gfx_uav_rsig_create();

         CHECK(rs != NULL, "the UAV table root signature is built for the "
                           "no-feature device");
         if (rs != NULL) {
            result = gfx_compile(
               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_UAV],
               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
               &state, ldev, &layouts, rs, 0, &vs, &ps, &info);
            CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
                  "the writing vertex shader still compiles without the "
                  "feature");
            if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
               CHECK(info.vertex_writes_memory,
                     "the writes memory bit is reported without the feature");
               CHECK(!info.vertex_stores_and_atomics,
                     "the feature bit is false on the device without it");
               /* 写内存不再要求软件变体（vs_sidefx 为假）；设备启用了
                * geometryShader，邻接拓扑这一种用途仍在，软件变体照编
                * （panvk_vs_sw_variant_needed）。 */
               CHECK(info.vertex_software_variant,
                     "the software variant is still compiled for the geometry "
                     "shader adjacency use without the writes-memory feature");
               printf("  info without the feature: writes memory %d, feature "
                      "%d, software variant %d\n",
                      info.vertex_writes_memory ? 1 : 0,
                      info.vertex_stores_and_atomics ? 1 : 0,
                      info.vertex_software_variant ? 1 : 0);
               gfx_shader_destroy(ldev, vs, ps);
            }
            gfx_uav_rsig_destroy();
         }
         panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
      } else {
         CHECK(false, "binding layouts for the no-feature device are built");
      }
      panvk_d3d12_internal_logical_device_destroy(ldev);
   } else {
      CHECK(false, "the internal logical device builds without the writes-memory "
                   "feature reported");
   }

   phys->vk.supported_features.vertexPipelineStoresAndAtomics = was;
}

/* 填充模式与软件变体：同一对不写内存的着色器（gfx_vs_position 加常量颜色）编在
 * 报告 fillModeNonSolid 的设备上。设备同时启用了 geometryShader，顶点段的软件
 * 变体在实心与线框两种管线状态下都编（邻接拓扑这一种用途恒在），这里核对两份
 * 都编出。物理设备的报告在建这台设备期间临时打开 fillModeNonSolid，建完恢复
 * （假 kmod 的设备不打开几何着色器的开关时不报告这一项）。 */
static void
case_wireframe_variant(struct panvk_physical_device *phys)
{
   const bool was = phys->vk.supported_features.fillModeNonSolid;
   struct panvk_device *ldev = NULL;
   struct panvk_d3d12_binding_layouts layouts;
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   memset(&layouts, 0, sizeof(layouts));
   phys->vk.supported_features.fillModeNonSolid = true;

   printf("  -- fill mode: solid and wireframe pipeline states on a device "
          "with fillModeNonSolid\n");

   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   CHECK(result == VK_SUCCESS && ldev != NULL,
         "the internal logical device builds with fillModeNonSolid reported");
   if (result == VK_SUCCESS && ldev != NULL) {
      CHECK(device_fill_mode_non_solid(ldev),
            "the internal device enables fillModeNonSolid");
      result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
      CHECK(result == VK_SUCCESS && layouts_built(&layouts),
            "binding layouts for the fillModeNonSolid device are built");
      if (result == VK_SUCCESS && layouts_built(&layouts)) {
         for (int wire = 0; wire <= 1; wire++) {
            state.wireframe = wire != 0;
            vs = NULL;
            ps = NULL;
            result = gfx_compile(
               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
               &state, ldev, &layouts, NULL, 0, &vs, &ps, &info);
            CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
                  wire ? "the wireframe pair compiles"
                       : "the solid pair compiles");
            if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
               CHECK(!info.vertex_writes_memory,
                     "the position vertex shader writes no memory");
               CHECK(info.vertex_software_variant,
                     "the vertex software variant is compiled in both fill "
                     "modes because the device enables geometryShader");
               CHECK(info.vertex_binary_size != 0,
                     "the hardware variant carries a binary");
               printf("  info fill mode %s: vertex %u bytes, software "
                      "variant %d\n",
                      wire ? "wireframe" : "solid", info.vertex_binary_size,
                      info.vertex_software_variant ? 1 : 0);
               gfx_shader_destroy(ldev, vs, ps);
            }
         }
         panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
      }
      panvk_d3d12_internal_logical_device_destroy(ldev);
   }

   phys->vk.supported_features.fillModeNonSolid = was;
}

/* 同样的三段编在报告里没有 geometryShader 的设备上（开发板上 RK_VK_GS=0 时是
 * 这一种）：编译入口在译成 NIR 之前写出阶段、入口名、字段与取值，返回
 * VK_ERROR_FEATURE_NOT_PRESENT，不调 PanVK，三个对象都不交出去。物理设备的报告
 * 在建第二台设备期间临时改一项，建完恢复。 */
static void
case_geometry_without_feature(struct panvk_physical_device *phys)
{
   const bool was = phys->vk.supported_features.geometryShader;
   struct panvk_device *ldev = NULL;
   struct panvk_d3d12_binding_layouts layouts;
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_shader *vs = NULL, *gs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   memset(&layouts, 0, sizeof(layouts));
   phys->vk.supported_features.geometryShader = false;

   printf("  -- geometry stage: the same three stages on a device without "
          "geometryShader\n");

   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   CHECK(result == VK_SUCCESS && ldev != NULL,
         "the internal logical device builds without geometryShader reported");
   if (result == VK_SUCCESS && ldev != NULL) {
      struct panvk_d3d12_gfx_caps caps;

      memset(&caps, 0, sizeof(caps));
      CHECK(panvk_d3d12_internal_gfx_caps(ldev, &caps) &&
               !caps.geometry_shader,
            "the internal device does not enable geometryShader");
      result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
      CHECK(result == VK_SUCCESS && layouts_built(&layouts),
            "binding layouts for the no-geometry device are built");
      if (result == VK_SUCCESS && layouts_built(&layouts)) {
         result = gfx_compile_stages(
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
            &state, NULL, ldev, &layouts, NULL, 0, NULL, 0, NULL, 0,
            gfx_gs_passthrough_spirv, sizeof(gfx_gs_passthrough_spirv), &vs,
            NULL, NULL, &gs, &ps, &info);
         CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && vs == NULL &&
                  gs == NULL && ps == NULL,
               "the three stages are rejected when geometryShader is not "
               "enabled");
         if (result == VK_SUCCESS)
            panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, NULL,
               NULL, gs, ps);
         panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
      } else {
         CHECK(false, "binding layouts for the no-geometry device are built");
      }
      panvk_d3d12_internal_logical_device_destroy(ldev);
   } else {
      CHECK(false, "the internal logical device builds without geometryShader "
                   "reported");
   }

   phys->vk.supported_features.geometryShader = was;
}

/* ---- 外壳与域两段（D12-GTS-TESS）---------------------------------------- */

/* 细分两段的编译状态：拓扑是补丁列表（外壳与域两段给出时唯一接受的拓扑）。 */
static const struct panvk_d3d12_gfx_state gfx_tess_state = {
   .topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
   .render_target_count = 1,
   .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
   .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   .alpha_to_coverage_enable = false,
};

/* 外壳与域两段：顶点、外壳、域、片元四段一起编并链接（拓扑补丁列表），四个
 * 对象都非空；外壳变体记下的输出控制点数是 4，域段变体的细分信息是四边形域、
 * 相等间隔（整数划分在 SPIR-V 里与 2 的幂同发成 SpacingEqual）与顺时针（ccw
 * 为假）。再加几何段编五段；没有细分段的三段与两段用例照旧（拓扑不是补丁
 * 列表）。 */
static void
case_tessellation_stage(struct panvk_device *ldev,
                        const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_shader *vs = NULL, *hs = NULL, *tes = NULL, *gs = NULL,
                       *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   printf("  -- tessellation: vertex, hull, domain and fragment compile "
          "together\n");

   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
      &gfx_tess_state, NULL, ldev, layouts, NULL, 0, hs_quad_spv,
      sizeof(hs_quad_spv), tes_quad_spv, sizeof(tes_quad_spv), NULL, 0, &vs,
      &hs, &tes, NULL, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && hs != NULL && tes != NULL &&
            ps != NULL,
         "the vertex, hull, domain and constant-color fragment stages compile "
         "and link together on the patch-list topology");
   if (result == VK_SUCCESS && vs != NULL && hs != NULL && tes != NULL &&
       ps != NULL) {
      CHECK(hs->vk.stage == MESA_SHADER_TESS_CTRL &&
               tes->vk.stage == MESA_SHADER_TESS_EVAL,
            "the hull and domain objects carry the tess-control and "
            "tess-evaluation stages");
      /* 编译时从外壳的 NIR 取输出布局，记下补丁大小（输出控制点数）；域段上
       * 的细分信息是外壳与域两段执行模式的并集（panvk_tess_merge_nir_info）。 */
      CHECK(hs->tess_layout.output_patch_size == 4,
            "the hull records 4 output control points in its tess layout");
      CHECK(tes->tess_info.mode == TESS_PRIMITIVE_QUADS,
            "the domain records the quad domain");
      CHECK(tes->tess_info.spacing == TESS_SPACING_EQUAL,
            "the domain records equal spacing (integer partitioning reaches "
            "SPIR-V as SpacingEqual)");
      CHECK(!tes->tess_info.ccw,
            "the domain records the clockwise order (ccw is false)");
      CHECK(info.has_fragment && info.fragment_binary_size > 0,
            "the four-stage summary has a non-empty fragment stage");
      printf("  info vertex+hull+domain+fragment: vertex %u bytes, fragment "
             "%u bytes, hull outputs %u control points\n",
             info.vertex_binary_size, info.fragment_binary_size,
             (unsigned)hs->tess_layout.output_patch_size);
      panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, hs, tes,
         NULL, ps);
   } else {
      panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, hs, tes,
         NULL, ps);
   }

   /* 再加几何段：五段一起编并链接。几何段的输入是三角形（细分输出的三角
    * 图元），与外壳的三角形输出相容。 */
   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
      &gfx_tess_state, NULL, ldev, layouts, NULL, 0, hs_quad_spv,
      sizeof(hs_quad_spv), tes_quad_spv, sizeof(tes_quad_spv),
      gfx_gs_passthrough_spirv, sizeof(gfx_gs_passthrough_spirv), &vs, &hs,
      &tes, &gs, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && hs != NULL && tes != NULL &&
            gs != NULL && ps != NULL,
         "the five stages including the geometry stage compile and link "
         "together");
   panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, hs, tes, gs,
      ps);

   /* 只给外壳一段（域段为空）：按参数拒绝，不交对象。 */
   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
      &gfx_tess_state, NULL, ldev, layouts, NULL, 0, hs_quad_spv,
      sizeof(hs_quad_spv), NULL, 0, NULL, 0, &vs, &hs, &tes, NULL, &ps,
      &info);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && vs == NULL && hs == NULL,
         "a hull stage without the domain stage is rejected");

   /* 只给域一段（外壳段为空）：同样拒绝。 */
   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
      &gfx_tess_state, NULL, ldev, layouts, NULL, 0, NULL, 0, tes_quad_spv,
      sizeof(tes_quad_spv), NULL, 0, &vs, &hs, &tes, NULL, &ps, &info);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && vs == NULL && tes == NULL,
         "a domain stage without the hull stage is rejected");

   /* 外壳输出 0 个控制点：编得出，编出的对象记 1（入口在译成 NIR 之后改为 1，
    * 控制点阶段不写输出）；配的域段不读控制点输入。 */
   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
      &gfx_tess_state, NULL, ldev, layouts, NULL, 0, hs_cp0_spv,
      sizeof(hs_cp0_spv), tes_cp0_spv, sizeof(tes_cp0_spv), NULL, 0, &vs, &hs,
      &tes, NULL, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && hs != NULL && tes != NULL &&
            ps != NULL,
         "a hull stage with 0 output control points compiles with its domain "
         "stage");
   if (result == VK_SUCCESS && hs != NULL) {
      /* 输出布局里的补丁大小是 1：入口在译成 NIR 之后把 0 改成 1，编译取的
       * 是改过的那一份。 */
      CHECK(hs->tess_layout.output_patch_size == 1,
            "the zero-control-point hull compiles with 1 output control "
            "point (the entry rewrites 0 to 1)");
      printf("  info hull with 0 control points: compiled %u output control "
             "points\n",
             (unsigned)hs->tess_layout.output_patch_size);
   }
   panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, hs, tes, NULL,
      ps);
}

/* 同样的四段编在报告里没有 tessellationShader 的设备上（开发板上关掉几何着色器
 * 开关时是这一种）：编译入口在译成 NIR 之前写出阶段、入口名、字段与取值，返回
 * VK_ERROR_FEATURE_NOT_PRESENT，不调 PanVK，四个对象都不交出去。物理设备的报告
 * 在建第二台设备期间临时改一项，建完恢复。 */
static void
case_tessellation_without_feature(struct panvk_physical_device *phys)
{
   const bool was = phys->vk.supported_features.tessellationShader;
   struct panvk_device *ldev = NULL;
   struct panvk_d3d12_binding_layouts layouts;
   struct panvk_shader *vs = NULL, *hs = NULL, *tes = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   memset(&layouts, 0, sizeof(layouts));
   phys->vk.supported_features.tessellationShader = false;

   printf("  -- tessellation: the same four stages on a device without "
          "tessellationShader\n");

   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   CHECK(result == VK_SUCCESS && ldev != NULL,
         "the internal logical device builds without tessellationShader "
         "reported");
   if (result == VK_SUCCESS && ldev != NULL) {
      struct panvk_d3d12_gfx_caps caps;

      memset(&caps, 0, sizeof(caps));
      CHECK(panvk_d3d12_internal_gfx_caps(ldev, &caps) &&
               !caps.tessellation_shader,
            "the internal device does not enable tessellationShader");
      result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
      CHECK(result == VK_SUCCESS && layouts_built(&layouts),
            "binding layouts for the no-tessellation device are built");
      if (result == VK_SUCCESS && layouts_built(&layouts)) {
         result = gfx_compile_stages(
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
            &gfx_tess_state, NULL, ldev, &layouts, NULL, 0, hs_quad_spv,
            sizeof(hs_quad_spv), tes_quad_spv, sizeof(tes_quad_spv), NULL, 0,
            &vs, &hs, &tes, NULL, &ps, &info);
         CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && vs == NULL &&
                  hs == NULL && tes == NULL && ps == NULL,
               "the four stages are rejected when tessellationShader is not "
               "enabled");
         if (result == VK_SUCCESS)
            panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, hs,
               tes, NULL, ps);
         panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
      } else {
         CHECK(false,
               "binding layouts for the no-tessellation device are built");
      }
      panvk_d3d12_internal_logical_device_destroy(ldev);
   } else {
      CHECK(false, "the internal logical device builds without "
                   "tessellationShader reported");
   }

   phys->vk.supported_features.tessellationShader = was;
}

/* ---- 细分之后的图元号（D12-GTS-TESS）------------------------------------ */

/* vkgeom 的外壳段从推常量读细分级别（两个 vec4，共 32 字节）。 */
#define TESS_PRIMID_PUSH_CONSTANT_SIZE 32u

/* 域段硬件变体二进制的 FNV-1a 散列：不带补丁号输出的那一种在改动前后逐字节相同，
 * 打印出来供比对。 */
static uint64_t
variant_binary_hash(const struct panvk_shader_variant *variant)
{
   const uint8_t *p = variant->bin_ptr;
   uint64_t h = 0xcbf29ce484222325ull;

   for (uint32_t i = 0; p != NULL && i < variant->bin_size; i++) {
      h ^= p[i];
      h *= 0x100000001b3ull;
   }
   return h;
}

/* vkgeom 的顶点与外壳段配给定的域段与片元段（片元段可空），四段或三段一起编。 */
static VkResult
tess_primid_compile(struct panvk_device *ldev,
                    const struct panvk_d3d12_binding_layouts *layouts,
                    const uint32_t *tes_spirv, size_t tes_spirv_size,
                    const uint32_t *fs_spirv, size_t fs_spirv_size,
                    struct panvk_shader **vs, struct panvk_shader **hs,
                    struct panvk_shader **tes, struct panvk_shader **ps)
{
   struct panvk_shader *gs = NULL;
   struct panvk_d3d12_gfx_shader_info info;

   *vs = *hs = *tes = *ps = NULL;
   memset(&info, 0, sizeof(info));
   return panvk_d3d12_internal_gfx_shader_compile(ldev, tess_vs_spv,
      sizeof(tess_vs_spv), "main", NULL, 0, NULL, NULL, 0, NULL, tess_tesc_spv,
      sizeof(tess_tesc_spv), "main", tes_spirv, tes_spirv_size, "main", NULL,
      0, NULL, fs_spirv, fs_spirv_size, fs_spirv != NULL ? "main" : NULL,
      layouts, TESS_PRIMID_PUSH_CONSTANT_SIZE, &gfx_tess_state, NULL, 0, NULL,
      0, NULL, false, vs, NULL, NULL, hs, tes, &gs, ps, &info);
}

/* 细分之后、没有几何段时，像素段读到的图元号由 tiler 从域段硬件变体写的补丁号
 * 装入（primitive_index_override = 域段写 PRIMITIVE_ID && 片元段读它）。三种
 * 片元段各编一次：读 gl_PrimitiveID 的、不读的、没有片元段的。没有片元段的一种
 * 排在最后：补丁号的写与位置的写同槽时它在后端的断言上中止进程。 */
static void
case_tessellation_primitive_id(struct panvk_device *ldev,
                               const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_shader *vs, *hs, *tes, *ps;
   VkResult result;

   printf("  -- tessellation: the patch id output of the domain hardware "
          "variant\n");

   /* 片元段不读图元号（vkgeom 的 P_TESS_TRI）：域段不写补丁号。 */
   result = tess_primid_compile(ldev, layouts, tess_tri_spv,
                                sizeof(tess_tri_spv), geom_fs_spv,
                                sizeof(geom_fs_spv), &vs, &hs, &tes, &ps);
   CHECK(result == VK_SUCCESS && tes != NULL && ps != NULL,
         "vkgeom tess_tri with a fragment stage that does not read "
         "gl_PrimitiveID compiles");
   if (result == VK_SUCCESS && tes != NULL && ps != NULL) {
      const struct panvk_shader_variant *hw = panvk_shader_hw_variant(tes);

      CHECK(!panvk_shader_only_variant(ps)->info.fs.reads_primitive_id,
            "the fragment stage does not read the primitive id");
      CHECK(!(hw->info.outputs_written & VARYING_BIT_PRIMITIVE_ID),
            "the domain hardware variant does not write the patch id");
      printf("  info domain hardware variant without the patch id: %u bytes, "
             "fnv1a 0x%016llx\n",
             hw->bin_size, (unsigned long long)variant_binary_hash(hw));
   }
   panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, hs, tes, NULL,
      ps);

   /* 片元段读图元号（vkgeom 的 P_TESS_PRIMID_FS）：域段写补丁号。 */
   result = tess_primid_compile(ldev, layouts, tess_primid_spv,
                                sizeof(tess_primid_spv), tess_primid_fs_spv,
                                sizeof(tess_primid_fs_spv), &vs, &hs, &tes,
                                &ps);
   CHECK(result == VK_SUCCESS && tes != NULL && ps != NULL,
         "vkgeom tess_primid with tess_primid_fs compiles");
   if (result == VK_SUCCESS && tes != NULL && ps != NULL) {
      const struct panvk_shader_variant *hw = panvk_shader_hw_variant(tes);

      CHECK(panvk_shader_only_variant(ps)->info.fs.reads_primitive_id,
            "the fragment stage reads the primitive id");
      CHECK(hw->info.outputs_written & VARYING_BIT_PRIMITIVE_ID,
            "the domain hardware variant writes the patch id for a fragment "
            "stage that reads gl_PrimitiveID");
      printf("  info domain hardware variant with the patch id: %u bytes\n",
             hw->bin_size);
   }
   panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, hs, tes, NULL,
      ps);

   /* 没有片元段：不知道片元段读不读，按读处理，写补丁号。断言中止进程时缓冲
    * 里的结果行会丢，先把前面两项的结果写出去。 */
   fflush(stdout);
   result = tess_primid_compile(ldev, layouts, tess_tri_spv,
                                sizeof(tess_tri_spv), NULL, 0, &vs, &hs, &tes,
                                &ps);
   CHECK(result == VK_SUCCESS && tes != NULL,
         "vkgeom tess_tri without a fragment stage compiles through the "
         "backend");
   if (result == VK_SUCCESS && tes != NULL) {
      const struct panvk_shader_variant *hw = panvk_shader_hw_variant(tes);

      CHECK(hw->info.outputs_written & VARYING_BIT_PRIMITIVE_ID,
            "the domain hardware variant writes the patch id when no fragment "
            "stage is compiled with it");
      CHECK(hw->info.outputs_written & VARYING_BIT_POS,
            "the domain hardware variant still writes the position");
   }
   panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, hs, tes, NULL,
      ps);
}

/* ---- 启用特性 ------------------------------------------- */

/* 带裁剪与剔除距离的顶点着色器（第一段语料 gfx_vs_clip），启用特性传进编译
 * 之后：顶点编出的固定槽 varying 掩码含距离两个槽（CLIP_DIST0、CULL_DIST0），
 * 编译对象记下的距离个数各是 1；与常量颜色像素链接时，片元段的裁剪与剔除
 * 距离检查编进程序（pan_shader_info 的 can_discard 为真）。can_discard 是
 * 启用特性的差分：这份像素着色器自己不 discard，检查是
 * panvk_nir_lower_fs_clip_distances 按启用特性插进去的。 */
/* ---- 网格管线的三段 ------------------------------------------
 *
 * 网格管线的组成照 MeshShader.md 的管线状态一节：网格段必须有，任务段（放大段）
 * 与像素段可选，不得有顶点、外壳、域与几何段，任务段不能单独给出，也不带流输出。
 * 三组各编一次：as_basic + ms_payload + ps_mesh_color（放大 + 网格 + 像素）、
 * ms_tri + ps_mesh_color（网格 + 像素）、ms_prim + ps_mesh_prim（网格的图元输出组
 * 对像素段）。成功时摘要的阶段掩码是 ALL_GRAPHICS 加任务与网格两位（0xdf），
 * 顶点段与外壳、域、几何段都交出空指针。 */
static VkResult
mesh_compile_group(struct panvk_device *ldev,
                   const struct panvk_d3d12_binding_layouts *layouts,
                   const struct d3d12_dxil_corpus_entry *task_entry,
                   const struct d3d12_dxil_corpus_entry *mesh_entry,
                   const struct d3d12_dxil_corpus_entry *ps_entry,
                   const struct panvk_d3d12_gfx_primitive_input *primitive_inputs,
                   uint32_t primitive_input_count, struct panvk_shader **out_task,
                   struct panvk_shader **out_mesh, struct panvk_shader **out_ps,
                   struct panvk_d3d12_gfx_shader_info *out_info)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct d3d12_shader_dxil_output task, mesh, ps;
   struct panvk_shader *vs = NULL, *hull = NULL, *domain = NULL, *geometry = NULL;
   VkResult result;

   memset(&task, 0, sizeof(task));
   memset(&mesh, 0, sizeof(mesh));
   memset(&ps, 0, sizeof(ps));
   *out_task = NULL;
   *out_mesh = NULL;
   *out_ps = NULL;
   memset(out_info, 0, sizeof(*out_info));

   if (task_entry != NULL &&
       !gfx_translate(task_entry, D3D12_GFX_SHADER_TASK, false, NULL, &task))
      return VK_ERROR_UNKNOWN;
   if (!gfx_translate(mesh_entry, D3D12_GFX_SHADER_MESH, false, NULL, &mesh) ||
       !gfx_translate(ps_entry, D3D12_GFX_SHADER_PIXEL, false, NULL, &ps)) {
      d3d12_shader_dxil_output_free(&task);
      d3d12_shader_dxil_output_free(&mesh);
      return VK_ERROR_UNKNOWN;
   }

   result = panvk_d3d12_internal_gfx_shader_compile(
      ldev, NULL, 0, NULL, task.spirv, task.spirv_size,
      task_entry != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL,
      mesh.spirv, mesh.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0,
      NULL, NULL, 0, NULL, NULL, 0, NULL, ps.spirv, ps.spirv_size,
      D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state, NULL, 0,
      primitive_inputs, primitive_input_count, NULL, false, &vs, out_task, out_mesh,
      &hull, &domain, &geometry, out_ps, out_info);

   CHECK(vs == NULL, "a mesh pipeline hands out no vertex object");
   CHECK(hull == NULL && domain == NULL && geometry == NULL,
         "a mesh pipeline hands out no hull, domain or geometry object");

   d3d12_shader_dxil_output_free(&task);
   d3d12_shader_dxil_output_free(&mesh);
   d3d12_shader_dxil_output_free(&ps);
   return result;
}

static void
case_mesh_stages(struct panvk_device *ldev,
                 const struct panvk_d3d12_binding_layouts *layouts)
{
   /* ms_prim 的图元输出组有 PRIMCOLOR0（寄存器 1、掩码 0xf），ps_mesh_prim 读的
    * 同一语义在寄存器 1（dxc -dumpbin 的输入签名，见下面对 NIR 的核对），编译入口
    * 按这张表把像素段的这一项标成每图元。SV_PrimitiveID 是系统值，不进这张表
    * （由网格段写出的图元号提供）。 */
   static const struct panvk_d3d12_gfx_primitive_input prim_inputs[] = {
      { .location = 1, .mask = 0xfu },
   };
   static const struct {
      enum d3d12_dxil_corpus_id task;
      enum d3d12_dxil_corpus_id mesh;
      enum d3d12_dxil_corpus_id pixel;
      bool has_task;
      bool has_primitive_inputs;
      const char *name;
   } groups[] = {
      { D3D12_DXIL_CORPUS_AS_BASIC, D3D12_DXIL_CORPUS_MS_PAYLOAD,
        D3D12_DXIL_CORPUS_PS_MESH_COLOR, true, false, "as_basic+ms_payload" },
      { D3D12_DXIL_CORPUS_AS_BASIC, D3D12_DXIL_CORPUS_MS_TRI,
        D3D12_DXIL_CORPUS_PS_MESH_COLOR, false, false, "ms_tri" },
      { D3D12_DXIL_CORPUS_AS_BASIC, D3D12_DXIL_CORPUS_MS_PRIM,
        D3D12_DXIL_CORPUS_PS_MESH_PRIM, false, true, "ms_prim" },
   };
   struct panvk_shader *task_shader = NULL, *mesh_shader = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   char what[96];
   VkResult result;
   unsigned i;

   for (i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
      const struct panvk_d3d12_gfx_primitive_input *prim =
         groups[i].has_primitive_inputs ? prim_inputs : NULL;
      const uint32_t prim_count =
         groups[i].has_primitive_inputs
            ? (uint32_t)(sizeof(prim_inputs) / sizeof(prim_inputs[0]))
            : 0u;

      task_shader = NULL;
      mesh_shader = NULL;
      ps = NULL;
      result = mesh_compile_group(
         ldev, layouts,
         groups[i].has_task ? &d3d12_dxil_corpus[groups[i].task] : NULL,
         &d3d12_dxil_corpus[groups[i].mesh],
         &d3d12_dxil_corpus[groups[i].pixel], prim, prim_count, &task_shader,
         &mesh_shader, &ps, &info);

      snprintf(what, sizeof(what), "mesh pipeline %s compiles and links",
               groups[i].name);
      CHECK(result == VK_SUCCESS, what);
      if (result != VK_SUCCESS)
         continue;

      snprintf(what, sizeof(what), "mesh pipeline %s hands out the mesh object",
               groups[i].name);
      CHECK(mesh_shader != NULL, what);
      snprintf(what, sizeof(what),
               "mesh pipeline %s hands out the task object only with a task "
               "stage", groups[i].name);
      CHECK((task_shader != NULL) == groups[i].has_task, what);
      snprintf(what, sizeof(what), "mesh pipeline %s hands out the pixel object",
               groups[i].name);
      CHECK(ps != NULL, what);
      CHECK(info.has_fragment,
            "the mesh pipeline summary has a fragment stage");
      CHECK(info.stage_mask == 0xdfu,
            "a mesh pipeline binds descriptor sets and push constants to "
            "ALL_GRAPHICS with TASK and MESH (0xdf)");
      printf("  info mesh %s: stage mask 0x%x, mesh %s, task %s, pixel %s\n",
             groups[i].name, info.stage_mask,
             mesh_shader != NULL ? "given" : "none",
             task_shader != NULL ? "given" : "none",
             ps != NULL ? "given" : "none");

      panvk_d3d12_internal_gfx_shader_destroy(ldev, NULL, task_shader,
                                              mesh_shader, NULL, NULL, NULL, ps);
   }

   /* 编译入口交回之后 NIR 已由 PanVK 的编译框架释放，标注的效果只能在编译入口的
    * 同一步上核对：把 ps_mesh_prim 译成像素段的 NIR（与编译入口同一个
    * panvk_d3d12_shader_spirv_to_nir），直接调编译入口用的标注函数。PRIMCOLOR0
    * 在寄存器 1、四个分量（dxc -dumpbin 的输入签名；SV_Position 与 SV_PrimitiveID
    * 是系统值，不占位置号），翻译库按起始行与起始列把它放在位置 1；NIR 里通用
    * varying 的位置号从 VARYING_SLOT_VAR0（32）起，变量记在 33。掩码覆盖不到四个
    * 分量时不标，覆盖时标一项：两个方向都断言。 */
   {
      struct d3d12_shader_dxil_output ps_out;
      struct nir_shader *frag = NULL;
      const struct panvk_d3d12_gfx_primitive_input covered[] = {
         { .location = 1, .mask = 0xfu },
      };
      const struct panvk_d3d12_gfx_primitive_input partial[] = {
         { .location = 1, .mask = 0x3u },
      };
      unsigned marked;
      unsigned at_location = 0;
      bool marked_at_location = false;

      memset(&ps_out, 0, sizeof(ps_out));
      if (gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_PRIM],
                        D3D12_GFX_SHADER_PIXEL, false, NULL, &ps_out) &&
          panvk_d3d12_shader_spirv_to_nir(
             ldev, VK_SHADER_STAGE_FRAGMENT_BIT, ps_out.spirv,
             ps_out.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL,
             &frag) == VK_SUCCESS &&
          frag != NULL) {
         /* 先给覆盖不到四个分量的掩码：标不上，置假的断言才有意义。 */
         marked = panvk_d3d12_gfx_mark_primitive_inputs(frag, partial, 1);
         CHECK(marked == 0,
               "a mask that does not cover the input marks no pixel input");
         nir_foreach_variable_with_modes(var, frag, nir_var_shader_in) {
            if (var->data.location != VARYING_SLOT_VAR0 + 1)
               continue;
            at_location++;
            marked_at_location = var->data.per_primitive;
         }
         CHECK(at_location == 1,
               "ps_mesh_prim has one input variable at location 1");
         CHECK(!marked_at_location,
               "the pixel input at location 1 stays per-vertex for a partial "
               "mask");

         marked = panvk_d3d12_gfx_mark_primitive_inputs(frag, covered, 1);
         CHECK(marked == 1,
               "the location and mask from the stage link mark one pixel "
               "input");
         at_location = 0;
         marked_at_location = false;
         nir_foreach_variable_with_modes(var, frag, nir_var_shader_in) {
            if (var->data.location != VARYING_SLOT_VAR0 + 1)
               continue;
            at_location++;
            marked_at_location = var->data.per_primitive;
         }
         CHECK(at_location == 1 && marked_at_location,
               "the pixel input at location 1 has data.per_primitive set");
      } else {
         CHECK(false, "ps_mesh_prim translated to NIR for the marking check");
      }

      ralloc_free(frag);
      d3d12_shader_dxil_output_free(&ps_out);
   }

   /* 只有放大段、没有网格段：拒绝（任务段不能单独给出）。 */
   {
      struct d3d12_shader_dxil_output task;
      struct panvk_d3d12_gfx_state state = {
         .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
         .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      };
      struct panvk_shader *out_vs = NULL, *out_task = NULL, *out_mesh = NULL;
      struct panvk_shader *out_hull = NULL, *out_dom = NULL, *out_geom = NULL;
      struct panvk_shader *out_ps = NULL;

      memset(&task, 0, sizeof(task));
      memset(&info, 0, sizeof(info));
      if (gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_AS_BASIC],
                        D3D12_GFX_SHADER_TASK, false, NULL, &task)) {
         result = panvk_d3d12_internal_gfx_shader_compile(
            ldev, NULL, 0, NULL, task.spirv, task.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL, 0, NULL,
            NULL, 0, NULL, NULL, 0, NULL, NULL, 0, NULL, layouts, 0, &state,
            NULL, 0, NULL, 0, NULL, false, &out_vs, &out_task, &out_mesh, &out_hull,
            &out_dom, &out_geom, &out_ps, &info);
         CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
               "a task stage without the mesh stage is rejected");
         d3d12_shader_dxil_output_free(&task);
      }
   }

   /* 网格段与流输出一起给出：拒绝（流输出不得与网格段同用）。 */
   {
      struct d3d12_shader_dxil_output mesh;
      struct panvk_d3d12_gfx_state state = {
         .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
         .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      };
      struct panvk_d3d12_xfb_plan xfb_plan;
      struct panvk_shader *out_vs = NULL, *out_task = NULL, *out_mesh = NULL;
      struct panvk_shader *out_hull = NULL, *out_dom = NULL, *out_geom = NULL;
      struct panvk_shader *out_ps = NULL;

      memset(&mesh, 0, sizeof(mesh));
      memset(&xfb_plan, 0, sizeof(xfb_plan));
      xfb_plan.count = 1;
      memset(&info, 0, sizeof(info));
      if (gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI],
                        D3D12_GFX_SHADER_MESH, false, NULL, &mesh)) {
         result = panvk_d3d12_internal_gfx_shader_compile(
            ldev, NULL, 0, NULL, NULL, 0, NULL, mesh.spirv, mesh.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL, 0, NULL,
            NULL, 0, NULL, NULL, 0, NULL, layouts, 0, &state, &xfb_plan, 0,
            NULL, 0, NULL, false, &out_vs, &out_task, &out_mesh, &out_hull, &out_dom,
            &out_geom, &out_ps, &info);
         CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
               "stream output with a mesh stage is rejected");
         d3d12_shader_dxil_output_free(&mesh);
      }
   }
}

/* ---- 网格与放大段的序列化往返 --------------------------------------------- */

/* 两个网格或放大着色器对象的各变体二进制与工作区大小相同。网格与放大段的主段
 * 降低成计算程序，cs.local_size 随序列化走；光栅段也按计算阶段写。 */
static bool
mesh_shader_round_equal(const struct panvk_shader *a, const struct panvk_shader *b)
{
   const unsigned count = panvk_shader_num_variants(a->vk.stage);
   unsigned i;

   for (i = 0; i < count; i++) {
      const struct panvk_shader_variant *va = &a->variants[i];
      const struct panvk_shader_variant *vb = &b->variants[i];

      if (va->bin_size != vb->bin_size)
         return false;
      if (va->bin_size != 0 &&
          memcmp(va->bin_ptr, vb->bin_ptr, va->bin_size) != 0)
         return false;
      if ((a->vk.stage == MESA_SHADER_MESH || a->vk.stage == MESA_SHADER_TASK) &&
          memcmp(&va->cs.local_size, &vb->cs.local_size,
                 sizeof(va->cs.local_size)) != 0)
         return false;
   }
   return true;
}

/* 一个着色器对象经 PanVK 的序列化与读回入口往返；失败时回空并写 FAIL 行。 */
static struct panvk_shader *
mesh_shader_roundtrip(struct panvk_device *ldev, struct panvk_shader *shader,
                      const char *what)
{
   struct blob payload;
   struct panvk_shader *out = NULL;

   blob_init(&payload);
   if (panvk_d3d12_shader_serialize(ldev, shader, &payload) != VK_SUCCESS ||
       payload.size == 0 ||
       panvk_d3d12_shader_deserialize(ldev, payload.data, payload.size, &out) !=
          VK_SUCCESS) {
      out = NULL;
   }
   blob_finish(&payload);
   CHECK(out != NULL, what);
   return out;
}

/* as_basic 加 ms_payload 配 ps_mesh_color 编出，再把放大、网格与像素三个对象各经
 * 序列化与读回往返：mesh_layout 逐字节、mesh_has_task、裁剪与剔除个数、
 * task_payload_B（as_basic 的 4 字节载荷）、主段 cs.local_size 与各变体二进制
 * 相同。PanVK 的写出与读回在起点上已完整（设计报告第 6.3 节逐项核过），这一例把
 * 三类里网格与放大两段的往返补上并固定下来。 */
static void
case_mesh_serialization_roundtrip(
   struct panvk_device *ldev, const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_shader *task = NULL, *mesh = NULL, *ps = NULL;
   struct panvk_shader *task_rt, *mesh_rt, *ps_rt;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;
   const struct panvk_shader_variant *task_main;
   const struct panvk_shader_variant *mesh_main;

   printf("  -- case: mesh and amplification stages serialize and deserialize\n");
   result = mesh_compile_group(ldev, layouts,
                               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_AS_BASIC],
                               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_PAYLOAD],
                               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_PS_MESH_COLOR],
                               NULL, 0, &task, &mesh, &ps, &info);
   CHECK(result == VK_SUCCESS && task != NULL && mesh != NULL && ps != NULL,
         "the amplification plus mesh group compiles for the round trip");
   if (result != VK_SUCCESS || task == NULL || mesh == NULL || ps == NULL) {
      panvk_d3d12_internal_gfx_shader_destroy(ldev, NULL, task, mesh, NULL, NULL,
                                              NULL, ps);
      return;
   }

   task_rt = mesh_shader_roundtrip(ldev, task, "the task object round-trips");
   mesh_rt = mesh_shader_roundtrip(ldev, mesh, "the mesh object round-trips");
   ps_rt = mesh_shader_roundtrip(ldev, ps, "the pixel object round-trips");

   CHECK(task->task_payload_B == 4u && task_rt != NULL &&
            task_rt->task_payload_B == task->task_payload_B,
         "the task object keeps the four byte payload across the round trip");
   CHECK(mesh->mesh_has_task && mesh_rt != NULL &&
            mesh_rt->mesh_has_task == mesh->mesh_has_task,
         "the mesh object keeps the has-task bit across the round trip");
   CHECK(mesh_rt != NULL &&
            mesh_rt->clip_distance_array_size == mesh->clip_distance_array_size &&
            mesh_rt->cull_distance_array_size == mesh->cull_distance_array_size,
         "the mesh object keeps the clip and cull distance counts");
   CHECK(mesh_rt != NULL &&
            memcmp(&mesh_rt->mesh_layout, &mesh->mesh_layout,
                   sizeof(mesh->mesh_layout)) == 0,
         "the mesh layout is byte for byte the same after the round trip");
   task_main = &task->variants[PANVK_TS_VARIANT_MAIN];
   mesh_main = &mesh->variants[PANVK_MS_VARIANT_MAIN];
   CHECK(task_rt != NULL && mesh_rt != NULL &&
            memcmp(&task_rt->variants[PANVK_TS_VARIANT_MAIN].cs.local_size,
                   &task_main->cs.local_size,
                   sizeof(task_main->cs.local_size)) == 0 &&
            memcmp(&mesh_rt->variants[PANVK_MS_VARIANT_MAIN].cs.local_size,
                   &mesh_main->cs.local_size,
                   sizeof(mesh_main->cs.local_size)) == 0,
         "the main variants keep their workgroup size");
   CHECK(task_rt != NULL && mesh_rt != NULL && ps_rt != NULL &&
            mesh_shader_round_equal(task, task_rt) &&
            mesh_shader_round_equal(mesh, mesh_rt) &&
            mesh_shader_round_equal(ps, ps_rt),
         "every variant binary is the same after the round trip");

   panvk_d3d12_internal_gfx_shader_destroy(ldev, NULL, task_rt, mesh_rt, NULL,
                                           NULL, NULL, ps_rt);
   panvk_d3d12_internal_gfx_shader_destroy(ldev, NULL, task, mesh, NULL, NULL,
                                           NULL, ps);
}

static void
case_vs_clip_features(struct panvk_device *ldev,
                      const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   printf("  -- enabled features: clip and cull distances\n");

   result = gfx_compile(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_CLIP],
                        NULL, false, &state, ldev, layouts, NULL, 0, &vs,
                        &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL,
         "the clip-distance vertex shader compiles with the enabled features");
   if (result == VK_SUCCESS && vs != NULL) {
      const struct panvk_shader_variant *variant = panvk_shader_hw_variant(vs);
      const uint32_t clip_cull_bits =
         (uint32_t)VARYING_BIT_CLIP_DIST0 | (uint32_t)VARYING_BIT_CULL_DIST0;

      CHECK((variant->info.varyings.fixed_varyings & clip_cull_bits) ==
               clip_cull_bits,
            "the compiled fixed varying mask carries the clip and cull slots");
      CHECK(vs->clip_distance_array_size == 1 &&
               vs->cull_distance_array_size == 1,
            "the compiled vertex shader records one clip and one cull "
            "component");
      printf("  info gfx_vs_clip: vertex binary %u bytes, fixed varying "
             "mask 0x%08x\n",
             info.vertex_binary_size,
             variant->info.varyings.fixed_varyings);
      gfx_shader_destroy(ldev, vs, ps);
   }

   result = gfx_compile(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_CLIP],
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                        false, &state, ldev, layouts, NULL, 0, &vs, &ps,
                        &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "the clip-distance vertex and constant-color fragment link with the "
         "enabled features");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      const struct panvk_shader_variant *fs = panvk_shader_hw_variant(ps);

      CHECK(fs->info.fs.can_discard,
            "the fragment stage carries the clip/cull discard checks");
      printf("  info gfx_vs_clip+ps_constant: vertex %u bytes, fragment %u "
             "bytes, fragment can_discard %d\n",
             info.vertex_binary_size, info.fragment_binary_size,
             fs->info.fs.can_discard ? 1 : 0);
      gfx_shader_destroy(ldev, vs, ps);
   }

   /* 像素着色器读裁剪距离（D3D 允许像素输入用 SV_ClipDistance）：翻译库把它发成
    * 片元阶段的 ClipDistance 输入，码流声明 ClipDistance 能力，设备报告
    * shaderClipDistance 时两段仍然编出并链接。 */
   result = gfx_compile(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_CLIP],
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CLIP],
                        false, &state, ldev, layouts, NULL, 0, &vs, &ps,
                        &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "a pixel shader that reads SV_ClipDistance0 links with the "
         "clip-distance vertex shader");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      printf("  info gfx_vs_clip+ps_clip: vertex %u bytes, fragment %u bytes\n",
             info.vertex_binary_size, info.fragment_binary_size);
      gfx_shader_destroy(ldev, vs, ps);
   }
}

/* ---- 流输出表（D12-GTS-SO）---------------------------------------------- */

/* 用例的期望值（每项是缓冲、字节偏移、槽、分量起点与分量掩码，按（缓冲，字节
 * 偏移）排好）按 D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY 的字段与下文 xfb_*
 * 声明的追加次序推出。 */
struct xfb_want {
   uint8_t buffer;
   uint16_t offset;
   uint8_t location;
   uint8_t component_offset;
   uint8_t component_mask;
};

/* 写一个输出槽：components 个 32 位浮点的变量，location_frac 是它在槽内的起点。
 * 只为 info.outputs_written 与 NIR 的形状，不编二进制。 */
static void
xfb_store_vec(nir_builder *b, unsigned location, unsigned components,
              unsigned location_frac)
{
   nir_variable *var = nir_variable_create(
      b->shader, nir_var_shader_out, glsl_vec_type(components), "xfb output");

   var->data.location = location;
   var->data.location_frac = location_frac;
   nir_store_var(b, var, nir_imm_zero(b, components, 32),
                 BITFIELD_MASK(components));
}

/* 用例 A 的顶点着色器：位置、位置 1 的 .xy 与 .zw 两个变量、位置 2 的 .xyz、位置 3
 * 的 .xyzw。 */
static nir_shader *
build_xfb_vs_case_a(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "d3d12 xfb case A");

   xfb_store_vec(&b, VARYING_SLOT_POS, 4, 0);
   xfb_store_vec(&b, VARYING_SLOT_VAR0 + 1, 2, 0);
   xfb_store_vec(&b, VARYING_SLOT_VAR0 + 1, 2, 2);
   xfb_store_vec(&b, VARYING_SLOT_VAR0 + 2, 3, 0);
   xfb_store_vec(&b, VARYING_SLOT_VAR0 + 3, 4, 0);

   return b.shader;
}

/* 用例 B 的几何着色器：流 0 写位置 1 的 vec4，流 1 写位置 2 的 vec4 与位置 3 的
 * vec2。 */
static nir_shader *
build_xfb_gs_case_b(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "d3d12 xfb case B");

   xfb_store_vec(&b, VARYING_SLOT_VAR0 + 1, 4, 0);
   xfb_store_vec(&b, VARYING_SLOT_VAR0 + 2, 4, 0);
   xfb_store_vec(&b, VARYING_SLOT_VAR0 + 3, 2, 0);

   return b.shader;
}

/* 用例 C 的顶点着色器：位置、合并成一个紧凑数组的 5 个裁剪与 1 个剔除距离（SPIR-V
 * 送进 vk_spirv_to_nir 之后、PanVK 搬返回 CULL_DIST0 之前的形状）、层号。 */
static nir_shader *
build_xfb_vs_case_c(void)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "d3d12 xfb case C");
   nir_variable *distances, *layer;
   unsigned i;

   xfb_store_vec(&b, VARYING_SLOT_POS, 4, 0);

   /* 五个裁剪距离加一个剔除距离：合并数组从 CLIP_DIST0 起占六个分量，后两个落在
    * CLIP_DIST1 槽上（与 vk_spirv_to_nir 合并之后的变量相同）。 */
   distances = nir_variable_create(
      b.shader, nir_var_shader_out, glsl_array_type(glsl_float_type(), 6, 0),
      "gl_ClipDistance");
   distances->data.location = VARYING_SLOT_CLIP_DIST0;
   distances->data.compact = true;
   for (i = 0; i < 6; i++) {
      nir_deref_instr *deref = nir_build_deref_array_imm(
         &b, nir_build_deref_var(&b, distances), i);

      nir_store_deref(&b, deref, nir_imm_float(&b, 0.0f), 0x1);
   }
   b.shader->info.clip_distance_array_size = 5;
   b.shader->info.cull_distance_array_size = 1;

   layer = nir_variable_create(b.shader, nir_var_shader_out, glsl_int_type(),
                               "gl_Layer");
   layer->data.location = VARYING_SLOT_LAYER;
   nir_store_var(&b, layer, nir_imm_int(&b, 0), 0x1);

   return b.shader;
}

/* 核一张建好的流输出信息：项逐项相同，缓冲、流、步长与缓冲到流的对应也相同。 */
static void
check_xfb_plan(const nir_shader *nir, const char *what,
               const struct xfb_want *want, unsigned want_count,
               uint8_t buffers_written, uint8_t streams_written,
               const uint16_t *strides, const uint8_t *buffer_to_stream)
{
   const nir_xfb_info *xfb = nir->xfb_info;
   char msg[192];
   unsigned i, b, varying_total = 0;

   snprintf(msg, sizeof(msg), "%s: the plan is applied to the NIR", what);
   CHECK(xfb != NULL, msg);
   if (xfb == NULL)
      return;

   snprintf(msg, sizeof(msg), "%s: %u output(s) are captured", what, want_count);
   CHECK(xfb->output_count == want_count, msg);

   for (i = 0; i < want_count && i < xfb->output_count; i++) {
      const nir_xfb_output_info *out = &xfb->outputs[i];

      snprintf(msg, sizeof(msg),
               "%s: output %u is buffer %u offset %u, slot %u, component %u, "
               "mask 0x%x", what, i, out->buffer, out->offset, out->location,
               out->component_offset, out->component_mask);
      CHECK(out->buffer == want[i].buffer && out->offset == want[i].offset &&
               out->location == want[i].location &&
               out->component_offset == want[i].component_offset &&
               out->component_mask == want[i].component_mask,
            msg);
   }

   snprintf(msg, sizeof(msg), "%s: buffers written 0x%x, streams written 0x%x",
            what, buffers_written, streams_written);
   CHECK(xfb->buffers_written == buffers_written &&
            xfb->streams_written == streams_written,
         msg);

   for (b = 0; b < 4; b++) {
      snprintf(msg, sizeof(msg),
               "%s: buffer %u carries stride %u bytes and stream %u", what, b,
               strides[b], buffer_to_stream[b]);
      if (buffers_written & BITFIELD_BIT(b)) {
         CHECK(xfb->buffers[b].stride == strides[b] &&
                  xfb->buffer_to_stream[b] == buffer_to_stream[b],
               msg);
      } else {
         CHECK(!(xfb->buffers_written & BITFIELD_BIT(b)), msg);
      }
      varying_total += xfb->buffers[b].varying_count;
   }

   snprintf(msg, sizeof(msg), "%s: %u output(s) are counted per buffer", what,
            want_count);
   CHECK(varying_total == want_count, msg);

   snprintf(msg, sizeof(msg), "%s: the shader asks for transform feedback", what);
   CHECK(nir->info.has_transform_feedback_varyings, msg);
}

/* 数 Layer 输出的写入：写入的条数与每条写的常数（不是常数时记 UINT32_MAX）。 */
static unsigned
fixed_layer_stores(nir_shader *nir, uint32_t *value)
{
   unsigned count = 0;

   *value = UINT32_MAX;
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            nir_intrinsic_instr *intr;
            nir_variable *var;

            if (instr->type != nir_instr_type_intrinsic)
               continue;
            intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;
            var = nir_intrinsic_get_var(intr, 0);
            if (var == NULL || var->data.mode != nir_var_shader_out ||
                var->data.location != VARYING_SLOT_LAYER)
               continue;
            *value = nir_src_is_const(intr->src[1])
                        ? nir_src_as_uint(intr->src[1])
                        : UINT32_MAX;
            count++;
         }
      }
   }
   return count;
}

/* 视图实例化逐视图展开写层号：顶点段在末尾写一次、几何段在每条 emit_vertex 之前
 * 各写一次，写的是给定的层号；层号 0 不改程序；着色器自己已写 Layer 时不改；片元段
 * 回假。 */
static void
case_fixed_layer_apply(void)
{
   nir_builder b;
   nir_shader *nir;
   uint32_t value;

   printf("  -- view instancing per view: the last pre-rasterization stage "
          "writes the layer\n");

   b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "d3d12 per-view layer vs");
   xfb_store_vec(&b, VARYING_SLOT_POS, 4, 0);
   nir = b.shader;
   CHECK(panvk_d3d12_fixed_layer_apply(nir, 0) &&
            fixed_layer_stores(nir, &value) == 0,
         "layer 0 leaves the vertex shader unchanged");
   CHECK(panvk_d3d12_fixed_layer_apply(nir, 9) &&
            fixed_layer_stores(nir, &value) == 1 && value == 9,
         "the vertex shader writes layer 9 once");
   ralloc_free(nir);

   b = nir_builder_init_simple_shader(
      MESA_SHADER_GEOMETRY, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "d3d12 per-view layer gs");
   xfb_store_vec(&b, VARYING_SLOT_POS, 4, 0);
   nir_emit_vertex(&b, 0);
   nir_emit_vertex(&b, 0);
   nir_end_primitive(&b, 0);
   nir = b.shader;
   CHECK(panvk_d3d12_fixed_layer_apply(nir, 1) &&
            fixed_layer_stores(nir, &value) == 2 && value == 1,
         "the geometry shader writes layer 1 before each of its two emits");
   ralloc_free(nir);

   nir = build_xfb_vs_case_c();
   CHECK(panvk_d3d12_fixed_layer_apply(nir, 4) &&
            fixed_layer_stores(nir, &value) == 1 && value == 0,
         "a vertex shader that writes its own layer is left unchanged");
   ralloc_free(nir);

   b = nir_builder_init_simple_shader(
      MESA_SHADER_FRAGMENT, pan_get_nir_shader_compiler_options(PAN_ARCH),
      "d3d12 per-view layer fs");
   CHECK(!panvk_d3d12_fixed_layer_apply(b.shader, 2),
         "a fragment shader is rejected");
   ralloc_free(b.shader);
}

/* 构建函数的三个用例与两个失败用例：NIR 由 nir_builder 手工造，表的值按 plan_a、
 * plan_b 与 plan_c 的声明推出。 */
static void
case_xfb_plan_apply(void)
{
   /* 用例 A 的表：位置、位置 1 的 .xy 与 .zw、位置 2 的 .xyz、位置 3 的 .xyzw；缓冲 1
    * 的两个 gap 推进偏移到 16，位置 3 的 .w 与 .x 分两次写。 */
   static const struct panvk_d3d12_xfb_plan plan_a = {
      .count = 7,
      .items = {
         { 0, 0, 0, 0, PANVK_D3D12_XFB_TARGET_POSITION, 0, 4 },
         { 16, 1, 0, 0, PANVK_D3D12_XFB_TARGET_GENERIC, 0, 2 },
         { 24, 1, 0, 0, PANVK_D3D12_XFB_TARGET_GENERIC, 2, 2 },
         { 0, 2, 1, 0, PANVK_D3D12_XFB_TARGET_GENERIC, 0, 2 },
         { 16, 2, 1, 0, PANVK_D3D12_XFB_TARGET_GENERIC, 2, 1 },
         { 20, 3, 1, 0, PANVK_D3D12_XFB_TARGET_GENERIC, 3, 1 },
         { 24, 3, 1, 0, PANVK_D3D12_XFB_TARGET_GENERIC, 0, 1 },
      },
      .strides = { 32, 28 },
      .clip_count = 0,
      .cull_count = 0,
   };
   const struct xfb_want want_a[7] = {
      { 0, 0, VARYING_SLOT_POS, 0, 0xf },
      { 0, 16, VARYING_SLOT_VAR0 + 1, 0, 0x3 },
      { 0, 24, VARYING_SLOT_VAR0 + 1, 2, 0xc },
      { 1, 0, VARYING_SLOT_VAR0 + 2, 0, 0x3 },
      { 1, 16, VARYING_SLOT_VAR0 + 2, 2, 0x4 },
      { 1, 20, VARYING_SLOT_VAR0 + 3, 3, 0x8 },
      { 1, 24, VARYING_SLOT_VAR0 + 3, 0, 0x1 },
   };
   const uint16_t strides_a[4] = { 32, 28, 0, 0 };
   const uint8_t stream_a[4] = { 0, 0, 0, 0 };

   /* 用例 B 的表：几何段两条流，流 0 写位置 1，流 1 写位置 2 与位置 3 的 .xy。 */
   static const struct panvk_d3d12_xfb_plan plan_b = {
      .count = 3,
      .items = {
         { 0, 1, 0, 0, PANVK_D3D12_XFB_TARGET_GENERIC, 0, 4 },
         { 0, 2, 1, 1, PANVK_D3D12_XFB_TARGET_GENERIC, 0, 4 },
         { 16, 3, 1, 1, PANVK_D3D12_XFB_TARGET_GENERIC, 0, 2 },
      },
      .strides = { 16, 24, 0, 0 },
      .clip_count = 0,
      .cull_count = 0,
   };
   const struct xfb_want want_b[3] = {
      { 0, 0, VARYING_SLOT_VAR0 + 1, 0, 0xf },
      { 1, 0, VARYING_SLOT_VAR0 + 2, 0, 0xf },
      { 1, 16, VARYING_SLOT_VAR0 + 3, 0, 0x3 },
   };
   const uint16_t strides_b[4] = { 16, 24, 0, 0 };
   const uint8_t stream_b[4] = { 0, 1, 0, 0 };

   /* 用例 C 的表：5 个裁剪、1 个剔除、层号。剔除的合并下标是裁剪个数加 0（5），落在
    * CLIP_DIST1 槽的第 1 个分量。 */
   static const struct panvk_d3d12_xfb_plan plan_c = {
      .count = 4,
      .items = {
         { 0, 4, 0, 0, PANVK_D3D12_XFB_TARGET_CLIP_DISTANCE, 0, 1 },
         { 4, 5, 0, 0, PANVK_D3D12_XFB_TARGET_CULL_DISTANCE, 1, 1 },
         { 8, 2, 0, 0, PANVK_D3D12_XFB_TARGET_CLIP_DISTANCE, 2, 2 },
         { 16, 0, 0, 0, PANVK_D3D12_XFB_TARGET_LAYER, 0, 1 },
      },
      .strides = { 20, 0, 0, 0 },
      .clip_count = 5,
      .cull_count = 1,
   };
   const struct xfb_want want_c[4] = {
      { 0, 0, VARYING_SLOT_CLIP_DIST0 + 1, 0, 0x1 },
      { 0, 4, VARYING_SLOT_CLIP_DIST0 + 1, 1, 0x2 },
      { 0, 8, VARYING_SLOT_CLIP_DIST0, 2, 0xc },
      { 0, 16, VARYING_SLOT_LAYER, 0, 0x1 },
   };
   const uint16_t strides_c[4] = { 20, 0, 0, 0 };
   const uint8_t stream_c[4] = { 0, 0, 0, 0 };

   nir_shader *nir;
   unsigned applied;

   printf("  -- stream output: the table builds nir_xfb_info\n");

   nir = build_xfb_vs_case_a();
   applied = 0;
   CHECK(panvk_d3d12_xfb_apply(nir, &plan_a, &applied),
         "case A: the table is applied");
   CHECK(applied == 7, "case A: 7 table items are captured");
   check_xfb_plan(nir, "case A", want_a, 7, 0x3, 0x1, strides_a, stream_a);
   ralloc_free(nir);

   nir = build_xfb_gs_case_b();
   applied = 0;
   CHECK(panvk_d3d12_xfb_apply(nir, &plan_b, &applied),
         "case B: the table is applied to the geometry stage");
   CHECK(applied == 3, "case B: 3 table items are captured");
   check_xfb_plan(nir, "case B", want_b, 3, 0x3, 0x3, strides_b, stream_b);
   ralloc_free(nir);

   nir = build_xfb_vs_case_c();
   applied = 0;
   CHECK(panvk_d3d12_xfb_apply(nir, &plan_c, &applied),
         "case C: the merged clip and cull array is captured");
   CHECK(applied == 4, "case C: 4 table items are captured");
   check_xfb_plan(nir, "case C", want_c, 4, 0x1, 0x1, strides_c, stream_c);
   ralloc_free(nir);

   /* 表引用源阶段没写的位置 5：丢掉这一项、写一行原因，其余照捕获。 */
   {
      struct panvk_d3d12_xfb_plan plan = plan_a;

      nir = build_xfb_vs_case_a();
      plan.items[0] = (struct panvk_d3d12_xfb_item){
         0, 5, 0, 0, PANVK_D3D12_XFB_TARGET_GENERIC, 0, 4,
      };
      applied = 0;
      CHECK(panvk_d3d12_xfb_apply(nir, &plan, &applied),
            "an item that captures an unwritten location does not fail the "
            "compile");
      CHECK(applied == 6 && nir->xfb_info != NULL &&
               nir->xfb_info->output_count == 6,
            "the item that captures an unwritten location is dropped and 6 "
            "items are captured");
      ralloc_free(nir);
   }

   /* 空表：什么也不做，且不影响 NIR。 */
   {
      const struct panvk_d3d12_xfb_plan empty = { 0 };

      nir = build_xfb_vs_case_a();
      applied = 0;
      CHECK(panvk_d3d12_xfb_apply(nir, &empty, &applied) && applied == 0 &&
               nir->xfb_info == NULL,
            "an empty table leaves the NIR without transform feedback");
      ralloc_free(nir);
   }

   /* NIR 已带流输出信息：写原因回失败，不覆盖。 */
   {
      struct panvk_d3d12_xfb_plan plan = plan_a;

      nir = build_xfb_vs_case_a();
      nir->xfb_info = rzalloc_size(nir, nir_xfb_info_size(0));
      CHECK(nir->xfb_info != NULL, "the pre-set transform feedback information "
                                   "is allocated");
      applied = 0;
      CHECK(!panvk_d3d12_xfb_apply(nir, &plan, &applied),
            "a shader that already carries transform feedback information is "
            "rejected");
      CHECK(nir->xfb_info != NULL && nir->xfb_info->output_count == 0,
            "the existing transform feedback information is left unchanged");
      ralloc_free(nir);
   }

   /* 裁剪与剔除的个数与 NIR 不符：写原因回失败。 */
   {
      struct panvk_d3d12_xfb_plan plan = plan_a;

      nir = build_xfb_vs_case_a();
      plan.clip_count = 5;
      applied = 0;
      CHECK(!panvk_d3d12_xfb_apply(nir, &plan, &applied),
            "a plan whose clip distance count differs from the shader is "
            "rejected");
      CHECK(nir->xfb_info == NULL,
            "a rejected plan leaves the NIR without transform feedback");
      ralloc_free(nir);
   }
}

/* d3d12probe_gts_dxil.h 中 gts_so_vs 容器的 DXIL 程序段（1352 字节）。 */
static const unsigned char gts_so_vs_code[] = {
   0x60, 0x00, 0x01, 0x00, 0x52, 0x01, 0x00, 0x00, 0x44, 0x58, 0x49, 0x4c, 0x00, 0x01, 0x00, 0x00,
   0x10, 0x00, 0x00, 0x00, 0x30, 0x05, 0x00, 0x00, 0x42, 0x43, 0xc0, 0xde, 0x21, 0x0c, 0x00, 0x00,
   0x49, 0x01, 0x00, 0x00, 0x0b, 0x82, 0x20, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x07, 0x81, 0x23, 0x91, 0x41, 0xc8, 0x04, 0x49, 0x06, 0x10, 0x32, 0x39, 0x92, 0x01, 0x84, 0x0c,
   0x25, 0x05, 0x08, 0x19, 0x1e, 0x04, 0x8b, 0x62, 0x80, 0x10, 0x45, 0x02, 0x42, 0x92, 0x0b, 0x42,
   0x84, 0x10, 0x32, 0x14, 0x38, 0x08, 0x18, 0x4b, 0x0a, 0x32, 0x42, 0x88, 0x48, 0x90, 0x14, 0x20,
   0x43, 0x46, 0x88, 0xa5, 0x00, 0x19, 0x32, 0x42, 0xe4, 0x48, 0x0e, 0x90, 0x11, 0x22, 0xc4, 0x50,
   0x41, 0x51, 0x81, 0x8c, 0xe1, 0x83, 0xe5, 0x8a, 0x04, 0x21, 0x46, 0x06, 0x51, 0x18, 0x00, 0x00,
   0x06, 0x00, 0x00, 0x00, 0x1b, 0x8c, 0xe0, 0xff, 0xff, 0xff, 0xff, 0x07, 0x40, 0x02, 0xa8, 0x0d,
   0x84, 0xf0, 0xff, 0xff, 0xff, 0xff, 0x03, 0x20, 0x01, 0x00, 0x00, 0x00, 0x49, 0x18, 0x00, 0x00,
   0x02, 0x00, 0x00, 0x00, 0x13, 0x82, 0x60, 0x42, 0x20, 0x00, 0x00, 0x00, 0x89, 0x20, 0x00, 0x00,
   0x10, 0x00, 0x00, 0x00, 0x32, 0x22, 0x08, 0x09, 0x20, 0x64, 0x85, 0x04, 0x13, 0x22, 0xa4, 0x84,
   0x04, 0x13, 0x22, 0xe3, 0x84, 0xa1, 0x90, 0x14, 0x12, 0x4c, 0x88, 0x8c, 0x0b, 0x84, 0x84, 0x4c,
   0x10, 0x34, 0x23, 0x00, 0x25, 0x00, 0x8a, 0x39, 0x02, 0x30, 0x98, 0x23, 0x40, 0x8a, 0x31, 0x33,
   0x43, 0x43, 0x35, 0x03, 0x50, 0x0c, 0x98, 0x19, 0x3a, 0xc2, 0x81, 0x80, 0x1c, 0x98, 0x39, 0x82,
   0x00, 0x00, 0x00, 0x00, 0x13, 0x14, 0x72, 0xc0, 0x87, 0x74, 0x60, 0x87, 0x36, 0x68, 0x87, 0x79,
   0x68, 0x03, 0x72, 0xc0, 0x87, 0x0d, 0xaf, 0x50, 0x0e, 0x6d, 0xd0, 0x0e, 0x7a, 0x50, 0x0e, 0x6d,
   0x00, 0x0f, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x71, 0xa0,
   0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x78, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e,
   0x71, 0x60, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0, 0x06, 0xe9, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x73,
   0x20, 0x07, 0x6d, 0x90, 0x0e, 0x76, 0x40, 0x07, 0x7a, 0x60, 0x07, 0x74, 0xd0, 0x06, 0xe6, 0x10,
   0x07, 0x76, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x60, 0x0e, 0x73, 0x20, 0x07, 0x7a, 0x30, 0x07,
   0x72, 0xd0, 0x06, 0xe6, 0x60, 0x07, 0x74, 0xa0, 0x07, 0x76, 0x40, 0x07, 0x6d, 0xe0, 0x0e, 0x78,
   0xa0, 0x07, 0x71, 0x60, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x76, 0x40, 0x07, 0x43, 0x9e,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x86, 0x3c, 0x05, 0x10, 0x00,
   0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x79, 0x10, 0x20, 0x00, 0x04, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0xc8, 0x02, 0x01, 0x0b, 0x00, 0x00, 0x00, 0x32, 0x1e, 0x98, 0x14,
   0x19, 0x11, 0x4c, 0x90, 0x8c, 0x09, 0x26, 0x47, 0xc6, 0x04, 0x43, 0x9a, 0x12, 0x18, 0x01, 0x28,
   0x88, 0x62, 0x28, 0x83, 0xf2, 0x20, 0x2a, 0x85, 0x12, 0x18, 0x01, 0x28, 0x89, 0x32, 0x28, 0x84,
   0x22, 0xa0, 0x1d, 0x6b, 0x08, 0x90, 0x79, 0x00, 0x79, 0x18, 0x00, 0x00, 0x4c, 0x00, 0x00, 0x00,
   0x1a, 0x03, 0x4c, 0x90, 0x46, 0x02, 0x13, 0x44, 0x8f, 0x0c, 0x6f, 0xec, 0xed, 0x4d, 0x0c, 0x24,
   0xc6, 0x05, 0xc7, 0x45, 0xa6, 0x06, 0x46, 0xc6, 0x25, 0x26, 0x06, 0x04, 0x45, 0x66, 0x26, 0x27,
   0x47, 0x26, 0xa6, 0x46, 0x46, 0x26, 0x65, 0x43, 0x10, 0x4c, 0x10, 0x86, 0x61, 0x82, 0x30, 0x10,
   0x1b, 0x84, 0x81, 0x98, 0x20, 0x0c, 0xc5, 0x06, 0x61, 0x30, 0x28, 0xd8, 0xcd, 0x4d, 0x10, 0x06,
   0x63, 0xc3, 0x80, 0x24, 0xc4, 0x04, 0x61, 0x81, 0x36, 0x04, 0xcb, 0x04, 0x41, 0x00, 0x48, 0xb4,
   0x85, 0xa5, 0xb9, 0x71, 0x99, 0xb2, 0xfa, 0xb2, 0x2a, 0x93, 0xa3, 0x2b, 0xc3, 0x4b, 0x22, 0x9a,
   0x20, 0x10, 0xc9, 0x04, 0x81, 0x50, 0x36, 0x04, 0xc4, 0x04, 0x81, 0x58, 0x26, 0x08, 0xc3, 0xb1,
   0x41, 0xa0, 0x86, 0x0d, 0x0b, 0xf1, 0x40, 0x91, 0x34, 0x0d, 0x11, 0x31, 0x55, 0x1b, 0x02, 0x8b,
   0xcb, 0x94, 0xd5, 0x17, 0xd4, 0xdb, 0x5c, 0x1a, 0x5d, 0xda, 0x9b, 0xdb, 0x04, 0x81, 0x60, 0x26,
   0x08, 0x44, 0x33, 0x41, 0x20, 0x9c, 0x09, 0xc2, 0x80, 0x6c, 0x10, 0x28, 0x6e, 0xc3, 0x42, 0x60,
   0x99, 0x26, 0x6d, 0xc3, 0x46, 0x4c, 0x1d, 0x11, 0xaa, 0x22, 0xac, 0xa1, 0xa7, 0x27, 0x29, 0xa2,
   0x09, 0x02, 0xf1, 0x6c, 0x58, 0x86, 0x2f, 0x9b, 0x24, 0x30, 0x18, 0xb6, 0x61, 0xea, 0x36, 0x08,
   0x5e, 0x18, 0x6c, 0x18, 0x2e, 0x31, 0x00, 0x36, 0x14, 0x8d, 0x33, 0x06, 0x00, 0x50, 0x85, 0x8d,
   0xcd, 0xae, 0xcd, 0x25, 0x8d, 0xac, 0xcc, 0x8d, 0x6e, 0x4a, 0x10, 0x54, 0x21, 0xc3, 0x73, 0xb1,
   0x2b, 0x93, 0x9b, 0x4b, 0x7b, 0x73, 0x9b, 0x12, 0x10, 0x4d, 0xc8, 0xf0, 0x5c, 0xec, 0xc2, 0xd8,
   0xec, 0xca, 0xe4, 0xa6, 0x04, 0x46, 0x1d, 0x32, 0x3c, 0x97, 0x39, 0xb4, 0x30, 0xb2, 0x32, 0xb9,
   0xa6, 0x37, 0xb2, 0x32, 0xb6, 0x29, 0x41, 0x52, 0x87, 0x0c, 0xcf, 0xc5, 0x2e, 0xad, 0xec, 0x2e,
   0x89, 0x6c, 0x8a, 0x2e, 0x8c, 0xae, 0x6c, 0x4a, 0xb0, 0xd4, 0x21, 0xc3, 0x73, 0x29, 0x73, 0xa3,
   0x93, 0xcb, 0x83, 0x7a, 0x4b, 0x73, 0xa3, 0x9b, 0x9b, 0x12, 0x8c, 0x01, 0x00, 0x00, 0x00, 0x00,
   0x79, 0x18, 0x00, 0x00, 0x4c, 0x00, 0x00, 0x00, 0x33, 0x08, 0x80, 0x1c, 0xc4, 0xe1, 0x1c, 0x66,
   0x14, 0x01, 0x3d, 0x88, 0x43, 0x38, 0x84, 0xc3, 0x8c, 0x42, 0x80, 0x07, 0x79, 0x78, 0x07, 0x73,
   0x98, 0x71, 0x0c, 0xe6, 0x00, 0x0f, 0xed, 0x10, 0x0e, 0xf4, 0x80, 0x0e, 0x33, 0x0c, 0x42, 0x1e,
   0xc2, 0xc1, 0x1d, 0xce, 0xa1, 0x1c, 0x66, 0x30, 0x05, 0x3d, 0x88, 0x43, 0x38, 0x84, 0x83, 0x1b,
   0xcc, 0x03, 0x3d, 0xc8, 0x43, 0x3d, 0x8c, 0x03, 0x3d, 0xcc, 0x78, 0x8c, 0x74, 0x70, 0x07, 0x7b,
   0x08, 0x07, 0x79, 0x48, 0x87, 0x70, 0x70, 0x07, 0x7a, 0x70, 0x03, 0x76, 0x78, 0x87, 0x70, 0x20,
   0x87, 0x19, 0xcc, 0x11, 0x0e, 0xec, 0x90, 0x0e, 0xe1, 0x30, 0x0f, 0x6e, 0x30, 0x0f, 0xe3, 0xf0,
   0x0e, 0xf0, 0x50, 0x0e, 0x33, 0x10, 0xc4, 0x1d, 0xde, 0x21, 0x1c, 0xd8, 0x21, 0x1d, 0xc2, 0x61,
   0x1e, 0x66, 0x30, 0x89, 0x3b, 0xbc, 0x83, 0x3b, 0xd0, 0x43, 0x39, 0xb4, 0x03, 0x3c, 0xbc, 0x83,
   0x3c, 0x84, 0x03, 0x3b, 0xcc, 0xf0, 0x14, 0x76, 0x60, 0x07, 0x7b, 0x68, 0x07, 0x37, 0x68, 0x87,
   0x72, 0x68, 0x07, 0x37, 0x80, 0x87, 0x70, 0x90, 0x87, 0x70, 0x60, 0x07, 0x76, 0x28, 0x07, 0x76,
   0xf8, 0x05, 0x76, 0x78, 0x87, 0x77, 0x80, 0x87, 0x5f, 0x08, 0x87, 0x71, 0x18, 0x87, 0x72, 0x98,
   0x87, 0x79, 0x98, 0x81, 0x2c, 0xee, 0xf0, 0x0e, 0xee, 0xe0, 0x0e, 0xf5, 0xc0, 0x0e, 0xec, 0x30,
   0x03, 0x62, 0xc8, 0xa1, 0x1c, 0xe4, 0xa1, 0x1c, 0xcc, 0xa1, 0x1c, 0xe4, 0xa1, 0x1c, 0xdc, 0x61,
   0x1c, 0xca, 0x21, 0x1c, 0xc4, 0x81, 0x1d, 0xca, 0x61, 0x06, 0xd6, 0x90, 0x43, 0x39, 0xc8, 0x43,
   0x39, 0x98, 0x43, 0x39, 0xc8, 0x43, 0x39, 0xb8, 0xc3, 0x38, 0x94, 0x43, 0x38, 0x88, 0x03, 0x3b,
   0x94, 0xc3, 0x2f, 0xbc, 0x83, 0x3c, 0xfc, 0x82, 0x3b, 0xd4, 0x03, 0x3b, 0xb0, 0xc3, 0x0c, 0xc4,
   0x21, 0x07, 0x7c, 0x70, 0x03, 0x7a, 0x28, 0x87, 0x76, 0x80, 0x87, 0x19, 0xd1, 0x43, 0x0e, 0xf8,
   0xe0, 0x06, 0xe4, 0x20, 0x0e, 0xe7, 0xe0, 0x06, 0xf6, 0x10, 0x0e, 0xf2, 0xc0, 0x0e, 0xe1, 0x90,
   0x0f, 0xef, 0x50, 0x0f, 0xf4, 0x00, 0x00, 0x00, 0x71, 0x20, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00,
   0x16, 0x30, 0x0d, 0x97, 0xef, 0x3c, 0xfe, 0xe2, 0x00, 0x83, 0xd8, 0x3c, 0xd4, 0xe4, 0x23, 0xb7,
   0x6d, 0x02, 0xd5, 0x70, 0xf9, 0xce, 0xe3, 0x4b, 0x93, 0x13, 0x11, 0x28, 0x35, 0x3d, 0xd4, 0xe4,
   0x17, 0xb7, 0x6d, 0x00, 0x04, 0x03, 0x20, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0x30, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
   0x34, 0xa5, 0x50, 0x08, 0x33, 0x00, 0x45, 0x40, 0x37, 0x46, 0x00, 0x82, 0x20, 0x88, 0x7f, 0x63,
   0x04, 0x20, 0x08, 0x82, 0xf8, 0x2f, 0x8c, 0x00, 0x8c, 0x11, 0x80, 0x20, 0x08, 0xba, 0x60, 0x00,
   0x23, 0x06, 0x09, 0x00, 0x82, 0x60, 0x50, 0x60, 0x47, 0x55, 0x39, 0xc6, 0x70, 0x43, 0x70, 0x81,
   0xc1, 0x74, 0x83, 0x51, 0x04, 0xc3, 0x0d, 0x03, 0x02, 0x06, 0xd3, 0x0d, 0xc8, 0x11, 0x5c, 0x71,
   0x55, 0x06, 0x77, 0x17, 0x5c, 0x15, 0xa2, 0xc9, 0x05, 0x57, 0x23, 0x06, 0x09, 0x00, 0x82, 0x60,
   0x80, 0x84, 0x81, 0xf4, 0x7d, 0x18, 0x32, 0x62, 0x90, 0x00, 0x20, 0x08, 0x06, 0x48, 0x18, 0x48,
   0xdf, 0x97, 0x19, 0x23, 0x06, 0x09, 0x00, 0x82, 0x60, 0x80, 0x84, 0x81, 0xf4, 0x7d, 0x14, 0x33,
   0x62, 0x90, 0x00, 0x20, 0x08, 0x06, 0x48, 0x18, 0x48, 0xdf, 0x67, 0x39, 0x23, 0x06, 0x09, 0x00,
   0x82, 0x60, 0x80, 0x84, 0x81, 0x04, 0x06, 0x1f, 0x56, 0x8c, 0x18, 0x24, 0x00, 0x08, 0x82, 0x01,
   0x12, 0x06, 0x12, 0x18, 0x7c, 0xd9, 0x30, 0x62, 0x90, 0x00, 0x20, 0x08, 0x06, 0x48, 0x18, 0x48,
   0x60, 0xf0, 0x51, 0xc1, 0x88, 0x41, 0x02, 0x80, 0x20, 0x18, 0x20, 0x61, 0x20, 0x81, 0xc1, 0x67,
   0x2d, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static void
case_gts_so_vs_compile(struct panvk_device *ldev,
                       const struct panvk_d3d12_binding_layouts *layouts)
{
   static const struct d3d12_dxil_corpus_entry vs_entry = {
      .name = "gts_so_vs",
      .kind = D3D12_DXIL_SHADER_VERTEX,
      .code = gts_so_vs_code,
      .size = sizeof(gts_so_vs_code),
   };
   /* 探针的声明与开发板签名。间隔占 4 字节，前后两项才写数据。 */
   static const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY entries[] = {
      { 0, 0, 0, 0x3 },
      { 0, 0, D3D12_SO_GAP_REGISTER, 0x1 },
      { 0, 0, 1, 0xe },
   };
   static const D3D12DDIARG_SIGNATURE_ENTRY_0012 signature[] = {
      { .SystemValue = D3D12_SO_SV_POSITION, .Register = 0, .Mask = 0xf },
      { .SystemValue = D3D12_SO_SV_USER, .Register = 1, .Mask = 0xf },
   };
   const struct d3d12_so_desc desc = {
      .entries = entries,
      .entry_count = sizeof(entries) / sizeof(entries[0]),
      .strides = { 24 },
      .stride_count = 1,
   };
   const struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct d3d12_so_plan source_plan;
   struct panvk_d3d12_xfb_plan plan = { 0 };
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;
   bool built;

   built = d3d12_so_plan_build(&desc, D3D12_SO_STAGE_VERTEX, signature,
                              sizeof(signature) / sizeof(signature[0]),
                              &source_plan);
   CHECK(built && source_plan.count == 2,
         "gts_so_vs: three declarations produce two capture items");
   if (!built || source_plan.count != 2)
      return;
   plan.count = source_plan.count;
   memcpy(plan.strides, source_plan.strides, sizeof(plan.strides));
   for (unsigned i = 0; i < plan.count; i++) {
      const struct d3d12_so_plan_item *item = &source_plan.items[i];
      plan.items[i] = (struct panvk_d3d12_xfb_item) {
         .offset = item->offset,
         .index = item->index,
         .buffer = item->buffer,
         .stream = item->stream,
         .target = (enum panvk_d3d12_xfb_target)item->target,
         .first_component = item->first_component,
         .count = item->count,
      };
   }
   result = gfx_compile_stages(&vs_entry,
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false, &state,
      &plan, ldev, layouts, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &vs, NULL, NULL,
      NULL, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "gts_so_vs compiles with the probe's stream output table");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      const nir_xfb_info *xfb = vs->xfb_info;

      CHECK(info.stream_output_items == 2 && xfb != NULL &&
               xfb->output_count == 2 && xfb->buffers[0].stride == 24 &&
               xfb->outputs[0].offset == 0 && xfb->outputs[1].offset == 12,
            "gts_so_vs captures two outputs at offsets 0 and 12, stride 24");
      gfx_shader_destroy(ldev, vs, ps);
   }

   /* 未细分的补丁直送流输出（D3D11.3 功能规范 11.8.1.2）：同一份顶点段与表配补丁
    * 列表、没有几何段，编得出；不带表的补丁列表照旧拒绝（补丁没有去处）。 */
   {
      struct panvk_d3d12_gfx_state patch_state = state;

      patch_state.topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
      vs = ps = NULL;
      result = gfx_compile_stages(&vs_entry,
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
         &patch_state, &plan, ldev, layouts, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
         &vs, NULL, NULL, NULL, &ps, &info);
      CHECK(result == VK_SUCCESS && vs != NULL && vs->xfb_info != NULL,
            "gts_so_vs with the stream output table compiles with the patch "
            "list topology and no geometry stage");
      gfx_shader_destroy(ldev, vs, ps);
      vs = ps = NULL;
      result = gfx_compile_stages(&vs_entry,
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
         &patch_state, NULL, ldev, layouts, NULL, 0, NULL, 0, NULL, 0, NULL, 0,
         &vs, NULL, NULL, NULL, &ps, &info);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED && vs == NULL &&
               ps == NULL,
            "the patch list topology without stream output, geometry or "
            "tessellation is rejected");
   }
}

/* 真编译：表交给图形编译入口，位置只捕获位置时编得出、顶点段多编软件变体；两个
 * 插值量按签名的寄存器号换槽（停止条件的一条：dxil-spirv 的普通输出位置号与签名的
 * 寄存器号相同）。不带表时与当前实现一致。 */
static void
case_xfb_compile(struct panvk_device *ldev,
                 const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_d3d12_xfb_plan plan;
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   printf("  -- stream output: the compile entry applies the table\n");

   /* 不带表：两条路径的摘要都表明没有流输出。 */
   result = gfx_compile(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                        false, &state, ldev, layouts, NULL, 0, &vs, &ps,
                        &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "the pair compiles without a stream output table");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      CHECK(info.stream_output_items == 0,
            "a compile without a table reports no stream output items");
      CHECK(vs->xfb_info == NULL,
            "a compile without a table leaves the vertex stage without "
            "transform feedback");
      printf("  info no table: vertex %u bytes, stream output items %u\n",
             info.vertex_binary_size, info.stream_output_items);
      gfx_shader_destroy(ldev, vs, ps);
   }

   /* 只捕获位置：缓冲 0、步长 16。 */
   memset(&plan, 0, sizeof(plan));
   plan.count = 1;
   plan.items[0] = (struct panvk_d3d12_xfb_item){
      .offset = 0,
      .index = 0,
      .buffer = 0,
      .stream = 0,
      .target = PANVK_D3D12_XFB_TARGET_POSITION,
      .first_component = 0,
      .count = 4,
   };
   plan.strides[0] = 16;

   vs = NULL;
   ps = NULL;
   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false, &state,
      &plan, ldev, layouts, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &vs, NULL, NULL,
      NULL, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "the pair compiles with a position-only stream output table");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      const nir_xfb_info *xfb = vs->xfb_info;

      CHECK(info.stream_output_items == 1,
            "the summary reports the one captured table item");
      CHECK(info.vertex_software_variant,
            "the vertex stage compiles its software variant for stream output");
      CHECK(xfb != NULL && xfb->output_count == 1,
            "the vertex object carries one captured output");
      if (xfb != NULL && xfb->output_count == 1) {
         CHECK(xfb->outputs[0].location == VARYING_SLOT_POS &&
                  xfb->outputs[0].component_mask == 0xf &&
                  xfb->outputs[0].offset == 0 && xfb->outputs[0].buffer == 0,
               "the captured position is buffer 0 offset 0, slot POS, mask 0xf");
         CHECK(xfb->buffers_written == 0x1 && xfb->streams_written == 0x1 &&
                  xfb->buffers[0].stride == 16 && xfb->buffer_to_stream[0] == 0,
               "the position buffer has a 16-byte stride and stream 0");
      }
      printf("  info position table: vertex %u bytes, stream output items %u\n",
             info.vertex_binary_size, info.stream_output_items);
      gfx_shader_destroy(ldev, vs, ps);
   }

   /* 两个插值量按签名的寄存器号换槽（gfx_vs_interp_two：SV_Position 在寄存器 0，
    * dxc 把 TEXCOORD0 与 TEXCOORD1 都放进寄存器 1 的 .xy 与 .zw，与
    * gfx_ps_read_one.hlsl 的注释一致）：位置号与寄存器号相同才捕获得上。 */
   memset(&plan, 0, sizeof(plan));
   plan.count = 3;
   plan.items[0] = (struct panvk_d3d12_xfb_item){
      .offset = 0,
      .index = 0,
      .buffer = 0,
      .stream = 0,
      .target = PANVK_D3D12_XFB_TARGET_POSITION,
      .first_component = 0,
      .count = 4,
   };
   plan.items[1] = (struct panvk_d3d12_xfb_item){
      .offset = 16,
      .index = 1,
      .buffer = 0,
      .stream = 0,
      .target = PANVK_D3D12_XFB_TARGET_GENERIC,
      .first_component = 0,
      .count = 2,
   };
   plan.items[2] = (struct panvk_d3d12_xfb_item){
      .offset = 24,
      .index = 1,
      .buffer = 0,
      .stream = 0,
      .target = PANVK_D3D12_XFB_TARGET_GENERIC,
      .first_component = 2,
      .count = 2,
   };
   plan.strides[0] = 32;

   vs = NULL;
   ps = NULL;
   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_INTERP_TWO],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_READ_ONE], false, &state,
      &plan, ldev, layouts, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &vs, NULL, NULL,
      NULL, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
         "the interpolant vertex shader compiles with the table");
   if (result == VK_SUCCESS && vs != NULL && ps != NULL) {
      const nir_xfb_info *xfb = vs->xfb_info;

      CHECK(info.stream_output_items == 3,
            "the summary reports the position and both interpolants");
      CHECK(xfb != NULL && xfb->output_count == 3,
            "the vertex object carries three captured outputs");
      if (xfb != NULL && xfb->output_count == 3) {
         CHECK(xfb->outputs[0].location == VARYING_SLOT_POS &&
                  xfb->outputs[1].location == VARYING_SLOT_VAR0 + 1 &&
                  xfb->outputs[2].location == VARYING_SLOT_VAR0 + 1,
               "the generic outputs land on the signature register: dxil-spirv "
               "numbers a vertex output by its register, and dxc packs TEXCOORD0 "
               "and TEXCOORD1 into register 1 (register 1 does not become 1 and 2 "
               "in the location unless dxc assigns two registers)");
         CHECK(xfb->outputs[1].component_offset == 0 &&
                  xfb->outputs[1].component_mask == 0x3 &&
                  xfb->outputs[2].component_offset == 2 &&
                  xfb->outputs[2].component_mask == 0xc &&
                  xfb->buffers[0].stride == 32,
               "both interpolants keep their components (xy and zw of register 1) "
               "and the 32-byte stride");
      }
      printf("  info interpolants table: vertex %u bytes, stream output items "
             "%u\n", info.vertex_binary_size, info.stream_output_items);
      gfx_shader_destroy(ldev, vs, ps);
   }
}

/* 域段直接带流输出：D12-GTS-TESS 的四段语料（顶点、四边形外壳、四边形域、常量
 * 颜色片元）带一张只捕获位置的表编译成功，表施加在域段。域段的 NIR 挂一个输出
 * （缓冲 0、偏移 0、槽 POS、掩码 0xf、步长 16、流 0），摘要的流输出表项数为 1；
 * 顶点段不带流输出。 */
static void
case_xfb_domain_compile(struct panvk_device *ldev,
                        const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_xfb_plan plan;
   struct panvk_shader *vs = NULL, *hs = NULL, *tes = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   printf("  -- stream output: the table applies to the domain stage\n");

   /* 只捕获位置：缓冲 0、步长 16。 */
   memset(&plan, 0, sizeof(plan));
   plan.count = 1;
   plan.items[0] = (struct panvk_d3d12_xfb_item){
      .offset = 0,
      .index = 0,
      .buffer = 0,
      .stream = 0,
      .target = PANVK_D3D12_XFB_TARGET_POSITION,
      .first_component = 0,
      .count = 4,
   };
   plan.strides[0] = 16;

   result = gfx_compile_stages(
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
      &gfx_tess_state, &plan, ldev, layouts, NULL, 0, hs_quad_spv,
      sizeof(hs_quad_spv), tes_quad_spv, sizeof(tes_quad_spv), NULL, 0, &vs,
      &hs, &tes, NULL, &ps, &info);
   CHECK(result == VK_SUCCESS && vs != NULL && hs != NULL && tes != NULL &&
            ps != NULL,
         "the four tessellation stages compile with a position-only table on "
         "the domain stage");
   if (result == VK_SUCCESS && vs != NULL && hs != NULL && tes != NULL &&
       ps != NULL) {
      const nir_xfb_info *xfb = tes->xfb_info;

      CHECK(info.stream_output_items == 1,
            "the summary reports the one captured table item");
      CHECK(vs->xfb_info == NULL,
            "the vertex stage carries no transform feedback when the domain "
            "stage writes stream output");
      CHECK(xfb != NULL && xfb->output_count == 1,
            "the domain object carries one captured output");
      if (xfb != NULL && xfb->output_count == 1) {
         CHECK(xfb->outputs[0].location == VARYING_SLOT_POS &&
                  xfb->outputs[0].component_mask == 0xf &&
                  xfb->outputs[0].offset == 0 && xfb->outputs[0].buffer == 0,
               "the captured position is buffer 0 offset 0, slot POS, mask 0xf");
         CHECK(xfb->buffers_written == 0x1 && xfb->streams_written == 0x1 &&
                  xfb->buffers[0].stride == 16 && xfb->buffer_to_stream[0] == 0,
               "the position buffer has a 16-byte stride and stream 0");
      }
      printf("  info domain table: vertex %u bytes, stream output items %u\n",
             info.vertex_binary_size, info.stream_output_items);
   }
   panvk_d3d12_internal_gfx_shader_destroy(ldev, vs, NULL, NULL, hs, tes, NULL,
      ps);
}

/* 同样的两段编在关闭了裁剪与剔除特性的设备上：顶点段的码流声明 ClipDistance
 * 能力，这一能力要求 shaderClipDistance 特性（vulkan-docs xml/vk.xml 的
 * spirvcapability ClipDistance 一项），设备不报告时编译入口在译成 NIR 之前写出
 * 能力名拒绝，返回 VK_ERROR_FEATURE_NOT_PRESENT，不交出对象。物理设备的报告在
 * 建第二台设备期间临时改两项，建完（无论成败）恢复。 */
static void
case_vs_clip_without_features(struct panvk_physical_device *phys)
{
   const bool clip_was = phys->vk.supported_features.shaderClipDistance;
   const bool cull_was = phys->vk.supported_features.shaderCullDistance;
   struct panvk_device *ldev = NULL;
   struct panvk_d3d12_binding_layouts layouts;
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_shader *vs = NULL, *ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result;

   memset(&layouts, 0, sizeof(layouts));
   phys->vk.supported_features.shaderClipDistance = false;
   phys->vk.supported_features.shaderCullDistance = false;

   printf("  -- enabled features: the same pair on a device without the "
          "clip/cull features\n");

   result = panvk_d3d12_internal_logical_device_create(phys, &ldev);
   if (result == VK_SUCCESS && ldev != NULL) {
      CHECK(true, "the internal logical device builds without the clip/cull "
                  "features reported");
      result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
      if (result == VK_SUCCESS && layouts_built(&layouts)) {
         result = gfx_compile(
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_CLIP],
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false,
            &state, ldev, &layouts, NULL, 0, &vs, &ps, &info);
         CHECK(result == VK_ERROR_FEATURE_NOT_PRESENT && vs == NULL &&
                  ps == NULL,
               "the same pair is rejected without the clip/cull features");
         if (result == VK_SUCCESS && vs != NULL && ps != NULL)
            gfx_shader_destroy(ldev, vs, ps);
         panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
      } else {
         CHECK(false, "binding layouts for the no-feature device are built");
      }
      panvk_d3d12_internal_logical_device_destroy(ldev);
   } else {
      CHECK(false, "the internal logical device builds without the clip/cull "
                   "features reported");
   }

   phys->vk.supported_features.shaderClipDistance = clip_was;
   phys->vk.supported_features.shaderCullDistance = cull_was;
}

/* 参数与状态不合法：都在进编译器之前拒绝，不交出对象。 */
static void
case_rejections(struct panvk_device *ldev,
                const struct panvk_d3d12_binding_layouts *layouts)
{
   struct d3d12_shader_dxil_output vs, ps;
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
   };
   struct panvk_d3d12_gfx_state bad_state;
   struct panvk_d3d12_binding_layouts bad_layouts;
   struct panvk_shader *out_vs = NULL, *out_ps = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   const uint32_t bad_magic[5] = { 0xdeadbeefu, 0, 0, 0, 0 };

   if (!gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
                      D3D12_GFX_SHADER_VERTEX, false, NULL, &vs)) {
      CHECK(false, "rejection cases need a vertex SPIR-V stream");
      return;
   }
   if (!gfx_translate(&d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
                      D3D12_GFX_SHADER_PIXEL, false, NULL, &ps)) {
      CHECK(false, "rejection cases need a fragment SPIR-V stream");
      d3d12_shader_dxil_output_free(&vs);
      return;
   }

   memset(&info, 0, sizeof(info));

   /* 空设备。 */
   memset(&bad_layouts, 0, sizeof(bad_layouts));
   CHECK(gfx_compile_raw(
            NULL, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state, &out_vs,
            &out_ps, &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "null device rejected before the compiler");

   /* 空布局，以及四套里缺一套。 */
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, &state, &out_vs,
            &out_ps, &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "null binding layouts rejected before the compiler");

   bad_layouts = *layouts;
   bad_layouts.set_layouts[2] = VK_NULL_HANDLE;
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, &bad_layouts, 0, &state,
            &out_vs, &out_ps, &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "incomplete binding layouts rejected before the compiler");

   bad_layouts = *layouts;
   bad_layouts.set_layouts[3] = VK_NULL_HANDLE;
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, &bad_layouts, 0, &state,
            &out_vs, &out_ps, &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "incomplete binding layouts rejected before the compiler "
         "(static sampler set missing)");

   /* 空状态。 */
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, NULL, &out_vs,
            &out_ps, &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "null graphics state rejected before the compiler");

   /* 空顶点码流。 */
   CHECK(gfx_compile_raw(
            ldev, NULL, 0, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv,
            ps.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0,
            &state, &out_vs, &out_ps,
            &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "null vertex SPIR-V rejected before the compiler");

   /* 片元段的两项只给一项。 */
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state, &out_vs,
            &out_ps, &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "a fragment entry point without SPIR-V is rejected");
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            NULL, layouts, 0, &state, &out_vs, &out_ps,
            &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "fragment SPIR-V without an entry point is rejected");

   /* 状态字段不合法：补片拓扑、渲染目标过多（采样数 32 在下面）。 */
   bad_state = state;
   bad_state.topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &bad_state,
            &out_vs, &out_ps, &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "the patch-list topology is rejected");

   bad_state = state;
   bad_state.render_target_count = PANVK_D3D12_GFX_RENDER_TARGET_COUNT + 1;
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &bad_state,
            &out_vs, &out_ps,
            &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "more render targets than the limit are rejected");

   /* 空附件（VK_FORMAT_UNDEFINED）与 16 采样照编：D3D12 的 UNKNOWN 渲染目标与
    * 不能作颜色附件的格式按 vkd3d-proton 当空附件交下，Vulkan 允许；16 采样由
    * 前端按格式能力放行。 */
   bad_state = state;
   bad_state.render_target_count = 1;
   bad_state.render_target_formats[0] = VK_FORMAT_UNDEFINED;
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &bad_state,
            &out_vs, &out_ps, &info) == VK_SUCCESS &&
            out_vs != NULL && out_ps != NULL,
         "an undefined format on a render target (null attachment) compiles");
   gfx_shader_destroy(ldev, out_vs, out_ps);
   out_vs = NULL;
   out_ps = NULL;

   bad_state = state;
   bad_state.rasterization_samples = VK_SAMPLE_COUNT_16_BIT;
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &bad_state,
            &out_vs, &out_ps, &info) == VK_SUCCESS &&
            out_vs != NULL && out_ps != NULL,
         "sixteen samples compile");
   gfx_shader_destroy(ldev, out_vs, out_ps);
   out_vs = NULL;
   out_ps = NULL;

   bad_state = state;
   bad_state.rasterization_samples = VK_SAMPLE_COUNT_32_BIT;
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &bad_state,
            &out_vs, &out_ps, &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "thirty-two samples are rejected");

   /* 码流头不合法：魔数不符、字节数不是 4 的倍数、太短。 */
   CHECK(gfx_compile_raw(
            ldev, bad_magic, sizeof(bad_magic),
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, layouts, 0,
            &state, &out_vs, &out_ps,
            &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "SPIR-V without the magic word is rejected");
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size - 2,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, layouts, 0,
            &state, &out_vs, &out_ps,
            &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "a SPIR-V byte count that is not a multiple of 4 is rejected");
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, 16, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0,
            NULL, layouts, 0, &state, &out_vs, &out_ps,
            &info) == VK_ERROR_INITIALIZATION_FAILED &&
            out_vs == NULL && out_ps == NULL,
         "a SPIR-V stream shorter than the header is rejected");

   /* 码流截断：只留 SPIR-V 头，没有入口点。解析失败返回 VK_ERROR_UNKNOWN，
    * 调试版不停在断点上（skip_os_break_in_debug_build）。 */
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, 20, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0,
            NULL, layouts, 0, &state, &out_vs, &out_ps,
            &info) == VK_ERROR_UNKNOWN && out_vs == NULL && out_ps == NULL,
         "a truncated SPIR-V stream fails to translate without a debug break");
   printf("  info truncated vertex stream: 20 bytes, entry \"main\"\n");

   /* 坏码流：头部后的指令字长度为零。解析失败同样返回 VK_ERROR_UNKNOWN。 */
   {
      static const uint32_t bad_opcode[6] = { 0x07230203u, 0x00010000u, 0, 1,
                                              0, 0 };
      CHECK(gfx_compile_raw(
               ldev, bad_opcode, sizeof(bad_opcode),
               D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, layouts, 0,
               &state, &out_vs, &out_ps,
               &info) == VK_ERROR_UNKNOWN && out_vs == NULL && out_ps == NULL,
            "a malformed SPIR-V stream fails to translate without a debug "
            "break");
   }

   /* 入口名不在码流里（码流里的入口点是 main，传入 nope）：两段各试一次。
    * vk_spirv_to_nir 以 vtn_fail 终止解析，skip_os_break_in_debug_build 为真时
    * 返回空，编译入口返回 VK_ERROR_UNKNOWN、不交出对象，进程不中断；片元段失败
    * 时顶点段的 NIR 由入口释放（传输的分配数与销毁数在 main 末尾核对）。随后
    * 用 main 再编一次，确认进程继续且同一码流能编出。 */
   fflush(stdout);
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size, "nope", ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state, &out_vs,
            &out_ps, &info) == VK_ERROR_UNKNOWN &&
            out_vs == NULL && out_ps == NULL,
         "a vertex entry name that is not in the module fails without a debug "
         "break");
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            "nope", layouts, 0, &state, &out_vs, &out_ps,
            &info) == VK_ERROR_UNKNOWN &&
            out_vs == NULL && out_ps == NULL,
         "a fragment entry name that is not in the module fails without a "
         "debug break");
   CHECK(gfx_compile_raw(
            ldev, vs.spirv, vs.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, ps.spirv, ps.spirv_size,
            D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, layouts, 0, &state, &out_vs,
            &out_ps, &info) == VK_SUCCESS &&
            out_vs != NULL && out_ps != NULL,
         "the process continues: the same streams compile with main");
   gfx_shader_destroy(ldev, out_vs, out_ps);
   out_vs = NULL;
   out_ps = NULL;

   /* 销毁入口对空指针不做任何事。 */
   gfx_shader_destroy(ldev, NULL, NULL);
   CHECK(true, "destroying a null pair does nothing");

   d3d12_shader_dxil_output_free(&vs);
   d3d12_shader_dxil_output_free(&ps);
}

/* ---- 深度范围测试的片元序言（D12-ADV） ---------------------------------- */

/* 某一类指令在整份 NIR 里的条数。 */
static unsigned
depth_bounds_count(nir_shader *nir, nir_intrinsic_op op)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               count++;
         }
      }
   }
   return count;
}

/* 整份 NIR 里第一条深度输入附件读（image_deref_load）。没有时返回空。 */
static nir_intrinsic_instr *
depth_bounds_first_load(nir_shader *nir)
{
   nir_intrinsic_instr *first = NULL;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
            if (intrin->intrinsic == nir_intrinsic_image_deref_load) {
               first = intrin;
               return first;
            }
         }
      }
   }
   return first;
}

/* 写入覆盖掩码变量、值被改成 iand 的写法的条数。 */
/* 整份 NIR 里 iand 指令的条数（序言把覆盖掩码与通过位相与时多一条）。 */
static unsigned
depth_bounds_count_iand(nir_shader *nir)
{
   unsigned count = 0;

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_alu &&
                nir_instr_as_alu(instr)->op == nir_op_iand)
               count++;
         }
      }
   }
   return count;
}

static void
case_depth_bounds(struct panvk_device *ldev,
                  const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .depth_bounds = true,
      .depth_write_enable = false,
      .depth_format = 40, /* DXGI_FORMAT_D32_FLOAT */
   };
   struct d3d12_shader_dxil_output ps_spv;
   struct panvk_d3d12_gfx_shader_info info;
   struct panvk_shader *vs = NULL, *ps = NULL;
   VkResult result;

   printf("  -- depth bounds: the pixel preamble\n");

   /* 1. 序言的形状：常量颜色像素，单采样一次读与一次 demote。 */
   {
      nir_shader *nir = NULL;
      nir_variable *image;
      nir_intrinsic_instr *load;
      bool dropped = true;
      unsigned count;

      memset(&ps_spv, 0, sizeof(ps_spv));
      CHECK(gfx_translate(
               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
               D3D12_GFX_SHADER_PIXEL, false, NULL, &ps_spv),
            "depth bounds: the constant color pixel translates");
      CHECK(panvk_d3d12_shader_spirv_to_nir(
               ldev, VK_SHADER_STAGE_FRAGMENT_BIT, ps_spv.spirv,
               ps_spv.spirv_size, ps_spv.entry_point, NULL, &nir) == VK_SUCCESS &&
               nir != NULL, "depth bounds: the pixel translates to NIR");
      if (nir != NULL) {
         CHECK(panvk_d3d12_depth_bounds_apply(nir, 1, false, &dropped),
               "depth bounds: the single-sample preamble applies");
         CHECK(!dropped,
               "depth bounds: no early fragment tests were dropped");
         count = depth_bounds_count(nir, nir_intrinsic_image_deref_load);
         CHECK(count == 1, "depth bounds: one depth input attachment read");
         count = depth_bounds_count(nir, nir_intrinsic_demote);
         CHECK(count == 1, "depth bounds: one demote");
         load = depth_bounds_first_load(nir);
         CHECK(load != NULL, "depth bounds: the read is an image load");
         if (load != NULL) {
            nir_deref_instr *deref = nir_src_as_deref(load->src[0]);

            CHECK(deref != NULL && deref->deref_type == nir_deref_type_var &&
                     deref->var->data.mode == nir_var_uniform &&
                     deref->var->data.index == NIR_VARIABLE_NO_INDEX,
                  "depth bounds: the read is a uniform image without an "
                  "InputAttachmentIndex");
            CHECK(glsl_get_sampler_dim(deref->type) ==
                     GLSL_SAMPLER_DIM_SUBPASS,
                  "depth bounds: the single-sample read uses SUBPASS");
            CHECK(nir_intrinsic_dest_type(load) == nir_type_float32,
                  "depth bounds: the read produces a float depth");
         }
         /* 单采样不加覆盖掩码。 */
         image = nir_find_variable_with_location(nir, nir_var_shader_out,
                                                 FRAG_RESULT_SAMPLE_MASK);
         CHECK(image == NULL,
               "depth bounds: a single-sample shader writes no sample mask");
         CHECK(nir->info.fs.uses_discard,
               "depth bounds: the shader is marked as discarding");
         printf("  info depth bounds 1 sample: %u image load(s), 1 demote\n",
                count);
         ralloc_free(nir);
      }
      d3d12_shader_dxil_output_free(&ps_spv);
   }

   /* 2. 采样的四份读与覆盖掩码：新写一份覆盖掩码（1 的位是各样本的通过位）。 */
   {
      nir_shader *nir = NULL;
      nir_variable *mask_out;
      nir_intrinsic_instr *load;
      bool dropped = true;
      unsigned count;

      memset(&ps_spv, 0, sizeof(ps_spv));
      CHECK(gfx_translate(
               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT],
               D3D12_GFX_SHADER_PIXEL, false, NULL, &ps_spv),
            "depth bounds 4: the constant color pixel translates");
      CHECK(panvk_d3d12_shader_spirv_to_nir(
               ldev, VK_SHADER_STAGE_FRAGMENT_BIT, ps_spv.spirv,
               ps_spv.spirv_size, ps_spv.entry_point, NULL, &nir) == VK_SUCCESS &&
               nir != NULL, "depth bounds 4: the pixel translates to NIR");
      if (nir != NULL) {
         CHECK(panvk_d3d12_depth_bounds_apply(nir, 4, false, &dropped),
               "depth bounds 4: the four-sample preamble applies");
         count = depth_bounds_count(nir, nir_intrinsic_image_deref_load);
         CHECK(count == 4,
               "depth bounds 4: four depth input attachment reads");
         printf("  info depth bounds 4 samples: %u image load(s)\n", count);
         count = depth_bounds_count(nir, nir_intrinsic_demote);
         CHECK(count == 1, "depth bounds 4: one demote");
         load = depth_bounds_first_load(nir);
         CHECK(load != NULL &&
                  nir_intrinsic_image_dim(load) == GLSL_SAMPLER_DIM_SUBPASS_MS,
               "depth bounds 4: the reads use SUBPASS_MS");
         mask_out = nir_find_variable_with_location(nir, nir_var_shader_out,
                                                   FRAG_RESULT_SAMPLE_MASK);
         CHECK(mask_out != NULL,
               "depth bounds 4: a sample mask output is added");
         nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
         CHECK((nir->info.outputs_written &
                BITFIELD64_BIT(FRAG_RESULT_SAMPLE_MASK)) != 0,
               "depth bounds 4: the sample mask counts as an output");
         printf("  info depth bounds 4 samples: sample mask %s\n",
                mask_out != NULL ? "added" : "missing");
         ralloc_free(nir);
      }
      d3d12_shader_dxil_output_free(&ps_spv);
   }

   /* 3. 着色器自己写 SV_Coverage 时与通过的样本位相与。 */
   {
      nir_shader *nir = NULL;
      nir_variable *mask_out;
      bool dropped = true;
      unsigned count;

      memset(&ps_spv, 0, sizeof(ps_spv));
      CHECK(gfx_translate(
               &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_COVERAGE],
               D3D12_GFX_SHADER_PIXEL, false, NULL, &ps_spv),
            "depth bounds coverage: the coverage pixel translates");
      CHECK(panvk_d3d12_shader_spirv_to_nir(
               ldev, VK_SHADER_STAGE_FRAGMENT_BIT, ps_spv.spirv,
               ps_spv.spirv_size, ps_spv.entry_point, NULL, &nir) == VK_SUCCESS &&
               nir != NULL, "depth bounds coverage: the pixel translates to NIR");
      if (nir != NULL) {
         mask_out = nir_find_variable_with_location(nir, nir_var_shader_out,
                                                   FRAG_RESULT_SAMPLE_MASK);
         CHECK(mask_out != NULL,
               "depth bounds coverage: the shader writes SV_Coverage");
         count = depth_bounds_count_iand(nir);
         CHECK(count == 0,
               "depth bounds coverage: no iand before the preamble");
         CHECK(panvk_d3d12_depth_bounds_apply(nir, 4, false, &dropped),
               "depth bounds coverage: the preamble applies");
         count = depth_bounds_count_iand(nir);
         CHECK(count >= 1,
               "depth bounds coverage: the shader mask is ANDed with the pass "
               "bits");
         printf("  info depth bounds coverage: %u sample mask AND(s)\n", count);
         ralloc_free(nir);
      }
      d3d12_shader_dxil_output_free(&ps_spv);
   }

   /* 4. 提前深度测试：深度写打开时去掉，关闭时保留；depth_bounds 为假时不改。 */
   {
      struct {
         bool depth_bounds;
         bool depth_write;
         bool early_stays;
         bool dropped;
      } cases[] = {
         { true, true, false, true },
         { true, false, true, false },
         { false, true, true, false },
      };

      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         state.depth_bounds = cases[i].depth_bounds;
         state.depth_write_enable = cases[i].depth_write;
         result = gfx_compile(
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
            &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_EARLYDEPTH], false,
            &state, ldev, layouts, NULL, 0, &vs, &ps, &info);
         CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
               "depth bounds early: the pair compiles");
         if (result == VK_SUCCESS && ps != NULL) {
            CHECK(info.fragment_early_fragment_tests == cases[i].early_stays,
                  "depth bounds early: the early fragment tests flag");
            CHECK(info.fragment_early_fragment_tests_dropped ==
                     cases[i].dropped,
                  "depth bounds early: the dropped flag");
            printf("  info depth bounds early: bounds %d, depth write %d, "
                   "early %d, dropped %d\n",
                   cases[i].depth_bounds ? 1 : 0,
                   cases[i].depth_write ? 1 : 0,
                   info.fragment_early_fragment_tests ? 1 : 0,
                   info.fragment_early_fragment_tests_dropped ? 1 : 0);
         }
         gfx_shader_destroy(ldev, vs, ps);
         vs = ps = NULL;
      }
      state.depth_bounds = true;
      state.depth_write_enable = false;
   }

   /* 5. 没有像素着色器：补一份只有序言的空片元着色器。 */
   {
      result = gfx_compile(
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], NULL, false,
         &state, ldev, layouts, NULL, 0, &vs, &ps, &info);
      CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
            "depth bounds: a pipeline without a pixel shader gets the empty "
            "pixel stage");
      if (result == VK_SUCCESS && ps != NULL) {
         CHECK(info.has_fragment,
               "depth bounds: the summary reports a fragment stage");
         /* 写深度一位只来自按视口号判深度那一道（设备打开 multiViewport 时补的
          * "深度 = 插值深度"），见 case_fragment_summary。 */
         CHECK(info.fragment_writes_depth ==
                     ldev->vk.enabled_features.multiViewport &&
                  !info.fragment_writes_stencil &&
                  !info.fragment_writes_coverage,
               "depth bounds: the empty pixel stage writes no color or "
               "stencil, and depth only for the per-viewport depth pass");
         CHECK(!info.fragment_early_fragment_tests_dropped,
               "depth bounds: nothing was dropped for the empty pixel stage");
         printf("  info depth bounds empty pixel: %u bytes\n",
                info.fragment_binary_size);
      }
      gfx_shader_destroy(ldev, vs, ps);
      vs = ps = NULL;
   }

   /* 6. 整条编译：采样数 1 与 4 各成功一次。 */
   for (unsigned samples = 1; samples <= 4; samples *= 4) {
      state.rasterization_samples =
         samples == 1 ? VK_SAMPLE_COUNT_1_BIT : VK_SAMPLE_COUNT_4_BIT;
      result = gfx_compile(
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION],
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT], false, &state,
         ldev, layouts, NULL, 0, &vs, &ps, &info);
      CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL,
            samples == 1 ? "depth bounds: the single-sample pair compiles"
                         : "depth bounds: the four-sample pair compiles");
      printf("  info depth bounds %u sample(s): fragment %u bytes\n", samples,
             info.fragment_binary_size);
      gfx_shader_destroy(ldev, vs, ps);
      vs = ps = NULL;
   }
   state.rasterization_samples = VK_SAMPLE_COUNT_1_BIT;
   state.depth_bounds = false;
   state.depth_write_enable = false;
   state.depth_format = 0;
}

/* 输入附件的静态目标（panvk_shader.h 的 panvk_input_attachment_static_target）
 * 按输入附件映射的各种取值各查一次：D3D12 编译入口给的映射（深度与模板都不带
 * InputAttachmentIndex、颜色个数未知），以及 vk_graphics_state.h 里"不用"
 * （MESA_VK_ATTACHMENT_UNUSED）、"不带下标"（MESA_VK_ATTACHMENT_NO_INDEX）两个
 * 特殊取值。下标 0 是不带 InputAttachmentIndex 的输入附件，下标 n + 1 是
 * InputAttachmentIndex 为 n 的输入附件。 */
static void
case_input_attachment_static_target(void)
{
   const struct vk_input_attachment_location_state d3d12_ial = {
      .color_map = { 0, 1, 2, 3, 4, 5, 6, 7 },
      .color_attachment_count = MESA_VK_COLOR_ATTACHMENT_COUNT_UNKNOWN,
      .depth_att = MESA_VK_ATTACHMENT_NO_INDEX,
      .stencil_att = MESA_VK_ATTACHMENT_NO_INDEX,
   };
   const struct vk_input_attachment_location_state unused_ds_ial = {
      .color_map = { 0, 1 },
      .color_attachment_count = 2,
      .depth_att = MESA_VK_ATTACHMENT_UNUSED,
      .stencil_att = MESA_VK_ATTACHMENT_UNUSED,
   };
   const struct vk_input_attachment_location_state indexed_ds_ial = {
      .color_map = { MESA_VK_ATTACHMENT_UNUSED, 0 },
      .color_attachment_count = 2,
      .depth_att = 2,
      .stencil_att = MESA_VK_ATTACHMENT_NO_INDEX,
   };

   printf("  -- input attachment static target\n");

   CHECK(panvk_input_attachment_static_target(&d3d12_ial, 0) ==
            PANVK_ZS_ATTACHMENT,
         "static target: the D3D12 map sends index 0 to the depth/stencil "
         "attachment");
   CHECK(panvk_input_attachment_static_target(&unused_ds_ial, 0) == ~0u,
         "static target: unused depth and stencil leave index 0 unmapped");
   CHECK(panvk_input_attachment_static_target(&unused_ds_ial, 1) ==
            PANVK_COLOR_ATTACHMENT(0),
         "static target: index 1 maps to color attachment 0");
   CHECK(panvk_input_attachment_static_target(&unused_ds_ial, 2) ==
            PANVK_COLOR_ATTACHMENT(1),
         "static target: index 2 maps to color attachment 1");
   CHECK(panvk_input_attachment_static_target(&unused_ds_ial, 3) == ~0u,
         "static target: an index past the color count is unmapped");
   CHECK(panvk_input_attachment_static_target(&indexed_ds_ial, 3) ==
            PANVK_ZS_ATTACHMENT,
         "static target: a depth InputAttachmentIndex of 2 maps index 3 to "
         "depth/stencil");
   CHECK(panvk_input_attachment_static_target(&indexed_ds_ial, 0) ==
            PANVK_ZS_ATTACHMENT,
         "static target: a stencil without InputAttachmentIndex maps index 0 "
         "to depth/stencil");
   CHECK(panvk_input_attachment_static_target(&indexed_ds_ial, 1) ==
            PANVK_COLOR_ATTACHMENT(1),
         "static target: an unused color slot is skipped");
}

/* 深度范围变体的描述符引用。管线状态取开发板实测（D3D12 调试层打出的深度范围
 * 管线状态）：深度模板视图 Z32_FLOAT（DXGI_FORMAT_D32_FLOAT = 40）、单采样、
 * 深度测试开、写关、比较 7（GREATER_EQUAL）、DepthBoundsTestEnable=1、一个
 * RTV 格式 28（R8G8B8A8_UNORM）的渲染目标，像素着色器是常量颜色。深度测试与
 * 比较函数不进编译入口的状态（编译只看深度范围、深度写与深度格式）。另加多重
 * 采样 4 与没有像素着色器两组。
 *
 * 序言读深度用的输入附件在编译时已能定到深度模板附件，编出的片元变体只读瓦片
 * 缓冲、不引用任何描述符集（命令列表里没有描述符表时绘制才不被丢）；深度读的
 * 记账（input_attachment_read 的第 0 位）还在，绘制据此告诉硬件着色器读深度。
 * 对照：同一输入不开深度范围时，常量颜色像素不读输入附件、不引用描述符集。 */
static void
case_depth_bounds_descriptors(struct panvk_device *ldev,
                              const struct panvk_d3d12_binding_layouts *layouts)
{
   static const struct {
      const char *name;
      bool has_pixel;
      VkSampleCountFlagBits samples;
   } groups[] = {
      { "constant pixel, 1 sample", true, VK_SAMPLE_COUNT_1_BIT },
      { "constant pixel, 4 samples", true, VK_SAMPLE_COUNT_4_BIT },
      { "no pixel shader, 1 sample", false, VK_SAMPLE_COUNT_1_BIT },
   };
   char what[160];

   printf("  -- depth bounds: descriptor use of the fragment variant\n");

   for (unsigned g = 0; g < sizeof(groups) / sizeof(groups[0]); g++) {
      struct panvk_d3d12_gfx_state state = {
         .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
         .render_target_count = 1,
         .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
         .rasterization_samples = groups[g].samples,
         .depth_bounds = true,
         .depth_write_enable = false,
         .depth_format = 40, /* DXGI_FORMAT_D32_FLOAT */
      };
      const struct d3d12_dxil_corpus_entry *ps_entry =
         groups[g].has_pixel
            ? &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT]
            : NULL;
      struct panvk_d3d12_gfx_shader_info info;
      struct panvk_shader *vs = NULL, *ps = NULL;
      uint32_t plain_set_mask = 0, plain_ia_read = 0;
      bool plain_compiled = false;
      VkResult result;

      /* 对照：不开深度范围。没有像素着色器时不编片元段，用到的集记 0。 */
      state.depth_bounds = false;
      result = gfx_compile(
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], ps_entry,
         false, &state, ldev, layouts, NULL, 0, &vs, &ps, &info);
      snprintf(what, sizeof(what),
               "depth bounds descriptors (%s): the pair without depth bounds "
               "compiles",
               groups[g].name);
      CHECK(result == VK_SUCCESS && vs != NULL &&
               (ps != NULL) == groups[g].has_pixel,
            what);
      if (result == VK_SUCCESS) {
         plain_compiled = true;
         if (ps != NULL) {
            const struct panvk_shader_variant *fs = panvk_shader_hw_variant(ps);

            plain_set_mask = fs->desc_info.used_set_mask;
            plain_ia_read = fs->fs.input_attachment_read;
            snprintf(what, sizeof(what),
                     "depth bounds descriptors (%s): without depth bounds the "
                     "fragment variant uses no set and reads no input "
                     "attachment",
                     groups[g].name);
            CHECK(plain_set_mask == 0 && plain_ia_read == 0, what);
         }
      }
      gfx_shader_destroy(ldev, vs, ps);
      vs = ps = NULL;

      state.depth_bounds = true;
      result = gfx_compile(
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION], ps_entry,
         false, &state, ldev, layouts, NULL, 0, &vs, &ps, &info);
      snprintf(what, sizeof(what),
               "depth bounds descriptors (%s): the pair with depth bounds "
               "compiles",
               groups[g].name);
      CHECK(result == VK_SUCCESS && vs != NULL && ps != NULL, what);
      if (result == VK_SUCCESS && ps != NULL) {
         const struct panvk_shader_variant *fs = panvk_shader_hw_variant(ps);

         snprintf(what, sizeof(what),
                  "depth bounds descriptors (%s): the fragment variant uses "
                  "no descriptor set",
                  groups[g].name);
         CHECK(fs->desc_info.used_set_mask == 0, what);
         snprintf(what, sizeof(what),
                  "depth bounds descriptors (%s): the used sets match the "
                  "variant without depth bounds",
                  groups[g].name);
         CHECK(plain_compiled && fs->desc_info.used_set_mask == plain_set_mask,
               what);
         snprintf(what, sizeof(what),
                  "depth bounds descriptors (%s): the depth read is still "
                  "recorded (input_attachment_read bit 0)",
                  groups[g].name);
         CHECK((fs->fs.input_attachment_read & BITFIELD_BIT(0)) != 0, what);
         printf("  info depth bounds descriptors (%s): used_set_mask 0x%x "
                "(without depth bounds 0x%x), input_attachment_read 0x%x, "
                "fragment %u bytes\n",
                groups[g].name, fs->desc_info.used_set_mask, plain_set_mask,
                fs->fs.input_attachment_read, info.fragment_binary_size);
      }
      gfx_shader_destroy(ldev, vs, ps);
      vs = ps = NULL;
   }
}

/* 着色器缓存两段配对的三类输入，接口全部取自真后端编出的对象：
 *   - noperspective 不一致：gfx_vs_uv_vertexid 分别与 gfx_ps_uv_linear、
 *     gfx_ps_uv_noperspective 一起编，取"与缺省插值的像素段一起编的顶点段"配
 *     "noperspective 的像素段"，判 NOPERSPECTIVE，两边掩码是两份像素段各自的掩码；
 *   - 没有像素段时编的顶点段（记录种类 DYNAMIC）配 noperspective 的像素段：
 *     noperspective 一步相容，整体相容；
 *   - 16 位不一致：上面同一次编译的一对的真实接口，把两段都用到的一个槽的顶点段
 *     位宽改成 16（同分量数的 16 位浮点格式），判 SLOT_WIDTH，槽号与两边位宽
 *     正确。
 * 两份像素段的输入签名逐项相同，键只差 ShaderCodeHash；同一份顶点段按两种掩码编出
 * 的二进制不同，说明掩码确实固化进了程序。 */
static void
case_cache_pairing(struct panvk_device *ldev,
                   const struct panvk_d3d12_binding_layouts *layouts)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 1,
      .render_target_formats = { VK_FORMAT_R8G8B8A8_UNORM },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct panvk_d3d12_gfx_state vs_only_state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = 0,
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   const struct d3d12_dxil_corpus_entry *vs_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_UV_VERTEXID];
   struct panvk_shader *vs_lin = NULL, *ps_lin = NULL;
   struct panvk_shader *vs_nop = NULL, *ps_nop = NULL;
   struct panvk_shader *vs_alone = NULL, *ps_none = NULL;
   struct panvk_d3d12_gfx_shader_info info;
   struct d3d12_cache_stage_interface iface_lin, iface_nop, iface_alone,
      iface_cross, iface_alone_nop, iface_16;
   struct d3d12_cache_pair_record record;
   struct d3d12_cache_pair_result r;
   uint32_t both;
   unsigned slot;
   VkResult result;

   printf("  -- shader cache stage pairing --\n");
   result = gfx_compile(vs_entry,
                        &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_UV_LINEAR],
                        false, &state, ldev, layouts, NULL, 0, &vs_lin, &ps_lin,
                        &info);
   CHECK(result == VK_SUCCESS && vs_lin != NULL && ps_lin != NULL,
         "gfx_vs_uv_vertexid and gfx_ps_uv_linear compile together");
   result = gfx_compile(
      vs_entry, &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_UV_NOPERSPECTIVE],
      false, &state, ldev, layouts, NULL, 0, &vs_nop, &ps_nop, &info);
   CHECK(result == VK_SUCCESS && vs_nop != NULL && ps_nop != NULL,
         "gfx_vs_uv_vertexid and gfx_ps_uv_noperspective compile together");
   result = gfx_compile(vs_entry, NULL, false, &vs_only_state, ldev, layouts,
                        NULL, 0, &vs_alone, &ps_none, &info);
   CHECK(result == VK_SUCCESS && vs_alone != NULL && ps_none == NULL,
         "gfx_vs_uv_vertexid compiles without a pixel stage");
   if (vs_lin == NULL || ps_lin == NULL || vs_nop == NULL || ps_nop == NULL ||
       vs_alone == NULL)
      goto done;

   CHECK(pair_interface(ldev, vs_lin, ps_lin, &iface_lin) &&
            pair_interface(ldev, vs_nop, ps_nop, &iface_nop) &&
            pair_interface(ldev, vs_alone, NULL, &iface_alone),
         "the interfaces of the three compiled sets are readable");
   CHECK(iface_lin.pixel_noperspective == 0u,
         "the default-interpolation pixel stage has noperspective mask 0");
   CHECK(iface_nop.pixel_noperspective != 0u &&
            (iface_nop.pixel_noperspective & ~iface_nop.pixel_read) == 0u,
         "the noperspective pixel stage sets a bit of a slot it reads");
   CHECK(!iface_alone.has_pixel && pair_record_of(&iface_alone).kind ==
                                      D3D12_CACHE_PAIR_VERTEX_DYNAMIC,
         "the vertex stage compiled alone records the dynamic kind");
   printf("  info pairing: uv_linear reads 0x%08x mask 0x%x, uv_noperspective "
          "reads 0x%08x mask 0x%x, uv_vertexid writes 0x%08x\n",
          iface_lin.pixel_read, iface_lin.pixel_noperspective,
          iface_nop.pixel_read, iface_nop.pixel_noperspective,
          iface_lin.vertex_written);
   {
      const struct panvk_shader_variant *a = panvk_shader_hw_variant(vs_lin);
      const struct panvk_shader_variant *b = panvk_shader_hw_variant(vs_nop);
      const uint64_t ha = XXH64(a->bin_ptr, a->bin_size, 0);
      const uint64_t hb = XXH64(b->bin_ptr, b->bin_size, 0);

      printf("  info pairing: uv_vertexid with uv_linear %u bytes xxh64 %016llx, "
             "with uv_noperspective %u bytes xxh64 %016llx\n",
             a->bin_size, (unsigned long long)ha, b->bin_size,
             (unsigned long long)hb);
      CHECK(a->bin_size != b->bin_size || ha != hb,
            "the vertex binaries compiled with the two pixel stages differ: "
            "the noperspective mask is fixed into the vertex program");
   }

   /* noperspective 不一致：按 uv_linear 编的顶点段配 uv_noperspective。 */
   record = pair_record_of(&iface_lin);
   CHECK(pair_interface(ldev, vs_lin, ps_nop, &iface_cross),
         "the interface of the crossed pair is readable");
   r = d3d12_cache_pair_check(&record, &iface_cross);
   CHECK(r.check == D3D12_CACHE_PAIR_NOPERSPECTIVE && r.vertex_value == 0u &&
            r.pixel_value == iface_nop.pixel_noperspective,
         "the vertex stage fixed for uv_linear paired with uv_noperspective is "
         "NOPERSPECTIVE with masks 0x0 and the noperspective pixel mask");
   printf("  info pairing cross: %s vertex 0x%x pixel 0x%x\n",
          d3d12_cache_pair_check_name(r.check), r.vertex_value, r.pixel_value);
   /* 反过来：按 uv_noperspective 编的顶点段配 uv_linear。 */
   record = pair_record_of(&iface_nop);
   CHECK(pair_interface(ldev, vs_nop, ps_lin, &iface_cross),
         "the interface of the reverse crossed pair is readable");
   r = d3d12_cache_pair_check(&record, &iface_cross);
   CHECK(r.check == D3D12_CACHE_PAIR_NOPERSPECTIVE &&
            r.vertex_value == iface_nop.pixel_noperspective &&
            r.pixel_value == 0u,
         "the vertex stage fixed for uv_noperspective paired with uv_linear is "
         "NOPERSPECTIVE");

   /* 没有像素段时编的顶点段：掩码在绘制时读，noperspective 一步相容。 */
   record = pair_record_of(&iface_alone);
   CHECK(pair_interface(ldev, vs_alone, ps_nop, &iface_alone_nop),
         "the interface of the vertex-only stage with uv_noperspective is "
         "readable");
   r = d3d12_cache_pair_check(&record, &iface_alone_nop);
   CHECK(r.check == D3D12_CACHE_PAIR_OK,
         "the vertex stage compiled without a pixel stage pairs with the "
         "noperspective pixel stage");

   /* 16 位不一致：两段都用到的最低一个槽，把顶点段的位宽改成 16。 */
   both = iface_lin.vertex_written & iface_lin.pixel_read;
   CHECK(both != 0u, "the linked pair has a slot both stages use");
   if (both != 0u) {
      slot = (unsigned)u_bit_scan(&both);
      iface_16 = iface_lin;
      CHECK(iface_16.vertex_bits[slot] == 32u &&
               iface_16.pixel_bits[slot] == 32u,
            "both stages use the shared slot at 32 bits");
      iface_16.vertex_bits[slot] = (uint8_t)util_format_get_component_bits(
         PIPE_FORMAT_R16G16_FLOAT, UTIL_FORMAT_COLORSPACE_RGB, 0);
      record = pair_record_of(&iface_lin);
      r = d3d12_cache_pair_check(&record, &iface_16);
      CHECK(r.check == D3D12_CACHE_PAIR_SLOT_WIDTH && r.slot == slot &&
               r.vertex_value == 16u && r.pixel_value == 32u,
            "a 16-bit vertex output on a slot the pixel stage reads at 32 bits "
            "is SLOT_WIDTH with the slot and both widths");
      printf("  info pairing 16-bit: %s slot VAR%u vertex %u-bit pixel "
             "%u-bit\n",
             d3d12_cache_pair_check_name(r.check), r.slot, r.vertex_value,
             r.pixel_value);
   }

done:
   gfx_shader_destroy(ldev, vs_lin, ps_lin);
   gfx_shader_destroy(ldev, vs_nop, ps_nop);
   gfx_shader_destroy(ldev, vs_alone, ps_none);
}

/* 一次编译交回的五个对象（没有的阶段为 NULL），由 vary16_destroy 销毁。 */
struct vary16_objects {
   struct panvk_shader *vs, *hs, *ds, *gs, *ps;
};

static void
vary16_destroy(struct panvk_device *ldev, struct vary16_objects *obj)
{
   if (obj->vs != NULL || obj->gs != NULL || obj->ps != NULL)
      panvk_d3d12_internal_gfx_shader_destroy(ldev, obj->vs, NULL, NULL,
         obj->hs, obj->ds, obj->gs, obj->ps);
   memset(obj, 0, sizeof(*obj));
}

/* 按内部设备的着色器能力译出顶点段、可选的几何段与可选的像素段，一起编译。有像素
 * 段时渲染目标是一个 R16G16B16A16_SFLOAT，没有时不设渲染目标。ps_float16 为真时
 * 核对像素段的 SPIR-V 声明 Float16；几何段不核对（只转发数据）。成功时交回各阶段
 * 的对象，由调用方用 vary16_destroy 销毁；失败时全部为 NULL。 */
static bool
vary16_compile(struct panvk_device *ldev,
               const struct panvk_d3d12_binding_layouts *layouts,
               const struct d3d12_root_signature *rs,
               const struct d3d12_shader_caps *caps,
               const struct d3d12_dxil_corpus_entry *vs_entry,
               const struct d3d12_dxil_corpus_entry *gs_entry,
               const struct d3d12_dxil_corpus_entry *ps_entry, bool ps_float16,
               struct vary16_objects *obj)
{
   struct panvk_d3d12_gfx_state state = {
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
      .render_target_count = ps_entry != NULL ? 1 : 0,
      .render_target_formats = { ps_entry != NULL
                                    ? VK_FORMAT_R16G16B16A16_SFLOAT
                                    : VK_FORMAT_UNDEFINED },
      .rasterization_samples = VK_SAMPLE_COUNT_1_BIT,
      .alpha_to_coverage_enable = false,
   };
   struct d3d12_shader_dxil_output vs, gs, ps;
   struct panvk_d3d12_gfx_shader_info info;
   VkResult result = VK_ERROR_UNKNOWN;
   bool ok = false;
   char what[160];

   memset(obj, 0, sizeof(*obj));
   memset(&vs, 0, sizeof(vs));
   memset(&gs, 0, sizeof(gs));
   memset(&ps, 0, sizeof(ps));
   if (!fp16_translate(vs_entry, rs, caps, &vs) ||
       (gs_entry != NULL && !caps_translate(gs_entry, rs, caps, false, &gs)) ||
       (ps_entry != NULL &&
        !caps_translate(ps_entry, rs, caps, ps_float16, &ps)))
      goto done;

   memset(&info, 0, sizeof(info));
   result = panvk_d3d12_internal_gfx_shader_compile(ldev, vs.spirv,
      vs.spirv_size, D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT, NULL, 0, NULL, NULL,
      0, NULL, NULL, 0, NULL, NULL, 0, NULL, gs.spirv, gs.spirv_size,
      gs_entry != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, ps.spirv,
      ps.spirv_size,
      ps_entry != NULL ? D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT : NULL, layouts,
      0, &state, NULL, 0, NULL, 0, NULL, false, &obj->vs, NULL, NULL, &obj->hs,
      &obj->ds, &obj->gs, &obj->ps, &info);
   ok = result == VK_SUCCESS && obj->vs != NULL &&
        (gs_entry == NULL) == (obj->gs == NULL) &&
        (ps_entry == NULL) == (obj->ps == NULL);
   snprintf(what, sizeof(what), "vary16: %s%s%s%s%s compile together",
            vs_entry->name, gs_entry != NULL ? " + " : "",
            gs_entry != NULL ? gs_entry->name : "", ps_entry != NULL ? " + " : "",
            ps_entry != NULL ? ps_entry->name : " (no pixel stage)");
   CHECK(ok, what);

done:
   d3d12_shader_dxil_output_free(&vs);
   d3d12_shader_dxil_output_free(&gs);
   d3d12_shader_dxil_output_free(&ps);
   if (!ok)
      vary16_destroy(ldev, obj);
   return ok;
}

/* 变体的 XXH64；变体为空时为 0。 */
static uint64_t
vary16_hash(const struct panvk_shader_variant *v)
{
   return v->bin_size > 0 ? XXH64(v->bin_ptr, v->bin_size, 0) : 0;
}

/* 同一批里没有像素段时顶点段不降（compile_shaders 的 mediump_vary16_candidates 只在
 * 批里恰是顶点段加片元段时给出候选）：fp16_vs_min16 不带像素段单独编，硬件变体的
 * 输出表没有 16 位槽；硬件与软件变体的二进制与它和 fp16_ps_float（全 32 位读）一起
 * 编时的那一份逐字节相同，说明单独编时 mediump 输出照旧按 32 位写。vs32 是与
 * fp16_ps_float 一起编出的顶点段。 */
static void
vary16_check_vs_alone(struct panvk_device *ldev,
                      const struct panvk_d3d12_binding_layouts *layouts,
                      const struct d3d12_root_signature *rs,
                      const struct d3d12_shader_caps *caps,
                      const struct d3d12_dxil_corpus_entry *vs_entry,
                      struct panvk_shader *vs32)
{
   struct vary16_objects alone;

   if (!vary16_compile(ldev, layouts, rs, caps, vs_entry, NULL, NULL, false,
                       &alone))
      return;

   const struct panvk_shader_variant *hw = panvk_shader_hw_variant(alone.vs);
   const struct panvk_shader_variant *sw =
      &alone.vs->variants[PANVK_VS_VARIANT_SW];
   const struct panvk_shader_variant *ref_hw = panvk_shader_hw_variant(vs32);
   const struct panvk_shader_variant *ref_sw =
      &vs32->variants[PANVK_VS_VARIANT_SW];

   CHECK(panvk_io16_slots_from_varyings(hw->info.varyings.output,
                                        PAN_MAX_VARYINGS)
               .slots == 0u,
         "vary16: fp16_vs_min16 compiled without a pixel stage has no 16-bit "
         "slot in its output table");
   printf("  info vary16 alone: hardware %u bytes xxh64 %016llx, software %u "
          "bytes xxh64 %016llx\n",
          hw->bin_size, (unsigned long long)vary16_hash(hw), sw->bin_size,
          (unsigned long long)vary16_hash(sw));
   CHECK(hw->bin_size > 0 && hw->bin_size == ref_hw->bin_size &&
            vary16_hash(hw) == vary16_hash(ref_hw),
         "vary16: the hardware variant compiled alone equals the one compiled "
         "with fp16_ps_float");
   CHECK(sw->bin_size > 0 && sw->bin_size == ref_sw->bin_size &&
            vary16_hash(sw) == vary16_hash(ref_sw),
         "vary16: the software variant compiled alone equals the one compiled "
         "with fp16_ps_float");
   vary16_destroy(ldev, &alone);
}

/* 批里有几何段时不降：片元段读的是几何着色器 rast 段写的值，rast 段按 32 位写
 * mediump 输出，所以 compile_shaders 不给候选。fp16_vs_min16 + fp16_gs_min16（原样
 * 转发，签名对位）分别配 fp16_ps_min16 与 fp16_ps_float 一起编：配 fp16_ps_min16 时
 * 像素段的输入表没有 16 位槽，顶点段的输出表也没有；顶点段各变体的二进制在两次编译
 * 中逐字节相同，说明顶点段不随像素段的读法改变。 */
static void
vary16_check_geometry(struct panvk_device *ldev,
                      const struct panvk_d3d12_binding_layouts *layouts,
                      const struct d3d12_root_signature *rs,
                      const struct d3d12_shader_caps *caps,
                      const struct d3d12_dxil_corpus_entry *vs_entry)
{
   const struct d3d12_dxil_corpus_entry *gs_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_GS_MIN16];
   struct vary16_objects g16, g32;
   unsigned index = 0;

   if (!vary16_compile(ldev, layouts, rs, caps, vs_entry, gs_entry,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_PS_MIN16], true,
                       &g16))
      return;
   if (!vary16_compile(ldev, layouts, rs, caps, vs_entry, gs_entry,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_PS_FLOAT],
                       false, &g32)) {
      vary16_destroy(ldev, &g16);
      return;
   }

   CHECK(panvk_io16_slots_from_varyings(
            panvk_shader_hw_variant(g16.ps)->info.varyings.input,
            PAN_MAX_VARYINGS)
               .slots == 0u,
         "vary16: with a geometry stage, fp16_ps_min16 has no 16-bit slot in "
         "its input table");
   CHECK(panvk_io16_slots_from_varyings(
            panvk_shader_hw_variant(g16.vs)->info.varyings.output,
            PAN_MAX_VARYINGS)
               .slots == 0u,
         "vary16: with a geometry stage, fp16_vs_min16 has no 16-bit slot in "
         "its output table");

   const struct panvk_shader_variant *b = g32.vs->variants;

   panvk_shader_foreach_variant(g16.vs, a) {
      printf("  info vary16 geometry: vertex variant %u %u bytes xxh64 "
             "%016llx\n",
             index, a->bin_size, (unsigned long long)vary16_hash(a));
      CHECK(a->bin_size == b[index].bin_size &&
               vary16_hash(a) == vary16_hash(&b[index]),
            "vary16: with a geometry stage, every vertex variant is the same "
            "with fp16_ps_min16 and with fp16_ps_float");
      index++;
   }
   CHECK(panvk_shader_hw_variant(g16.vs)->bin_size > 0 ||
            g16.vs->variants[PANVK_VS_VARIANT_SW].bin_size > 0,
         "vary16: with a geometry stage, the vertex stage has a non-empty "
         "variant");

   vary16_destroy(ldev, &g16);
   vary16_destroy(ldev, &g32);
}

/* 当纹理坐标用、按 noperspective 插值读的 mediump 槽不降：fp16_vs_min16_uv 与
 * fp16_ps_min16_uv 一起编，三个 varying 在两段都是最小精度。两段都用到的三个槽里，
 * 缺省插值、只参与运算的 COLOR0 两段都是 16 位；像素段按 noperspective 插值读的
 * COLOR1（接口的 noperspective 掩码里的一位）两段都是 32 位，因为顶点段写出前乘以
 * w，16 位时会溢出；余下的 TEXCOORD0 直接当采样坐标，两段都是 32 位
 * （bi_fp32_varying_mask）。内部几何着色器的 16 位槽掩码只含 COLOR0 的槽。 */
static void
vary16_check_uv_pair(struct panvk_device *ldev,
                     const struct panvk_d3d12_binding_layouts *layouts,
                     const struct d3d12_root_signature *rs,
                     const struct d3d12_shader_caps *caps)
{
   struct vary16_objects u;
   struct d3d12_cache_stage_interface iface;
   unsigned slot16 = 0, slot_np = 0, slot_uv = 0, n16 = 0, n_uv = 0;
   uint32_t shared, np, m;

   if (!vary16_compile(ldev, layouts, rs, caps,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_VS_MIN16_UV],
                       NULL,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_PS_MIN16_UV],
                       true, &u))
      return;

   CHECK(pair_interface(ldev, u.vs, u.ps, &iface),
         "vary16: the interface of fp16_vs_min16_uv and fp16_ps_min16_uv is "
         "readable");
   shared = iface.vertex_written & iface.pixel_read;
   np = iface.pixel_noperspective & shared;
   CHECK(util_bitcount(shared) == 3u,
         "vary16: fp16_vs_min16_uv and fp16_ps_min16_uv share three slots");
   CHECK(util_bitcount(np) == 1u,
         "vary16: fp16_ps_min16_uv reads one shared slot (COLOR1) with "
         "noperspective interpolation");

   m = shared;
   while (m != 0u) {
      const unsigned s = (unsigned)u_bit_scan(&m);

      CHECK(iface.vertex_bits[s] == iface.pixel_bits[s],
            "vary16: the uv pair has equal widths on every shared slot");
      if (np & BITFIELD_BIT(s)) {
         slot_np = s;
         CHECK(iface.vertex_bits[s] == 32u && iface.pixel_bits[s] == 32u,
               "vary16: the noperspective mediump slot (COLOR1) stays 32-bit");
      } else if (iface.vertex_bits[s] == 16u) {
         slot16 = s;
         n16++;
      } else {
         slot_uv = s;
         n_uv++;
         CHECK(iface.vertex_bits[s] == 32u && iface.pixel_bits[s] == 32u,
               "vary16: the mediump texture coordinate slot (TEXCOORD0) stays "
               "32-bit");
      }
   }
   CHECK(n16 == 1u && n_uv == 1u,
         "vary16: in the uv pair one slot (COLOR0) is 16-bit and one "
         "non-noperspective slot (TEXCOORD0) is 32-bit");
   printf("  info vary16 uv pair: writes 0x%08x reads 0x%08x noperspective "
          "0x%x, 16-bit VAR%u, texture coordinate VAR%u %u-bit, noperspective "
          "VAR%u %u-bit\n",
          iface.vertex_written, iface.pixel_read, iface.pixel_noperspective,
          slot16, slot_uv, iface.vertex_bits[slot_uv], slot_np,
          iface.vertex_bits[slot_np]);

   const struct panvk_io16_slots io16 = panvk_io16_slots_from_varyings(
      panvk_shader_hw_variant(u.vs)->info.varyings.output, PAN_MAX_VARYINGS);
   const uint64_t want = BITFIELD64_BIT(VARYING_SLOT_VAR0 + slot16);

   CHECK(io16.slots == want && io16.float_slots == want,
         "vary16: the internal geometry 16-bit slot mask of the uv pair is the "
         "COLOR0 slot only");
   vary16_destroy(ldev, &u);
}

/* 顶点段与片元段链接编译时的 16 位 mediump varying 与着色器缓存的两段配对：
 *   - 同一份 fp16_vs_min16 分别与 fp16_ps_min16（COLOR0 是 min16float4）和
 *     fp16_ps_float（COLOR0 是 float4，签名逐项对位）一起编。前一对的 COLOR0 槽
 *     两段都是 16 位，后一对两段都是 32 位；其余两段都用到的槽（TEXCOORD0）两对都
 *     是 32 位：它在两段里都是 float2，不是候选。两份顶点段的二进制不同，说明位宽
 *     随一起编的像素段固化进了程序。
 *   - 交叉配对：按 fp16_ps_min16 编的顶点段配 fp16_ps_float、按 fp16_ps_float 编的
 *     顶点段配 fp16_ps_min16，按着色器缓存两段都命中时的同一条路判，都是
 *     SLOT_WIDTH，槽号是 COLOR0 的槽，两边位宽分别是 16/32 与 32/16。
 *   - 内部几何着色器的 16 位槽掩码（直通与多边形模式几何着色器按顶点段硬件变体的
 *     输出表取，panvk_io16_slots_from_varyings）只含 COLOR0 的槽。
 *   - 不降的三种情形各一例真实编译：同一批里没有像素段（vary16_check_vs_alone）、
 *     批里有几何段（vary16_check_geometry）、mediump 槽在像素段当纹理坐标用或按
 *     noperspective 插值读（vary16_check_uv_pair）。 */
static void
case_vary16_pairing(struct panvk_device *ldev,
                    const struct panvk_d3d12_binding_layouts *layouts)
{
   const struct d3d12_dxil_corpus_entry *vs_entry =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_VS_MIN16];
   struct d3d12_device dev;
   struct d3d12_shader_caps caps;
   const struct d3d12_root_signature *rs;
   struct vary16_objects p16, p32;
   struct panvk_shader *vs16, *ps16, *vs32, *ps32;
   struct d3d12_cache_stage_interface i16, i32, cross;
   struct d3d12_cache_pair_record record;
   struct d3d12_cache_pair_result r;
   uint32_t both16, both32;
   unsigned slot = 0, s;

   printf("  -- 16-bit mediump varyings and the stage pairing --\n");
   memset(&dev, 0, sizeof(dev));
   memset(&caps, 0, sizeof(caps));
   dev.backend = &d3d12_device_backend_panvk;
   dev.logical_device = ldev;
   CHECK(d3d12_device_backend_panvk.shader_caps(&dev, &caps),
         "vary16: shader caps read from the internal logical device");
   rs = gfx_rsig_create();
   CHECK(rs != NULL, "vary16: root signature with the SRV table and the "
                     "static sampler created");
   if (rs == NULL)
      return;

   memset(&p16, 0, sizeof(p16));
   memset(&p32, 0, sizeof(p32));
   if (!vary16_compile(ldev, layouts, rs, &caps, vs_entry, NULL,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_PS_MIN16], true,
                       &p16) ||
       !vary16_compile(ldev, layouts, rs, &caps, vs_entry, NULL,
                       &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_FP16_PS_FLOAT], false,
                       &p32))
      goto done;
   vs16 = p16.vs;
   ps16 = p16.ps;
   vs32 = p32.vs;
   ps32 = p32.ps;

   CHECK(pair_interface(ldev, vs16, ps16, &i16) &&
            pair_interface(ldev, vs32, ps32, &i32),
         "vary16: the interfaces of the two linked pairs are readable");

   /* 前一对：恰有一个两段都用到的 16 位槽（COLOR0），两段位宽相同。 */
   both16 = i16.vertex_written & i16.pixel_read;
   both32 = i32.vertex_written & i32.pixel_read;
   CHECK(both16 != 0u && both16 == both32,
         "vary16: both pairs use the same slots on both stages");
   {
      unsigned n16 = 0;
      uint32_t m = both16;

      while (m != 0u) {
         s = (unsigned)u_bit_scan(&m);
         if (i16.vertex_bits[s] == 16u) {
            slot = s;
            n16++;
         }
         CHECK(i16.vertex_bits[s] == i16.pixel_bits[s],
               "vary16: the pair with fp16_ps_min16 has equal widths on every "
               "shared slot");
         CHECK(i32.vertex_bits[s] == 32u && i32.pixel_bits[s] == 32u,
               "vary16: the pair with fp16_ps_float uses 32 bits on every "
               "shared slot");
      }
      CHECK(n16 == 1u,
            "vary16: exactly one shared slot (COLOR0) is 16-bit in the pair "
            "with fp16_ps_min16");
      printf("  info vary16: min16 pair writes 0x%08x reads 0x%08x, 16-bit "
             "slot VAR%u; float pair writes 0x%08x reads 0x%08x\n",
             i16.vertex_written, i16.pixel_read, slot, i32.vertex_written,
             i32.pixel_read);
   }

   {
      const struct panvk_shader_variant *a = panvk_shader_hw_variant(vs16);
      const struct panvk_shader_variant *b = panvk_shader_hw_variant(vs32);

      CHECK(a->bin_size != b->bin_size ||
               XXH64(a->bin_ptr, a->bin_size, 0) !=
                  XXH64(b->bin_ptr, b->bin_size, 0),
            "vary16: the vertex binaries compiled with the two pixel stages "
            "differ: the varying width is fixed into the vertex program");

      const struct panvk_io16_slots io16 =
         panvk_io16_slots_from_varyings(a->info.varyings.output,
                                        PAN_MAX_VARYINGS);
      const uint64_t want = BITFIELD64_BIT(VARYING_SLOT_VAR0 + slot);

      CHECK(io16.slots == want && io16.float_slots == want,
            "vary16: the internal geometry 16-bit slot mask is the COLOR0 slot "
            "only");
      CHECK(panvk_io16_slots_from_varyings(b->info.varyings.output,
                                           PAN_MAX_VARYINGS)
                  .slots == 0u,
            "vary16: the vertex stage compiled with fp16_ps_float has no "
            "16-bit slot");
   }

   /* 交叉配对：按 fp16_ps_min16 编的顶点段配 fp16_ps_float。 */
   record = pair_record_of(&i16);
   CHECK(pair_interface(ldev, vs16, ps32, &cross),
         "vary16: the interface of the crossed pair is readable");
   r = d3d12_cache_pair_check(&record, &cross);
   CHECK(r.check == D3D12_CACHE_PAIR_SLOT_WIDTH && r.slot == slot &&
            r.vertex_value == 16u && r.pixel_value == 32u,
         "vary16: the vertex stage compiled with fp16_ps_min16 paired with "
         "fp16_ps_float is SLOT_WIDTH, vertex 16-bit, pixel 32-bit");
   printf("  info vary16 cross: %s slot VAR%u vertex %u-bit pixel %u-bit\n",
          d3d12_cache_pair_check_name(r.check), r.slot, r.vertex_value,
          r.pixel_value);

   /* 反过来：按 fp16_ps_float 编的顶点段配 fp16_ps_min16。 */
   record = pair_record_of(&i32);
   CHECK(pair_interface(ldev, vs32, ps16, &cross),
         "vary16: the interface of the reverse crossed pair is readable");
   r = d3d12_cache_pair_check(&record, &cross);
   CHECK(r.check == D3D12_CACHE_PAIR_SLOT_WIDTH && r.slot == slot &&
            r.vertex_value == 32u && r.pixel_value == 16u,
         "vary16: the vertex stage compiled with fp16_ps_float paired with "
         "fp16_ps_min16 is SLOT_WIDTH, vertex 32-bit, pixel 16-bit");
   printf("  info vary16 reverse cross: %s slot VAR%u vertex %u-bit pixel "
          "%u-bit\n",
          d3d12_cache_pair_check_name(r.check), r.slot, r.vertex_value,
          r.pixel_value);

   vary16_check_vs_alone(ldev, layouts, rs, &caps, vs_entry, vs32);
   vary16_check_geometry(ldev, layouts, rs, &caps, vs_entry);
   vary16_check_uv_pair(ldev, layouts, rs, &caps);

done:
   vary16_destroy(ldev, &p16);
   vary16_destroy(ldev, &p32);
   gfx_rsig_destroy();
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

   printf("D12-GSH-COMP: vertex and fragment stages compiled and linked on "
          "the internal logical device\n");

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

   result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
   CHECK(result == VK_SUCCESS && layouts_built(&layouts),
         "four binding layouts created for the graphics compile");
   if (result != VK_SUCCESS)
      goto out;

   case_vertex_only(ldev, &layouts);
   case_vertex_fragment(ldev, &layouts);
   case_sm6_gfx_corpus(ldev, &layouts);
   case_ps_feedback(ldev, &layouts);
   case_barycentrics(ldev, &layouts);
   case_fp16_corpus(ldev, &layouts);
   case_wave_corpus(ldev, &layouts);
   case_view_mask_compile(ldev, &layouts);
   case_view_instancing_viewport(ldev, &layouts);
   case_geometry_stage(ldev, &layouts);
   case_geometry_patch_input(ldev, &layouts);
   case_tessellation_stage(ldev, &layouts);
   case_mesh_stages(ldev, &layouts);
   case_mesh_serialization_roundtrip(ldev, &layouts);
   case_point_variant(ldev, &layouts);
   case_ps_static_sampler(ldev, &layouts);
   case_fragment_summary(ldev, &layouts);
   case_uav_stages(ldev, &layouts);
   case_uav_without_features(phys);
   case_wireframe_variant(phys);
   case_geometry_without_feature(phys);
   case_tessellation_without_feature(phys);
   case_wave_without_geometry(phys);
   case_vs_clip_features(ldev, &layouts);
   case_vs_clip_without_features(phys);
   case_xfb_plan_apply();
   case_fixed_layer_apply();
   case_xfb_compile(ldev, &layouts);
   case_gts_so_vs_compile(ldev, &layouts);
   case_xfb_domain_compile(ldev, &layouts);
   case_rejections(ldev, &layouts);
   case_tessellation_primitive_id(ldev, &layouts);
   case_depth_bounds(ldev, &layouts);
   case_input_attachment_static_target();
   case_depth_bounds_descriptors(ldev, &layouts);
   case_cache_pairing(ldev, &layouts);
   case_vary16_pairing(ldev, &layouts);

   CHECK(pair_checked > 0u,
         "every linked vertex and pixel pair without other stages was checked "
         "for the shader cache pairing");
   printf("  info shader cache pairing: %u linked pair(s) checked, all "
          "compatible when no FAIL line above\n",
          pair_checked);

   panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
   CHECK(layouts_built(&layouts) == false, "destroy clears the layout handles");

out:
   d3d12_fake_rt_test_device_release();
   panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
   panvk_d3d12_internal_logical_device_destroy(ldev);
   panvk_d3d12_internal_physical_device_destroy(phys);
   panvk_d3d12_internal_instance_destroy(instance);

   CHECK(fk.allocs > 0, "compiling uploaded allocations through the transport");
   CHECK(fk.allocs == fk.alloc_frees,
         "transport allocation count equals free count after teardown");
   printf("  info transport allocations: %d created, %d destroyed\n",
          fk.allocs, fk.alloc_frees);

   printf("RESULT %s\n", failures == 0 ? "PASS" : "FAIL");
   return failures == 0 ? 0 : 1;
}
