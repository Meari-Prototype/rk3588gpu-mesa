/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器对象的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：d3d12_shader.c 与 d3d12_pipeline_area.c（静态库 d3d12umd_fe）。
 * 用例：
 *   1. 对照 DDI：_0026 的原型与销毁原型、D3D12DDIARG_CREATE_SHADER_0026 的
 *      字段次序与大小、Flags 的取值、LibraryReference 与哈希的大小、签名条目的
 *      大小；按区填表换十四项着色器表项（下标 22、23、24 的细分三入口、下标
 *      20、21 的带流输出两入口与下标 118、119、120 的网格与放大三入口在内，按
 *      成员在表内的偏移核对序号），管线状态三项不为空。
 *   2. 语料的 cs_empty（888 字节）配开发板实测的参数：私有内存的大小与 8 字节对齐、建成行的原文、
 *      整段代码复制（原缓冲改写后副本不变）、不保存运行时的代码指针、根签名句柄
 *      与哈希、存活着色器计数。
 *   3. 开发板实测的内部顶点着色器（vs_6_0、1064 字节、没有输入、一个 SV_Position
 *      输出）：私有大小含一组输出签名条目，复制的条目取值与开发板实测相同，建成
 *      行的原文，计数；另建一个带一组输入签名的顶点对象与一个像素对象，核对两组
 *      条目的复制；再建一个几何对象（gs_6_0），核对对象记几何种类。
 *   4. 入口种类与程序头种类不符（顶点入口收计算程序、像素入口收顶点程序）：私有
 *      内存仍回答，创建经 pfnSetErrorCb 报 E_INVALIDARG，原因写出两个种类；
 *      pfnCalcPrivateShaderSize 对外壳程序写原因并回 0（几何程序照收）。
 *   5. 程序头校验的五种拒绝（空指针、长度、类型、着色器模型、位码魔数）：私有
 *      内存回 0，错误经 pfnSetErrorCb 报 E_INVALIDARG，原因写出对象与取值，计数
 *      不变。
 *   6. LibraryReference.hLibrary 非空：不再拒绝，写一行原因后仍然
 *      从自己的字节码建对象，引用被忽略。
 *   7. 私有内存按 8 字节向上取整；着色器 Flags 的两位只写一行、不拒绝。
 *   8. 两个对象依次建成与拆掉时存活着色器数加减；销毁未建成的对象只写原因。
 *   9. DXBC 令牌流（tests/dxbc 的四份 fxc 语料，DDI 形式）：私有大小按令牌流与
 *      两组签名回答、对象记字节码种类、令牌流整段复制、签名条目逐项复制、建成
 *      行带 bytecode= 与版本令牌；入口种类不符与种类 2 拒绝。
 *  10. 外壳与域着色器对象：私有大小按三组签名回答（细分入口收外壳与域两种，
 *      其余种类拒绝）、对象记种类 3 与 4、三组条目按输入、输出、补丁常量的次序
 *      复制、建成行写三组条目数（hs_6_0、ds_6_0；DXBC 令牌流 hs_5_0 带
 *      bytecode=）、补丁常量 33 条越界拒绝、指针为空而条数非 0 拒绝、外壳入口
 *      收域程序与域入口收外壳程序各拒绝一次；销毁后计数归 0。签名条目按 SDK 头
 *      的 D3D12DDIARG_SIGNATURE_ENTRY_0012 构造（细分语料），七条签名
 *      的私有大小仍是 8 的倍数。
 *  11. 带流输出的着色器对象（pfnCalcPrivateGeometryShaderWithStreamOutput 与
 *      pfnCreateGeometryShaderWithStreamOutput）：顶点、几何与域三段语料各建一个
 *      对象，私有大小按普通大小加流输出段回答（域段的三组签名共七条，签名区补齐
 *      到 8 的倍数之后流输出段起点与总字节数都是 8 的倍数）；声明的副本、四个
 *      步长、RasterizedStream 与建成行的 so entries= 行尾逐项核对；几何段的
 *      RasterizedStream 取没有流送光栅化时写 rasterized=none；像素程序拒绝；
 *      NumEntries=0 与声明指针为空而条数非 0 都建成；普通对象查询回假。
 *  12. 网格与放大着色器对象：网格大小入口按 Mesh 的顶点输出与图元输出两组
 *      回答，对象记种类 13，顶点输出记作输出组、图元输出记作图元组；
 *      pfnCalcPrivateShaderSize 拒绝种类 13、接受种类 14（放大）；网格入口拒绝
 *      像素与顶点程序；签名 33 行（单组寄存器号 32，或顶点 17 行加图元 16 行）
 *      拒绝，32 行整（同一行两个元素）建成；指针为空而条数非 0 拒绝；放大入口
 *      收网格程序拒绝；语料里 dxc 编出的 ms_tri 与 as_basic 各建一次。
 *      SV_CullPrimitive 不占寄存器行，DDI 头没有写它的寄存器号，按全 1 输入。
 *
 * 输入说明：第 2 条的参数取开发板实测值（
 * 42-umd-arm64.log 第 37 行：设备 00000280871418D0、根签名 0000028087172A90、
 * 着色器 0000028087194840、ShaderCodeHash 29a4312707fb6d52260225ae95006af0、
 * IOSignatures 非空、Flags=0x0、LibraryReference.hLibrary=NULL、PipelineIndex=0；
 * 程序 848 字节，程序版本 0x00050060）。代码取语料里自编的 cs_empty（888 字节，
 * 程序版本同为 0x00050060）。第 3 条取自开发板的
 * RK_D3D12_LEVEL=11_0 用户态日志（开发板实测）：
 * 程序 vs_6_0（0x00010060）1064 字节（266 个双字）、位码 1040 字节、
 * ShaderCodeHash d4d971d33763af7a2354fa0e1614dc04、IOSignatures 的 in=0 out=1，
 * 输出条目为 SV_Position（系统值 1、寄存器 0、掩码 0xf、分量类型 3、最小精度
 * 缺省 0）。代码按开发板那一份的程序头形状合成。
 * 文档：D12-GSH-COMP
 */

#include "d3d12_cmd_backend.h"
#include "d3d12_ddi_areas.h"
#include "d3d12_device.h"
#include "d3d12_dxbc_corpus.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_pipeline_library.h"
#include "d3d12_pipeline_trace.h"
#include "d3d12_present_backend.h"
#include "d3d12_rt_backend.h"
#include "d3d12_shader.h"
#include "d3d12_shader_backend.h"
#include "d3d12_so_rules.h"
#include "d3d12_sparse_backend.h"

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

/* 开发板实测的句柄与哈希（见文件头的输入说明）。 */
#define BOARD_ROOT_SIGNATURE ((void *)(UINT_PTR)0x0000028087172A90ull)
#define BOARD_SHADER ((void *)(UINT_PTR)0x0000028087194840ull)
#define BOARD_LIBRARY ((void *)(UINT_PTR)0x0000028087194B00ull)

static const unsigned char board_hash[16] = {
   0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
   0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
};

/* 内部顶点着色器的 ShaderCodeHash（开发板实测，见文件头的输入说明）。 */
static const unsigned char board_vs_hash[16] = {
   0xd4, 0xd9, 0x71, 0xd3, 0x37, 0x63, 0xaf, 0x7a,
   0x23, 0x54, 0xfa, 0x0e, 0x16, 0x14, 0xdc, 0x04,
};

/* 日志收集器：每行原样存进线性缓冲，含前缀与行尾换行。 */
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

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 模拟的运行时与就地构造的设备对象：设备只用 hRTDevice 与 um_callbacks，
 * 着色器模块不碰后端表。 */
static struct d3d12_fake_rt rt;
static struct d3d12_device dev;
static D3D12DDIARG_STAGE_IO_SIGNATURES board_sig; /* 开发板实测两份签名都是 0 项 */

/* 对象的私有内存：运行时给的缓冲，8 字节对齐。 */
static _Alignas(8) unsigned char shader_mem[4096];
static _Alignas(8) unsigned char shader_mem2[4096];

static D3D12DDI_HDEVICE
device_handle(void)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = &dev;
   return h;
}

/* 每个用例前重置：设备对象只填着色器模块读的两项，日志计数与输出钩子重置。 */
static void
setup(void)
{
   memset(&dev, 0, sizeof(dev));
   d3d12_fake_rt_init(&rt);
   dev.hRTDevice.handle = &rt;
   dev.um_callbacks = rt.um_cbs;
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_reset();
   memset(shader_mem, 0xcd, sizeof(shader_mem));
   memset(shader_mem2, 0xcd, sizeof(shader_mem2));
}

static unsigned
live_shaders(void)
{
   struct d3d12_device_live_counts counts;

   d3d12_device_live_objects(&dev, &counts);
   return counts.shaders;
}

/* 按 DXIL 程序头的格式构造一个程序：程序头 8 字节、位码头 16 字节、位码
 * bitcode_size 字节。返回总字节数。 */
static unsigned
build_dxil(unsigned char *buf, size_t buf_size, unsigned program_version,
           unsigned bitcode_size)
{
   unsigned total = D3D12_DXIL_PROGRAM_HEADER_SIZE + bitcode_size;
   unsigned dwords = total / 4;
   unsigned dxil_version = 0x100;
   unsigned fourcc = D3D12_DXIL_FOURCC;
   unsigned offset = 16;
   unsigned i;

   memset(buf, 0, buf_size);
   memcpy(buf, &program_version, sizeof(program_version));
   memcpy(buf + 4, &dwords, sizeof(dwords));
   memcpy(buf + 8, &fourcc, sizeof(fourcc));
   memcpy(buf + 12, &dxil_version, sizeof(dxil_version));
   memcpy(buf + 16, &offset, sizeof(offset));
   memcpy(buf + 20, &bitcode_size, sizeof(bitcode_size));
   for (i = 0; i < bitcode_size; i++)
      buf[24 + i] = (unsigned char)(i * 7);
   buf[24] = 'B';
   buf[25] = 'C';
   buf[26] = 0xC0;
   buf[27] = 0xDE;
   return total;
}

/* 按小端写一个双字（令牌流用例用）。 */
static void
wr32(unsigned char *p, unsigned v)
{
   memcpy(p, &v, sizeof(v));
}

/* 开发板实测那一类计算着色器的参数。code 是调用方的缓冲，须在调用期间有效。 */
static D3D12DDIARG_CREATE_SHADER_0026
board_args(const unsigned char *code)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;

   memset(&args, 0, sizeof(args));
   args.hRootSignature.pDrvPrivate = BOARD_ROOT_SIGNATURE;
   args.pShaderCode = (const UINT *)code;
   args.IOSignatures.Standard = &board_sig;
   args.Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   args.LibraryReference.hLibrary.pDrvPrivate = NULL;
   args.LibraryReference.PipelineIndex = 0;
   memcpy(args.ShaderCodeHash.Hash, board_hash, sizeof(board_hash));
   return args;
}

/* ---- 1. 对照 DDI ----------------------------------------------------------- */

/* 按 WDK 头写一份镜像结构：字段次序与 D3D12DDIARG_CREATE_SHADER_0026 相同，
 * 用来核对驱动按名字取用的偏移与整体大小。镜像与真实结构不一致时单测失败。 */
struct create_shader_mirror {
   D3D12DDI_HROOTSIGNATURE hRootSignature;
   const UINT *pShaderCode;
   union {
      const D3D12DDIARG_STAGE_IO_SIGNATURES *Standard;
      const D3D12DDIARG_TESSELLATION_IO_SIGNATURES *Tessellation;
      const D3D12DDIARG_MESH_IO_SIGNATURES *Mesh;
   } IOSignatures;
   D3D12DDI_CREATE_SHADER_FLAGS Flags;
   D3D12DDI_LIBRARY_REFERENCE_0010 LibraryReference;
   D3D12DDI_SHADERCACHE_HASH ShaderCodeHash;
};

