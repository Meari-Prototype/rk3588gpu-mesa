/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器对象（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/ 与
 * rk3588gpu-win/docs/d3d12/shaders/compute-pso/）。
 *
 * 十四个设备核心表项：pfnCalcPrivateShaderSize、pfnCreateVertexShader、
 * pfnCreatePixelShader、pfnCreateGeometryShader、pfnCreateComputeShader、
 * pfnCalcPrivateTessellationShaderSize、pfnCreateHullShader、
 * pfnCreateDomainShader、pfnDestroyShader、带流输出的
 * pfnCalcPrivateGeometryShaderWithStreamOutput 与
 * pfnCreateGeometryShaderWithStreamOutput，以及网格与放大的
 * pfnCreateAmplificationShader、pfnCreateMeshShader 与
 * pfnCalcPrivateMeshShaderSize（网格段的签名取联合体的 Mesh，见下面这两个
 * 入口的说明）。像素、顶点、几何、计算、外壳、域、网格（13）与放大（14）
 * 八种着色器共用一个对象布局与同一份校验：收 DXIL 程序或 DXBC 字节码
 * （d3d12_dxil_program.h 的纯函数；DXBC 是 SM 4/5 的令牌流，直接传入或取自容器
 * 里的 SHEX/SHDR 部分），把字节码复制进运行时给的私有内存——DXIL 复制整段代码，
 * DXBC 复制令牌流——再复制签名条目（像素、顶点、几何与计算取联合体的 Standard，
 * 两组；外壳与域取 Tessellation，输入、输出与补丁常量三组），记下根签名句柄、
 * Flags、ShaderCodeHash、程序版本、种类与字节码种类，不翻译代码。管线状态在
 * pfnCreatePipelineState 里才翻译与编译（D12-DXIL-CPSO 的管线状态部分），那时按
 * 查询函数取这里复制下来的代码与签名，不读运行时的原缓冲；计算与图形两条管线都
 * 按对象的字节码种类选翻译入口，DXBC 另经合成容器进翻译库。
 *
 * 对象布局：定长头部紧跟代码，代码按 8 字节对齐；代码之后依次是输入、输出与
 * 补丁常量三组 D3D12DDIARG_SIGNATURE_ENTRY_0012 条目（其余阶段没有补丁常量组，
 * 只占前两组）。头部的大小是 sizeof(struct d3d12_shader)，编译期核对它是 8 的
 * 倍数，因此代码的起点与签名条目的起点都按对齐读。签名条目是 20 字节，三组共
 * 奇数条时整段不是 8 的倍数，条目之后补几个字节到 8 的倍数。带流输出的对象在
 * 补齐后的签名区之后另有一个流输出段：段头（标记、条数、NumStrides 原值、四个
 * 步长、RasterizedStream）与声明的副本，段头与条目都是 8 的倍数，私有内存的
 * 字节数因此仍是 8 的倍数。私有内存的字节数是
 * d3d12_shader_private_size_with_signatures（没有流输出段）与
 * d3d12_shader_private_size_with_stream_output（有流输出段），四个大小入口与
 * 九个创建入口用这两个函数算，两处不会写出分配范围。
 *
 * 建着色器没有返回值，错误经核心层回调 pfnSetErrorCb(hRTDevice, hr) 交给运行时：
 * 字节码被拒绝、入口种类与字节码种类不符时返回 E_INVALIDARG，
 * LibraryReference.hLibrary 非空时只写一行原因并忽略该引用、仍然建对象（管线库
 * 条目是管线状态，不存单独着色器）。各处都先写一行原因（对象、字段与取值）。
 *
 * 建成的行（计算着色器的行与只收计算着色器时相同，其余四种多写程序版本与签名
 * 条目数；外壳与域写三组条目数 in= out= patch=；DXBC 字节码多写 bytecode= 与
 * 版本令牌；带流输出的对象在行尾多写 so entries= 与各段步长、光栅化流号）：
 * pfnCreateComputeShader: shader <地址> created: cs_6_0, <字节数> bytes,
 * hash <32 位十六进制>
 * pfnCreateVertexShader: shader <地址> created: vs_6_0 (0x<程序版本>),
 * <字节数> bytes, in=<项数> out=<项数>, hash <32 位十六进制>
 * pfnCreateHullShader: shader <地址> created: hs_6_0 (0x<程序版本>),
 * <字节数> bytes, in=<项数> out=<项数> patch=<项数>, hash <32 位十六进制>
 * pfnCreateComputeShader（DXBC）: shader <地址> created: cs_5_0 (0x<版本令牌>),
 * bytecode=DXBC, <字节数> bytes, hash <32 位十六进制>
 *
 * 文档：D12-GSH-COMP
 */

