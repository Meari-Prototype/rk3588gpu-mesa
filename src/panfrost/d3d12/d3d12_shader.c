/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器对象的实现（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/ 与
 * rk3588gpu-win/docs/d3d12/shaders/compute-pso/）。
 * 对象布局、设备核心表项的取舍与建成行见 d3d12_shader.h。
 *
 * 像素、顶点、几何、计算、外壳、域、网格与放大八种着色器走同一份代码：只校验
 * 字节码并复制代码与签名条目，不做翻译。网格取 Mesh 的顶点输出与图元输出两组
 * （两组合计不超过 32 行），放大取 Standard 两组。收 DXIL 程序与 DXBC 令牌流
 * 两种字节码（d3d12_dxil_program.h 的纯函数，DXBC 的核对在
 * d3d12_dxbc_program.h）：DXIL 复制整段代码，DXBC 复制令牌流（运行时交 DXBC
 * 容器时取其中 SHEX/SHDR 部分的数据）。签名条目按阶段取联合体：像素、顶点、
 * 几何、计算与放大取 Standard 的两组；
 * 外壳与域取 Tessellation 的输入、输出与补丁常量三组（各自的条数上限 32，越界
 * 与指针为空而条数非 0 都拒绝）。翻译与编译在管线状态（D12-DXIL-CPSO 的管线
 * 状态部分）里做，那时按 d3d12_shader_get_info 取对象里的副本。开发板实测运行时
 * 在管线状态失败后立即销毁着色器对象，因此对象不得引用运行时的代码缓冲，也不得引用管线状态
 * 的内存。
 *
 * 拒绝的写法：每一类拒绝有固定的原因键，第一次写全文（对象、字段与取值），
 * 之后只计数。原因键由 shader_read_code 按纯函数拒绝的位置给出，不同的拒绝
 * 各自写一行。
 *
 * 文档：D12-GSH-COMP
 */

#include "d3d12_shader.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_cache_rules.h"
#include "d3d12_device.h"
#include "d3d12_dxil_program.h"
#include "d3d12_log.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_trace.h"

/* 建成的对象在头部里的标记；销毁时据此判断对象是否建成过。八种程序种类与流输出
 * 对象共用。 */
#define D3D12_SHADER_MAGIC 0x53484452u /* 'SHDR' 按小端读成的 32 位值 */

/* 流输出段段头的标记。普通对象没有这一段，头部的 so_present 为 0。 */
#define D3D12_SHADER_SO_MAGIC 0x534f5554u /* 'SOUT' 按小端读成的 32 位值 */

/* 对象里可复制的步长个数：运行时最多交四个，NumStrides 原值仍记下。 */
#define D3D12_SHADER_SO_STRIDE_COUNT 4u

/* RasterizedStream 表示"没有流送光栅化"的取值。取 WDK d3d12umddi.h 的
 * D3D12_SO_NO_RASTERIZED_STREAM（0xffffffff）同值：前端在包含 WDK 头之前关掉了
 * 那组 const 常量的守卫（d3d12_adapter.h 文件头），这里不能用那个名字。 */
#define D3D12_SHADER_SO_NO_RASTERIZED_STREAM 0xffffffffu

/* 头部的大小：代码副本的起点。结构的第一个字段按 D3D12_SHADER_CODE_ALIGN 对齐，
 * 整个结构因此按它对齐，大小补齐到它的倍数：32 位目标上指针只占 4 字节，不加
 * 对齐时结构只按 4 对齐，大小可以不是 8 的倍数。64 位目标上结构本来就按 8 对齐，
 * 加对齐不改大小与字段偏移。结构后面的编译期断言核对这一条。 */
#define D3D12_SHADER_HEADER_SIZE ((SIZE_T)sizeof(struct d3d12_shader))

/* 入口不指定着色器种类：pfnCalcPrivateShaderSize 按程序头的种类接受像素（0）、
 * 顶点（1）、几何（2）与计算（5）四种；细分的大小入口按种类接受外壳（3）与域
 * （4）两种。 */
#define D3D12_SHADER_ENTRY_ANY 0xffffffffu

/* 外壳与域的三组签名各自的条数上限：D3D 的输入、输出与补丁常量各有 32 个
 * 寄存器，外壳与域同一上限。越界的条目没有寄存器可放，拒绝而不夹小。 */
#define D3D12_SHADER_TESS_SIGNATURE_MAX 32u

/* 流输出段：段头之后是声明的副本。段头是 8 的倍数、条目是 16 字节，段头的起点
 * 在补齐到 8 字节的签名区之后，所以整段不影响代码与签名条目的对齐（下面的核对
 * 把这条假设钉在编译期）。 */
struct d3d12_shader_so_header {
   unsigned magic;              /* D3D12_SHADER_SO_MAGIC */
   unsigned entry_count;        /* 声明的条数；pOutputStreamDecl 为空时记 0 */
   unsigned stride_count;       /* NumStrides 原值 */
   unsigned rasterized_stream;  /* RasterizedStream 原值 */
   unsigned stride[D3D12_SHADER_SO_STRIDE_COUNT]; /* 复制的步长，其余为 0 */
};

struct d3d12_shader {
   _Alignas(D3D12_SHADER_CODE_ALIGN) unsigned magic;
   unsigned kind;            /* 版本令牌高 16 位：0 像素、1 顶点、2 几何、
                              * 3 外壳、4 域、5 计算 */
   unsigned program_version; /* 版本令牌（第 1 个双字）：(类型 << 16) | 模型 */
   enum d3d12_dxbc_bytecode bytecode; /* 字节码种类：DXIL 程序或 DXBC 令牌流 */
   unsigned code_size;       /* 代码副本的字节数：DXIL 整段代码，DXBC 令牌流 */
   unsigned input_count;     /* 输入签名条目数 */
   unsigned output_count;    /* 输出签名条目数 */
   unsigned patch_count;     /* 补丁常量签名条目数；外壳与域之外的阶段为 0 */
   unsigned primitive_count; /* 图元输出签名条目数；网格之外的阶段为 0。网格
                              * 段没有补丁常量组，图元组占第三组的位置 */
   unsigned so_present;      /* 1：对象带流输出段（由带流输出的入口建出） */
   D3D12DDI_CREATE_SHADER_FLAGS flags;
   D3D12DDI_HROOTSIGNATURE root_signature;
   D3D12DDI_SHADERCACHE_HASH hash;
   struct d3d12_device *device; /* 存活着色器计数的归属 */
};

/* 头部与流输出段的对齐核对：头部的大小是代码副本的起点，段头（连同 16 字节的
 * 声明条目）决定流输出段的内部布局。签名区由 shader_aligned_signature_size 补齐
 * 到 D3D12_SHADER_CODE_ALIGN，所以流输出段的段头与私有内存的总字节数仍是 8 的
 * 倍数；补齐这一步不在编译期核对的范围里。 */
static_assert(sizeof(struct d3d12_shader) % D3D12_SHADER_CODE_ALIGN == 0,
              "the shader code copy starts right after struct d3d12_shader "
              "and must be D3D12_SHADER_CODE_ALIGN aligned");

typedef char d3d12_shader_so_align_check
   [(sizeof(struct d3d12_shader_so_header) % D3D12_SHADER_CODE_ALIGN == 0 &&
     sizeof(D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY) %
             D3D12_SHADER_CODE_ALIGN ==
         0)
       ? 1
       : -1];

static SIZE_T
shader_aligned_code_size(unsigned code_size)
{
   return ((SIZE_T)code_size + D3D12_SHADER_CODE_ALIGN - 1) &
          ~((SIZE_T)D3D12_SHADER_CODE_ALIGN - 1);
}