/* 九个入口的类型与 DDI 原型一致，赋值在编译期核对。 */
static PFND3D12DDI_CALC_PRIVATE_SHADER_SIZE_0026 calc_entry =
   d3d12_shader_calc_private_size;
static PFND3D12DDI_CREATE_SHADER_0026 vertex_create_entry =
   d3d12_shader_create_vertex;
static PFND3D12DDI_CREATE_SHADER_0026 pixel_create_entry =
   d3d12_shader_create_pixel;
static PFND3D12DDI_CREATE_SHADER_0026 geometry_create_entry =
   d3d12_shader_create_geometry;
static PFND3D12DDI_CREATE_SHADER_0026 create_entry =
   d3d12_shader_create_compute;
static PFND3D12DDI_CALC_PRIVATE_SHADER_SIZE_0026 tess_calc_entry =
   d3d12_shader_calc_private_tessellation_size;
static PFND3D12DDI_CREATE_SHADER_0026 hull_create_entry =
   d3d12_shader_create_hull;
static PFND3D12DDI_CREATE_SHADER_0026 domain_create_entry =
   d3d12_shader_create_domain;
static PFND3D12DDI_DESTROYSHADER destroy_entry = d3d12_shader_destroy;
static PFND3D12DDI_CALC_PRIVATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026
   so_calc_entry = d3d12_shader_calc_private_stream_output_size;
static PFND3D12DDI_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026
   so_create_entry = d3d12_shader_create_stream_output;
static PFND3D12DDI_CREATE_SHADER_0026 amplification_create_entry =
   d3d12_shader_create_amplification;
static PFND3D12DDI_CREATE_SHADER_0026 mesh_create_entry =
   d3d12_shader_create_mesh;
static PFND3D12DDI_CALC_PRIVATE_SHADER_SIZE_0026 mesh_calc_entry =
   d3d12_shader_calc_private_mesh_size;

static void
case_ddi_contract(void)
{
   D3D12DDI_DEVICE_FUNCS_CORE_0109 core;
   struct d3d12_ddi_tables tables;

   /* 原型：经 DDI 的函数指针类型调用一次（不建对象，只看签名）。 */
   CHECK(calc_entry != NULL && vertex_create_entry != NULL &&
         pixel_create_entry != NULL && geometry_create_entry != NULL &&
         create_entry != NULL && tess_calc_entry != NULL &&
         hull_create_entry != NULL && domain_create_entry != NULL &&
         destroy_entry != NULL && so_calc_entry != NULL &&
         so_create_entry != NULL && amplification_create_entry != NULL &&
         mesh_create_entry != NULL && mesh_calc_entry != NULL);

   /* 结构：整体大小与每个字段的偏移。 */
   CHECK(sizeof(struct create_shader_mirror) ==
         sizeof(D3D12DDIARG_CREATE_SHADER_0026));
#define SAME_OFFSET(field)                                                   \
   CHECK(offsetof(struct create_shader_mirror, field) ==                     \
         offsetof(D3D12DDIARG_CREATE_SHADER_0026, field))
   SAME_OFFSET(hRootSignature);
   SAME_OFFSET(pShaderCode);
   SAME_OFFSET(IOSignatures);
   SAME_OFFSET(Flags);
   SAME_OFFSET(LibraryReference);
   SAME_OFFSET(ShaderCodeHash);
#undef SAME_OFFSET
   CHECK(offsetof(D3D12DDIARG_CREATE_SHADER_0026, pShaderCode) == sizeof(void *));
   CHECK(offsetof(D3D12DDIARG_CREATE_SHADER_0026, ShaderCodeHash) >
         offsetof(D3D12DDIARG_CREATE_SHADER_0026, LibraryReference));

   /* 取值：着色器 Flags 的三项、库引用的两个字段、哈希的 16 字节。 */
   CHECK(D3D12DDI_CREATE_SHADER_FLAG_NONE == 0x0);
   CHECK(D3D12DDI_CREATE_SHADER_FLAG_ENABLE_SHADER_TRACING == 0x1);
   CHECK(D3D12DDI_CREATE_SHADER_FLAG_DISABLE_OPTIMIZATION_0024 == 0x2);
   CHECK(sizeof(D3D12DDI_LIBRARY_REFERENCE_0010) >=
         sizeof(void *) + sizeof(UINT));
   CHECK(offsetof(D3D12DDI_LIBRARY_REFERENCE_0010, PipelineIndex) ==
         offsetof(D3D12DDI_LIBRARY_REFERENCE_0010, hLibrary) + sizeof(void *));
   CHECK(sizeof(D3D12DDI_SHADERCACHE_HASH) == 16);

   /* 签名条目：字段次序与取值。条目按 4 字节对齐，Stream 与 Mask 各占 1 字节。 */
   CHECK(offsetof(D3D12DDIARG_SIGNATURE_ENTRY_0012, SystemValue) == 0);
   CHECK(offsetof(D3D12DDIARG_SIGNATURE_ENTRY_0012, Register) == 4);
   CHECK(offsetof(D3D12DDIARG_SIGNATURE_ENTRY_0012, Mask) == 8);
   CHECK(offsetof(D3D12DDIARG_SIGNATURE_ENTRY_0012, Stream) == 9);
   CHECK(offsetof(D3D12DDIARG_SIGNATURE_ENTRY_0012,
                  RegisterComponentType) == 12);
   CHECK(offsetof(D3D12DDIARG_SIGNATURE_ENTRY_0012, MinPrecision) == 16);
   CHECK(sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012) == 20);
   CHECK(D3D10_SB_NAME_POSITION == 1);
   CHECK(D3D10_SB_REGISTER_COMPONENT_FLOAT32 == 3);
   CHECK(D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT == 0);

   /* 按区填表：十一项着色器换成实现（外壳与域的四个入口、带流输出的两个入口
    * 在内）；三个管线状态项由 d3d12_pipeline.c 填写（`D12-DXIL-CPSO (pipeline
    * state)` 用例核对取值），这里只核对不再是桩。 */
   memset(&core, 0, sizeof(core));
   memset(&tables, 0, sizeof(tables));
   tables.device_core = &core;
   d3d12_ddi_area_pipelines(&tables);
   CHECK(core.pfnCalcPrivateShaderSize == d3d12_shader_calc_private_size);
   CHECK(core.pfnCreateVertexShader == d3d12_shader_create_vertex);
   CHECK(core.pfnCreatePixelShader == d3d12_shader_create_pixel);
   CHECK(core.pfnCreateGeometryShader == d3d12_shader_create_geometry);
   CHECK(core.pfnCreateComputeShader == d3d12_shader_create_compute);
   CHECK(core.pfnCalcPrivateTessellationShaderSize ==
         d3d12_shader_calc_private_tessellation_size);
   CHECK(core.pfnCreateHullShader == d3d12_shader_create_hull);
   CHECK(core.pfnCreateDomainShader == d3d12_shader_create_domain);
   CHECK(core.pfnDestroyShader == d3d12_shader_destroy);
   CHECK(core.pfnCalcPrivatePipelineStateSize != NULL);
   CHECK(core.pfnCreatePipelineState != NULL);
   CHECK(core.pfnDestroyPipelineState != NULL);

   /* 设备核心表下标 20、21（pfnCalcPrivateGeometryShaderWithStreamOutput、
    * pfnCreateGeometryShaderWithStreamOutput）：偏移按每槽一个指针核对，
    * 填表之后两项是带流输出的实现。 */
   CHECK(offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0109,
                  pfnCalcPrivateGeometryShaderWithStreamOutput) ==
         20 * sizeof(void *));
   CHECK(offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0109,
                  pfnCreateGeometryShaderWithStreamOutput) ==
         21 * sizeof(void *));
   CHECK(core.pfnCalcPrivateGeometryShaderWithStreamOutput ==
         d3d12_shader_calc_private_stream_output_size);
   CHECK(core.pfnCreateGeometryShaderWithStreamOutput ==
         d3d12_shader_create_stream_output);

   /* 设备核心表下标 22、23、24（pfnCalcPrivateTessellationShaderSize、
    * pfnCreateHullShader、pfnCreateDomainShader）：偏移按每槽一个指针核对，
    * 填表之后三项非空。 */
   CHECK(offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0109,
                  pfnCalcPrivateTessellationShaderSize) ==
         22 * sizeof(void *));
   CHECK(offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0109, pfnCreateHullShader) ==
         23 * sizeof(void *));
   CHECK(offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0109, pfnCreateDomainShader) ==
         24 * sizeof(void *));
   CHECK(core.pfnCalcPrivateTessellationShaderSize != NULL &&
         core.pfnCreateHullShader != NULL &&
         core.pfnCreateDomainShader != NULL);

   /* 设备核心表下标 118、119、120（pfnCreateAmplificationShader、
    * pfnCreateMeshShader、pfnCalcPrivateMeshShaderSize）：偏移按每槽一个指针
    * 核对，填表之后三项是网格与放大的实现。 */
   CHECK(offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0109,
                  pfnCreateAmplificationShader) == 118 * sizeof(void *));
   CHECK(offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0109, pfnCreateMeshShader) ==
         119 * sizeof(void *));
   CHECK(offsetof(D3D12DDI_DEVICE_FUNCS_CORE_0109,
                  pfnCalcPrivateMeshShaderSize) == 120 * sizeof(void *));
   CHECK(core.pfnCreateAmplificationShader ==
         d3d12_shader_create_amplification);
   CHECK(core.pfnCreateMeshShader == d3d12_shader_create_mesh);
   CHECK(core.pfnCalcPrivateMeshShaderSize ==
         d3d12_shader_calc_private_mesh_size);
   CHECK(sizeof(D3D12DDIARG_MESH_IO_SIGNATURES) ==
         sizeof(D3D12DDIARG_STAGE_IO_SIGNATURES));
   CHECK(offsetof(D3D12DDIARG_MESH_IO_SIGNATURES, pPrimitiveOutputSignature) ==
         0);
   CHECK(offsetof(D3D12DDIARG_MESH_IO_SIGNATURES,
                  NumPrimitiveOutputSignatureEntries) == sizeof(void *));

   /* 没有表时什么也不做。 */
   tables.device_core = NULL;
   d3d12_ddi_area_pipelines(&tables);
}

/* ---- 2. 开发板实测的参数与 cs_empty -------------------------------------- */

