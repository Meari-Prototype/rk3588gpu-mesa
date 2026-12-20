/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DXIL 译成 SPIR-V 的单测（meson test，套件 d3d12，名称 D12-DXIL-NIR）。
 *
 * 被测函数：d3d12_shader_dxil_translate。程序头经 d3d12_dxil_program_read。
 * 用例：
 *   1. cs_empty（888 字节）配开发板实测的哈希（从 0x29 到 0xf0）与空根签名
 *      （1.2 版、0 个参数、0 个静态采样器、Flags=0、NodeMask=1）。
 *      入口为 main，工作组 1×1×1。cs_entry_cs（884 字节，DXIL 入口函数名 cs）
 *      在同一根签名下译出：翻译报告的入口名是 DXIL 一侧的 cs，SPIR-V 模块里
 *      计算阶段的 OpEntryPoint 名字是 main，工作组 1×1×1。
 *   2. cs_empty。入口为 main，工作组 1×1×1。根签名为空与空根签名各译一次，
 *      两份 SPIR-V 逐字相同。
 *   3. 带资源的程序在根签名覆盖它的资源时译成功：根 UAV、根 CBV、根常量、
 *      表里的结构化 SRV、原始 UAV、类型化 UAV 与 space1 的无界数组各一份。
 *      同一程序（cs_root_uav_raw）配空根签名时失败，原因写出种类、空间与
 *      寄存器。
 *   4. 四个重映射回调各按根签名映射一次：SRV、UAV、CBV 与表内采样器接受并填好
 *      翻译库的绑定；没有覆盖的采样器拒绝。同一四元组再调用一次，拒绝行不重复。
 *   5. 位码在魔数之后被改写时，失败行的阶段是 parse。
 *   6. RK_D3D12_DUMP_SHADERS 恰为 1 时写出 .dxil 与 .spv；为 0、11、true、
 *      "1 " 或未设置时不写文件。
 *   7. 两个线程各把 cs_root_uav_raw 翻译 50 次（根 UAV u0），全部成功，
 *      SPIR-V 逐字相同。
 *   8. 资源个数：计算语料各译一次，翻译结果里按类别累计的个数与语料表一致（SRV
 *      取结构化与普通 SRV 之和，UAV 取原始、结构化与类型化三者之和，CBV 取常量
 *      缓冲，另核对采样器与带计数器的 UAV）；五份带资源的图形语料按各自的阶段
 *      同样核对；同一份程序配空根签名时翻译拒绝，原因写出类别、种类、空间与
 *      寄存器，个数为 0。
 *   9. 图形两阶段：dxc 编出的同形顶点着色器（vs_6_0、没有输入、一个
 *      SV_Position 输出）与只输出常量颜色的像素着色器各译一次。核对阶段、
 *      SPIR-V、入口名与 unsupported=0；顶点输出是 Vulkan 的 Position 内建
 *      变量，像素输出在位置号 0。没有变体键时同样成功。
 *  10. 点图元与三角形图元两个变体键：翻译选项与拓扑无关，两份 SPIR-V 逐字
 *      相同；键按点拓扑与表项区分。表项的位置号参与比较。
 *  11. 图形阶段接上资源：带 CBV、SRV、UAV 与采样器的四份像素着色器在根签名
 *      覆盖它们的资源时译成功（原拒绝用例改期望，采样器那一份同时用视图表与
 *      采样器表），读 CBV 的顶点着色器同样成功；根参数可见性不符时拒绝，原因
 *      写出阶段与命中参数的可见性，unsupported 保持为假（管线状态回
 *      E_INVALIDARG，与计算路径相同）。
 *  12. 像素系统值（D12-GSH-PSSV）：放行的系统值各一份像素着色器译成功，SPIR-V
 *      里有翻译库发的内建变量、执行模式与能力（深度三向、SV_Coverage 输入与
 *      输出、SV_SampleIndex、SV_StencilRef、[earlydepthstencil] 的
 *      EarlyFragmentTests、discard 的 OpDemoteToHelperInvocation）；像素输入的
 *      系统值检查按 DDI 签名条目判定：23、24、25 三项无条件拒绝，原因写出条目、
 *      取值与名字；4、5 按翻译库要声明的 SPIR-V 能力与内部设备的四项字段判定
 *      （任何方向要 geometryShader 或 multiViewport，非几何段的输出另要
 *      shaderOutputLayer 或 shaderOutputViewportIndex，能力为空时拒绝）；0、
 *      表外取值、裁剪与剔除距离与开发板实测的两项放行；读
 *      SV_RenderTargetArrayIndex 与 SV_ViewportArrayIndex 的两份语料仍然译出。
 *      计算着色器的程序交给图形入口时按阶段种类拒绝。
 *  13. 双源与非双源两个变体：双源时 SV_Target0 与 SV_Target1 都在位置号 0
 *      （Index 0 与 1），非双源时位置号 0 与 1、没有 Index 装饰；变体键只差
 *      双源或采样数时不是同一个键。
 *  14. 着色器模型 6.x 的翻译选项：假后端的缺省能力下翻译 sm6_fp16 时加原生 16 位
 *      与反规格化保留两个选项，把 shaderFloat16 或 shaderDenormPreserveFloat32
 *      置假则不加；sm6_dot4add 在 shaderIntegerDotProduct 为真时加 8 位点积一项，
 *      为假时不加；没有能力结构时三项都不加。四种情况都译得出。
 *  15. 计算着色器的波大小：sm6_wavesize16 译出（工作组 16×1×1），
 *      sm6_wavesize32 被拒（原因写出要求的 32 与 GPU 的固定值 16，日志一行），
 *      同一份程序译两次只写一行。
 *  16. 几何阶段：三份 gs_6_0 语料各译成功，SPIR-V 的执行模型是 Geometry，
 *      OutputVertices 是各自的 maxvertexcount（3、4、3）；写
 *      SV_ViewportArrayIndex 的那份输出是 ViewportIndex 内建变量（外壳与域归
 *      第 18 条，网格与放大归第 23 条）。
 *  17. 视口号与层号译出的能力：几何段输出的视口号含 MultiViewport、不含
 *      ShaderViewportIndexLayerEXT；顶点段写视口号含 ShaderViewportIndexLayerEXT
 *      与 MultiViewport、写层号含 ShaderViewportIndexLayerEXT 与 Geometry；像素
 *      输入读视口号含 MultiViewport、读层号含 Geometry。
 *  18. 外壳与域阶段（D12-GTS-TESS）：hs_6_0 与 ds_6_0 语料逐份经带 patch 的
 *      图形入口译成功（外壳取出补丁位置偏移，域段交入同一偏移），SPIR-V 的
 *      执行模型是 TessellationControl 与 TessellationEvaluation，规则头
 *      d3d12_tess_info_from_spirv 读出的细分信息与各份 HLSL 属性相符
 *      （gfx_hs_patch_consts 取出的偏移等于它的控制点输出签名"寄存器 + 1"
 *      的最大值，2 的幂那一份的划分读成整数）；域段不交偏移被拒绝并写一行
 *      原因（同一份第二次只计数）；域段输出视口号在
 *      shader_output_viewport_index 为假时被系统值检查拒绝并写原因。
 *  19. 动态资源：sm66_heap_* 四份语料在带两个直接索引标志的根签名下译出，
 *      资源变量只落在第 0、1、2 套，按类别计的资源个数与语料一致；换成不带
 *      标志的根签名时拒绝，日志写 remap failed，原因写出要求的标志名与 Flags。
 *  20. 着色器模型 6.9：sm69_isspecial_f16 译出的 OpIsNan 与 OpIsInf 操作数是
 *      16 位浮点（能力 Float16），sm69_vec4_native 是普通的四分量向量，
 *      sm69_long_vector8 译出并声明能力 5425（LongVectorEXT）与
 *      SPV_EXT_long_vector。
 *  21. 偏移数组的绑定：DirectML 半精度加法的根签名形状（开发板实测：一张表、
 *      1 个范围、3 个描述符，加 b0 的 46 个根常量；范围类型 UAV、起点 u0 为
 *      推断）下，步长 2 字节的半精度结构化缓冲（cs_6_2）译成功，
 *      SPIR-V 读第 2 套 0 号的偏移数组；类型化缓冲、计数器、4 字节对齐的原始
 *      缓冲与堆里的两份语料各译一次并打印 SPIR-V 摘要。
 *  22. 波操作与四元组操作的全集（sm6_wave_ops32、sm6_wave_ops16、sm6_wave_ops64、
 *      sm6_quad_ops、sm6_quad_ops64）：五份都按内部设备的缺省能力译出，SPIR-V
 *      声明的 GroupNonUniform 各项能力与元素类型（Float16、Int16、Int64）逐份
 *      核对，指令含 GroupNonUniformIAdd、FAdd、All、Any、AllEqual、Ballot、
 *      Broadcast、Shuffle 与 QuadBroadcast、QuadSwap；每份的 OpCapability 与
 *      OpExtension 按名字打印一行（wave caps）。
 *  23. 网格与放大阶段：六份语料（ms_tri、ms_prim、as_basic、ms_payload、
 *      ps_mesh_color、ps_mesh_prim，dxc 按 ms_6_5、as_6_5、ps_6_5 编出）经图形
 *      入口各译成功；种类 13 的语料译出 MeshEXT 执行模型、种类 14 的译出
 *      TaskEXT（两套阶段编号方向相反，两个方向各断言一次），两种都声明能力
 *      MeshShadingEXT；ms_prim 的 SV_CullPrimitive 是 CullPrimitiveEXT 内建变量，
 *      每图元输出带 PerPrimitiveEXT 修饰，ms_tri 不带。
 *  24. 光线追踪库按导出翻译（d3d12_shader_dxil_translate_export）：探针库 rtp_lib
 *      （lib_6_3，十个导出，取自 d3d12probe_rtp_dxil.h 里容器的 DXIL 部分）逐份译
 *      一次，阶段、执行模型（RayGenerationKHR 到 CallableKHR）、入口名与
 *      ShaderRecordBufferKHR 的变量逐个核对，着色器索引大小的对数与不透明度微图
 *      一项（选项号 53，管线配置带不带 0x400 两种都加）按选项编号核对；
 *      读局部根签名的最近命中不带局部根签名时拒绝；只给未修饰名时也译得出；
 *      两个名字都不在库里、计算着色器的码流当库交入、码流为空与两个名字都为空
 *      各一例拒绝。
 *  25. 着色器模型 6.5 的库与 GeometryIndex()：lib_6_5 的 gi_chit（只有
 *      GeometryIndex() 一处几何号）经 d3d12_dxil_program_read 收下（种类 6、程序头
 *      0x00060065），按导出译出的 SPIR-V 有 BuiltIn RayGeometryIndexKHR 的修饰；
 *      修饰名与未修饰名各译一次。
 *
 * 语料里没有采样器之外的资源形态；采样器回调与另外三个走同一条映射路径，由
 * 第 4 项直接调用。
 * 日志走输出钩子，不写真实日志文件。落盘目录是单测临时目录。
 * 文档：D12-DXIL-NIR、D12-DXIL-LOWER
 */

#include "d3d12_shader_dxil.h"

#include "compiler/spirv/spirv_info.h"

#include "d3d12_dxil_corpus.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_shader.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 开发板实测的 ShaderCodeHash。 */
static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

static const unsigned char other_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
   0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe,
   0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
};

static const char board_hash_hex[] = "29a4312707fb6d52260225ae95006af0";

#define SINK_BYTES (128 * 1024)

static char sink_buf[SINK_BYTES];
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
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

#define PRIV_BYTES 8192
#define GUARD_BYTES 64
#define GUARD_BYTE 0xA5

static union {
   unsigned char bytes[PRIV_BYTES + GUARD_BYTES];
   void *p;
   long long ll;
   double d;
} priv;

static void
priv_reset(void)
{
   memset(priv.bytes, GUARD_BYTE, sizeof(priv.bytes));
}

static D3D12DDI_HROOTSIGNATURE
make_root_signature(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = priv.bytes;
   return h;
}

/* 根签名带静态采样器时建立要用设备编码并经后端表建集合：用假运行时的设备
 * （d3d12_fake_rt_test_device，装好的假后端表），可写映射在 main 里打开。 */
static D3D12DDI_HDEVICE
make_device(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = d3d12_fake_rt_test_device();
   return h;
}

static const struct d3d12_root_signature *
priv_rs(void)
{
   return (const struct d3d12_root_signature *)priv.bytes;
}

static void
destroy_root_signature(void)
{
   d3d12_root_signature_destroy(make_device(), make_root_signature());
}

static const struct d3d12_root_signature *
create_rs(const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 *args)
{
   SIZE_T n;

   priv_reset();
   n = d3d12_root_signature_calc_private_size(make_device(), args);
   if (n == 0 || n > PRIV_BYTES)
      return NULL;
   if (d3d12_root_signature_create(make_device(), args, make_root_signature()) !=
       S_OK)
      return NULL;
   return priv_rs();
}

static void
board_empty_args(D3D12DDI_ROOT_SIGNATURE_0100 *rs,
                 D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 *args)
{
   memset(rs, 0, sizeof(*rs));
   memset(args, 0, sizeof(*args));
   rs->Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   args->Version = D3D12_RSIG_VERSION_1_2;
   args->pRootSignature_1_2 = rs;
   args->NodeMask = 1;
}

/* 建一个 1.2 版的根签名：参数与静态采样器由调用方给，NodeMask 取 1、Flags 取
 * NONE。参数与范围的内存在调用方栈上，创建时复制进私有内存。 */
static const struct d3d12_root_signature *
create_rs_full(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count,
               const D3D12DDI_STATIC_SAMPLER_0100 *static_samplers,
               UINT static_count)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = count;
   rs.pRootParameters = params;
   rs.NumStaticSamplers = static_count;
   rs.pStaticSamplers = static_samplers;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_NONE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   return create_rs(&args);
}

static const struct d3d12_root_signature *
create_rs_from_params(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count)
{
   return create_rs_full(params, count, NULL, 0);
}

/* 光线追踪的导出要同时交出全局与局部两个根签名，而 create_rs 用的是同一个 priv
 * 缓冲。局部根签名因此另用一块私有内存，建立与销毁各一个入口。 */
static union {
   unsigned char bytes[PRIV_BYTES + GUARD_BYTES];
   void *p;
   long long ll;
   double d;
} priv_local;

static D3D12DDI_HROOTSIGNATURE
make_root_signature_local(void)
{
   D3D12DDI_HROOTSIGNATURE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = priv_local.bytes;
   return h;
}

/* 建一个局部根签名：参数由调用方给，Flags 取 LOCAL_ROOT_SIGNATURE（与运行时交下
 * 的局部根签名同形），NodeMask 取 1。 */
static const struct d3d12_root_signature *
create_local_rs(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   SIZE_T n;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = count;
   rs.pRootParameters = params;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   memset(priv_local.bytes, GUARD_BYTE, sizeof(priv_local.bytes));
   n = d3d12_root_signature_calc_private_size(make_device(), &args);
   if (n == 0 || n > PRIV_BYTES)
      return NULL;
   if (d3d12_root_signature_create(make_device(), &args,
                                   make_root_signature_local()) != S_OK)
      return NULL;
   return (const struct d3d12_root_signature *)priv_local.bytes;
}

static void
destroy_local_rs(void)
{
   d3d12_root_signature_destroy(make_device(), make_root_signature_local());
}

/* 一个根描述符参数（CBV、SRV 或 UAV），空间与寄存器由调用方给。 */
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

/* 一个描述符范围，表内起点取 APPEND（紧随前一个范围）。 */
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

static unsigned
spirv_magic(const void *spirv)
{
   unsigned magic;

   memcpy(&magic, spirv, sizeof(magic));
   return magic;
}

static int
translate_entry(const struct d3d12_dxil_corpus_entry *e,
                const unsigned char *hash,
                const struct d3d12_root_signature *rs,
                struct d3d12_dxil_program *prog,
                struct d3d12_shader_dxil_output *out)
{
   const char *reason;

   reason = d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                    hash, prog);
   if (reason != NULL) {
      fprintf(stderr, "FAIL read %s: %s\n", e->name, reason);
      fails++;
      return 0;
   }
   reason = d3d12_shader_dxil_translate(prog, rs, out);
   if (reason != NULL || out->reason[0] != '\0' || out->spirv == NULL ||
       out->entry_point == NULL) {
      fprintf(stderr, "FAIL translate %s: %s\n", e->name,
              reason != NULL ? reason : "(null)");
      if (sink_len > 0)
         fprintf(stderr, "%s", sink_buf);
      fails++;
      d3d12_shader_dxil_output_free(out);
      return 0;
   }
   return 1;
}

static void
expect_success(const char *title, const struct d3d12_dxil_corpus_entry *e,
               const unsigned char *hash,
               const struct d3d12_root_signature *rs, const char *entry,
               struct d3d12_shader_dxil_output *keep)
{
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;

   memset(&out, 0, sizeof(out));
   if (!translate_entry(e, hash, rs, &prog, &out))
      return;
   CHECK(out.spirv_size >= 20 && (out.spirv_size % 4) == 0);
   CHECK(spirv_magic(out.spirv) == 0x07230203u);
   CHECK(strcmp(out.entry_point, entry) == 0);
   CHECK(out.workgroup_x == e->workgroup_x);
   CHECK(out.workgroup_y == e->workgroup_y);
   CHECK(out.workgroup_z == e->workgroup_z);
   printf("%s: entry=%s workgroup=%ux%ux%u spirv=%u\n", title, out.entry_point,
          out.workgroup_x, out.workgroup_y, out.workgroup_z,
          (unsigned)out.spirv_size);
   if (keep != NULL) {
      *keep = out;
      return;
   }
   d3d12_shader_dxil_output_free(&out);
}

static void
expect_reject(const char *title, const struct d3d12_dxil_corpus_entry *e,
              const struct d3d12_root_signature *rs, const char *part,
              const char *part2)
{
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   reason = d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                    other_hash, &prog);
   CHECK(reason == NULL);
   if (reason != NULL)
      return;
   reason = d3d12_shader_dxil_translate(&prog, rs, &out);
   if (reason == NULL || out.spirv != NULL || out.entry_point != NULL ||
       strstr(reason, part) == NULL ||
       (part2 != NULL && strstr(reason, part2) == NULL) ||
       !sink_contains("convert failed") || !sink_contains(part) ||
       !sink_contains("1032547698badcfe0123456789abcdef")) {
      fprintf(stderr, "FAIL reject %s: reason '%s'\n%s", title,
              reason != NULL ? reason : "(null)", sink_buf);
      fails++;
   }
   CHECK(sink_contains("class="));
   CHECK(sink_contains("kind="));
   CHECK(sink_contains("space="));
   CHECK(sink_contains("register="));
   d3d12_shader_dxil_output_free(&out);
   printf("%s: rejected, %s\n", title, part);
}

static void
case_callbacks(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   const struct d3d12_root_signature *root;
   struct d3d12_dxil_binding_output out;
   int accepted;

   /* 表里的一项结构化 SRV：落到第 0 套 0 号绑定的堆，堆内偏移是表内起点。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
   table_param(&params[0], ranges, 1);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   accepted = d3d12_shader_dxil_remap_for_test(0, 12, 0, 0, 1, 16, 0, root,
                                               &out);
   CHECK(accepted == 1);
   CHECK(out.srv.buffer_binding.bindless.use_heap == DXIL_SPV_TRUE);
   CHECK(out.srv.buffer_binding.set == 0 && out.srv.buffer_binding.binding == 0);
   CHECK(out.srv.buffer_binding.descriptor_type ==
         DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
   CHECK(out.srv.buffer_binding.bindless.heap_root_offset == 0);
   printf("callbacks: table SRV accepted, heap offset 0\n");
   destroy_root_signature();

   /* 根 UAV：落到缓冲设备地址，序号是第几个根描述符。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   accepted = d3d12_shader_dxil_remap_for_test(1, 11, 0, 0, 1, 4, 0, root,
                                               &out);
   CHECK(accepted == 1);
   CHECK(out.uav.buffer_binding.descriptor_type ==
         DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_BUFFER_DEVICE_ADDRESS);
   CHECK(out.uav.buffer_binding.root_constant_index == 0);
   CHECK(out.has_counter == 0);
   printf("callbacks: root UAV accepted as buffer device address 0\n");
   destroy_root_signature();

   /* 表里的类型化 UAV 与带计数器的结构化 UAV：描述符类型与计数器标志。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   table_param(&params[0], ranges, 1);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   accepted = d3d12_shader_dxil_remap_for_test(1, 10, 0, 0, 1, 4, 0, root,
                                               &out);
   CHECK(accepted == 1);
   CHECK(out.uav.buffer_binding.descriptor_type ==
         DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER);
   accepted = d3d12_shader_dxil_remap_for_test(1, 12, 0, 0, 1, 16, 1, root,
                                               &out);
   CHECK(accepted == 1);
   CHECK(out.has_counter == 1);
   CHECK(out.uav.buffer_binding.descriptor_type ==
         DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO);
   printf("callbacks: typed and counted table UAVs accepted\n");
   destroy_root_signature();

   /* 根常量与根 CBV：CBV 落到推常量或缓冲设备地址。根 UAV 排在前面，根常量
    * 段在它之后；翻译库给出的字序号已扣除根描述符段，因此第一个字是 0。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   root_constants_param(&params[1], 0, 0, 4);
   sink_reset();
   root = create_rs_from_params(params, 2);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   accepted = d3d12_shader_dxil_remap_for_test(2, 13, 0, 0, 1, 16, 0, root,
                                               &out);
   CHECK(accepted == 1);
   CHECK(out.cbv.push_constant == DXIL_SPV_TRUE);
   CHECK(out.cbv.vulkan.push_constant.offset_in_words == 0);
   printf("callbacks: root constants accepted at word 0\n");
   destroy_root_signature();

   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   accepted = d3d12_shader_dxil_remap_for_test(2, 13, 0, 0, 1, 16, 0, root,
                                               &out);
   CHECK(accepted == 1);
   CHECK(out.cbv.push_constant == DXIL_SPV_FALSE);
   CHECK(out.cbv.vulkan.uniform_binding.descriptor_type ==
         DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_BUFFER_DEVICE_ADDRESS);
   CHECK(out.cbv.vulkan.uniform_binding.root_constant_index == 0);
   printf("callbacks: root CBV accepted as buffer device address 0\n");

   /* 没有覆盖的采样器拒绝（没有根参数覆盖），日志写出种类、空间与寄存器；
    * 同一四元组只写一行。 */
   sink_reset();
   CHECK(d3d12_shader_dxil_remap_for_test(3, 14, 1, 2, 1, 0, 0, root, NULL) ==
         0);
   CHECK(sink_contains("class=SAMPLER, kind=14 (SAMPLER), space=1, register=2"));
   CHECK(sink_contains("no root parameter covers it"));
   CHECK(d3d12_shader_dxil_remap_for_test(3, 14, 1, 2, 1, 0, 0, root, NULL) ==
         0);
   CHECK(sink_count("class=SAMPLER, kind=14 (SAMPLER), space=1, register=2") ==
         1);
   sink_reset();
   /* 纹理在只有根 CBV 的根签名上没有根参数覆盖：映射函数不再按纹理拒绝。 */
   CHECK(d3d12_shader_dxil_remap_for_test(1, 2, 0, 0, 1, 0, 0, root, NULL) == 0);
   CHECK(sink_contains("no root parameter covers it"));
   sink_reset();
   CHECK(d3d12_shader_dxil_remap_for_test(9, 0, 0, 0, 1, 0, 0, root, NULL) ==
         -1);
   CHECK(sink_contains("class_id=9"));
   destroy_root_signature();
   printf("callbacks: sampler and texture without coverage reject, unknown "
          "class returns -1\n");

   /* 表内采样器接受：映射到第 1 套 0 号绑定的堆，回调把绑定复制进
    * out_bindings。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 0, 4);
   table_param(&params[0], ranges, 1);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   accepted = d3d12_shader_dxil_remap_for_test(3, 14, 0, 2, 1, 0, 0, root,
                                               &out);
   CHECK(accepted == 1);
   CHECK(out.sampler.set == D3D12_BIND_SET_SAMPLER);
   CHECK(out.sampler.binding == 0);
   CHECK(out.sampler.bindless.use_heap == DXIL_SPV_TRUE);
   CHECK(out.sampler.bindless.heap_root_offset == 2);
   destroy_root_signature();
   printf("callbacks: table sampler accepted at heap offset 2\n");
}

/* 定义在后面（SPIR-V 指令流的核对一组）。 */
static int spirv_entry_point_is(const void *spirv, size_t size, unsigned model,
                                const char *name);

/* SPIR-V 的执行模型 GLCompute（src/compiler/spirv/spirv.h 的
 * SpvExecutionModelGLCompute）。 */
#define SPIRV_EXEC_MODEL_GL_COMPUTE 5u

static void
case_success(void)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   const struct d3d12_root_signature *root;
   struct d3d12_shader_dxil_output with_rs;
   struct d3d12_shader_dxil_output no_rs;
   struct d3d12_shader_dxil_output entry_cs;
   const struct d3d12_dxil_corpus_entry *empty =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   const struct d3d12_dxil_corpus_entry *cs_entry_cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ENTRY_CS];

   board_empty_args(&rs, &args);
   sink_reset();
   root = create_rs(&args);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   expect_success("cs_empty-board-rs", empty, board_hash, root, "main", NULL);
   CHECK(empty->size == 888);
   /* DXIL 一侧的入口名是 cs：翻译把它原样报告出来，SPIR-V 模块里的入口点仍是
    * 翻译库写的 main（编译入口按后者查找）。 */
   sink_reset();
   memset(&entry_cs, 0, sizeof(entry_cs));
   expect_success("cs_entry_cs", cs_entry_cs, board_hash, root, "cs",
                  &entry_cs);
   CHECK(cs_entry_cs->size == 884);
   if (entry_cs.spirv != NULL) {
      CHECK(spirv_entry_point_is(entry_cs.spirv, entry_cs.spirv_size,
                                 SPIRV_EXEC_MODEL_GL_COMPUTE,
                                 D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT));
      CHECK(!spirv_entry_point_is(entry_cs.spirv, entry_cs.spirv_size,
                                  SPIRV_EXEC_MODEL_GL_COMPUTE, "cs"));
   }
   d3d12_shader_dxil_output_free(&entry_cs);
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);

   sink_reset();
   root = create_rs(&args);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   memset(&with_rs, 0, sizeof(with_rs));
   memset(&no_rs, 0, sizeof(no_rs));
   expect_success("cs_empty", empty, other_hash, root, "main", &with_rs);
   destroy_root_signature();
   sink_reset();
   expect_success("cs_empty-null-rs", empty, other_hash, NULL, "main", &no_rs);
   if (with_rs.spirv != NULL && no_rs.spirv != NULL) {
      CHECK(with_rs.spirv_size == no_rs.spirv_size);
      CHECK(memcmp(with_rs.spirv, no_rs.spirv, with_rs.spirv_size) == 0);
   }
   d3d12_shader_dxil_output_free(&with_rs);
   d3d12_shader_dxil_output_free(&no_rs);
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* SPIR-V 的指令流里有没有一条 OpDecorate 把 value 标成 decoration。
 * 用得着三种：BuiltIn（11）、Location（30）与 Index（32）。 */
#define SPIRV_OP_DECORATE 71u
#define SPIRV_DECORATION_BUILTIN 11u
#define SPIRV_DECORATION_LOCATION 30u
#define SPIRV_DECORATION_INDEX 32u
#define SPIRV_BUILTIN_POSITION 0u
#define SPIRV_BUILTIN_SAMPLE_ID 18u
#define SPIRV_BUILTIN_SAMPLE_MASK 20u
#define SPIRV_BUILTIN_FRAG_DEPTH 22u
#define SPIRV_BUILTIN_FRAG_STENCIL_REF 5014u
/* 重心坐标（VK_KHR_fragment_shader_barycentric）：能力 FragmentBarycentricKHR、
 * 装饰 PerVertexKHR 与内建 BaryCoordKHR、BaryCoordNoPerspKHR（数值取
 * src/compiler/spirv/spirv.h 的 SpvCapability、SpvDecoration 与 SpvBuiltIn）。 */
#define SPIRV_CAP_FRAGMENT_BARYCENTRIC 5284u
#define SPIRV_DECORATION_PER_VERTEX_KHR 5285u
#define SPIRV_BUILTIN_BARY_COORD 5286u
#define SPIRV_BUILTIN_BARY_COORD_NOPERSP 5287u
/* 光线追踪的几何号（SPV_KHR_ray_tracing）：BuiltIn RayGeometryIndexKHR 5352，
 * 着色器模型 6.5 的 GeometryIndex() 译成它（数值取 src/compiler/spirv/spirv.h 的
 * SpvBuiltInRayGeometryIndexKHR）。 */
#define SPIRV_BUILTIN_RAY_GEOMETRY_INDEX 5352u

/* OpExecutionMode（16）与 OpCapability（17）的核对：执行模式 EarlyFragmentTests
 * （9）、DepthReplacing（12）、DepthGreater（14）、DepthLess（15）；能力
 * SampleRateShading（35）与 StencilExportEXT（5013）。OpDemoteToHelperInvocation
 * 的操作码 5380 按指令扫描（数值取
 * subprojects/dxil-spirv/third_party/spirv-Headers 的 spirv.hpp）。 */
#define SPIRV_OP_EXECUTION_MODE 16u
#define SPIRV_OP_CAPABILITY 17u
#define SPIRV_OP_TYPE_FLOAT 22u
#define SPIRV_OP_TYPE_VECTOR 23u
#define SPIRV_OP_LOAD 61u
#define SPIRV_OP_IS_NAN 156u
#define SPIRV_OP_IS_INF 157u
#define SPIRV_CAP_FLOAT16 9u
#define SPIRV_CAP_LONG_VECTOR 5425u
#define SPIRV_OP_DEMOTE_TO_HELPER 5380u
#define SPIRV_EXEC_EARLY_FRAGMENT_TESTS 9u
#define SPIRV_EXEC_DEPTH_REPLACING 12u
#define SPIRV_EXEC_DEPTH_GREATER 14u
#define SPIRV_EXEC_DEPTH_LESS 15u
#define SPIRV_CAP_SAMPLE_RATE_SHADING 35u
#define SPIRV_CAP_STENCIL_EXPORT 5013u
/* OpTypePointer（32）与 OpVariable（59）的存储类一项；光线追踪的局部根参数落在
 * ShaderRecordBufferKHR（5343）上（数值取 spirv.core.grammar.json，与
 * ShaderRecordBufferNV 同值）。执行模型取 RayGenerationKHR 到 CallableKHR
 * （5313～5318）。翻译选项 SBT_DESCRIPTOR_SIZE_LOG2 的编号取翻译库的
 * dxil_spv_option（8）。 */
#define SPIRV_OP_TYPE_POINTER 32u
#define SPIRV_OP_VARIABLE 59u
#define SPIRV_STORAGE_SHADER_RECORD_BUFFER 5343u
#define SPIRV_EXEC_RAY_GENERATION_KHR 5313u
#define SPIRV_EXEC_INTERSECTION_KHR 5314u
#define SPIRV_EXEC_ANY_HIT_KHR 5315u
#define SPIRV_EXEC_CLOSEST_HIT_KHR 5316u
#define SPIRV_EXEC_MISS_KHR 5317u
#define SPIRV_EXEC_CALLABLE_KHR 5318u
#define DXIL_SPV_OPTION_SBT_DESCRIPTOR_SIZE_LOG2_FOR_TEST 8u

static int
spirv_has_decoration(const void *spirv, size_t size, unsigned decoration,
                     unsigned value)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_DECORATE && wc >= 4 &&
          words[i + 2] == decoration && words[i + 3] == value)
         return 1;
      i += wc;
   }
   return 0;
}

/* 指令流里有没有一条 OpDecorate 只带装饰、带第二操作数的装饰不管 value：PerVertexKHR
 * （5285）没有第二操作数。 */
static int
spirv_has_decoration_only(const void *spirv, size_t size, unsigned decoration)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_DECORATE && wc == 3 && words[i + 2] == decoration)
         return 1;
      i += wc;
   }
   return 0;
}

/* 指令流里有没有一条 OpExecutionMode 声明 mode。字布局是操作码、字数、
 * 入口、模式。 */
static int
spirv_has_execution_mode(const void *spirv, size_t size, unsigned mode)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_EXECUTION_MODE && wc >= 3 &&
          words[i + 2] == mode)
         return 1;
      i += wc;
   }
   return 0;
}

/* 指令流里有没有一条 OpCapability 声明 capability。 */
static int
spirv_has_capability(const void *spirv, size_t size, unsigned capability)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_CAPABILITY && wc >= 2 &&
          words[i + 1] == capability)
         return 1;
      i += wc;
   }
   return 0;
}

/* 指令流里有没有一条操作码是 opcode 的指令（不核对操作数）。 */
static int
spirv_has_opcode(const void *spirv, size_t size, unsigned opcode)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (op == opcode)
         return 1;
      i += wc;
   }
   return 0;
}

/* 码流里有没有一段字节（OpExtension 的扩展名字符串）。 */
static int
spirv_has_string(const void *spirv, size_t size, const char *text)
{
   const unsigned char *bytes = spirv;
   size_t n = strlen(text);
   size_t i;

   if (size < n)
      return 0;
   for (i = 0; i + n <= size; i++) {
      if (memcmp(bytes + i, text, n) == 0)
         return 1;
   }
   return 0;
}

/* 码流里有没有一条 OpTypeVector 的分量数是 count。字布局是结果 id、分量类型、
 * 分量数。 */
static int
spirv_has_vector_type(const void *spirv, size_t size, unsigned count)
{
   const unsigned *words = spirv;
   size_t words_n = size / 4;
   size_t i = 5;

   while (i < words_n) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > words_n)
         break;
      if (opcode == SPIRV_OP_TYPE_VECTOR && wc >= 4 && words[i + 3] == count)
         return 1;
      i += wc;
   }
   return 0;
}

/* 第一条 opcode 指令的第三个操作数指向的值是哪种宽度的浮点：该值由一条 OpLoad
 * 定义时取它的结果类型，类型是 OpTypeFloat 时返回位宽，其余返回 0。 */
static unsigned
spirv_operand_float_width(const void *spirv, size_t size, unsigned opcode)
{
   const unsigned *words = spirv;
   size_t words_n = size / 4;
   size_t i = 5;
   unsigned operand = 0;
   unsigned type_id = 0;

   while (i < words_n) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > words_n)
         break;
      if (op == opcode && wc >= 4) {
         operand = words[i + 3];
         break;
      }
      i += wc;
   }
   if (operand == 0)
      return 0;

   i = 5;
   while (i < words_n) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > words_n)
         break;
      if (op == SPIRV_OP_LOAD && wc >= 3 && words[i + 2] == operand) {
         type_id = words[i + 1];
         break;
      }
      i += wc;
   }
   if (type_id == 0)
      return 0;

   i = 5;
   while (i < words_n) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > words_n)
         break;
      if (op == SPIRV_OP_TYPE_FLOAT && wc >= 3 && words[i + 1] == type_id)
         return words[i + 2];
      i += wc;
   }
   return 0;
}

/* OpEntryPoint（15）的执行模型：字布局是操作码、字数、执行模型、入口 id 与
 * 名字。几何阶段是 3。 */
#define SPIRV_OP_ENTRY_POINT 15u
#define SPIRV_EXECUTION_MODEL_GEOMETRY 3u
#define SPIRV_EXEC_OUTPUT_VERTICES 26u
#define SPIRV_BUILTIN_VIEWPORT_INDEX 10u
#define SPIRV_CAP_GEOMETRY 2u
#define SPIRV_CAP_MULTI_VIEWPORT 57u
#define SPIRV_CAP_SHADER_VIEWPORT_INDEX_LAYER 5254u

/* 波操作与四元组操作：能力的数值取 src/compiler/spirv/spirv.h 的 SpvCapability，
 * 指令的数值取同文件的 SpvOp。OpExtension（10）的字符串由 spirv_extension_list
 * 解出来。 */
#define SPIRV_OP_EXTENSION 10u
#define SPIRV_CAP_INT64 11u
#define SPIRV_CAP_INT16 22u
#define SPIRV_CAP_GROUP_NON_UNIFORM 61u
#define SPIRV_CAP_GROUP_NON_UNIFORM_VOTE 62u
#define SPIRV_CAP_GROUP_NON_UNIFORM_ARITHMETIC 63u
#define SPIRV_CAP_GROUP_NON_UNIFORM_BALLOT 64u
#define SPIRV_CAP_GROUP_NON_UNIFORM_SHUFFLE 65u
#define SPIRV_CAP_GROUP_NON_UNIFORM_QUAD 68u
#define SPIRV_OP_GROUP_NON_UNIFORM_ALL 334u
#define SPIRV_OP_GROUP_NON_UNIFORM_ANY 335u
#define SPIRV_OP_GROUP_NON_UNIFORM_ALL_EQUAL 336u
#define SPIRV_OP_GROUP_NON_UNIFORM_BROADCAST 337u
#define SPIRV_OP_GROUP_NON_UNIFORM_BALLOT 339u
#define SPIRV_OP_GROUP_NON_UNIFORM_SHUFFLE 345u
#define SPIRV_OP_GROUP_NON_UNIFORM_IADD 349u
#define SPIRV_OP_GROUP_NON_UNIFORM_FADD 350u
#define SPIRV_OP_GROUP_NON_UNIFORM_QUAD_BROADCAST 365u
#define SPIRV_OP_GROUP_NON_UNIFORM_QUAD_SWAP 366u

/* 码流开头声明的 OpExtension 写成清单：字布局是操作码、字数与一个字符串
 * （小端打包的 UTF-8，末尾一个 0）。没有扩展时清单为空串。 */
static void
spirv_extension_list(const void *spirv, size_t size, char *text,
                     size_t text_size)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   text[0] = '\0';
   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_EXTENSION && wc >= 2) {
         char name[64];
         size_t n = 0;
         unsigned w;
         size_t used;

         for (w = i + 1; w < i + wc && n + 4 < sizeof(name); w++) {
            unsigned b;
            int end = 0;
            for (b = 0; b < 4; b++) {
               unsigned char c = (words[w] >> (8 * b)) & 0xffu;
               if (c == 0) {
                  end = 1;
                  break;
               }
               name[n++] = (char)c;
            }
            if (end)
               break;
         }
         name[n] = '\0';
         used = strlen(text);
         if (used < text_size - 1)
            snprintf(text + used, text_size - used, "%s%s",
                     used > 0 ? " " : "", name);
      }
      i += wc;
   }
}

static int
spirv_has_execution_model(const void *spirv, size_t size, unsigned model)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_ENTRY_POINT && wc >= 3 && words[i + 1] == model)
         return 1;
      i += wc;
   }
   return 0;
}

/* 码流里有没有一条指针类型或变量落在存储类 storage 上（OpTypePointer 与
 * OpVariable 的第 2、3 个字都是存储类）。光追的局部根参数用
 * ShaderRecordBufferKHR（5341）声明着色器记录缓冲的变量。 */
static int
spirv_has_storage_class(const void *spirv, size_t size, unsigned storage)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_TYPE_POINTER && wc >= 4 && words[i + 2] == storage)
         return 1;
      if (opcode == SPIRV_OP_VARIABLE && wc >= 4 && words[i + 3] == storage)
         return 1;
      i += wc;
   }
   return 0;
}

/* 入口点指令的核对：执行模型与名字都相同。OpEntryPoint 的名字是 LiteralString，
 * 按字节写在指令的双字里、末尾补 0 到双字边界，整串都算在指令的字数内。 */
static int
spirv_entry_point_is(const void *spirv, size_t size, unsigned model,
                     const char *name)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t n = strlen(name);
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_ENTRY_POINT && wc >= 3 && words[i + 1] == model) {
         const char *text = (const char *)&words[i + 3];
         size_t k;

         for (k = 0; k < n && text[k] == name[k]; k++) {
            if (i + 3 + k / 4 >= i + wc)
               return 0;
         }
         return k == n && text[n] == '\0';
      }
      i += wc;
   }
   return 0;
}

/* 指令流里有没有一条 OpExecutionMode 声明 mode、第一项立即数是 value
 * （OutputVertices 的立即数最多输出顶点数）。 */
static int
spirv_has_execution_mode_value(const void *spirv, size_t size, unsigned mode,
                               unsigned value)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_EXECUTION_MODE && wc >= 4 &&
          words[i + 2] == mode && words[i + 3] == value)
         return 1;
      i += wc;
   }
   return 0;
}

/* 码流开头声明的 OpCapability 按出现次序写成清单，名字取生成的
 * spirv_info 表（compiler/spirv/spirv_info.h，与 PanVK 能力检查用的是同一份），
 * 表里没有的取值写数值。清单只用于日志与回执。 */
static void
spirv_capability_list(const void *spirv, size_t size, char *text,
                      size_t text_size)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   text[0] = '\0';
   while (i < count) {
      unsigned opcode = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;
      const char *name;
      char number[16];
      size_t used;

      if (wc == 0 || i + wc > count)
         break;
      if (opcode == SPIRV_OP_CAPABILITY && wc >= 2) {
         name = spirv_capability_to_string((SpvCapability)words[i + 1]);
         /* 生成的表写的是枚举名（SpvCapabilityXxx），清单里只留名字部分。 */
         if (strncmp(name, "SpvCapability", 13) == 0)
            name += 13;
         if (strcmp(name, "unknown") == 0) {
            snprintf(number, sizeof(number), "%u", words[i + 1]);
            name = number;
         }
         used = strlen(text);
         if (used < text_size - 1)
            snprintf(text + used, text_size - used, "%s%s",
                     used > 0 ? " " : "", name);
      }
      i += wc;
   }
}

/* 读一条图形语料：入口种类取语料表记下的 kind（0 像素、1 顶点）。 */
static int
gfx_read(const struct d3d12_dxil_corpus_entry *e,
         struct d3d12_dxil_program *prog)
{
   const char *reason;

   reason = d3d12_dxil_program_read(e->code, e->size, e->kind, other_hash,
                                    prog);
   if (reason != NULL) {
      fprintf(stderr, "FAIL read %s: %s\n", e->name, reason);
      fails++;
      return 0;
   }
   return 1;
}

static int
gfx_translate(const struct d3d12_dxil_corpus_entry *e,
              const struct d3d12_gfx_shader_key *key,
              struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program prog;
   const char *reason;

   memset(out, 0, sizeof(*out));
   if (!gfx_read(e, &prog))
      return 0;
   /* 像素的两个输出选项与生产调用相同：从变体键取（键为空时两者都不设）。 */
   reason = d3d12_shader_dxil_translate_gfx(&prog, NULL,
                                            key != NULL &&
                                               key->dual_source_blending,
                                            key != NULL ? key->sample_count :
                                                          0u,
                                            out);
   if (reason != NULL || out->reason[0] != '\0' || out->spirv == NULL) {
      fprintf(stderr, "FAIL translate_gfx %s: %s\n", e->name,
              reason != NULL ? reason : "(null)");
      if (sink_len > 0)
         fprintf(stderr, "%s", sink_buf);
      fails++;
      d3d12_shader_dxil_output_free(out);
      return 0;
   }
   return 1;
}

/* 带上着色器能力译一次。重心坐标的语料按内部设备启用的 fragmentShaderBarycentric
 * 译成 BaryCoordKHR 等内建；gfx_translate 不带着色器能力（那一路不设这项翻译选项）。 */
static int
gfx_translate_caps(const struct d3d12_dxil_corpus_entry *e,
                   const struct d3d12_shader_caps *caps,
                   struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program prog;
   const char *reason;

   memset(out, 0, sizeof(*out));
   if (!gfx_read(e, &prog))
      return 0;
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, caps, false, 0u,
                                                 NULL, out);
   if (reason != NULL || out->reason[0] != '\0' || out->spirv == NULL) {
      fprintf(stderr, "FAIL translate_gfx_caps %s: %s\n", e->name,
              reason != NULL ? reason : "(null)");
      if (sink_len > 0)
         fprintf(stderr, "%s", sink_buf);
      fails++;
      d3d12_shader_dxil_output_free(out);
      return 0;
   }
   return 1;
}

/* 图形两阶段各译一次：开发板实测的同形顶点着色器（没有输入、一个
 * SV_Position 输出）与只输出常量颜色的像素着色器。核对阶段、SPIR-V 与入口名，
 * 以及 SV_Position 是 Vulkan 的内建变量、像素输出落在位置号 0（SV_Target0 的
 * 语义索引）。 */
static void
case_gfx_stages(void)
{
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT];
   struct d3d12_gfx_shader_key key;
   struct d3d12_shader_dxil_output out;

   d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_VERTEX, true);
   sink_reset();
   if (gfx_translate(vs, &key, &out)) {
      CHECK(out.stage == D3D12_DXIL_SHADER_VERTEX);
      CHECK(!out.unsupported);
      CHECK(out.spirv_size >= 20 && (out.spirv_size % 4) == 0);
      CHECK(spirv_magic(out.spirv) == 0x07230203u);
      CHECK(strcmp(out.entry_point, "main") == 0);
      CHECK(out.workgroup_x == 0 && out.workgroup_y == 0 &&
            out.workgroup_z == 0);
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_POSITION));
      printf("gfx vertex: stage=1 spirv=%u entry=%s, gl_Position builtin\n",
             (unsigned)out.spirv_size, out.entry_point);
   }
   d3d12_shader_dxil_output_free(&out);

   d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_PIXEL, false);
   sink_reset();
   if (gfx_translate(ps, &key, &out)) {
      CHECK(out.stage == D3D12_DXIL_SHADER_PIXEL);
      CHECK(!out.unsupported);
      CHECK(spirv_magic(out.spirv) == 0x07230203u);
      CHECK(strcmp(out.entry_point, "main") == 0);
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_LOCATION, 0));
      CHECK(!spirv_has_decoration(out.spirv, out.spirv_size,
                                  SPIRV_DECORATION_BUILTIN,
                                  SPIRV_BUILTIN_POSITION));
      printf("gfx pixel: stage=0 spirv=%u entry=%s, SV_Target0 at location 0\n",
             (unsigned)out.spirv_size, out.entry_point);
   }
   d3d12_shader_dxil_output_free(&out);

   /* 没有键时用缺省的寄存器位置号，两阶段都能译。 */
   sink_reset();
   if (gfx_translate(vs, NULL, &out))
      printf("gfx vertex: NULL key accepted\n");
   d3d12_shader_dxil_output_free(&out);
   sink_reset();
   if (gfx_translate(ps, NULL, &out))
      printf("gfx pixel: NULL key accepted\n");
   d3d12_shader_dxil_output_free(&out);
}

/* 点图元与三角形图元各一个变体键：翻译选项与拓扑无关，两份 SPIR-V 逐字相同；
 * 键本身按点拓扑区分，比较函数既不把两份当成同一项，也能认出一份相同的副本。 */
static void
case_gfx_point_key(void)
{
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   struct d3d12_gfx_shader_key point;
   struct d3d12_gfx_shader_key triangle;
   struct d3d12_gfx_shader_key copy;
   struct d3d12_shader_dxil_output point_out;
   struct d3d12_shader_dxil_output triangle_out;

   d3d12_gfx_shader_key_init(&point, D3D12_GFX_SHADER_VERTEX, true);
   d3d12_gfx_shader_key_init(&triangle, D3D12_GFX_SHADER_VERTEX, false);
   CHECK(!d3d12_gfx_shader_key_equal(&point, &triangle));
   copy = point;
   CHECK(d3d12_gfx_shader_key_equal(&point, &copy));
   copy.point_topology = false;
   CHECK(!d3d12_gfx_shader_key_equal(&point, &copy));
   CHECK(d3d12_gfx_shader_key_equal(&triangle, &copy));

   sink_reset();
   if (!gfx_translate(vs, &point, &point_out))
      return;
   sink_reset();
   if (!gfx_translate(vs, &triangle, &triangle_out)) {
      d3d12_shader_dxil_output_free(&point_out);
      return;
   }
   CHECK(point_out.spirv_size == triangle_out.spirv_size);
   CHECK(memcmp(point_out.spirv, triangle_out.spirv, point_out.spirv_size) ==
         0);
   printf("gfx key: point and triangle keys differ, SPIR-V identical (%u "
          "bytes)\n", (unsigned)point_out.spirv_size);
   d3d12_shader_dxil_output_free(&point_out);
   d3d12_shader_dxil_output_free(&triangle_out);

   /* 表项参与比较：位置号不同就不是同一个键。 */
   d3d12_gfx_shader_key_init(&point, D3D12_GFX_SHADER_VERTEX, true);
   point.output_count = 1;
   point.output[0].system_value = 1;
   point.output[0].location = 0;
   copy = point;
   CHECK(d3d12_gfx_shader_key_equal(&point, &copy));
   copy.output[0].location = 1;
   CHECK(!d3d12_gfx_shader_key_equal(&point, &copy));
   printf("gfx key: table entries take part in the comparison\n");
}

/* 图形阶段接上资源：带 CBV、SRV、UAV 与采样器的四份像素着色器在根签名覆盖
 * 它们的资源时译成功（原拒绝用例改期望），读 CBV 的顶点着色器同样成功。
 * 根参数可见性不符时拒绝：原因写出阶段与命中参数的可见性，unsupported 保持
 * 为假（映射失败按翻译失败处理，管线状态回 E_INVALIDARG，与计算路径相同）。 */
static void
case_gfx_resources(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   struct d3d12_gfx_shader_key pixel_key;
   struct d3d12_gfx_shader_key vertex_key;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const struct d3d12_root_signature *root;
   const struct d3d12_dxil_corpus_entry *ps_cbv =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CBV];
   const struct d3d12_dxil_corpus_entry *ps_srv =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_SRV];
   const struct d3d12_dxil_corpus_entry *ps_uav =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_UAV];
   const struct d3d12_dxil_corpus_entry *ps_sampler =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_SAMPLER];
   const struct d3d12_dxil_corpus_entry *vs_cbv =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_CBV];
   const char *reason;

   d3d12_gfx_shader_key_init(&pixel_key, D3D12_GFX_SHADER_PIXEL, false);
   d3d12_gfx_shader_key_init(&vertex_key, D3D12_GFX_SHADER_VERTEX, true);

   /* 读 b0 的像素与顶点着色器：一个根 CBV。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root != NULL) {
      sink_reset();
      CHECK(gfx_read(ps_cbv, &prog));
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate_gfx(&prog, root,
                                       pixel_key.dual_source_blending,
                                       pixel_key.sample_count, &out);
      CHECK(reason == NULL && !out.unsupported);
      CHECK(out.spirv != NULL && out.spirv_size >= 20 &&
            spirv_magic(out.spirv) == 0x07230203u);
      printf("gfx resource: %s translated, spirv=%u\n", ps_cbv->name,
             (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);

      sink_reset();
      CHECK(gfx_read(vs_cbv, &prog));
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate_gfx(&prog, root,
                                       vertex_key.dual_source_blending,
                                       vertex_key.sample_count, &out);
      CHECK(reason == NULL && !out.unsupported);
      CHECK(out.spirv != NULL && out.spirv_size >= 20 &&
            spirv_magic(out.spirv) == 0x07230203u);
      printf("gfx resource: %s translated, spirv=%u\n", vs_cbv->name,
             (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);
      destroy_root_signature();
   }

   /* 读 t0 纹理的像素着色器：一张带 SRV 范围的表。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
   table_param(&params[0], ranges, 1);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root != NULL) {
      sink_reset();
      CHECK(gfx_read(ps_srv, &prog));
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate_gfx(&prog, root,
                                       pixel_key.dual_source_blending,
                                       pixel_key.sample_count, &out);
      CHECK(reason == NULL && !out.unsupported);
      CHECK(out.spirv != NULL);
      printf("gfx resource: %s translated, spirv=%u\n", ps_srv->name,
             (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);
      destroy_root_signature();
   }

   /* 读写 u0 的像素着色器：一张带 UAV 范围的表。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   table_param(&params[0], ranges, 1);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root != NULL) {
      sink_reset();
      CHECK(gfx_read(ps_uav, &prog));
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate_gfx(&prog, root,
                                       pixel_key.dual_source_blending,
                                       pixel_key.sample_count, &out);
      CHECK(reason == NULL && !out.unsupported);
      CHECK(out.spirv != NULL);
      printf("gfx resource: %s translated, spirv=%u\n", ps_uav->name,
             (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);
      destroy_root_signature();
   }

   /* 采样器那一份同时用 t0 与 s0：视图表与采样器表各一张，两张表各占推常量
    * 里一个表偏移字。两张表各用各的范围数组：创建在返回之前复制，两个参数
    * 不能共用一份。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
   table_param(&params[0], &ranges[0], 1);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 0, 4);
   table_param(&params[1], &ranges[1], 1);
   sink_reset();
   root = create_rs_from_params(params, 2);
   CHECK(root != NULL);
   if (root != NULL) {
      sink_reset();
      CHECK(gfx_read(ps_sampler, &prog));
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate_gfx(&prog, root,
                                       pixel_key.dual_source_blending,
                                       pixel_key.sample_count, &out);
      CHECK(reason == NULL && !out.unsupported);
      CHECK(out.spirv != NULL);
      CHECK(!sink_contains("remap failed"));
      printf("gfx resource: %s translated, spirv=%u\n", ps_sampler->name,
             (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);
      destroy_root_signature();
   }

   /* 可见性不符：根 CBV 只对顶点可见，像素着色器读同一个寄存器时没有根参数
    * 覆盖，原因写出阶段 5（PIXEL）与命中参数的可见性 1（VERTEX）。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 0);
   params[0].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_VERTEX;
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root != NULL) {
      sink_reset();
      CHECK(gfx_read(ps_cbv, &prog));
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate_gfx(&prog, root,
                                       pixel_key.dual_source_blending,
                                       pixel_key.sample_count, &out);
      CHECK(reason != NULL && reason == out.reason);
      CHECK(out.spirv == NULL && out.entry_point == NULL);
      CHECK(!out.unsupported);
      CHECK(strstr(reason, "class=CBV") != NULL &&
            strstr(reason, "space=0, register=0") != NULL);
      CHECK(strstr(reason, "no root parameter covers it for stage=5 (PIXEL)") !=
            NULL);
      CHECK(strstr(reason, "parameter[0] covers the register with "
                          "visibility=1 (VERTEX)") != NULL);
      CHECK(sink_contains("remap failed") && sink_contains("(PIXEL)"));
      printf("gfx resource: visibility mismatch rejected, %s\n",
             "stage=5 (PIXEL) vs visibility=1 (VERTEX)");
      d3d12_shader_dxil_output_free(&out);
      destroy_root_signature();
   }
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* 像素系统值（D12-GSH-PSSV）：放行的系统值各一份像素着色器译成功，SPIR-V 里有
 * 翻译库发的内建变量、执行模式与能力（docs/d3d12/gfx-shaders/ps-sysvals/design.md
 * 的表）。SV_Coverage 的输入侧与 SV_SampleIndex 不在签名元数据里，分别经
 * dx.op.coverage 与 dx.op.sampleIndex 取，翻译库照样发 SampleMask 与 SampleId。 */
static void
case_gfx_pixel_sysvals(void)
{
   static const struct {
      enum d3d12_dxil_corpus_id id;
      unsigned builtin;        /* SPIRV_BUILTIN_*，0 表示没有内建变量 */
      unsigned exec;           /* SPIRV_EXEC_*，0 表示没有执行模式 */
      unsigned capability;     /* SPIRV_CAP_*，0 表示没有能力 */
      const char *extension;   /* OpExtension 的字符串，空表示没有 */
      unsigned opcode;         /* 按指令扫描的操作码，0 表示没有 */
      const char *what;
   } cases[] = {
      { D3D12_DXIL_CORPUS_GFX_PS_DEPTH, SPIRV_BUILTIN_FRAG_DEPTH,
        SPIRV_EXEC_DEPTH_REPLACING, 0, NULL, 0, "FragDepth + DepthReplacing" },
      { D3D12_DXIL_CORPUS_GFX_PS_DEPTH_GE, SPIRV_BUILTIN_FRAG_DEPTH,
        SPIRV_EXEC_DEPTH_GREATER, 0, NULL, 0, "DepthReplacing + DepthGreater" },
      { D3D12_DXIL_CORPUS_GFX_PS_DEPTH_LE, SPIRV_BUILTIN_FRAG_DEPTH,
        SPIRV_EXEC_DEPTH_LESS, 0, NULL, 0, "DepthReplacing + DepthLess" },
      { D3D12_DXIL_CORPUS_GFX_PS_COVERAGE, SPIRV_BUILTIN_SAMPLE_MASK,
        0, 0, NULL, 0, "SampleMask output" },
      { D3D12_DXIL_CORPUS_GFX_PS_COVERAGE_IN, SPIRV_BUILTIN_SAMPLE_MASK,
        0, 0, NULL, 0, "SampleMask input via dx.op.coverage" },
      { D3D12_DXIL_CORPUS_GFX_PS_SAMPLEINDEX, SPIRV_BUILTIN_SAMPLE_ID,
        0, SPIRV_CAP_SAMPLE_RATE_SHADING, NULL, 0, "SampleId + per-sample" },
      { D3D12_DXIL_CORPUS_GFX_PS_STENCILREF, SPIRV_BUILTIN_FRAG_STENCIL_REF,
        0, SPIRV_CAP_STENCIL_EXPORT, "SPV_EXT_shader_stencil_export", 0,
        "FragStencilRefEXT + StencilExportEXT" },
      { D3D12_DXIL_CORPUS_GFX_PS_EARLYDEPTH, 0,
        SPIRV_EXEC_EARLY_FRAGMENT_TESTS, 0, NULL, 0, "EarlyFragmentTests" },
      { D3D12_DXIL_CORPUS_GFX_PS_DISCARD, 0,
        0, 0, NULL, SPIRV_OP_DEMOTE_TO_HELPER, "OpDemoteToHelperInvocation" },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[cases[i].id];
      struct d3d12_gfx_shader_key key;
      struct d3d12_shader_dxil_output out;

      d3d12_gfx_shader_key_init(&key, D3D12_GFX_SHADER_PIXEL, false);
      sink_reset();
      if (!gfx_translate(e, &key, &out))
         continue;
      CHECK(!out.unsupported);
      if (cases[i].builtin)
         CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                    SPIRV_DECORATION_BUILTIN,
                                    cases[i].builtin));
      if (cases[i].exec)
         CHECK(spirv_has_execution_mode(out.spirv, out.spirv_size,
                                        cases[i].exec));
      if (cases[i].capability)
         CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                    cases[i].capability));
      if (cases[i].extension)
         CHECK(spirv_has_string(out.spirv, out.spirv_size, cases[i].extension));
      if (cases[i].opcode)
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size, cases[i].opcode));
      printf("gfx pixel sysval: %s translated, %s\n", e->name, cases[i].what);
      d3d12_shader_dxil_output_free(&out);
   }
}

/* 像素与顶点的系统值检查（D12-GSH-PSSV）：按 DDI 签名条目的 SystemValue 判定。
 * 23 重心坐标、24 可变速率着色、25 剔除图元三项无条件拒绝，原因写出条目、取值与
 * 名字；4 渲染目标数组下标与 5 视口数组下标按翻译库要声明的 SPIR-V 能力与内部设备
 * 的四项字段判定，见 case_gfx_sysval_caps。输入与输出两侧都查。其余取值放行：
 * 0（D3D10_SB_NAME_UNDEFINED，签名条目"没有系统值名"的取值）、像素输入的裁剪与
 * 剔除距离（2、3）、开发板实测的两项（OSG1 的 SV_Position 与 gsh_ps_sampleindex 的
 * SV_SampleIndex），以及表外取值（交翻译库）。读渲染目标数组下标与视口数组下标的
 * 两份语料仍然译出：检查不在翻译入口里，由图形管线状态在翻译之前调用。 */
#define SIG_COMPONENT_UINT32 1u
#define SIG_COMPONENT_FLOAT32 3u

static void
sig_entry(D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry, unsigned system_value,
          unsigned reg, unsigned mask, unsigned component_type)
{
   memset(entry, 0, sizeof(*entry));
   entry->SystemValue = (D3D10_SB_NAME)system_value;
   entry->Register = reg;
   entry->Mask = (BYTE)mask;
   entry->RegisterComponentType =
      (D3D10_SB_REGISTER_COMPONENT_TYPE)component_type;
}

/* 开发板实测的内部设备图形能力：同一进程里每台内部设备的建成行末尾四项都是 1。
 * 其余字段本段的用例不读。 */
static struct d3d12_gfx_caps
board_gfx_caps(void)
{
   struct d3d12_gfx_caps caps;

   memset(&caps, 0, sizeof(caps));
   caps.geometry_shader = true;
   caps.multi_viewport = true;
   caps.shader_output_viewport_index = true;
   caps.shader_output_layer = true;
   /* 重心坐标：内部设备在 v10 上启用这一项（几何链可用），系统值 23 放行。 */
   caps.fragment_shader_barycentric = true;
   return caps;
}

/* 视口号与层号按能力判定：开发板实测的条目本身、各方向、各字段置假、能力为空。
 * 期望取自翻译库对这两项声明的 SPIR-V 能力：任何方向都加 MultiViewport 与 Geometry
 * 之一，非几何段的输出另加 ShaderViewportIndexLayerEXT。 */
static void
case_gfx_sysval_caps(void)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[3];
   struct d3d12_shader_info info;
   struct d3d12_gfx_caps caps;
   char reason[D3D12_SHADER_DXIL_REASON_MAX];
   const char *key;
   const char *text;

   /* 开发板实测的几何段输出签名：三个条目，第三项是 SV_ViewportArrayIndex
    * （寄存器 2、掩码 0x1）。 */
   sig_entry(&entries[0], 1, 0, 0xf, SIG_COMPONENT_FLOAT32);
   sig_entry(&entries[1], 0, 1, 0x3, SIG_COMPONENT_FLOAT32);
   sig_entry(&entries[2], 5, 2, 0x1, SIG_COMPONENT_UINT32);
   caps = board_gfx_caps();

   /* 1. 开发板实测的条目与能力：放行。 */
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_GEOMETRY;
   info.output_signature = entries;
   info.output_count = 3;
   key = "unset";
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                             sizeof(reason), &key) == NULL &&
         key == NULL);

   /* 2. 同一份，multi_viewport 置假：拒绝，原因写出条目、能力、缺的字段与四项取值。 */
   caps.multi_viewport = false;
   text = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                              sizeof(reason), &key);
   CHECK(text == reason && key != NULL);
   CHECK(text != NULL && strstr(text, "SystemValue=5 "
                                      "(SV_ViewportArrayIndex)") != NULL);
   CHECK(text != NULL && strstr(text, "MultiViewport") != NULL);
   CHECK(text != NULL && strstr(text, "multiViewport=0") != NULL);
   CHECK(key != NULL && strcmp(key, "sysval viewport array index") == 0);

   /* 3. 顶点段输出视口号，四项都为真：放行。 */
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_VERTEX;
   sig_entry(&entries[0], 5, 1, 0x1, SIG_COMPONENT_UINT32);
   info.output_signature = entries;
   info.output_count = 1;
   caps = board_gfx_caps();
   key = "unset";
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                             sizeof(reason), &key) == NULL &&
         key == NULL);

   /* 4. 同一份，shader_output_viewport_index 置假：拒绝，非几何段的输出另声明
    * ShaderViewportIndexLayerEXT；为假的字段只有这一项，原因串不把 multiViewport
    * 说成 0。 */
   caps.shader_output_viewport_index = false;
   text = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                              sizeof(reason), &key);
   CHECK(text != NULL && key != NULL);
   CHECK(text != NULL && strstr(text, "ShaderViewportIndexLayerEXT") != NULL);
   CHECK(text != NULL && strstr(text, "shaderOutputViewportIndex=0") != NULL);
   CHECK(text != NULL &&
         strstr(text, "and these are 0: shaderOutputViewportIndex;") != NULL);
   CHECK(text != NULL && strstr(text, "and these are 0: multiViewport") == NULL);
   CHECK(text != NULL && strstr(text, "lacks") == NULL);
   printf("gfx sysval viewport one false field: %s\n",
          text != NULL ? text : "(none)");

   /* 5. 像素段输入视口号、shader_output_viewport_index 置假：放行，像素输入不声明
    * ShaderViewportIndexLayerEXT。 */
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_PIXEL;
   info.input_signature = entries;
   info.input_count = 1;
   key = "unset";
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                             sizeof(reason), &key) == NULL &&
         key == NULL);

   /* 6. 几何段输出层号，shader_output_layer 置假、其余为真：放行，几何段的输出不
    * 声明 ShaderViewportIndexLayerEXT。 */
   sig_entry(&entries[0], 4, 1, 0x1, SIG_COMPONENT_UINT32);
   caps = board_gfx_caps();
   caps.shader_output_layer = false;
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_GEOMETRY;
   info.output_signature = entries;
   info.output_count = 1;
   key = "unset";
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                             sizeof(reason), &key) == NULL &&
         key == NULL);

   /* 7. 顶点段输出层号，shader_output_layer 置假：拒绝；这一项要求的两项能力只缺
    * 一项，原因串把为假的字段单独列出，不把为真的 geometryShader 说成 0。 */
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_VERTEX;
   info.output_signature = entries;
   info.output_count = 1;
   key = "unset";
   text = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                              sizeof(reason), &key);
   CHECK(text != NULL && key != NULL);
   CHECK(text != NULL && strstr(text, "shaderOutputLayer=0") != NULL);
   CHECK(text != NULL &&
         strstr(text, "and these are 0: shaderOutputLayer;") != NULL);
   CHECK(text != NULL && strstr(text, "and these are 0: geometryShader") == NULL);
   CHECK(text != NULL && strstr(text, "lacks") == NULL);
   CHECK(key != NULL && strcmp(key, "sysval render target array index") == 0);
   printf("gfx sysval one false field: %s\n", text != NULL ? text : "(none)");

   /* 8. 像素段输入层号，geometry_shader 置假：拒绝，输入与输出都声明 Geometry。 */
   caps = board_gfx_caps();
   caps.geometry_shader = false;
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_PIXEL;
   info.input_signature = entries;
   info.input_count = 1;
   key = "unset";
   text = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                              sizeof(reason), &key);
   CHECK(text != NULL && key != NULL);
   CHECK(text != NULL && strstr(text, "Geometry") != NULL);
   CHECK(text != NULL && strstr(text, "geometryShader=0") != NULL);

   /* 9. 域段（D12-GTS-TESS）输出视口号，shader_output_viewport_index 置假：
    * 拒绝——域段不是几何段，输出按顶点段的规则另声明
    * ShaderViewportIndexLayerEXT 并要这一字段。 */
   sig_entry(&entries[0], 5, 1, 0x1, SIG_COMPONENT_UINT32);
   caps = board_gfx_caps();
   caps.shader_output_viewport_index = false;
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_DOMAIN;
   info.output_signature = entries;
   info.output_count = 1;
   key = "unset";
   text = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                              sizeof(reason), &key);
   CHECK(text != NULL && key != NULL);
   CHECK(text != NULL && strstr(text, "domain shader output") != NULL);
   CHECK(text != NULL && strstr(text, "ShaderViewportIndexLayerEXT") != NULL);
   CHECK(text != NULL && strstr(text, "shaderOutputViewportIndex=0") != NULL);
   CHECK(key != NULL && strcmp(key, "sysval viewport array index") == 0);

   /* 10. 能力结构为空：拒绝，原因写 graphics capabilities unavailable。 */
   caps = board_gfx_caps();
   sig_entry(&entries[0], 5, 1, 0x1, SIG_COMPONENT_UINT32);
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_PIXEL;
   info.input_signature = entries;
   info.input_count = 1;
   key = "unset";
   text = d3d12_shader_dxil_check_gfx_sysvals(&info, NULL, reason,
                                              sizeof(reason), &key);
   CHECK(text == reason && key != NULL);
   CHECK(text != NULL &&
         strstr(text, "graphics capabilities unavailable") != NULL);
   printf("gfx sysval caps: the viewport and layer indices follow the four "
          "graphics capabilities\n");
}

/* 重心坐标的四份像素语料（ps_6_1）：能力为真时译成
 * SPV_KHR_fragment_shader_barycentric 的 BaryCoordKHR 与 BaryCoordNoPerspKHR
 * 内建、GetAttributeAtVertex 的 PerVertexKHR 装饰，码流里没有 AMD 的显式顶点
 * 参数扩展；`sm61_bary_ps` 读两个重心坐标（透视与线性）与三次按顶点取值，其余三
 * 份只读线性的一个（屏幕空间、质心、按采样）。 */
static void
case_gfx_barycentrics(void)
{
   static const struct {
      enum d3d12_dxil_corpus_id id;
      int perspective;
      int per_vertex;
   } shaders[] = {
      { D3D12_DXIL_CORPUS_SM61_BARY_PS, 1, 1 },
      { D3D12_DXIL_CORPUS_SM61_BARY_NP_PS, 0, 0 },
      { D3D12_DXIL_CORPUS_SM61_BARY_CENTROID_PS, 0, 0 },
      { D3D12_DXIL_CORPUS_SM61_BARY_SAMPLE_PS, 0, 0 },
   };
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   char list[512];
   unsigned i;

   caps.fragment_shader_barycentric = true;
   for (i = 0; i < sizeof(shaders) / sizeof(shaders[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[shaders[i].id];
      struct d3d12_shader_dxil_output out;

      sink_reset();
      if (!gfx_translate_caps(e, &caps, &out))
         continue;
      CHECK(out.stage == D3D12_DXIL_SHADER_PIXEL);
      CHECK(!out.unsupported);
      spirv_extension_list(out.spirv, out.spirv_size, list, sizeof(list));
      CHECK(strstr(list, "SPV_KHR_fragment_shader_barycentric") != NULL);
      CHECK(strstr(list, "SPV_AMD_shader_explicit_vertex_parameter") == NULL);
      CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                 SPIRV_CAP_FRAGMENT_BARYCENTRIC));
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_BARY_COORD_NOPERSP));
      if (shaders[i].perspective)
         CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                    SPIRV_DECORATION_BUILTIN,
                                    SPIRV_BUILTIN_BARY_COORD));
      if (shaders[i].per_vertex)
         CHECK(spirv_has_decoration_only(out.spirv, out.spirv_size,
                                         SPIRV_DECORATION_PER_VERTEX_KHR));
      printf("gfx barycentrics: %s spirv=%u extensions=%s\n", e->name,
             (unsigned)out.spirv_size, list);
      d3d12_shader_dxil_output_free(&out);
   }
}

static void
case_gfx_pixel_rejects(void)
{
   static const struct {
      unsigned system_value;
      const char *name;
      const char *why;
   } rejects[] = {
      { 24, "SV_ShadingRate",
        "variable rate shading is not reported by this driver" },
      { 25, "SV_CullPrimitive", "mesh shaders are not reported by this driver" },
   };
   static const enum d3d12_dxil_corpus_id translated[] = {
      D3D12_DXIL_CORPUS_GFX_PS_RTAI,
      D3D12_DXIL_CORPUS_GFX_PS_VAI,
   };
   D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[2];
   struct d3d12_shader_info info;
   struct d3d12_shader_dxil_output out;
   struct d3d12_gfx_caps caps = board_gfx_caps();
   char reason[D3D12_SHADER_DXIL_REASON_MAX];
   const char *key;
   const char *text;
   unsigned i;
   unsigned v;
   char expected_bary[256];

   /* 无条件拒绝的两项：像素输入与顶点输出各一次，原因与计数键都写出；四项能力都为
    * 真时原因串逐字相同。 */
   for (i = 0; i < sizeof(rejects) / sizeof(rejects[0]); i++) {
      char expected[256];

      memset(&info, 0, sizeof(info));
      info.kind = D3D12_DXIL_SHADER_PIXEL;
      sig_entry(&entries[0], 1, 0, 0xf, SIG_COMPONENT_FLOAT32);
      sig_entry(&entries[1], rejects[i].system_value, 1, 0x1,
                SIG_COMPONENT_UINT32);
      info.input_signature = entries;
      info.input_count = 2;
      key = NULL;
      text = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                                 sizeof(reason), &key);
      CHECK(text == reason && key != NULL);
      CHECK(text != NULL && strstr(text, rejects[i].name) != NULL);
      CHECK(text != NULL && strstr(text, rejects[i].why) != NULL);
      CHECK(text != NULL && strstr(text, "pixel shader input signature "
                                         "entry 1") != NULL);
      snprintf(expected, sizeof(expected),
               "graphics shader: pixel shader input signature entry 1 "
               "(register 1, mask 0x1) has SystemValue=%u (%s); %s",
               rejects[i].system_value, rejects[i].name, rejects[i].why);
      CHECK(text != NULL && strcmp(text, expected) == 0);

      memset(&info, 0, sizeof(info));
      info.kind = D3D12_DXIL_SHADER_VERTEX;
      info.output_signature = entries;
      info.output_count = 2;
      key = NULL;
      text = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                                 sizeof(reason), &key);
      CHECK(text != NULL && key != NULL &&
            strstr(text, "vertex shader output signature entry 1") != NULL);
      printf("gfx sysval reject: SystemValue=%u (%s)\n",
             rejects[i].system_value, rejects[i].name);
   }

   /* 放行：0～26 中拒绝表之外的每一项（4 与 5 在四项能力都为真时也放行、23 在能力
    * 为真时放行）、表外的 26 与 0xffff。 */
   for (v = 0; v <= 26; v++) {
      if (v == 24 || v == 25)
         continue;
      memset(&info, 0, sizeof(info));
      info.kind = D3D12_DXIL_SHADER_PIXEL;
      sig_entry(&entries[0], v, 1, 0x1, SIG_COMPONENT_FLOAT32);
      info.input_signature = entries;
      info.input_count = 1;
      key = "unset";
      CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                                sizeof(reason), &key) == NULL &&
            key == NULL);
   }

   /* 重心坐标：图形能力结构的 fragment_shader_barycentric 为假（或能力结构为空）
    * 时按 23 号拒绝，原因串逐字相同；为真时放行（上面一轮 23 已过）。 */
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_PIXEL;
   sig_entry(&entries[0], 1, 0, 0xf, SIG_COMPONENT_FLOAT32);
   sig_entry(&entries[1], 23, 1, 0x1, SIG_COMPONENT_UINT32);
   info.input_signature = entries;
   info.input_count = 2;
   caps.fragment_shader_barycentric = false;
   key = NULL;
   text = d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                              sizeof(reason), &key);
   CHECK(text == reason && key != NULL);
   CHECK(strcmp(key, "sysval barycentrics") == 0);
   snprintf(expected_bary, sizeof(expected_bary),
            "graphics shader: pixel shader input signature entry 1 (register 1, "
            "mask 0x1) has SystemValue=23 (SV_Barycentrics); barycentrics are "
            "not reported by this driver");
   CHECK(text != NULL && strcmp(text, expected_bary) == 0);
   printf("gfx sysval barycentrics: %s\n", text != NULL ? text : "(none)");
   caps.fragment_shader_barycentric = true;
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                             sizeof(reason), &key) == NULL &&
         key == NULL);
   /* 能力结构为空：按未启用处理，原因串相同。 */
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, NULL, reason,
                                             sizeof(reason), &key) != NULL &&
         key != NULL && strcmp(key, "sysval barycentrics") == 0);
   sig_entry(&entries[0], 0xffffu, 1, 0x1, SIG_COMPONENT_FLOAT32);
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                             sizeof(reason), &key) == NULL);

   /* 开发板实测的两项：OSG1 的 SV_Position（SystemValue=1 Register=0
    * Mask=0xf 32 位浮点）与 gsh_ps_sampleindex 的输入（SystemValue=10
    * Register=4294967295 Mask=0x1 RegisterComponentType=1）。 */
   memset(&info, 0, sizeof(info));
   info.kind = D3D12_DXIL_SHADER_PIXEL;
   sig_entry(&entries[0], 10, 0xffffffffu, 0x1, SIG_COMPONENT_UINT32);
   sig_entry(&entries[1], 1, 0, 0xf, SIG_COMPONENT_FLOAT32);
   info.input_signature = &entries[0];
   info.input_count = 1;
   info.output_signature = &entries[1];
   info.output_count = 1;
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                             sizeof(reason), &key) == NULL);
   /* 没有签名条目（计算着色器的形状）：放行。 */
   memset(&info, 0, sizeof(info));
   CHECK(d3d12_shader_dxil_check_gfx_sysvals(&info, &caps, reason,
                                             sizeof(reason), &key) == NULL);
   printf("gfx sysval accept: 0 to 26 outside the table, 0xffff, board "
          "SV_Position and SV_SampleIndex\n");

   /* 读渲染目标数组下标与视口数组下标的语料：翻译入口不再查系统值，仍然译出。 */
   for (i = 0; i < sizeof(translated) / sizeof(translated[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[translated[i]];

      sink_reset();
      if (gfx_translate(e, NULL, &out)) {
         CHECK(!out.unsupported);
         printf("gfx translate: %s translated, the system value check is the "
                "pipeline state's step\n", e->name);
         d3d12_shader_dxil_output_free(&out);
      }
   }
}

/* 双源与非双源两个变体（D12-GSH-PSSV）：双源时 SV_Target0 与 SV_Target1 都在
 * 位置号 0（Index 0 与 1），没有位置号 1；非双源时位置号 0 与 1、没有 Index
 * 装饰。两个键只差双源与采样数时不是同一个键，两个选项都参与比较。 */
static void
case_gfx_pixel_dual_source(void)
{
   const struct d3d12_dxil_corpus_entry *e =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_DUALSRC];
   struct d3d12_gfx_shader_key single;
   struct d3d12_gfx_shader_key dual;
   struct d3d12_gfx_shader_key copy;
   struct d3d12_shader_dxil_output single_out;
   struct d3d12_shader_dxil_output dual_out;

   d3d12_gfx_shader_key_init(&single, D3D12_GFX_SHADER_PIXEL, false);
   d3d12_gfx_shader_key_init(&dual, D3D12_GFX_SHADER_PIXEL, false);
   dual.dual_source_blending = true;
   dual.sample_count = 4;

   /* 键比较：只差两个输出选项时不是同一个键；两项都相同的副本相等。 */
   copy = single;
   CHECK(d3d12_gfx_shader_key_equal(&single, &copy));
   copy.dual_source_blending = true;
   CHECK(!d3d12_gfx_shader_key_equal(&single, &copy));
   copy = dual;
   CHECK(d3d12_gfx_shader_key_equal(&dual, &copy));
   copy.sample_count = 1;
   CHECK(!d3d12_gfx_shader_key_equal(&dual, &copy));
   printf("gfx pixel key: dual source and sample count take part in the "
          "comparison\n");

   /* 非双源：位置号 0 与 1，没有 Index 装饰。 */
   sink_reset();
   if (!gfx_translate(e, &single, &single_out))
      return;
   CHECK(spirv_has_decoration(single_out.spirv, single_out.spirv_size,
                              SPIRV_DECORATION_LOCATION, 0));
   CHECK(spirv_has_decoration(single_out.spirv, single_out.spirv_size,
                              SPIRV_DECORATION_LOCATION, 1));
   CHECK(!spirv_has_decoration(single_out.spirv, single_out.spirv_size,
                               SPIRV_DECORATION_INDEX, 0));
   CHECK(!spirv_has_decoration(single_out.spirv, single_out.spirv_size,
                               SPIRV_DECORATION_INDEX, 1));
   printf("gfx pixel dual source: single mode has locations 0 and 1, no "
          "Index\n");

   /* 双源：两个输出都在位置号 0（Index 0 与 1），没有位置号 1。 */
   sink_reset();
   if (!gfx_translate(e, &dual, &dual_out)) {
      d3d12_shader_dxil_output_free(&single_out);
      return;
   }
   CHECK(spirv_has_decoration(dual_out.spirv, dual_out.spirv_size,
                              SPIRV_DECORATION_LOCATION, 0));
   CHECK(!spirv_has_decoration(dual_out.spirv, dual_out.spirv_size,
                               SPIRV_DECORATION_LOCATION, 1));
   CHECK(spirv_has_decoration(dual_out.spirv, dual_out.spirv_size,
                              SPIRV_DECORATION_INDEX, 1));
   CHECK(single_out.spirv_size != dual_out.spirv_size ||
         memcmp(single_out.spirv, dual_out.spirv, single_out.spirv_size) != 0);
   printf("gfx pixel dual source: dual mode has location 0 with Index 0 and "
          "1\n");
   d3d12_shader_dxil_output_free(&single_out);
   d3d12_shader_dxil_output_free(&dual_out);
}

/* 几何阶段（D12-GTS-GEOM）：三份 gs_6_0 语料各译一次，核对 SPIR-V 的执行模型
 * 与最大输出顶点数；写 SV_ViewportArrayIndex 的那份输出是 ViewportIndex 内建
 * 变量。网格与放大阶段的程序交给图形入口时仍按阶段种类拒绝（外壳与域的关卡
 * 已放开，语料见 case_gfx_tess）。 */
static void
case_gfx_geometry(void)
{
   static const struct {
      enum d3d12_dxil_corpus_id id;
      unsigned output_vertices;
      int viewport;
      /* 以未细分的补丁为输入时的控制点数：翻译库（打过本项目的补丁）不写输入
       * 图元的执行模式，控制点数由翻译结果的 geometry_patch_vertices 交出。 */
      unsigned patch_vertices;
   } cases[] = {
      { D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH, 3, 0, 0 },
      { D3D12_DXIL_CORPUS_GFX_GS_POINT_QUAD, 4, 0, 0 },
      { D3D12_DXIL_CORPUS_GFX_GS_VIEWPORT, 3, 1, 0 },
      { D3D12_DXIL_CORPUS_GFX_GS_PATCH3, 3, 0, 3 },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[cases[i].id];
      struct d3d12_shader_dxil_output out;

      sink_reset();
      if (!gfx_translate(e, NULL, &out))
         continue;
      CHECK(out.stage == D3D12_DXIL_SHADER_GEOMETRY);
      CHECK(!out.unsupported);
      CHECK(strcmp(out.entry_point, "main") == 0);
      CHECK(spirv_has_execution_model(out.spirv, out.spirv_size,
                                      SPIRV_EXECUTION_MODEL_GEOMETRY));
      CHECK(spirv_has_execution_mode_value(out.spirv, out.spirv_size,
                                           SPIRV_EXEC_OUTPUT_VERTICES,
                                           cases[i].output_vertices));
      CHECK(out.workgroup_x == 0 && out.workgroup_y == 0 &&
            out.workgroup_z == 0);
      if (cases[i].viewport)
         CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                    SPIRV_DECORATION_BUILTIN,
                                    SPIRV_BUILTIN_VIEWPORT_INDEX));
      {
         enum d3d12_tess_geometry_input input = D3D12_TESS_GEO_INPUT_POINTS;

         CHECK(d3d12_tess_geometry_input_from_spirv(out.spirv, out.spirv_size,
                                                    &input) ==
               D3D12_TESS_INFO_OK);
         CHECK((input == D3D12_TESS_GEO_INPUT_UNKNOWN) ==
               (cases[i].patch_vertices != 0));
         CHECK(out.geometry_patch_vertices == cases[i].patch_vertices);
      }
      printf("gfx geometry %s: OutputVertices=%u patch=%u spirv=%u\n",
             e->name, cases[i].output_vertices, out.geometry_patch_vertices,
             (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);
   }
}

/* 网格与放大阶段：六份语料（ms_tri、ms_prim、as_basic、ms_payload、
 * ps_mesh_color、ps_mesh_prim）经图形入口各译一次。DXIL 程序头的种类与翻译库
 * 的阶段方向相反（网格 13 → DXIL_SPV_STAGE_MESH 14，放大 14 →
 * DXIL_SPV_STAGE_AMPLIFICATION 13），两个方向各断言一次：种类 13 的语料译出
 * MeshEXT 执行模型、不是 TaskEXT，种类 14 的语料译出 TaskEXT、不是 MeshEXT。
 * ms_prim 的 SV_CullPrimitive 是 CullPrimitiveEXT 内建变量，每图元输出带
 * PerPrimitiveEXT 修饰；ms_tri 没有每图元输出，不带这项修饰。 */
#define SPIRV_EXECUTION_MODEL_TASK_EXT 5364u
#define SPIRV_EXECUTION_MODEL_MESH_EXT 5365u
#define SPIRV_EXECUTION_MODEL_FRAGMENT 4u
#define SPIRV_BUILTIN_CULL_PRIMITIVE_EXT 5299u
#define SPIRV_DECORATION_PER_PRIMITIVE_EXT 5271u
#define SPIRV_CAP_MESH_SHADING_EXT 5283u

static void
case_gfx_mesh(void)
{
   static const struct {
      enum d3d12_dxil_corpus_id id;
      unsigned kind;
      unsigned model;
   } cases[] = {
      { D3D12_DXIL_CORPUS_MS_TRI, D3D12_DXIL_SHADER_MESH,
        SPIRV_EXECUTION_MODEL_MESH_EXT },
      { D3D12_DXIL_CORPUS_MS_PRIM, D3D12_DXIL_SHADER_MESH,
        SPIRV_EXECUTION_MODEL_MESH_EXT },
      { D3D12_DXIL_CORPUS_AS_BASIC, D3D12_DXIL_SHADER_AMPLIFICATION,
        SPIRV_EXECUTION_MODEL_TASK_EXT },
      { D3D12_DXIL_CORPUS_MS_PAYLOAD, D3D12_DXIL_SHADER_MESH,
        SPIRV_EXECUTION_MODEL_MESH_EXT },
      { D3D12_DXIL_CORPUS_PS_MESH_COLOR, D3D12_DXIL_SHADER_PIXEL,
        SPIRV_EXECUTION_MODEL_FRAGMENT },
      { D3D12_DXIL_CORPUS_PS_MESH_PRIM, D3D12_DXIL_SHADER_PIXEL,
        SPIRV_EXECUTION_MODEL_FRAGMENT },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[cases[i].id];
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      const char *reason;

      CHECK(e->kind == cases[i].kind);
      sink_reset();
      reason = d3d12_dxil_program_read(e->code, e->size, cases[i].kind,
                                       other_hash, &prog);
      CHECK(reason == NULL);
      if (reason != NULL)
         continue;
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate_gfx(&prog, NULL, false, 0u, &out);
      if (reason != NULL) {
         fprintf(stderr, "FAIL gfx mesh %s: %s\n", e->name, reason);
         fails++;
         d3d12_shader_dxil_output_free(&out);
         continue;
      }
      CHECK(!out.unsupported && out.stage == cases[i].kind);
      CHECK(out.spirv != NULL && out.entry_point != NULL);
      CHECK(spirv_has_execution_model(out.spirv, out.spirv_size,
                                      cases[i].model));
      if (cases[i].kind == D3D12_DXIL_SHADER_MESH) {
         CHECK(!spirv_has_execution_model(out.spirv, out.spirv_size,
                                          SPIRV_EXECUTION_MODEL_TASK_EXT));
         CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                    SPIRV_CAP_MESH_SHADING_EXT));
      }
      if (cases[i].kind == D3D12_DXIL_SHADER_AMPLIFICATION) {
         CHECK(!spirv_has_execution_model(out.spirv, out.spirv_size,
                                          SPIRV_EXECUTION_MODEL_MESH_EXT));
         CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                    SPIRV_CAP_MESH_SHADING_EXT));
      }
      if (cases[i].id == D3D12_DXIL_CORPUS_MS_PRIM) {
         CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                    SPIRV_DECORATION_BUILTIN,
                                    SPIRV_BUILTIN_CULL_PRIMITIVE_EXT));
         CHECK(spirv_has_decoration_only(out.spirv, out.spirv_size,
                                         SPIRV_DECORATION_PER_PRIMITIVE_EXT));
      }
      if (cases[i].id == D3D12_DXIL_CORPUS_MS_TRI)
         CHECK(!spirv_has_decoration_only(out.spirv, out.spirv_size,
                                          SPIRV_DECORATION_PER_PRIMITIVE_EXT));
      printf("gfx mesh %s: kind=%u execution model=%u spirv=%u\n", e->name,
             cases[i].kind, cases[i].model, (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);
   }
}

/* 外壳与域阶段（D12-GTS-TESS）：hs_6_0 与 ds_6_0 语料逐份经带 patch 的图形
 * 入口译成功。外壳取出补丁位置偏移（= 控制点输出签名"起始行 + 行数"的最大
 * 值，与链接一侧的同一规则对上），域段交入同一个偏移。SPIR-V 的执行模型
 * 是 TessellationControl 与 TessellationEvaluation；规则头
 * d3d12_tess_info_from_spirv 对译出的 SPIR-V 逐份读取，细分信息与各份 HLSL
 * 属性相符（2 的幂那一份由 dxil-spirv 发成 SpacingEqual，划分读成整数；域段
 * 的输出拓扑随点模式与等值线）。域段不交偏移被拒绝并写一行原因（同一份第二
 * 次只计数）。域段输出视口号在 shader_output_viewport_index 为假时被系统值
 * 检查拒绝（见 case_gfx_sysval_caps）。 */
#define SPIRV_EXEC_MODEL_TESS_CONTROL 1u
#define SPIRV_EXEC_MODEL_TESS_EVALUATION 2u

/* 译一份外壳语料：取出补丁位置偏移。失败记一行并返回假。 */
static int
tess_translate_hull(const struct d3d12_dxil_corpus_entry *e,
                    unsigned *patch_location_offset,
                    struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program prog;
   const char *reason;

   memset(out, 0, sizeof(*out));
   if (!gfx_read(e, &prog))
      return 0;
   reason = d3d12_shader_dxil_translate_gfx_caps_patch(
      &prog, NULL, NULL, false, 0u, D3D12_SHADER_DXIL_PATCH_OFFSET_NONE,
      patch_location_offset, NULL, out);
   if (reason != NULL || out->reason[0] != '\0' || out->spirv == NULL) {
      fprintf(stderr, "FAIL translate hull %s: %s\n%s", e->name,
              reason != NULL ? reason : "(null)", sink_buf);
      fails++;
      d3d12_shader_dxil_output_free(out);
      return 0;
   }
   return 1;
}

/* 译一份域段语料：交入外壳段取出的补丁位置偏移。失败记一行并返回假。 */
static int
tess_translate_domain(const struct d3d12_dxil_corpus_entry *e,
                      unsigned patch_location_offset,
                      struct d3d12_shader_dxil_output *out)
{
   struct d3d12_dxil_program prog;
   const char *reason;

   memset(out, 0, sizeof(*out));
   if (!gfx_read(e, &prog))
      return 0;
   reason = d3d12_shader_dxil_translate_gfx_caps_patch(
      &prog, NULL, NULL, false, 0u, patch_location_offset, NULL, NULL, out);
   if (reason != NULL || out->reason[0] != '\0' || out->spirv == NULL) {
      fprintf(stderr, "FAIL translate domain %s: %s\n%s", e->name,
              reason != NULL ? reason : "(null)", sink_buf);
      fails++;
      d3d12_shader_dxil_output_free(out);
      return 0;
   }
   return 1;
}

static void
case_gfx_tess(void)
{
   static const struct {
      enum d3d12_dxil_corpus_id hull_id;
      enum d3d12_dxil_corpus_id domain_id;
      const char *label;
      enum d3d12_tess_domain domain;
      enum d3d12_tess_partitioning partitioning;
      enum d3d12_tess_output_topology output;
      /* dxil-spirv 给域段只发域执行模式（点模式与绕向不发）；等值线按域
       * 读成线，其余读未写。 */
      enum d3d12_tess_output_topology domain_output;
      unsigned input_control_points;
      unsigned output_control_points;
      /* 控制点输出签名"起始行 + 行数"的最大值（gfx_hs_patch_consts 的第三
       * 项是 float4，占寄存器 2 一行）。 */
      unsigned patch_location_offset;
   } pairs[] = {
      { D3D12_DXIL_CORPUS_GFX_HS_TRI_INTEGER_CW,
        D3D12_DXIL_CORPUS_GFX_DS_TRI_INTEGER_CW, "tri integer cw",
        D3D12_TESS_DOMAIN_TRI, D3D12_TESS_PARTITIONING_INTEGER,
        D3D12_TESS_OUTPUT_TRIANGLE_CW, D3D12_TESS_OUTPUT_UNSPECIFIED,
        3, 3, 2 },
      { D3D12_DXIL_CORPUS_GFX_HS_QUAD_FODD_CCW,
        D3D12_DXIL_CORPUS_GFX_DS_QUAD_FODD_CCW, "quad fractional_odd ccw",
        D3D12_TESS_DOMAIN_QUAD, D3D12_TESS_PARTITIONING_FRACTIONAL_ODD,
        D3D12_TESS_OUTPUT_TRIANGLE_CCW, D3D12_TESS_OUTPUT_UNSPECIFIED,
        4, 4, 2 },
      { D3D12_DXIL_CORPUS_GFX_HS_ISO_FEVEN_LINE,
        D3D12_DXIL_CORPUS_GFX_DS_ISO_FEVEN_LINE, "isoline fractional_even line",
        D3D12_TESS_DOMAIN_ISOLINE, D3D12_TESS_PARTITIONING_FRACTIONAL_EVEN,
        D3D12_TESS_OUTPUT_LINE, D3D12_TESS_OUTPUT_LINE,
        2, 2, 2 },
      { D3D12_DXIL_CORPUS_GFX_HS_TRI_POW2_POINT,
        D3D12_DXIL_CORPUS_GFX_DS_TRI_POW2_POINT, "tri pow2 point",
        D3D12_TESS_DOMAIN_TRI, D3D12_TESS_PARTITIONING_INTEGER,
        D3D12_TESS_OUTPUT_POINTS, D3D12_TESS_OUTPUT_UNSPECIFIED,
        3, 1, 1 },
      { D3D12_DXIL_CORPUS_GFX_HS_CP32,
        D3D12_DXIL_CORPUS_GFX_DS_CP32, "quad integer cw 32",
        D3D12_TESS_DOMAIN_QUAD, D3D12_TESS_PARTITIONING_INTEGER,
        D3D12_TESS_OUTPUT_TRIANGLE_CW, D3D12_TESS_OUTPUT_UNSPECIFIED,
        32, 32, 2 },
      { D3D12_DXIL_CORPUS_GFX_HS_PATCH_CONSTS,
        D3D12_DXIL_CORPUS_GFX_DS_PATCH_CONSTS, "patch consts",
        D3D12_TESS_DOMAIN_TRI, D3D12_TESS_PARTITIONING_INTEGER,
        D3D12_TESS_OUTPUT_TRIANGLE_CW, D3D12_TESS_OUTPUT_UNSPECIFIED,
        3, 3, 3 },
   };
   unsigned i;

   for (i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
      const struct d3d12_dxil_corpus_entry *hull_e =
         &d3d12_dxil_corpus[pairs[i].hull_id];
      const struct d3d12_dxil_corpus_entry *domain_e =
         &d3d12_dxil_corpus[pairs[i].domain_id];
      struct d3d12_shader_dxil_output hull_out;
      struct d3d12_shader_dxil_output domain_out;
      struct d3d12_tess_stage_info reread;
      unsigned offset = 0;

      /* 外壳：执行模型 TessellationControl，偏移与细分信息逐项核对，再读一
       * 遍 d3d12_tess_info_from_spirv（纯函数）确认与翻译结果一致。 */
      sink_reset();
      if (tess_translate_hull(hull_e, &offset, &hull_out)) {
         CHECK(hull_out.stage == D3D12_DXIL_SHADER_HULL);
         CHECK(!hull_out.unsupported);
         CHECK(strcmp(hull_out.entry_point, "main") == 0);
         CHECK(hull_out.workgroup_x == 0 && hull_out.workgroup_y == 0 &&
               hull_out.workgroup_z == 0);
         CHECK(spirv_has_execution_model(hull_out.spirv, hull_out.spirv_size,
                                         SPIRV_EXEC_MODEL_TESS_CONTROL));
         CHECK(offset == pairs[i].patch_location_offset);
         CHECK(hull_out.tess.stage == D3D12_TESS_STAGE_HULL);
         CHECK(hull_out.tess.domain == pairs[i].domain);
         CHECK(hull_out.tess.partitioning == pairs[i].partitioning);
         CHECK(hull_out.tess.output == pairs[i].output);
         CHECK(hull_out.tess.output_control_points ==
               pairs[i].output_control_points);
         CHECK(hull_out.tess.input_control_points ==
               pairs[i].input_control_points);
         CHECK(d3d12_tess_info_from_spirv(hull_out.spirv, hull_out.spirv_size,
                                          &reread) == D3D12_TESS_INFO_OK);
         reread.input_control_points =
            hull_out.tess.input_control_points;
         CHECK(memcmp(&reread, &hull_out.tess, sizeof(reread)) == 0);
         printf("gfx hull %s: offset=%u in=%u out=%u spirv=%u\n",
                hull_e->name, offset, hull_out.tess.input_control_points,
                hull_out.tess.output_control_points,
                (unsigned)hull_out.spirv_size);
      }
      d3d12_shader_dxil_output_free(&hull_out);

      /* 域段：交入外壳段的偏移；执行模型 TessellationEvaluation。域段只发域
       * 执行模式（划分与绕向不写），输出拓扑随点模式与等值线（见 pairs），
       * 输出控制点数读 0，输入控制点数是外壳段的输出控制点数。 */
      sink_reset();
      if (tess_translate_domain(domain_e, offset, &domain_out)) {
         CHECK(domain_out.stage == D3D12_DXIL_SHADER_DOMAIN);
         CHECK(!domain_out.unsupported);
         CHECK(spirv_has_execution_model(domain_out.spirv,
                                         domain_out.spirv_size,
                                         SPIRV_EXEC_MODEL_TESS_EVALUATION));
         CHECK(domain_out.tess.stage == D3D12_TESS_STAGE_DOMAIN);
         CHECK(domain_out.tess.domain == pairs[i].domain);
         CHECK(domain_out.tess.partitioning ==
               D3D12_TESS_PARTITIONING_UNSPECIFIED);
         CHECK(domain_out.tess.output == pairs[i].domain_output);
         CHECK(domain_out.tess.output_control_points == 0);
         CHECK(domain_out.tess.input_control_points ==
               pairs[i].output_control_points);
         printf("gfx domain %s: in=%u spirv=%u\n", domain_e->name,
                domain_out.tess.input_control_points,
                (unsigned)domain_out.spirv_size);
      }
      d3d12_shader_dxil_output_free(&domain_out);
   }

   /* 域段不交补丁位置偏移：拒绝（必须先翻外壳），unsupported 保持为假，原因
    * 写一行；同一份第二次只计数不写行。 */
   {
      const struct d3d12_dxil_corpus_entry *ds =
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_TRI_INTEGER_CW];
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      const char *reason;
      int call;

      CHECK(gfx_read(ds, &prog));
      /* 两次调用之间不清日志计数：同一阶段同一原因第二次只计数，缓冲里只有
       * 一行。 */
      sink_reset();
      for (call = 0; call < 2; call++) {
         memset(&out, 0, sizeof(out));
         reason = d3d12_shader_dxil_translate_gfx_caps_patch(
            &prog, NULL, NULL, false, 0u, D3D12_SHADER_DXIL_PATCH_OFFSET_NONE,
            NULL, NULL, &out);
         CHECK(reason != NULL && reason == out.reason);
         CHECK(out.spirv == NULL && out.entry_point == NULL);
         CHECK(!out.unsupported);
         CHECK(reason != NULL &&
               strstr(reason, "patch_location_offset_in") != NULL);
         CHECK(reason != NULL &&
               strstr(reason, "must be translated first") != NULL);
         CHECK(sink_count("must be translated first") == 1);
         d3d12_shader_dxil_output_free(&out);
      }
      printf("gfx domain without offset: rejected with one log line\n");
   }
}

/* 运行时转出的 fxc 外壳（gfx_hs_fxc_passthrough）：入口元数据是
 * !{null, !"", ...}，没有控制点函数、入口名为空串。翻译库按签名生成直通的控制
 * 点阶段（hull_main 按 InvocationId 把每个输入元素拷到同一下标的输出），驱动
 * 不因 DXIL 一侧的入口名为空而拒绝；码流里的入口名仍然是 main。细分信息与
 * dxc 编的同形外壳 gts_tess_quad4_hs 相同：四边形、整数、顺时针、4 进 4 出，
 * 补丁位置偏移 1（控制点输出只有寄存器 0 一行）。 */
#define SPIRV_DECORATION_BUILTIN 11u
#define SPIRV_BUILTIN_INVOCATION_ID 8u

static void
case_gfx_tess_fxc(void)
{
   const struct d3d12_dxil_corpus_entry *e =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_HS_FXC_PASSTHROUGH];
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;
   unsigned offset = 0;

   CHECK(e->size == 1216);
   if (!gfx_read(e, &prog))
      return;
   memset(&out, 0, sizeof(out));
   sink_reset();
   reason = d3d12_shader_dxil_translate_gfx_caps_patch(
      &prog, NULL, NULL, false, 0u, D3D12_SHADER_DXIL_PATCH_OFFSET_NONE,
      &offset, NULL, &out);
   if (reason != NULL) {
      fprintf(stderr, "FAIL translate hull %s: %s\n%s", e->name, reason,
              sink_buf);
      fails++;
      d3d12_shader_dxil_output_free(&out);
      return;
   }
   CHECK(out.reason[0] == '\0' && out.spirv != NULL);
   CHECK(out.stage == D3D12_DXIL_SHADER_HULL);
   CHECK(!out.unsupported);
   CHECK(out.entry_point != NULL && out.entry_point[0] == '\0');
   CHECK(spirv_has_execution_model(out.spirv, out.spirv_size,
                                   SPIRV_EXEC_MODEL_TESS_CONTROL));
   CHECK(spirv_has_string(out.spirv, out.spirv_size,
                          D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT));
   CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                              SPIRV_DECORATION_BUILTIN,
                              SPIRV_BUILTIN_INVOCATION_ID));
   CHECK(offset == 1);
   CHECK(out.tess.stage == D3D12_TESS_STAGE_HULL);
   CHECK(out.tess.domain == D3D12_TESS_DOMAIN_QUAD);
   CHECK(out.tess.partitioning == D3D12_TESS_PARTITIONING_INTEGER);
   CHECK(out.tess.output == D3D12_TESS_OUTPUT_TRIANGLE_CW);
   CHECK(out.tess.output_control_points == 4);
   CHECK(out.tess.input_control_points == 4);
   /* 翻译成功时不写错误行。 */
   CHECK(sink_count("get result failed") == 0);
   printf("gfx hull %s: entry='' offset=%u in=%u out=%u spirv=%u\n", e->name,
          offset, out.tess.input_control_points,
          out.tess.output_control_points, (unsigned)out.spirv_size);
   d3d12_shader_dxil_output_free(&out);
}

/* 视口号与层号译出的 SPIR-V 能力：几何段的输出只加 MultiViewport（执行模型本身的
 * Geometry 仍然声明），顶点段的输出另加 ShaderViewportIndexLayerEXT，像素段的输入
 * 按平直插值、只加 Geometry（层号）或 MultiViewport（视口号）。实际清单打进日志。 */
static void
case_gfx_viewport_caps(void)
{
   static const struct {
      enum d3d12_dxil_corpus_id id;
      int geometry;      /* 1 必须出现，0 必须不出现，-1 不查 */
      int multi_viewport;
      int viewport_layer;
   } cases[] = {
      { D3D12_DXIL_CORPUS_GFX_GS_VIEWPORT, -1, 1, 0 },
      { D3D12_DXIL_CORPUS_GFX_VS_VIEWPORT, -1, 1, 1 },
      { D3D12_DXIL_CORPUS_GFX_VS_LAYER, 1, -1, 1 },
      { D3D12_DXIL_CORPUS_GFX_PS_VAI, -1, 1, -1 },
      { D3D12_DXIL_CORPUS_GFX_PS_RTAI, 1, -1, -1 },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[cases[i].id];
      struct d3d12_shader_dxil_output out;
      char list[128];

      sink_reset();
      if (!gfx_translate(e, NULL, &out))
         continue;
      spirv_capability_list(out.spirv, out.spirv_size, list, sizeof(list));
      if (cases[i].geometry >= 0)
         CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                    SPIRV_CAP_GEOMETRY) ==
               (cases[i].geometry != 0));
      if (cases[i].multi_viewport >= 0)
         CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                    SPIRV_CAP_MULTI_VIEWPORT) ==
               (cases[i].multi_viewport != 0));
      if (cases[i].viewport_layer >= 0)
         CHECK(spirv_has_capability(
                  out.spirv, out.spirv_size,
                  SPIRV_CAP_SHADER_VIEWPORT_INDEX_LAYER) ==
               (cases[i].viewport_layer != 0));
      printf("gfx viewport caps %s: %s\n", e->name, list);
      d3d12_shader_dxil_output_free(&out);
   }
}

/* 不是像素、顶点与几何的阶段不归本段：计算语料交给图形入口时拒绝，
 * unsupported 置真。 */
static void
case_gfx_stage_kind(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_shader_dxil_output out;
   struct d3d12_dxil_program prog;
   const char *reason;

   CHECK(gfx_read(cs, &prog));
   sink_reset();
   reason = d3d12_shader_dxil_translate_gfx(&prog, NULL, false, 0u, &out);
   CHECK(reason != NULL && reason == out.reason && out.unsupported);
   CHECK(reason != NULL && strstr(reason, "kind=5") != NULL);
   CHECK(out.spirv == NULL && out.entry_point == NULL);
   printf("gfx reject: cs_empty -> stage kind=5\n");
   d3d12_shader_dxil_output_free(&out);
}

static void
case_resources(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   const struct d3d12_root_signature *root;
   const struct d3d12_dxil_corpus_entry *uav =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW];
   const struct d3d12_dxil_corpus_entry *cbv =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CBV];
   const struct d3d12_dxil_corpus_entry *constants =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_CONSTANTS];
   const struct d3d12_dxil_corpus_entry *structured =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED];
   const struct d3d12_dxil_corpus_entry *raw =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_RAW];
   const struct d3d12_dxil_corpus_entry *typed =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_TYPED];
   const struct d3d12_dxil_corpus_entry *unbounded =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_UNBOUNDED];

   /* 根 UAV：cs_root_uav_raw 写 u0。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   expect_success("cs_root_uav_raw", uav, other_hash, root, "main", NULL);
   destroy_root_signature();

   /* 根 CBV 加根 UAV：cs_root_cbv 读 b0、写 u0。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_CBV, 0, 0);
   root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 2);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   expect_success("cs_root_cbv", cbv, other_hash, root, "main", NULL);
   destroy_root_signature();

   /* 根常量加根 UAV：cs_root_constants 读 b0 的四个字、写 u0。 */
   root_constants_param(&params[0], 0, 0, 4);
   root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 2);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   expect_success("cs_root_constants", constants, other_hash, root, "main",
                  NULL);
   destroy_root_signature();

   /* 表里的结构化 SRV t0 与原始 UAV u0：一张表两个范围。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   table_param(&params[0], ranges, 2);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   expect_success("cs_table_structured", structured, other_hash, root, "main",
                  NULL);
   destroy_root_signature();

   /* 表里的原始 UAV u0。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   table_param(&params[0], ranges, 1);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   expect_success("cs_table_raw", raw, other_hash, root, "main", NULL);
   destroy_root_signature();

   /* 表里的类型化 UAV u0。 */
   table_param(&params[0], ranges, 1);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   expect_success("cs_table_typed", typed, other_hash, root, "main", NULL);
   destroy_root_signature();

   /* space0 的原始 UAV u0 与 space1 的无界 SRV t0；无界范围排在最后，
    * 表内起点才能累加。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 1,
              D3D12_RSIG_APPEND);
   table_param(&params[0], ranges, 2);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   expect_success("cs_table_unbounded", unbounded, other_hash, root, "main",
                  NULL);
   destroy_root_signature();

   /* 同一个着色器配空根签名：没有任何根参数覆盖 u0，翻译失败，原因写出
    * 种类、空间与寄存器。 */
   board_empty_args(&rs, &args);
   sink_reset();
   root = create_rs(&args);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   sink_reset();
   expect_reject("cs_root_uav_raw-empty-rs", uav, root, "class=UAV",
                 "space=0, register=0");
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);
}

static void
case_parse_fail(void)
{
   const struct d3d12_dxil_corpus_entry *cs_empty =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   unsigned char *extra = NULL;
   const char *reason;

   /* 位码在魔数之后被改乱时，翻译库的解码器会断言并退出进程。
    * 在合法位码末尾多一个字节时，顶层块能读完，解析因流没有结束而返回失败。 */
   reason = d3d12_dxil_program_read(cs_empty->code, cs_empty->size,
                                    D3D12_DXIL_SHADER_COMPUTE, board_hash,
                                    &prog);
   CHECK(reason == NULL);
   if (reason != NULL || prog.bitcode_size == 0)
      return;
   extra = malloc(prog.bitcode_size + 1);
   CHECK(extra != NULL);
   if (extra == NULL)
      return;
   memcpy(extra, prog.bitcode, prog.bitcode_size);
   extra[prog.bitcode_size] = 0;
   prog.bitcode = extra;
   prog.bitcode_size += 1;
   sink_reset();
   reason = d3d12_shader_dxil_translate(&prog, NULL, &out);
   if (reason == NULL || out.spirv != NULL || !sink_contains("parse failed") ||
       !sink_contains(board_hash_hex)) {
      fprintf(stderr, "FAIL corrupt bitcode: %s\n%s",
              reason != NULL ? reason : "(null)", sink_buf);
      fails++;
   }
   d3d12_shader_dxil_output_free(&out);
   free(extra);
   printf("trailing byte: parse failed\n");

   sink_reset();
   reason = d3d12_shader_dxil_translate(NULL, NULL, &out);
   CHECK(reason != NULL && strstr(reason, "program=NULL") != NULL);
   CHECK(sink_contains("program=NULL"));

   sink_reset();
   reason = d3d12_dxil_program_read(NULL, 0, D3D12_DXIL_SHADER_COMPUTE,
                                    board_hash, &prog);
   CHECK(reason != NULL);
   reason = d3d12_shader_dxil_translate(&prog, NULL, &out);
   CHECK(reason != NULL && strstr(reason, "already rejected") != NULL);
   CHECK(out.spirv == NULL);
   d3d12_shader_dxil_output_free(&out);
}

/* 调试转储目录：相对当前工作目录，只在这组落盘用例里用。 */
#define DUMP_DIR "d12_dxil_dump"

static int
ensure_dump_dir(void)
{
   CreateDirectoryA(DUMP_DIR, NULL);
   return 1;
}

static int
read_file(const char *path, unsigned char *buf, size_t cap, size_t *got)
{
   HANDLE file;
   LARGE_INTEGER sz;
   DWORD n = 0;

   file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL, NULL);
   if (file == INVALID_HANDLE_VALUE)
      return 0;
   if (!GetFileSizeEx(file, &sz) || sz.QuadPart < 0 ||
       (unsigned long long)sz.QuadPart > cap) {
      CloseHandle(file);
      return 0;
   }
   if (sz.QuadPart > 0 &&
       (!ReadFile(file, buf, (DWORD)sz.QuadPart, &n, NULL) ||
        n != (DWORD)sz.QuadPart)) {
      CloseHandle(file);
      return 0;
   }
   CloseHandle(file);
   *got = n;
   return 1;
}

static void
side_file(char *path, size_t cap, const char *hash_hex, const char *ext)
{
   char suffix[48];

   snprintf(suffix, sizeof(suffix), "%s.%s", hash_hex, ext);
   CHECK(d3d12_log_side_path(path, cap, suffix) > 0);
}

static void
case_dump(void)
{
   const struct d3d12_dxil_corpus_entry *cs_empty =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   const struct d3d12_dxil_corpus_entry *uav =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW];
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   char board_dxil[MAX_PATH];
   char board_spv[MAX_PATH];
   char uav_dxil[MAX_PATH];
   char uav_spv[MAX_PATH];
   static unsigned char filebuf[256 * 1024];
   size_t got = 0;
   const char *bad_values[] = { "0", "11", "true", "1 ", NULL };
   unsigned i;

   memset(&out, 0, sizeof(out));
   ensure_dump_dir();
   d3d12_log_set_test_side_dir(DUMP_DIR);
   side_file(board_dxil, sizeof(board_dxil), board_hash_hex, "dxil");
   side_file(board_spv, sizeof(board_spv), board_hash_hex, "spv");
   DeleteFileA(board_dxil);
   DeleteFileA(board_spv);

   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", "1");
   sink_reset();
   expect_success("cs_empty-dump", cs_empty, board_hash, NULL, "main", &out);
   CHECK(sink_contains("DXIL program written to"));
   CHECK(sink_contains("SPIR-V written to"));
   CHECK(read_file(board_dxil, filebuf, sizeof(filebuf), &got));
   CHECK(got == cs_empty->size);
   CHECK(got == 888);
   if (got == cs_empty->size)
      CHECK(memcmp(filebuf, cs_empty->code, cs_empty->size) == 0);
   if (out.spirv != NULL) {
      CHECK(read_file(board_spv, filebuf, sizeof(filebuf), &got));
      CHECK(got == out.spirv_size);
      if (got == out.spirv_size)
         CHECK(memcmp(filebuf, out.spirv, got) == 0);
   }
   d3d12_shader_dxil_output_free(&out);
   DeleteFileA(board_dxil);
   DeleteFileA(board_spv);

   side_file(uav_dxil, sizeof(uav_dxil), "1032547698badcfe0123456789abcdef",
             "dxil");
   side_file(uav_spv, sizeof(uav_spv), "1032547698badcfe0123456789abcdef",
             "spv");
   DeleteFileA(uav_dxil);
   DeleteFileA(uav_spv);
   sink_reset();
   CHECK(d3d12_dxil_program_read(uav->code, uav->size, D3D12_DXIL_SHADER_COMPUTE,
                                 other_hash, &prog) == NULL);
   CHECK(d3d12_shader_dxil_translate(&prog, NULL, &out) != NULL);
   CHECK(sink_contains("DXIL program written to"));
   CHECK(sink_contains("SPIR-V not written"));
   CHECK(read_file(uav_dxil, filebuf, sizeof(filebuf), &got));
   CHECK(got == uav->size);
   if (got == uav->size)
      CHECK(memcmp(filebuf, uav->code, uav->size) == 0);
   CHECK(GetFileAttributesA(uav_spv) == INVALID_FILE_ATTRIBUTES);
   d3d12_shader_dxil_output_free(&out);
   DeleteFileA(uav_dxil);

   for (i = 0; i < sizeof(bad_values) / sizeof(bad_values[0]); i++) {
      SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", bad_values[i]);
      DeleteFileA(board_dxil);
      sink_reset();
      expect_success("cs_empty-dump-off", cs_empty, board_hash, NULL, "main",
                     NULL);
      CHECK(!sink_contains("DXIL program written to"));
      CHECK(GetFileAttributesA(board_dxil) == INVALID_FILE_ATTRIBUTES);
   }
   d3d12_log_set_test_side_dir(NULL);
   printf("dump: dxil matches program bytes, other values do not write\n");
}

struct thread_job {
   int fails;
   void *spirv;
   size_t size;
};

/* 两个线程共用的根签名（根 UAV u0），翻译期间只读。 */
static const struct d3d12_root_signature *thread_rs;

static DWORD WINAPI
translate_uav_thread(void *param)
{
   struct thread_job *job = param;
   struct d3d12_shader_dxil_output first;
   const struct d3d12_dxil_corpus_entry *e =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW];
   unsigned i;
   int have = 0;

   memset(&first, 0, sizeof(first));
   for (i = 0; i < 50; i++) {
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      const char *reason;

      reason = d3d12_dxil_program_read(e->code, e->size,
                                       D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                       &prog);
      if (reason != NULL) {
         job->fails++;
         break;
      }
      reason = d3d12_shader_dxil_translate(&prog, thread_rs, &out);
      if (reason != NULL || out.spirv == NULL || out.spirv_size == 0 ||
          out.entry_point == NULL || strcmp(out.entry_point, "main") != 0 ||
          out.workgroup_x != e->workgroup_x ||
          out.workgroup_y != e->workgroup_y ||
          out.workgroup_z != e->workgroup_z) {
         job->fails++;
         d3d12_shader_dxil_output_free(&out);
         break;
      }
      if (!have) {
         first = out;
         have = 1;
         continue;
      }
      if (out.spirv_size != first.spirv_size ||
          memcmp(out.spirv, first.spirv, first.spirv_size) != 0)
         job->fails++;
      d3d12_shader_dxil_output_free(&out);
   }
   if (have) {
      job->spirv = first.spirv;
      job->size = first.spirv_size;
      first.spirv = NULL;
      d3d12_shader_dxil_output_free(&first);
   }
   return 0;
}

static void
case_threads(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 param;
   struct thread_job jobs[2];
   HANDLE threads[2];
   DWORD i;

   root_descriptor_param(&param, D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   thread_rs = create_rs_from_params(&param, 1);
   CHECK(thread_rs != NULL);
   if (thread_rs == NULL)
      return;

   memset(jobs, 0, sizeof(jobs));
   d3d12_log_set_sink(NULL, NULL);
   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", NULL);
   for (i = 0; i < 2; i++) {
      threads[i] = CreateThread(NULL, 0, translate_uav_thread, &jobs[i], 0,
                                NULL);
      CHECK(threads[i] != NULL);
   }
   if (threads[0] != NULL && threads[1] != NULL) {
      DWORD wait = WaitForMultipleObjects(2, threads, TRUE, 120000);

      CHECK(wait == WAIT_OBJECT_0);
   }
   for (i = 0; i < 2; i++) {
      if (threads[i] != NULL)
         CloseHandle(threads[i]);
      CHECK(jobs[i].fails == 0);
      CHECK(jobs[i].spirv != NULL && jobs[i].size >= 20);
   }
   if (jobs[0].spirv != NULL && jobs[1].spirv != NULL) {
      CHECK(jobs[0].size == jobs[1].size);
      CHECK(memcmp(jobs[0].spirv, jobs[1].spirv, jobs[0].size) == 0);
   }
   free(jobs[0].spirv);
   free(jobs[1].spirv);
   d3d12_log_set_sink(sink_collect, NULL);
   thread_rs = NULL;
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);
   printf("threads: 2 x 50 cs_root_uav_raw, spirv identical\n");
}

/* 资源个数：翻译时四个回调在映射成功时按类别累计，结果的 srv、uav、cbv、
 * sampler 与 uav_counter 与语料表一致（计算语料与五份带资源的图形语料）。同一
 * 份带资源的程序配空根签名时翻译拒绝，原因写出类别、种类、空间与寄存器，个数
 * 全为 0。 */
static void
case_resource_counts(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[4];
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   const struct d3d12_root_signature *root;
   const struct d3d12_root_signature *empty;
   unsigned with_resources = 0;
   unsigned i;

   /* 一张表覆盖语料的全部资源：space0 的 SRV、UAV、CBV 各 4 个寄存器，外加
    * space1 的无界 SRV。语料的资源都在这些范围内。cs_static_sample 的采样器
    * s0 由一个静态采样器覆盖（先于表匹配，进第 3 套的绑定 0）；其余语料没有
    * 采样器，多出的静态采样器不影响它们。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   range_init(&ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 1,
              D3D12_RSIG_APPEND);
   range_init(&ranges[3], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 4);
   table_param(&params[0], ranges, 4);
   {
      static const D3D12DDI_STATIC_SAMPLER_0100 static_sampler = {
         .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT,
         .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
         .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
         .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
         .MaxAnisotropy = 1,
         .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER,
         .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
         .MinLOD = 0.0f,
         .MaxLOD = 3.402823466e+38f,
         .ShaderRegister = 0,
         .RegisterSpace = 0,
         .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
         .Flags = D3D12DDI_SAMPLER_FLAG_NONE,
      };

      sink_reset();
      root = create_rs_full(params, 1, &static_sampler, 1);
   }
   CHECK(root != NULL);
   if (root == NULL)
      return;

   for (i = 0; i < D3D12_DXIL_CORPUS_COUNT; i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[i];
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      const char *reason;
      unsigned srv = e->srv_structured + e->srv;
      unsigned uav = e->uav_raw + e->uav_structured + e->uav_typed;

      /* 计算语料按计算阶段核对根签名；图形语料在下面按各自的阶段核对。
       * 着色器模型 6.x 的语料（名字以 sm6 开头）在 sm6 与 sm6x 的各节里带着设备
       * 能力翻译并核个数（sm6_wavesize32 按波大小要求拒绝，译不出）。 */
      if (e->kind != D3D12_DXIL_SHADER_COMPUTE)
         continue;
      if (strncmp(e->name, "sm6", 3) == 0)
         continue;
      sink_reset();
      reason = d3d12_dxil_program_read(e->code, e->size,
                                       D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                       &prog);
      CHECK(reason == NULL);
      if (reason != NULL)
         continue;
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate(&prog, root, &out);
      if (reason != NULL || out.srv != srv || out.uav != uav ||
          out.cbv != e->cbv || out.sampler != e->sampler ||
          out.uav_counter != e->uav_counter) {
         fprintf(stderr,
                 "FAIL counts %s: %s srv=%u uav=%u cbv=%u sampler=%u "
                 "counter=%u, want srv=%u uav=%u cbv=%u sampler=%u "
                 "counter=%u\n",
                 e->name, reason != NULL ? reason : "(null)", out.srv,
                 out.uav, out.cbv, out.sampler, out.uav_counter, srv, uav,
                 e->cbv, e->sampler, e->uav_counter);
         fails++;
      }
      d3d12_shader_dxil_output_free(&out);
      if (srv + uav + e->cbv > 0)
         with_resources++;
   }
   printf("resource counts: %u programs with resources, counts match the "
          "corpus table\n", with_resources);
   destroy_root_signature();

   /* 图形语料按各自的阶段：覆盖五份带资源的顶点与像素着色器的根签名逐份核对
    * 个数（顶点读 CBV 一份、像素的 CBV、SRV、UAV、SRV 加采样器各一份）。映射
    * 按阶段过滤可见性：全为 ALL 的根参数对各阶段可见。 */
   {
      static const struct {
         enum d3d12_dxil_corpus_id id;
         unsigned srv;
         unsigned uav;
         unsigned cbv;
         unsigned sampler;
      } gfx_entries[] = {
         { D3D12_DXIL_CORPUS_GFX_VS_CBV, 0, 0, 1, 0 },
         { D3D12_DXIL_CORPUS_GFX_PS_CBV, 0, 0, 1, 0 },
         { D3D12_DXIL_CORPUS_GFX_PS_SRV, 1, 0, 0, 0 },
         { D3D12_DXIL_CORPUS_GFX_PS_UAV, 0, 1, 0, 0 },
         { D3D12_DXIL_CORPUS_GFX_PS_SAMPLER, 1, 0, 0, 1 },
      };
      D3D12DDI_ROOT_PARAMETER_0013 gfx_params[2];
      D3D12DDI_DESCRIPTOR_RANGE_0013 gfx_ranges_view[2];
      D3D12DDI_DESCRIPTOR_RANGE_0013 gfx_ranges_sampler[2];
      const struct d3d12_root_signature *gfx_root;
      unsigned i;

      /* 一张视图表（SRV、UAV 各覆盖 t/u 0～3）加一张表（采样器与 CBV 覆盖
       * s/b 0～3）。两个表参数都是 ALL；创建在返回之前复制范围，两张表各用
       * 各的数组。 */
      range_init(&gfx_ranges_view[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0,
                 4);
      range_init(&gfx_ranges_view[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0,
                 4);
      table_param(&gfx_params[0], gfx_ranges_view, 2);
      range_init(&gfx_ranges_sampler[0],
                 D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 0, 4);
      range_init(&gfx_ranges_sampler[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0,
                 0, 4);
      table_param(&gfx_params[1], gfx_ranges_sampler, 2);
      sink_reset();
      gfx_root = create_rs_from_params(gfx_params, 2);
      CHECK(gfx_root != NULL);
      if (gfx_root != NULL) {
         for (i = 0; i < sizeof(gfx_entries) / sizeof(gfx_entries[0]); i++) {
            const struct d3d12_dxil_corpus_entry *e =
               &d3d12_dxil_corpus[gfx_entries[i].id];
            struct d3d12_dxil_program prog;
            struct d3d12_shader_dxil_output out;
            const char *why;

            sink_reset();
            CHECK(gfx_read(e, &prog));
            memset(&out, 0, sizeof(out));
            why = d3d12_shader_dxil_translate_gfx(&prog, gfx_root, false, 0u,
                                                  &out);
            if (why != NULL || out.srv != gfx_entries[i].srv ||
                out.uav != gfx_entries[i].uav ||
                out.cbv != gfx_entries[i].cbv ||
                out.sampler != gfx_entries[i].sampler) {
               fprintf(stderr,
                       "FAIL gfx counts %s: %s srv=%u uav=%u cbv=%u "
                       "sampler=%u, want srv=%u uav=%u cbv=%u sampler=%u\n",
                       e->name, why != NULL ? why : "(null)", out.srv,
                       out.uav, out.cbv, out.sampler, gfx_entries[i].srv,
                       gfx_entries[i].uav, gfx_entries[i].cbv,
                       gfx_entries[i].sampler);
               fails++;
            }
            d3d12_shader_dxil_output_free(&out);
         }
         printf("resource counts: %u graphics programs counted by stage\n",
                (unsigned)(sizeof(gfx_entries) / sizeof(gfx_entries[0])));
         destroy_root_signature();
      }
   }

   /* 同一份带资源的程序配空根签名：翻译拒绝，个数全为 0，原因写出类别、种类、
    * 空间与寄存器。 */
   board_empty_args(&rs, &args);
   sink_reset();
   empty = create_rs(&args);
   CHECK(empty != NULL);
   if (empty != NULL) {
      const struct d3d12_dxil_corpus_entry *uav =
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_ROOT_UAV_RAW];
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      const char *reason;

      CHECK(d3d12_dxil_program_read(uav->code, uav->size,
                                    D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                    &prog) == NULL);
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate(&prog, empty, &out);
      CHECK(reason != NULL && reason == out.reason);
      CHECK(reason != NULL && strstr(reason, "class=UAV") != NULL);
      CHECK(reason != NULL && strstr(reason, "kind=11 (RAW_BUFFER)") != NULL);
      CHECK(reason != NULL && strstr(reason, "space=0, register=0") != NULL);
      CHECK(reason != NULL &&
            strstr(reason, "no root parameter covers it") != NULL);
      CHECK(out.srv == 0 && out.uav == 0 && out.cbv == 0 && out.sampler == 0 &&
            out.uav_counter == 0);
      CHECK(out.spirv == NULL);
      d3d12_shader_dxil_output_free(&out);
      printf("resource counts: cs_root_uav_raw with the empty root signature "
             "rejected, counts 0\n");
   }
   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);
}

/* 着色器模型 6.x 的翻译选项：原生 16 位、8 位点积与反规格化保留三项按设备上判定
 * 的着色器能力打开。能力取假后端的缺省值（等于按架构 10 的表值：三项原生 16 位、
 * shaderIntegerDotProduct 与两项 FP32 反规格化属性都为真）。选项号是翻译库的
 * dxil_spv_option 取值：16 原生 16 位、17 8 位点积、26 反规格化保留。
 *
 * 选项加在转换之前、由翻译库读走，翻译结果里看不出来：带 16 位运算的语料在选项
 * 打开与关闭两种情况下都发 Float16 能力（dxc 在 SM 6.2 的 -enable-16bit-types 下
 * 已声明原生 16 位运算），所以按选项号核（d3d12_shader_dxil_option_added_for_test）。 */
static void
case_sm6_options(void)
{
   const unsigned opt_native_16bit = 16;
   const unsigned opt_i8_dot = 17;
   const unsigned opt_denorm = 26;
   const struct d3d12_dxil_corpus_entry *fp16 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM6_FP16];
   const struct d3d12_dxil_corpus_entry *dot =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM6_DOT4ADD];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   const struct d3d12_root_signature *root;
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   /* 缺省能力的三项与两项属性都为真：这是假后端按架构 10 的表值交出的取值。 */
   CHECK(caps.shader_float16 && caps.shader_int16 &&
         caps.storage_buffer_16bit_access);
   CHECK(caps.shader_integer_dot_product && caps.shader_denorm_preserve_float32);

   /* 两份语料都写 u0：一个根 UAV 覆盖它们。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   sink_reset();
   CHECK(d3d12_dxil_program_read(fp16->code, fp16->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);

   /* 能力全真：原生 16 位与反规格化保留两项都加。 */
   d3d12_shader_dxil_record_options_for_test(true);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.uav == 1 && out.srv == 0 && out.cbv == 0 && out.sampler == 0);
   CHECK(d3d12_shader_dxil_option_added_for_test(opt_native_16bit));
   CHECK(d3d12_shader_dxil_option_added_for_test(opt_denorm));
   d3d12_shader_dxil_output_free(&out);

   /* shaderFloat16 置假：不加原生 16 位一项，翻译成功（翻译库把 16 位运算放宽到
    * 32 位），反规格化保留不受影响。 */
   caps.shader_float16 = false;
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!d3d12_shader_dxil_option_added_for_test(opt_native_16bit));
   CHECK(d3d12_shader_dxil_option_added_for_test(opt_denorm));
   d3d12_shader_dxil_output_free(&out);
   printf("sm6 options: float16 on adds native 16-bit, off does not\n");

   /* 8 位点积：shaderIntegerDotProduct 为真时加，为假时不加；两种都译得出。 */
   caps = d3d12_fake_backend_default_shader_caps();
   CHECK(d3d12_dxil_program_read(dot->code, dot->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(d3d12_shader_dxil_option_added_for_test(opt_i8_dot));
   d3d12_shader_dxil_output_free(&out);

   caps.shader_integer_dot_product = false;
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!d3d12_shader_dxil_option_added_for_test(opt_i8_dot));
   d3d12_shader_dxil_output_free(&out);

   /* 反规格化保留：shaderDenormPreserveFloat32 为假时不加。 */
   caps.shader_denorm_preserve_float32 = false;
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!d3d12_shader_dxil_option_added_for_test(opt_denorm));
   d3d12_shader_dxil_output_free(&out);

   /* 没有能力（结构为空）时三项都不加，语料仍然译出。 */
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate(&prog, root, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!d3d12_shader_dxil_option_added_for_test(opt_native_16bit));
   CHECK(!d3d12_shader_dxil_option_added_for_test(opt_i8_dot));
   CHECK(!d3d12_shader_dxil_option_added_for_test(opt_denorm));
   d3d12_shader_dxil_output_free(&out);

   d3d12_shader_dxil_record_options_for_test(false);
   destroy_root_signature();
   printf("sm6 options: dot product on adds the 8-bit dot option, off does "
          "not\n");
}

/* 计算着色器的波大小要求：GPU 的子组宽固定为 16。要求 16 的语料仍然译出；要求 32
 * 的被拒（调用方按翻译失败回 E_INVALIDARG），原因写出要求的取值与 GPU 的固定值，
 * 同一份程序译两次只写一行日志。 */
static void
case_sm6_wave_size(void)
{
   const struct d3d12_dxil_corpus_entry *wavesize16 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM6_WAVESIZE16];
   const struct d3d12_dxil_corpus_entry *wavesize32 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM6_WAVESIZE32];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   const struct d3d12_root_signature *root;
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;
   unsigned i;

   /* 两份语料都写 u0：一个根 UAV 覆盖它们。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   sink_reset();
   CHECK(d3d12_dxil_program_read(wavesize16->code, wavesize16->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(out.workgroup_x == 16 && out.workgroup_y == 1 &&
         out.workgroup_z == 1);
   CHECK(out.uav == 1 && out.srv == 0 && out.cbv == 0 && out.sampler == 0);
   d3d12_shader_dxil_output_free(&out);

   sink_reset();
   CHECK(d3d12_dxil_program_read(wavesize32->code, wavesize32->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   for (i = 0; i < 2; i++) {
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
      CHECK(reason != NULL && reason == out.reason && out.spirv == NULL &&
            out.entry_point == NULL);
      CHECK(reason != NULL && strstr(reason, "requires wave size 32") != NULL);
      CHECK(reason != NULL &&
            strstr(reason, "fixed wave size of 16") != NULL);
      CHECK(reason != NULL && sink_contains("wave size failed") &&
            sink_contains("1032547698badcfe0123456789abcdef"));
      d3d12_shader_dxil_output_free(&out);
   }
   CHECK(sink_count("requires wave size 32") == 1);
   destroy_root_signature();
   printf("sm6 wave size: 16 accepted, 32 rejected with one log line\n");
}

/* 波操作与四元组操作的全集（cs_wave_ops.hlsl 的五个入口，语料名与入口名相同）：
 * 五份都按内部设备的缺省能力翻译成功，译出的 SPIR-V 声明的能力与指令按元素类型
 * 逐项核对，再把每份声明的 OpCapability 与 OpExtension 写进日志。能力清单同时
 * 是 PanVK 能力检查放行的依据：清单里的能力都在内部设备启用，任一项缺项时
 * 编译入口拒绝该份（真后端的一项在编译单测里）。 */
static void
case_sm6_wave_corpus(void)
{
   static const struct {
      enum d3d12_dxil_corpus_id id;
      int vote;
      int ballot;
      int arithmetic;
      int fadd;
      int shuffle;
      int quad;
      int float16;
      int int16;
      int int64;
   } cases[] = {
      { D3D12_DXIL_CORPUS_SM6_WAVE_OPS32, 1, 1, 1, 1, 1, 0, 0, 0, 0 },
      { D3D12_DXIL_CORPUS_SM6_WAVE_OPS16, 1, 1, 1, 1, 1, 0, 1, 1, 0 },
      { D3D12_DXIL_CORPUS_SM6_WAVE_OPS64, 1, 1, 1, 0, 1, 0, 0, 0, 1 },
      { D3D12_DXIL_CORPUS_SM6_QUAD_OPS, 0, 0, 0, 0, 1, 1, 1, 1, 0 },
      { D3D12_DXIL_CORPUS_SM6_QUAD_OPS64, 0, 0, 0, 0, 1, 1, 0, 0, 1 },
   };
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   const struct d3d12_root_signature *root;
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   unsigned i;

   /* 五份都写 u0：一个根 UAV 覆盖它们。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   CHECK(caps.shader_subgroup_extended_types && caps.max_subgroup_size == 16);
   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[cases[i].id];
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output out;
      const char *reason;
      char cap_text[384];
      char ext_text[128];

      sink_reset();
      CHECK(d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                    other_hash, &prog) == NULL);
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
      CHECK(reason == NULL && out.spirv != NULL);
      if (reason != NULL || out.spirv == NULL) {
         d3d12_shader_dxil_output_free(&out);
         continue;
      }
      CHECK(out.workgroup_x == 8 && out.workgroup_y == 8 &&
            out.workgroup_z == 1);
      CHECK(out.uav == 1 && out.srv == 0 && out.cbv == 0 && out.sampler == 0);

      CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                 SPIRV_CAP_GROUP_NON_UNIFORM));
      CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                 SPIRV_CAP_GROUP_NON_UNIFORM_VOTE) ==
            cases[i].vote);
      CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                 SPIRV_CAP_GROUP_NON_UNIFORM_BALLOT) ==
            cases[i].ballot);
      CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                 SPIRV_CAP_GROUP_NON_UNIFORM_ARITHMETIC) ==
            cases[i].arithmetic);
      CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                 SPIRV_CAP_GROUP_NON_UNIFORM_SHUFFLE) ==
            cases[i].shuffle);
      CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                 SPIRV_CAP_GROUP_NON_UNIFORM_QUAD) ==
            cases[i].quad);
      CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                                 SPIRV_CAP_FLOAT16) == cases[i].float16);
      CHECK(spirv_has_capability(out.spirv, out.spirv_size, SPIRV_CAP_INT16) ==
            cases[i].int16);
      CHECK(spirv_has_capability(out.spirv, out.spirv_size, SPIRV_CAP_INT64) ==
            cases[i].int64);

      /* 指令：算术与表决（波操作）、常量下标的广播与变量下标的洗牌、四元组的
       * 广播与洗牌（四元组读）。 */
      if (cases[i].arithmetic) {
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                                SPIRV_OP_GROUP_NON_UNIFORM_IADD));
      }
      if (cases[i].fadd) {
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                                SPIRV_OP_GROUP_NON_UNIFORM_FADD));
      }
      if (cases[i].vote) {
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                                SPIRV_OP_GROUP_NON_UNIFORM_ALL));
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                                SPIRV_OP_GROUP_NON_UNIFORM_ANY));
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                                SPIRV_OP_GROUP_NON_UNIFORM_ALL_EQUAL));
      }
      if (cases[i].ballot) {
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                                SPIRV_OP_GROUP_NON_UNIFORM_BALLOT));
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                                SPIRV_OP_GROUP_NON_UNIFORM_BROADCAST));
      }
      CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                             SPIRV_OP_GROUP_NON_UNIFORM_SHUFFLE));
      if (cases[i].quad) {
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                                SPIRV_OP_GROUP_NON_UNIFORM_QUAD_BROADCAST));
         CHECK(spirv_has_opcode(out.spirv, out.spirv_size,
                                SPIRV_OP_GROUP_NON_UNIFORM_QUAD_SWAP));
      }

      spirv_capability_list(out.spirv, out.spirv_size, cap_text,
                            sizeof(cap_text));
      spirv_extension_list(out.spirv, out.spirv_size, ext_text,
                           sizeof(ext_text));
      printf("wave caps: %s: %s ext: %s\n", e->name, cap_text,
             ext_text[0] != '\0' ? ext_text : "none");
      d3d12_shader_dxil_output_free(&out);
   }
   destroy_root_signature();
   printf("sm6 wave corpus: five entries translated, capabilities listed\n");
}

/* 计算导数的翻译选项（cs_6_6 的三份语料）：SPIR-V 能力的数值取
 * subprojects/dxil-spirv/third_party/spirv-headers 的 spirv.hpp。线性组与四元组
 * 组两项能力决定扩展与执行方式；两项都为假时翻译库把求导改写成四元组读；
 * 工作组线程数不是 4 的倍数的一份按假导数处理，不发扩展与执行方式。 */
#define SPIRV_CAP_COMPUTE_DERIV_QUADS 5288u
#define SPIRV_CAP_COMPUTE_DERIV_LINEAR 5350u
#define SPIRV_EXEC_DERIV_QUADS 5289u
#define SPIRV_EXEC_DERIV_LINEAR 5290u
#define SPIRV_CAP_GROUP_NON_UNIFORM_QUAD 68u

static void
case_sm6_compute_derivatives(void)
{
   const struct d3d12_dxil_corpus_entry *d1 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM66_DERIV_1D];
   const struct d3d12_dxil_corpus_entry *d2 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM66_DERIV_2D];
   const struct d3d12_dxil_corpus_entry *odd =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM66_DERIV_ODD];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[2];
   /* sm66_deriv_2d 读 t0 与 s0：一张表加一个静态采样器覆盖它；
    * sm66_deriv_1d 与 sm66_deriv_odd 只写 u0。 */
   static const D3D12DDI_STATIC_SAMPLER_0100 static_sampler = {
      .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT,
      .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .MaxAnisotropy = 1,
      .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER,
      .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
      .MinLOD = 0.0f,
      .MaxLOD = 3.402823466e+38f,
      .ShaderRegister = 0,
      .RegisterSpace = 0,
      .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .Flags = D3D12DDI_SAMPLER_FLAG_NONE,
   };
   const struct d3d12_root_signature *root;
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   /* 假后端按架构 10 交出的两项能力都为真。 */
   CHECK(caps.compute_derivative_group_linear &&
         caps.compute_derivative_group_quads);

   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
   table_param(&params[0], ranges, 2);
   sink_reset();
   root = create_rs_full(params, 1, &static_sampler, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   /* 一维工作组：KHR 扩展与线性组，NV 扩展不出现。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(d1->code, d1->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(spirv_has_string(out.spirv, out.spirv_size,
                          "SPV_KHR_compute_shader_derivatives"));
   CHECK(!spirv_has_string(out.spirv, out.spirv_size,
                           "SPV_NV_compute_shader_derivatives"));
   CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                              SPIRV_CAP_COMPUTE_DERIV_LINEAR));
   CHECK(spirv_has_execution_mode(out.spirv, out.spirv_size,
                                  SPIRV_EXEC_DERIV_LINEAR));
   CHECK(out.workgroup_x == 64 && out.workgroup_y == 1 && out.workgroup_z == 1);
   d3d12_shader_dxil_output_free(&out);

   /* 二维工作组、四元组能力为真：四元组执行方式，工作组仍是 8x8x1。 */
   CHECK(d3d12_dxil_program_read(d2->code, d2->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                              SPIRV_CAP_COMPUTE_DERIV_QUADS));
   CHECK(spirv_has_execution_mode(out.spirv, out.spirv_size,
                                  SPIRV_EXEC_DERIV_QUADS));
   CHECK(!spirv_has_execution_mode(out.spirv, out.spirv_size,
                                   SPIRV_EXEC_DERIV_LINEAR));
   CHECK(out.workgroup_x == 8 && out.workgroup_y == 8 && out.workgroup_z == 1);
   d3d12_shader_dxil_output_free(&out);

   /* 四元组能力为假：翻译库把工作组重排成 x 乘 2、y 除 2，按线性组发出。 */
   caps.compute_derivative_group_quads = false;
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                              SPIRV_CAP_COMPUTE_DERIV_LINEAR));
   CHECK(spirv_has_execution_mode(out.spirv, out.spirv_size,
                                  SPIRV_EXEC_DERIV_LINEAR));
   CHECK(out.workgroup_x == 16 && out.workgroup_y == 4 && out.workgroup_z == 1);
   d3d12_shader_dxil_output_free(&out);

   /* 线性组能力为假：两个计算导数扩展都不发，求导走四元组读的回退。 */
   caps = d3d12_fake_backend_default_shader_caps();
   caps.compute_derivative_group_linear = false;
   CHECK(d3d12_dxil_program_read(d1->code, d1->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!spirv_has_string(out.spirv, out.spirv_size,
                           "SPV_KHR_compute_shader_derivatives"));
   CHECK(!spirv_has_string(out.spirv, out.spirv_size,
                           "SPV_NV_compute_shader_derivatives"));
   CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                              SPIRV_CAP_GROUP_NON_UNIFORM_QUAD));
   CHECK(!spirv_has_execution_mode(out.spirv, out.spirv_size,
                                   SPIRV_EXEC_DERIV_LINEAR));
   CHECK(out.workgroup_x == 64 && out.workgroup_y == 1 && out.workgroup_z == 1);
   d3d12_shader_dxil_output_free(&out);

   /* 线程数不是 4 的倍数：线性能力为真也不发扩展与执行方式（假导数）。 */
   caps = d3d12_fake_backend_default_shader_caps();
   CHECK(d3d12_dxil_program_read(odd->code, odd->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!spirv_has_string(out.spirv, out.spirv_size,
                           "SPV_KHR_compute_shader_derivatives"));
   CHECK(!spirv_has_string(out.spirv, out.spirv_size,
                           "SPV_NV_compute_shader_derivatives"));
   CHECK(!spirv_has_execution_mode(out.spirv, out.spirv_size,
                                   SPIRV_EXEC_DERIV_LINEAR));
   CHECK(!spirv_has_execution_mode(out.spirv, out.spirv_size,
                                   SPIRV_EXEC_DERIV_QUADS));
   CHECK(out.workgroup_x == 3 && out.workgroup_y == 1 && out.workgroup_z == 1);
   d3d12_shader_dxil_output_free(&out);

   destroy_root_signature();
   printf("sm6 compute derivatives: linear, quads, synthesized 16x4 and dummy "
          "derivatives\n");
}

/* 四元组控制与最大重汇合（cs_6_7 的 QuadAny/QuadAll 与带
 * [WaveOpsIncludeHelperLanes] 的像素段）：两项能力为真时翻译库发出
 * SPV_KHR_quad_control 的原生表决与 MaximallyReconvergesKHR；为假时 QuadAny 退回
 * 用四元组广播拼出的辅助函数（OpFunctionCall）。 */
#define SPIRV_CAP_QUAD_CONTROL 5087u
#define SPIRV_OP_QUAD_ALL_KHR 5110u
#define SPIRV_OP_QUAD_ANY_KHR 5111u
#define SPIRV_OP_FUNCTION_CALL 57u
#define SPIRV_EXEC_QUAD_DERIVATIVES 5088u
#define SPIRV_EXEC_REQUIRE_FULL_QUADS 5089u
#define SPIRV_EXEC_MAXIMALLY_RECONVERGES 6023u

static void
case_sm67_quad_control(void)
{
   const struct d3d12_dxil_corpus_entry *vote =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_QUAD_VOTE];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_HELPER_PS];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   const struct d3d12_root_signature *root;
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   CHECK(caps.shader_quad_control && caps.shader_maximal_reconvergence);

   /* 计算语料写 u0：一个根 UAV 覆盖它；像素语料没有资源，交空根签名。 */
   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   /* 两项为真：原生四元组表决。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(vote->code, vote->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(spirv_has_string(out.spirv, out.spirv_size, "SPV_KHR_quad_control"));
   CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                              SPIRV_CAP_QUAD_CONTROL));
   CHECK(spirv_has_opcode(out.spirv, out.spirv_size, SPIRV_OP_QUAD_ANY_KHR));
   CHECK(spirv_has_opcode(out.spirv, out.spirv_size, SPIRV_OP_QUAD_ALL_KHR));
   d3d12_shader_dxil_output_free(&out);

   /* 两项为假：没有四元组控制扩展，QuadAny 走辅助函数。 */
   caps.shader_quad_control = false;
   caps.shader_maximal_reconvergence = false;
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!spirv_has_string(out.spirv, out.spirv_size, "SPV_KHR_quad_control"));
   CHECK(!spirv_has_opcode(out.spirv, out.spirv_size, SPIRV_OP_QUAD_ANY_KHR));
   CHECK(spirv_has_opcode(out.spirv, out.spirv_size, SPIRV_OP_FUNCTION_CALL));
   d3d12_shader_dxil_output_free(&out);
   destroy_root_signature();

   /* 像素段：QuadAny 让翻译库要完整四元组与四元组求导，
    * [WaveOpsIncludeHelperLanes] 让它要最大重汇合。 */
   caps = d3d12_fake_backend_default_shader_caps();
   CHECK(gfx_read(ps, &prog));
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, &caps, false, 0u,
                                                 NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(spirv_has_string(out.spirv, out.spirv_size, "SPV_KHR_quad_control"));
   CHECK(spirv_has_string(out.spirv, out.spirv_size,
                          "SPV_KHR_maximal_reconvergence"));
   CHECK(spirv_has_execution_mode(out.spirv, out.spirv_size,
                                  SPIRV_EXEC_REQUIRE_FULL_QUADS));
   CHECK(spirv_has_execution_mode(out.spirv, out.spirv_size,
                                  SPIRV_EXEC_QUAD_DERIVATIVES));
   CHECK(spirv_has_execution_mode(out.spirv, out.spirv_size,
                                  SPIRV_EXEC_MAXIMALLY_RECONVERGES));
   CHECK(spirv_has_opcode(out.spirv, out.spirv_size, SPIRV_OP_QUAD_ANY_KHR));
   d3d12_shader_dxil_output_free(&out);

   printf("sm67 quad control: native quad vote on, helper call off, fragment "
          "modes set\n");
}

/* 着色器模型 6.8 的起点顶点号与起点实例号（vs_6_8）：翻译库把它们译成
 * BaseVertex 与 BaseInstance 内建输入，模块声明 DrawParameters 能力。 */
#define SPIRV_BUILTIN_BASE_VERTEX 4424u
#define SPIRV_BUILTIN_BASE_INSTANCE 4425u
#define SPIRV_CAP_DRAW_PARAMETERS 4427u

static void
case_sm68_draw_parameters(void)
{
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM68_START_VS];
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   CHECK(caps.shader_draw_parameters);
   sink_reset();
   CHECK(gfx_read(vs, &prog));
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, &caps, false, 0u,
                                                 NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                              SPIRV_DECORATION_BUILTIN,
                              SPIRV_BUILTIN_BASE_VERTEX));
   CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                              SPIRV_DECORATION_BUILTIN,
                              SPIRV_BUILTIN_BASE_INSTANCE));
   CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                              SPIRV_CAP_DRAW_PARAMETERS));
   d3d12_shader_dxil_output_free(&out);
   printf("sm68 draw parameters: BaseVertex and BaseInstance, "
          "DrawParameters\n");
}

/* 扩展比较采样（cs_6_8）的 OpImageSampleDref* 指令：字布局是结果类型、结果、
 * 采样图像、坐标、比较值与 ImageOperands 掩码。前三条用 SampleCmpGrad 与
 * SampleCmpBias，带 Clamp 的一份另带 MinLod。 */
#define SPIRV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD 89u
#define SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD 90u
#define SPIRV_OP_IMAGE_SAMPLE_EXPLICIT_LOD 88u
#define SPIRV_OP_IMAGE_FETCH 95u
#define SPIRV_OP_IMAGE_GATHER 96u
#define SPIRV_OP_IMAGE_DREF_GATHER 97u
#define SPIRV_OP_BIT_FIELD_S_EXTRACT 202u
#define SPIRV_IMAGE_OPERAND_BIAS 0x1u
#define SPIRV_IMAGE_OPERAND_LOD 0x2u
#define SPIRV_IMAGE_OPERAND_GRAD 0x4u
#define SPIRV_IMAGE_OPERAND_CONST_OFFSET 0x8u
#define SPIRV_IMAGE_OPERAND_OFFSET 0x10u
#define SPIRV_IMAGE_OPERAND_CONST_OFFSETS 0x20u
#define SPIRV_IMAGE_OPERAND_SAMPLE 0x40u
#define SPIRV_IMAGE_OPERAND_MIN_LOD 0x80u
#define SPIRV_CAP_MIN_LOD 42u

/* ImageOperands 掩码在指令里的位置：带比较值的 OpImageSampleDref* 与 Gather 把掩码
 * 放在比较值或取值的分量之后（第 7 个字，i+6），其余图像取指令放在坐标之后（第 6
 * 个字，i+5）。 */
static size_t
spirv_image_mask_at(unsigned opcode)
{
   switch (opcode) {
   case SPIRV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD:
   case SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD:
   case SPIRV_OP_IMAGE_GATHER:
   case SPIRV_OP_IMAGE_DREF_GATHER:
      return 6;
   default:
      return 5;
   }
}

/* 第一条 opcode 的图像取指令的 ImageOperands 掩码：没有掩码时回 0。 */
static unsigned
spirv_image_operands_mask(const void *spirv, size_t size, unsigned opcode)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;
   size_t at = spirv_image_mask_at(opcode);

   while (i < count) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (op == opcode && wc >= at + 1)
         return words[i + at];
      i += wc;
   }
   return 0;
}

/* opcode 的图像取指令里有没有掩码位 bits：同一操作码出现多次时任一条带上即算有
 * （偏移的一份一条是 ConstOffset、另一条是 Offset）。 */
static int
spirv_image_has_operand(const void *spirv, size_t size, unsigned opcode,
                        unsigned bits)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;
   size_t at = spirv_image_mask_at(opcode);

   while (i < count) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (op == opcode && wc >= at + 1 && (words[i + at] & bits) != 0)
         return 1;
      i += wc;
   }
   return 0;
}

/* opcode 的第一条指令的坐标操作数指向的向量的分量数：坐标由 OpLoad、
 * OpConstantComposite、OpCompositeConstruct 或 OpVectorShuffle 定义，取那条指令的
 * 结果类型，类型是 OpTypeVector 时返回分量数。 */
static unsigned
spirv_image_coord_components(const void *spirv, size_t size, unsigned opcode)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;
   unsigned coord = 0;
   unsigned type_id = 0;

   while (i < count) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (op == opcode && wc >= 7) {
         coord = words[i + 4];
         break;
      }
      i += wc;
   }
   if (coord == 0)
      return 0;

   i = 5;
   while (i < count) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (wc >= 3 && words[i + 2] == coord && op != SPIRV_OP_TYPE_VECTOR) {
         type_id = words[i + 1];
         break;
      }
      i += wc;
   }
   if (type_id == 0)
      return 0;

   i = 5;
   while (i < count) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (op == SPIRV_OP_TYPE_VECTOR && wc >= 4 && words[i + 1] == type_id)
         return words[i + 3];
      i += wc;
   }
   return 0;
}

/* OpBitFieldSExtract(Base, Offset, Count) 里有没有一条取低 4 位（Offset 为 0、
 * Count 为 4）。Offset 与 Count 是常量 id，按 OpConstant 取回数值。 */
#define SPIRV_OP_CONSTANT 43u

static int
spirv_constant_u32(const void *spirv, size_t size, unsigned id, unsigned *value)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (op == SPIRV_OP_CONSTANT && wc >= 4 && words[i + 2] == id) {
         *value = words[i + 3];
         return 1;
      }
      i += wc;
   }
   return 0;
}

static int
spirv_has_bit_field_s_extract(const void *spirv, size_t size, unsigned offset,
                              unsigned count_bits)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned op = words[i] & 0xffffu;
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (op == SPIRV_OP_BIT_FIELD_S_EXTRACT && wc >= 6) {
         unsigned offset_value = 0;
         unsigned count_value = 0;

         if (spirv_constant_u32(spirv, size, words[i + 4], &offset_value) &&
             spirv_constant_u32(spirv, size, words[i + 5], &count_value) &&
             offset_value == offset && count_value == count_bits)
            return 1;
      }
      i += wc;
   }
   return 0;
}

/* 某操作码在模块里出现的次数：64 位元素的原始 gather 发两条 OpImageGather，
 * 16 位元素的只发一条。 */
static unsigned
spirv_opcode_count(const void *spirv, size_t size, unsigned opcode)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;
   unsigned found = 0;

   while (i < count) {
      unsigned wc = words[i] >> 16;
      unsigned op = words[i] & 0xffffu;

      if (wc == 0 || i + wc > count)
         break;
      if (op == opcode)
         found++;
      i += wc;
   }
   return found;
}

/* 有没有宽度为 bits 的 OpTypeInt：16 位元素的原始 gather 按 16 位交出结果，
 * 64 位元素的声明 Int64。 */
#define SPIRV_OP_TYPE_INT 21u

static int
spirv_has_int_type(const void *spirv, size_t size, unsigned bits)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned wc = words[i] >> 16;
      unsigned op = words[i] & 0xffffu;

      if (wc == 0 || i + wc > count)
         break;
      if (op == SPIRV_OP_TYPE_INT && wc >= 4 && words[i + 2] == bits)
         return 1;
      i += wc;
   }
   return 0;
}

/* id 的结果类型的分量数：结果是向量时取 OpTypeVector 的分量数，其余算一个分量。
 * id 由不是类型的指令定义（OpLoad、OpIAdd、OpCompositeConstruct 之类）。 */
static unsigned
spirv_result_components(const void *spirv, size_t size, unsigned id)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;
   unsigned type_id = 0;

   while (i < count) {
      unsigned wc = words[i] >> 16;

      if (wc == 0 || i + wc > count)
         break;
      if (wc >= 3 && words[i + 2] == id) {
         type_id = words[i + 1];
         break;
      }
      i += wc;
   }
   if (type_id == 0)
      return 0;

   i = 5;
   while (i < count) {
      unsigned wc = words[i] >> 16;
      unsigned op = words[i] & 0xffffu;

      if (wc == 0 || i + wc > count)
         break;
      if (op == SPIRV_OP_TYPE_VECTOR && wc >= 4 && words[i + 1] == type_id)
         return words[i + 3];
      i += wc;
   }
   return 1;
}

/* opcode 的第一条指令的坐标由哪条指令定义：返回那条指令的操作码，取不到时回 0。
 * 三维纹理的 Load 把变量偏移加进整数坐标，坐标因此由 OpIAdd 定义。 */
static unsigned
spirv_image_coord_definition(const void *spirv, size_t size, unsigned opcode)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;
   unsigned coord = 0;

   while (i < count) {
      unsigned wc = words[i] >> 16;
      unsigned op = words[i] & 0xffffu;

      if (wc == 0 || i + wc > count)
         break;
      if (op == opcode && wc >= 6) {
         coord = words[i + 4];
         break;
      }
      i += wc;
   }
   if (coord == 0)
      return 0;

   i = 5;
   while (i < count) {
      unsigned wc = words[i] >> 16;
      unsigned op = words[i] & 0xffffu;

      if (wc == 0 || i + wc > count)
         break;
      if (wc >= 3 && words[i + 2] == coord)
         return op;
      i += wc;
   }
   return 0;
}

/* opcode 的第一条指令的 ImageOperands 里某一位对应的操作数 id。ImageOperands 掩码
 * 是第 7 个操作数（i+6），其后的 id 按掩码的位从低到高排列：Bias 一个、Lod 一个、
 * Grad 两个、ConstOffset 一个、Offset 一个、ConstOffsets 一个、Sample 一个、
 * MinLod 一个。没有这一位时回 0。 */
static unsigned
spirv_image_operand_id(const void *spirv, size_t size, unsigned opcode,
                       unsigned bit)
{
   static const unsigned order[] = {
      SPIRV_IMAGE_OPERAND_BIAS,
      SPIRV_IMAGE_OPERAND_LOD,
      SPIRV_IMAGE_OPERAND_GRAD,
      SPIRV_IMAGE_OPERAND_CONST_OFFSET,
      SPIRV_IMAGE_OPERAND_OFFSET,
      SPIRV_IMAGE_OPERAND_CONST_OFFSETS,
      SPIRV_IMAGE_OPERAND_SAMPLE,
      SPIRV_IMAGE_OPERAND_MIN_LOD,
   };
   size_t mask_at = spirv_image_mask_at(opcode);
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned wc = words[i] >> 16;
      unsigned mask;
      unsigned at = (unsigned)mask_at + 1;
      size_t k;

      if (wc == 0 || i + wc > count)
         break;
      if ((words[i] & 0xffffu) != opcode || wc <= mask_at) {
         i += wc;
         continue;
      }
      mask = words[i + mask_at];
      for (k = 0; k < sizeof(order) / sizeof(order[0]); k++) {
         if (order[k] == bit)
            return (mask & order[k]) != 0 && at < wc ? words[i + at] : 0;
         if ((mask & order[k]) == 0)
            continue;
         at += order[k] == SPIRV_IMAGE_OPERAND_GRAD ? 2 : 1;
      }
      return 0;
   }
   return 0;
}

/* opcode 的第一条指令的 Offset 操作数的分量数：二维数组的偏移是二分量的向量，
 * 三维纹理的坐标是三分量。没有 Offset 掩码时回 0。 */
static unsigned
spirv_image_offset_components(const void *spirv, size_t size, unsigned opcode)
{
   unsigned id = spirv_image_operand_id(spirv, size, opcode,
                                        SPIRV_IMAGE_OPERAND_OFFSET);

   return id != 0 ? spirv_result_components(spirv, size, id) : 0;
}

/* OpBitFieldSExtract(Base, Offset, Count) 里 Offset 与 Count 符合本次取值的第一条的
 * 结果类型的分量数：没有时回 0。取低 4 位的变量偏移是一条向量上的 BFE，分量数与
 * 偏移向量相同。 */
static unsigned
spirv_bit_field_s_extract_components(const void *spirv, size_t size,
                                     unsigned offset, unsigned count_bits)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned wc = words[i] >> 16;
      unsigned op = words[i] & 0xffffu;

      if (wc == 0 || i + wc > count)
         break;
      if (op == SPIRV_OP_BIT_FIELD_S_EXTRACT && wc >= 6) {
         unsigned offset_value = 0;
         unsigned count_value = 0;

         if (spirv_constant_u32(spirv, size, words[i + 4], &offset_value) &&
             spirv_constant_u32(spirv, size, words[i + 5], &count_value) &&
             offset_value == offset && count_value == count_bits)
            return spirv_result_components(spirv, size, words[i + 2]);
      }
      i += wc;
   }
   return 0;
}

/* 扩展比较采样的四份语料（D12-SM6-SM66，cs_6_8，同一份 cs_cmp_ext.hlsl 的四个
 * 入口）：二维数组与立方体各用 SampleCmpGrad（OpImageSampleDrefExplicitLod 与
 * Grad）与 SampleCmpBias（OpImageSampleDrefImplicitLod 与 Bias），二维的偏移一份
 * 一条 ConstOffset、一条 Offset，变量偏移前有一条取低 4 位的 OpBitFieldSExtract。
 * 带 Clamp 的一份翻译成功并声明能力 MinLod：内部设备不启用这项能力，编译单测
 * 核对拒绝，因此不把它放进真后端的用例。 */
static void
case_sm68_cmp_ext(void)
{
   const struct d3d12_dxil_corpus_entry *array =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM68_CMP_ARRAY];
   const struct d3d12_dxil_corpus_entry *cube =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM68_CMP_CUBE];
   const struct d3d12_dxil_corpus_entry *offset =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM68_CMP_OFFSET];
   const struct d3d12_dxil_corpus_entry *clamp =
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
   const struct d3d12_root_signature *root;
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 1);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
   range_init(&ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 1);
   table_param(&params[0], ranges, 3);
   sink_reset();
   root = create_rs_full(params, 1, &static_sampler, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   /* 二维数组：SPIR-V 坐标三分量（DXIL 的坐标是四个槽，层占第 3 个活动分量），
    * 两条分别是 Grad 与 Bias。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(array->code, array->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 1 && out.uav == 1 && out.cbv == 0);
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_GRAD));
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_BIAS));
   CHECK(spirv_image_coord_components(out.spirv, out.spirv_size,
                                      SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD) ==
         3);
   printf("sm68 cmp array: grad mask 0x%x, bias mask 0x%x, coord %u\n",
          spirv_image_operands_mask(out.spirv, out.spirv_size,
                                    SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD),
          spirv_image_operands_mask(out.spirv, out.spirv_size,
                                    SPIRV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD),
          spirv_image_coord_components(out.spirv, out.spirv_size,
                                       SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD));
   d3d12_shader_dxil_output_free(&out);

   /* 立方体：坐标三分量，同样是 Grad 与 Bias。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(cube->code, cube->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 1 && out.uav == 1 && out.cbv == 0);
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_GRAD));
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_BIAS));
   CHECK(spirv_image_coord_components(out.spirv, out.spirv_size,
                                      SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD) ==
         3);
   printf("sm68 cmp cube: grad mask 0x%x, bias mask 0x%x, coord %u\n",
          spirv_image_operands_mask(out.spirv, out.spirv_size,
                                    SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD),
          spirv_image_operands_mask(out.spirv, out.spirv_size,
                                    SPIRV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD),
          spirv_image_coord_components(out.spirv, out.spirv_size,
                                       SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD));
   d3d12_shader_dxil_output_free(&out);

   /* 二维的偏移：一条 ConstOffset、一条 Offset，变量偏移另取低 4 位。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(offset->code, offset->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 1 && out.uav == 1 && out.cbv == 1);
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_CONST_OFFSET));
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_OFFSET));
   CHECK(spirv_has_bit_field_s_extract(out.spirv, out.spirv_size, 0, 4));
   printf("sm68 cmp offset: const and variable offsets, signed 4-bit mask\n");
   d3d12_shader_dxil_output_free(&out);

   /* 带 Clamp：翻译成功，SPIR-V 声明能力 MinLod 并带这一项图像操作数。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(clamp->code, clamp->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(spirv_has_capability(out.spirv, out.spirv_size, SPIRV_CAP_MIN_LOD));
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_DREF_IMPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_MIN_LOD));
   printf("sm68 cmp clamp: translated, OpCapability MinLod (42) declared\n");
   d3d12_shader_dxil_output_free(&out);
   destroy_root_signature();
}

/* 高级纹理操作的六个变体（D12-SM6-SM67，cs_6_7，同一份 cs_texops_ext.hlsl 的六个
 * 入口）：
 *   - sm67_gather_raw16：16 位元素的原始 gather（一次 OpImageGather，结果按 16 位
 *     交出，声明 Int16）；
 *   - sm67_gather_raw64：64 位元素的原始 gather（两次 OpImageGather，按 32 位的两
 *     半拼回 64 位，声明 Int64）；
 *   - sm67_cmp_level_cube、sm67_cmp_level_array：OpImageSampleDrefExplicitLod 带
 *     Lod 操作数，坐标三分量（数组层是第 3 分量）；
 *   - sm67_offset_3d：三维纹理的 Load 把变量偏移加进整数坐标（OpIAdd），偏移的三
 *     个分量都取低 4 位的有符号数；
 *   - sm67_offset_array：二维数组的 SampleLevel 把偏移放进 ImageOperands 的
 *     Offset，操作数是二分量的向量，取低 4 位的有符号数；
 *   - sm67_int_sample_sint：Texture2D<int> 的 SampleLevel，采样器在根签名里带整数
 *     边框色（UINT_BORDER_COLOR 与 OPAQUE_BLACK_UINT）；边框色不进码流，由资源的
 *     格式（R32_SINT）与采样器的标志共同决定。
 * 六份的资源都是 1 个 SRV 与 1 个结构化 UAV，除两份偏移以外各带 1 个采样器，两份
 * 偏移另带 1 个 cbv。六份都不需要额外的 SPIR-V 能力：内部设备启用 Int16 与 Int64。
 * 真后端编出非空二进制由编译单测核对。 */
#define SPIRV_OP_I_ADD 128u

/* 有符号（signedness 为 1）的 bits 位 OpTypeInt：有符号整数纹理的采样类型。 */
static int
spirv_has_signed_int_type(const void *spirv, size_t size, unsigned bits)
{
   const unsigned *words = spirv;
   size_t count = size / 4;
   size_t i = 5;

   while (i < count) {
      unsigned wc = words[i] >> 16;
      unsigned op = words[i] & 0xffffu;

      if (wc == 0 || i + wc > count)
         break;
      if (op == SPIRV_OP_TYPE_INT && wc >= 4 && words[i + 2] == bits &&
          words[i + 3] == 1)
         return 1;
      i += wc;
   }
   return 0;
}

static void
case_sm67_texops_ext(void)
{
   const struct d3d12_dxil_corpus_entry *raw16 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_GATHER_RAW16];
   const struct d3d12_dxil_corpus_entry *raw64 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_GATHER_RAW64];
   const struct d3d12_dxil_corpus_entry *cube =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_CMP_LEVEL_CUBE];
   const struct d3d12_dxil_corpus_entry *array =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_CMP_LEVEL_ARRAY];
   const struct d3d12_dxil_corpus_entry *offset3d =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_OFFSET_3D];
   const struct d3d12_dxil_corpus_entry *offset_array =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_OFFSET_ARRAY];
   const struct d3d12_dxil_corpus_entry *sint =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM67_INT_SAMPLE_SINT];
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[3];
   /* 语料的资源：t0 的纹理、u0 的结构化 UAV、b0 的常量缓冲与 s0 的采样器。采样器
    * 带整数边框色（有符号整数纹理的边框色按 32 位原值取）。 */
   static const D3D12DDI_STATIC_SAMPLER_0100 static_sampler = {
      .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT,
      .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .MaxAnisotropy = 1,
      .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_LESS_EQUAL,
      .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK_UINT,
      .MinLOD = 0.0f,
      .MaxLOD = 3.402823466e+38f,
      .ShaderRegister = 0,
      .RegisterSpace = 0,
      .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .Flags = D3D12DDI_SAMPLER_FLAG_UINT_BORDER_COLOR,
   };
   const struct d3d12_root_signature *root;
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
   range_init(&ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 1);
   table_param(&params[0], ranges, 3);
   sink_reset();
   root = create_rs_full(params, 1, &static_sampler, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   /* 16 位元素的原始 gather：一次 OpImageGather，结果是 16 位整数。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(raw16->code, raw16->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 1 && out.uav == 1 && out.cbv == 0);
   CHECK(spirv_opcode_count(out.spirv, out.spirv_size, SPIRV_OP_IMAGE_GATHER) ==
         1);
   CHECK(spirv_has_int_type(out.spirv, out.spirv_size, 16));
   CHECK(spirv_has_capability(out.spirv, out.spirv_size, SPIRV_CAP_INT16));
   printf("sm67 gather raw16: %u OpImageGather, int16 typed, OpCapability "
          "Int16 (22)\n",
          spirv_opcode_count(out.spirv, out.spirv_size, SPIRV_OP_IMAGE_GATHER));
   d3d12_shader_dxil_output_free(&out);

   /* 64 位元素的原始 gather：两次 OpImageGather（分量 0 与 1），拼成 64 位。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(raw64->code, raw64->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 1 && out.uav == 1 && out.cbv == 0);
   CHECK(spirv_opcode_count(out.spirv, out.spirv_size, SPIRV_OP_IMAGE_GATHER) ==
         2);
   CHECK(spirv_has_int_type(out.spirv, out.spirv_size, 64));
   CHECK(spirv_has_capability(out.spirv, out.spirv_size, SPIRV_CAP_INT64));
   printf("sm67 gather raw64: %u OpImageGather, bitcast to int64, "
          "OpCapability Int64 (11)\n",
          spirv_opcode_count(out.spirv, out.spirv_size, SPIRV_OP_IMAGE_GATHER));
   d3d12_shader_dxil_output_free(&out);

   /* 立方体的 SampleCmpLevel：显式 LOD，坐标三分量。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(cube->code, cube->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 1 && out.uav == 1 && out.cbv == 0);
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_LOD));
   CHECK(spirv_image_coord_components(out.spirv, out.spirv_size,
                                       SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD) ==
         3);
   printf("sm67 cmp level cube: OpImageSampleDrefExplicitLod with Lod, coord "
          "3\n");
   d3d12_shader_dxil_output_free(&out);

   /* 二维数组的 SampleCmpLevel：显式 LOD，坐标三分量（层是第 3 分量）。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(array->code, array->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 1 && out.uav == 1 && out.cbv == 0);
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_LOD));
   CHECK(spirv_image_coord_components(out.spirv, out.spirv_size,
                                       SPIRV_OP_IMAGE_SAMPLE_DREF_EXPLICIT_LOD) ==
         3);
   printf("sm67 cmp level array: OpImageSampleDrefExplicitLod with Lod, coord "
          "3\n");
   d3d12_shader_dxil_output_free(&out);

   /* 三维纹理的 Load：变量偏移加进整数坐标（OpIAdd），三个分量都取低 4 位。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(offset3d->code, offset3d->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 0 && out.uav == 1 && out.cbv == 1);
   CHECK(spirv_opcode_count(out.spirv, out.spirv_size, SPIRV_OP_IMAGE_FETCH) >=
         1);
   CHECK(spirv_image_coord_definition(out.spirv, out.spirv_size,
                                      SPIRV_OP_IMAGE_FETCH) == SPIRV_OP_I_ADD);
   CHECK(spirv_image_coord_components(out.spirv, out.spirv_size,
                                      SPIRV_OP_IMAGE_FETCH) == 3);
   CHECK(spirv_bit_field_s_extract_components(out.spirv, out.spirv_size, 0, 4) ==
         3);
   printf("sm67 offset 3d: coord by OpIAdd (%u), 3-component signed 4-bit "
          "offset\n",
          spirv_image_coord_definition(out.spirv, out.spirv_size,
                                       SPIRV_OP_IMAGE_FETCH));
   d3d12_shader_dxil_output_free(&out);

   /* 二维数组的 SampleLevel：Offset 是二分量的向量，取低 4 位。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(offset_array->code, offset_array->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 1 && out.uav == 1 && out.cbv == 1);
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_EXPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_OFFSET));
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_EXPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_LOD));
   CHECK(spirv_image_offset_components(out.spirv, out.spirv_size,
                                       SPIRV_OP_IMAGE_SAMPLE_EXPLICIT_LOD) ==
         2);
   CHECK(spirv_bit_field_s_extract_components(out.spirv, out.spirv_size, 0, 4) ==
         2);
   CHECK(spirv_image_coord_components(out.spirv, out.spirv_size,
                                       SPIRV_OP_IMAGE_SAMPLE_EXPLICIT_LOD) ==
         3);
   printf("sm67 offset array: %u-component Offset, 2-component signed 4-bit "
          "offset\n",
          spirv_image_offset_components(out.spirv, out.spirv_size,
                                        SPIRV_OP_IMAGE_SAMPLE_EXPLICIT_LOD));
   d3d12_shader_dxil_output_free(&out);

   /* 有符号整数纹理的采样：采样类型是 32 位有符号整数，带显式 LOD。 */
   sink_reset();
   CHECK(d3d12_dxil_program_read(sint->code, sint->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.srv == 1 && out.sampler == 1 && out.uav == 1 && out.cbv == 0);
   CHECK(spirv_has_signed_int_type(out.spirv, out.spirv_size, 32));
   CHECK(spirv_image_has_operand(out.spirv, out.spirv_size,
                                 SPIRV_OP_IMAGE_SAMPLE_EXPLICIT_LOD,
                                 SPIRV_IMAGE_OPERAND_LOD));
   printf("sm67 int sample sint: signed int32 sampled type, integer border "
          "color sampler\n");
   d3d12_shader_dxil_output_free(&out);
   destroy_root_signature();
}

/* 着色器模型 6.9 的三份语料：16 位特殊值判断、四分量原生向量与八分量长向量。
 * 能力取假后端的缺省表值（原生 16 位的三项为真），三份共用 t0 的 SRV 与 u0 的
 * UAV 两个根描述符。前两份的 SPIR-V 是普通的四分量向量与 16 位浮点，不声明长
 * 向量；第三份声明能力 5425 与 SPV_EXT_long_vector，由 PanVK 一侧拒绝（编译
 * 单测）。 */
static void
case_sm69_translate(void)
{
   const struct d3d12_dxil_corpus_entry *isf =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM69_ISSPECIAL_F16];
   const struct d3d12_dxil_corpus_entry *vec4 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM69_VEC4_NATIVE];
   const struct d3d12_dxil_corpus_entry *lv8 =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM69_LONG_VECTOR8];
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   const struct d3d12_root_signature *root;
   struct d3d12_shader_caps caps = d3d12_fake_backend_default_shader_caps();
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   root_descriptor_param(&params[0], D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 0, 0);
   root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_UAV, 0, 0);
   sink_reset();
   root = create_rs_from_params(params, 2);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   /* 16 位特殊值判断：isnan 与 isinf 的操作数是 16 位浮点，能力有 Float16、
    * 没有长向量。 */
   CHECK(d3d12_dxil_program_read(isf->code, isf->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.workgroup_x == 16 && out.workgroup_y == 1 &&
         out.workgroup_z == 1);
   CHECK(out.srv == 1 && out.uav == 1 && out.cbv == 0 && out.sampler == 0);
   CHECK(spirv_has_capability(out.spirv, out.spirv_size, SPIRV_CAP_FLOAT16));
   CHECK(!spirv_has_capability(out.spirv, out.spirv_size,
                               SPIRV_CAP_LONG_VECTOR));
   CHECK(!spirv_has_string(out.spirv, out.spirv_size, "SPV_EXT_long_vector"));
   CHECK(spirv_has_opcode(out.spirv, out.spirv_size, SPIRV_OP_IS_NAN));
   CHECK(spirv_has_opcode(out.spirv, out.spirv_size, SPIRV_OP_IS_INF));
   CHECK(spirv_operand_float_width(out.spirv, out.spirv_size,
                                   SPIRV_OP_IS_NAN) == 16);
   CHECK(spirv_operand_float_width(out.spirv, out.spirv_size,
                                   SPIRV_OP_IS_INF) == 16);
   printf("sm69 isspecial f16: translated, OpIsNan and OpIsInf on float16, "
          "no long vector\n");
   d3d12_shader_dxil_output_free(&out);

   /* 四分量原生向量：普通向量，不声明长向量。 */
   CHECK(d3d12_dxil_program_read(vec4->code, vec4->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.workgroup_x == 16 && out.workgroup_y == 1 &&
         out.workgroup_z == 1);
   CHECK(out.srv == 1 && out.uav == 1);
   CHECK(spirv_has_vector_type(out.spirv, out.spirv_size, 4));
   CHECK(!spirv_has_capability(out.spirv, out.spirv_size,
                               SPIRV_CAP_LONG_VECTOR));
   printf("sm69 vec4 native: translated, four-component vectors, no long "
          "vector\n");
   d3d12_shader_dxil_output_free(&out);

   /* 八分量长向量：翻译成功，SPIR-V 声明能力 5425 与扩展。 */
   CHECK(d3d12_dxil_program_read(lv8->code, lv8->size,
                                 D3D12_DXIL_SHADER_COMPUTE, other_hash,
                                 &prog) == NULL);
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_caps(&prog, root, &caps, &out);
   CHECK(reason == NULL && out.spirv != NULL && out.entry_point != NULL);
   CHECK(out.workgroup_x == 16 && out.workgroup_y == 1 &&
         out.workgroup_z == 1);
   CHECK(spirv_has_vector_type(out.spirv, out.spirv_size, 8));
   CHECK(spirv_has_capability(out.spirv, out.spirv_size,
                              SPIRV_CAP_LONG_VECTOR));
   CHECK(spirv_has_string(out.spirv, out.spirv_size, "SPV_EXT_long_vector"));
   printf("sm69 long vector8: translated, LongVectorEXT (5425) declared\n");
   d3d12_shader_dxil_output_free(&out);
   destroy_root_signature();
}

/* 已有的计算语料在能力开关两侧的 SPIR-V 逐字相同：四元组控制与最大重汇合、
 * 计算导数的三项能力只改变用到相应写法的着色器。sm6_wavesize32 在两侧都被波
 * 大小核对拒绝，不计。 */
static void
case_sm6_corpus_stable(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[1];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[4];
   static const D3D12DDI_STATIC_SAMPLER_0100 static_sampler = {
      .Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT,
      .AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP,
      .MaxAnisotropy = 1,
      .ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER,
      .BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
      .MinLOD = 0.0f,
      .MaxLOD = 3.402823466e+38f,
      .ShaderRegister = 0,
      .RegisterSpace = 0,
      .ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL,
      .Flags = D3D12DDI_SAMPLER_FLAG_NONE,
   };
   const struct d3d12_root_signature *root;
   struct d3d12_shader_caps on = d3d12_fake_backend_default_shader_caps();
   struct d3d12_shader_caps off = on;
   unsigned compared = 0;
   unsigned skipped = 0;
   unsigned i;

   /* 一张表覆盖已有计算语料的全部资源（与资源个数一节的根签名相同）：SRV、UAV、
   * CBV 各覆盖 space0 的 0～3，外加 space1 的无界 SRV 与一个静态采样器。 */
   off.compute_derivative_group_linear = false;
   off.compute_derivative_group_quads = false;
   off.shader_quad_control = false;
   off.shader_maximal_reconvergence = false;

   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   range_init(&ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 1,
              D3D12_RSIG_APPEND);
   range_init(&ranges[3], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 4);
   table_param(&params[0], ranges, 4);
   sink_reset();
   root = create_rs_full(params, 1, &static_sampler, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   for (i = 0; i < D3D12_DXIL_CORPUS_COUNT; i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[i];
      struct d3d12_dxil_program prog;
      struct d3d12_shader_dxil_output a;
      struct d3d12_shader_dxil_output b;
      const char *ra;
      const char *rb;

      if (e->kind != D3D12_DXIL_SHADER_COMPUTE)
         continue;
      /* 新加的语料用到被比较的能力，不参与这一项。四元组的两份按完整
       * 四元组读写，能力为真时声明计算导数分组（SPIR-V 随开关变化）。 */
      if (strncmp(e->name, "sm66_", 5) == 0 ||
          strncmp(e->name, "sm67_", 5) == 0 ||
          strncmp(e->name, "sm68_", 5) == 0 ||
          strncmp(e->name, "sm6_quad_ops", 12) == 0)
         continue;
      sink_reset();
      CHECK(d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                    other_hash, &prog) == NULL);
      memset(&a, 0, sizeof(a));
      memset(&b, 0, sizeof(b));
      ra = d3d12_shader_dxil_translate_caps(&prog, root, &on, &a);
      rb = d3d12_shader_dxil_translate_caps(&prog, root, &off, &b);
      if (ra != NULL || rb != NULL) {
         /* [WaveSize(32)] 这一份在两侧都被波大小核对拒绝。 */
         CHECK(ra != NULL && rb != NULL &&
               strstr(ra, "requires wave size 32") != NULL &&
               strstr(rb, "requires wave size 32") != NULL);
         skipped++;
      } else {
         CHECK(a.spirv != NULL && b.spirv != NULL);
         if (a.spirv_size == b.spirv_size &&
             memcmp(a.spirv, b.spirv, a.spirv_size) == 0)
            compared++;
         else {
            fprintf(stderr, "FAIL stable %s: SPIR-V changed with the "
                            "derivative and quad-capability switches\n",
                    e->name);
            fails++;
         }
      }
      d3d12_shader_dxil_output_free(&a);
      d3d12_shader_dxil_output_free(&b);
   }
   CHECK(compared >= 20);
   CHECK(skipped == 1);
   destroy_root_signature();
   printf("sm6 corpus stable: %u compute programs byte-identical with the "
          "capability switches, %u rejected on both sides\n", compared,
          skipped);
}

/* 视图实例化的翻译选项（D12-X12-VINST）：vi 非空且 view_mask 非 0 时各图形阶段
 * 设选项，为空或掩码 0 时不设。选项号是翻译库的 dxil_spv_option 取值
 * （DXIL_SPV_OPTION_VIEW_INSTANCING，49）；选项在转换之前交给翻译库、翻译结果里
 * 看不出来，与 SM6 三项同一写法按选项号核。 */
static void
case_gfx_view_instancing_option(void)
{
   const unsigned opt_view_instancing = 49;
   const struct d3d12_dxil_corpus_entry *vs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   const struct d3d12_dxil_corpus_entry *ps =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_PS_CONSTANT];
   struct d3d12_shader_dxil_view_instancing vi;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   memset(&vi, 0, sizeof(vi));
   vi.view_mask = 0x3u;
   vi.view_index_to_view_id = 0x4u;
   vi.view_id_to_viewport = 0u;
   vi.viewport_output = false;

   sink_reset();
   d3d12_shader_dxil_record_options_for_test(true);

   /* 顶点（最后一个光栅化前的阶段）与像素段都设选项；语料仍然译出。 */
   CHECK(gfx_read(vs, &prog));
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false, 0u,
                                                 &vi, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(d3d12_shader_dxil_option_added_for_test(opt_view_instancing));
   d3d12_shader_dxil_output_free(&out);

   CHECK(gfx_read(ps, &prog));
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false, 0u,
                                                 &vi, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(d3d12_shader_dxil_option_added_for_test(opt_view_instancing));
   d3d12_shader_dxil_output_free(&out);
   printf("gfx view instancing: the option is added with view mask 0x3\n");

   /* vi 为空：不设，翻译结果逐条相同。 */
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false, 0u,
                                                 NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!d3d12_shader_dxil_option_added_for_test(opt_view_instancing));
   d3d12_shader_dxil_output_free(&out);

   /* 掩码 0（不做视图实例化的管线状态）：同样不设。 */
   vi.view_mask = 0;
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false, 0u,
                                                 &vi, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!d3d12_shader_dxil_option_added_for_test(opt_view_instancing));
   d3d12_shader_dxil_output_free(&out);

   /* 带补丁位置偏移的入口同样收这个参数（细分段与视图实例化同时出现由管线一侧
    * 拒绝，这里只核参数接上了）。 */
   vi.view_mask = 0x3u;
   vi.view_id_to_viewport = 0x00000100u;
   vi.viewport_output = true;
   CHECK(gfx_read(vs, &prog));
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps_patch(
      &prog, NULL, NULL, false, 0u, D3D12_SHADER_DXIL_PATCH_OFFSET_NONE, NULL,
      &vi, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(d3d12_shader_dxil_option_added_for_test(opt_view_instancing));
   d3d12_shader_dxil_output_free(&out);

   d3d12_shader_dxil_record_options_for_test(false);
   printf("gfx view instancing: no option without a view mask\n");
}

/* 码流里有没有一条 OpDecorate <id> DescriptorSet <set>（与驱动的判定同一写法，
 * 用来核对拒绝与放行两侧）。 */
static bool
spirv_has_descriptor_set(const struct d3d12_shader_dxil_output *out, uint32_t set)
{
   const uint32_t *words = (const uint32_t *)out->spirv;
   size_t n = out->spirv_size / 4u;
   size_t i = 5;

   while (words != NULL && i < n) {
      const uint32_t count = words[i] >> 16;

      if (count == 0 || i + count > n)
         return false;
      if ((words[i] & 0xffffu) == 71u && count >= 4 && words[i + 2] == 34u &&
          words[i + 3] == set)
         return true;
      i += count;
   }
   return false;
}

/* 视图实例化与翻译库的动态路径：一段声明了 SV_RenderTargetArrayIndex 输出时，翻译
 * 库读 SV_ViewID 或（作为最后一个光栅化前的阶段）写层号改读动态视图实例化的常量
 * 缓冲，本驱动不绑它，图形入口按"本段不做"拒绝（unsupported 为真，管线状态回
 * E_NOTIMPL），原因写阶段与语义。只读视图号、不写层号的一段，与只写层号而不是
 * 最后一段的一段仍然译出，码流里没有占位集号。 */
static void
case_gfx_view_instancing_offsets(void)
{
   const struct d3d12_dxil_corpus_entry *viewid =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_VIEWID];
   const struct d3d12_dxil_corpus_entry *layer =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_LAYER];
   const struct d3d12_dxil_corpus_entry *layer_viewid =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_LAYER_VIEWID];
   struct d3d12_shader_dxil_view_instancing vi;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   /* 逐视图展开、没有几何段（顶点段是最后一个光栅化前的阶段）：只读视图号的一段
    * 仍然译出，没有占位集号。 */
   memset(&vi, 0, sizeof(vi));
   vi.per_view = true;
   sink_reset();
   CHECK(gfx_read(viewid, &prog));
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false, 0u,
                                                 &vi, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!spirv_has_descriptor_set(&out, D3D12_SHADER_DXIL_VINST_OFFSETS_SET));
   d3d12_shader_dxil_output_free(&out);

   /* 多视图路径、最后一段写层号（gfx_vs_layer）：翻译库给层号加缓冲里的偏移，
    * 拒绝，unsupported 为真。 */
   vi.per_view = false;
   vi.view_mask = 0x3u;
   vi.view_index_to_view_id = 0x4u;
   CHECK(gfx_read(layer, &prog));
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false, 0u,
                                                 &vi, &out);
   CHECK(reason != NULL && out.spirv == NULL && out.unsupported);
   CHECK(reason != NULL &&
         strstr(reason, "vertex shader with view instancing (multiview): it "
                        "declares an SV_RenderTargetArrayIndex output "
                        "(multiview compatible=0) and reads SV_ViewID or "
                        "writes that output as the last pre-rasterization "
                        "stage") != NULL);
   CHECK(sink_contains("graphics shader rejected: kind=1"));
   CHECK(sink_contains("descriptor set 65535"));
   d3d12_shader_dxil_output_free(&out);

   /* 同一段在带几何段的管线里不是最后一段：只声明这个输出、不读视图号，仍然译出。 */
   vi.view_mask = 0;
   vi.view_index_to_view_id = 0;
   vi.per_view = true;
   vi.has_geometry = true;
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false, 0u,
                                                 &vi, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(!spirv_has_descriptor_set(&out, D3D12_SHADER_DXIL_VINST_OFFSETS_SET));
   d3d12_shader_dxil_output_free(&out);

   /* 不是最后一段而读视图号（gfx_vs_layer_viewid，带几何段）：拒绝。 */
   sink_reset();
   CHECK(gfx_read(layer_viewid, &prog));
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false, 0u,
                                                 &vi, &out);
   CHECK(reason != NULL && out.unsupported);
   CHECK(reason != NULL &&
         strstr(reason, "vertex shader with view instancing (drawn per view): "
                        "it declares an SV_RenderTargetArrayIndex output "
                        "(multiview compatible=0) and reads SV_ViewID; the "
                        "translation library then reads SV_ViewID from the "
                        "dynamic view instancing offset buffer") != NULL);
   d3d12_shader_dxil_output_free(&out);

   /* 不带视图实例化时同一份程序仍然译出（选项不设，SV_ViewID 是常量 0）。 */
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_gfx_caps(&prog, NULL, NULL, false, 0u,
                                                 NULL, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   d3d12_shader_dxil_output_free(&out);
   sink_reset();
   printf("gfx view instancing: dynamic offset buffer use rejected\n");
}

/* 码流的三个描述符集都在给定范围内：逐条 OpDecorate <id> DescriptorSet <set>，
 * allowed 的第 set 位为真时放行，否则回假。堆里的资源只落在第 0 套（CBV、SRV
 * 与 UAV）、第 1 套（采样器）与第 2 套（辅助数组）三处。 */
static bool
spirv_descriptor_sets_within(const struct d3d12_shader_dxil_output *out,
                             unsigned allowed)
{
   const uint32_t *words = (const uint32_t *)out->spirv;
   size_t n = out->spirv_size / 4u;
   size_t i = 5;

   while (words != NULL && i < n) {
      const uint32_t count = words[i] >> 16;

      if (count == 0 || i + count > n)
         return false;
      if ((words[i] & 0xffffu) == 71u && count >= 4 &&
          words[i + 2] == 34u) {
         const uint32_t set = words[i + 3];

         if (set >= 32u || (allowed & (1u << set)) == 0)
            return false;
      }
      i += count;
   }
   return true;
}

/* 建一个不带参数、只给 Flags 的根签名（1.2 版、NodeMask 1）。 */
static const struct d3d12_root_signature *
create_rs_flags(D3D12DDI_ROOT_SIGNATURE_FLAGS flags)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;

   memset(&rs, 0, sizeof(rs));
   rs.Flags = flags;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   return create_rs(&args);
}

/* 动态资源的四份语料（cs_6_6）：根签名带两个直接索引标志（0xC00）时翻译成
 * SPIR-V，资源变量只落在第 0、1、2 套，资源个数按类别计数（与翻译库交来的
 * 回调一致）；换成不带标志的根签名时翻译失败，日志写 remap failed，原因写出
 * 要求的标志名。 */
static void
case_sm66_heap_resources(void)
{
   static const struct {
      enum d3d12_dxil_corpus_id id;
      unsigned srv, uav, cbv, sampler, uav_counter;
      const char *name;
   } cases[] = {
      { D3D12_DXIL_CORPUS_SM66_HEAP_SRV_UAV, 1, 1, 0, 0, 0,
        "sm66_heap_srv_uav" },
      { D3D12_DXIL_CORPUS_SM66_HEAP_CBV_TYPED, 0, 1, 1, 0, 0,
        "sm66_heap_cbv_typed" },
      { D3D12_DXIL_CORPUS_SM66_HEAP_SAMPLER, 1, 1, 0, 1, 0,
        "sm66_heap_sampler" },
      { D3D12_DXIL_CORPUS_SM66_HEAP_COUNTER, 0, 1, 0, 0, 1,
        "sm66_heap_counter" },
   };
   const struct d3d12_root_signature *root;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;
   unsigned i;

   root = create_rs_flags(
      D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
      D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[cases[i].id];

      sink_reset();
      CHECK(d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                    other_hash, &prog) == NULL);
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate(&prog, root, &out);
      if (reason != NULL || out.spirv == NULL) {
         fprintf(stderr, "FAIL heap %s: %s\n", cases[i].name,
                 reason != NULL ? reason : "(null)");
         fails++;
         d3d12_shader_dxil_output_free(&out);
         continue;
      }
      CHECK(out.workgroup_x == 16 && out.workgroup_y == 1 &&
            out.workgroup_z == 1);
      CHECK(out.srv == cases[i].srv && out.uav == cases[i].uav &&
            out.cbv == cases[i].cbv && out.sampler == cases[i].sampler &&
            out.uav_counter == cases[i].uav_counter);
      CHECK(spirv_descriptor_sets_within(&out, 0x7u));
      printf("heap %s: translated, srv=%u uav=%u cbv=%u sampler=%u\n",
             cases[i].name, out.srv, out.uav, out.cbv, out.sampler);
      d3d12_shader_dxil_output_free(&out);
   }
   destroy_root_signature();

   /* 不带标志的根签名：第一项资源映射失败，翻译拒绝。 */
   root = create_rs_flags(D3D12DDI_ROOT_SIGNATURE_FLAG_NONE);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   {
      const struct d3d12_dxil_corpus_entry *e =
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM66_HEAP_SRV_UAV];

      sink_reset();
      CHECK(d3d12_dxil_program_read(e->code, e->size, D3D12_DXIL_SHADER_COMPUTE,
                                    other_hash, &prog) == NULL);
      memset(&out, 0, sizeof(out));
      reason = d3d12_shader_dxil_translate(&prog, root, &out);
      CHECK(reason != NULL && out.spirv == NULL);
      CHECK(reason != NULL && strstr(reason, "resource class=") != NULL);
      CHECK(reason != NULL && strstr(reason, "register_space=0xffffffff") != NULL);
      CHECK(reason != NULL &&
            strstr(reason, "CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED") != NULL);
      CHECK(sink_contains("remap failed"));
      CHECK(sink_contains("Flags=0x00000000"));
      if (reason != NULL)
         printf("sm66 heap without flags: rejected, %s\n", reason);
      d3d12_shader_dxil_output_free(&out);
   }
   destroy_root_signature();
   printf("sm66 heap resources: four corpus entries translated into sets "
          "0, 1 and 2\n");
}

/* 元素为半精度的结构化缓冲经描述符表访问（cs_6_2，-enable-16bit-types）。翻译库
 * 交给重映射回调的对齐是结构步长的最低位（这里是 2；原始缓冲恒为 16），不是
 * SSBO_ALIGNMENT（4）的倍数，翻译库为每项缓冲读第 2 套 0 号的偏移数组；偏移绑定
 * 必须不在堆里（use_heap 为假），否则报 "SSBO offset buffer must be a bindless
 * buffer."。
 *
 * HLSL 源：
 *
 *   RWStructuredBuffer<half> a : register(u0, space0);
 *   RWStructuredBuffer<half> b : register(u1, space0);
 *   RWStructuredBuffer<half> c : register(u2, space0);
 *
 *   [numthreads(1, 1, 1)]
 *   void main()
 *   {
 *      c[1] = a[1] + b[1];
 *   }
 *
 * 命令行：dxc.exe -T cs_6_2 -E main -enable-16bit-types
 * -Fo cs_table_structured_f16.dxbc cs_table_structured_f16.hlsl（Windows SDK
 * 10.0.26100.0 的 dxc，1.8.2502.11）。dxc -dumpbin 显示三项都是 struct 类的 UAV、
 * rawBufferLoad.f16 与 rawBufferStore.f16 的 alignment 都是 2。下面的字节是容器里
 * DXIL 部分的数据，从程序头开始（程序版本 0x00050062，1348 字节）。 */
static const unsigned char cs_table_structured_f16_code[] = {
   0x62, 0x00, 0x05, 0x00, 0x51, 0x01, 0x00, 0x00, 0x44, 0x58, 0x49, 0x4c,
   0x02, 0x01, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x2c, 0x05, 0x00, 0x00,
   0x42, 0x43, 0xc0, 0xde, 0x21, 0x0c, 0x00, 0x00, 0x48, 0x01, 0x00, 0x00,
   0x0b, 0x82, 0x20, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x07, 0x81, 0x23, 0x91, 0x41, 0xc8, 0x04, 0x49, 0x06, 0x10, 0x32, 0x39,
   0x92, 0x01, 0x84, 0x0c, 0x25, 0x05, 0x08, 0x19, 0x1e, 0x04, 0x8b, 0x62,
   0x80, 0x14, 0x45, 0x02, 0x42, 0x92, 0x0b, 0x42, 0xa4, 0x10, 0x32, 0x14,
   0x38, 0x08, 0x18, 0x4b, 0x0a, 0x32, 0x52, 0x88, 0x48, 0x90, 0x14, 0x20,
   0x43, 0x46, 0x88, 0xa5, 0x00, 0x19, 0x32, 0x42, 0xe4, 0x48, 0x0e, 0x90,
   0x91, 0x22, 0xc4, 0x50, 0x41, 0x51, 0x81, 0x8c, 0xe1, 0x83, 0xe5, 0x8a,
   0x04, 0x29, 0x46, 0x06, 0x51, 0x18, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
   0x1b, 0x8c, 0xe0, 0xff, 0xff, 0xff, 0xff, 0x07, 0x40, 0x02, 0xaa, 0x0d,
   0x84, 0xf0, 0xff, 0xff, 0xff, 0xff, 0x03, 0x20, 0x01, 0x00, 0x00, 0x00,
   0x49, 0x18, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x82, 0x60, 0x42,
   0x20, 0x00, 0x00, 0x00, 0x89, 0x20, 0x00, 0x00, 0x29, 0x00, 0x00, 0x00,
   0x32, 0x22, 0x48, 0x09, 0x20, 0x64, 0x85, 0x04, 0x93, 0x22, 0xa4, 0x84,
   0x04, 0x93, 0x22, 0xe3, 0x84, 0xa1, 0x90, 0x14, 0x12, 0x4c, 0x8a, 0x8c,
   0x0b, 0x84, 0xa4, 0x4c, 0x10, 0x50, 0x23, 0x00, 0x25, 0x00, 0x14, 0x46,
   0x01, 0xe6, 0x08, 0xc0, 0xe0, 0xa6, 0xe1, 0xf2, 0x27, 0xec, 0x21, 0x24,
   0x7f, 0x25, 0xa4, 0x95, 0x98, 0xfc, 0xa2, 0xd6, 0x51, 0x31, 0xc6, 0x18,
   0x64, 0x8e, 0x00, 0x21, 0x73, 0xcf, 0x70, 0xf9, 0x13, 0xf6, 0x10, 0x92,
   0x1f, 0x02, 0xcd, 0xb0, 0x10, 0x28, 0x38, 0xe5, 0x28, 0x04, 0x11, 0x62,
   0x08, 0xa5, 0xb2, 0x00, 0x82, 0x08, 0x19, 0x63, 0x0c, 0x43, 0x68, 0xcd,
   0x11, 0x04, 0xc5, 0x40, 0xc4, 0x10, 0xd2, 0xc8, 0x0d, 0x04, 0xcc, 0xe4,
   0x8d, 0x03, 0x3b, 0x84, 0xc3, 0x3c, 0xcc, 0x83, 0x1b, 0xc8, 0xc2, 0x2d,
   0xcc, 0x02, 0x3d, 0xc8, 0x43, 0x3d, 0x8c, 0x03, 0x3d, 0xd4, 0x83, 0x3c,
   0x94, 0x03, 0x39, 0x88, 0x42, 0x3d, 0x98, 0x83, 0x39, 0x94, 0x83, 0x3c,
   0xf0, 0x01, 0x3a, 0x84, 0x03, 0x3b, 0x98, 0x83, 0x1f, 0xa0, 0x60, 0x50,
   0x9c, 0x23, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x13, 0x14, 0x72, 0xc0,
   0x87, 0x74, 0x60, 0x87, 0x36, 0x68, 0x87, 0x79, 0x68, 0x03, 0x72, 0xc0,
   0x87, 0x0d, 0xae, 0x50, 0x0e, 0x6d, 0xd0, 0x0e, 0x7a, 0x50, 0x0e, 0x6d,
   0x00, 0x0f, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d,
   0x90, 0x0e, 0x71, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x78,
   0xa0, 0x07, 0x78, 0xd0, 0x06, 0xe9, 0x10, 0x07, 0x76, 0xa0, 0x07, 0x71,
   0x60, 0x07, 0x6d, 0x90, 0x0e, 0x73, 0x20, 0x07, 0x7a, 0x30, 0x07, 0x72,
   0xd0, 0x06, 0xe9, 0x60, 0x07, 0x74, 0xa0, 0x07, 0x76, 0x40, 0x07, 0x6d,
   0x60, 0x0e, 0x71, 0x60, 0x07, 0x7a, 0x10, 0x07, 0x76, 0xd0, 0x06, 0xe6,
   0x30, 0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x60, 0x0e, 0x76,
   0x40, 0x07, 0x7a, 0x60, 0x07, 0x74, 0xd0, 0x06, 0xee, 0x80, 0x07, 0x7a,
   0x10, 0x07, 0x76, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x7a, 0x60, 0x07, 0x74,
   0x30, 0xe4, 0x09, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x60, 0xc8, 0x93, 0x00, 0x01, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0xc0, 0x90, 0x67, 0x01, 0x02, 0x40, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x80, 0x21, 0x8f, 0x03, 0x04, 0x40, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x59, 0x20, 0x00, 0x0a, 0x00, 0x00, 0x00,
   0x32, 0x1e, 0x98, 0x10, 0x19, 0x11, 0x4c, 0x90, 0x8c, 0x09, 0x26, 0x47,
   0xc6, 0x04, 0x43, 0x22, 0x25, 0x50, 0x04, 0x05, 0x51, 0x0c, 0x23, 0x00,
   0x85, 0x51, 0x08, 0xd4, 0x46, 0x00, 0x68, 0x16, 0x38, 0x20, 0x20, 0x02,
   0xc9, 0x19, 0x00, 0x00, 0x79, 0x18, 0x00, 0x00, 0x3e, 0x00, 0x00, 0x00,
   0x1a, 0x03, 0x4c, 0x90, 0x46, 0x02, 0x13, 0x44, 0x8f, 0x0c, 0x6f, 0xec,
   0xed, 0x4d, 0x0c, 0x24, 0xc6, 0x05, 0xc7, 0x45, 0xa6, 0x06, 0x46, 0xc6,
   0x25, 0x26, 0x06, 0x04, 0x45, 0x66, 0x26, 0x27, 0x47, 0x26, 0xa6, 0x46,
   0x46, 0x26, 0x65, 0x43, 0x10, 0x4c, 0x10, 0x08, 0x62, 0x82, 0x40, 0x14,
   0x1b, 0x84, 0x81, 0x98, 0x20, 0x10, 0xc6, 0x06, 0x61, 0x30, 0x28, 0x8c,
   0xcd, 0x4d, 0x10, 0x88, 0x63, 0xc3, 0x80, 0x24, 0xc4, 0x04, 0x81, 0x40,
   0x26, 0x08, 0x52, 0x43, 0x60, 0x82, 0x40, 0x24, 0x13, 0x84, 0x66, 0xd9,
   0xb0, 0x2c, 0x4c, 0xb3, 0x2c, 0x83, 0xf3, 0x3c, 0x4f, 0xb1, 0x61, 0x19,
   0x98, 0x66, 0x19, 0x06, 0xe7, 0x79, 0x9e, 0x62, 0xc3, 0x42, 0x30, 0xcd,
   0x42, 0x0c, 0xce, 0xf3, 0x3c, 0xc5, 0x86, 0x01, 0x8a, 0xa4, 0x0d, 0x04,
   0x30, 0x01, 0xc0, 0x04, 0x41, 0x00, 0x48, 0xb4, 0x85, 0xa5, 0xb9, 0x4d,
   0x10, 0x26, 0x66, 0x82, 0x40, 0x28, 0x1b, 0x86, 0x61, 0x18, 0x36, 0x10,
   0xcb, 0x85, 0x65, 0x1b, 0x8a, 0xca, 0x02, 0x28, 0xad, 0x0a, 0x1b, 0x9b,
   0x5d, 0x9b, 0x4b, 0x1a, 0x59, 0x99, 0x1b, 0xdd, 0x94, 0x20, 0xa8, 0x42,
   0x86, 0xe7, 0x62, 0x57, 0x26, 0x37, 0x97, 0xf6, 0xe6, 0x36, 0x25, 0x20,
   0x9a, 0x90, 0xe1, 0xb9, 0xd8, 0x85, 0xb1, 0xd9, 0x95, 0xc9, 0x4d, 0x09,
   0x8c, 0x3a, 0x64, 0x78, 0x2e, 0x73, 0x68, 0x61, 0x64, 0x65, 0x72, 0x4d,
   0x6f, 0x64, 0x65, 0x6c, 0x53, 0x82, 0xa4, 0x0c, 0x19, 0x9e, 0x8b, 0x5c,
   0xd9, 0xdc, 0x5b, 0x9d, 0xdc, 0x58, 0xd9, 0xdc, 0x94, 0x60, 0xaa, 0x43,
   0x86, 0xe7, 0x52, 0xe6, 0x46, 0x27, 0x97, 0x07, 0xf5, 0x96, 0xe6, 0x46,
   0x37, 0x37, 0x25, 0xd0, 0x00, 0x00, 0x00, 0x00, 0x79, 0x18, 0x00, 0x00,
   0x4c, 0x00, 0x00, 0x00, 0x33, 0x08, 0x80, 0x1c, 0xc4, 0xe1, 0x1c, 0x66,
   0x14, 0x01, 0x3d, 0x88, 0x43, 0x38, 0x84, 0xc3, 0x8c, 0x42, 0x80, 0x07,
   0x79, 0x78, 0x07, 0x73, 0x98, 0x71, 0x0c, 0xe6, 0x00, 0x0f, 0xed, 0x10,
   0x0e, 0xf4, 0x80, 0x0e, 0x33, 0x0c, 0x42, 0x1e, 0xc2, 0xc1, 0x1d, 0xce,
   0xa1, 0x1c, 0x66, 0x30, 0x05, 0x3d, 0x88, 0x43, 0x38, 0x84, 0x83, 0x1b,
   0xcc, 0x03, 0x3d, 0xc8, 0x43, 0x3d, 0x8c, 0x03, 0x3d, 0xcc, 0x78, 0x8c,
   0x74, 0x70, 0x07, 0x7b, 0x08, 0x07, 0x79, 0x48, 0x87, 0x70, 0x70, 0x07,
   0x7a, 0x70, 0x03, 0x76, 0x78, 0x87, 0x70, 0x20, 0x87, 0x19, 0xcc, 0x11,
   0x0e, 0xec, 0x90, 0x0e, 0xe1, 0x30, 0x0f, 0x6e, 0x30, 0x0f, 0xe3, 0xf0,
   0x0e, 0xf0, 0x50, 0x0e, 0x33, 0x10, 0xc4, 0x1d, 0xde, 0x21, 0x1c, 0xd8,
   0x21, 0x1d, 0xc2, 0x61, 0x1e, 0x66, 0x30, 0x89, 0x3b, 0xbc, 0x83, 0x3b,
   0xd0, 0x43, 0x39, 0xb4, 0x03, 0x3c, 0xbc, 0x83, 0x3c, 0x84, 0x03, 0x3b,
   0xcc, 0xf0, 0x14, 0x76, 0x60, 0x07, 0x7b, 0x68, 0x07, 0x37, 0x68, 0x87,
   0x72, 0x68, 0x07, 0x37, 0x80, 0x87, 0x70, 0x90, 0x87, 0x70, 0x60, 0x07,
   0x76, 0x28, 0x07, 0x76, 0xf8, 0x05, 0x76, 0x78, 0x87, 0x77, 0x80, 0x87,
   0x5f, 0x08, 0x87, 0x71, 0x18, 0x87, 0x72, 0x98, 0x87, 0x79, 0x98, 0x81,
   0x2c, 0xee, 0xf0, 0x0e, 0xee, 0xe0, 0x0e, 0xf5, 0xc0, 0x0e, 0xec, 0x30,
   0x03, 0x62, 0xc8, 0xa1, 0x1c, 0xe4, 0xa1, 0x1c, 0xcc, 0xa1, 0x1c, 0xe4,
   0xa1, 0x1c, 0xdc, 0x61, 0x1c, 0xca, 0x21, 0x1c, 0xc4, 0x81, 0x1d, 0xca,
   0x61, 0x06, 0xd6, 0x90, 0x43, 0x39, 0xc8, 0x43, 0x39, 0x98, 0x43, 0x39,
   0xc8, 0x43, 0x39, 0xb8, 0xc3, 0x38, 0x94, 0x43, 0x38, 0x88, 0x03, 0x3b,
   0x94, 0xc3, 0x2f, 0xbc, 0x83, 0x3c, 0xfc, 0x82, 0x3b, 0xd4, 0x03, 0x3b,
   0xb0, 0xc3, 0x8c, 0xc8, 0x21, 0x07, 0x7c, 0x70, 0x03, 0x72, 0x10, 0x87,
   0x73, 0x70, 0x03, 0x7b, 0x08, 0x07, 0x79, 0x60, 0x87, 0x70, 0xc8, 0x87,
   0x77, 0xa8, 0x07, 0x7a, 0x98, 0x81, 0x3c, 0xe4, 0x80, 0x0f, 0x6e, 0x40,
   0x0f, 0xe5, 0xd0, 0x0e, 0xf0, 0x00, 0x00, 0x00, 0x71, 0x20, 0x00, 0x00,
   0x10, 0x00, 0x00, 0x00, 0x36, 0x20, 0x0d, 0x97, 0xef, 0x3c, 0xbe, 0x10,
   0x11, 0xc0, 0x44, 0x84, 0x40, 0x33, 0x2c, 0x84, 0x05, 0x5c, 0xc3, 0xe5,
   0x3b, 0x8f, 0x1f, 0x01, 0xd6, 0x46, 0x15, 0x05, 0x11, 0x95, 0x0e, 0x30,
   0xf8, 0x45, 0xad, 0x9b, 0x00, 0x36, 0x5c, 0xbe, 0xf3, 0xf8, 0x11, 0x60,
   0x6d, 0x54, 0x51, 0x10, 0x11, 0x3b, 0x39, 0x11, 0xe1, 0x17, 0xb5, 0x6e,
   0x00, 0x04, 0x03, 0x20, 0x0d, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0x1d, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c, 0x10, 0x00, 0x00, 0x00,
   0x04, 0x00, 0x00, 0x00, 0x64, 0x4a, 0x80, 0x48, 0xc9, 0x95, 0xa5, 0x40,
   0x61, 0x0a, 0xd0, 0x98, 0x01, 0x00, 0x00, 0x00, 0x23, 0x06, 0x09, 0x00,
   0x82, 0x60, 0xe0, 0x40, 0x44, 0xe1, 0x38, 0xc8, 0x88, 0x41, 0x02, 0x80,
   0x20, 0x18, 0x38, 0x51, 0x61, 0x40, 0x50, 0x32, 0x62, 0x90, 0x00, 0x20,
   0x08, 0x06, 0x8e, 0x64, 0x1c, 0x4d, 0xa3, 0x8c, 0x18, 0x28, 0x00, 0x08,
   0x82, 0x41, 0x52, 0x19, 0x81, 0xe4, 0x20, 0xd1, 0x68, 0x42, 0x00, 0x8c,
   0x18, 0x28, 0x00, 0x08, 0x82, 0x41, 0x72, 0x21, 0x04, 0x05, 0x29, 0xd3,
   0x68, 0x42, 0x00, 0x58, 0x30, 0xc0, 0x67, 0xc4, 0xc0, 0x01, 0x40, 0x10,
   0x0c, 0x96, 0x4c, 0x41, 0xae, 0x29, 0x48, 0x92, 0xa4, 0xb1, 0x10, 0x00,
   0x00, 0x00, 0x00, 0x00,
};

static const struct d3d12_dxil_corpus_entry cs_table_structured_f16 = {
   .name = "cs_table_structured_f16",
   .kind = D3D12_DXIL_SHADER_COMPUTE,
   .code = cs_table_structured_f16_code,
   .size = sizeof(cs_table_structured_f16_code),
   .workgroup_x = 1,
   .workgroup_y = 1,
   .workgroup_z = 1,
   .uav_structured = 3,
};

/* SPIR-V 的 FNV-1a 摘要，只用于把翻译结果写进输出、供对照。 */
static uint32_t
spirv_digest(const struct d3d12_shader_dxil_output *out)
{
   const unsigned char *p = (const unsigned char *)out->spirv;
   uint32_t h = 2166136261u;
   size_t i;

   for (i = 0; p != NULL && i < out->spirv_size; i++) {
      h ^= p[i];
      h *= 16777619u;
   }
   return h;
}

/* 译一份语料并打印 SPIR-V 的大小与摘要。 */
static void
print_digest(const char *title, const struct d3d12_dxil_corpus_entry *e,
             const struct d3d12_root_signature *rs)
{
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;

   memset(&out, 0, sizeof(out));
   sink_reset();
   if (!translate_entry(e, other_hash, rs, &prog, &out))
      return;
   printf("aux digest %s: spirv=%u fnv=%08x\n", title,
          (unsigned)out.spirv_size, spirv_digest(&out));
   d3d12_shader_dxil_output_free(&out);
}

/* 偏移数组的绑定（第 2 套 0 号，use_heap 为假）：
 *   1. DirectML 半精度加法的根签名形状。开发板实测：参数 0 是一张描述符表、
 *      1 个范围、3 个描述符；参数 1 是 b0 空间 0 的 46 个根常量；
 *      Flags=0x00000000、没有静态采样器。范围类型 UAV、起点 u0、空间 0 为推断：
 *      用同一根签名建的另一条管线用到 3 个 UAV 与 1 个 CBV，CBV 由根常量覆盖，
 *      3 个 UAV 只能落在表里；日志不记起始寄存器与空间，这里取 0。DirectML 交来的
 *      缓冲是 half 结构化缓冲同为推断：翻译库报 SSBO offset buffer must be a
 *      bindless buffer. 只能来自步长不是 4 的倍数的结构化缓冲（dxil-spirv 的
 *      dxil_converter.cpp 中 emit_uavs 的 alignment 取法）。
 *      cs_table_structured_f16 经它译成功：3 个结构化 UAV，
 *      SPIR-V 带名为 SSBO_Offsets 的偏移数组块、能力 StorageBuffer16BitAccess
 *      （4433），描述符集只有第 0 套（堆）与第 2 套（偏移数组）。
 *   2. 偏移绑定的取值不进入其余用法的翻译：类型化缓冲（cs_table_typed）、计数器
 *      （cs_counter）、对齐为 4 的原始缓冲（cs_table_raw）与堆里的两份
 *      （sm66_heap_cbv_typed、sm66_heap_counter）各译一次，打印 SPIR-V 的大小与
 *      摘要，供对照。 */
static void
case_aux_offset_binding(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 ranges[4];
   const struct d3d12_root_signature *root;
   struct d3d12_shader_dxil_output out;

   /* 1. DirectML 半精度加法的根签名形状（实测项与推断项见函数前的注释）。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 3);
   table_param(&params[0], ranges, 1);
   root_constants_param(&params[1], 0, 0, 46);
   sink_reset();
   root = create_rs_from_params(params, 2);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   memset(&out, 0, sizeof(out));
   expect_success("aux half structured table", &cs_table_structured_f16,
                  other_hash, root, "main", &out);
   if (out.spirv != NULL) {
      CHECK(out.uav == 3);
      CHECK(spirv_has_string(out.spirv, out.spirv_size, "SSBO_Offsets"));
      CHECK(spirv_has_capability(out.spirv, out.spirv_size, 4433u));
      CHECK(spirv_has_descriptor_set(&out, D3D12_DXIL_BINDING_AUX_SET));
      CHECK(spirv_descriptor_sets_within(
         &out, (1u << D3D12_BIND_SET_CBV_SRV_UAV) |
                  (1u << D3D12_DXIL_BINDING_AUX_SET)));
      d3d12_shader_dxil_output_free(&out);
   }
   CHECK(!sink_contains("SSBO offset buffer must be a bindless buffer."));
   destroy_root_signature();

   /* 2. 其余用法的翻译结果：根签名与资源个数一节的表相同，不带静态采样器。 */
   range_init(&ranges[0], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 4);
   range_init(&ranges[1], D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 4);
   range_init(&ranges[2], D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 1,
              D3D12_RSIG_APPEND);
   range_init(&ranges[3], D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 0, 0, 4);
   table_param(&params[0], ranges, 4);
   root = create_rs_from_params(params, 1);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   print_digest("cs_table_typed",
                &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_TYPED], root);
   print_digest("cs_counter", &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_COUNTER],
                root);
   print_digest("cs_table_raw",
                &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_TABLE_RAW], root);
   destroy_root_signature();
   root = create_rs_flags(
      D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
      D3D12DDI_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED);
   CHECK(root != NULL);
   if (root == NULL)
      return;
   print_digest("sm66_heap_cbv_typed",
                &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM66_HEAP_CBV_TYPED], root);
   print_digest("sm66_heap_counter",
                &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_SM66_HEAP_COUNTER], root);
   destroy_root_signature();
   sink_reset();
   printf("aux offset binding: checked\n");
}

/* 光线追踪库的按导出翻译（d3d12_shader_dxil_translate_export）。
 *
 * 库是 T36 的探针库 rtp_lib：dxc 按 lib_6_3 编一个库，十个导出。字节取自
 * mesa/tests/d3d12probe/d3d12probe_rtp_dxil.h 里 rtp_lib 容器（12664 字节）的
 * DXIL 部分（6796 字节，程序头 0x00060063、DXIL 版本 0x00000103、位码 6772 字节）：
 * 运行时交给状态对象的是 DXIL_LIBRARY 子对象里的码流，不是着色器对象。库的原型是
 * mesa/tests/d3d12probe/hlsl/rtp_lib.hlsl，资源与两个根签名的形状见该文件的注释：
 * 全局 0 号根常量 b0（3 个双字）、1 号根 SRV t2（加速结构）、2 号描述符表（u0 一项，
 * 记录缓冲）；命中组的局部根签名只有 b1 的一个根常量。
 *
 * 用例：十个导出各译一次，阶段、执行模型、入口名与局部根签名落在着色器记录上的
 * 变量逐个核对；读 b1 的四个最近命中带局部根签名时码流里有 ShaderRecordBufferKHR
 * 的变量，不带局部根签名时被拒；只给未修饰名时同样译得出；两个名字都不在库里、
 * 计算着色器的码流当库交入、码流为空、两个名字都为空各一例拒绝；着色器索引大小
 * 的对数选项按编号核对。 */
static const unsigned char rtp_library[6796] = {
   0x63, 0x00, 0x06, 0x00, 0xa3, 0x06, 0x00, 0x00, 0x44, 0x58, 0x49, 0x4c, 0x03, 0x01, 0x00, 0x00,
   0x10, 0x00, 0x00, 0x00, 0x74, 0x1a, 0x00, 0x00, 0x42, 0x43, 0xc0, 0xde, 0x21, 0x0c, 0x00, 0x00,
   0x9a, 0x06, 0x00, 0x00, 0x0b, 0x82, 0x20, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x07, 0x81, 0x23, 0x91, 0x41, 0xc8, 0x04, 0x49, 0x06, 0x10, 0x32, 0x39, 0x92, 0x01, 0x84, 0x0c,
   0x25, 0x05, 0x08, 0x19, 0x1e, 0x04, 0x8b, 0x62, 0x80, 0x1c, 0x45, 0x02, 0x42, 0x92, 0x0b, 0x42,
   0xe4, 0x10, 0x32, 0x14, 0x38, 0x08, 0x18, 0x4b, 0x0a, 0x32, 0x72, 0x88, 0x48, 0x90, 0x14, 0x20,
   0x43, 0x46, 0x88, 0xa5, 0x00, 0x19, 0x32, 0x42, 0xe4, 0x48, 0x0e, 0x90, 0x91, 0x23, 0xc4, 0x50,
   0x41, 0x51, 0x81, 0x8c, 0xe1, 0x83, 0xe5, 0x8a, 0x04, 0x39, 0x46, 0x06, 0x51, 0x18, 0x00, 0x00,
   0x14, 0x00, 0x00, 0x00, 0x1b, 0x88, 0xe0, 0xff, 0xff, 0xff, 0xff, 0x07, 0x40, 0xda, 0x60, 0x08,
   0x01, 0x90, 0x00, 0xcb, 0x06, 0x63, 0x10, 0x80, 0x05, 0xa0, 0x36, 0x10, 0x44, 0x00, 0x24, 0x1b,
   0x8c, 0xe2, 0xff, 0xff, 0xff, 0xff, 0x07, 0x40, 0x02, 0xa8, 0x0d, 0x86, 0xf1, 0xff, 0xff, 0xff,
   0xff, 0x03, 0x20, 0x01, 0xd5, 0x06, 0xe3, 0xf8, 0xff, 0xff, 0xff, 0xff, 0x01, 0x88, 0x00, 0x69,
   0x03, 0x81, 0x40, 0xc0, 0x19, 0x6c, 0x20, 0x92, 0x01, 0x38, 0x83, 0x0d, 0x84, 0x42, 0x00, 0x67,
   0x00, 0x00, 0x00, 0x00, 0x49, 0x18, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x13, 0x82, 0x60, 0x82,
   0x20, 0x04, 0x13, 0x06, 0x61, 0x08, 0x26, 0x0c, 0xc4, 0x10, 0x4c, 0x08, 0x8a, 0x09, 0x81, 0x31,
   0x21, 0x38, 0x26, 0x04, 0xc8, 0x84, 0x20, 0x99, 0x10, 0x28, 0x00, 0x00, 0x89, 0x20, 0x00, 0x00,
   0x73, 0x00, 0x00, 0x00, 0x32, 0x22, 0xc8, 0x09, 0x20, 0x64, 0x85, 0x04, 0x93, 0x23, 0xa4, 0x84,
   0x04, 0x93, 0x23, 0xe3, 0x84, 0xa1, 0x90, 0x14, 0x12, 0x4c, 0x8e, 0x8c, 0x0b, 0x84, 0xe4, 0x4c,
   0x10, 0xa4, 0xc2, 0x1c, 0x01, 0x18, 0x9c, 0x19, 0x48, 0x53, 0x44, 0x09, 0x93, 0xbf, 0x02, 0xd8,
   0x14, 0x01, 0x02, 0xd2, 0x18, 0x9a, 0x20, 0x10, 0x0b, 0x11, 0x01, 0x13, 0xe2, 0x34, 0xec, 0x14,
   0x51, 0xc2, 0x44, 0x45, 0x04, 0x0a, 0x00, 0x14, 0x98, 0xc9, 0x0c, 0xc6, 0x81, 0x1d, 0xc2, 0x61,
   0x1e, 0xe6, 0xc1, 0x0d, 0x64, 0xe1, 0x16, 0x66, 0x81, 0x1e, 0xe4, 0xa1, 0x1e, 0xc6, 0x81, 0x1e,
   0xea, 0x41, 0x1e, 0xca, 0x81, 0x1c, 0x44, 0xa1, 0x1e, 0xcc, 0xc1, 0x1c, 0xca, 0x41, 0x1e, 0xf8,
   0xa0, 0x1e, 0xdc, 0x61, 0x1e, 0xd2, 0xe1, 0x1c, 0xdc, 0xa1, 0x1c, 0xc8, 0x01, 0x0c, 0xd2, 0xc1,
   0x1d, 0xe8, 0xc1, 0x0f, 0x50, 0x00, 0xa0, 0xc1, 0x0c, 0xc0, 0x25, 0xeb, 0xf4, 0xa4, 0x40, 0x04,
   0x30, 0x12, 0x1a, 0x0a, 0x00, 0x00, 0x19, 0x0e, 0x59, 0xa7, 0xa7, 0x74, 0x04, 0x60, 0x41, 0x01,
   0x80, 0x10, 0x23, 0x00, 0x25, 0x50, 0xd0, 0x22, 0x11, 0x00, 0x17, 0x49, 0x53, 0x44, 0x09, 0x93,
   0xbf, 0x4e, 0x4f, 0x0a, 0x60, 0x8b, 0x03, 0x0c, 0x48, 0x68, 0x00, 0xc8, 0x51, 0x04, 0xc5, 0x83,
   0x20, 0xc3, 0x08, 0x42, 0x71, 0x6c, 0x20, 0x4d, 0x11, 0x25, 0x4c, 0xfe, 0x46, 0x21, 0xcb, 0x24,
   0x36, 0x6d, 0x84, 0x00, 0x8d, 0xb1, 0x10, 0x62, 0x33, 0x11, 0x91, 0x44, 0x08, 0x13, 0xe2, 0x34,
   0xda, 0x34, 0x45, 0x48, 0x40, 0x4d, 0x84, 0x84, 0x02, 0x09, 0x4d, 0xca, 0xa0, 0x78, 0x50, 0xa8,
   0x72, 0x90, 0x34, 0x45, 0x94, 0x30, 0xf9, 0xeb, 0xf4, 0x68, 0xd3, 0x14, 0x21, 0x01, 0x0a, 0x24,
   0x74, 0x29, 0x83, 0xe2, 0x81, 0xa1, 0xcc, 0x49, 0xd2, 0x14, 0x51, 0xc2, 0xe4, 0xaf, 0xd3, 0xc3,
   0x01, 0xcb, 0xd2, 0x01, 0x13, 0x80, 0x02, 0x00, 0x6d, 0x8a, 0xa0, 0xe0, 0x50, 0x67, 0x8e, 0x00,
   0x29, 0x03, 0x00, 0xf0, 0x21, 0x10, 0x7d, 0xee, 0x19, 0x2e, 0x7f, 0xc2, 0x1e, 0x42, 0xf2, 0x43,
   0xa0, 0x19, 0x16, 0x02, 0x05, 0xa2, 0x12, 0x29, 0x00, 0x23, 0x00, 0x00, 0x00, 0x00, 0x14, 0x0a,
   0x85, 0x42, 0xa1, 0x50, 0x28, 0x3c, 0x88, 0x54, 0x16, 0x05, 0x60, 0x04, 0x00, 0x00, 0x00, 0x00,
   0xc0, 0x07, 0x40, 0xa6, 0x22, 0x00, 0x00, 0x84, 0x2a, 0x42, 0x01, 0x40, 0xaa, 0x32, 0x14, 0x00,
   0x1f, 0x62, 0x15, 0x42, 0x01, 0x00, 0x70, 0xc8, 0x55, 0x04, 0x05, 0x80, 0x60, 0x73, 0x04, 0x41,
   0x29, 0x64, 0x80, 0x02, 0x00, 0x43, 0xb3, 0xa3, 0x86, 0xcb, 0x9f, 0xb0, 0x87, 0x90, 0x7c, 0x6e,
   0xa3, 0x8a, 0x95, 0x98, 0x7c, 0xe4, 0xb6, 0x11, 0x01, 0x00, 0x00, 0x00, 0x85, 0xa8, 0x01, 0x46,
   0x00, 0xb2, 0x1d, 0x35, 0x5c, 0xfe, 0x84, 0x3d, 0x84, 0xe4, 0x73, 0x1b, 0x55, 0xac, 0xc4, 0xe4,
   0x17, 0xb7, 0x8d, 0x88, 0x42, 0xa1, 0x50, 0x28, 0x04, 0x0e, 0x30, 0x02, 0x50, 0xae, 0x0c, 0x23,
   0x80, 0x81, 0x76, 0x65, 0x18, 0x01, 0x10, 0xd4, 0x2b, 0xc3, 0x08, 0x10, 0xa0, 0x5f, 0x19, 0x46,
   0x80, 0x01, 0x05, 0x07, 0x02, 0xe6, 0x08, 0x40, 0x81, 0x00, 0x53, 0x00, 0x54, 0x20, 0x09, 0x00,
   0x13, 0x14, 0x72, 0xc0, 0x87, 0x74, 0x60, 0x87, 0x36, 0x68, 0x87, 0x79, 0x68, 0x03, 0x72, 0xc0,
   0x87, 0x0d, 0xaf, 0x50, 0x0e, 0x6d, 0xd0, 0x0e, 0x7a, 0x50, 0x0e, 0x6d, 0x00, 0x0f, 0x7a, 0x30,
   0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x71, 0xa0, 0x07, 0x73, 0x20, 0x07,
   0x6d, 0x90, 0x0e, 0x78, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x71, 0x60, 0x07, 0x7a,
   0x30, 0x07, 0x72, 0xd0, 0x06, 0xe9, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90,
   0x0e, 0x76, 0x40, 0x07, 0x7a, 0x60, 0x07, 0x74, 0xd0, 0x06, 0xe6, 0x10, 0x07, 0x76, 0xa0, 0x07,
   0x73, 0x20, 0x07, 0x6d, 0x60, 0x0e, 0x73, 0x20, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0, 0x06, 0xe6,
   0x60, 0x07, 0x74, 0xa0, 0x07, 0x76, 0x40, 0x07, 0x6d, 0xe0, 0x0e, 0x78, 0xa0, 0x07, 0x71, 0x60,
   0x07, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x76, 0x40, 0x07, 0x3a, 0x0f, 0x84, 0x90, 0x21, 0x23,
   0x45, 0x44, 0x00, 0xc6, 0x00, 0x80, 0x39, 0x03, 0x00, 0xa6, 0x0d, 0x00, 0x80, 0x38, 0x00, 0x80,
   0x21, 0xcf, 0x02, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x1e, 0x08,
   0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x86, 0x3c, 0x10, 0x00, 0x00, 0x02,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x79, 0x2a, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x18, 0xf2, 0x54, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x30, 0xe4, 0xa9, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0xc8,
   0x53, 0x01, 0x00, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x90, 0x67, 0x01, 0x00,
   0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x21, 0x4f, 0x06, 0x00, 0xc0, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43, 0x9e, 0x0e, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x86, 0x3c, 0x60, 0x00, 0x04, 0x40, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x43, 0x1e, 0x32, 0x00, 0x02, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x21,
   0x8f, 0x19, 0x00, 0x01, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x90, 0x07, 0x0d,
   0x80, 0x00, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0xc8, 0x83, 0x06, 0x40, 0x00,
   0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0xe4, 0x41, 0x03, 0x20, 0x00, 0x0a, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0xf2, 0xa0, 0x01, 0x10, 0x00, 0x05, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x0c, 0x79, 0xd4, 0x00, 0x08, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x86, 0x3c, 0x6c, 0x00, 0x04, 0x40, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x43, 0x1e, 0x36, 0x00, 0x02, 0xa0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x21, 0x0f,
   0x1b, 0x00, 0x01, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x90, 0x87, 0x0d, 0x80,
   0x00, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0xc8, 0xe3, 0x06, 0x40, 0x00, 0x04,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0xe4, 0x81, 0x03, 0x20, 0x00, 0x0e, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x18, 0xf2, 0xcc, 0x01, 0x10, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x0c, 0x79, 0xec, 0x00, 0x08, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x86, 0x3c, 0x79, 0x00, 0x04, 0x80, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x43,
   0x9e, 0x3d, 0x00, 0x02, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x21, 0x4f, 0x1f,
   0x00, 0x01, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xc0, 0x90, 0xe7, 0x0f, 0x80, 0x00,
   0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0xc8, 0x13, 0x0a, 0x40, 0x00, 0x18, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90, 0x05, 0x02, 0x00, 0x00, 0x00, 0x0c, 0x00, 0x00, 0x00,
   0x32, 0x1e, 0x98, 0x18, 0x19, 0x11, 0x4c, 0x90, 0x8c, 0x09, 0x26, 0x47, 0xc6, 0x04, 0x43, 0x02,
   0x94, 0x40, 0x19, 0x14, 0x44, 0x31, 0x8c, 0x00, 0x14, 0x41, 0x81, 0x14, 0x42, 0x61, 0x94, 0x42,
   0x51, 0x14, 0x52, 0x39, 0x94, 0x44, 0x59, 0x90, 0x6c, 0x04, 0x80, 0x88, 0x05, 0x32, 0x02, 0x00,
   0x79, 0x18, 0x00, 0x00, 0x27, 0x01, 0x00, 0x00, 0x1a, 0x03, 0x4c, 0x90, 0x46, 0x02, 0x13, 0x44,
   0x8f, 0x0c, 0x6f, 0xec, 0xed, 0x4d, 0x0c, 0x24, 0xc6, 0x05, 0xc7, 0x45, 0xa6, 0x06, 0x46, 0xc6,
   0x25, 0x26, 0x06, 0x04, 0x45, 0x66, 0x26, 0x27, 0x47, 0x26, 0xa6, 0x46, 0x46, 0x26, 0x65, 0x43,
   0x10, 0x4c, 0x10, 0x80, 0x31, 0x98, 0x20, 0x00, 0x64, 0xb0, 0x41, 0x18, 0x88, 0x09, 0x02, 0x50,
   0x06, 0x1b, 0x84, 0xc1, 0xe0, 0xc0, 0x96, 0x26, 0x36, 0x41, 0x00, 0xcc, 0x60, 0xc3, 0x80, 0x24,
   0xc4, 0x04, 0x01, 0x38, 0x83, 0x09, 0x82, 0x00, 0xd0, 0x38, 0xfb, 0xa2, 0x63, 0x0b, 0x9b, 0x9b,
   0x20, 0x00, 0x68, 0x30, 0x41, 0x00, 0xd2, 0x60, 0x82, 0x00, 0xa8, 0xc1, 0x06, 0x61, 0x81, 0x36,
   0x24, 0x0b, 0xd3, 0x2c, 0xce, 0xf0, 0x2c, 0xd1, 0x86, 0x40, 0x9a, 0x20, 0x10, 0x01, 0x91, 0xb3,
   0x2f, 0xb9, 0xb2, 0xb1, 0x37, 0x39, 0xb2, 0x09, 0x02, 0xb0, 0x06, 0x13, 0x04, 0x39, 0x90, 0x83,
   0x0d, 0xc2, 0x00, 0x6d, 0x58, 0x16, 0xaa, 0x5a, 0x96, 0xc1, 0xba, 0xae, 0x0b, 0xdb, 0x10, 0x64,
   0x13, 0x84, 0x43, 0x60, 0x22, 0x45, 0x07, 0x07, 0x15, 0x26, 0x17, 0xd6, 0x36, 0xb7, 0x01, 0x59,
   0x36, 0x6e, 0x59, 0x06, 0x0b, 0x98, 0x20, 0x24, 0x03, 0x11, 0x29, 0x3a, 0x38, 0xa6, 0xb7, 0xb1,
   0x30, 0xb6, 0x0d, 0xc8, 0xe0, 0x7d, 0xcb, 0x30, 0x40, 0xc0, 0x06, 0xa1, 0x03, 0x83, 0x0d, 0xc4,
   0xa4, 0x85, 0x01, 0x30, 0x41, 0x60, 0x88, 0x0d, 0xc0, 0x86, 0x61, 0x20, 0x03, 0x32, 0xd8, 0x10,
   0x94, 0xc1, 0x04, 0x21, 0x2a, 0x36, 0x0c, 0x0e, 0x19, 0x90, 0xc1, 0x06, 0xa1, 0x0c, 0xd0, 0x60,
   0x82, 0x10, 0x19, 0x13, 0x04, 0xeb, 0xd8, 0x30, 0x2c, 0x64, 0x40, 0x06, 0x1b, 0x86, 0x32, 0x40,
   0x03, 0x36, 0x98, 0x20, 0x58, 0xc8, 0x04, 0xc1, 0x4a, 0x26, 0x08, 0x96, 0x32, 0x41, 0x60, 0x96,
   0x09, 0x82, 0xc6, 0x4c, 0x10, 0xbc, 0x66, 0x43, 0x35, 0x8c, 0x81, 0x19, 0x9c, 0x41, 0x1a, 0xa8,
   0x41, 0x1a, 0xac, 0x41, 0x1b, 0xb8, 0x41, 0x1b, 0xbc, 0x41, 0x1b, 0xc0, 0x41, 0x1b, 0xc4, 0x81,
   0x19, 0xc8, 0x41, 0x1b, 0xcc, 0x41, 0x1a, 0x10, 0x98, 0x20, 0x90, 0xc2, 0x1c, 0x6c, 0x10, 0x16,
   0x3b, 0xd8, 0x50, 0x00, 0x75, 0x00, 0x88, 0xc1, 0x1d, 0xf0, 0x0b, 0xf8, 0x91, 0xa3, 0x83, 0xfb,
   0x1a, 0x0b, 0x63, 0x63, 0x03, 0x02, 0xca, 0x0a, 0xc2, 0xaa, 0x92, 0xa2, 0x83, 0x1b, 0x0a, 0x63,
   0x63, 0x23, 0x0a, 0xa3, 0x0b, 0x03, 0x02, 0x02, 0xd2, 0x9a, 0x20, 0x00, 0x6c, 0xb0, 0x21, 0x58,
   0x36, 0x18, 0x86, 0x95, 0x40, 0x7a, 0xb0, 0x07, 0x1b, 0x8a, 0x39, 0xc8, 0x03, 0x00, 0xe0, 0x03,
   0xaa, 0x42, 0xc0, 0x8f, 0x1c, 0x1d, 0xdc, 0x17, 0xda, 0x19, 0xcc, 0xd7, 0x18, 0x5a, 0x1a, 0x1d,
   0x10, 0x50, 0x56, 0x10, 0x56, 0x95, 0x14, 0x1d, 0x1c, 0x54, 0x58, 0x1e, 0xdb, 0x5b, 0x18, 0x19,
   0x10, 0x50, 0x95, 0x50, 0x5d, 0x1a, 0x1b, 0x5d, 0x92, 0x1b, 0x95, 0x5c, 0x5a, 0x98, 0xdb, 0x19,
   0x5b, 0x59, 0x92, 0x1b, 0x5d, 0x99, 0xdc, 0x5c, 0xd9, 0x18, 0x5d, 0xda, 0x9b, 0x5b, 0x10, 0x1d,
   0x9d, 0x5c, 0x9a, 0x58, 0x1d, 0x5d, 0xd9, 0x1c, 0x10, 0x10, 0x90, 0xd6, 0x04, 0x01, 0x68, 0x83,
   0x09, 0x02, 0xe0, 0x06, 0x13, 0x04, 0xe0, 0x0d, 0x36, 0x20, 0xc6, 0x1f, 0x24, 0xa0, 0x10, 0x0a,
   0x86, 0x1e, 0xec, 0xc1, 0x86, 0x62, 0x0d, 0xfc, 0x00, 0x00, 0x44, 0x81, 0xaf, 0x10, 0xf0, 0x23,
   0x47, 0x07, 0xf7, 0x85, 0x76, 0x06, 0xf3, 0x65, 0xc6, 0x16, 0x46, 0xf7, 0x35, 0x86, 0x96, 0x46,
   0x07, 0x04, 0x94, 0x15, 0x84, 0x55, 0x25, 0x45, 0x07, 0x07, 0x15, 0x96, 0xc7, 0xf6, 0x16, 0x46,
   0x06, 0x04, 0x54, 0x25, 0x54, 0x97, 0xc6, 0x46, 0x97, 0xe4, 0x46, 0x25, 0x97, 0x16, 0xe6, 0x76,
   0xc6, 0x56, 0x96, 0xe4, 0x46, 0x57, 0x26, 0x37, 0x57, 0x36, 0x46, 0x97, 0xf6, 0xe6, 0x16, 0x44,
   0x47, 0x27, 0x97, 0x26, 0x56, 0x47, 0x57, 0x36, 0x07, 0x04, 0x04, 0xa4, 0xb5, 0xa1, 0x70, 0x03,
   0x52, 0x00, 0x00, 0x51, 0xa0, 0x2a, 0x04, 0xfc, 0xc8, 0xd1, 0xc1, 0x7d, 0xa1, 0x9d, 0xc5, 0x7c,
   0x85, 0xa1, 0xa5, 0xd1, 0x01, 0x01, 0x65, 0x05, 0x61, 0x55, 0x49, 0xd1, 0xc1, 0x41, 0x85, 0xe5,
   0xb1, 0xbd, 0x85, 0x91, 0x01, 0x01, 0x55, 0x09, 0xd5, 0xa5, 0xb1, 0xd1, 0x25, 0xb9, 0x51, 0xc9,
   0xa5, 0x85, 0xb9, 0x9d, 0xb1, 0x95, 0x25, 0xb9, 0xd1, 0x95, 0xc9, 0xcd, 0x95, 0x8d, 0xd1, 0xa5,
   0xbd, 0xb9, 0x05, 0xd1, 0xd1, 0xc9, 0xa5, 0x89, 0xd5, 0xd1, 0x95, 0xcd, 0x01, 0x01, 0x01, 0x69,
   0x4d, 0x10, 0x00, 0x38, 0xd8, 0x80, 0x18, 0xa7, 0x90, 0x80, 0x42, 0x28, 0x18, 0x7a, 0xb0, 0x07,
   0x1b, 0x8a, 0x37, 0x30, 0x05, 0x00, 0x40, 0x05, 0xaa, 0x42, 0xc0, 0x8f, 0x1c, 0x1d, 0xdc, 0x17,
   0xda, 0x59, 0xcc, 0xd7, 0x18, 0x5a, 0x1a, 0x1d, 0x10, 0x50, 0x56, 0x10, 0x56, 0x95, 0x14, 0x1d,
   0x1c, 0x54, 0x58, 0x1e, 0xdb, 0x5b, 0x18, 0x19, 0x10, 0x50, 0x95, 0x50, 0x5d, 0x1a, 0x1b, 0x5d,
   0x92, 0x1b, 0x95, 0x5c, 0x5a, 0x98, 0xdb, 0x19, 0x5b, 0x59, 0x92, 0x1b, 0x5d, 0x99, 0xdc, 0x5c,
   0xd9, 0x18, 0x5d, 0xda, 0x9b, 0x5b, 0x10, 0x1d, 0x9d, 0x5c, 0x9a, 0x58, 0x1d, 0x5d, 0xd9, 0x1c,
   0x10, 0x10, 0x90, 0xd6, 0x86, 0x02, 0x0e, 0x54, 0x01, 0x00, 0x44, 0x81, 0x6e, 0x10, 0xf0, 0x23,
   0x47, 0x07, 0xf7, 0x85, 0x76, 0x26, 0xf3, 0x35, 0x86, 0x96, 0x46, 0x07, 0x04, 0x94, 0x15, 0x84,
   0x55, 0x25, 0x45, 0x07, 0x07, 0x15, 0x96, 0xc7, 0xf6, 0x16, 0x46, 0x06, 0x04, 0x54, 0x25, 0x45,
   0x07, 0x17, 0x44, 0x47, 0x27, 0x97, 0x26, 0x06, 0x04, 0x04, 0xa4, 0xb5, 0xa1, 0x90, 0x03, 0x56,
   0x00, 0x00, 0x51, 0x60, 0x15, 0xf0, 0x23, 0x47, 0x07, 0xf7, 0x85, 0x76, 0x26, 0xf3, 0x95, 0x36,
   0x57, 0x36, 0x06, 0x04, 0x94, 0x15, 0x84, 0x85, 0xa5, 0xb5, 0x81, 0x30, 0x0c, 0x3d, 0xd8, 0x83,
   0x0d, 0x45, 0x1c, 0xb8, 0x02, 0x00, 0xbc, 0x02, 0xbf, 0x80, 0x1f, 0x39, 0x3a, 0xb8, 0xaf, 0xb6,
   0xb4, 0xb9, 0x39, 0x18, 0x20, 0xa0, 0xac, 0x20, 0xac, 0x2a, 0x29, 0x3a, 0x38, 0xa8, 0xb0, 0x3c,
   0xb6, 0xb7, 0x30, 0x32, 0x20, 0x20, 0x20, 0xad, 0x09, 0x02, 0x10, 0x07, 0x1b, 0x0c, 0x43, 0x16,
   0x12, 0x50, 0xd0, 0x83, 0x3d, 0xd8, 0x50, 0x9c, 0x41, 0x2c, 0x00, 0xc0, 0x2c, 0xf0, 0x0b, 0xf8,
   0x91, 0xa3, 0x83, 0xfb, 0x6a, 0x4b, 0x9b, 0x9b, 0x8b, 0x01, 0x02, 0xca, 0x0a, 0xc2, 0xaa, 0x92,
   0xa2, 0x83, 0x83, 0x0a, 0xcb, 0x63, 0x7b, 0x0b, 0x23, 0x03, 0x02, 0x02, 0xd2, 0xda, 0x50, 0xa8,
   0x41, 0x2d, 0x00, 0xc0, 0x2c, 0x70, 0x0a, 0xf8, 0x91, 0xa3, 0x83, 0xfb, 0x92, 0x0b, 0xcb, 0x3b,
   0x2b, 0x73, 0x03, 0x02, 0xca, 0x0a, 0xc2, 0xc2, 0xd2, 0xda, 0x40, 0x18, 0xa1, 0xa0, 0x07, 0x7b,
   0xb0, 0xa1, 0x18, 0x83, 0x5b, 0x00, 0x00, 0x5c, 0xe0, 0x90, 0xe6, 0x46, 0xc7, 0xe7, 0xad, 0xcd,
   0x2d, 0x0d, 0xee, 0x8d, 0xae, 0xcc, 0x8d, 0x0e, 0x64, 0x0c, 0x2d, 0x4c, 0x8e, 0xd1, 0x54, 0x5a,
   0x1b, 0x1c, 0x5b, 0x19, 0xc8, 0xd0, 0xcb, 0xd0, 0xca, 0x0a, 0x08, 0x95, 0x50, 0x50, 0xd0, 0x86,
   0x80, 0x17, 0x26, 0x08, 0xa4, 0x40, 0x07, 0x1b, 0x86, 0x5d, 0xe8, 0x05, 0x5f, 0xd8, 0x30, 0xe8,
   0xc2, 0x2f, 0xf8, 0xc2, 0x86, 0x01, 0x1c, 0xc0, 0xc1, 0x17, 0x36, 0x0c, 0xbf, 0xf0, 0x0b, 0xbe,
   0x50, 0x85, 0x8d, 0xcd, 0xae, 0xcd, 0x25, 0x8d, 0xac, 0xcc, 0x8d, 0x6e, 0x4a, 0x10, 0x54, 0x21,
   0xc3, 0x73, 0xb1, 0x2b, 0x93, 0x9b, 0x4b, 0x7b, 0x73, 0x9b, 0x12, 0x10, 0x4d, 0xc8, 0xf0, 0x5c,
   0xec, 0xc2, 0xd8, 0xec, 0xca, 0xe4, 0xa6, 0x04, 0x46, 0x1d, 0x32, 0x3c, 0x97, 0x39, 0xb4, 0x30,
   0xb2, 0x32, 0xb9, 0xa6, 0x37, 0xb2, 0x32, 0xb6, 0x29, 0x41, 0x52, 0x86, 0x0c, 0xcf, 0x45, 0xae,
   0x6c, 0xee, 0xad, 0x4e, 0x6e, 0xac, 0x6c, 0x6e, 0x4a, 0x10, 0x06, 0x95, 0xc8, 0xf0, 0x5c, 0xe8,
   0xf2, 0xe0, 0xca, 0x82, 0xdc, 0xdc, 0xde, 0xe8, 0xc2, 0xe8, 0xd2, 0xde, 0xdc, 0xe6, 0xa6, 0x04,
   0x73, 0x50, 0x87, 0x0c, 0xcf, 0xa5, 0xcc, 0x8d, 0x4e, 0x2e, 0x0f, 0xea, 0x2d, 0xcd, 0x8d, 0x6e,
   0x6e, 0xca, 0x72, 0x07, 0x7c, 0x20, 0x0a, 0xa4, 0x80, 0x0a, 0xaa, 0xc0, 0x0a, 0xaf, 0x30, 0x0b,
   0xb5, 0x80, 0x0b, 0x00, 0x79, 0x18, 0x00, 0x00, 0x51, 0x00, 0x00, 0x00, 0x33, 0x08, 0x80, 0x1c,
   0xc4, 0xe1, 0x1c, 0x66, 0x14, 0x01, 0x3d, 0x88, 0x43, 0x38, 0x84, 0xc3, 0x8c, 0x42, 0x80, 0x07,
   0x79, 0x78, 0x07, 0x73, 0x98, 0x71, 0x0c, 0xe6, 0x00, 0x0f, 0xed, 0x10, 0x0e, 0xf4, 0x80, 0x0e,
   0x33, 0x0c, 0x42, 0x1e, 0xc2, 0xc1, 0x1d, 0xce, 0xa1, 0x1c, 0x66, 0x30, 0x05, 0x3d, 0x88, 0x43,
   0x38, 0x84, 0x83, 0x1b, 0xcc, 0x03, 0x3d, 0xc8, 0x43, 0x3d, 0x8c, 0x03, 0x3d, 0xcc, 0x78, 0x8c,
   0x74, 0x70, 0x07, 0x7b, 0x08, 0x07, 0x79, 0x48, 0x87, 0x70, 0x70, 0x07, 0x7a, 0x70, 0x03, 0x76,
   0x78, 0x87, 0x70, 0x20, 0x87, 0x19, 0xcc, 0x11, 0x0e, 0xec, 0x90, 0x0e, 0xe1, 0x30, 0x0f, 0x6e,
   0x30, 0x0f, 0xe3, 0xf0, 0x0e, 0xf0, 0x50, 0x0e, 0x33, 0x10, 0xc4, 0x1d, 0xde, 0x21, 0x1c, 0xd8,
   0x21, 0x1d, 0xc2, 0x61, 0x1e, 0x66, 0x30, 0x89, 0x3b, 0xbc, 0x83, 0x3b, 0xd0, 0x43, 0x39, 0xb4,
   0x03, 0x3c, 0xbc, 0x83, 0x3c, 0x84, 0x03, 0x3b, 0xcc, 0xf0, 0x14, 0x76, 0x60, 0x07, 0x7b, 0x68,
   0x07, 0x37, 0x68, 0x87, 0x72, 0x68, 0x07, 0x37, 0x80, 0x87, 0x70, 0x90, 0x87, 0x70, 0x60, 0x07,
   0x76, 0x28, 0x07, 0x76, 0xf8, 0x05, 0x76, 0x78, 0x87, 0x77, 0x80, 0x87, 0x5f, 0x08, 0x87, 0x71,
   0x18, 0x87, 0x72, 0x98, 0x87, 0x79, 0x98, 0x81, 0x2c, 0xee, 0xf0, 0x0e, 0xee, 0xe0, 0x0e, 0xf5,
   0xc0, 0x0e, 0xec, 0x30, 0x03, 0x62, 0xc8, 0xa1, 0x1c, 0xe4, 0xa1, 0x1c, 0xcc, 0xa1, 0x1c, 0xe4,
   0xa1, 0x1c, 0xdc, 0x61, 0x1c, 0xca, 0x21, 0x1c, 0xc4, 0x81, 0x1d, 0xca, 0x61, 0x06, 0xd6, 0x90,
   0x43, 0x39, 0xc8, 0x43, 0x39, 0x98, 0x43, 0x39, 0xc8, 0x43, 0x39, 0xb8, 0xc3, 0x38, 0x94, 0x43,
   0x38, 0x88, 0x03, 0x3b, 0x94, 0xc3, 0x2f, 0xbc, 0x83, 0x3c, 0xfc, 0x82, 0x3b, 0xd4, 0x03, 0x3b,
   0xb0, 0xc3, 0x8c, 0xc8, 0x21, 0x07, 0x7c, 0x70, 0x03, 0x72, 0x10, 0x87, 0x73, 0x70, 0x03, 0x7b,
   0x08, 0x07, 0x79, 0x60, 0x87, 0x70, 0xc8, 0x87, 0x77, 0xa8, 0x07, 0x7a, 0x98, 0x81, 0x3c, 0xe4,
   0x80, 0x0f, 0x6e, 0x40, 0x0f, 0xe5, 0xd0, 0x0e, 0xf0, 0x30, 0x83, 0x81, 0xc8, 0x01, 0x1f, 0xdc,
   0x40, 0x1c, 0xe4, 0xa1, 0x1c, 0xc2, 0x61, 0x1d, 0xdc, 0x40, 0x1c, 0xe4, 0x01, 0x00, 0x00, 0x00,
   0x71, 0x20, 0x00, 0x00, 0x0c, 0x01, 0x00, 0x00, 0x15, 0x70, 0x06, 0x81, 0xdf, 0xf9, 0x2b, 0x2f,
   0x8f, 0xdf, 0x72, 0x32, 0x10, 0x38, 0xb3, 0xfe, 0x48, 0xd2, 0xeb, 0x94, 0x2e, 0xaf, 0x8f, 0xe9,
   0x75, 0x79, 0x99, 0x2c, 0xac, 0x9b, 0xcd, 0x65, 0x39, 0x30, 0x09, 0x04, 0x06, 0x0b, 0xc0, 0x0d,
   0x02, 0xbf, 0xf3, 0x97, 0xce, 0x0e, 0xcf, 0x81, 0xc0, 0x59, 0x55, 0x1a, 0xce, 0xd3, 0xe5, 0xe1,
   0x71, 0xda, 0x7d, 0x0e, 0x8e, 0xc7, 0x65, 0x76, 0x59, 0x1e, 0xa6, 0xa7, 0xdf, 0xee, 0x29, 0x5d,
   0x5e, 0x1f, 0xd3, 0xeb, 0xf2, 0x32, 0x10, 0x18, 0xac, 0x86, 0x2f, 0xf0, 0x93, 0xd3, 0xe1, 0xdf,
   0x71, 0x98, 0xcd, 0x06, 0x02, 0xb3, 0x41, 0x6c, 0x55, 0x4a, 0x87, 0x0f, 0xc3, 0x6c, 0x36, 0x31,
   0x4c, 0x0f, 0x03, 0x81, 0x40, 0x6d, 0x1d, 0xa8, 0x42, 0xe0, 0x27, 0xa7, 0xc3, 0xbf, 0xe8, 0x33,
   0xec, 0x3b, 0x46, 0xa7, 0xe9, 0x40, 0x60, 0x36, 0x88, 0xad, 0x4a, 0xe9, 0x70, 0x68, 0x38, 0xcf,
   0x7e, 0x87, 0xc9, 0x40, 0x60, 0x55, 0x58, 0x4f, 0xb3, 0xe9, 0x49, 0x37, 0x55, 0x9e, 0x0e, 0xbb,
   0xcf, 0xec, 0x72, 0xd2, 0x4d, 0x2f, 0xcb, 0xe7, 0xe5, 0x31, 0x3d, 0xfd, 0x76, 0x07, 0xe9, 0x74,
   0x79, 0x5a, 0x5c, 0xa7, 0x97, 0xe7, 0x40, 0x20, 0x50, 0x5b, 0x08, 0xaf, 0x10, 0xf8, 0xc9, 0xe9,
   0xf0, 0x2f, 0xfa, 0x0c, 0xfb, 0x9a, 0xd9, 0x61, 0xfa, 0x77, 0x8c, 0x4e, 0xd3, 0x81, 0xc0, 0x6c,
   0x10, 0x5b, 0x95, 0xd2, 0xe1, 0xd0, 0x70, 0x9e, 0xfd, 0x0e, 0x93, 0x81, 0xc0, 0xaa, 0xb0, 0x9e,
   0x66, 0xd3, 0x93, 0x6e, 0xaa, 0x3c, 0x1d, 0x76, 0x9f, 0xd9, 0xe5, 0xa4, 0x9b, 0x5e, 0x96, 0xcf,
   0xcb, 0x63, 0x7a, 0xfa, 0xed, 0x0e, 0xd2, 0xe9, 0xf2, 0xb4, 0xb8, 0x4e, 0x2f, 0xcf, 0x81, 0x40,
   0xa0, 0xb6, 0x12, 0x54, 0x21, 0xf0, 0x93, 0xd3, 0xe1, 0x5f, 0xf4, 0x39, 0xf6, 0x0d, 0xa3, 0xd3,
   0x74, 0x20, 0x30, 0x1b, 0xc4, 0x56, 0xa5, 0x74, 0x38, 0x34, 0x9c, 0x67, 0xbf, 0xc3, 0x64, 0x20,
   0xb0, 0x2a, 0xac, 0xa7, 0xd9, 0xf4, 0xa4, 0x9b, 0x2a, 0x4f, 0x87, 0xdd, 0x67, 0x76, 0x39, 0xe9,
   0xa6, 0x97, 0xe5, 0xf3, 0xf2, 0x98, 0x9e, 0x7e, 0xbb, 0x83, 0x74, 0xba, 0x3c, 0x2d, 0xae, 0xd3,
   0xcb, 0x73, 0x20, 0x10, 0xa8, 0x2d, 0x05, 0x55, 0x08, 0xfc, 0xe4, 0x74, 0xf8, 0x17, 0x7d, 0x8e,
   0x7d, 0xc7, 0xe8, 0x34, 0x1d, 0x08, 0xcc, 0x06, 0xb1, 0x55, 0x29, 0x1d, 0x0e, 0x0d, 0xe7, 0xd9,
   0xef, 0x30, 0x19, 0x08, 0xac, 0x0a, 0xeb, 0x69, 0x36, 0x3d, 0xe9, 0xa6, 0xca, 0xd3, 0x61, 0xf7,
   0x99, 0x5d, 0x4e, 0xba, 0xe9, 0x65, 0xf9, 0xbc, 0x3c, 0xa6, 0xa7, 0xdf, 0xee, 0x20, 0x9d, 0x2e,
   0x4f, 0x8b, 0xeb, 0xf4, 0xf2, 0x1c, 0x08, 0x04, 0x6a, 0x8b, 0xc1, 0x0d, 0x02, 0x3f, 0x39, 0x1d,
   0xfe, 0x45, 0x9f, 0x65, 0xdf, 0x31, 0x3a, 0x4d, 0x07, 0x02, 0xb3, 0x41, 0x6c, 0x55, 0x4a, 0x87,
   0x43, 0xc3, 0x79, 0xf6, 0x3b, 0x4c, 0x06, 0x02, 0xab, 0x52, 0x3a, 0x3c, 0x48, 0xa7, 0xcb, 0xd3,
   0x62, 0x20, 0x10, 0xa8, 0xad, 0x85, 0x2a, 0xf0, 0x93, 0xd3, 0xe1, 0x5f, 0xf4, 0x59, 0xf6, 0x4d,
   0xcf, 0xcb, 0x63, 0x20, 0x30, 0x1b, 0xc4, 0x62, 0xb5, 0x55, 0xf0, 0x05, 0x7e, 0x72, 0x3a, 0xfc,
   0xdb, 0x4e, 0xcf, 0xe7, 0x30, 0x20, 0x30, 0x1b, 0xc4, 0x56, 0xa5, 0x74, 0x38, 0x34, 0x9c, 0x67,
   0xbf, 0xc3, 0x64, 0x20, 0x10, 0xa8, 0x2d, 0x83, 0x2f, 0xf0, 0x93, 0xd3, 0xe1, 0xdf, 0x76, 0x7a,
   0x3e, 0x8f, 0x01, 0x81, 0xd9, 0x20, 0xb6, 0x2a, 0xa5, 0xc3, 0xa1, 0xe1, 0x3c, 0xfb, 0x1d, 0x26,
   0x03, 0x81, 0x40, 0x6d, 0x11, 0x4c, 0x81, 0x9f, 0x9c, 0x0e, 0xff, 0xca, 0xc3, 0xf9, 0x73, 0xd9,
   0x0d, 0x04, 0x66, 0x83, 0x58, 0xac, 0xd6, 0x06, 0x90, 0x75, 0x7a, 0x4a, 0x47, 0x00, 0x16, 0x13,
   0x48, 0xd6, 0xe9, 0x49, 0x81, 0x08, 0x60, 0x24, 0xd3, 0x18, 0x83, 0xe1, 0xf2, 0x9d, 0xc7, 0x17,
   0x80, 0x65, 0x61, 0x0f, 0x60, 0x20, 0x22, 0x5f, 0x9a, 0x22, 0x4a, 0x98, 0xfc, 0x75, 0x7a, 0x38,
   0x60, 0x59, 0x3a, 0x60, 0x02, 0xcc, 0x63, 0x1b, 0x2e, 0xdf, 0x79, 0x7c, 0x21, 0xa0, 0x8a, 0x82,
   0x88, 0x4a, 0x07, 0x18, 0x4a, 0xc2, 0x00, 0x04, 0xcc, 0x2f, 0x6e, 0xdb, 0x3a, 0xb6, 0xe1, 0xf2,
   0x9d, 0xc7, 0x17, 0x02, 0xaa, 0x28, 0x88, 0xa8, 0x74, 0x80, 0xa1, 0x24, 0x0c, 0x40, 0xc0, 0x7c,
   0xe4, 0xb6, 0x0d, 0x24, 0x0c, 0x86, 0xcb, 0x77, 0x1e, 0x5f, 0x88, 0x08, 0x60, 0x22, 0x42, 0xa0,
   0x19, 0x16, 0xe2, 0x73, 0xa2, 0x12, 0x09, 0xfc, 0x75, 0x7a, 0x4a, 0x47, 0x00, 0x16, 0xfb, 0x10,
   0x83, 0xe1, 0xf2, 0x9d, 0xc7, 0x17, 0x22, 0x02, 0x98, 0x88, 0x10, 0x68, 0x86, 0x85, 0xf8, 0x9c,
   0xa8, 0x44, 0x02, 0x7f, 0x9d, 0x9e, 0x14, 0x88, 0x00, 0x46, 0x2a, 0x91, 0x3f, 0x20, 0xe3, 0x5d,
   0x6f, 0xb8, 0x6b, 0x2c, 0x2f, 0x87, 0xe9, 0x65, 0x64, 0xd8, 0x4d, 0x66, 0x97, 0x8d, 0x6f, 0x39,
   0x33, 0x2d, 0x76, 0x8d, 0xd9, 0xe1, 0xf9, 0xdc, 0x25, 0xbd, 0x4e, 0xe9, 0xf2, 0xfa, 0x98, 0x5e,
   0x97, 0x97, 0xc9, 0xc2, 0xba, 0xd9, 0x5c, 0x96, 0xf3, 0xea, 0xee, 0x79, 0xfa, 0xec, 0x2e, 0x93,
   0x41, 0x69, 0x37, 0xdd, 0x67, 0x21, 0x7f, 0x30, 0x5c, 0xbe, 0xf3, 0xf8, 0x42, 0x44, 0x00, 0x13,
   0x11, 0x02, 0xcd, 0xb0, 0x10, 0x9f, 0x13, 0x95, 0x48, 0xe0, 0x4b, 0x53, 0x44, 0x09, 0x93, 0xbf,
   0x02, 0xd8, 0x14, 0x01, 0x02, 0xd2, 0x18, 0x9a, 0x20, 0x10, 0x0b, 0x11, 0x01, 0x13, 0xe2, 0x34,
   0xec, 0x14, 0x51, 0xc2, 0x44, 0x45, 0x84, 0x39, 0x6c, 0xc3, 0xe5, 0x3b, 0x8f, 0x3f, 0x20, 0xd2,
   0x03, 0x4c, 0xc2, 0xb1, 0x02, 0x98, 0x24, 0x36, 0x03, 0x71, 0xf9, 0xc8, 0x6d, 0x5b, 0x44, 0x34,
   0x5c, 0xbe, 0xf3, 0xf8, 0x07, 0x32, 0x91, 0x48, 0x33, 0xf8, 0xc8, 0x6d, 0xdb, 0xc6, 0x33, 0x5c,
   0xbe, 0xf3, 0xf8, 0x88, 0xd1, 0x38, 0x11, 0x11, 0x22, 0x93, 0x51, 0x50, 0xc3, 0xe5, 0x3b, 0x8f,
   0x8f, 0x34, 0xd2, 0x04, 0x34, 0x02, 0x21, 0x76, 0x3e, 0x72, 0xdb, 0x36, 0x71, 0x0d, 0x97, 0xef,
   0x3c, 0x3e, 0xd2, 0x48, 0x13, 0xd0, 0x08, 0x84, 0xd8, 0x0c, 0xc4, 0xe5, 0x23, 0xb7, 0x6d, 0x16,
   0xdc, 0x70, 0xf9, 0xce, 0xe3, 0x3b, 0x41, 0x42, 0x08, 0xd3, 0x0a, 0x60, 0x1d, 0x12, 0x11, 0xc2,
   0x84, 0x38, 0x8d, 0x5f, 0xdc, 0xb6, 0x5d, 0x64, 0xc3, 0xe5, 0x3b, 0x8f, 0xef, 0x04, 0x09, 0x21,
   0x4c, 0x2b, 0x80, 0xa1, 0x11, 0x62, 0x20, 0x8d, 0x5f, 0xdc, 0xb6, 0x49, 0x60, 0xc3, 0xe5, 0x3b,
   0x8f, 0xff, 0x44, 0x08, 0x83, 0x4c, 0x48, 0x45, 0x88, 0xcd, 0x40, 0x5c, 0x3e, 0x72, 0xdb, 0x06,
   0x81, 0x0d, 0x97, 0xef, 0x3c, 0x7e, 0x04, 0x58, 0x1b, 0x55, 0x14, 0x44, 0xc4, 0x4e, 0x4e, 0x44,
   0xf8, 0xc8, 0x6d, 0x5b, 0x45, 0x35, 0x5c, 0xbe, 0xf3, 0xf8, 0x11, 0x80, 0xb5, 0x1c, 0x15, 0x45,
   0x44, 0x33, 0xf9, 0xc5, 0x6d, 0x1b, 0x07, 0x18, 0x0c, 0x97, 0xef, 0x3c, 0x7e, 0x44, 0x3c, 0x4e,
   0x34, 0x85, 0xc8, 0xe4, 0x4b, 0x53, 0x44, 0x09, 0x93, 0xbf, 0x4e, 0x8f, 0x36, 0x4d, 0x11, 0x12,
   0xd8, 0x03, 0x18, 0x0c, 0x97, 0xef, 0x3c, 0xfe, 0x14, 0x01, 0x02, 0xb1, 0x02, 0x98, 0x2f, 0x4d,
   0x11, 0x25, 0x4c, 0xfe, 0x3a, 0x3d, 0x29, 0x80, 0x2d, 0x0e, 0x30, 0x18, 0xc6, 0x36, 0x5c, 0xbe,
   0xf3, 0xf8, 0x96, 0x13, 0x2d, 0xc3, 0x0a, 0x60, 0x1d, 0x12, 0x11, 0xc2, 0x84, 0x38, 0x8d, 0x5f,
   0xdc, 0xb6, 0x65, 0x60, 0xc3, 0xe5, 0x3b, 0x8f, 0x6f, 0x39, 0xd1, 0x32, 0xac, 0x00, 0x86, 0x46,
   0x88, 0x81, 0x34, 0x7e, 0x71, 0xdb, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x77, 0x00, 0x00, 0x00,
   0x13, 0x04, 0x43, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x04, 0x28, 0x60, 0x81,
   0x19, 0x80, 0x12, 0x15, 0x28, 0xbb, 0x1a, 0x28, 0x5d, 0x81, 0xc2, 0x14, 0xa0, 0xcf, 0x08, 0x40,
   0x09, 0x50, 0x61, 0x8c, 0x00, 0x04, 0x41, 0x10, 0xfd, 0xc6, 0x08, 0xde, 0x99, 0x34, 0xd1, 0x6e,
   0x8c, 0x00, 0x04, 0x41, 0x10, 0xff, 0xc6, 0x08, 0x74, 0xd6, 0x9c, 0xd3, 0x6f, 0x04, 0x00, 0x00,
   0x34, 0x0a, 0x81, 0x41, 0xa3, 0x30, 0x18, 0x34, 0x0a, 0x86, 0x31, 0x13, 0xe1, 0x00, 0x63, 0x30,
   0x0a, 0x23, 0x06, 0x06, 0x00, 0x82, 0x60, 0xb0, 0x07, 0x68, 0x20, 0x09, 0x23, 0x06, 0x06, 0x00,
   0x82, 0x60, 0x00, 0x06, 0x7a, 0x10, 0x31, 0x23, 0x06, 0x06, 0x00, 0x82, 0x60, 0x00, 0x06, 0x7b,
   0x20, 0x31, 0x27, 0x14, 0xca, 0x02, 0x05, 0x3e, 0x16, 0x38, 0xf2, 0x39, 0xa2, 0x50, 0x16, 0x34,
   0xf0, 0xb1, 0x20, 0x92, 0xcf, 0x76, 0x10, 0x4a, 0x1a, 0xa4, 0x41, 0x1a, 0x6c, 0x07, 0xb1, 0xa8,
   0x81, 0x1a, 0xb8, 0xc1, 0xb0, 0x01, 0x11, 0xac, 0xc1, 0x00, 0x6c, 0x07, 0xc1, 0xac, 0xc1, 0x1a,
   0xa8, 0xc1, 0xb0, 0x01, 0x11, 0xb0, 0xc1, 0x00, 0x6c, 0x07, 0xd1, 0xb0, 0x01, 0x1b, 0xbc, 0xc1,
   0xb0, 0x01, 0x11, 0xb4, 0xc1, 0x00, 0x6c, 0x07, 0xe1, 0xb4, 0x41, 0x1b, 0xa8, 0xc1, 0xb0, 0x01,
   0x11, 0xb8, 0xc1, 0x00, 0x6c, 0x07, 0xf1, 0xb8, 0x81, 0x1b, 0xa4, 0xc1, 0xb0, 0x01, 0x11, 0xbc,
   0xc1, 0x00, 0x6c, 0x07, 0x01, 0xbd, 0xc1, 0x1b, 0xc0, 0xc1, 0xb0, 0x01, 0x11, 0xc0, 0xc1, 0x00,
   0x6c, 0x07, 0x11, 0xc1, 0x01, 0x1c, 0xa0, 0xc1, 0xb0, 0x01, 0x11, 0xc4, 0xc1, 0x00, 0x0c, 0x1b,
   0x10, 0xc8, 0x37, 0x00, 0xdb, 0x31, 0x48, 0x71, 0x50, 0x07, 0xc3, 0x06, 0x44, 0x20, 0x07, 0x03,
   0x30, 0x62, 0x70, 0x00, 0x20, 0x08, 0x06, 0x79, 0xb0, 0x07, 0x61, 0x20, 0xc9, 0xc1, 0x68, 0x42,
   0x00, 0x8c, 0x18, 0x1c, 0x00, 0x08, 0x82, 0x81, 0x1d, 0xf8, 0xc1, 0x18, 0x50, 0x74, 0x30, 0x9a,
   0x10, 0x04, 0xa3, 0x09, 0x82, 0x30, 0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7f, 0xd0, 0x07, 0x69,
   0xb0, 0x8d, 0x18, 0x50, 0x08, 0x08, 0x82, 0x01, 0x19, 0xc0, 0x42, 0x19, 0x04, 0xc2, 0x80, 0x07,
   0x7c, 0x80, 0x07, 0x13, 0xd4, 0x81, 0x41, 0xd7, 0x7d, 0x45, 0x56, 0x56, 0x1d, 0x5c, 0x05, 0x18,
   0x54, 0xd0, 0x07, 0x37, 0x4b, 0x10, 0x0c, 0x54, 0x00, 0xf6, 0x00, 0x2c, 0xc1, 0x76, 0x10, 0x1d,
   0x1f, 0xf0, 0x41, 0x40, 0x01, 0x60, 0xd4, 0x40, 0xc0, 0x88, 0x81, 0x01, 0x80, 0x20, 0x18, 0x84,
   0x02, 0x29, 0xc4, 0x81, 0x18, 0x8c, 0x18, 0x38, 0x00, 0x08, 0x82, 0x81, 0x19, 0xdc, 0x02, 0x1b,
   0x04, 0x02, 0x28, 0x0c, 0x71, 0x10, 0x07, 0x71, 0xa0, 0x06, 0x7d, 0x60, 0x05, 0x29, 0xc0, 0x60,
   0xb8, 0x21, 0x18, 0x05, 0x30, 0x98, 0x65, 0x10, 0x82, 0x00, 0x03, 0x62, 0x00, 0x00, 0x00, 0x00,
   0x0d, 0x00, 0x00, 0x00, 0x5b, 0x86, 0x27, 0x00, 0x87, 0x2d, 0x43, 0x14, 0x80, 0xc3, 0x96, 0x61,
   0x0a, 0xc0, 0x61, 0xcb, 0x50, 0x05, 0xe0, 0xb0, 0x65, 0xb8, 0x02, 0x70, 0xd8, 0x32, 0x64, 0x01,
   0x38, 0x6c, 0x19, 0xb6, 0x00, 0x1c, 0xb6, 0x0c, 0x5c, 0x00, 0x0e, 0x5b, 0x06, 0x2f, 0x00, 0x87,
   0x2d, 0x03, 0x1b, 0x04, 0xe0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0x1c, 0x00, 0x00, 0x00, 0x13, 0x04, 0xc1, 0x76, 0x10, 0xc1, 0xf3, 0x3c, 0xc3, 0x06, 0x44, 0x00,
   0x0d, 0xc0, 0x76, 0x10, 0x02, 0x04, 0x51, 0xc3, 0x06, 0x44, 0x10, 0x0d, 0xc0, 0x76, 0x10, 0x43,
   0x14, 0x41, 0xc3, 0x06, 0x44, 0x20, 0x0d, 0xc0, 0x76, 0x10, 0x84, 0x24, 0x55, 0xc3, 0x06, 0x44,
   0x30, 0x0d, 0xc0, 0x76, 0x10, 0xc5, 0x34, 0x41, 0xc3, 0x06, 0x44, 0x40, 0x0d, 0xc0, 0x76, 0x10,
   0x06, 0x45, 0x3d, 0xc3, 0x06, 0x44, 0x50, 0x0d, 0xc0, 0x76, 0x10, 0x47, 0x55, 0x59, 0xc3, 0x06,
   0x44, 0x60, 0x0d, 0xc0, 0x76, 0x10, 0x88, 0x65, 0x39, 0xc3, 0x06, 0x44, 0x70, 0x0d, 0x00, 0x86,
   0x03, 0x01, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x56, 0x73, 0x3c, 0x00, 0xb6, 0x38, 0xc0, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x04, 0x28, 0xff, 0x01, 0x00, 0x00, 0x00, 0x00,
   0xdb, 0x41, 0x08, 0x10, 0x04, 0x0d, 0x1b, 0x10, 0x41, 0x34, 0x00, 0xdb, 0x41, 0x0c, 0x51, 0x54,
   0x0d, 0x1b, 0x10, 0xc1, 0x30, 0x00, 0xdb, 0x41, 0x10, 0x92, 0x14, 0x0d, 0x1b, 0x10, 0xc1, 0x34,
   0x00, 0xdb, 0x41, 0x14, 0xd3, 0x64, 0x0d, 0x1b, 0x10, 0x01, 0x35, 0x00, 0xdb, 0x41, 0x18, 0x14,
   0x15, 0x0d, 0x1b, 0x10, 0x41, 0x35, 0x00, 0xdb, 0x41, 0x1c, 0x55, 0x05, 0x0d, 0x1b, 0x10, 0x81,
   0x35, 0x00, 0xdb, 0x41, 0x20, 0x96, 0x75, 0x0d, 0x1b, 0x10, 0xc1, 0x35, 0x00, 0xdb, 0x41, 0x24,
   0xd7, 0xf5, 0x0c, 0x1b, 0x10, 0x01, 0x36, 0x00, 0x18, 0x0e, 0x04, 0x00, 0x02, 0x00, 0x00, 0x00,
   0x56, 0x73, 0x3c, 0x00, 0xb6, 0x38, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0xca, 0x00, 0x00, 0x00, 0x13, 0x04, 0x43, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x11, 0x00, 0x00, 0x00,
   0x04, 0x28, 0x53, 0x81, 0x42, 0x15, 0x28, 0x60, 0x81, 0xa2, 0x15, 0x28, 0x4d, 0x81, 0xe2, 0x14,
   0x28, 0x61, 0x81, 0xb2, 0x2b, 0xa2, 0xf2, 0x14, 0xa8, 0x81, 0xd2, 0x15, 0x28, 0xff, 0x81, 0xf2,
   0x15, 0x28, 0xff, 0xff, 0x03, 0xfa, 0x14, 0x41, 0x09, 0x8c, 0x00, 0x50, 0x61, 0x8c, 0x00, 0x04,
   0x41, 0x98, 0x0d, 0x83, 0x31, 0x02, 0x10, 0x04, 0x41, 0xfc, 0x1b, 0x23, 0x78, 0x67, 0xd2, 0x44,
   0xbb, 0x11, 0x00, 0x00, 0xa4, 0x0a, 0x88, 0x31, 0x13, 0xe1, 0x00, 0x63, 0x30, 0x0a, 0x33, 0x11,
   0x1b, 0x30, 0x06, 0xa3, 0x30, 0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7d, 0x00, 0x07, 0xd7, 0x30,
   0x62, 0x50, 0x00, 0x20, 0x08, 0x06, 0x68, 0xd0, 0x07, 0xd6, 0x88, 0x41, 0x01, 0x80, 0x20, 0x18,
   0xa0, 0xc1, 0x1f, 0x58, 0x23, 0x06, 0x05, 0x00, 0x82, 0x60, 0x80, 0x06, 0xa1, 0x60, 0x8d, 0x18,
   0x1c, 0x00, 0x08, 0x82, 0x81, 0x1d, 0xdc, 0x81, 0x45, 0xb4, 0xc1, 0x68, 0x42, 0x00, 0x0c, 0x37,
   0x04, 0x17, 0x18, 0x5c, 0x00, 0x88, 0x11, 0x83, 0x02, 0x00, 0x41, 0x30, 0x50, 0x83, 0x51, 0xf0,
   0x46, 0x0c, 0x0a, 0x00, 0x04, 0xc1, 0x00, 0x0d, 0x50, 0x21, 0xab, 0xa2, 0x0e, 0xae, 0x02, 0x61,
   0xb7, 0x63, 0x38, 0x83, 0x3a, 0xc8, 0x03, 0x0a, 0x00, 0x63, 0xb8, 0x21, 0xb8, 0x03, 0x30, 0x98,
   0x65, 0x08, 0x84, 0x80, 0x7e, 0x21, 0x30, 0xb6, 0x83, 0x90, 0xf2, 0x20, 0x0f, 0xf2, 0x60, 0x3b,
   0x88, 0x49, 0x0f, 0xf4, 0xc0, 0x0f, 0x86, 0x0d, 0x88, 0x60, 0x0f, 0x06, 0x60, 0x3b, 0x08, 0x6a,
   0x0f, 0xf6, 0x40, 0x0f, 0x86, 0x0d, 0x88, 0x80, 0x0f, 0x06, 0x60, 0x3b, 0x88, 0x8a, 0x0f, 0xf8,
   0xe0, 0x0f, 0x86, 0x0d, 0x88, 0xa0, 0x0f, 0x06, 0x60, 0x3b, 0x08, 0xab, 0x0f, 0xfa, 0x40, 0x0f,
   0x86, 0x0d, 0x88, 0xc0, 0x0f, 0x06, 0x60, 0x3b, 0x88, 0xcb, 0x0f, 0xfc, 0x20, 0x0f, 0x86, 0x0d,
   0x88, 0xe0, 0x0f, 0x06, 0x60, 0x3b, 0x08, 0xec, 0x0f, 0xfe, 0x00, 0x14, 0x86, 0x0d, 0x88, 0x00,
   0x14, 0x06, 0x60, 0x3b, 0x88, 0x0c, 0x14, 0x40, 0x01, 0x0f, 0x86, 0x0d, 0x88, 0x20, 0x14, 0x06,
   0x60, 0xd8, 0x80, 0x40, 0xce, 0x60, 0x00, 0xb6, 0x63, 0xd0, 0x42, 0xa1, 0x14, 0x86, 0x0d, 0x88,
   0xc0, 0x14, 0x06, 0x60, 0xc4, 0xc0, 0x00, 0x40, 0x10, 0x0c, 0xd8, 0x00, 0x16, 0xe4, 0x20, 0x0c,
   0x46, 0x0c, 0x0c, 0x00, 0x04, 0xc1, 0x80, 0x0d, 0x62, 0x61, 0x0e, 0xc6, 0x60, 0xc4, 0xc0, 0x00,
   0x40, 0x10, 0x0c, 0xd8, 0x40, 0x16, 0xe8, 0xa0, 0x0c, 0x46, 0x0c, 0x0c, 0x00, 0x04, 0xc1, 0x80,
   0x0d, 0x68, 0x81, 0x0e, 0xc8, 0x60, 0xc4, 0xc0, 0x00, 0x40, 0x10, 0x0c, 0xd8, 0xa0, 0x16, 0xea,
   0xc0, 0x0c, 0x46, 0x0c, 0x0c, 0x00, 0x04, 0xc1, 0x80, 0x0d, 0x6c, 0xc1, 0x0e, 0xd0, 0x60, 0xc4,
   0xa0, 0x00, 0x40, 0x10, 0x0c, 0xd4, 0x40, 0x17, 0xea, 0xc0, 0x02, 0x42, 0x3e, 0x26, 0x10, 0xf2,
   0xb1, 0x81, 0x90, 0x8f, 0x0d, 0x0a, 0x7c, 0x6c, 0x50, 0xe0, 0x63, 0x83, 0x02, 0x9f, 0x11, 0x03,
   0x03, 0x00, 0x41, 0x30, 0xf8, 0x83, 0x5a, 0xe8, 0x83, 0x6b, 0xc4, 0x80, 0x42, 0x40, 0x10, 0x0c,
   0xc8, 0x00, 0x1d, 0xea, 0x20, 0x80, 0x05, 0x3a, 0x80, 0x05, 0x5a, 0xa0, 0x05, 0x62, 0x10, 0xd8,
   0x60, 0x0d, 0xd6, 0xa0, 0x0d, 0xdc, 0x20, 0x0d, 0xf6, 0x66, 0x40, 0x03, 0x58, 0x80, 0x85, 0x61,
   0x03, 0x22, 0x38, 0x83, 0x01, 0x18, 0x31, 0x38, 0x12, 0x10, 0x04, 0x03, 0x37, 0xf0, 0x05, 0x3a,
   0x88, 0x85, 0x34, 0xa0, 0x00, 0x30, 0x2a, 0x80, 0x85, 0xa3, 0x0c, 0x30, 0x2a, 0xb0, 0x03, 0xad,
   0x60, 0xd8, 0x59, 0x02, 0x61, 0xa0, 0x02, 0x10, 0x02, 0xb6, 0x00, 0xb6, 0x83, 0x48, 0x85, 0x5b,
   0xb8, 0x85, 0x5b, 0x18, 0x36, 0x20, 0x02, 0x5e, 0x18, 0x80, 0xed, 0x20, 0x54, 0x01, 0x17, 0x70,
   0x81, 0x17, 0x86, 0x0d, 0x88, 0xe0, 0x0d, 0x06, 0x60, 0x3b, 0x88, 0x55, 0xc8, 0x85, 0x5c, 0xc0,
   0x85, 0x61, 0x03, 0x22, 0x78, 0x83, 0x01, 0xd8, 0x0e, 0x82, 0x15, 0x74, 0x41, 0x17, 0x7a, 0x61,
   0xd8, 0x80, 0x08, 0xde, 0x60, 0x00, 0xb6, 0x83, 0x68, 0x85, 0x5d, 0xd8, 0x05, 0x5c, 0x18, 0x36,
   0x20, 0x02, 0x36, 0x18, 0x80, 0xed, 0x20, 0x5c, 0x81, 0x17, 0x78, 0xe1, 0x16, 0x2e, 0x38, 0xee,
   0xb0, 0x01, 0x11, 0xb4, 0xc1, 0x00, 0x6c, 0x07, 0x01, 0x0b, 0xbe, 0xe0, 0x0b, 0xbf, 0x30, 0x6c,
   0x40, 0x04, 0x6b, 0x30, 0x00, 0xdb, 0x41, 0xc4, 0xc2, 0x2f, 0xfc, 0xc2, 0x2d, 0x0c, 0x1b, 0x10,
   0x81, 0x32, 0x00, 0x18, 0x0e, 0x04, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x66, 0x63, 0x00, 0xd3,
   0x14, 0x21, 0x81, 0xd5, 0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00, 0x01, 0x31, 0x00, 0x00,
   0x1d, 0x00, 0x00, 0x00, 0x5b, 0x06, 0x28, 0x00, 0x87, 0x2d, 0x83, 0x15, 0x80, 0xc3, 0x96, 0x01,
   0x0b, 0xc0, 0x61, 0xcb, 0xa0, 0x05, 0xe0, 0xb0, 0x65, 0xe0, 0x02, 0x70, 0xd8, 0x32, 0x78, 0x01,
   0x38, 0x6c, 0x19, 0xc0, 0x20, 0x00, 0x87, 0x2d, 0x83, 0x18, 0x04, 0xe0, 0xb0, 0x65, 0x18, 0x83,
   0x00, 0x1c, 0xb6, 0x0c, 0x65, 0x10, 0x80, 0xc3, 0x96, 0xc1, 0x0e, 0x02, 0x70, 0xd8, 0x32, 0xe0,
   0x41, 0x00, 0x0e, 0x5b, 0x06, 0x3d, 0x08, 0xc0, 0x61, 0xcb, 0x00, 0x0a, 0x01, 0x38, 0x6c, 0x19,
   0x44, 0x21, 0x00, 0x87, 0x2d, 0x03, 0x29, 0x04, 0xe0, 0xb0, 0x65, 0x30, 0x85, 0x00, 0x1c, 0xb6,
   0x0c, 0xa8, 0x10, 0x80, 0xc3, 0x96, 0x61, 0x15, 0x02, 0x70, 0xd8, 0x32, 0xb4, 0x42, 0x00, 0x0e,
   0x5b, 0x86, 0x57, 0x08, 0xc0, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0x42, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00,
   0x04, 0x28, 0x60, 0x81, 0xd2, 0x14, 0x28, 0x4e, 0x81, 0x12, 0x16, 0x28, 0xbb, 0x22, 0x2a, 0x5a,
   0x81, 0xf2, 0x14, 0x00, 0xc4, 0x07, 0x88, 0x31, 0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7d, 0x00,
   0x06, 0x49, 0x30, 0x62, 0x50, 0x00, 0x20, 0x08, 0x06, 0x68, 0xd0, 0x06, 0xc9, 0x88, 0x41, 0x01,
   0x80, 0x20, 0x18, 0xa0, 0xc1, 0x1b, 0x24, 0x23, 0x06, 0x05, 0x00, 0x82, 0x60, 0x80, 0x06, 0x71,
   0x90, 0x8c, 0x18, 0x1c, 0x00, 0x08, 0x82, 0x81, 0x1d, 0x9c, 0x41, 0x42, 0x74, 0xa3, 0x09, 0x01,
   0x30, 0xdc, 0x10, 0x28, 0x60, 0x70, 0x01, 0x20, 0x46, 0x0c, 0x0a, 0x00, 0x04, 0xc1, 0x40, 0x0d,
   0xe6, 0x60, 0x19, 0x31, 0x28, 0x00, 0x10, 0x04, 0x03, 0x34, 0xc0, 0x83, 0xa5, 0x8a, 0x32, 0xb8,
   0x0a, 0x84, 0xdd, 0x0e, 0xe2, 0x2a, 0x83, 0x32, 0x28, 0x83, 0x61, 0x03, 0x22, 0x50, 0x83, 0x01,
   0xd8, 0x0e, 0x02, 0x33, 0x03, 0x33, 0x50, 0x83, 0x61, 0x03, 0x22, 0x68, 0x06, 0x60, 0x3b, 0x88,
   0xec, 0x0c, 0xce, 0xc0, 0x0c, 0x86, 0x0d, 0x88, 0xa0, 0x19, 0x80, 0xed, 0x20, 0x34, 0x34, 0x40,
   0x83, 0x35, 0x18, 0x36, 0x20, 0x82, 0x66, 0x00, 0xb6, 0x83, 0xd8, 0xd2, 0x20, 0x0d, 0xcc, 0x60,
   0xd8, 0x80, 0x08, 0x94, 0x01, 0xd8, 0x0e, 0x82, 0x53, 0x03, 0x35, 0x28, 0x83, 0x0b, 0x8e, 0x3b,
   0x6c, 0x40, 0x04, 0xcb, 0x00, 0x6c, 0x07, 0xe1, 0xb1, 0x01, 0x1b, 0xb4, 0xc1, 0xb0, 0x01, 0x11,
   0x24, 0x03, 0xb0, 0x1d, 0xc4, 0xd7, 0x06, 0x6d, 0x50, 0x06, 0xc3, 0x06, 0x44, 0xe0, 0x06, 0x03,
   0x80, 0xe1, 0x40, 0x00, 0x04, 0x00, 0x00, 0x00, 0x66, 0x63, 0x00, 0xd3, 0x14, 0x21, 0x81, 0xd5,
   0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00,
   0x40, 0x00, 0x00, 0x00, 0x13, 0x04, 0x43, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   0x04, 0x28, 0x4d, 0x81, 0xb2, 0x15, 0x00, 0x00, 0xdb, 0x41, 0x10, 0x92, 0x24, 0x51, 0x00, 0x18,
   0xdb, 0x41, 0x18, 0x14, 0x85, 0x51, 0x00, 0x18, 0xdb, 0x41, 0x20, 0x96, 0x55, 0x51, 0x00, 0x18,
   0xdb, 0x41, 0x28, 0x18, 0xb6, 0x51, 0x00, 0x18, 0xdb, 0x41, 0x30, 0x9a, 0x76, 0x51, 0x00, 0x18,
   0xdb, 0x41, 0x38, 0x1c, 0x77, 0x51, 0x00, 0x18, 0xdb, 0x41, 0x40, 0x9e, 0xf7, 0x51, 0x00, 0x18,
   0xdb, 0x41, 0x48, 0x60, 0x00, 0x06, 0x18, 0x05, 0x80, 0xb1, 0x1d, 0x03, 0x25, 0x06, 0x66, 0x40,
   0x01, 0x60, 0x8c, 0x18, 0x14, 0x00, 0x08, 0x82, 0x01, 0x1a, 0xdc, 0x01, 0x35, 0xdc, 0x10, 0x6c,
   0x60, 0x30, 0xcb, 0x10, 0x08, 0xc1, 0xb0, 0x01, 0x41, 0x4d, 0x03, 0x30, 0x6c, 0x40, 0x48, 0xd1,
   0x00, 0x0c, 0x1b, 0x10, 0xd0, 0x33, 0x00, 0xc3, 0x06, 0x84, 0xd3, 0x0c, 0xc0, 0xb0, 0x01, 0xc1,
   0x2c, 0x03, 0x30, 0x6c, 0x40, 0x28, 0xc9, 0x00, 0x0c, 0x1b, 0x10, 0xc8, 0x31, 0x00, 0xc3, 0x06,
   0x84, 0x51, 0x0c, 0xc0, 0xb0, 0x01, 0x41, 0x0c, 0x03, 0x30, 0x62, 0x50, 0x00, 0x20, 0x08, 0x06,
   0x70, 0x20, 0x07, 0x95, 0x0e, 0x1b, 0x10, 0xd4, 0x34, 0x00, 0xc3, 0x06, 0x84, 0x14, 0x0d, 0xc0,
   0xb0, 0x01, 0x01, 0x3d, 0x03, 0x30, 0x6c, 0x40, 0x38, 0xcd, 0x00, 0x0c, 0x1b, 0x10, 0xcc, 0x32,
   0x00, 0xc3, 0x06, 0x84, 0x92, 0x0c, 0xc0, 0xb0, 0x01, 0x81, 0x1c, 0x03, 0x30, 0x6c, 0x40, 0x18,
   0xc5, 0x00, 0x0c, 0x1b, 0x10, 0xc4, 0x30, 0x00, 0x18, 0x0e, 0x04, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x66, 0x63, 0x00, 0xd3, 0x14, 0x21, 0x81, 0xd5, 0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x42, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x04, 0x28, 0x60, 0x81, 0xd2, 0x14, 0x28, 0x4e,
   0x81, 0x12, 0x16, 0x28, 0xbb, 0x22, 0x2a, 0x5a, 0x81, 0xf2, 0x14, 0x00, 0xc4, 0x07, 0x88, 0x31,
   0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7d, 0x00, 0x06, 0x49, 0x30, 0x62, 0x50, 0x00, 0x20, 0x08,
   0x06, 0x68, 0xd0, 0x06, 0xc9, 0x88, 0x41, 0x01, 0x80, 0x20, 0x18, 0xa0, 0xc1, 0x1b, 0x24, 0x23,
   0x06, 0x05, 0x00, 0x82, 0x60, 0x80, 0x06, 0x71, 0x90, 0x8c, 0x18, 0x1c, 0x00, 0x08, 0x82, 0x81,
   0x1d, 0x9c, 0x41, 0x42, 0x74, 0xa3, 0x09, 0x01, 0x30, 0xdc, 0x10, 0x28, 0x60, 0x70, 0x01, 0x20,
   0x46, 0x0c, 0x0a, 0x00, 0x04, 0xc1, 0x40, 0x0d, 0xe6, 0x60, 0x19, 0x31, 0x28, 0x00, 0x10, 0x04,
   0x03, 0x34, 0xc0, 0x83, 0xa5, 0x8a, 0x32, 0xb8, 0x0a, 0x84, 0xdd, 0x0e, 0xe2, 0x2a, 0x83, 0x32,
   0x28, 0x83, 0x61, 0x03, 0x22, 0x50, 0x83, 0x01, 0xd8, 0x0e, 0x02, 0x33, 0x03, 0x33, 0x50, 0x83,
   0x61, 0x03, 0x22, 0x68, 0x06, 0x60, 0x3b, 0x88, 0xec, 0x0c, 0xce, 0xc0, 0x0c, 0x86, 0x0d, 0x88,
   0xa0, 0x19, 0x80, 0xed, 0x20, 0x34, 0x34, 0x40, 0x83, 0x35, 0x18, 0x36, 0x20, 0x82, 0x66, 0x00,
   0xb6, 0x83, 0xd8, 0xd2, 0x20, 0x0d, 0xcc, 0x60, 0xd8, 0x80, 0x08, 0x94, 0x01, 0xd8, 0x0e, 0x82,
   0x53, 0x03, 0x35, 0x28, 0x83, 0x0b, 0x8e, 0x3b, 0x6c, 0x40, 0x04, 0xcb, 0x00, 0x6c, 0x07, 0xe1,
   0xb1, 0x01, 0x1b, 0xb4, 0xc1, 0xb0, 0x01, 0x11, 0x24, 0x03, 0xb0, 0x1d, 0xc4, 0xd7, 0x06, 0x6d,
   0x50, 0x06, 0xc3, 0x06, 0x44, 0xe0, 0x06, 0x03, 0x80, 0xe1, 0x40, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x66, 0x63, 0x00, 0xd3, 0x14, 0x21, 0x81, 0xd5, 0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x04, 0x28, 0x55, 0x81, 0x62, 0x15, 0x28, 0x5e,
   0x01, 0xfa, 0x14, 0x01, 0x49, 0x46, 0x00, 0xa8, 0x30, 0x46, 0x00, 0x82, 0x20, 0x88, 0xfe, 0x02,
   0x00, 0x00, 0x00, 0x00, 0x33, 0x11, 0x17, 0x30, 0x06, 0xa3, 0x30, 0x62, 0x60, 0x00, 0x20, 0x08,
   0x06, 0x6c, 0x50, 0x06, 0x07, 0x61, 0x43, 0x10, 0x9f, 0x11, 0x03, 0x03, 0x00, 0x41, 0x30, 0x60,
   0x03, 0x34, 0x40, 0x0c, 0x13, 0x02, 0xfa, 0xec, 0xcb, 0x50, 0x64, 0xd9, 0xb0, 0x01, 0x11, 0x20,
   0x03, 0x30, 0x62, 0x80, 0x28, 0x20, 0x08, 0x06, 0x73, 0x50, 0x06, 0x8a, 0x50, 0x19, 0x18, 0x10,
   0x03, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x5b, 0x06, 0x23, 0x08, 0x07, 0x00, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x42, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x04, 0x28, 0x60, 0x81, 0xd2, 0x14, 0x28, 0x4e,
   0x81, 0x12, 0x16, 0x28, 0xbb, 0x22, 0x2a, 0x5a, 0x81, 0xf2, 0x14, 0x00, 0xc4, 0x07, 0x88, 0x31,
   0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x7d, 0x00, 0x06, 0x49, 0x30, 0x62, 0x50, 0x00, 0x20, 0x08,
   0x06, 0x68, 0xd0, 0x06, 0xc9, 0x88, 0x41, 0x01, 0x80, 0x20, 0x18, 0xa0, 0xc1, 0x1b, 0x24, 0x23,
   0x06, 0x05, 0x00, 0x82, 0x60, 0x80, 0x06, 0x71, 0x90, 0x8c, 0x18, 0x1c, 0x00, 0x08, 0x82, 0x81,
   0x1d, 0x9c, 0x41, 0x42, 0x74, 0xa3, 0x09, 0x01, 0x30, 0xdc, 0x10, 0x28, 0x60, 0x70, 0x01, 0x20,
   0x46, 0x0c, 0x0a, 0x00, 0x04, 0xc1, 0x40, 0x0d, 0xe6, 0x60, 0x19, 0x31, 0x28, 0x00, 0x10, 0x04,
   0x03, 0x34, 0xc0, 0x83, 0xa5, 0x8a, 0x32, 0xb8, 0x0a, 0x84, 0xdd, 0x0e, 0xe2, 0x2a, 0x83, 0x32,
   0x28, 0x83, 0x61, 0x03, 0x22, 0x28, 0x83, 0x01, 0xd8, 0x0e, 0x02, 0x33, 0x03, 0x33, 0x50, 0x83,
   0x61, 0x03, 0x22, 0x68, 0x06, 0x60, 0x3b, 0x88, 0xec, 0x0c, 0xce, 0xc0, 0x0c, 0x86, 0x0d, 0x88,
   0xa0, 0x19, 0x80, 0xed, 0x20, 0x34, 0x34, 0x40, 0x83, 0x35, 0x18, 0x36, 0x20, 0x82, 0x66, 0x00,
   0xb6, 0x83, 0xd8, 0xd2, 0x20, 0x0d, 0xcc, 0x60, 0xd8, 0x80, 0x08, 0x94, 0x01, 0xd8, 0x0e, 0x82,
   0x53, 0x03, 0x35, 0x28, 0x83, 0x0b, 0x8e, 0x3b, 0x6c, 0x40, 0x04, 0xcb, 0x00, 0x6c, 0x07, 0xe1,
   0xb1, 0x01, 0x1b, 0xb4, 0xc1, 0xb0, 0x01, 0x11, 0x24, 0x03, 0xb0, 0x1d, 0xc4, 0xd7, 0x06, 0x6d,
   0x50, 0x06, 0xc3, 0x06, 0x44, 0xe0, 0x06, 0x03, 0x80, 0xe1, 0x40, 0x00, 0x04, 0x00, 0x00, 0x00,
   0x66, 0x63, 0x00, 0xd3, 0x14, 0x21, 0x81, 0xd5, 0x1c, 0x0f, 0x80, 0x2d, 0x0e, 0x30, 0x00, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x13, 0x04, 0xc1, 0xde,
   0x0c, 0xc1, 0xf3, 0x50, 0x00, 0x18, 0x15, 0x54, 0x57, 0x81, 0xb5, 0xc3, 0x06, 0x04, 0x11, 0x0c,
   0x00, 0x86, 0x03, 0x01, 0x02, 0x00, 0x00, 0x00, 0x56, 0x43, 0x0c, 0xc0, 0x04, 0x00, 0x00, 0x00,
   0x01, 0x31, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x5b, 0x86, 0x20, 0x00, 0x87, 0x2d, 0x03, 0x11,
   0x80, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* 一个导出的修饰名、未修饰名、阶段（enum d3d12_shader_dxil_ray_stage）与码流里
 * 应当有的执行模型。 */
struct rtp_export {
   const char *mangled;
   const char *plain;
   unsigned stage;
   unsigned execution_model;
};

static const struct rtp_export rtp_exports[] = {
   { "?rtp_raygen@@YAXXZ", "rtp_raygen",
     D3D12_SHADER_DXIL_RAY_STAGE_RAY_GENERATION, SPIRV_EXEC_RAY_GENERATION_KHR },
   { "?rtp_miss0@@YAXURtpPayload@@@Z", "rtp_miss0",
     D3D12_SHADER_DXIL_RAY_STAGE_MISS, SPIRV_EXEC_MISS_KHR },
   { "?rtp_miss1@@YAXURtpPayload@@@Z", "rtp_miss1",
     D3D12_SHADER_DXIL_RAY_STAGE_MISS, SPIRV_EXEC_MISS_KHR },
   { "?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
     "rtp_hg0_chit", D3D12_SHADER_DXIL_RAY_STAGE_CLOSEST_HIT,
     SPIRV_EXEC_CLOSEST_HIT_KHR },
   { "?rtp_hg0_flat_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
     "rtp_hg0_flat_chit", D3D12_SHADER_DXIL_RAY_STAGE_CLOSEST_HIT,
     SPIRV_EXEC_CLOSEST_HIT_KHR },
   { "?rtp_hg1_ahit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
     "rtp_hg1_ahit", D3D12_SHADER_DXIL_RAY_STAGE_ANY_HIT,
     SPIRV_EXEC_ANY_HIT_KHR },
   { "?rtp_hg1_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
     "rtp_hg1_chit", D3D12_SHADER_DXIL_RAY_STAGE_CLOSEST_HIT,
     SPIRV_EXEC_CLOSEST_HIT_KHR },
   { "?rtp_hg2_isec@@YAXXZ", "rtp_hg2_isec",
     D3D12_SHADER_DXIL_RAY_STAGE_INTERSECTION, SPIRV_EXEC_INTERSECTION_KHR },
   { "?rtp_hg2_chit@@YAXURtpPayload@@URtpAttrib@@@Z", "rtp_hg2_chit",
     D3D12_SHADER_DXIL_RAY_STAGE_CLOSEST_HIT, SPIRV_EXEC_CLOSEST_HIT_KHR },
   { "?rtp_call@@YAXURtpCallData@@@Z", "rtp_call",
     D3D12_SHADER_DXIL_RAY_STAGE_CALLABLE, SPIRV_EXEC_CALLABLE_KHR },
};

static unsigned
rtp_export_count(void)
{
   return (unsigned)(sizeof(rtp_exports) / sizeof(rtp_exports[0]));
}

/* 探针的库对应的全局根签名：0 号根常量 b0（tmax、实例掩码、光线标志共 3 个双字）、
 * 1 号根 SRV t2（加速结构）、2 号描述符表（u0 一项，记录缓冲）。 */
static const struct d3d12_root_signature *
make_rtp_global(D3D12DDI_ROOT_PARAMETER_0013 *params,
                D3D12DDI_DESCRIPTOR_RANGE_0013 *range)
{
   root_constants_param(&params[0], 0, 0, 3);
   root_descriptor_param(&params[1], D3D12DDI_ROOT_PARAMETER_TYPE_SRV, 2, 0);
   range_init(range, D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 0, 0, 1);
   table_param(&params[2], range, 1);
   return create_rs_from_params(params, 3);
}

/* 译一个导出。失败时打印原因与日志并计入失败数，返回假。
 * 这一路不带管线配置（没有 ALLOW_OPACITY_MICROMAPS_0110），因此不透明度微图一项的
 * trace_ray_enabled 传 false：状态对象的建立入口才按管线配置算它
 * （rtso_translate_exports）。置位的一路由 case_raytracing_exports 末尾单独核对。 */
static int
rtp_translate(const char *mangled, const char *plain,
              const struct d3d12_root_signature *global,
              const struct d3d12_root_signature *local,
              struct d3d12_shader_dxil_output *out)
{
   const char *reason;

   memset(out, 0, sizeof(*out));
   reason = d3d12_shader_dxil_translate_export(rtp_library,
                                               sizeof(rtp_library), mangled,
                                               plain, global, local, 0u, false,
                                               out);
   if (reason != NULL || out->spirv == NULL || out->entry_point == NULL) {
      fprintf(stderr, "FAIL translate export %s: %s\n%s", plain,
              reason != NULL ? reason : "(null)", sink_buf);
      fails++;
      d3d12_shader_dxil_output_free(out);
      return 0;
   }
   return 1;
}

/* 一次拒绝：原因里要有 part 与 part2，没有码流，日志里有一行含 part。 */
static void
rtp_expect_reject(const char *title, const void *library, size_t size,
                  const char *mangled, const char *plain, const char *part,
                  const char *part2)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[3];
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   const struct d3d12_root_signature *global = make_rtp_global(params, &range);
   struct d3d12_shader_dxil_output out;
   const char *reason;

   CHECK(global != NULL);
   if (global == NULL)
      return;
   sink_reset();
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_export(library, size, mangled, plain,
                                               global, NULL, 0u, false, &out);
   if (reason == NULL || out.spirv != NULL || out.entry_point != NULL ||
       strstr(reason, part) == NULL ||
       (part2 != NULL && strstr(reason, part2) == NULL) ||
       !sink_contains("failed") || !sink_contains(part)) {
      fprintf(stderr, "FAIL reject %s: reason '%s'\n%s", title,
              reason != NULL ? reason : "(null)", sink_buf);
      fails++;
   }
   d3d12_shader_dxil_output_free(&out);
   destroy_root_signature();
   printf("%s: rejected, %s\n", title, part);
}

static void
case_raytracing_exports(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 params[3];
   D3D12DDI_ROOT_PARAMETER_0013 local_param[1];
   D3D12DDI_DESCRIPTOR_RANGE_0013 range;
   const struct d3d12_root_signature *global;
   const struct d3d12_root_signature *local;
   struct d3d12_shader_dxil_output out;
   unsigned i;

   global = make_rtp_global(params, &range);
   CHECK(global != NULL);
   root_constants_param(&local_param[0], 1, 0, 1);
   local = create_local_rs(local_param, 1);
   CHECK(local != NULL);
   if (global == NULL || local == NULL) {
      if (global != NULL)
         destroy_root_signature();
      if (local != NULL)
         destroy_local_rs();
      return;
   }

   /* 十个导出各译一次。记录选项只在这个单线程用例里打开。 */
   d3d12_shader_dxil_record_options_for_test(true);
   for (i = 0; i < rtp_export_count(); i++) {
      sink_reset();
      if (!rtp_translate(rtp_exports[i].mangled, rtp_exports[i].plain, global,
                         local, &out))
         continue;
      CHECK(out.spirv_size >= 20 && (out.spirv_size % 4) == 0);
      CHECK(spirv_magic(out.spirv) == 0x07230203u);
      CHECK(out.stage == D3D12_SHADER_DXIL_LIBRARY_KIND);
      CHECK(out.export_stage == rtp_exports[i].stage);
      CHECK(!out.unsupported);
      CHECK(out.entry_point != NULL && out.entry_point[0] != '\0');
      CHECK(spirv_entry_point_is(out.spirv, out.spirv_size,
                                 rtp_exports[i].execution_model,
                                 D3D12_SHADER_DXIL_SPIRV_ENTRY_POINT));
      /* 局部根签名不为空时翻译库为光追阶段声明着色器记录缓冲的变量。 */
      CHECK(spirv_has_storage_class(out.spirv, out.spirv_size,
                                    SPIRV_STORAGE_SHADER_RECORD_BUFFER));
      CHECK(d3d12_shader_dxil_option_added_for_test(
               DXIL_SPV_OPTION_SBT_DESCRIPTOR_SIZE_LOG2_FOR_TEST));
      printf("rt export: stage=%u (%s) spirv=%u\n", out.export_stage,
             d3d12_dxil_bindings_stage_name(out.export_stage),
             (unsigned)out.spirv_size);
      d3d12_shader_dxil_output_free(&out);
   }

   /* 不透明度微图一项（翻译库的 DXIL_SPV_OPTION_OPACITY_MICROMAP，选项号 53）：管线
    * 配置不带 0x400 时 trace_ray_enabled 为假、带时为真，legacy 一项两种情况下都为假，
    * 两种都加这一项（清位与不设这一项的结果相同）。载荷由模块按写进选项结构的字段
    * 记录（d3d12_shader_dxil_option_bits_for_test），取值写反或写死都会让下面几条断言
    * 失败。相关的一份译出后码流仍可读，说明这一项不改变没有 OMM 光线标志的着色器。 */
   {
      const unsigned opt_opacity_micromap = 53;
      const unsigned bit_trace_ray =
         D3D12_SHADER_DXIL_OPTION_BITS_OPACITY_MICROMAP_TRACE_RAY;
      const unsigned bit_legacy_sm =
         D3D12_SHADER_DXIL_OPTION_BITS_OPACITY_MICROMAP_LEGACY_SM;
      unsigned bits;

      sink_reset();
      memset(&out, 0, sizeof(out));
      CHECK(d3d12_shader_dxil_translate_export(
               rtp_library, sizeof(rtp_library), "?rtp_raygen@@YAXXZ",
               "rtp_raygen", global, local, 0u, false, &out) == NULL);
      CHECK(d3d12_shader_dxil_option_added_for_test(opt_opacity_micromap));
      /* 不带 0x400（allow_opacity_micromaps 为假）：trace_ray_enabled 为假。 */
      bits = d3d12_shader_dxil_option_bits_for_test(opt_opacity_micromap);
      CHECK((bits & bit_trace_ray) == 0);
      CHECK((bits & bit_legacy_sm) == 0);
      CHECK(bits == 0);
      CHECK(out.spirv_size >= 20 && spirv_magic(out.spirv) == 0x07230203u);
      d3d12_shader_dxil_output_free(&out);
      sink_reset();
      memset(&out, 0, sizeof(out));
      CHECK(d3d12_shader_dxil_translate_export(
               rtp_library, sizeof(rtp_library), "?rtp_raygen@@YAXXZ",
               "rtp_raygen", global, local, 0u, true, &out) == NULL);
      CHECK(d3d12_shader_dxil_option_added_for_test(opt_opacity_micromap));
      /* 带 0x400：trace_ray_enabled 为真，legacy 一项仍为假（只有它才不会给光线
       * 查询加执行模式 OpacityMicromapIdKHR）。 */
      bits = d3d12_shader_dxil_option_bits_for_test(opt_opacity_micromap);
      CHECK((bits & bit_trace_ray) != 0);
      CHECK((bits & bit_legacy_sm) == 0);
      CHECK(bits == bit_trace_ray);
      CHECK(out.spirv_size >= 20 && spirv_magic(out.spirv) == 0x07230203u);
      d3d12_shader_dxil_output_free(&out);
      printf("rt export: opacity micromap option added with and without the "
             "pipeline flag, trace_ray_enabled=%u, legacy_sm=0\n",
             (bits & bit_trace_ray) != 0);
   }
   d3d12_shader_dxil_record_options_for_test(false);

   /* 同一份库不带局部根签名：读 b1 的最近命中没有根参数覆盖 b1（空间 0、寄存器 1），
    * 拒绝时写全局那一次的原因。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   {
      const char *reason = d3d12_shader_dxil_translate_export(
         rtp_library, sizeof(rtp_library),
         "?rtp_hg0_chit@@YAXURtpPayload@@UBuiltInTriangleIntersectionAttributes@@@Z",
         "rtp_hg0_chit", global, NULL, 0u, false, &out);

      CHECK(reason != NULL);
      CHECK(out.spirv == NULL);
      if (reason != NULL) {
         CHECK(strstr(reason, "space=0, register=1") != NULL);
         CHECK(strstr(reason, "class=CBV") != NULL);
      }
      CHECK(sink_contains("class=CBV"));
      printf("rt export: closest hit without local root signature rejected\n");
   }
   d3d12_shader_dxil_output_free(&out);

   /* 不存在的修饰名：原因写出名字；同一原因的第二次只计数，不再写行。 */
   rtp_expect_reject("rt export missing name", rtp_library, sizeof(rtp_library),
                     "?rtp_none@@YAXXZ", "rtp_none", "no export named",
                     "rtp_none");
   /* 同一阶段同一原因第二次只计数：不重置日志计数时不再写行。 */
   memset(&out, 0, sizeof(out));
   CHECK(d3d12_shader_dxil_translate_export(rtp_library, sizeof(rtp_library),
                                            "?rtp_none@@YAXXZ", "rtp_none",
                                            global, local, 0u, false, &out) != NULL);
   CHECK(sink_count("no export named") == 1);
   d3d12_shader_dxil_output_free(&out);

   /* 不读局部根签名的导出在没有局部根签名时同样译得出，码流里没有着色器记录缓冲
    * 的变量（变量由局部根签名的计划带来）。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   CHECK(d3d12_shader_dxil_translate_export(rtp_library, sizeof(rtp_library),
                                            "?rtp_raygen@@YAXXZ", "rtp_raygen",
                                            global, NULL, 0u, false, &out) == NULL);
   CHECK(out.export_stage == D3D12_SHADER_DXIL_RAY_STAGE_RAY_GENERATION);
   CHECK(!spirv_has_storage_class(out.spirv, out.spirv_size,
                                 SPIRV_STORAGE_SHADER_RECORD_BUFFER));
   d3d12_shader_dxil_output_free(&out);

   /* 只给未修饰名：翻译库的入口表对非重载的导出记的是函数名本身，按它查得到。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   CHECK(d3d12_shader_dxil_translate_export(rtp_library, sizeof(rtp_library),
                                            NULL, "rtp_hg0_chit", global, local,
                                            0u, false, &out) == NULL);
   CHECK(out.export_stage == D3D12_SHADER_DXIL_RAY_STAGE_CLOSEST_HIT);
   CHECK(out.spirv != NULL);
   d3d12_shader_dxil_output_free(&out);

   /* 计算着色器的码流当库交入：入口种类是库（6），计算着色器是 5。cs_empty 是
    * 语料里的空计算着色器。 */
   rtp_expect_reject("rt export compute stream",
                     d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY].code,
                     d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY].size,
                     "?rtp_raygen@@YAXXZ", "rtp_raygen", "kind=5",
                     "entry kind=6");

   /* 码流为空与两个名字都为空各一例。 */
   rtp_expect_reject("rt export null stream", NULL, 0, "?rtp_raygen@@YAXXZ",
                     "rtp_raygen", "pDXILLibrary=NULL", NULL);
   rtp_expect_reject("rt export null name", rtp_library, sizeof(rtp_library),
                     NULL, NULL, "ExportNameMangled=NULL", NULL);

   destroy_local_rs();
   destroy_root_signature();
}

/* 一个解到局部根签名里两个静态采样器的光线追踪库：dxc 按 lib_6_3 编一个库，只有
 * 一个导出——未命中着色器 rtl_samp_miss 用 t0 与 s0、s1 采样。字节取自容器
 * （1864 字节，程序头 0x00060063、DXIL 版本 0x00000103、位码 1840 字节）的 DXIL
 * 部分，与运行时交给驱动的一样从程序头开始。库的原型：
 *
 *   struct RtlPayload { float4 value; };
 *   Texture2D<float4> g_tex : register(t0, space0);
 *   SamplerState g_point : register(s0, space0);
 *   SamplerState g_linear : register(s1, space0);
 *   [shader("miss")]
 *   void rtl_samp_miss(inout RtlPayload payload)
 *   {
 *      payload.value = g_tex.SampleLevel(g_point, float2(0.25, 0.5), 0.0) +
 *                      g_tex.SampleLevel(g_linear, float2(0.75, 0.5), 0.0);
 *   }
 */
static const unsigned char rtl_sampler_library[1864] = {
   0x63, 0x00, 0x06, 0x00, 0xd2, 0x01, 0x00, 0x00, 0x44, 0x58, 0x49, 0x4c, 0x03, 0x01, 0x00, 0x00,
   0x10, 0x00, 0x00, 0x00, 0x30, 0x07, 0x00, 0x00, 0x42, 0x43, 0xc0, 0xde, 0x21, 0x0c, 0x00, 0x00,
   0xc9, 0x01, 0x00, 0x00, 0x0b, 0x82, 0x20, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x07, 0x81, 0x23, 0x91, 0x41, 0xc8, 0x04, 0x49, 0x06, 0x10, 0x32, 0x39, 0x92, 0x01, 0x84, 0x0c,
   0x25, 0x05, 0x08, 0x19, 0x1e, 0x04, 0x8b, 0x62, 0x80, 0x14, 0x45, 0x02, 0x42, 0x92, 0x0b, 0x42,
   0xa4, 0x10, 0x32, 0x14, 0x38, 0x08, 0x18, 0x4b, 0x0a, 0x32, 0x52, 0x88, 0x48, 0x90, 0x14, 0x20,
   0x43, 0x46, 0x88, 0xa5, 0x00, 0x19, 0x32, 0x42, 0xe4, 0x48, 0x0e, 0x90, 0x91, 0x22, 0xc4, 0x50,
   0x41, 0x51, 0x81, 0x8c, 0xe1, 0x83, 0xe5, 0x8a, 0x04, 0x29, 0x46, 0x06, 0x51, 0x18, 0x00, 0x00,
   0x07, 0x00, 0x00, 0x00, 0x1b, 0x8c, 0x20, 0x00, 0x12, 0x60, 0xd9, 0x40, 0x08, 0xff, 0xff, 0xff,
   0xff, 0x3f, 0x00, 0xd2, 0x06, 0x63, 0xf8, 0xff, 0xff, 0xff, 0xff, 0x01, 0x90, 0x80, 0x0a, 0x00,
   0x49, 0x18, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x84, 0x40, 0x98, 0x10, 0x0c, 0x00, 0x00,
   0x89, 0x20, 0x00, 0x00, 0x44, 0x00, 0x00, 0x00, 0x32, 0x22, 0x48, 0x09, 0x20, 0x64, 0x85, 0x04,
   0x93, 0x22, 0xa4, 0x84, 0x04, 0x93, 0x22, 0xe3, 0x84, 0xa1, 0x90, 0x14, 0x12, 0x4c, 0x8a, 0x8c,
   0x0b, 0x84, 0xa4, 0x4c, 0x10, 0x64, 0x33, 0x00, 0xc3, 0x08, 0x04, 0x30, 0x47, 0x00, 0x06, 0x33,
   0xb5, 0xc1, 0x38, 0xb0, 0x43, 0x38, 0xcc, 0xc3, 0x3c, 0xb8, 0x01, 0x2d, 0x94, 0x03, 0x3e, 0xd0,
   0x43, 0x3d, 0xc8, 0x43, 0x39, 0xc8, 0x01, 0x29, 0xf0, 0x81, 0x3d, 0x94, 0xc3, 0x38, 0xd0, 0xc3,
   0x3b, 0xc8, 0x03, 0x1f, 0x98, 0x03, 0x3b, 0xbc, 0x43, 0x38, 0xd0, 0x03, 0x1b, 0x80, 0x01, 0x1d,
   0xf8, 0x01, 0x18, 0xf8, 0x81, 0x1e, 0xe8, 0x41, 0x3b, 0xa4, 0x03, 0x3c, 0xcc, 0xc3, 0x2f, 0xd0,
   0x43, 0x3e, 0xc0, 0x43, 0x39, 0xa0, 0x40, 0xcc, 0x24, 0x06, 0xe3, 0xc0, 0x0e, 0xe1, 0x30, 0x0f,
   0xf3, 0xe0, 0x06, 0xb4, 0x50, 0x0e, 0xf8, 0x40, 0x0f, 0xf5, 0x20, 0x0f, 0xe5, 0x20, 0x07, 0xa4,
   0xc0, 0x07, 0xf6, 0x50, 0x0e, 0xe3, 0x40, 0x0f, 0xef, 0x20, 0x0f, 0x7c, 0x60, 0x0e, 0xec, 0xf0,
   0x0e, 0xe1, 0x40, 0x0f, 0x6c, 0x00, 0x06, 0x74, 0xe0, 0x07, 0x60, 0xe0, 0x07, 0x48, 0x08, 0x83,
   0xc8, 0x4d, 0xd2, 0x14, 0x51, 0xc2, 0xe4, 0xb3, 0x00, 0xf3, 0x2c, 0x44, 0xc4, 0x4e, 0xc0, 0x44,
   0xa0, 0x40, 0x90, 0x19, 0x01, 0xb8, 0x48, 0x9a, 0x22, 0x4a, 0x98, 0xfc, 0x75, 0x5a, 0x52, 0x00,
   0x5b, 0x1c, 0x60, 0x40, 0x41, 0xa0, 0x54, 0x04, 0xa4, 0x68, 0xdd, 0x34, 0x5c, 0xfe, 0x84, 0x3d,
   0x84, 0xe4, 0xaf, 0x84, 0xb4, 0x12, 0x93, 0x5f, 0xdc, 0x36, 0x2a, 0x00, 0x00, 0x40, 0xcc, 0x11,
   0x20, 0xe4, 0xee, 0x19, 0x2e, 0x7f, 0xc2, 0x1e, 0x42, 0xf2, 0x43, 0xa0, 0x19, 0x16, 0x02, 0x05,
   0xaf, 0x30, 0x4d, 0x40, 0x08, 0x00, 0x00, 0x42, 0x08, 0x40, 0xb1, 0x0c, 0x50, 0x10, 0x9a, 0x65,
   0x80, 0xc2, 0x50, 0x1d, 0x08, 0xa0, 0x00, 0x00, 0x13, 0x14, 0x72, 0xc0, 0x87, 0x74, 0x60, 0x87,
   0x36, 0x68, 0x87, 0x79, 0x68, 0x03, 0x72, 0xc0, 0x87, 0x0d, 0xaf, 0x50, 0x0e, 0x6d, 0xd0, 0x0e,
   0x7a, 0x50, 0x0e, 0x6d, 0x00, 0x0f, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d,
   0x90, 0x0e, 0x71, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x78, 0xa0, 0x07, 0x73, 0x20,
   0x07, 0x6d, 0x90, 0x0e, 0x71, 0x60, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0, 0x06, 0xe9, 0x30, 0x07,
   0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x76, 0x40, 0x07, 0x7a, 0x60, 0x07, 0x74,
   0xd0, 0x06, 0xe6, 0x10, 0x07, 0x76, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x60, 0x0e, 0x73, 0x20,
   0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0, 0x06, 0xe6, 0x60, 0x07, 0x74, 0xa0, 0x07, 0x76, 0x40, 0x07,
   0x6d, 0xe0, 0x0e, 0x78, 0xa0, 0x07, 0x71, 0x60, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x76,
   0x40, 0x07, 0x3a, 0x0f, 0x64, 0x90, 0x21, 0x23, 0x45, 0x44, 0x00, 0x72, 0x00, 0xc0, 0xf4, 0x00,
   0x80, 0xe9, 0x01, 0x00, 0x0f, 0x79, 0x16, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x00, 0x18, 0xf2, 0x44, 0x40, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x30, 0xe4,
   0x99, 0x80, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0xc8, 0x53, 0x01, 0x01,
   0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x16, 0x08, 0x00, 0x08, 0x00, 0x00, 0x00,
   0x32, 0x1e, 0x98, 0x14, 0x19, 0x11, 0x4c, 0x90, 0x8c, 0x09, 0x26, 0x47, 0xc6, 0x04, 0x43, 0x12,
   0x25, 0x50, 0x06, 0x05, 0x51, 0x0c, 0x23, 0x00, 0x45, 0x50, 0x12, 0x65, 0x51, 0x20, 0xa5, 0x00,
   0x79, 0x18, 0x00, 0x00, 0x5b, 0x00, 0x00, 0x00, 0x1a, 0x03, 0x4c, 0x90, 0x46, 0x02, 0x13, 0x44,
   0x8f, 0x0c, 0x6f, 0xec, 0xed, 0x4d, 0x0c, 0x24, 0xc6, 0x05, 0xc7, 0x45, 0xa6, 0x06, 0x46, 0xc6,
   0x25, 0x26, 0x06, 0x04, 0x45, 0x66, 0x26, 0x27, 0x47, 0x26, 0xa6, 0x46, 0x46, 0x26, 0x65, 0x43,
   0x10, 0x4c, 0x10, 0x84, 0x63, 0x82, 0x20, 0x20, 0x1b, 0x84, 0x81, 0x98, 0x20, 0x08, 0xc9, 0x06,
   0x61, 0x30, 0x38, 0xb0, 0xa5, 0x89, 0x4d, 0x10, 0x04, 0x65, 0xc3, 0x80, 0x24, 0xc4, 0x04, 0x41,
   0x58, 0x26, 0x08, 0x05, 0xc0, 0xe2, 0xec, 0x8b, 0xae, 0x0c, 0x6f, 0x82, 0x20, 0x30, 0x13, 0x04,
   0xa1, 0xd9, 0x20, 0x2c, 0xcf, 0x86, 0x64, 0x61, 0x9a, 0x65, 0x19, 0x9c, 0x05, 0xda, 0x10, 0x44,
   0x13, 0x84, 0x23, 0xe0, 0x71, 0xf6, 0x05, 0xf7, 0x96, 0xe6, 0x46, 0xb7, 0x01, 0x59, 0x26, 0x6a,
   0x59, 0x86, 0x05, 0x98, 0x20, 0x1c, 0x02, 0x91, 0xb3, 0x2f, 0xb6, 0x34, 0xb7, 0xb2, 0x30, 0xb9,
   0x0d, 0xc8, 0x60, 0x5d, 0xcb, 0x30, 0x2c, 0xc0, 0x06, 0xa1, 0xc2, 0x36, 0x10, 0x12, 0x00, 0x64,
   0x13, 0x04, 0x66, 0xd8, 0x00, 0x6c, 0x18, 0x06, 0x8e, 0xdb, 0x30, 0x38, 0x1c, 0xb7, 0x41, 0xe8,
   0xbc, 0x0d, 0xc3, 0xb0, 0x7d, 0x04, 0x36, 0x14, 0x40, 0x18, 0x00, 0x1a, 0xc0, 0x31, 0x08, 0xf8,
   0x91, 0xa3, 0x63, 0xfb, 0x9a, 0x0b, 0x6b, 0x83, 0xfb, 0x6a, 0x4b, 0x9b, 0x9b, 0x03, 0x02, 0xca,
   0x0a, 0xc2, 0xaa, 0x92, 0xa2, 0x63, 0x83, 0x0a, 0xcb, 0x63, 0x7b, 0x0b, 0x23, 0x03, 0x02, 0x02,
   0xd2, 0x9a, 0x20, 0x08, 0xce, 0x04, 0x41, 0x78, 0x26, 0x08, 0x02, 0xb4, 0x21, 0x58, 0x36, 0x18,
   0x06, 0x19, 0x24, 0x65, 0x60, 0x06, 0x67, 0xb0, 0xa1, 0xd8, 0xc6, 0x00, 0x00, 0xd0, 0xa0, 0x0a,
   0x1b, 0x9b, 0x5d, 0x9b, 0x4b, 0x1a, 0x59, 0x99, 0x1b, 0xdd, 0x94, 0x20, 0xa8, 0x42, 0x86, 0xe7,
   0x62, 0x57, 0x26, 0x37, 0x97, 0xf6, 0xe6, 0x36, 0x25, 0x20, 0x9a, 0x90, 0xe1, 0xb9, 0xd8, 0x85,
   0xb1, 0xd9, 0x95, 0xc9, 0x4d, 0x09, 0x8c, 0x3a, 0x64, 0x78, 0x2e, 0x73, 0x68, 0x61, 0x64, 0x65,
   0x72, 0x4d, 0x6f, 0x64, 0x65, 0x6c, 0x53, 0x82, 0xa4, 0x0c, 0x19, 0x9e, 0x8b, 0x5c, 0xd9, 0xdc,
   0x5b, 0x9d, 0xdc, 0x58, 0xd9, 0xdc, 0x94, 0x20, 0xab, 0x44, 0x86, 0xe7, 0x42, 0x97, 0x07, 0x57,
   0x16, 0xe4, 0xe6, 0xf6, 0x46, 0x17, 0x46, 0x97, 0xf6, 0xe6, 0x36, 0x37, 0x25, 0xf8, 0xea, 0x90,
   0xe1, 0xb9, 0x94, 0xb9, 0xd1, 0xc9, 0xe5, 0x41, 0xbd, 0xa5, 0xb9, 0xd1, 0xcd, 0x4d, 0x11, 0xc2,
   0x00, 0x0d, 0x00, 0x00, 0x79, 0x18, 0x00, 0x00, 0x4c, 0x00, 0x00, 0x00, 0x33, 0x08, 0x80, 0x1c,
   0xc4, 0xe1, 0x1c, 0x66, 0x14, 0x01, 0x3d, 0x88, 0x43, 0x38, 0x84, 0xc3, 0x8c, 0x42, 0x80, 0x07,
   0x79, 0x78, 0x07, 0x73, 0x98, 0x71, 0x0c, 0xe6, 0x00, 0x0f, 0xed, 0x10, 0x0e, 0xf4, 0x80, 0x0e,
   0x33, 0x0c, 0x42, 0x1e, 0xc2, 0xc1, 0x1d, 0xce, 0xa1, 0x1c, 0x66, 0x30, 0x05, 0x3d, 0x88, 0x43,
   0x38, 0x84, 0x83, 0x1b, 0xcc, 0x03, 0x3d, 0xc8, 0x43, 0x3d, 0x8c, 0x03, 0x3d, 0xcc, 0x78, 0x8c,
   0x74, 0x70, 0x07, 0x7b, 0x08, 0x07, 0x79, 0x48, 0x87, 0x70, 0x70, 0x07, 0x7a, 0x70, 0x03, 0x76,
   0x78, 0x87, 0x70, 0x20, 0x87, 0x19, 0xcc, 0x11, 0x0e, 0xec, 0x90, 0x0e, 0xe1, 0x30, 0x0f, 0x6e,
   0x30, 0x0f, 0xe3, 0xf0, 0x0e, 0xf0, 0x50, 0x0e, 0x33, 0x10, 0xc4, 0x1d, 0xde, 0x21, 0x1c, 0xd8,
   0x21, 0x1d, 0xc2, 0x61, 0x1e, 0x66, 0x30, 0x89, 0x3b, 0xbc, 0x83, 0x3b, 0xd0, 0x43, 0x39, 0xb4,
   0x03, 0x3c, 0xbc, 0x83, 0x3c, 0x84, 0x03, 0x3b, 0xcc, 0xf0, 0x14, 0x76, 0x60, 0x07, 0x7b, 0x68,
   0x07, 0x37, 0x68, 0x87, 0x72, 0x68, 0x07, 0x37, 0x80, 0x87, 0x70, 0x90, 0x87, 0x70, 0x60, 0x07,
   0x76, 0x28, 0x07, 0x76, 0xf8, 0x05, 0x76, 0x78, 0x87, 0x77, 0x80, 0x87, 0x5f, 0x08, 0x87, 0x71,
   0x18, 0x87, 0x72, 0x98, 0x87, 0x79, 0x98, 0x81, 0x2c, 0xee, 0xf0, 0x0e, 0xee, 0xe0, 0x0e, 0xf5,
   0xc0, 0x0e, 0xec, 0x30, 0x03, 0x62, 0xc8, 0xa1, 0x1c, 0xe4, 0xa1, 0x1c, 0xcc, 0xa1, 0x1c, 0xe4,
   0xa1, 0x1c, 0xdc, 0x61, 0x1c, 0xca, 0x21, 0x1c, 0xc4, 0x81, 0x1d, 0xca, 0x61, 0x06, 0xd6, 0x90,
   0x43, 0x39, 0xc8, 0x43, 0x39, 0x98, 0x43, 0x39, 0xc8, 0x43, 0x39, 0xb8, 0xc3, 0x38, 0x94, 0x43,
   0x38, 0x88, 0x03, 0x3b, 0x94, 0xc3, 0x2f, 0xbc, 0x83, 0x3c, 0xfc, 0x82, 0x3b, 0xd4, 0x03, 0x3b,
   0xb0, 0xc3, 0x8c, 0xc8, 0x21, 0x07, 0x7c, 0x70, 0x03, 0x72, 0x10, 0x87, 0x73, 0x70, 0x03, 0x7b,
   0x08, 0x07, 0x79, 0x60, 0x87, 0x70, 0xc8, 0x87, 0x77, 0xa8, 0x07, 0x7a, 0x98, 0x81, 0x3c, 0xe4,
   0x80, 0x0f, 0x6e, 0x40, 0x0f, 0xe5, 0xd0, 0x0e, 0xf0, 0x00, 0x00, 0x00, 0x71, 0x20, 0x00, 0x00,
   0x3c, 0x00, 0x00, 0x00, 0x25, 0xd0, 0x05, 0x7e, 0xe7, 0x2f, 0x3b, 0xed, 0x2e, 0x87, 0xe5, 0x40,
   0xe0, 0xac, 0x3a, 0x0d, 0xb7, 0xe1, 0xec, 0xb2, 0x7c, 0x4a, 0x0f, 0xd3, 0xcb, 0x40, 0x60, 0xb0,
   0x02, 0xb8, 0xc0, 0xef, 0xfc, 0x85, 0xbf, 0xd3, 0x6e, 0x3a, 0x10, 0x38, 0xab, 0x4e, 0xc3, 0x6d,
   0x38, 0xbb, 0x2c, 0x9f, 0xd2, 0xc3, 0xf4, 0x32, 0x10, 0x18, 0x2c, 0x00, 0x35, 0x08, 0xfc, 0xce,
   0x5f, 0x7a, 0x19, 0x0f, 0x04, 0xce, 0xac, 0x3f, 0x12, 0xb5, 0x8c, 0xa7, 0xd7, 0xe5, 0x65, 0x19,
   0x11, 0x68, 0xfd, 0x91, 0xec, 0xe5, 0x31, 0xfd, 0x2d, 0x07, 0x36, 0x49, 0xb0, 0x19, 0x10, 0x08,
   0x04, 0x06, 0x6b, 0x60, 0x0c, 0x02, 0x3f, 0x39, 0x9d, 0xfd, 0x9d, 0x87, 0xdb, 0xf0, 0x6f, 0x3b,
   0x3d, 0x9f, 0x03, 0x81, 0xd9, 0x20, 0xb6, 0x2a, 0xa5, 0xb3, 0xa1, 0xe1, 0x3c, 0xfb, 0x1d, 0x26,
   0x03, 0x81, 0x40, 0x6d, 0x15, 0xec, 0x01, 0x19, 0xef, 0x7a, 0xc3, 0x5d, 0x63, 0x79, 0x39, 0x4c,
   0x2f, 0x23, 0xc3, 0x6e, 0x32, 0xbb, 0x6c, 0x7c, 0xcb, 0x99, 0x69, 0xb1, 0x6b, 0xcc, 0x0e, 0xcf,
   0xe7, 0x2e, 0x6a, 0x19, 0x4f, 0xaf, 0xcb, 0xcb, 0x32, 0x22, 0xcf, 0x5e, 0x1e, 0xd3, 0xdf, 0x72,
   0x9e, 0x99, 0xfd, 0x0e, 0xd3, 0x59, 0x20, 0x9a, 0x0f, 0xe4, 0x33, 0x03, 0x36, 0x18, 0x2e, 0xdf,
   0x79, 0x7c, 0x21, 0x22, 0x80, 0x89, 0x08, 0x81, 0x66, 0x58, 0x88, 0xcf, 0x89, 0x4a, 0x24, 0xf0,
   0xa5, 0x29, 0xa2, 0x84, 0xc9, 0x67, 0x01, 0xe6, 0x59, 0x88, 0x88, 0x9d, 0x80, 0x89, 0x30, 0x82,
   0x6a, 0xb8, 0x7c, 0xe7, 0xf1, 0x25, 0x80, 0x79, 0x16, 0xa2, 0x24, 0x2a, 0x62, 0xf1, 0x8b, 0xdb,
   0x06, 0x00, 0x00, 0x00, 0x61, 0x20, 0x00, 0x00, 0x36, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c,
   0x10, 0x00, 0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x24, 0x66, 0x00, 0x8a, 0xaf, 0x80, 0x05, 0x08,
   0x8c, 0x11, 0x80, 0x20, 0x08, 0xa2, 0xdf, 0x18, 0x01, 0x08, 0x82, 0x20, 0xfd, 0x51, 0x98, 0x01,
   0x20, 0x30, 0x02, 0x30, 0x46, 0x00, 0x82, 0x20, 0x08, 0x7f, 0x33, 0x00, 0x00, 0x00, 0x00, 0x00,
   0x94, 0x99, 0x41, 0x9b, 0x19, 0xd4, 0x91, 0x31, 0x62, 0x60, 0x00, 0x20, 0x08, 0x06, 0x53, 0xa6,
   0x04, 0x23, 0x06, 0x06, 0x00, 0x82, 0x60, 0x50, 0x65, 0xcb, 0x30, 0x62, 0xf0, 0x00, 0x20, 0x08,
   0x06, 0x11, 0xd7, 0x08, 0xc1, 0x72, 0x18, 0x46, 0x55, 0x39, 0xc8, 0x68, 0x42, 0x00, 0x8c, 0x26,
   0x08, 0xc1, 0x68, 0xc2, 0x20, 0x8c, 0x26, 0x10, 0xc3, 0x88, 0x81, 0x01, 0x80, 0x20, 0x18, 0x54,
   0x5f, 0xa4, 0x8c, 0x18, 0x3c, 0x00, 0x08, 0x82, 0x41, 0x24, 0x06, 0x13, 0x12, 0x40, 0x0d, 0xc3,
   0x6c, 0x1b, 0xe5, 0x8c, 0x26, 0x04, 0xc0, 0x68, 0x82, 0x10, 0x8c, 0x26, 0x0c, 0xc2, 0x68, 0x02,
   0x31, 0x18, 0xa1, 0xc0, 0xc7, 0x08, 0x05, 0x3e, 0x46, 0x28, 0xf0, 0x31, 0x42, 0x81, 0xcf, 0x1c,
   0x03, 0x46, 0x90, 0xc1, 0x1c, 0x43, 0x40, 0xa4, 0xc1, 0x1c, 0x43, 0x40, 0x94, 0xc1, 0x1c, 0x43,
   0x40, 0xa8, 0xc1, 0x4e, 0x83, 0x18, 0xa0, 0x01, 0x1a, 0x0c, 0x1b, 0x10, 0x81, 0x30, 0x00, 0x18,
   0x0e, 0x04, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x16, 0x71, 0x3c, 0x00, 0xb6, 0x38, 0xc0, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* 建一个带静态采样器的局部根签名：参数与静态采样器由调用方给，Flags 取
 * LOCAL_ROOT_SIGNATURE（与运行时交下的局部根签名同形），NodeMask 取 1。 */
static const struct d3d12_root_signature *
create_local_rs_samplers(D3D12DDI_ROOT_PARAMETER_0013 *params, UINT count,
                         const D3D12DDI_STATIC_SAMPLER_0100 *samplers,
                         UINT sampler_count)
{
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   SIZE_T n;

   memset(&rs, 0, sizeof(rs));
   rs.NumParameters = count;
   rs.pRootParameters = params;
   rs.NumStaticSamplers = sampler_count;
   rs.pStaticSamplers = samplers;
   rs.Flags = D3D12DDI_ROOT_SIGNATURE_FLAG_LOCAL_ROOT_SIGNATURE;
   memset(&args, 0, sizeof(args));
   args.Version = D3D12_RSIG_VERSION_1_2;
   args.pRootSignature_1_2 = &rs;
   args.NodeMask = 1;
   memset(priv_local.bytes, GUARD_BYTE, sizeof(priv_local.bytes));
   n = d3d12_root_signature_calc_private_size(make_device(), &args);
   if (n == 0 || n > PRIV_BYTES)
      return NULL;
   if (d3d12_root_signature_create(make_device(), &args,
                                   make_root_signature_local()) != S_OK)
      return NULL;
   return (const struct d3d12_root_signature *)priv_local.bytes;
}

/* 码流里描述符落在第 set 套上的绑定号，按升序写进 bindings 并返回项数（至多 cap
 * 项）。变量在码流里的先后不作断言的一部分，因此排序后比较。 */
static unsigned
spirv_bindings_of_set(const struct d3d12_shader_dxil_output *out, uint32_t set,
                      uint32_t *bindings, unsigned cap)
{
   const uint32_t *words = (const uint32_t *)out->spirv;
   size_t n = out->spirv_size / 4u;
   uint32_t ids[16];
   unsigned id_count = 0;
   unsigned found = 0;
   unsigned a, b;
   size_t i = 5;

   while (words != NULL && i < n) {
      const uint32_t count = words[i] >> 16;

      if (count == 0 || i + count > n)
         break;
      if ((words[i] & 0xffffu) == 71u && count >= 4 && words[i + 2] == 34u &&
          words[i + 3] == set && id_count < 16u)
         ids[id_count++] = words[i + 1];
      i += count;
   }
   i = 5;
   while (words != NULL && i < n) {
      const uint32_t count = words[i] >> 16;

      if (count == 0 || i + count > n)
         break;
      if ((words[i] & 0xffffu) == 71u && count >= 4 && words[i + 2] == 33u) {
         for (a = 0; a < id_count && found < cap; a++) {
            if (ids[a] == words[i + 1])
               bindings[found++] = words[i + 3];
         }
      }
      i += count;
   }
   for (a = 1; a < found; a++) {
      const uint32_t value = bindings[a];

      for (b = a; b > 0 && bindings[b - 1] > value; b--)
         bindings[b] = bindings[b - 1];
      bindings[b] = value;
   }
   return found;
}

/* 局部根签名的静态采样器在第 3 套上的绑定号：状态对象把各局部根签名的块接在全局
 * 之后，翻译一个导出时把那个块的起点交进来（local_sampler_base）。同一份库用同一
 * 个局部根签名译两次：起点 0 时两个采样器落在 0 号与 1 号绑定，起点 3 时落在 3 号
 * 与 4 号——起点算错时着色器读到别的采样器，绑定号随之不对。不带局部根签名时 s0
 * 与 s1 按没有根参数覆盖拒绝（t0 由全局根签名覆盖，拒绝只落在采样器上）。 */
static void
case_raytracing_local_samplers(void)
{
   D3D12DDI_ROOT_PARAMETER_0013 global_param[2];
   D3D12DDI_DESCRIPTOR_RANGE_0013 global_range;
   D3D12DDI_STATIC_SAMPLER_0100 samplers[2];
   const struct d3d12_root_signature *global;
   const struct d3d12_root_signature *local;
   struct d3d12_shader_dxil_output out;
   uint32_t bindings[8];
   const char *reason;
   UINT i;

   /* 全局根签名：0 号根常量 b0（3 个双字）与一张只有 SRV 范围 t0 的描述符表（纹理
    * 不能落在根描述符上）。库的导出不读 b0，t0 由这张表覆盖。 */
   root_constants_param(&global_param[0], 0, 0, 3);
   range_init(&global_range, D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV, 0, 0, 1);
   table_param(&global_param[1], &global_range, 1);
   global = create_rs_from_params(global_param, 2);
   CHECK(global != NULL);

   /* 局部根签名没有根参数、只有两个静态采样器 s0、s1（都在空间 0）：采样器不占
    * 寄存器区间，与全局根签名不重叠。 */
   memset(samplers, 0, sizeof(samplers));
   for (i = 0; i < 2; i++) {
      samplers[i].Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
      samplers[i].AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      samplers[i].AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      samplers[i].AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      samplers[i].MaxAnisotropy = 1;
      samplers[i].ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
      samplers[i].ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
      samplers[i].ShaderRegister = i;
      samplers[i].RegisterSpace = 0;
   }
   local = create_local_rs_samplers(NULL, 0, samplers, 2);
   CHECK(local != NULL);
   if (global == NULL || local == NULL) {
      if (local != NULL)
         destroy_local_rs();
      if (global != NULL)
         destroy_root_signature();
      return;
   }

   /* 起点 0：两个采样器落在 0 号与 1 号绑定。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_export(
      rtl_sampler_library, sizeof(rtl_sampler_library), NULL, "rtl_samp_miss",
      global, local, 0u, false, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   CHECK(out.export_stage == D3D12_SHADER_DXIL_RAY_STAGE_MISS);
   if (reason == NULL) {
      CHECK(spirv_bindings_of_set(&out, D3D12_BIND_SET_STATIC_SAMPLERS, bindings,
                                  8) == 2);
      CHECK(bindings[0] == 0 && bindings[1] == 1);
      printf("rt local samplers: base 0 binds 0 and 1\n");
   }
   d3d12_shader_dxil_output_free(&out);

   /* 起点 3（全局两个采样器、前面还有一个带一个采样器的局部根签名）：落在 3 号
    * 与 4 号，不再与全局的 0、1 号混在一起。 */
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_export(
      rtl_sampler_library, sizeof(rtl_sampler_library), NULL, "rtl_samp_miss",
      global, local, 3u, false, &out);
   CHECK(reason == NULL && out.spirv != NULL);
   if (reason == NULL) {
      CHECK(spirv_bindings_of_set(&out, D3D12_BIND_SET_STATIC_SAMPLERS, bindings,
                                  8) == 2);
      CHECK(bindings[0] == 3 && bindings[1] == 4);
      printf("rt local samplers: base 3 binds 3 and 4\n");
   }
   d3d12_shader_dxil_output_free(&out);

   /* 不带局部根签名：s0 与 s1 都没有根参数覆盖，拒绝并写出类别、空间与寄存器。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_export(
      rtl_sampler_library, sizeof(rtl_sampler_library), NULL, "rtl_samp_miss",
      global, NULL, 0u, false, &out);
   CHECK(reason != NULL && out.spirv == NULL);
   CHECK(reason != NULL && strstr(reason, "class=SAMPLER") != NULL);
   CHECK(reason != NULL && strstr(reason, "space=0, register=0") != NULL);
   d3d12_shader_dxil_output_free(&out);

   destroy_local_rs();
   destroy_root_signature();
}

/* 着色器模型 6.5 的库与 GeometryIndex()：dxc 按 lib_6_5 编一个库，只有一个导出
 * gi_chit（最近命中，把 GeometryIndex() 写进载荷）。字节取自 dxc 按 lib_6_5 编
 * gi_check.hlsl 得到的容器里 DXIL 部分的 1280 字节（程序头 0x00060065、DXIL 版本
 * 0x00000105 即 DXIL 1.5、位码 1256 字节），与运行时经 DXIL_LIBRARY 子对象交给驱动
 * 的一样从程序头开始。库的原型：
 *
 *   struct P { uint v; };
 *   RWStructuredBuffer<uint> g_out : register(u0);
 *   [shader("closesthit")]
 *   void gi_chit(inout P p, in BuiltInTriangleIntersectionAttributes a)
 *   {
 *      p.v = GeometryIndex();
 *   }
 *
 * 译出的 SPIR-V 里几何号是 BuiltIn RayGeometryIndexKHR（5352）的变量：翻译库把 DXIL
 * 的 GeometryIndex（操作码 213）译成这个内建变量
 * [参考: ext-src/DirectXShaderCompiler-docs/docs/DXIL.rst]；PanVK 的两条编译路径都降低
 * 它（nir_intrinsic_load_ray_geometry_index），因此整条路不需要改翻译库与 PanVK。
 */
static const unsigned char gi_library[1280] = {
   0x65, 0x00, 0x06, 0x00, 0x40, 0x01, 0x00, 0x00, 0x44, 0x58, 0x49, 0x4c, 0x05, 0x01, 0x00, 0x00,
   0x10, 0x00, 0x00, 0x00, 0xe8, 0x04, 0x00, 0x00, 0x42, 0x43, 0xc0, 0xde, 0x21, 0x0c, 0x00, 0x00,
   0x37, 0x01, 0x00, 0x00, 0x0b, 0x82, 0x20, 0x00, 0x02, 0x00, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x07, 0x81, 0x23, 0x91, 0x41, 0xc8, 0x04, 0x49, 0x06, 0x10, 0x32, 0x39, 0x92, 0x01, 0x84, 0x0c,
   0x25, 0x05, 0x08, 0x19, 0x1e, 0x04, 0x8b, 0x62, 0x80, 0x10, 0x45, 0x02, 0x42, 0x92, 0x0b, 0x42,
   0x84, 0x10, 0x32, 0x14, 0x38, 0x08, 0x18, 0x4b, 0x0a, 0x32, 0x42, 0x88, 0x48, 0x90, 0x14, 0x20,
   0x43, 0x46, 0x88, 0xa5, 0x00, 0x19, 0x32, 0x42, 0xe4, 0x48, 0x0e, 0x90, 0x11, 0x22, 0xc4, 0x50,
   0x41, 0x51, 0x81, 0x8c, 0xe1, 0x83, 0xe5, 0x8a, 0x04, 0x21, 0x46, 0x06, 0x51, 0x18, 0x00, 0x00,
   0x09, 0x00, 0x00, 0x00, 0x1b, 0x8c, 0x20, 0x00, 0x12, 0x60, 0xd9, 0x60, 0x08, 0x02, 0xb0, 0x00,
   0xd4, 0x06, 0x62, 0xf8, 0xff, 0xff, 0xff, 0xff, 0x01, 0x90, 0x36, 0x18, 0xc4, 0xff, 0xff, 0xff,
   0xff, 0x0f, 0x80, 0x04, 0x50, 0x00, 0x00, 0x00, 0x49, 0x18, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   0x13, 0x86, 0x40, 0x18, 0x26, 0x04, 0x04, 0x00, 0x89, 0x20, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00,
   0x32, 0x22, 0x08, 0x09, 0x20, 0x64, 0x85, 0x04, 0x13, 0x22, 0xa4, 0x84, 0x04, 0x13, 0x22, 0xe3,
   0x84, 0xa1, 0x90, 0x14, 0x12, 0x4c, 0x88, 0x8c, 0x0b, 0x84, 0x84, 0x4c, 0x10, 0x3c, 0x23, 0x00,
   0x73, 0x04, 0x60, 0x70, 0x88, 0x34, 0x45, 0x94, 0x30, 0xf9, 0x29, 0x0a, 0x82, 0x64, 0x06, 0x60,
   0x18, 0x41, 0x20, 0x8e, 0x0d, 0xa4, 0x29, 0xa2, 0x84, 0xc9, 0xdf, 0x28, 0x64, 0x99, 0xc4, 0xa6,
   0x8d, 0x10, 0xa0, 0x31, 0x16, 0x42, 0x6c, 0x26, 0x22, 0x92, 0x08, 0x61, 0x42, 0x9c, 0x46, 0x9b,
   0xa6, 0x08, 0x09, 0xa8, 0x89, 0x90, 0x50, 0x50, 0x64, 0x65, 0x80, 0x39, 0xc2, 0x22, 0x44, 0x90,
   0x0e, 0x04, 0xcc, 0x11, 0x80, 0x02, 0x05, 0x00, 0x13, 0x14, 0x72, 0xc0, 0x87, 0x74, 0x60, 0x87,
   0x36, 0x68, 0x87, 0x79, 0x68, 0x03, 0x72, 0xc0, 0x87, 0x0d, 0xaf, 0x50, 0x0e, 0x6d, 0xd0, 0x0e,
   0x7a, 0x50, 0x0e, 0x6d, 0x00, 0x0f, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d,
   0x90, 0x0e, 0x71, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x78, 0xa0, 0x07, 0x73, 0x20,
   0x07, 0x6d, 0x90, 0x0e, 0x71, 0x60, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0, 0x06, 0xe9, 0x30, 0x07,
   0x72, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x90, 0x0e, 0x76, 0x40, 0x07, 0x7a, 0x60, 0x07, 0x74,
   0xd0, 0x06, 0xe6, 0x10, 0x07, 0x76, 0xa0, 0x07, 0x73, 0x20, 0x07, 0x6d, 0x60, 0x0e, 0x73, 0x20,
   0x07, 0x7a, 0x30, 0x07, 0x72, 0xd0, 0x06, 0xe6, 0x60, 0x07, 0x74, 0xa0, 0x07, 0x76, 0x40, 0x07,
   0x6d, 0xe0, 0x0e, 0x78, 0xa0, 0x07, 0x71, 0x60, 0x07, 0x7a, 0x30, 0x07, 0x72, 0xa0, 0x07, 0x76,
   0x40, 0x07, 0x43, 0x1e, 0x04, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x86,
   0x3c, 0x0a, 0x10, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x81, 0x00, 0x00,
   0x09, 0x00, 0x00, 0x00, 0x32, 0x1e, 0x98, 0x10, 0x19, 0x11, 0x4c, 0x90, 0x8c, 0x09, 0x26, 0x47,
   0xc6, 0x04, 0x43, 0x8a, 0x12, 0x28, 0x85, 0x82, 0x28, 0x86, 0x22, 0x18, 0x01, 0x28, 0x8a, 0x42,
   0x28, 0x07, 0xea, 0x02, 0x04, 0x04, 0x04, 0x01, 0x79, 0x18, 0x00, 0x00, 0x4c, 0x00, 0x00, 0x00,
   0x1a, 0x03, 0x4c, 0x90, 0x46, 0x02, 0x13, 0x44, 0x8f, 0x0c, 0x6f, 0xec, 0xed, 0x4d, 0x0c, 0x24,
   0xc6, 0x05, 0xc7, 0x45, 0xa6, 0x06, 0x46, 0xc6, 0x25, 0x26, 0x06, 0x04, 0x45, 0x66, 0x26, 0x27,
   0x47, 0x26, 0xa6, 0x46, 0x46, 0x26, 0x65, 0x43, 0x10, 0x4c, 0x10, 0x02, 0x61, 0x82, 0x10, 0x0c,
   0x1b, 0x84, 0x81, 0x98, 0x20, 0x04, 0xc4, 0x06, 0x61, 0x30, 0x38, 0xb0, 0xa5, 0x89, 0x4d, 0x10,
   0x82, 0x62, 0xc3, 0x80, 0x24, 0xc4, 0x04, 0x21, 0x01, 0x36, 0x00, 0x1b, 0x86, 0x81, 0x61, 0x26,
   0x08, 0x81, 0xb1, 0x61, 0x70, 0x18, 0x66, 0x82, 0x10, 0x1c, 0x1b, 0x06, 0x88, 0x61, 0x36, 0x0c,
   0xcd, 0x13, 0x6d, 0x18, 0x86, 0x45, 0x22, 0x30, 0x41, 0x68, 0x96, 0x0d, 0x02, 0x54, 0x6d, 0x28,
   0x00, 0x0a, 0x00, 0x2c, 0xf2, 0x41, 0xc0, 0xcf, 0x59, 0xda, 0xd7, 0x18, 0x5a, 0x1a, 0x1d, 0x10,
   0x50, 0x56, 0x10, 0x56, 0x15, 0x14, 0x10, 0x50, 0x95, 0x50, 0x5d, 0x1a, 0x1b, 0x5d, 0x92, 0x1b,
   0x95, 0x5c, 0x5a, 0x98, 0xdb, 0x19, 0x5b, 0x59, 0x92, 0x1b, 0x5d, 0x99, 0xdc, 0x5c, 0xd9, 0x18,
   0x5d, 0xda, 0x9b, 0x5b, 0x10, 0x1d, 0x9d, 0x5c, 0x9a, 0x58, 0x1d, 0x5d, 0xd9, 0x1c, 0x10, 0x10,
   0x90, 0xd6, 0x04, 0x21, 0x40, 0x26, 0x08, 0x41, 0x32, 0x41, 0x08, 0x94, 0x0d, 0x01, 0xb4, 0x01,
   0x31, 0xb2, 0x44, 0xdb, 0x0c, 0x82, 0xdb, 0x50, 0x2c, 0x18, 0x00, 0x74, 0x55, 0xd8, 0xd8, 0xec,
   0xda, 0x5c, 0xd2, 0xc8, 0xca, 0xdc, 0xe8, 0xa6, 0x04, 0x41, 0x15, 0x32, 0x3c, 0x17, 0xbb, 0x32,
   0xb9, 0xb9, 0xb4, 0x37, 0xb7, 0x29, 0x01, 0xd1, 0x84, 0x0c, 0xcf, 0xc5, 0x2e, 0x8c, 0xcd, 0xae,
   0x4c, 0x6e, 0x4a, 0x60, 0xd4, 0x21, 0xc3, 0x73, 0x99, 0x43, 0x0b, 0x23, 0x2b, 0x93, 0x6b, 0x7a,
   0x23, 0x2b, 0x63, 0x9b, 0x12, 0x24, 0x95, 0xc8, 0xf0, 0x5c, 0xe8, 0xf2, 0xe0, 0xca, 0x82, 0xdc,
   0xdc, 0xde, 0xe8, 0xc2, 0xe8, 0xd2, 0xde, 0xdc, 0xe6, 0xa6, 0x04, 0x52, 0x1d, 0x32, 0x3c, 0x97,
   0x32, 0x37, 0x3a, 0xb9, 0x3c, 0xa8, 0xb7, 0x34, 0x37, 0xba, 0xb9, 0x29, 0x82, 0xd5, 0x01, 0x00,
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
   0x94, 0xc3, 0x2f, 0xbc, 0x83, 0x3c, 0xfc, 0x82, 0x3b, 0xd4, 0x03, 0x3b, 0xb0, 0xc3, 0x8c, 0xc8,
   0x21, 0x07, 0x7c, 0x70, 0x03, 0x72, 0x10, 0x87, 0x73, 0x70, 0x03, 0x7b, 0x08, 0x07, 0x79, 0x60,
   0x87, 0x70, 0xc8, 0x87, 0x77, 0xa8, 0x07, 0x7a, 0x98, 0x81, 0x3c, 0xe4, 0x80, 0x0f, 0x6e, 0x40,
   0x0f, 0xe5, 0xd0, 0x0e, 0xf0, 0x00, 0x00, 0x00, 0x71, 0x20, 0x00, 0x00, 0x13, 0x00, 0x00, 0x00,
   0x05, 0xc0, 0x07, 0x81, 0xdf, 0x39, 0xfd, 0x1d, 0xa3, 0xd3, 0x74, 0x20, 0x30, 0x1b, 0xc4, 0x56,
   0xa1, 0x40, 0x60, 0x55, 0x58, 0x4f, 0xb3, 0xe9, 0x49, 0x37, 0x55, 0x9e, 0x0e, 0xbb, 0xcf, 0xec,
   0x72, 0xd2, 0x4d, 0x2f, 0xcb, 0xe7, 0xe5, 0x31, 0x3d, 0xfd, 0x76, 0x07, 0xe9, 0x74, 0x79, 0x5a,
   0x5c, 0xa7, 0x97, 0xe7, 0x40, 0x20, 0x50, 0x6b, 0x01, 0xd7, 0x70, 0xf9, 0xce, 0xe3, 0x1b, 0x84,
   0xc3, 0x10, 0x53, 0x84, 0x89, 0xcd, 0x40, 0x5c, 0x3e, 0x72, 0xdb, 0x00, 0x61, 0x20, 0x00, 0x00,
   0x0e, 0x00, 0x00, 0x00, 0x13, 0x04, 0x41, 0x2c, 0x10, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
   0x14, 0xa5, 0x3a, 0x00, 0x23, 0x06, 0x05, 0x00, 0x82, 0x60, 0xa0, 0x38, 0xc1, 0x96, 0x81, 0x48,
   0x92, 0x61, 0x03, 0x22, 0x10, 0x06, 0x00, 0xc3, 0x81, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
   0xd6, 0x10, 0x00, 0xc6, 0x10, 0x3c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

/* 着色器模型 6.5 的库按导出翻译：程序头 0x00060065 被 d3d12_dxil_program_read 收下
 * （种类 6 是库、低 16 位 0x65 是 6.5），导出 gi_chit 译出的 SPIR-V 有 BuiltIn
 * RayGeometryIndexKHR 的修饰。 */
static void
case_raytracing_geometry_index(void)
{
   static const unsigned char no_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {0};
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 args;
   const struct d3d12_root_signature *root;
   struct d3d12_dxil_program prog;
   struct d3d12_shader_dxil_output out;
   const char *reason;

   /* 程序头先单独读一次：种类是库、着色器模型 6.5。 */
   memset(&prog, 0, sizeof(prog));
   sink_reset();
   reason = d3d12_dxil_program_read(gi_library, sizeof(gi_library),
                                    D3D12_SHADER_DXIL_LIBRARY_KIND, no_hash,
                                    &prog);
   CHECK(reason == NULL);
   if (reason != NULL) {
      fprintf(stderr, "FAIL read gi_library: %s\n", reason);
      fails++;
      return;
   }
   CHECK(prog.kind == D3D12_SHADER_DXIL_LIBRARY_KIND);
   CHECK(prog.program_version == 0x00060065u);
   CHECK(prog.model_major == 6 && prog.model_minor == 5);

   /* 空根签名：最近的命中只写载荷，不读任何资源。 */
   board_empty_args(&rs, &args);
   root = create_rs(&args);
   CHECK(root != NULL);
   if (root == NULL)
      return;

   sink_reset();
   memset(&out, 0, sizeof(out));
   reason = d3d12_shader_dxil_translate_export(
      gi_library, sizeof(gi_library),
      "?gi_chit@@YAXUP@@UBuiltInTriangleIntersectionAttributes@@@Z", "gi_chit",
      root, NULL, 0u, false, &out);
   CHECK(reason == NULL);
   if (reason != NULL) {
      fprintf(stderr, "FAIL translate gi_chit: %s\n%s", reason, sink_buf);
      fails++;
   } else {
      CHECK(out.spirv != NULL && out.entry_point != NULL);
      CHECK(out.export_stage == D3D12_SHADER_DXIL_RAY_STAGE_CLOSEST_HIT);
      CHECK(out.spirv_size >= 20 && (out.spirv_size % 4) == 0);
      CHECK(spirv_magic(out.spirv) == 0x07230203u);
      CHECK(spirv_has_decoration(out.spirv, out.spirv_size,
                                 SPIRV_DECORATION_BUILTIN,
                                 SPIRV_BUILTIN_RAY_GEOMETRY_INDEX));
      printf("rt geometry index: gi_chit translated, spirv=%u, BuiltIn "
             "RayGeometryIndexKHR present\n",
             (unsigned)out.spirv_size);
   }
   d3d12_shader_dxil_output_free(&out);

   /* 同一段码流按未修饰名再译一次（翻译库对非重载的导出记函数名本身）。 */
   sink_reset();
   memset(&out, 0, sizeof(out));
   CHECK(d3d12_shader_dxil_translate_export(gi_library, sizeof(gi_library), NULL,
                                            "gi_chit", root, NULL, 0u, false,
                                            &out) == NULL);
   CHECK(out.export_stage == D3D12_SHADER_DXIL_RAY_STAGE_CLOSEST_HIT);
   d3d12_shader_dxil_output_free(&out);

   destroy_root_signature();
   CHECK(d3d12_root_signature_live_count() == 0);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", NULL);
   d3d12_fake_backend_install();
   d3d12_fake_backend_set_writable_mapping(1);
   case_callbacks();
   case_success();
   case_resources();
   case_parse_fail();
   case_resource_counts();
   case_dump();
   case_threads();
   case_gfx_stages();
   case_gfx_point_key();
   case_gfx_resources();
   case_gfx_pixel_sysvals();
   case_gfx_barycentrics();
   case_gfx_pixel_rejects();
   case_gfx_sysval_caps();
   case_gfx_pixel_dual_source();
   case_gfx_geometry();
   case_gfx_mesh();
   case_gfx_tess();
   case_gfx_tess_fxc();
   case_gfx_viewport_caps();
   case_gfx_stage_kind();
   case_sm6_options();
   case_sm6_wave_size();
   case_sm6_wave_corpus();
   case_sm6_compute_derivatives();
   case_sm67_quad_control();
   case_sm68_draw_parameters();
   case_sm68_cmp_ext();
   case_sm67_texops_ext();
   case_sm66_heap_resources();
   case_sm69_translate();
   case_sm6_corpus_stable();
   case_gfx_view_instancing_option();
   case_gfx_view_instancing_offsets();
   case_aux_offset_binding();
   case_raytracing_exports();
   case_raytracing_local_samplers();
   case_raytracing_geometry_index();
   CHECK(d3d12_root_signature_live_count() == 0);
   d3d12_log_set_sink(NULL, NULL);
   d3d12_fake_rt_test_device_release();
   d3d12_log_set_test_side_dir(NULL);
   SetEnvironmentVariableA("RK_D3D12_DUMP_SHADERS", NULL);
   printf("d3d12_shader_dxil_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