/* 三组签名条目的总字节数，向上取整到 D3D12_SHADER_CODE_ALIGN。条目是 20 字节，
 * 条目总数为奇数时整段只有 4 的倍数，因此签名区之后补几个字节，紧随其后的流输出
 * 段段头与私有内存的总字节数才是 8 的倍数。条数按 64 位累加再折回 SIZE_T，越界的
 * 坏条数不会把 32 位档（x86）的大小回绕成小值。 */
static SIZE_T
shader_aligned_signature_size(unsigned input_entries, unsigned output_entries,
                              unsigned patch_constant_entries)
{
   unsigned long long entries = (unsigned long long)input_entries +
                                (unsigned long long)output_entries +
                                (unsigned long long)patch_constant_entries;
   unsigned long long size =
      entries * sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012);

   return (SIZE_T)((size + D3D12_SHADER_CODE_ALIGN - 1) &
                   ~((unsigned long long)D3D12_SHADER_CODE_ALIGN - 1));
}

SIZE_T
d3d12_shader_private_size(unsigned code_size)
{
   return d3d12_shader_private_size_with_signatures(code_size, 0, 0, 0);
}

/* 三种大小函数共用的计算。stream_output 为真时加流输出段的段头与声明副本。 */
static SIZE_T
shader_private_size(unsigned code_size, unsigned input_entries,
                    unsigned output_entries, unsigned patch_constant_entries,
                    bool stream_output, unsigned stream_output_entries)
{
   SIZE_T size = D3D12_SHADER_HEADER_SIZE + shader_aligned_code_size(code_size);

   /* 签名条目紧接代码副本，起点按 8 字节对齐（头部与代码副本各按 8 字节取整），
    * 每个条目的字段因此按对齐读。三组条目整段再按 8 字节向上取整，补齐的字节使
    * 流输出段的段头与私有内存的总字节数也是 8 的倍数。 */
   size += shader_aligned_signature_size(input_entries, output_entries,
                                         patch_constant_entries);
   if (stream_output) {
      size += sizeof(struct d3d12_shader_so_header);
      size += (SIZE_T)stream_output_entries *
              sizeof(D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY);
   }
   return size;
}

SIZE_T
d3d12_shader_private_size_with_signatures(unsigned code_size,
                                          unsigned input_entries,
                                          unsigned output_entries,
                                          unsigned patch_constant_entries)
{
   return shader_private_size(code_size, input_entries, output_entries,
                              patch_constant_entries, false, 0);
}

SIZE_T
d3d12_shader_private_size_with_stream_output(unsigned code_size,
                                             unsigned input_entries,
                                             unsigned output_entries,
                                             unsigned patch_constant_entries,
                                             unsigned stream_output_entries)
{
   return shader_private_size(code_size, input_entries, output_entries,
                              patch_constant_entries, true,
                              stream_output_entries);
}

/* 代码副本之后签名条目的起点。shader->code_size 是 pfnCalcPrivateShaderSize 与
 * 创建入口共用的取值，两处的偏移因此一致。 */
static unsigned char *
shader_signature_base(struct d3d12_shader *shader)
{
   return (unsigned char *)shader + D3D12_SHADER_HEADER_SIZE +
          shader_aligned_code_size(shader->code_size);
}

/* 签名条目（整段按 8 字节取整）之后流输出段的起点。so_present 为 1 的对象才有
 * 这一段，段头之后是声明的副本。与 shader_private_size 用同一个补齐算法，两处的
 * 偏移因此一致。 */
static size_t
shader_so_offset(const struct d3d12_shader *shader)
{
   return D3D12_SHADER_HEADER_SIZE +
          shader_aligned_code_size(shader->code_size) +
          shader_aligned_signature_size(shader->input_count,
                                        shader->output_count,
                                        shader->patch_count +
                                           shader->primitive_count);
}

static unsigned char *
shader_so_base(struct d3d12_shader *shader)
{
   return (unsigned char *)shader + shader_so_offset(shader);
}

/* 字节码里的种类。读不出合法的 DXIL 程序头与 DXBC 令牌流时返回
 * D3D12_SHADER_ENTRY_ANY：随后 d3d12_dxil_program_read 在种类比较之前拒绝，
 * 不需要这一项。 */
static unsigned
shader_program_kind(const void *code, size_t avail)
{
   struct d3d12_shader_code_info info;
   struct d3d12_dxbc_program dxbc;
   const unsigned char *bytes = (const unsigned char *)code;
   const unsigned char *payload;
   unsigned payload_size;

   d3d12_shader_code_read_info(bytes, avail, &info);
   if (info.kind == D3D12_SHADER_CODE_DXBC) {
      if (info.problem != NULL)
         return D3D12_SHADER_ENTRY_ANY;
      if (!d3d12_dxil_find_part(bytes, &info, &payload, &payload_size)) {
         /* 没有 DXIL 部分：种类在令牌流（容器里的 SHEX/SHDR 部分）的版本令牌里。 */
         if (d3d12_dxbc_program_read(code, avail, &dxbc) == NULL &&
             dxbc.bytecode == D3D12_DXBC_BYTECODE_DXBC)
            return dxbc.kind;
         return D3D12_SHADER_ENTRY_ANY;
      }
      d3d12_shader_code_read_info(payload, payload_size, &info);
   }
   else if (info.kind == D3D12_SHADER_CODE_UNKNOWN && info.avail >= 12) {
      /* 只有令牌流：种类在版本令牌里。 */
      if (d3d12_dxbc_program_read(code, avail, &dxbc) == NULL &&
          dxbc.bytecode == D3D12_DXBC_BYTECODE_DXBC)
         return dxbc.kind;
      return D3D12_SHADER_ENTRY_ANY;
   }
   if (info.kind != D3D12_SHADER_CODE_DXIL || info.problem != NULL)
      return D3D12_SHADER_ENTRY_ANY;
   return info.program_version >> 16;
}

/* 代码副本的字节数：DXIL 复制整段代码（头解析给出的长度），DXBC 复制令牌流。 */
static unsigned
shader_copy_size(const struct d3d12_dxil_program *prog, unsigned info_size)
{
   if (prog->bytecode == D3D12_DXBC_BYTECODE_DXBC)
      return prog->token_size;
   return info_size;
}

/* 代码副本的来源：DXIL 是运行时的 pShaderCode，DXBC 是令牌流的起点（直接传入
 * 的令牌流，或容器里 SHEX/SHDR 部分的数据）。 */
static const void *
shader_copy_source(const struct d3d12_dxil_program *prog, const void *code)
{
   if (prog->bytecode == D3D12_DXBC_BYTECODE_DXBC)
      return prog->token;
   return code;
}

/* 一组签名条目的核对。count 为 0 时 out 置空并接受；条目指针为空或条目所在的
 * 内存读不满时返回原因串（对象是 shader code，写出方向、条目数、指针与可读
 * 字节数）。 */
static const char *
shader_signature_entries(struct d3d12_dxil_program *prog, const void *entries,
                         unsigned count, const char *direction,
                         const char *field,
                         const D3D12DDIARG_SIGNATURE_ENTRY_0012 **out)
{
   size_t need = (size_t)count * sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012);
   size_t readable;

   *out = NULL;
   if (count == 0)
      return NULL;
   if (entries == NULL) {
      return d3d12_dxil_program_fail(
         prog,
         "shader code: IOSignatures has %u %s entries but %s is NULL, "
         "program_version=0x%08x",
         count, direction, field, prog->program_version);
   }
   readable = d3d12_trace_readable_bytes(entries, need);
   if (readable < need) {
      return d3d12_dxil_program_fail(
         prog,
         "shader code: the %s signature has %u entries (%llu bytes) at %p, "
         "only %llu bytes are readable, program_version=0x%08x",
         direction, count, (unsigned long long)need, entries,
         (unsigned long long)readable, prog->program_version);
   }
   *out = (const D3D12DDIARG_SIGNATURE_ENTRY_0012 *)entries;
   return NULL;
}