static void
case_board_shader(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   struct d3d12_shader_info info;
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   static unsigned char code[2048];
   char want[256];
   SIZE_T size;

   CHECK(cs->size == 888);
   setup();
   hDevice = device_handle();
   memcpy(code, cs->code, cs->size);
   args = board_args(code);
   hShader.pDrvPrivate = shader_mem;

   size = d3d12_shader_calc_private_size(hDevice, &args);
   CHECK(size == d3d12_shader_private_size(cs->size));
   CHECK(size >= cs->size + 8);
   CHECK(size % D3D12_SHADER_CODE_ALIGN == 0);

   d3d12_shader_create_compute(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   snprintf(want, sizeof(want),
            "pfnCreateComputeShader: shader %p created: cs_6_0, 888 bytes, "
            "hash 29a4312707fb6d52260225ae95006af0",
            (void *)shader_mem);
   CHECK(sink_contains(want));
   CHECK(!sink_contains("ddi stub"));
   /* 详细开关没开：不写参数行。 */
   CHECK(!sink_contains("ddi trace:"));

   /* 对象里的内容：整段复制的代码、根签名、Flags、哈希与程序版本。 */
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem, &info));
   CHECK(info.code_size == cs->size);
   CHECK(info.program_version == 0x00050060u);
   CHECK(info.root_signature.pDrvPrivate == BOARD_ROOT_SIGNATURE);
   CHECK(info.flags == D3D12DDI_CREATE_SHADER_FLAG_NONE);
   CHECK(memcmp(info.hash.Hash, board_hash, sizeof(board_hash)) == 0);
   CHECK(info.code != code && info.code != cs->code);
   CHECK((UINT_PTR)info.code > (UINT_PTR)shader_mem &&
         (UINT_PTR)info.code < (UINT_PTR)shader_mem + sizeof(shader_mem));
   CHECK(memcmp(info.code, cs->code, cs->size) == 0);

   /* 改写运行时的缓冲：对象里的副本不变，说明没有保存运行时的代码指针。 */
   memset(code, 0x5a, cs->size);
   CHECK(memcmp(info.code, cs->code, cs->size) == 0);

   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   /* 再销毁一次（运行时在失败路径上可能这样做）：不写成负数，只写原因。 */
   sink_reset();
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   CHECK(sink_contains("no created marker"));
}

/* ---- 3. 开发板实测的内部顶点着色器 ----------------------------------------- */

/* 一个签名条目：系统值、寄存器、掩码、分量类型与最小精度。未给的字段取 0。 */
static D3D12DDIARG_SIGNATURE_ENTRY_0012
signature_entry(unsigned system_value, unsigned reg, unsigned mask,
                unsigned component_type)
{
   D3D12DDIARG_SIGNATURE_ENTRY_0012 entry;

   memset(&entry, 0, sizeof(entry));
   entry.SystemValue = (D3D10_SB_NAME)system_value;
   entry.Register = reg;
   entry.Mask = (BYTE)mask;
   entry.RegisterComponentType =
      (D3D10_SB_REGISTER_COMPONENT_TYPE)component_type;
   entry.MinPrecision = D3D11_SB_OPERAND_MIN_PRECISION_DEFAULT;
   return entry;
}

static void
case_board_vertex_shader(void)
{
   static unsigned char code[1200];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 input_entry;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 output_entry;
   D3D12DDIARG_SIGNATURE_ENTRY_0012 saved;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_SHADER_0026 args;
   struct d3d12_shader_info info;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   char want[384];
   SIZE_T size;
   unsigned total;

   /* 开发板实测的形状：vs_6_0、程序头 1064 字节、位码 1040 字节、没有输入、
    * 一个 SV_Position 输出。 */
   setup();
   hDevice = device_handle();
   total = build_dxil(code, sizeof(code), 0x00010060u, 1040);
   CHECK(total == 1064);
   memset(&sig, 0, sizeof(sig));
   output_entry = signature_entry(1 /* SV_Position */, 0, 0xf,
                                  3 /* 32 位浮点 */);
   sig.pInputSignature = NULL;
   sig.NumInputSignatureEntries = 0;
   sig.pOutputSignature = &output_entry;
   sig.NumOutputSignatureEntries = 1;
   args = board_args(code);
   args.IOSignatures.Standard = &sig;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;

   /* 私有内存 = 对象头、按 8 字节取整的 1064 字节代码、一组输出条目。一个条目
    * 20 字节，签名区按 8 字节向上取整成 24 字节。 */
   size = d3d12_shader_calc_private_size(hDevice, &args);
   CHECK(size == d3d12_shader_private_size_with_signatures(1064, 0, 1, 0));
   CHECK(size == d3d12_shader_private_size(1064) + 3 * D3D12_SHADER_CODE_ALIGN);

   d3d12_shader_create_vertex(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   snprintf(want, sizeof(want),
            "pfnCreateVertexShader: shader %p created: vs_6_0 (0x00010060), "
            "1064 bytes, in=0 out=1, hash d4d971d33763af7a2354fa0e1614dc04",
            (void *)shader_mem);
   CHECK(sink_contains(want));
   CHECK(!sink_contains("ddi stub"));

   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem, &info));
   CHECK(info.kind == 1);
   CHECK(info.program_version == 0x00010060u);
   CHECK(info.code_size == 1064);
   CHECK(info.root_signature.pDrvPrivate == BOARD_ROOT_SIGNATURE);
   CHECK(memcmp(info.hash.Hash, board_vs_hash, sizeof(board_vs_hash)) == 0);
   CHECK(info.input_count == 0 && info.input_signature == NULL);
   CHECK(info.output_count == 1 && info.output_signature != NULL);
   CHECK(info.output_signature != &output_entry);
   CHECK(memcmp(info.output_signature, &output_entry,
                sizeof(output_entry)) == 0);
   /* 输出条目的取值是开发板实测的 SV_Position。 */
   CHECK(info.output_signature->SystemValue == 1);
   CHECK(info.output_signature->Register == 0);
   CHECK(info.output_signature->Mask == 0xf);
   CHECK(info.output_signature->RegisterComponentType == 3);
   CHECK(info.output_signature->MinPrecision == 0);
   CHECK(memcmp(info.code, code, 1064) == 0);

   /* 改写运行时的代码与签名：对象里的副本不变。 */
   saved = output_entry;
   memset(&output_entry, 0x5a, sizeof(output_entry));
   memset(code, 0x5a, sizeof(code));
   CHECK(memcmp(info.output_signature, &saved, sizeof(saved)) == 0);
   CHECK(info.code_size == 1064);

   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   /* 一个顶点对象带一组设想取值的输入签名：两组条目都复制进对象。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00010060u, 1040);
   memset(&sig, 0, sizeof(sig));
   input_entry = signature_entry(0, 1, 0x7, 3);
   sig.pInputSignature = &input_entry;
   sig.NumInputSignatureEntries = 1;
   sig.pOutputSignature = NULL;
   sig.NumOutputSignatureEntries = 0;
   args = board_args(code);
   args.IOSignatures.Standard = &sig;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_size(hDevice, &args) ==
         d3d12_shader_private_size_with_signatures(1064, 1, 0, 0));
   d3d12_shader_create_vertex(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem, &info));
   CHECK(info.input_count == 1 && info.input_signature != NULL);
   CHECK(info.output_count == 0 && info.output_signature == NULL);
   CHECK(memcmp(info.input_signature, &input_entry, sizeof(input_entry)) == 0);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   /* 像素对象：ps_6_0、两份签名都是 0 项。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00000060u, 1040);
   memset(&sig, 0, sizeof(sig));
   args = board_args(code);
   args.IOSignatures.Standard = &sig;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_size(hDevice, &args) ==
         d3d12_shader_private_size(1064));
   d3d12_shader_create_pixel(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   snprintf(want, sizeof(want),
            "pfnCreatePixelShader: shader %p created: ps_6_0 (0x00000060), "
            "1064 bytes, in=0 out=0, hash d4d971d33763af7a2354fa0e1614dc04",
            (void *)shader_mem);
   CHECK(sink_contains(want));
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem, &info));
   CHECK(info.kind == 0);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
}

/* 几何着色器对象：gs_6_0、程序头 1064 字节、输入与输出各一组签名。对象记
 * 种类 2，建成行按图形入口的格式写程序版本与两组条目数。 */
static void
case_geometry_shader(void)
{
   static unsigned char code[1200];
   D3D12DDIARG_SIGNATURE_ENTRY_0012 entries[2];
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_SHADER_0026 args;
   struct d3d12_shader_info info;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   char want[384];
   SIZE_T size;
   unsigned total;

   /* 输入与输出都是两项：SV_Position（系统值 1、寄存器 0、掩码 xyz）与一项
    * 用户语义（寄存器 1、掩码 xy），形状取自 gfx_gs_passthrough 的签名。 */
   setup();
   hDevice = device_handle();
   total = build_dxil(code, sizeof(code), 0x00020060u, 1040);
   CHECK(total == 1064);
   entries[0] = signature_entry(1 /* SV_Position */, 0, 0xf, 3);
   entries[1] = signature_entry(0, 1, 0x3, 3);
   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = entries;
   sig.NumInputSignatureEntries = 2;
   sig.pOutputSignature = entries;
   sig.NumOutputSignatureEntries = 2;
   args = board_args(code);
   args.IOSignatures.Standard = &sig;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;

   size = d3d12_shader_calc_private_size(hDevice, &args);
   CHECK(size == d3d12_shader_private_size_with_signatures(1064, 2, 2, 0));

   d3d12_shader_create_geometry(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   snprintf(want, sizeof(want),
            "pfnCreateGeometryShader: shader %p created: gs_6_0 (0x00020060), "
            "1064 bytes, in=2 out=2, hash d4d971d33763af7a2354fa0e1614dc04",
            (void *)shader_mem);
   CHECK(sink_contains(want));

   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem, &info));
   CHECK(info.kind == 2);
   CHECK(info.program_version == 0x00020060u);
   CHECK(info.code_size == 1064);
   CHECK(info.input_count == 2 && info.input_signature != NULL);
   CHECK(info.output_count == 2 && info.output_signature != NULL);
   CHECK(memcmp(info.input_signature, entries, sizeof(entries)) == 0);
   CHECK(memcmp(info.output_signature, entries, sizeof(entries)) == 0);
   CHECK(memcmp(info.code, code, 1064) == 0);

   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   printf("geometry shader: gs_6_0 created, kind 2, in=2 out=2\n");
}

/* 入口种类与程序头种类不符：私有内存仍按程序头回答，创建拒绝并写两个种类。
 * 两个入口是 DDI 表里的函数，指针类型带 APIENTRY（x86 上是 __stdcall）。 */
static void
expect_entry_mismatch(const char *member, unsigned program_version,
                      unsigned entry_kind, const char *reason,
                      void (APIENTRY *create)(D3D12DDI_HDEVICE,
                                              const D3D12DDIARG_CREATE_SHADER_0026 *,
                                              D3D12DDI_HSHADER))
{
   static unsigned char code[1200];
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_SHADER_0026 args;
   struct d3d12_shader_info info;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   char want[384];

   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), program_version, 1040);
   memset(&sig, 0, sizeof(sig));
   args = board_args(code);
   args.IOSignatures.Standard = &sig;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;

   /* 私有内存按程序头的种类回答：两个入口共用这一个函数。 */
   CHECK(d3d12_shader_calc_private_size(hDevice, &args) != 0);

   create(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(live_shaders() == 0);
   snprintf(want, sizeof(want),
            "%s: shader %p rejected: shader code: shader kind=%u does not match "
            "entry kind=%u, program_version=0x%08x, hRootSignature=",
            member, (void *)shader_mem, program_version >> 16, entry_kind,
            program_version);
   CHECK(sink_contains(want));
   CHECK(sink_contains("E_INVALIDARG (0x80070057) reported to the runtime"));
   CHECK(!d3d12_shader_get_info((const struct d3d12_shader *)shader_mem, &info));

   /* 理由串原文。 */
   CHECK(sink_contains(reason));
}