#ifndef D3D12_SHADER_H
#define D3D12_SHADER_H

#include "d3d12_adapter.h"
#include "d3d12_dxbc_program.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 对象头之后代码副本的 8 字节对齐。运行时给的私有内存按 16 字节对齐，代码起点
 * 由头部大小决定，对齐后 64 位字段可以直接读。 */
#define D3D12_SHADER_CODE_ALIGN 8u

/* 超出程序版本令牌的 16 位种类字段，仅用于没有字节码的流输出对象。 */
#define D3D12_SHADER_KIND_NO_PROGRAM (1u << 16)

/* 着色器对象。不透明：前端只持有指针，字段经下面的查询函数取用。头部的字段全部
 * 在代码副本之前，代码副本的起点是 sizeof(struct d3d12_shader)。 */
struct d3d12_shader;

/* 着色器对象里的内容，交给管线状态（D12-DXIL-CPSO 的管线状态部分）读取。
 * code、input_signature、output_signature 与 patch_signature 指向对象里的副本，
 * 不是运行时的缓冲：对象保持有效时这些指针才有效，调用方不释放它们，也不改写
 * 它们指向的内容。 */
struct d3d12_shader_info {
   D3D12DDI_HROOTSIGNATURE root_signature;
   D3D12DDI_CREATE_SHADER_FLAGS flags;
   D3D12DDI_SHADERCACHE_HASH hash; /* 运行时给的哈希原样记下，不从代码计算 */
   unsigned kind;                  /* 版本令牌高 16 位：0 像素、1 顶点、2 几何、
                                    * 3 外壳、4 域、5 计算；无程序时取
                                    * D3D12_SHADER_KIND_NO_PROGRAM */
   unsigned program_version;       /* 版本令牌（第 1 个双字）：(类型 << 16) | 模型 */
   enum d3d12_dxbc_bytecode bytecode; /* 字节码种类：DXIL 程序或 DXBC 令牌流 */
   unsigned code_size;             /* 代码副本的字节数：DXIL 整段代码，DXBC 令牌流 */
   const unsigned char *code;      /* 代码副本；无程序时为 NULL */
   unsigned input_count;           /* 输入签名条目数 */
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *input_signature;  /* 输入条目的副本 */
   unsigned output_count;          /* 输出签名条目数 */
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *output_signature; /* 输出条目的副本 */
   unsigned patch_count;           /* 补丁常量签名条目数；外壳与域之外的阶段为 0 */
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch_signature;  /* 补丁常量条目的副本，
                                                              * 没有时为 NULL */
   unsigned primitive_count;       /* 网格段的图元输出签名条目数；其余阶段为 0。
                                    * 网格段的顶点输出签名在 output_* 里，
                                    * 没有输入签名 */
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *primitive_signature; /* 图元输出条目的
                                                                 * 副本，没有时为
                                                                 * NULL */
};

/* 私有内存的字节数：对象头、按 D3D12_SHADER_CODE_ALIGN 向上取整后的代码字节数，
 * 以及输入、输出与补丁常量三组签名条目。每组条目数乘
 * sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012)（20 字节）后相加，整段再按
 * D3D12_SHADER_CODE_ALIGN 向上取整：条目总数为奇数时签名区之后有 4 字节补齐，
 * 结果仍是 8 的倍数。条数按 64 位累加再折回 SIZE_T，越界条数不会把大小回绕成
 * 小值；条数上限在建入口按组核对。code_size 为 0 时也要放头部。计算着色器的
 * 三份签名都是 0 项，私有内存与只算代码时相同。 */
SIZE_T
d3d12_shader_private_size_with_signatures(unsigned code_size,
                                          unsigned input_entries,
                                          unsigned output_entries,
                                          unsigned patch_constant_entries);