/* 外壳与域的一组签名：先按组核对条数上限（越界写段名、条数与上限），其余交
 * shader_signature_entries（指针为空而条数非 0 在那里拒绝）。 */
static const char *
shader_tess_signature_entries(struct d3d12_dxil_program *prog,
                              const void *entries, unsigned count,
                              const char *direction, const char *field,
                              const D3D12DDIARG_SIGNATURE_ENTRY_0012 **out)
{
   *out = NULL;
   if (count > D3D12_SHADER_TESS_SIGNATURE_MAX) {
      return d3d12_dxil_program_fail(
         prog,
         "shader code: the %s signature has %u entries, the limit is %u, "
         "program_version=0x%08x",
         direction, count, D3D12_SHADER_TESS_SIGNATURE_MAX,
         prog->program_version);
   }
   return shader_signature_entries(prog, entries, count, direction, field,
                                   out);
}

/* 入口接受的着色器种类组与签名的取法。 */
enum shader_entry_scope {
   /* 像素、顶点、几何、计算与放大，签名取联合体的 Standard 两组。 */
   D3D12_SHADER_SCOPE_STANDARD,
   /* 外壳与域，签名取联合体的 Tessellation 三组。 */
   D3D12_SHADER_SCOPE_TESS,
   /* 带流输出：顶点、几何、域与无程序，只有域取 Tessellation 三组。 */
   D3D12_SHADER_SCOPE_STREAM_OUT,
   /* 网格，签名取联合体的 Mesh 两组：顶点输出记作输出组，图元输出记作第三组
    * （对象里的 primitive_count）。 */
   D3D12_SHADER_SCOPE_MESH,
};

/* 网格段签名的行数上限：MeshShader.md 的"Signature Linkage"一节规定顶点与图元
 * 元素合在一个 32 行（128 个标量）的签名里，顶点与图元不共用一行。 */
#define D3D12_SHADER_MESH_SIGNATURE_ROWS 32u

/* 不占寄存器行的系统值（例如 SV_CullPrimitive，dxc 的签名里记作 special）的
 * 寄存器号。DDI 头没有写这一取值，按 D3D11 DDI 签名条目的惯例取全 1 [推断]。 */
#define D3D12_SHADER_SIGNATURE_NO_REGISTER 0xffffffffu

/* 行掩码里的行数。 */
static unsigned
shader_row_count(unsigned mask)
{
   unsigned n = 0;

   for (; mask != 0; mask &= mask - 1)
      n++;
   return n;
}

/* 网格段一组签名占用的行：每个寄存器号一行，同一行可以有几个元素（各占一部分
 * 分量）。寄存器号越出 32 行时 *bad 指向该条目、返回假；否则 *mask 是用到的行。 */
static bool
shader_mesh_signature_rows(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entries,
                           unsigned count, unsigned *mask, unsigned *bad)
{
   unsigned i;

   *mask = 0;
   for (i = 0; i < count; i++) {
      unsigned reg = entries[i].Register;

      if (reg == D3D12_SHADER_SIGNATURE_NO_REGISTER)
         continue;
      if (reg >= D3D12_SHADER_MESH_SIGNATURE_ROWS) {
         *bad = i;
         return false;
      }
      *mask |= 1u << reg;
   }
   return true;
}

/* 网格段的两组签名：先按组核对指针与可读字节（shader_signature_entries），
 * 再核对行数：顶点与图元两组的行数之和不超过 32，单个寄存器号不超过 31。 */
static const char *
shader_mesh_signatures(struct d3d12_dxil_program *prog,
                       const D3D12DDIARG_MESH_IO_SIGNATURES *mesh,
                       const D3D12DDIARG_SIGNATURE_ENTRY_0012 **vertex_entries,
                       const D3D12DDIARG_SIGNATURE_ENTRY_0012 **primitive_entries)
{
   const char *reason;
   unsigned vertex_rows;
   unsigned primitive_rows;
   unsigned rows;
   unsigned bad = 0;

   reason = shader_signature_entries(
      prog, mesh->pVertexOutputSignature, mesh->NumVertexOutputSignatureEntries,
      "vertex output", "pVertexOutputSignature", vertex_entries);
   if (reason == NULL) {
      reason = shader_signature_entries(
         prog, mesh->pPrimitiveOutputSignature,
         mesh->NumPrimitiveOutputSignatureEntries, "primitive output",
         "pPrimitiveOutputSignature", primitive_entries);
   }
   if (reason != NULL)
      return reason;
   if (!shader_mesh_signature_rows(*vertex_entries,
                                   mesh->NumVertexOutputSignatureEntries,
                                   &vertex_rows, &bad)) {
      return d3d12_dxil_program_fail(
         prog,
         "shader code: vertex output signature entry %u has Register=%u, the "
         "mesh signature has %u rows, program_version=0x%08x",
         bad, (*vertex_entries)[bad].Register,
         D3D12_SHADER_MESH_SIGNATURE_ROWS, prog->program_version);
   }
   if (!shader_mesh_signature_rows(*primitive_entries,
                                   mesh->NumPrimitiveOutputSignatureEntries,
                                   &primitive_rows, &bad)) {
      return d3d12_dxil_program_fail(
         prog,
         "shader code: primitive output signature entry %u has Register=%u, "
         "the mesh signature has %u rows, program_version=0x%08x",
         bad, (*primitive_entries)[bad].Register,
         D3D12_SHADER_MESH_SIGNATURE_ROWS, prog->program_version);
   }
   rows = shader_row_count(vertex_rows) +
          shader_row_count(primitive_rows);
   if (rows > D3D12_SHADER_MESH_SIGNATURE_ROWS) {
      return d3d12_dxil_program_fail(
         prog,
         "shader code: the mesh signature uses %u vertex rows and %u primitive "
         "rows (%u entries and %u entries), the limit is %u rows in total, "
         "program_version=0x%08x",
         shader_row_count(vertex_rows),
         shader_row_count(primitive_rows),
         mesh->NumVertexOutputSignatureEntries,
         mesh->NumPrimitiveOutputSignatureEntries,
         D3D12_SHADER_MESH_SIGNATURE_ROWS, prog->program_version);
   }
   return NULL;
}

/* 该种类的签名取 Tessellation 的三组（外壳、域），其余阶段取 Standard 两组。 */
static bool
shader_kind_uses_tess_signatures(unsigned kind)
{
   return kind == D3D12_DXIL_SHADER_HULL || kind == D3D12_DXIL_SHADER_DOMAIN;
}

/* 没有指定入口时，这一组入口接受的程序头种类。 */
static bool
shader_scope_accepts(enum shader_entry_scope scope, unsigned kind)
{
   switch (scope) {
   case D3D12_SHADER_SCOPE_TESS:
      return kind == D3D12_DXIL_SHADER_HULL ||
             kind == D3D12_DXIL_SHADER_DOMAIN;
   case D3D12_SHADER_SCOPE_STREAM_OUT:
      return kind == D3D12_DXIL_SHADER_VERTEX ||
             kind == D3D12_DXIL_SHADER_GEOMETRY ||
             kind == D3D12_DXIL_SHADER_DOMAIN;
   case D3D12_SHADER_SCOPE_MESH:
      return kind == D3D12_DXIL_SHADER_MESH;
   case D3D12_SHADER_SCOPE_STANDARD:
   default:
      /* 放大段没有专用的大小入口（DDI 表只有 pfnCalcPrivateMeshShaderSize 一个
       * 新的大小入口），按标准范围算大小。 */
      return kind == D3D12_DXIL_SHADER_PIXEL ||
             kind == D3D12_DXIL_SHADER_VERTEX ||
             kind == D3D12_DXIL_SHADER_GEOMETRY ||
             kind == D3D12_DXIL_SHADER_COMPUTE ||
             kind == D3D12_DXIL_SHADER_AMPLIFICATION;
   }
}