static void
case_entry_mismatch(void)
{
   /* 顶点入口收到计算程序。 */
   expect_entry_mismatch("pfnCreateVertexShader", 0x00050060u, 1,
                         "shader code: shader kind=5 does not match entry "
                         "kind=1, program_version=0x00050060",
                         d3d12_shader_create_vertex);

   /* 像素入口收到顶点程序。 */
   expect_entry_mismatch("pfnCreatePixelShader", 0x00010060u, 0,
                         "shader code: shader kind=1 does not match entry "
                         "kind=0, program_version=0x00010060",
                         d3d12_shader_create_pixel);

   /* 外壳程序（3）交给 pfnCalcPrivateShaderSize：没有入口，按程序头收像素、
    * 顶点、几何与计算四种，其余种类写原因并回 0。 */
   {
      static unsigned char code[1200];
      D3D12DDIARG_STAGE_IO_SIGNATURES sig;
      D3D12DDIARG_CREATE_SHADER_0026 args;
      D3D12DDI_HDEVICE hDevice;

      setup();
      hDevice = device_handle();
      build_dxil(code, sizeof(code), 0x00030060u, 1040);
      memset(&sig, 0, sizeof(sig));
      args = board_args(code);
      args.IOSignatures.Standard = &sig;
      memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
      CHECK(d3d12_shader_calc_private_size(hDevice, &args) == 0);
      CHECK(sink_contains("shader kind=3 is not pixel (0), vertex (1), "
                          "geometry (2), compute (5) or amplification (14)"));
   }
}

/* ---- 4. 程序头的五种拒绝 --------------------------------------------------- */

/* calc_size 是 pfnCalcPrivateShaderSize 的回答。它没有入口、按程序头的种类收
 * 像素、顶点与计算三种，因此"顶点程序交给计算入口"一例里它会回答非 0，随后
 * pfnCreateComputeShader 仍按入口的种类拒绝。 */
static void
expect_reject(const char *reason, D3D12DDIARG_CREATE_SHADER_0026 *args,
              D3D12DDI_HDEVICE hDevice, SIZE_T calc_size)
{
   D3D12DDI_HSHADER hShader;
   struct d3d12_shader_info info;

   sink_reset();
   memset(shader_mem, 0xcd, sizeof(shader_mem));
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_size(hDevice, args) == calc_size);
   d3d12_shader_create_compute(hDevice, args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(live_shaders() == 0);
   CHECK(sink_contains("pfnCreateComputeShader: shader "));
   CHECK(sink_contains("rejected:"));
   CHECK(sink_contains(reason));
   CHECK(sink_contains("E_INVALIDARG (0x80070057) reported to the runtime"));
   CHECK(sink_contains("hRootSignature="));
   CHECK(sink_contains("readable="));
   CHECK(!d3d12_shader_get_info((const struct d3d12_shader *)shader_mem, &info));
}

static void
case_rejections(void)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDI_HDEVICE hDevice;
   static unsigned char code[2048];
   unsigned total;

   setup();
   hDevice = device_handle();
   total = build_dxil(code, sizeof(code), 0x00050060u, 824);
   CHECK(total == 848);

   /* 空指针。 */
   args = board_args(code);
   args.pShaderCode = NULL;
   d3d12_log_reset_for_test();
   expect_reject("pShaderCode is NULL", &args, hDevice, 0);

   /* 长度：程序头里的长度小于 24 字节的头。 */
   setup();
   hDevice = device_handle();
   total = build_dxil(code, sizeof(code), 0x00050060u, 824);
   args = board_args(code);
   memcpy(code + 4, &(unsigned){ 5 }, sizeof(unsigned));
   d3d12_log_reset_for_test();
   expect_reject("program size is smaller than the 24-byte header", &args,
                 hDevice, 0);

   /* 类型：顶点着色器 6.0 交给计算入口。私有大小按程序头的种类回答，计算入口
    * 仍拒绝。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00010060u, 824);
   args = board_args(code);
   d3d12_log_reset_for_test();
   expect_reject("shader kind=1 does not match entry kind=5", &args, hDevice,
                 d3d12_shader_private_size(848));

   /* 着色器模型：计算 5.1。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00050051u, 824);
   args = board_args(code);
   d3d12_log_reset_for_test();
   expect_reject("shader model 5.1", &args, hDevice, 0);

   /* 位码头：位码不以 BC C0DE 开头。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00050060u, 824);
   args = board_args(code);
   code[24] = 'X';
   d3d12_log_reset_for_test();
   expect_reject("bitcode magic is not BC C0DE", &args, hDevice, 0);

   (void)total;
}

/* ---- 5. 库引用 ------------------------------------------------------------- */

/* 建空库要的设备标识：本用例的设备没有后端，只给库头的 GPU 参数一项填一个真
 * 后端表（不链接整个假后端，本测试的目表里没有它）。取值与开发板实测的 GPU 号
 * 相同。 */
static bool
library_gpu_info(struct d3d12_device *dev, struct d3d12_device_gpu_info *info)
{
   (void)dev;
   *info = (struct d3d12_device_gpu_info){
      .gpu_id = 0xa8670005,
      .variant = 0,
      .core_mask = 0x50005,
      .l2_slices = 4,
      .address_bits = 48,
   };
   return true;
}

/* 本表只装 gpu_info（主表）；五个子表指向全空的子表（指针在每份表里都非空）。 */
static const struct d3d12_cmd_backend empty_cmd = { NULL };
static const struct d3d12_shader_backend empty_shader = { NULL };
static const struct d3d12_rt_backend empty_rt = { NULL };
static const struct d3d12_sparse_backend empty_sparse = { NULL };
static const struct d3d12_present_backend empty_present = { NULL };

static struct d3d12_device_backend library_backend = {
   .gpu_info = library_gpu_info,
   .cmd = &empty_cmd,
   .shader = &empty_shader,
   .rt = &empty_rt,
   .sparse = &empty_sparse,
   .present = &empty_present,
};

/* 建着色器参数里的 LibraryReference 不再拒绝。库只存管线状态，没有
 * 单独着色器的条目；写一行原因（库句柄、下标与入口）后仍然从自己的字节码建对象，
 * 引用被忽略。库用模块入口建成空库。 */
static void
case_library_reference(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   static _Alignas(16) unsigned char library_mem[1024];
   D3D12DDIARG_CREATE_PIPELINE_LIBRARY_0010 library_args;
   D3D12DDI_HPIPELINELIBRARY hLibrary;
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   SIZE_T library_size;
   char want[256];

   setup();
   hDevice = device_handle();

   /* 设备只填了着色器模块读的两项；库要的设备标识经上面那张只带 gpu_info 的后端
    * 表取。 */
   dev.backend = &library_backend;
   memset(&library_args, 0, sizeof(library_args));
   library_size = d3d12_pipeline_library_calc_private_size(hDevice,
                                                            &library_args);
   CHECK(library_size > 0 && library_size <= sizeof(library_mem));
   memset(library_mem, 0, sizeof(library_mem));
   memset(&hLibrary, 0, sizeof(hLibrary));
   hLibrary.pDrvPrivate = library_mem;
   CHECK(d3d12_pipeline_library_create(hDevice, &library_args, hLibrary) == S_OK);

   args = board_args(cs->code);
   args.LibraryReference.hLibrary = hLibrary;
   args.LibraryReference.PipelineIndex = 7;
   hShader.pDrvPrivate = shader_mem;

   /* 私有内存的大小只取决于代码，库引用不在 pfnCalcPrivateShaderSize 里拒绝。 */
   CHECK(d3d12_shader_calc_private_size(hDevice, &args) ==
         d3d12_shader_private_size(cs->size));

   sink_reset();
   d3d12_shader_create_compute(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   snprintf(want, sizeof(want),
            "LibraryReference.hLibrary=%p PipelineIndex=7",
            (void *)library_mem);
   CHECK(sink_contains(want));
   CHECK(sink_contains("pfnCreateComputeShader"));
   CHECK(sink_contains("the shader is created from its own bytecode and the "
                       "reference is ignored"));
   CHECK(!sink_contains("rejected"));

   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   d3d12_pipeline_library_destroy(hDevice, hLibrary);
}

/* ---- 6. 私有内存的取整与着色器 Flags --------------------------------------- */

static void
case_private_size_and_flags(void)
{
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   static unsigned char code[2048];

   /* 代码 849 字节比 848 字节多 1，私有内存多 8 字节（按 8 字节向上取整）；
    * 852 字节的代码与 856 字节落在同一档。 */
   CHECK(d3d12_shader_private_size(849) == d3d12_shader_private_size(848) + 8);
   CHECK(d3d12_shader_private_size(852) == d3d12_shader_private_size(856));
   CHECK(d3d12_shader_private_size(0) >= 8 &&
         d3d12_shader_private_size(0) % D3D12_SHADER_CODE_ALIGN == 0);

   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00050060u, 828); /* 总 852 字节 */
   args = board_args(code);
   CHECK(d3d12_shader_calc_private_size(hDevice, &args) ==
         d3d12_shader_private_size(852));
   CHECK(d3d12_shader_private_size(852) == d3d12_shader_private_size(849));

   /* Flags 的两位已知但忽略：写一行，仍建成。 */
   args.Flags = (D3D12DDI_CREATE_SHADER_FLAGS)0x3;
   hShader.pDrvPrivate = shader_mem;
   sink_reset();
   d3d12_shader_create_compute(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   CHECK(sink_contains("Flags=0x3 (known flags are 0x1 shader tracing and 0x2 "
                       "disable optimization), the flags are recorded and "
                       "ignored"));
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
}

/* ---- 7. 存活着色器计数 ----------------------------------------------------- */

static void
case_live_counts(void)
{
   const struct d3d12_dxil_corpus_entry *cs =
      &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_CS_EMPTY];
   D3D12DDIARG_CREATE_SHADER_0026 args;
   D3D12DDI_HSHADER first;
   D3D12DDI_HSHADER second;
   D3D12DDI_HDEVICE hDevice;

   setup();
   hDevice = device_handle();
   args = board_args(cs->code);
   first.pDrvPrivate = shader_mem;
   second.pDrvPrivate = shader_mem2;

   d3d12_shader_create_compute(hDevice, &args, first);
   d3d12_shader_create_compute(hDevice, &args, second);
   CHECK(live_shaders() == 2);
   d3d12_shader_destroy(hDevice, first);
   CHECK(live_shaders() == 1);
   d3d12_shader_destroy(hDevice, second);
   CHECK(live_shaders() == 0);

   /* 没建过的对象（全零）只写一行原因。 */
   sink_reset();
   memset(shader_mem, 0, sizeof(shader_mem));
   d3d12_shader_destroy(hDevice, first);
   CHECK(live_shaders() == 0);
   CHECK(sink_contains("has no created marker"));
}

/* ---- 9. DXBC 令牌流的着色器对象 -------------------------------------------- */

/* 语料版本令牌的文本，与 d3d12_trace_program_text 同一写法。 */
static void
dxbc_program_text(unsigned version, char *out, size_t out_size)
{
   static const char *const kinds[] = { "ps", "vs", "gs", "hs", "ds", "cs" };
   unsigned kind = version >> 16;

   snprintf(out, out_size, "%s_%u_%u", kinds[kind], (version >> 4) & 0xfu,
            version & 0xfu);
}

/* 各份 fxc 语料的 DDI 形式各建一个着色器对象：私有大小按令牌流与各组签名回答、
 * 对象记字节码种类 DXBC、令牌流整段复制、签名条目逐项复制、建成行带 bytecode=
 * 与版本令牌。外壳与域走细分的大小入口与各自的创建入口，签名经
 * IOSignatures.Tessellation 交输入、输出与补丁常量三组（补丁常量取语料条目的
 * patch_signature 与 patch_count）。入口种类不符与种类不在 0、1、2、5 的取值经
 * pfnCalcPrivateShaderSize 拒绝。 */