/* 带流输出段时的私有内存字节数：上面的大小加段头，再加声明条数乘
 * sizeof(D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY)。签名区、段头与条目都是
 * 8 的倍数，结果仍是 8 的倍数。没有流输出的对象不调用这个函数。 */
SIZE_T
d3d12_shader_private_size_with_stream_output(unsigned code_size,
                                             unsigned input_entries,
                                             unsigned output_entries,
                                             unsigned patch_constant_entries,
                                             unsigned stream_output_entries);

/* 只有代码副本时的私有内存字节数，等于上面函数传三个 0。 */
SIZE_T
d3d12_shader_private_size(unsigned code_size);

/* pfnCalcPrivateShaderSize 的实现。没有入口，按程序头的种类接受像素（0）、顶点
 * （1）、几何（2）、计算（5）与放大（14）五种，其余种类（含外壳 3 与域 4，它们
 * 归下面的细分入口；网格 13 归 pfnCalcPrivateMeshShaderSize）写原因并返回 0。接受时返回
 * d3d12_shader_private_size_with_signatures（DXBC 取令牌流的长度（直接传入的，
 * 或容器里 SHEX/SHDR 部分的数据），DXIL 程序取程序头里的长度）；拒绝时返回 0
 * 并写一行原因，随后的创建入口用同一份判断拒绝并调 pfnSetErrorCb。Flags 与
 * LibraryReference 不影响大小。 */
SIZE_T APIENTRY
d3d12_shader_calc_private_size(D3D12DDI_HDEVICE hDevice,
                               const D3D12DDIARG_CREATE_SHADER_0026 *pArgs);

/* pfnCalcPrivateTessellationShaderSize 的实现（设备核心表下标 22）。与上面的
 * 函数同一做法，只按程序头的种类接受外壳（3）与域（4）两种，其余种类写原因并
 * 返回 0；签名从 IOSignatures.Tessellation 取三组，条数计入大小。 */
SIZE_T APIENTRY
d3d12_shader_calc_private_tessellation_size(D3D12DDI_HDEVICE hDevice,
                                            const D3D12DDIARG_CREATE_SHADER_0026 *pArgs);

/* 六个创建入口的实现。入口按参数结构的入口种类核对程序头的种类（顶点 1、像素
 * 0、几何 2、外壳 3、域 4、计算 5），不符时写原因（对象、入口种类、程序头种类）
 * 并经 pfnSetErrorCb 返回 E_INVALIDARG；其余照同一份做法：复制整段代码、复制签名
 * 条目（外壳与域从 IOSignatures.Tessellation 取输入、输出与补丁常量三组，其余
 * 阶段从 Standard 取两组）、记下参数并写建成行。LibraryReference.hLibrary 非空
 * 时写一行原因并忽略该引用。Flags 的两位（着色器跟踪、关优化）记下后忽略，
 * 第一次写一行。成功的对象计入设备的存活着色器数。 */
VOID APIENTRY
d3d12_shader_create_vertex(D3D12DDI_HDEVICE hDevice,
                           const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                           D3D12DDI_HSHADER hShader);

VOID APIENTRY
d3d12_shader_create_pixel(D3D12DDI_HDEVICE hDevice,
                          const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                          D3D12DDI_HSHADER hShader);

VOID APIENTRY
d3d12_shader_create_geometry(D3D12DDI_HDEVICE hDevice,
                             const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                             D3D12DDI_HSHADER hShader);

/* pfnCreateHullShader（表内下标 23）与 pfnCreateDomainShader（24）。外壳只收
 * 种类 3，域只收 4，其余写原因（入口名、收到的种类）拒绝。 */
VOID APIENTRY
d3d12_shader_create_hull(D3D12DDI_HDEVICE hDevice,
                         const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                         D3D12DDI_HSHADER hShader);

VOID APIENTRY
d3d12_shader_create_domain(D3D12DDI_HDEVICE hDevice,
                           const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                           D3D12DDI_HSHADER hShader);

VOID APIENTRY
d3d12_shader_create_compute(D3D12DDI_HDEVICE hDevice,
                            const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                            D3D12DDI_HSHADER hShader);

/* pfnCreateAmplificationShader（设备核心表下标 118）。只收种类 14（放大），签名
 * 取 IOSignatures.Standard 两组（放大段的输出是 payload，运行时一般给 0 项）。
 * DDI 表没有放大段专用的大小入口，私有内存的大小由 pfnCalcPrivateShaderSize
 * 算（它按程序头接受种类 14）。 */