/* 读出运行时给的代码并校验。返回 NULL 表示接受，info 是整段代码的头解析结果
 * （kind 为 DXBC 或 DXIL，size 是整段代码的字节数），签名条目的指针与项数也在
 * 这一步给出；否则返回原因串，key 指向这一类拒绝的原因键（字符串常量）。
 * avail 是从 pShaderCode 起连续可读的字节数，读取范围不超出它。entry_kind 是
 * 入口要求的种类，D3D12_SHADER_ENTRY_ANY 表示没有入口、按程序头的种类接受：
 * scope 决定接受哪几种（见 shader_scope_accepts）与签名取哪一组。 */
static const char *
shader_read_code(const D3D12DDIARG_CREATE_SHADER_0026 *args,
                 struct d3d12_shader_code_info *info,
                 struct d3d12_dxil_program *prog, unsigned entry_kind,
                 enum shader_entry_scope scope,
                 unsigned *input_count, unsigned *output_count,
                 const D3D12DDIARG_SIGNATURE_ENTRY_0012 **input_entries,
                 const D3D12DDIARG_SIGNATURE_ENTRY_0012 **output_entries,
                 unsigned *patch_count,
                 const D3D12DDIARG_SIGNATURE_ENTRY_0012 **patch_entries,
                 size_t *avail, const char **key)
{
   const D3D12DDIARG_STAGE_IO_SIGNATURES *sig;
   const char *reason;
   unsigned header_kind;
   unsigned expected;

   memset(info, 0, sizeof(*info));
   *avail = 0;
   *key = "shader code: arguments";
   *input_count = 0;
   *output_count = 0;
   *input_entries = NULL;
   *output_entries = NULL;
   *patch_count = 0;
   *patch_entries = NULL;
   if (args == NULL)
      return "pArgs is NULL";
   if (args->pShaderCode == NULL) {
      if (scope == D3D12_SHADER_SCOPE_STREAM_OUT) {
         memset(prog, 0, sizeof(*prog));
         prog->kind = D3D12_SHADER_KIND_NO_PROGRAM;
         goto standard_signatures;
      }
      *key = "shader code: null pointer";
      return "pShaderCode is NULL";
   }
   *avail = d3d12_trace_readable_bytes(args->pShaderCode,
                                       D3D12_TRACE_CONTAINER_MAX);
   d3d12_shader_code_read_info(args->pShaderCode, *avail, info);
   header_kind = shader_program_kind(args->pShaderCode, *avail);
   expected = entry_kind == D3D12_SHADER_ENTRY_ANY
                 ? (header_kind == D3D12_SHADER_ENTRY_ANY ? 0 : header_kind)
                 : entry_kind;
   reason = d3d12_dxil_program_read(args->pShaderCode, *avail, expected,
                                    args->ShaderCodeHash.Hash, prog);
   if (reason == NULL && entry_kind == D3D12_SHADER_ENTRY_ANY &&
       !shader_scope_accepts(scope, prog->kind)) {
      *key = "shader code: program type";
      if (scope == D3D12_SHADER_SCOPE_TESS) {
         return d3d12_dxil_program_fail(
            prog,
            "shader code: shader kind=%u is not hull (3) or domain (4), "
            "program_version=0x%08x",
            prog->kind, prog->program_version);
      }
      if (scope == D3D12_SHADER_SCOPE_STREAM_OUT) {
         return d3d12_dxil_program_fail(
            prog,
            "shader code: shader kind=%u is not vertex (1), geometry (2) or "
            "domain (4), program_version=0x%08x",
            prog->kind, prog->program_version);
      }
      if (scope == D3D12_SHADER_SCOPE_MESH) {
         return d3d12_dxil_program_fail(
            prog,
            "shader code: shader kind=%u is not mesh (13), "
            "program_version=0x%08x",
            prog->kind, prog->program_version);
      }
      return d3d12_dxil_program_fail(
         prog,
         "shader code: shader kind=%u is not pixel (0), vertex (1), "
         "geometry (2), compute (5) or amplification (14), "
         "program_version=0x%08x",
         prog->kind, prog->program_version);
   }
   if (reason != NULL) {
      if (info->kind == D3D12_SHADER_CODE_UNKNOWN) {
         *key = "shader code: token stream";
      } else if (info->kind == D3D12_SHADER_CODE_DXBC) {
         *key = info->problem != NULL ? "shader code: container header"
                                      : "shader code: container";
      } else {
         *key = "shader code: program header";
         if (info->problem == NULL) {
            if (prog->kind != expected)
               *key = "shader code: program type";
            else if ((prog->program_version & 0xffffu) !=
                     D3D12_DXIL_SHADER_MODEL_6_0)
               *key = "shader code: shader model";
            else
               *key = "shader code: bitcode magic";
         }
      }
      return reason;
   }

   /* 程序头接受之后才读联合体：种类与入口不符的已在上面拒绝，外壳与域用
    * Tessellation（三组），其余阶段用 Standard（两组）；带流输出的入口按程序头
    * 的种类取，域程序的三组与 pfnCreateDomainShader 相同。 */
   if (scope == D3D12_SHADER_SCOPE_TESS ||
       (scope == D3D12_SHADER_SCOPE_STREAM_OUT &&
        shader_kind_uses_tess_signatures(prog->kind))) {
      const D3D12DDIARG_TESSELLATION_IO_SIGNATURES *tess =
         args->IOSignatures.Tessellation;

      if (tess != NULL) {
         reason = shader_tess_signature_entries(
            prog, tess->pInputSignature, tess->NumInputSignatureEntries,
            "input", "pInputSignature", input_entries);
         if (reason == NULL) {
            reason = shader_tess_signature_entries(
               prog, tess->pOutputSignature, tess->NumOutputSignatureEntries,
               "output", "pOutputSignature", output_entries);
         }
         if (reason == NULL) {
            reason = shader_tess_signature_entries(
               prog, tess->pPatchConstantSignature,
               tess->NumPatchConstantSignatureEntries, "patch constant",
               "pPatchConstantSignature", patch_entries);
         }
         if (reason != NULL) {
            *key = "shader code: signatures";
            return reason;
         }
         *input_count = tess->NumInputSignatureEntries;
         *output_count = tess->NumOutputSignatureEntries;
         *patch_count = tess->NumPatchConstantSignatureEntries;
      }
      *key = NULL;
      return NULL;
   }
   /* 网格段取 Mesh 两组：顶点输出交回输出组，图元输出交回第三组
    * （patch_count 与 patch_entries，由 shader_create 记作图元组）。 */
   if (scope == D3D12_SHADER_SCOPE_MESH) {
      const D3D12DDIARG_MESH_IO_SIGNATURES *mesh = args->IOSignatures.Mesh;

      if (mesh != NULL) {
         reason = shader_mesh_signatures(prog, mesh, output_entries,
                                         patch_entries);
         if (reason != NULL) {
            *key = "shader code: signatures";
            return reason;
         }
         *output_count = mesh->NumVertexOutputSignatureEntries;
         *patch_count = mesh->NumPrimitiveOutputSignatureEntries;
      }
      *key = NULL;
      return NULL;
   }
standard_signatures:
   sig = args->IOSignatures.Standard;
   if (sig != NULL) {
      reason = shader_signature_entries(prog, sig->pInputSignature,
                                        sig->NumInputSignatureEntries,
                                        "input", "pInputSignature",
                                        input_entries);
      if (reason == NULL) {
         reason = shader_signature_entries(prog, sig->pOutputSignature,
                                           sig->NumOutputSignatureEntries,
                                           "output", "pOutputSignature",
                                           output_entries);
      }
      if (reason != NULL) {
         *key = "shader code: signatures";
         return reason;
      }
      *input_count = sig->NumInputSignatureEntries;
      *output_count = sig->NumOutputSignatureEntries;
   }
   *key = NULL;
   return NULL;
}