static void
case_dxbc_objects(void)
{
   static unsigned char code[4096];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_in[4];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_out[4];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_patch[8];
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_TESSELLATION_IO_SIGNATURES tess;
   D3D12DDIARG_CREATE_SHADER_0026 args;
   struct d3d12_shader_info info;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   const struct d3d12_dxbc_corpus_entry *e;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch;
   unsigned patch_count;
   bool tessellation;
   char program[16];
   char want[256];
   SIZE_T size;
   unsigned i;

   for (i = 0; i < D3D12_DXBC_CORPUS_COUNT; i++) {
      e = &d3d12_dxbc_corpus[i];
      setup();
      hDevice = device_handle();
      CHECK(e->token_size <= sizeof(code));
      memcpy(code, e->token, e->token_size);
      args = board_args(code);
      memset(&sig, 0, sizeof(sig));
      /* 语料里的条目是 const 数组，DDI 的指针不带 const：复制进局部数组。 */
      memset(entries_in, 0, sizeof(entries_in));
      memset(entries_out, 0, sizeof(entries_out));
      if (e->input_count > 0)
         memcpy(entries_in, e->input_signature,
                e->input_count * sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012));
      if (e->output_count > 0)
         memcpy(entries_out, e->output_signature,
                e->output_count * sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012));
      hShader.pDrvPrivate = shader_mem;
      tessellation = e->kind == D3D12_DXIL_SHADER_HULL ||
                     e->kind == D3D12_DXIL_SHADER_DOMAIN;
      /* 补丁常量一组取条目自己的那份：只有外壳与域有，其余阶段为 0 项。 */
      patch = e->patch_signature;
      patch_count = e->patch_count;
      CHECK(tessellation || (patch_count == 0 && patch == NULL));
      CHECK(patch_count <= N_ELEMENTS(entries_patch));
      if (patch_count > N_ELEMENTS(entries_patch))
         patch_count = 0;
      memset(entries_patch, 0, sizeof(entries_patch));
      if (patch_count > 0)
         memcpy(entries_patch, patch,
                patch_count * sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012));

      if (tessellation) {
         /* 外壳与域：签名经 IOSignatures.Tessellation 交三组，私有内存由细分的
          * 大小入口按三组条数回答；pfnCalcPrivateShaderSize 对这两种回 0。 */
         memset(&tess, 0, sizeof(tess));
         tess.pInputSignature = entries_in;
         tess.NumInputSignatureEntries = e->input_count;
         tess.pOutputSignature = entries_out;
         tess.NumOutputSignatureEntries = e->output_count;
         tess.pPatchConstantSignature = entries_patch;
         tess.NumPatchConstantSignatureEntries = patch_count;
         args.IOSignatures.Tessellation = &tess;
         size = d3d12_shader_calc_private_tessellation_size(hDevice, &args);
         CHECK(d3d12_shader_calc_private_size(hDevice, &args) == 0);
      } else {
         sig.pInputSignature = entries_in;
         sig.NumInputSignatureEntries = e->input_count;
         sig.pOutputSignature = entries_out;
         sig.NumOutputSignatureEntries = e->output_count;
         args.IOSignatures.Standard = &sig;
         size = d3d12_shader_calc_private_size(hDevice, &args);
      }

      /* 私有内存按令牌流的字节数与各组签名条目回答。 */
      CHECK(size == d3d12_shader_private_size_with_signatures(
                       e->token_size, e->input_count, e->output_count,
                       patch_count));
      sink_reset();

      if (e->kind == D3D12_DXIL_SHADER_COMPUTE)
         d3d12_shader_create_compute(hDevice, &args, hShader);
      else if (e->kind == D3D12_DXIL_SHADER_VERTEX)
         d3d12_shader_create_vertex(hDevice, &args, hShader);
      else if (e->kind == D3D12_DXIL_SHADER_GEOMETRY)
         d3d12_shader_create_geometry(hDevice, &args, hShader);
      else if (e->kind == D3D12_DXIL_SHADER_HULL)
         d3d12_shader_create_hull(hDevice, &args, hShader);
      else if (e->kind == D3D12_DXIL_SHADER_DOMAIN)
         d3d12_shader_create_domain(hDevice, &args, hShader);
      else
         d3d12_shader_create_pixel(hDevice, &args, hShader);
      CHECK(d3d12_fake_rt_error_count(&rt) == 0);
      CHECK(live_shaders() == 1);
      dxbc_program_text(e->program_version, program, sizeof(program));
      snprintf(want, sizeof(want),
               "created: %s (0x%08x), bytecode=DXBC, %u bytes", program,
               e->program_version, e->token_size);
      CHECK(sink_contains(want));

      /* 对象里的内容：字节码种类、版本令牌与整段复制的令牌流。 */
      CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                                  &info));
      CHECK(info.bytecode == D3D12_DXBC_BYTECODE_DXBC);
      CHECK(info.kind == e->kind);
      CHECK(info.program_version == e->program_version);
      CHECK(info.code_size == e->token_size);
      CHECK(memcmp(info.code, e->token, e->token_size) == 0);

      /* 改写运行时的缓冲：对象里的副本不变。 */
      memset(code, 0x5a, e->token_size);
      CHECK(memcmp(info.code, e->token, e->token_size) == 0);

      /* 两组签名条目逐项复制。 */
      CHECK(info.input_count == e->input_count);
      CHECK(info.output_count == e->output_count);
      if (e->input_count > 0)
         CHECK(memcmp(info.input_signature, e->input_signature,
                      e->input_count *
                         sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012)) == 0);
      else
         CHECK(info.input_signature == NULL);
      if (e->output_count > 0)
         CHECK(memcmp(info.output_signature, e->output_signature,
                      e->output_count *
                         sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012)) == 0);
      else
         CHECK(info.output_signature == NULL);

      /* 补丁常量一组：外壳与域逐项复制，其余阶段没有这一组。 */
      CHECK(info.patch_count == patch_count);
      if (patch_count > 0)
         CHECK(memcmp(info.patch_signature, patch,
                      patch_count *
                         sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012)) == 0);
      else
         CHECK(info.patch_signature == NULL);

      d3d12_shader_destroy(hDevice, hShader);
      CHECK(live_shaders() == 0);
   }

   /* 入口种类不符：vs_5_1 的令牌流交给计算入口。私有大小没有入口、按令牌流的
    * 种类回答（签名条目走开发板实测那份 0 项的）；创建经 pfnSetErrorCb 回
    * E_INVALIDARG。 */
   e = &d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_VS_5_1];
   setup();
   hDevice = device_handle();
   memcpy(code, e->token, e->token_size);
   args = board_args(code);
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_size(hDevice, &args) ==
         d3d12_shader_private_size(e->token_size));
   sink_reset();
   d3d12_shader_create_compute(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(sink_contains("shader kind=1 does not match entry kind=5"));
   CHECK(live_shaders() == 0);

   /* 种类不在 0、1、2、5 之内：外壳（3）的令牌流在 pfnCalcPrivateShaderSize
    * 写原因并回 0，与 DXIL 程序的外壳种类同一做法。 */
   setup();
   hDevice = device_handle();
   wr32(code, 0x00030050u);
   wr32(code + 4, 2);
   wr32(code + 8, 0);
   args = board_args(code);
   CHECK(d3d12_shader_calc_private_size(hDevice, &args) == 0);
   CHECK(sink_contains("shader kind=3 is not pixel (0), vertex (1), geometry "
                       "(2), compute (5) or amplification (14)"));
   printf("dxbc objects: %u corpus entries (kinds 0, 1, 2, 5), entry mismatch, "
          "kind 3 rejected\n",
          (unsigned)D3D12_DXBC_CORPUS_COUNT);
}

/* ---- 10. 外壳与域着色器对象 ------------------------------------------------- */

/* 三组签名（条目按 SDK 头构造；细分语料）：输入与输出各两项
 * （SV_Position 与一项用户语义，两组的用户项掩码不同，拷贝次序错时 memcmp
 * 不相等），补丁常量三项（三角域的三条边因子 SV_TessFactor，系统值 17～19、
 * 寄存器 0～2、掩码 x、32 位浮点）。33 条的一组用于越界拒绝。 */