VOID APIENTRY
d3d12_shader_create_amplification(D3D12DDI_HDEVICE hDevice,
                                  const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                                  D3D12DDI_HSHADER hShader);

/* pfnCreateMeshShader（下标 119）与 pfnCalcPrivateMeshShaderSize（下标 120）。
 * 只收种类 13（网格），其余写原因（入口名、收到的种类）拒绝。签名取
 * IOSignatures.Mesh：顶点输出签名记作输出组，图元输出签名记作 primitive 组
 * （d3d12_shader_get_info 的 primitive_count 与 primitive_signature）。两组按
 * MeshShader.md 的"Signature Linkage"核对：每个寄存器号占一行，单个寄存器号
 * 不超过 31，两组的行数之和不超过 32；寄存器号为 0xffffffff 的系统值
 * （SV_CullPrimitive 一类）不占行。越界时写原因（组名、条目、寄存器号或两组
 * 行数），大小入口返回 0，建立入口经 pfnSetErrorCb 返回 E_INVALIDARG。 */
SIZE_T APIENTRY
d3d12_shader_calc_private_mesh_size(D3D12DDI_HDEVICE hDevice,
                                    const D3D12DDIARG_CREATE_SHADER_0026 *pArgs);

VOID APIENTRY
d3d12_shader_create_mesh(D3D12DDI_HDEVICE hDevice,
                         const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                         D3D12DDI_HSHADER hShader);

/* 着色器对象里的流输出段，由带流输出的两个入口建出。entries 指向对象里的声明
 * 副本（D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY 的数组），对象保持有效时
 * 这些指针才有效；调用方不释放、不改写它们。stride 是建对象时复制的前四个步长
 * （不足四个的记 0），stride_count 是运行时的 NumStrides 原值。 */
struct d3d12_shader_stream_output {
   unsigned entry_count;         /* 声明的条数；pOutputStreamDecl 为空时记 0 */
   const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *entries; /* 声明的副本 */
   unsigned stride_count;        /* NumStrides 原值，可能大于 4 */
   unsigned stride[4];           /* 前 min(NumStrides, 4) 个步长，其余为 0 */
   unsigned rasterized_stream;   /* RasterizedStream 原值：0～3 或
                                  * D3D12_SO_NO_RASTERIZED_STREAM */
};

/* pfnCalcPrivateGeometryShaderWithStreamOutput（表内下标 20）与
 * pfnCreateGeometryShaderWithStreamOutput（21）的实现。参数是
 * D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026：内嵌一份
 * D3D12DDIARG_CREATE_SHADER_0026，再带声明、步长与 RasterizedStream。
 * 收顶点（1）、几何（2）与域（4）三种字节码，其余种类写原因并经
 * pfnSetErrorCb 返回 E_INVALIDARG。字节码为空时建无程序对象，签名取 Standard
 * 的输入与输出两组。代码、签名与声明都只复制，声明不在这里校验：
 * 校验放在建管线状态（D3D12 运行时在建对象失败后移除设备，合法声明一律建成）。
 * 域程序的签名取联合体的 Tessellation 三组，与 pfnCreateDomainShader 相同。 */
SIZE_T APIENTRY
d3d12_shader_calc_private_stream_output_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *pArgs);

VOID APIENTRY
d3d12_shader_create_stream_output(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *pArgs,
   D3D12DDI_HSHADER hShader);

/* pfnDestroyShader 的实现。六种种类共用：对象头里的标记不是建成的取值时（运行时
 * 在失败的创建路径上调了销毁，或句柄不对）只写一行原因，不改计数。 */
VOID APIENTRY
d3d12_shader_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HSHADER hShader);

/* 取对象里的内容；shader 为空或不是建成的对象时返回假，out 不动。 */
bool
d3d12_shader_get_info(const struct d3d12_shader *shader,
                      struct d3d12_shader_info *out);

/* 取对象里的流输出段；对象带流输出段时返回真并填 out（指向对象里的副本），
 * 普通对象返回假，out 不动。 */
bool
d3d12_shader_get_stream_output(const struct d3d12_shader *shader,
                               struct d3d12_shader_stream_output *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_SHADER_H */