/* 把错误交给运行时。核心层回调不在时只写一行，不影响本模块的做法：建着色器
 * 没有返回值，日志是唯一的记录。 */
static void
shader_report_error(struct d3d12_device *dev, const char *member, HRESULT hr)
{
   if (dev->um_callbacks.pfnSetErrorCb != NULL) {
      dev->um_callbacks.pfnSetErrorCb(dev->hRTDevice, hr);
      return;
   }
   D3D12_LOG_ONCE("no set error callback",
                  "%s: device %p has no pfnSetErrorCb, the error 0x%08x is only "
                  "written to the log",
                  member, (void *)dev, (unsigned)hr);
}

SIZE_T APIENTRY
d3d12_shader_calc_private_size(D3D12DDI_HDEVICE hDevice,
                               const D3D12DDIARG_CREATE_SHADER_0026 *pArgs)
{
   struct d3d12_shader_code_info info;
   struct d3d12_dxil_program prog;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *input_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *output_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch_entries;
   unsigned input_count;
   unsigned output_count;
   unsigned patch_count;
   const char *reason;
   const char *key;
   size_t avail;
   SIZE_T size;
   char result[32];

   /* 设备句柄只作标识：私有内存的大小只取决于代码与签名。 */
   (void)hDevice;
   reason = shader_read_code(pArgs, &info, &prog, D3D12_SHADER_ENTRY_ANY,
                             D3D12_SHADER_SCOPE_STANDARD, &input_count,
                             &output_count, &input_entries, &output_entries,
                             &patch_count, &patch_entries, &avail, &key);
   size = reason != NULL
             ? 0
             : d3d12_shader_private_size_with_signatures(
                  shader_copy_size(&prog, info.size), input_count,
                  output_count, patch_count);
   if (reason != NULL) {
      /* 返回值装不下错误码：拒绝时返回 0，运行时不分配私有内存；随后对应的创建
       * 入口用同一份判断拒绝并调 pfnSetErrorCb。 */
      d3d12_log_once("pfnCalcPrivateShaderSize", "size reply",
                     "pfnCalcPrivateShaderSize: pArgs is %s, the code is "
                     "rejected (%s), readable=%llu, return 0 as the private "
                     "size; the create entry for the same stage rejects the "
                     "same call and reports E_INVALIDARG (0x80070057) or "
                     "E_NOTIMPL (0x80004001)",
                     pArgs == NULL ? "NULL" : "valid", reason,
                     (unsigned long long)avail);
   }
   snprintf(result, sizeof(result), "return %llu", (unsigned long long)size);
   d3d12_trace_shader_call("pfnCalcPrivateShaderSize", hDevice.pDrvPrivate,
                           pArgs, avail, NULL, result);
   return size;
}

SIZE_T APIENTRY
d3d12_shader_calc_private_tessellation_size(
   D3D12DDI_HDEVICE hDevice, const D3D12DDIARG_CREATE_SHADER_0026 *pArgs)
{
   struct d3d12_shader_code_info info;
   struct d3d12_dxil_program prog;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *input_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *output_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch_entries;
   unsigned input_count;
   unsigned output_count;
   unsigned patch_count;
   const char *reason;
   const char *key;
   size_t avail;
   SIZE_T size;
   char result[32];

   (void)hDevice;
   reason = shader_read_code(pArgs, &info, &prog, D3D12_SHADER_ENTRY_ANY,
                             D3D12_SHADER_SCOPE_TESS, &input_count,
                             &output_count, &input_entries, &output_entries,
                             &patch_count, &patch_entries, &avail, &key);
   size = reason != NULL
             ? 0
             : d3d12_shader_private_size_with_signatures(
                  shader_copy_size(&prog, info.size), input_count,
                  output_count, patch_count);
   if (reason != NULL) {
      d3d12_log_once("pfnCalcPrivateTessellationShaderSize", "size reply",
                     "pfnCalcPrivateTessellationShaderSize: pArgs is %s, the "
                     "code is rejected (%s), readable=%llu, return 0 as the "
                     "private size; the hull and domain create entries for "
                     "the same stage reject the same call and report "
                     "E_INVALIDARG (0x80070057)",
                     pArgs == NULL ? "NULL" : "valid", reason,
                     (unsigned long long)avail);
   }
   snprintf(result, sizeof(result), "return %llu", (unsigned long long)size);
   d3d12_trace_shader_call("pfnCalcPrivateTessellationShaderSize",
                           hDevice.pDrvPrivate, pArgs, avail, NULL, result);
   return size;
}

SIZE_T APIENTRY
d3d12_shader_calc_private_mesh_size(D3D12DDI_HDEVICE hDevice,
                                    const D3D12DDIARG_CREATE_SHADER_0026 *pArgs)
{
   struct d3d12_shader_code_info info;
   struct d3d12_dxil_program prog;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *input_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *output_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *primitive_entries;
   unsigned input_count;
   unsigned output_count;
   unsigned primitive_count;
   const char *reason;
   const char *key;
   size_t avail;
   SIZE_T size;
   char result[32];

   (void)hDevice;
   reason = shader_read_code(pArgs, &info, &prog, D3D12_SHADER_ENTRY_ANY,
                             D3D12_SHADER_SCOPE_MESH, &input_count,
                             &output_count, &input_entries, &output_entries,
                             &primitive_count, &primitive_entries, &avail,
                             &key);
   size = reason != NULL
             ? 0
             : d3d12_shader_private_size_with_signatures(
                  shader_copy_size(&prog, info.size), input_count,
                  output_count, primitive_count);
   if (reason != NULL) {
      d3d12_log_once("pfnCalcPrivateMeshShaderSize", "size reply",
                     "pfnCalcPrivateMeshShaderSize: pArgs is %s, the code is "
                     "rejected (%s), readable=%llu, return 0 as the private "
                     "size; pfnCreateMeshShader rejects the same call and "
                     "reports E_INVALIDARG (0x80070057)",
                     pArgs == NULL ? "NULL" : "valid", reason,
                     (unsigned long long)avail);
   }
   snprintf(result, sizeof(result), "return %llu", (unsigned long long)size);
   d3d12_trace_shader_call("pfnCalcPrivateMeshShaderSize", hDevice.pDrvPrivate,
                           pArgs, avail, NULL, result);
   return size;
}

/* 流输出声明与步长只复制，不校验：声明是否合法、能力是否足够留给建管线状态
 * （建对象失败会使运行时移除设备，因此合法的声明一律要建成）。指针为空而条数
 * 非 0 时写一行原因并按 0 条记，步长同样只复制非空的指针。*/