static void
case_tessellation_shaders(void)
{
   static unsigned char code[1200];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_in[2];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_out[2];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_patch[3];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_over[33];
   D3D12DDIARG_TESSELLATION_IO_SIGNATURES tess;
   D3D12DDIARG_CREATE_SHADER_0026 args;
   struct d3d12_shader_info info;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   char want[384];
   SIZE_T size;
   unsigned i;

   entries_in[0] = signature_entry(1 /* SV_Position */, 0, 0xf, 3);
   entries_in[1] = signature_entry(0, 1, 0x3, 3);
   entries_out[0] = signature_entry(1 /* SV_Position */, 0, 0xf, 3);
   entries_out[1] = signature_entry(0, 1, 0xc, 3);
   entries_patch[0] = signature_entry(
      17 /* SV_TessFactor U==0 边 */, 0, 0x1, 3 /* 32 位浮点 */);
   entries_patch[1] = signature_entry(18 /* V==0 边 */, 1, 0x1, 3);
   entries_patch[2] = signature_entry(19 /* W==0 边 */, 2, 0x1, 3);
   for (i = 0; i < N_ELEMENTS(entries_over); i++)
      entries_over[i] = signature_entry(0, i, 0x1, 3);

   /* 外壳对象（hs_6_0）：细分大小入口按三组条数回答，pfnCalcPrivateShaderSize
    * 对种类 3 仍拒绝；三组条目按输入、输出、补丁常量的次序复制进对象。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00030060u, 1040);
   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = entries_in;
   tess.NumInputSignatureEntries = 2;
   tess.pOutputSignature = entries_out;
   tess.NumOutputSignatureEntries = 2;
   tess.pPatchConstantSignature = entries_patch;
   tess.NumPatchConstantSignatureEntries = 3;
   args = board_args(code);
   args.IOSignatures.Tessellation = &tess;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;

   CHECK(d3d12_shader_calc_private_tessellation_size(hDevice, &args) ==
         d3d12_shader_private_size_with_signatures(1064, 2, 2, 3));
   sink_reset();
   CHECK(d3d12_shader_calc_private_size(hDevice, &args) == 0);
   CHECK(sink_contains("shader kind=3 is not pixel (0), vertex (1), "
                       "geometry (2), compute (5) or amplification (14)"));

   d3d12_shader_create_hull(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   snprintf(want, sizeof(want),
            "pfnCreateHullShader: shader %p created: hs_6_0 (0x00030060), "
            "1064 bytes, in=2 out=2 patch=3, hash "
            "d4d971d33763af7a2354fa0e1614dc04",
            (void *)shader_mem);
   CHECK(sink_contains(want));
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                               &info));
   CHECK(info.kind == 3);
   CHECK(info.program_version == 0x00030060u);
   CHECK(info.input_count == 2 && info.output_count == 2 &&
         info.patch_count == 3);
   CHECK(memcmp(info.input_signature, entries_in, sizeof(entries_in)) == 0);
   CHECK(memcmp(info.output_signature, entries_out, sizeof(entries_out)) == 0);
   CHECK(memcmp(info.patch_signature, entries_patch,
                sizeof(entries_patch)) == 0);
   CHECK((const void *)info.patch_signature != (const void *)entries_patch);
   CHECK((const unsigned char *)info.patch_signature ==
         (const unsigned char *)info.output_signature + sizeof(entries_out));
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   /* 域对象（ds_6_0）：同一次建成与核对，对象记种类 4。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00040060u, 1040);
   args = board_args(code);
   args.IOSignatures.Tessellation = &tess;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   size = d3d12_shader_calc_private_tessellation_size(hDevice, &args);
   CHECK(size == d3d12_shader_private_size_with_signatures(1064, 2, 2, 3));
   /* 七条签名条目共 140 字节，按 8 字节补齐成 144：私有内存的总字节数是 8 的
    * 倍数。 */
   CHECK(size % D3D12_SHADER_CODE_ALIGN == 0);
   d3d12_shader_create_domain(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   snprintf(want, sizeof(want),
            "pfnCreateDomainShader: shader %p created: ds_6_0 (0x00040060), "
            "1064 bytes, in=2 out=2 patch=3, hash "
            "d4d971d33763af7a2354fa0e1614dc04",
            (void *)shader_mem);
   CHECK(sink_contains(want));
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                               &info));
   CHECK(info.kind == 4);
   CHECK(info.patch_count == 3 && info.patch_signature != NULL);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   /* 细分大小入口对像素程序写原因并回 0（外壳与域之外的种类）。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00000060u, 1040);
   args = board_args(code);
   args.IOSignatures.Tessellation = &tess;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   CHECK(d3d12_shader_calc_private_tessellation_size(hDevice, &args) == 0);
   CHECK(sink_contains("shader kind=0 is not hull (3) or domain (4)"));

   /* 补丁常量 33 条：越界写段名、条数与上限；大小回 0，创建拒绝并报
    * E_INVALIDARG。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00030060u, 1040);
   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = entries_in;
   tess.NumInputSignatureEntries = 2;
   tess.pOutputSignature = entries_out;
   tess.NumOutputSignatureEntries = 2;
   tess.pPatchConstantSignature = entries_over;
   tess.NumPatchConstantSignatureEntries = 33;
   args = board_args(code);
   args.IOSignatures.Tessellation = &tess;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_tessellation_size(hDevice, &args) == 0);
   CHECK(sink_contains("the patch constant signature has 33 entries, the "
                       "limit is 32"));
   sink_reset();
   d3d12_shader_create_hull(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(live_shaders() == 0);
   CHECK(sink_contains("the patch constant signature has 33 entries, the "
                       "limit is 32"));
   CHECK(sink_contains("E_INVALIDARG (0x80070057) reported to the runtime"));

   /* 指针为空而条数非 0：拒绝并写方向、条数与字段名。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00030060u, 1040);
   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = entries_in;
   tess.NumInputSignatureEntries = 2;
   tess.pOutputSignature = entries_out;
   tess.NumOutputSignatureEntries = 2;
   tess.pPatchConstantSignature = NULL;
   tess.NumPatchConstantSignatureEntries = 2;
   args = board_args(code);
   args.IOSignatures.Tessellation = &tess;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_tessellation_size(hDevice, &args) == 0);
   d3d12_shader_create_hull(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(live_shaders() == 0);
   CHECK(sink_contains("has 2 patch constant entries but "
                       "pPatchConstantSignature is NULL"));

   /* 外壳入口收到域程序、域入口收到外壳程序：各拒绝一次，原因写两个种类。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00040060u, 1040);
   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = entries_in;
   tess.NumInputSignatureEntries = 2;
   tess.pOutputSignature = entries_out;
   tess.NumOutputSignatureEntries = 2;
   tess.pPatchConstantSignature = entries_patch;
   tess.NumPatchConstantSignatureEntries = 3;
   args = board_args(code);
   args.IOSignatures.Tessellation = &tess;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   d3d12_shader_create_hull(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(live_shaders() == 0);
   CHECK(sink_contains("shader kind=4 does not match entry kind=3"));

   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00030060u, 1040);
   args = board_args(code);
   args.IOSignatures.Tessellation = &tess;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   d3d12_shader_create_domain(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(live_shaders() == 0);
   CHECK(sink_contains("shader kind=3 does not match entry kind=4"));

   /* DXBC 令牌流的外壳（hs_5_0）：建成行带 bytecode=、版本令牌与三组条目数，
    * 对象记字节码种类；销毁后计数归 0。 */
   setup();
   hDevice = device_handle();
   wr32(code, 0x00030050u);
   wr32(code + 4, 2);
   wr32(code + 8, 0);
   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = entries_in;
   tess.NumInputSignatureEntries = 2;
   tess.pOutputSignature = entries_out;
   tess.NumOutputSignatureEntries = 2;
   tess.pPatchConstantSignature = entries_patch;
   tess.NumPatchConstantSignatureEntries = 3;
   args = board_args(code);
   args.IOSignatures.Tessellation = &tess;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_tessellation_size(hDevice, &args) ==
         d3d12_shader_private_size_with_signatures(8, 2, 2, 3));
   d3d12_shader_create_hull(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   snprintf(want, sizeof(want),
            "pfnCreateHullShader: shader %p created: hs_5_0 (0x00030050), "
            "bytecode=DXBC, 8 bytes, in=2 out=2 patch=3, hash "
            "d4d971d33763af7a2354fa0e1614dc04",
            (void *)shader_mem);
   CHECK(sink_contains(want));
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                               &info));
   CHECK(info.bytecode == D3D12_DXBC_BYTECODE_DXBC);
   CHECK(info.kind == 3);
   CHECK(info.patch_count == 3 && info.patch_signature != NULL);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   printf("tessellation shaders: hull hs_6_0 and domain ds_6_0 created, "
          "kind 3 and 4, in=2 out=2 patch=3\n");
}

/* ---- 11. 带流输出的着色器对象 ----------------------------------------------- */

/* 流输出声明取下文三张表：A 是一条流下的整寄存器、部分分量、间隔与同一寄存器的
 * 换序（7 条，步长 32 与 28）；B 是几何段两条流（3 条，步长 16 与 24）；C 是顶点
 * 段的裁剪与剔除距离（4 条，步长 20）。步长按每条条目的寄存器与分量个数累加，
 * 建对象只复制这些条目，不校验，因此这里直接原样交进去。 */
static const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY so_decl_a[7] = {
   { 0, 0, 0, 0xf },   { 0, 0, 1, 0xf }, { 0, 1, 2, 0x3 },
   { 0, 1, 0xffffffffu /* 间隔条目 */, 0x3 },
   { 0, 1, 2, 0x4 },   { 0, 1, 3, 0x8 }, { 0, 1, 3, 0x1 },
};

static const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY so_decl_b[3] = {
   { 0, 0, 1, 0xf },
   { 1, 1, 0, 0xf },
   { 1, 1, 1, 0x3 },
};

static const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY so_decl_c[4] = {
   { 0, 0, 2, 0x1 },
   { 0, 0, 2, 0x2 },
   { 0, 0, 1, 0xc },
   { 0, 0, 3, 0x1 },
};

/* "没有流送光栅化"的取值，与 WDK d3d12umddi.h 的 D3D12_SO_NO_RASTERIZED_STREAM
 * 相同（前端关掉了那组常量的守卫，这里不能用那个名字）。 */
#define SO_TEST_NO_RASTERIZED_STREAM 0xffffffffu