static void
shader_stream_output_copy(
   const char *member,
   const D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *args,
   const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY **entries,
   unsigned *count,
   unsigned stride[D3D12_SHADER_SO_STRIDE_COUNT])
{
   unsigned i;

   *entries = NULL;
   *count = 0;
   for (i = 0; i < D3D12_SHADER_SO_STRIDE_COUNT; i++)
      stride[i] = 0;
   if (args->NumStrides > 0) {
      if (args->BufferStridesInBytes == NULL) {
         d3d12_log_once(member, "stream output strides",
                        "%s: NumStrides=%u but BufferStridesInBytes is NULL "
                        "(pArgs=%p), the object records zero strides; the "
                        "pipeline state creation rejects the declaration later",
                        member, args->NumStrides, (const void *)args);
      } else {
         for (i = 0; i < args->NumStrides && i < D3D12_SHADER_SO_STRIDE_COUNT;
              i++)
            stride[i] = args->BufferStridesInBytes[i];
      }
   }
   if (args->NumEntries == 0)
      return;
   if (args->pOutputStreamDecl == NULL) {
      d3d12_log_once(member, "stream output declarations",
                     "%s: NumEntries=%u but pOutputStreamDecl is NULL "
                     "(pArgs=%p), the object records zero declarations; the "
                     "pipeline state creation rejects the declaration later",
                     member, args->NumEntries, (const void *)args);
      return;
   }
   *entries = args->pOutputStreamDecl;
   *count = args->NumEntries;
}

SIZE_T APIENTRY
d3d12_shader_calc_private_stream_output_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *pArgs)
{
   struct d3d12_shader_code_info info;
   struct d3d12_dxil_program prog;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *input_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *output_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch_entries;
   const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *so_entries;
   unsigned input_count;
   unsigned output_count;
   unsigned patch_count;
   unsigned so_count;
   unsigned so_stride[D3D12_SHADER_SO_STRIDE_COUNT];
   const char *reason;
   const char *key;
   size_t avail;
   SIZE_T size;
   char result[32];

   /* 设备句柄只作标识：私有内存的大小只取决于代码、签名与声明条数。 */
   (void)hDevice;
   reason = shader_read_code(
      pArgs != NULL ? &pArgs->CreateShader : NULL, &info, &prog,
      D3D12_SHADER_ENTRY_ANY, D3D12_SHADER_SCOPE_STREAM_OUT, &input_count,
      &output_count, &input_entries, &output_entries, &patch_count,
      &patch_entries, &avail, &key);
   if (pArgs != NULL) {
      shader_stream_output_copy("pfnCalcPrivateGeometryShaderWithStreamOutput",
                                pArgs, &so_entries, &so_count, so_stride);
   } else {
      so_entries = NULL;
      so_count = 0;
   }
   size = reason != NULL
             ? 0
             : d3d12_shader_private_size_with_stream_output(
                  shader_copy_size(&prog, info.size), input_count,
                  output_count, patch_count, so_count);
   if (reason != NULL) {
      /* 与 pfnCalcPrivateShaderSize 同一做法：拒绝时返回 0，运行时不分配私有
       * 内存；建入口用同一份判断拒绝并经 pfnSetErrorCb 报 E_INVALIDARG。 */
      d3d12_log_once(
         "pfnCalcPrivateGeometryShaderWithStreamOutput", "size reply",
         "pfnCalcPrivateGeometryShaderWithStreamOutput: pArgs is %s, the code "
         "is rejected (%s), readable=%llu, return 0 as the private size; the "
         "create entry rejects the same call and reports E_INVALIDARG "
         "(0x80070057)",
         pArgs == NULL ? "NULL" : "valid", reason, (unsigned long long)avail);
   }
   snprintf(result, sizeof(result), "return %llu", (unsigned long long)size);
   d3d12_trace_shader_call(
      "pfnCalcPrivateGeometryShaderWithStreamOutput", hDevice.pDrvPrivate,
      pArgs != NULL ? &pArgs->CreateShader : NULL, avail, NULL, result);
   return size;
}

/* 九个创建入口共用。entry_kind 是入口的种类，scope 决定接收的种类与签名的取法
 * （见 shader_read_code），member 是日志里的成员名。so_args 非空表示带流输出的
 * 入口，额外复制声明与步长；其余入口传 NULL。 */