static void
case_stream_output(void)
{
   /* gts_so_vs 的声明，按探针的语义与分量对应到 DDI 寄存器。 */
   static const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY decl_vs[] = {
      { 0, 0, 0, 0x3 },
      { 0, 0, D3D12_SO_GAP_REGISTER, 0x1 },
      { 0, 0, 1, 0xe },
   };
   static unsigned char code[4096];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_in[2];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_out[2];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 entries_patch[3];
   D3D12DDIARG_TESSELLATION_IO_SIGNATURES tess;
   D3D12DDIARG_STAGE_IO_SIGNATURES sig;
   D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 so_args;
   struct d3d12_shader_stream_output so;
   struct d3d12_shader_info info;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   const struct d3d12_dxil_corpus_entry *e;
   SIZE_T size;
   UINT strides[2];

   entries_in[0] = signature_entry(0, 1, 0x3, 3);
   entries_in[1] = signature_entry(0, 2, 0x7, 3);
   entries_out[0] = signature_entry(1 /* SV_Position */, 0, 0xf, 3);
   entries_out[1] = signature_entry(0, 1, 0x3, 3);
   entries_patch[0] = signature_entry(17, 0, 0x1, 3);
   entries_patch[1] = signature_entry(18, 1, 0x1, 3);
   entries_patch[2] = signature_entry(19, 2, 0x1, 3);
   memset(&sig, 0, sizeof(sig));
   sig.pInputSignature = entries_in;
   sig.NumInputSignatureEntries = 2;
   sig.pOutputSignature = entries_out;
   sig.NumOutputSignatureEntries = 2;
   memset(&tess, 0, sizeof(tess));
   tess.pInputSignature = entries_in;
   tess.NumInputSignatureEntries = 2;
   tess.pOutputSignature = entries_out;
   tess.NumOutputSignatureEntries = 2;
   tess.pPatchConstantSignature = entries_patch;
   tess.NumPatchConstantSignatureEntries = 3;

   /* 顶点语料带用例 A 的 7 条声明：私有大小等于普通大小加流输出段；对象里的
    * 声明、步长与 RasterizedStream 逐项相同，建成行在行尾写出这些值。 */
   e = &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION];
   CHECK(e->kind == 1 && e->size <= sizeof(code));
   setup();
   hDevice = device_handle();
   memcpy(code, e->code, e->size);
   strides[0] = 32;
   strides[1] = 28;
   memset(&so_args, 0, sizeof(so_args));
   so_args.CreateShader = board_args(code);
   so_args.CreateShader.IOSignatures.Standard = &sig;
   so_args.pOutputStreamDecl = so_decl_a;
   so_args.NumEntries = 7;
   so_args.BufferStridesInBytes = strides;
   so_args.NumStrides = 2;
   so_args.RasterizedStream = 0;
   hShader.pDrvPrivate = shader_mem;

   size = d3d12_shader_calc_private_stream_output_size(hDevice, &so_args);
   CHECK(size == d3d12_shader_private_size_with_stream_output(
                     (unsigned)e->size, 2, 2, 0, 7));
   CHECK(size > d3d12_shader_private_size_with_signatures((unsigned)e->size,
                                                          2, 2, 0));
   CHECK(size % D3D12_SHADER_CODE_ALIGN == 0);

   d3d12_shader_create_stream_output(hDevice, &so_args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   CHECK(sink_contains("pfnCreateGeometryShaderWithStreamOutput: shader"));
   CHECK(sink_contains("so entries=7 strides=32,28,0,0 rasterized=0"));
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                               &info));
   CHECK(info.kind == 1 && info.code_size == e->size);
   CHECK(memcmp(info.code, e->code, e->size) == 0);
   CHECK(info.input_count == 2 && info.output_count == 2);
   CHECK(memcmp(info.output_signature, entries_out, sizeof(entries_out)) == 0);
   CHECK(d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)shader_mem, &so));
   CHECK(so.entry_count == 7 && so.entries != NULL);
   CHECK(so.entries != so_decl_a);
   CHECK(memcmp(so.entries, so_decl_a, sizeof(so_decl_a)) == 0);
   CHECK(so.stride_count == 2);
   CHECK(so.stride[0] == 32 && so.stride[1] == 28 && so.stride[2] == 0 &&
         so.stride[3] == 0);
   CHECK(so.rasterized_stream == 0);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   /* 几何语料带用例 B 的两条流：RasterizedStream 取"没有流送光栅化"时建成行
    * 写 rasterized=none，对象记原值。 */
   e = &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_GS_PASSTHROUGH];
   CHECK(e->kind == 2 && e->size <= sizeof(code));
   setup();
   hDevice = device_handle();
   memcpy(code, e->code, e->size);
   strides[0] = 16;
   strides[1] = 24;
   memset(&so_args, 0, sizeof(so_args));
   so_args.CreateShader = board_args(code);
   so_args.CreateShader.IOSignatures.Standard = &sig;
   so_args.pOutputStreamDecl = so_decl_b;
   so_args.NumEntries = 3;
   so_args.BufferStridesInBytes = strides;
   so_args.NumStrides = 2;
   so_args.RasterizedStream = SO_TEST_NO_RASTERIZED_STREAM;
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_stream_output_size(hDevice, &so_args) ==
         d3d12_shader_private_size_with_stream_output((unsigned)e->size, 2, 2,
                                                      0, 3));
   d3d12_shader_create_stream_output(hDevice, &so_args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   CHECK(sink_contains("so entries=3 strides=16,24,0,0 rasterized=none"));
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                               &info));
   CHECK(info.kind == 2);
   CHECK(d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)shader_mem, &so));
   CHECK(so.entry_count == 3);
   CHECK(memcmp(so.entries, so_decl_b, sizeof(so_decl_b)) == 0);
   CHECK(so.rasterized_stream == SO_TEST_NO_RASTERIZED_STREAM);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   /* 域语料带用例 C 的 4 条声明：签名取 Tessellation 三组（与
    * pfnCreateDomainShader 相同），对象记种类 4 与 patch=3。 */
   e = &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_DS_TRI_INTEGER_CW];
   CHECK(e->kind == 4 && e->size <= sizeof(code));
   setup();
   hDevice = device_handle();
   memcpy(code, e->code, e->size);
   strides[0] = 20;
   strides[1] = 0;
   memset(&so_args, 0, sizeof(so_args));
   so_args.CreateShader = board_args(code);
   so_args.CreateShader.IOSignatures.Tessellation = &tess;
   so_args.pOutputStreamDecl = so_decl_c;
   so_args.NumEntries = 4;
   so_args.BufferStridesInBytes = strides;
   so_args.NumStrides = 1;
   so_args.RasterizedStream = SO_TEST_NO_RASTERIZED_STREAM;
   hShader.pDrvPrivate = shader_mem;
   size = d3d12_shader_calc_private_stream_output_size(hDevice, &so_args);
   CHECK(size == d3d12_shader_private_size_with_stream_output((unsigned)e->size,
                                                              2, 2, 3, 4));
   /* 三组签名共七条（2+2+3）140 字节，按 8 字节补齐成 144：流输出段的起点与
    * 私有内存的总字节数都是 8 的倍数。 */
   CHECK(size % D3D12_SHADER_CODE_ALIGN == 0);
   d3d12_shader_create_stream_output(hDevice, &so_args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   CHECK(sink_contains("so entries=4 strides=20,0,0,0 rasterized=none"));
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                               &info));
   CHECK(info.kind == 4 && info.patch_count == 3);
   CHECK(info.input_count == 2 && info.output_count == 2);
   CHECK(memcmp(info.input_signature, entries_in, sizeof(entries_in)) == 0);
   CHECK(memcmp(info.output_signature, entries_out, sizeof(entries_out)) == 0);
   CHECK(memcmp(info.patch_signature, entries_patch,
                sizeof(entries_patch)) == 0);
   CHECK(d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)shader_mem, &so));
   CHECK(so.entry_count == 4 && so.stride_count == 1 && so.stride[0] == 20);
   CHECK(memcmp(so.entries, so_decl_c, sizeof(so_decl_c)) == 0);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   /* 像素程序交给带流输出的入口：大小回 0 并写种类，创建经 pfnSetErrorCb 回
    * E_INVALIDARG。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x00000060u, 1040);
   memset(&so_args, 0, sizeof(so_args));
   so_args.CreateShader = board_args(code);
   so_args.CreateShader.IOSignatures.Standard = &sig;
   hShader.pDrvPrivate = shader_mem;
   sink_reset();
   CHECK(d3d12_shader_calc_private_stream_output_size(hDevice, &so_args) == 0);
   CHECK(sink_contains("shader kind=0 is not vertex (1), geometry (2) or "
                       "domain (4)"));
   d3d12_shader_create_stream_output(hDevice, &so_args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(live_shaders() == 0);
   CHECK(sink_contains("E_INVALIDARG (0x80070057) reported to the runtime"));

   /* 开发板实测：pShaderCode=NULL，Flags=0x0，输入与输出各两项。 */
   setup();
   hDevice = device_handle();
   entries_in[0] = signature_entry(1, 0, 0xf, 3);
   entries_in[1] = signature_entry(0, 1, 0xf, 3);
   memcpy(entries_out, entries_in, sizeof(entries_out));
   memset(&so_args, 0, sizeof(so_args));
   so_args.CreateShader = board_args(NULL);
   so_args.CreateShader.IOSignatures.Standard = &sig;
   so_args.pOutputStreamDecl = decl_vs;
   so_args.NumEntries = sizeof(decl_vs) / sizeof(decl_vs[0]);
   strides[0] = 24;
   so_args.BufferStridesInBytes = strides;
   so_args.NumStrides = 1;
   CHECK(d3d12_shader_calc_private_stream_output_size(hDevice, &so_args) ==
         d3d12_shader_private_size_with_stream_output(0, 2, 2, 0,
                                                     so_args.NumEntries));
   d3d12_shader_create_stream_output(hDevice, &so_args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   CHECK(sink_contains("created: no program, so entries=3 strides=24,0,0,0 "
                       "rasterized=0"));
   CHECK(d3d12_shader_get_info(hShader.pDrvPrivate, &info));
   CHECK(info.kind == D3D12_SHADER_KIND_NO_PROGRAM && info.code_size == 0 &&
         info.code == NULL && info.patch_count == 0);
   CHECK(info.input_count == 2 && info.input_signature != NULL &&
         info.input_signature != entries_in &&
         memcmp(info.input_signature, entries_in, sizeof(entries_in)) == 0);
   CHECK(info.output_count == 2 && info.output_signature != NULL &&
         info.output_signature != entries_out &&
         memcmp(info.output_signature, entries_out, sizeof(entries_out)) == 0);
   CHECK(d3d12_shader_get_stream_output(hShader.pDrvPrivate, &so));
   CHECK(so.entry_count == so_args.NumEntries && so.entries != NULL &&
         so.entries != decl_vs && memcmp(so.entries, decl_vs, sizeof(decl_vs)) == 0);
   CHECK(so.stride_count == 1 && so.stride[0] == 24 && so.rasterized_stream == 0);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   /* NumEntries=0：建成，对象带流输出段但 0 条声明，查询回真、条目指针为空。 */
   setup();
   hDevice = device_handle();
   memcpy(code, d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].code,
          d3d12_dxil_corpus[D3D12_DXIL_CORPUS_GFX_VS_POSITION].size);
   memset(&so_args, 0, sizeof(so_args));
   so_args.CreateShader = board_args(code);
   so_args.CreateShader.IOSignatures.Standard = &sig;
   so_args.RasterizedStream = 0;
   hShader.pDrvPrivate = shader_mem;
   d3d12_shader_create_stream_output(hDevice, &so_args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   CHECK(sink_contains("so entries=0 strides=0,0,0,0 rasterized=0"));
   CHECK(d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)shader_mem, &so));
   CHECK(so.entry_count == 0 && so.entries == NULL);
   CHECK(so.stride_count == 0);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   /* 声明指针为空而条数非 0：不拒绝，写一行原因并按 0 条记。 */
   setup();
   hDevice = device_handle();
   memset(&so_args, 0, sizeof(so_args));
   so_args.CreateShader = board_args(code);
   so_args.CreateShader.IOSignatures.Standard = &sig;
   so_args.NumEntries = 2;
   so_args.RasterizedStream = 0;
   hShader.pDrvPrivate = shader_mem;
   d3d12_shader_create_stream_output(hDevice, &so_args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   CHECK(sink_contains("NumEntries=2 but pOutputStreamDecl is NULL"));
   CHECK(sink_contains("so entries=0 strides=0,0,0,0 rasterized=0"));
   CHECK(d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)shader_mem, &so));
   CHECK(so.entry_count == 0 && so.entries == NULL);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   /* 普通对象（不带流输出的入口）查询回假，建成行不带 so entries=。 */
   setup();
   hDevice = device_handle();
   memset(&so, 0xaa, sizeof(so));
   {
      D3D12DDIARG_CREATE_SHADER_0026 args = board_args(code);

      args.IOSignatures.Standard = &sig;
      hShader.pDrvPrivate = shader_mem;
      d3d12_shader_create_vertex(hDevice, &args, hShader);
   }
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   CHECK(!sink_contains("so entries="));
   CHECK(!d3d12_shader_get_stream_output(
            (const struct d3d12_shader *)shader_mem, &so));
   CHECK(so.entry_count == 0xaaaaaaaau);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   printf("stream output objects: vertex 7 entries, geometry 3 entries, "
          "domain 4 entries, empty and NULL declarations accepted\n");
}

/* ---- 12. 网格与放大着色器对象 ----------------------------------------------- */

/* 网格段的签名照语料的两份编法拼成：顶点输出取 ms_tri 的两项（SV_Position 寄存器
 * 0、COLOR0 寄存器 1；ms_prim 的顶点输出只有 SV_Position）；图元输出取 ms_prim 的
 * 三项（SV_PrimitiveID 系统值 7、寄存器 0，PRIMCOLOR0 寄存器 1，SV_CullPrimitive 由
 * dxc 记作 special、不占寄存器行）。DDI 头没有写不占行的寄存器号，按全 1 输入，
 * 系统值取 0（D3D10_SB_NAME_UNDEFINED）。 */
static void
case_mesh_shaders(void)
{
   static unsigned char code[1200];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 vertex_out[2];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 primitive_out[3];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 rows_33[33];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 vertex_17[17];
   static D3D12DDIARG_SIGNATURE_ENTRY_0012 primitive_16[16];
   D3D12DDIARG_MESH_IO_SIGNATURES mesh;
   D3D12DDIARG_STAGE_IO_SIGNATURES standard;
   D3D12DDIARG_CREATE_SHADER_0026 args;
   struct d3d12_shader_info info;
   D3D12DDI_HSHADER hShader;
   D3D12DDI_HDEVICE hDevice;
   char want[384];
   SIZE_T size;
   unsigned i;

   vertex_out[0] = signature_entry(1 /* SV_Position */, 0, 0xf, 3);
   vertex_out[1] = signature_entry(0, 1, 0xf, 3);
   primitive_out[0] = signature_entry(7 /* SV_PrimitiveID */, 0, 0x1,
                                      1 /* 32 位无符号整数 */);
   primitive_out[1] = signature_entry(0, 1, 0xf, 3);
   primitive_out[2] = signature_entry(0, 0xffffffffu, 0x1, 1);
   for (i = 0; i < N_ELEMENTS(rows_33); i++)
      rows_33[i] = signature_entry(0, i, 0xf, 3);
   for (i = 0; i < N_ELEMENTS(vertex_17); i++)
      vertex_17[i] = signature_entry(0, i, 0xf, 3);
   for (i = 0; i < N_ELEMENTS(primitive_16); i++)
      primitive_16[i] = signature_entry(0, i, 0xf, 3);

   /* 网格对象（ms_6_5）：网格大小入口按两组条数回答，pfnCalcPrivateShaderSize
    * 对种类 13 拒绝；顶点输出记作输出组，图元输出记作图元组，补丁常量组为 0。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x000d0065u, 1040);
   memset(&mesh, 0, sizeof(mesh));
   mesh.pVertexOutputSignature = vertex_out;
   mesh.NumVertexOutputSignatureEntries = 2;
   mesh.pPrimitiveOutputSignature = primitive_out;
   mesh.NumPrimitiveOutputSignatureEntries = 3;
   args = board_args(code);
   args.IOSignatures.Mesh = &mesh;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   size = d3d12_shader_calc_private_mesh_size(hDevice, &args);
   CHECK(size == d3d12_shader_private_size_with_signatures(1064, 0, 2, 3));
   CHECK(size % D3D12_SHADER_CODE_ALIGN == 0);
   sink_reset();
   CHECK(d3d12_shader_calc_private_size(hDevice, &args) == 0);
   CHECK(sink_contains("shader kind=13 is not pixel (0), vertex (1), "
                       "geometry (2), compute (5) or amplification (14)"));
   d3d12_shader_create_mesh(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   /* 建成行的程序名由 d3d12_trace_program_text 给出：它只认种类 0～5 的简称，
    * 网格与放大写成 kind<种类>_<主>_<次>。 */
   snprintf(want, sizeof(want),
            "pfnCreateMeshShader: shader %p created: kind13_6_5 (0x000d0065), "
            "1064 bytes, vertex out=2 primitive out=3, hash "
            "d4d971d33763af7a2354fa0e1614dc04",
            (void *)shader_mem);
   CHECK(sink_contains(want));
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                               &info));
   CHECK(info.kind == D3D12_DXIL_SHADER_MESH);
   CHECK(info.program_version == 0x000d0065u);
   CHECK(info.code_size == 1064);
   CHECK(info.input_count == 0 && info.input_signature == NULL);
   CHECK(info.output_count == 2 && info.primitive_count == 3);
   CHECK(info.patch_count == 0 && info.patch_signature == NULL);
   CHECK(memcmp(info.output_signature, vertex_out, sizeof(vertex_out)) == 0);
   CHECK(memcmp(info.primitive_signature, primitive_out,
                sizeof(primitive_out)) == 0);
   CHECK((const unsigned char *)info.primitive_signature ==
         (const unsigned char *)info.output_signature + sizeof(vertex_out));
   CHECK((const void *)info.primitive_signature != (const void *)primitive_out);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   /* Mesh 为空：两组都按 0 项建成。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x000d0065u, 1040);
   args = board_args(code);
   args.IOSignatures.Mesh = NULL;
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_mesh_size(hDevice, &args) ==
         d3d12_shader_private_size_with_signatures(1064, 0, 0, 0));
   d3d12_shader_create_mesh(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                               &info));
   CHECK(info.output_count == 0 && info.primitive_count == 0 &&
         info.primitive_signature == NULL);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   /* 网格范围拒绝别的种类：像素（0）与顶点（1）程序交给网格大小入口回 0，
    * 交给网格建立入口报 E_INVALIDARG，原因写两个种类。 */
   for (i = 0; i < 2; i++) {
      unsigned version = i == 0 ? 0x00000065u : 0x00010065u;

      setup();
      hDevice = device_handle();
      build_dxil(code, sizeof(code), version, 1040);
      args = board_args(code);
      args.IOSignatures.Mesh = &mesh;
      hShader.pDrvPrivate = shader_mem;
      CHECK(d3d12_shader_calc_private_mesh_size(hDevice, &args) == 0);
      snprintf(want, sizeof(want), "shader kind=%u is not mesh (13)", i);
      CHECK(sink_contains(want));
      d3d12_shader_create_mesh(hDevice, &args, hShader);
      CHECK(d3d12_fake_rt_error_count(&rt) == 1);
      CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
      CHECK(live_shaders() == 0);
      snprintf(want, sizeof(want),
               "shader kind=%u does not match entry kind=13", i);
      CHECK(sink_contains(want));
   }

   /* 33 行：一组 33 个寄存器（第 33 个寄存器号 32 越界），以及顶点 17 行加
    * 图元 16 行（单组都在 32 行以内，合计 33 行）。两种都写原因，大小回 0，
    * 建立报 E_INVALIDARG。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x000d0065u, 1040);
   memset(&mesh, 0, sizeof(mesh));
   mesh.pVertexOutputSignature = rows_33;
   mesh.NumVertexOutputSignatureEntries = 33;
   args = board_args(code);
   args.IOSignatures.Mesh = &mesh;
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_mesh_size(hDevice, &args) == 0);
   CHECK(sink_contains("vertex output signature entry 32 has Register=32, the "
                       "mesh signature has 32 rows"));
   d3d12_shader_create_mesh(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(live_shaders() == 0);

   setup();
   hDevice = device_handle();
   memset(&mesh, 0, sizeof(mesh));
   mesh.pVertexOutputSignature = vertex_17;
   mesh.NumVertexOutputSignatureEntries = 17;
   mesh.pPrimitiveOutputSignature = primitive_16;
   mesh.NumPrimitiveOutputSignatureEntries = 16;
   args = board_args(code);
   args.IOSignatures.Mesh = &mesh;
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_mesh_size(hDevice, &args) == 0);
   CHECK(sink_contains("the mesh signature uses 17 vertex rows and 16 "
                       "primitive rows (17 entries and 16 entries), the limit "
                       "is 32 rows in total"));
   d3d12_shader_create_mesh(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(live_shaders() == 0);

   /* 32 行整：顶点 16 行（17 个元素，最后两个元素同在寄存器 15，掩码 0x3 与
    * 0xc，不多算一行）加图元 16 行。建成。 */
   setup();
   hDevice = device_handle();
   for (i = 0; i < 16; i++)
      vertex_17[i] = signature_entry(0, i, i == 15 ? 0x3 : 0xf, 3);
   vertex_17[16] = signature_entry(0, 15, 0xc, 3);
   memset(&mesh, 0, sizeof(mesh));
   mesh.pVertexOutputSignature = vertex_17;
   mesh.NumVertexOutputSignatureEntries = 17;
   mesh.pPrimitiveOutputSignature = primitive_16;
   mesh.NumPrimitiveOutputSignatureEntries = 16;
   args = board_args(code);
   args.IOSignatures.Mesh = &mesh;
   hShader.pDrvPrivate = shader_mem;
   size = d3d12_shader_calc_private_mesh_size(hDevice, &args);
   CHECK(size == d3d12_shader_private_size_with_signatures(1064, 0, 17, 16));
   d3d12_shader_create_mesh(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);

   /* 指针为空而条数非 0：拒绝并写方向、条数与字段名。 */
   setup();
   hDevice = device_handle();
   memset(&mesh, 0, sizeof(mesh));
   mesh.pPrimitiveOutputSignature = NULL;
   mesh.NumPrimitiveOutputSignatureEntries = 2;
   args = board_args(code);
   args.IOSignatures.Mesh = &mesh;
   hShader.pDrvPrivate = shader_mem;
   CHECK(d3d12_shader_calc_private_mesh_size(hDevice, &args) == 0);
   CHECK(sink_contains("has 2 primitive output entries but "
                       "pPrimitiveOutputSignature is NULL"));
   d3d12_shader_create_mesh(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(live_shaders() == 0);

   /* 放大对象（as_6_5）：没有专用的大小入口，pfnCalcPrivateShaderSize 接受种类
    * 14；签名取 Standard（运行时给 0 项）；网格大小入口拒绝种类 14。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x000e0065u, 1040);
   memset(&standard, 0, sizeof(standard));
   args = board_args(code);
   args.IOSignatures.Standard = &standard;
   memcpy(args.ShaderCodeHash.Hash, board_vs_hash, sizeof(board_vs_hash));
   hShader.pDrvPrivate = shader_mem;
   size = d3d12_shader_calc_private_size(hDevice, &args);
   CHECK(size == d3d12_shader_private_size(1064));
   CHECK(d3d12_shader_calc_private_mesh_size(hDevice, &args) == 0);
   CHECK(sink_contains("shader kind=14 is not mesh (13)"));
   sink_reset();
   d3d12_shader_create_amplification(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);
   CHECK(live_shaders() == 1);
   snprintf(want, sizeof(want),
            "pfnCreateAmplificationShader: shader %p created: kind14_6_5 "
            "(0x000e0065), 1064 bytes, in=0 out=0, hash "
            "d4d971d33763af7a2354fa0e1614dc04",
            (void *)shader_mem);
   CHECK(sink_contains(want));
   CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                               &info));
   CHECK(info.kind == D3D12_DXIL_SHADER_AMPLIFICATION);
   CHECK(info.input_count == 0 && info.output_count == 0 &&
         info.patch_count == 0 && info.primitive_count == 0);
   d3d12_shader_destroy(hDevice, hShader);
   CHECK(live_shaders() == 0);
   CHECK(d3d12_fake_rt_error_count(&rt) == 0);

   /* 放大入口收到网格程序：拒绝，原因写两个种类。 */
   setup();
   hDevice = device_handle();
   build_dxil(code, sizeof(code), 0x000d0065u, 1040);
   args = board_args(code);
   args.IOSignatures.Standard = &standard;
   hShader.pDrvPrivate = shader_mem;
   d3d12_shader_create_amplification(hDevice, &args, hShader);
   CHECK(d3d12_fake_rt_error_count(&rt) == 1);
   CHECK(d3d12_fake_rt_error(&rt, 0) == E_INVALIDARG);
   CHECK(live_shaders() == 0);
   CHECK(sink_contains("shader kind=13 does not match entry kind=14"));

   /* 语料里 dxc 编出的真实程序：ms_tri 与 as_basic 各建一次。 */
   {
      const struct d3d12_dxil_corpus_entry *ms =
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_MS_TRI];
      const struct d3d12_dxil_corpus_entry *as =
         &d3d12_dxil_corpus[D3D12_DXIL_CORPUS_AS_BASIC];

      setup();
      hDevice = device_handle();
      vertex_out[1] = signature_entry(0, 1, 0xf, 3);
      memset(&mesh, 0, sizeof(mesh));
      mesh.pVertexOutputSignature = vertex_out;
      mesh.NumVertexOutputSignatureEntries = 2;
      args = board_args(ms->code);
      args.IOSignatures.Mesh = &mesh;
      hShader.pDrvPrivate = shader_mem;
      CHECK(d3d12_shader_calc_private_mesh_size(hDevice, &args) ==
            d3d12_shader_private_size_with_signatures(ms->size, 0, 2, 0));
      d3d12_shader_create_mesh(hDevice, &args, hShader);
      CHECK(d3d12_fake_rt_error_count(&rt) == 0);
      CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem,
                                  &info));
      CHECK(info.kind == 13 && info.code_size == ms->size &&
            memcmp(info.code, ms->code, ms->size) == 0);

      args = board_args(as->code);
      args.IOSignatures.Standard = &standard;
      hShader.pDrvPrivate = shader_mem2;
      CHECK(d3d12_shader_calc_private_size(hDevice, &args) ==
            d3d12_shader_private_size(as->size));
      d3d12_shader_create_amplification(hDevice, &args, hShader);
      CHECK(d3d12_fake_rt_error_count(&rt) == 0);
      CHECK(live_shaders() == 2);
      CHECK(d3d12_shader_get_info((const struct d3d12_shader *)shader_mem2,
                                  &info));
      CHECK(info.kind == 14 && info.code_size == as->size);
      hShader.pDrvPrivate = shader_mem2;
      d3d12_shader_destroy(hDevice, hShader);
      hShader.pDrvPrivate = shader_mem;
      d3d12_shader_destroy(hDevice, hShader);
      CHECK(live_shaders() == 0);
   }
   printf("mesh shaders: mesh ms_6_5 out=2 prim=3 and amplification as_6_5 "
          "created, 33-row signatures rejected\n");
}

int
main(void)
{
   case_ddi_contract();
   case_board_shader();
   case_board_vertex_shader();
   case_geometry_shader();
   case_entry_mismatch();
   case_rejections();
   case_library_reference();
   case_private_size_and_flags();
   case_live_counts();
   case_dxbc_objects();
   case_tessellation_shaders();
   case_stream_output();
   case_mesh_shaders();

   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_reset_for_test();
   printf("d3d12_shader_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