static void
shader_create(D3D12DDI_HDEVICE hDevice,
              const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
              D3D12DDI_HSHADER hShader, unsigned entry_kind,
              enum shader_entry_scope scope, const char *member,
              const D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026
                 *so_args)
{
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_shader_code_info info;
   struct d3d12_dxil_program prog;
   struct d3d12_shader *shader = hShader.pDrvPrivate;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *input_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *output_entries;
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch_entries;
   const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *so_entries;
   unsigned input_count;
   unsigned output_count;
   unsigned patch_count;
   unsigned so_count;
   unsigned so_stride[D3D12_SHADER_SO_STRIDE_COUNT];
   unsigned code_size;
   unsigned char *signature_base;
   const char *reason;
   const char *key;
   bool tess_signatures;
   size_t avail;
   SIZE_T size;
   char program[16];
   char hash[33];
   char so_text[96];
   char rasterized[12];
   unsigned i;

   reason = shader_read_code(pArgs, &info, &prog, entry_kind, scope,
                             &input_count, &output_count, &input_entries,
                             &output_entries, &patch_count, &patch_entries,
                             &avail, &key);
   d3d12_trace_shader_call(member, dev, pArgs, avail, &hShader, NULL);

   if (dev == NULL) {
      d3d12_log_once(member, "null device",
                     "%s: invalid argument: hDevice is NULL, hShader=%p, the "
                     "call is ignored and no error is reported to the runtime",
                     member, (void *)shader);
      return;
   }
   if (shader == NULL) {
      d3d12_log_once(member, "null private memory",
                     "%s: invalid argument: hShader.pDrvPrivate is NULL, "
                     "E_INVALIDARG (0x80070057) reported to the runtime",
                     member);
      shader_report_error(dev, member, E_INVALIDARG);
      return;
   }
   if (reason != NULL) {
      d3d12_log_once(member, key,
                     "%s: shader %p rejected: %s, hRootSignature=%p, "
                     "pShaderCode=%p, Flags=0x%x, readable=%llu, E_INVALIDARG "
                     "(0x80070057) reported to the runtime",
                     member, (void *)shader, reason,
                     pArgs != NULL ? pArgs->hRootSignature.pDrvPrivate : NULL,
                     pArgs != NULL ? (const void *)pArgs->pShaderCode : NULL,
                     pArgs != NULL ? (unsigned)pArgs->Flags : 0u,
                     (unsigned long long)avail);
      shader_report_error(dev, member, E_INVALIDARG);
      return;
   }
   if (pArgs->LibraryReference.hLibrary.pDrvPrivate != NULL) {
      /* 管线库只存管线状态，不存单独的着色器对象。运行时在载入
       * 路径上[推断]也会给建着色器参数填 LibraryReference；这里不再拒绝，
       * 写一行原因（库句柄、下标与入口所在的阶段）后仍然从自己的字节码建对象，
       * 引用被忽略。 */
      d3d12_log_once(member, "pipeline library",
                     "%s: shader %p: LibraryReference.hLibrary=%p "
                     "PipelineIndex=%u, but the pipeline library stores pipeline "
                     "states only and has no shader entry; the shader is created "
                     "from its own bytecode and the reference is ignored",
                     member, (void *)shader,
                     pArgs->LibraryReference.hLibrary.pDrvPrivate,
                     (unsigned)pArgs->LibraryReference.PipelineIndex);
   }
   if (pArgs->Flags != 0) {
      d3d12_log_once(member, "shader flags",
                     "%s: shader %p Flags=0x%x (known flags are 0x1 shader "
                     "tracing and 0x2 disable optimization), the flags are "
                     "recorded and ignored",
                     member, (void *)shader, (unsigned)pArgs->Flags);
   }

   /* 头部、代码副本与三组签名条目一次清零，各自的起点按 8 字节对齐。运行时给
    * 的缓冲到此不再使用。带流输出的入口另复制声明与步长，段头记下条数、
    * NumStrides 原值与 RasterizedStream。 */
   if (so_args != NULL) {
      shader_stream_output_copy(member, so_args, &so_entries, &so_count,
                                so_stride);
   } else {
      so_entries = NULL;
      so_count = 0;
   }
   tess_signatures =
      scope == D3D12_SHADER_SCOPE_TESS ||
      (scope == D3D12_SHADER_SCOPE_STREAM_OUT &&
       shader_kind_uses_tess_signatures(prog.kind));
   code_size = shader_copy_size(&prog, info.size);
   size = so_args != NULL
             ? d3d12_shader_private_size_with_stream_output(
                  code_size, input_count, output_count, patch_count, so_count)
             : d3d12_shader_private_size_with_signatures(
                  code_size, input_count, output_count, patch_count);
   memset(shader, 0, size);
   shader->magic = D3D12_SHADER_MAGIC;
   shader->kind = prog.kind;
   shader->program_version = prog.program_version;
   shader->bytecode = prog.bytecode;
   shader->code_size = code_size;
   shader->input_count = input_count;
   shader->output_count = output_count;
   /* 网格范围交回的第三组是图元输出签名，记作 primitive_count；其余范围是
    * 补丁常量组。两者在私有内存里占同一个位置。 */
   if (scope == D3D12_SHADER_SCOPE_MESH)
      shader->primitive_count = patch_count;
   else
      shader->patch_count = patch_count;
   shader->flags = pArgs->Flags;
   shader->root_signature = pArgs->hRootSignature;
   shader->hash = pArgs->ShaderCodeHash;
   shader->device = dev;
   if (code_size > 0)
      memcpy((unsigned char *)shader + D3D12_SHADER_HEADER_SIZE,
             shader_copy_source(&prog, pArgs->pShaderCode), code_size);
   signature_base = shader_signature_base(shader);
   if (input_count > 0)
      memcpy(signature_base, input_entries,
             (size_t)input_count * sizeof(*input_entries));
   if (output_count > 0)
      memcpy(signature_base +
                (size_t)input_count * sizeof(*input_entries),
             output_entries,
             (size_t)output_count * sizeof(*output_entries));
   if (patch_count > 0)
      memcpy(signature_base +
                ((size_t)input_count + (size_t)output_count) *
                   sizeof(*patch_entries),
             patch_entries,
             (size_t)patch_count * sizeof(*patch_entries));
   if (so_args != NULL) {
      struct d3d12_shader_so_header *so =
         (struct d3d12_shader_so_header *)shader_so_base(shader);

      so->magic = D3D12_SHADER_SO_MAGIC;
      so->entry_count = so_count;
      so->stride_count = so_args->NumStrides;
      so->rasterized_stream = so_args->RasterizedStream;
      for (i = 0; i < D3D12_SHADER_SO_STRIDE_COUNT; i++)
         so->stride[i] = so_stride[i];
      if (so_count > 0)
         memcpy(so + 1, so_entries,
                (size_t)so_count * sizeof(*so_entries));
      shader->so_present = 1;
   }
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_SHADER, 1);

   /* 带流输出的对象在建成行行尾多写条数、四个步长与光栅化流号；没有流输出时
    * so_text 为空串，行。 */
   so_text[0] = '\0';
   if (so_args != NULL) {
      if (so_args->RasterizedStream ==
          D3D12_SHADER_SO_NO_RASTERIZED_STREAM)
         snprintf(rasterized, sizeof(rasterized), "none");
      else
         snprintf(rasterized, sizeof(rasterized), "%u",
                  so_args->RasterizedStream);
      snprintf(so_text, sizeof(so_text),
               ", so entries=%u strides=%u,%u,%u,%u rasterized=%s", so_count,
               so_stride[0], so_stride[1], so_stride[2], so_stride[3],
               rasterized);
   }
   if (shader->kind == D3D12_SHADER_KIND_NO_PROGRAM) {
      d3d12_log("%s: shader %p created: no program%s",
                member, (void *)shader, so_text);
      return;
   }
   d3d12_trace_program_text(prog.program_version, program, sizeof(program));
   for (i = 0; i < D3D12_DXIL_SHADER_HASH_BYTES; i++)
      snprintf(hash + 2 * i, 3, "%02x", (unsigned)shader->hash.Hash[i]);
   if (shader->bytecode == D3D12_DXBC_BYTECODE_DXBC) {
      /* DXBC 的建成行带字节码种类与版本令牌；计算、外壳与域入口的差别只在
       * 签名条目数。 */
      if (entry_kind == D3D12_DXIL_SHADER_COMPUTE) {
         d3d12_log("%s: shader %p created: %s (0x%08x), bytecode=DXBC, "
                   "%u bytes, hash %s%s",
                   member, (void *)shader, program, shader->program_version,
                   shader->code_size, hash, so_text);
      } else if (tess_signatures) {
         d3d12_log("%s: shader %p created: %s (0x%08x), bytecode=DXBC, "
                   "%u bytes, in=%u out=%u patch=%u, hash %s%s",
                   member, (void *)shader, program, shader->program_version,
                   shader->code_size, shader->input_count,
                   shader->output_count, shader->patch_count, hash, so_text);
      } else {
         d3d12_log("%s: shader %p created: %s (0x%08x), bytecode=DXBC, "
                   "%u bytes, in=%u out=%u, hash %s%s",
                   member, (void *)shader, program, shader->program_version,
                   shader->code_size, shader->input_count,
                   shader->output_count, hash, so_text);
      }
   } else if (entry_kind == D3D12_DXIL_SHADER_COMPUTE) {
      d3d12_log("%s: shader %p created: %s, %u bytes, hash %s%s", member,
                (void *)shader, program, shader->code_size, hash, so_text);
   } else if (scope == D3D12_SHADER_SCOPE_MESH) {
      d3d12_log("%s: shader %p created: %s (0x%08x), %u bytes, vertex out=%u "
                "primitive out=%u, hash %s",
                member, (void *)shader, program, shader->program_version,
                shader->code_size, shader->output_count,
                shader->primitive_count, hash);
   } else if (tess_signatures) {
      d3d12_log("%s: shader %p created: %s (0x%08x), %u bytes, in=%u out=%u "
                "patch=%u, hash %s%s",
                member, (void *)shader, program, shader->program_version,
                shader->code_size, shader->input_count, shader->output_count,
                shader->patch_count, hash, so_text);
   } else {
      d3d12_log("%s: shader %p created: %s (0x%08x), %u bytes, in=%u out=%u, "
                "hash %s%s",
                member, (void *)shader, program, shader->program_version,
                shader->code_size, shader->input_count, shader->output_count,
                hash, so_text);
   }
}

VOID APIENTRY
d3d12_shader_create_stream_output(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_GEOMETRY_SHADER_WITH_STREAM_OUTPUT_0026 *pArgs,
   D3D12DDI_HSHADER hShader)
{
   shader_create(hDevice, pArgs != NULL ? &pArgs->CreateShader : NULL, hShader,
                 D3D12_SHADER_ENTRY_ANY, D3D12_SHADER_SCOPE_STREAM_OUT,
                 "pfnCreateGeometryShaderWithStreamOutput", pArgs);
}

VOID APIENTRY
d3d12_shader_create_vertex(D3D12DDI_HDEVICE hDevice,
                           const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                           D3D12DDI_HSHADER hShader)
{
   shader_create(hDevice, pArgs, hShader, D3D12_DXIL_SHADER_VERTEX,
                 D3D12_SHADER_SCOPE_STANDARD, "pfnCreateVertexShader", NULL);
}

VOID APIENTRY
d3d12_shader_create_pixel(D3D12DDI_HDEVICE hDevice,
                          const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                          D3D12DDI_HSHADER hShader)
{
   shader_create(hDevice, pArgs, hShader, D3D12_DXIL_SHADER_PIXEL,
                 D3D12_SHADER_SCOPE_STANDARD, "pfnCreatePixelShader", NULL);
}

VOID APIENTRY
d3d12_shader_create_geometry(D3D12DDI_HDEVICE hDevice,
                             const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                             D3D12DDI_HSHADER hShader)
{
   shader_create(hDevice, pArgs, hShader, D3D12_DXIL_SHADER_GEOMETRY,
                 D3D12_SHADER_SCOPE_STANDARD, "pfnCreateGeometryShader", NULL);
}

VOID APIENTRY
d3d12_shader_create_hull(D3D12DDI_HDEVICE hDevice,
                         const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                         D3D12DDI_HSHADER hShader)
{
   shader_create(hDevice, pArgs, hShader, D3D12_DXIL_SHADER_HULL,
                 D3D12_SHADER_SCOPE_TESS, "pfnCreateHullShader", NULL);
}

VOID APIENTRY
d3d12_shader_create_domain(D3D12DDI_HDEVICE hDevice,
                           const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                           D3D12DDI_HSHADER hShader)
{
   shader_create(hDevice, pArgs, hShader, D3D12_DXIL_SHADER_DOMAIN,
                 D3D12_SHADER_SCOPE_TESS, "pfnCreateDomainShader", NULL);
}

VOID APIENTRY
d3d12_shader_create_compute(D3D12DDI_HDEVICE hDevice,
                            const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                            D3D12DDI_HSHADER hShader)
{
   shader_create(hDevice, pArgs, hShader, D3D12_DXIL_SHADER_COMPUTE,
                 D3D12_SHADER_SCOPE_STANDARD, "pfnCreateComputeShader", NULL);
}

VOID APIENTRY
d3d12_shader_create_amplification(D3D12DDI_HDEVICE hDevice,
                                  const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                                  D3D12DDI_HSHADER hShader)
{
   shader_create(hDevice, pArgs, hShader, D3D12_DXIL_SHADER_AMPLIFICATION,
                 D3D12_SHADER_SCOPE_STANDARD, "pfnCreateAmplificationShader",
                 NULL);
}

VOID APIENTRY
d3d12_shader_create_mesh(D3D12DDI_HDEVICE hDevice,
                         const D3D12DDIARG_CREATE_SHADER_0026 *pArgs,
                         D3D12DDI_HSHADER hShader)
{
   shader_create(hDevice, pArgs, hShader, D3D12_DXIL_SHADER_MESH,
                 D3D12_SHADER_SCOPE_MESH, "pfnCreateMeshShader", NULL);
}

VOID APIENTRY
d3d12_shader_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HSHADER hShader)
{
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_shader *shader = hShader.pDrvPrivate;

   d3d12_trace_destroy_call("pfnDestroyShader", dev, "hShader", shader);
   if (shader == NULL) {
      d3d12_log_once("pfnDestroyShader", "null handle",
                     "pfnDestroyShader: invalid argument: hShader is NULL, "
                     "nothing is released");
      return;
   }
   if (shader->magic != D3D12_SHADER_MAGIC) {
      d3d12_log_once("pfnDestroyShader", "not created",
                     "pfnDestroyShader: shader %p has no created marker "
                     "(magic=0x%08x), the creation did not succeed and nothing "
                     "is released",
                     (void *)shader, shader->magic);
      return;
   }
   d3d12_device_live_remove(shader->device, D3D12_DEVICE_LIVE_SHADER, 1);
   shader->magic = 0;
}

bool
d3d12_shader_get_info(const struct d3d12_shader *shader,
                      struct d3d12_shader_info *out)
{
   const unsigned char *signature_base;

   if (shader == NULL || out == NULL || shader->magic != D3D12_SHADER_MAGIC)
      return false;
   signature_base = (const unsigned char *)shader + D3D12_SHADER_HEADER_SIZE +
                    shader_aligned_code_size(shader->code_size);
   out->root_signature = shader->root_signature;
   out->flags = shader->flags;
   out->hash = shader->hash;
   out->kind = shader->kind;
   out->program_version = shader->program_version;
   out->bytecode = shader->bytecode;
   out->code_size = shader->code_size;
   out->code = shader->code_size > 0
                  ? (const unsigned char *)shader + D3D12_SHADER_HEADER_SIZE
                  : NULL;
   out->input_count = shader->input_count;
   out->input_signature =
      shader->input_count > 0
         ? (const D3D12DDIARG_SIGNATURE_ENTRY_0012 *)signature_base
         : NULL;
   out->output_count = shader->output_count;
   out->output_signature =
      shader->output_count > 0
         ? (const D3D12DDIARG_SIGNATURE_ENTRY_0012 *)(
              signature_base +
              (size_t)shader->input_count *
                 sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012))
         : NULL;
   out->patch_count = shader->patch_count;
   out->patch_signature =
      shader->patch_count > 0
         ? (const D3D12DDIARG_SIGNATURE_ENTRY_0012 *)(
              signature_base +
              ((size_t)shader->input_count + (size_t)shader->output_count) *
                 sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012))
         : NULL;
   /* 图元组与补丁常量组占同一个位置，一个对象只有其中一组。 */
   out->primitive_count = shader->primitive_count;
   out->primitive_signature =
      shader->primitive_count > 0
         ? (const D3D12DDIARG_SIGNATURE_ENTRY_0012 *)(
              signature_base +
              ((size_t)shader->input_count + (size_t)shader->output_count) *
                 sizeof(D3D12DDIARG_SIGNATURE_ENTRY_0012))
         : NULL;
   return true;
}

bool
d3d12_shader_get_stream_output(const struct d3d12_shader *shader,
                               struct d3d12_shader_stream_output *out)
{
   const struct d3d12_shader_so_header *so;
   unsigned i;

   if (shader == NULL || out == NULL || shader->magic != D3D12_SHADER_MAGIC)
      return false;
   if (!shader->so_present)
      return false;
   /* 段头在三组签名条目之后，与建对象时的布局相同。 */
   so = (const struct d3d12_shader_so_header *)((const unsigned char *)shader +
                                               shader_so_offset(shader));
   /* 段头的标记不对时不当作流输出对象：对象没有建成时头部也没有这一位。 */
   if (so->magic != D3D12_SHADER_SO_MAGIC)
      return false;
   out->entry_count = so->entry_count;
   out->entries =
      so->entry_count > 0
         ? (const D3D12DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *)(so + 1)
         : NULL;
   out->stride_count = so->stride_count;
   for (i = 0; i < D3D12_SHADER_SO_STRIDE_COUNT; i++)
      out->stride[i] = so->stride[i];
   out->rasterized_stream = so->rasterized_stream;
   return true;
}

void
d3d12_shader_cache_key_input(const struct d3d12_shader_info *shader,
                             struct d3d12_cache_key_input *in)
{
   if (shader == NULL || in == NULL)
      return;

   /* 键的两项取自着色器对象里的副本，不读运行时的原缓冲：哈希是运行时在建着色器
    * 时交来的原值（不从代码计算），长度是对象里代码副本的字节数（DXIL 是整段
    * 代码，DXBC 是令牌流）。其余四项由调用方填（根签名布局的哈希、图形阶段的
    * 变体键与编译器标识），见 d3d12_cache_rules.h 的键说明。 */
   memcpy(in->shader_code_hash, shader->hash.Hash, D3D12_CACHE_HASH_BYTES);
   in->bytecode_size = (uint64_t)shader->code_size;
}
