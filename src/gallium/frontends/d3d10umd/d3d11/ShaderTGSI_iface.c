/* SPDX-License-Identifier: MIT */

/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT.
 * IN NO EVENT SHALL THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE
 * LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF
 * CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * ShaderTGSI_iface.c -- 接口与动态链接（SM 5.0）的翻译。
 *
 * D3D 的接口由三条声明与一条调用组成：
 *   dcl_function_body fb#     声明一个函数体，体本身在程序的末尾以
 *                             label fb# 开始、以 ret 结束（与 SM4 的子程序
 *                             同一形状，前端已经把它翻成 BGNSUB/ENDSUB/RET）；
 *   dcl_function_table ft#    一张函数表，按 fcall 的“表内下标”列出函数体；
 *   dcl_interface fp#[i][j]   一个接口：i 个类实例，j 种可选的函数表；
 *   fcall fp#[k][j]           调第 k 个类实例选中的函数表的第 j 项。
 *
 * 选中的函数表由运行时给：每个类实例一个“函数表下标”，与 this 指针数据一起
 * 由 *SetShaderWithIfaces 送进来（WDK 头 d3d10umddi.h）。这两样放在 D3D 应用
 * 看不到的隐藏常量缓冲槽 14 里（槽 0～13 是应用可用的 14 个，见 SDK 头 d3d11.h
 * 的 D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT；槽 15 归 rasterizer）。
 * 布局见 rk3588gpu-win/docs/d3d11/sm5/interfaces/design.md，译文如下：
 *
 *   vec4[i]          每字四个类实例选中的函数表下标（uint32），其余分量保留为 0
 *   vec4[N + i]      第 i 个类实例的 this 指针：
 *                      .x = uCBID（4 位，常量缓冲槽号）
 *                      .y = uCBOffset / 16（向量下标；DDI 给的是字节）
 *                      .z = uBaseTex（7 位）    .w = uBaseSamp（4 位）
 *
 * 字段次序按 fxc 编出的字节码定：类数据成员用 this.yxyy 取，随后
 * cb[r1.y + 0][r1.x + 0] 的 index[0] 是常量缓冲槽、index[1] 是向量下标，所以
 * this.x 是槽号（uCBID）、this.y 是向量偏移。DDI 的 D3D11DDIARG_POINTERDATA
 * 把偏移写成字节，公共 API 的 ConstantVectorOffset 写成向量下标；shader 里的
 * cb[槽][向量] 要的是后者，所以槽 14 里存 uCBOffset >> 4（见 design.md）。
 *
 * N = 各接口声明的数组长度之和，按声明顺序、接口内按数组下标递增编号。这个
 * 顺序与运行时给类实例的编号一致（fxc 的 this[i] 与 fcall 的数组下标都按它
 * 编）。TGSI 里槽 14 是 CONST 的维度 14，tgsi_to_nir 把它换算成 UBO 号 13，
 * 经 nir_lower_uniforms_to_ubo 之后 NIR 的 UBO 为 14。
 *
 * fcall 的分派：TGSI 没有间接 CAL，所以按选中的下标逐支比较，每支一条 CAL。
 * 每个 CAL 的标号是目标函数体的 BGNSUB 指令号，与 SM4 的 call 用同一张修补
 * 表（Shader_tgsi_add_call）。函数体之间的 BGNSUB/ENDSUB 由主翻译函数的
 * label 路径发，tgsi_to_nir 一端的子程序支持见 rk3588gpu-win/docs/d3d11/sm5/subroutines/。
 * 翻译收尾时核对函数表列出的每个函数体都有 label（Shader_tgsi_iface_end），
 * 缺 label 时回错写函数表号、调用点与函数体号，不断言。
 *
 * 本文件不移植 virtio-win-mesa：参考实现忽略类实例（vw/Shader.cpp:3392-3414），
 * 没有接口可分派。
 * 文档：D11-SM5-IFACE
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ShaderTGSI_priv.h"

#include "util/macros.h"

/* 上限。SDK 头 d3d11.h 给出四个上限：接口声明 253、类型（函数体）65535、
 * 调用点 4096、实例 65535，依次是 D3D11_SHADER_MAX_INTERFACES、
 * D3D11_SHADER_MAX_TYPES、D3D11_SHADER_MAX_INTERFACE_CALL_SITES 与
 * D3D11_SHADER_MAX_INSTANCES。本模块的取值与收窄理由写在
 * rk3588gpu-win/docs/d3d11/sm5/interfaces/design.md 的"容量"一节：
 *  - 类实例 2048 是槽 14 的容量（每实例两个 vec4，64 KiB 常量缓冲）；
 *  - 函数体 256、函数表 64、接口 32 远小于 SDK，但字节码总长只有 64 KiB；
 *    fxc 编出的个数远低于这些值；
 *  - 每个函数表的函数体列表与每个接口的函数表列表按声明的个数分配，没有
 *    另外的上限（解析层按指令长度读）；
 *  - 调用点按 fcall 计：一条 fcall 是一个调用点，与它的接口有几张函数表
 *    无关，上限取 SDK 的 D3D11_SHADER_MAX_INTERFACE_CALL_SITES（4096）。
 * 超出时写原因丢整条着色器，不截断。
 *
 * 状态只在翻译期间存在：Shader_tgsi_iface_begin 分配，各列表随声明分配，
 * Shader_tgsi_iface_release 在翻译结束时一起释放。不用线程局部的定长表：
 * 那样装入 UMD 的进程里每个线程都要占一份。 */
#define IFACE_MAX_BODIES 256
#define IFACE_MAX_TABLES 64
#define IFACE_MAX_INTERFACES 32
#define IFACE_MAX_CLASS_INSTANCES 2048
#define IFACE_MAX_CALL_SITES 4096

struct iface_table {
   unsigned id;
   unsigned count;
   unsigned *bodies;        /* count 项 */
};

struct iface_decl {
   unsigned id;
   unsigned array_length;
   unsigned base_instance;
   unsigned indexed;
   unsigned num_tables;
   unsigned *tables;        /* num_tables 项 */
};

/* 一个 fcall 调用点：收尾时按它的接口逐张函数表核对目标函数体有 label，
 * 回错要写清出处。 */
struct iface_call {
   unsigned call_site;      /* 第几条 fcall，从 0 起 */
   const struct iface_decl *decl;
   unsigned function_index;
};

struct iface_xlate {
   unsigned shader_type;
   unsigned num_bodies;
   unsigned body_ids[IFACE_MAX_BODIES];
   unsigned num_tables;
   struct iface_table tables[IFACE_MAX_TABLES];
   unsigned num_ifaces;
   struct iface_decl ifaces[IFACE_MAX_INTERFACES];
   unsigned total_instances;
   unsigned num_calls;
   unsigned max_calls;
   struct iface_call *calls;   /* 按需增长，至多 IFACE_MAX_CALL_SITES 项 */
   bool cb_declared;
};

/* 状态挂在 Shader_xlate.iface 上，翻译开始时分配、结束时由
 * Shader_tgsi_iface_release 释放。 */
bool
Shader_tgsi_iface_begin(struct Shader_xlate *sx, unsigned shader_type)
{
   struct iface_xlate *iface = CALLOC_STRUCT(iface_xlate);

   sx->iface = iface;
   if (!iface) {
      SHADER_FATAL_FMT("out of memory for the interface translation state "
                       "(%u bytes)", (unsigned)sizeof(struct iface_xlate));
      return false;
   }
   iface->shader_type = shader_type;
   return true;
}

void
Shader_tgsi_iface_release(struct Shader_xlate *sx)
{
   struct iface_xlate *iface = sx->iface;

   if (!iface)
      return;
   for (unsigned i = 0; i < iface->num_tables; i++)
      FREE(iface->tables[i].bodies);
   for (unsigned i = 0; i < iface->num_ifaces; i++)
      FREE(iface->ifaces[i].tables);
   FREE(iface->calls);
   FREE(iface);
   sx->iface = NULL;
}

/* 记一个 fcall 调用点。表满时翻倍，到 IFACE_MAX_CALL_SITES 回错。 */
static bool
iface_record_call(struct Shader_xlate *sx, const struct iface_decl *decl,
                  unsigned function_index)
{
   struct iface_xlate *iface = sx->iface;
   struct iface_call *call;

   if (iface->num_calls >= IFACE_MAX_CALL_SITES) {
      SHADER_FATAL_FMT("fcall %u on interface %u (%u function tables): more than "
                       "%u interface call sites; each fcall counts once",
                       iface->num_calls, decl->id, decl->num_tables,
                       (unsigned)IFACE_MAX_CALL_SITES);
      return false;
   }
   if (iface->num_calls == iface->max_calls) {
      unsigned new_max = iface->max_calls ? 2 * iface->max_calls : 64;
      struct iface_call *calls =
         REALLOC(iface->calls, iface->max_calls * sizeof *calls,
                 new_max * sizeof *calls);

      if (!calls) {
         SHADER_FATAL_FMT("out of memory for %u interface call sites", new_max);
         return false;
      }
      iface->calls = calls;
      iface->max_calls = new_max;
   }

   call = &iface->calls[iface->num_calls];
   call->call_site = iface->num_calls;
   call->decl = decl;
   call->function_index = function_index;
   iface->num_calls++;
   return true;
}

/* 函数体号是否已由 dcl_function_body 声明。 */
static bool
iface_body_declared(const struct Shader_xlate *sx, unsigned id)
{
   struct iface_xlate *iface = sx->iface;
   for (unsigned i = 0; i < iface->num_bodies; i++) {
      if (iface->body_ids[i] == id)
         return true;
   }
   return false;
}

/* 函数体号是否有 label（label 的 D3D 号就是函数体号）。 */
static bool
iface_body_has_label(const struct Shader_xlate *sx, unsigned id)
{
   for (unsigned i = 0; i < sx->num_labels; i++) {
      if (sx->labels[i].d3d_label == id)
         return true;
   }
   return false;
}

/* 隐藏常量缓冲按需声明一次。类实例个数在全部接口声明之后确定，第一次用到
 * 它（fcall 或 this）时已经能算出大小：选择下标占前 N 个 vec4 的前 N*4 字节，
 * 指针数据从第 N 个 vec4 开始，共 2N 个 vec4。 */
static void
iface_declare_cb(struct Shader_xlate *sx)
{
   struct iface_xlate *iface = sx->iface;
   if (iface->cb_declared)
      return;

   iface->cb_declared = true;
   if (iface->total_instances == 0) {
      SHADER_FATAL_FMT("interfaces are used without a class instance");
      return;
   }
   ureg_DECL_constant2D(sx->ureg, 0, 2 * iface->total_instances - 1,
                        D3D10UMD_IFACE_CB_SLOT);
}

static struct iface_table *
iface_find_table(const struct Shader_xlate *sx, unsigned id, bool *duplicate)
{
   struct iface_xlate *iface = sx->iface;
   struct iface_table *found = NULL;

   *duplicate = false;
   for (unsigned i = 0; i < iface->num_tables; i++) {
      if (iface->tables[i].id != id)
         continue;
      if (found)
         *duplicate = true;
      found = &iface->tables[i];
   }
   return found;
}

static struct iface_decl *
iface_find_decl(const struct Shader_xlate *sx, unsigned id, bool *duplicate)
{
   struct iface_xlate *iface = sx->iface;
   struct iface_decl *found = NULL;

   *duplicate = false;
   for (unsigned i = 0; i < iface->num_ifaces; i++) {
      if (iface->ifaces[i].id != id)
         continue;
      if (found)
         *duplicate = true;
      found = &iface->ifaces[i];
   }
   return found;
}

/* 一个类实例的选择下标。静态数组下标时就是常量缓冲里的一个分量；动态下标要
 * 先算出字（每 4 个实例一个字）与分量，再看四次比较把它取出来。 */
static bool
iface_selection_src(struct Shader_xlate *sx, const struct iface_decl *decl,
                    const struct Shader_index *array, struct ureg_src *out)
{
   struct iface_xlate *iface = sx->iface;
   struct ureg_program *ureg = sx->ureg;
   unsigned base = decl->base_instance;

   /* 下标先按这个接口的数组长度核：只看类实例总数时，fp0[5] 在总数为 8 的
    * 着色器里会读到别的接口的实例。相对下标的立即数部分同样核。 */
   if (decl->array_length == 0 || array->imm >= decl->array_length) {
      SHADER_FATAL_FMT("interface %u has %u class instances; index %u is out of "
                       "range", decl->id, decl->array_length, array->imm);
      return false;
   }

   if (array->index_rep == D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      unsigned instance = base + array->imm;
      struct ureg_src reg;

      if (instance >= iface->total_instances) {
         SHADER_FATAL_FMT("interface index %u is out of range for %u class "
                          "instances", instance, iface->total_instances);
         return false;
      }
      iface_declare_cb(sx);
      if (dx10_shader_fatal_reason())
         return false;

      reg = ureg_src_register(TGSI_FILE_CONSTANT, instance / 4);
      reg = ureg_scalar(reg, instance % 4);
      *out = ureg_src_dimension(reg, D3D10UMD_IFACE_CB_SLOT);
      return true;
   }

   if (array->index_rep != D3D10_SB_OPERAND_INDEX_RELATIVE &&
       array->index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) {
      SHADER_FATAL_FMT("interface array index representation %u is not supported",
                       (unsigned)array->index_rep);
      return false;
   }

   iface_declare_cb(sx);
   if (dx10_shader_fatal_reason())
      return false;

   {
      struct ureg_src relative =
         Shader_tgsi_relative_src(sx, &array->rel);
      struct ureg_dst sub = ureg_DECL_temporary(ureg);
      struct ureg_dst word = ureg_DECL_temporary(ureg);
      struct ureg_dst component = ureg_DECL_temporary(ureg);
      struct ureg_dst value = ureg_DECL_temporary(ureg);
      struct ureg_dst match = ureg_DECL_temporary(ureg);
      struct ureg_dst low = ureg_DECL_temporary(ureg);
      struct ureg_dst high = ureg_DECL_temporary(ureg);
      struct ureg_dst select = ureg_DECL_temporary(ureg);
      struct ureg_src words;


      /* 类实例号 = 接口的基址 + 数组下标（立即数部分 + 相对寄存器）。 */
      ureg_UADD(ureg, sub, relative, ureg_imm1u(ureg, base + array->imm));
      ureg_USHR(ureg, word, ureg_src(sub), ureg_imm1u(ureg, 2));
      ureg_AND(ureg, component, ureg_src(sub), ureg_imm1u(ureg, 3));

      words = ureg_src_indirect(ureg_src_register(TGSI_FILE_CONSTANT, 0),
                                ureg_src(word));
      words = ureg_src_dimension(words, D3D10UMD_IFACE_CB_SLOT);
      ureg_MOV(ureg, value, words);

      /* select = component == 0 ? x : component == 1 ? y :
       *          component == 2 ? z : w */
      ureg_USEQ(ureg, match, ureg_src(component), ureg_imm1u(ureg, 1));
      ureg_UCMP(ureg, low, ureg_src(match),
                ureg_scalar(ureg_src(value), TGSI_SWIZZLE_Y),
                ureg_scalar(ureg_src(value), TGSI_SWIZZLE_X));
      ureg_USEQ(ureg, match, ureg_src(component), ureg_imm1u(ureg, 2));
      ureg_UCMP(ureg, high, ureg_src(match),
                ureg_scalar(ureg_src(value), TGSI_SWIZZLE_Z),
                ureg_src(low));
      ureg_USEQ(ureg, match, ureg_src(component), ureg_imm1u(ureg, 3));
      ureg_UCMP(ureg, select, ureg_src(match),
                ureg_scalar(ureg_src(value), TGSI_SWIZZLE_W),
                ureg_src(high));

      ureg_release_temporary(ureg, sub);
      ureg_release_temporary(ureg, word);
      ureg_release_temporary(ureg, component);
      ureg_release_temporary(ureg, value);
      ureg_release_temporary(ureg, match);
      ureg_release_temporary(ureg, low);
      ureg_release_temporary(ureg, high);

      *out = ureg_src(select);
      return true;
   }
}

static bool
iface_emit_call(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   const struct Shader_operand *operand = &opcode->src[0].base;
   struct iface_decl *decl;
   struct ureg_src selection;
   struct ureg_dst condition;
   bool duplicate;

   if (operand->type != D3D11_SB_OPERAND_TYPE_INTERFACE ||
       operand->index_dim != 2 ||
       operand->index[0].index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      SHADER_FATAL_FMT("interface call operand is not fp# with an immediate "
                       "interface index");
      return false;
   }

   decl = iface_find_decl(sx, operand->index[0].imm, &duplicate);
   if (duplicate) {
      SHADER_FATAL_FMT("interface %u is declared more than once",
                       operand->index[0].imm);
      return false;
   }
   if (!decl) {
      SHADER_FATAL_FMT("interface call refers to fp%u, which is not declared",
                       operand->index[0].imm);
      return false;
   }
   if (decl->num_tables == 0) {
      SHADER_FATAL_FMT("interface %u has no function table to call", decl->id);
      return false;
   }

   if (!iface_selection_src(sx, decl, &operand->index[1], &selection))
      return false;

   /* 调用点按 fcall 记一条，函数表号在收尾核对时按接口展开。 */
   if (!iface_record_call(sx, decl, opcode->function_call_index))
      return false;
   condition = ureg_DECL_temporary(ureg);

   for (unsigned i = 0; i < decl->num_tables; i++) {
      struct iface_table *table = iface_find_table(sx, decl->tables[i], &duplicate);
      unsigned body;
      unsigned label_token = 0;

      if (duplicate) {
         SHADER_FATAL_FMT("function table %u is declared more than once",
                          decl->tables[i]);
         ureg_release_temporary(ureg, condition);
         return false;
      }
      if (!table) {
         SHADER_FATAL_FMT("interface %u lists function table %u, which is not "
                          "declared", decl->id, decl->tables[i]);
         ureg_release_temporary(ureg, condition);
         return false;
      }
      if (opcode->function_call_index >= table->count) {
         SHADER_FATAL_FMT("fcall function index %u is out of range for function "
                          "table %u (%u functions)",
                          opcode->function_call_index, table->id, table->count);
         ureg_release_temporary(ureg, condition);
         return false;
      }
      body = table->bodies[opcode->function_call_index];

      /* 选中的函数表下标等于这一支的序号时调用。序号是接口声明里函数表
       * 列表的下标，与运行时给的“函数表下标”同一套编号。 */
      unsigned if_label;

      ureg_USEQ(ureg, condition, selection, ureg_imm1u(ureg, i));
      if_label = Shader_tgsi_uif_begin(
         ureg, ureg_scalar(ureg_src(condition), TGSI_SWIZZLE_X));
      ureg_CAL(ureg, &label_token);
      Shader_tgsi_add_call(sx, body, label_token);
      Shader_tgsi_uif_end(ureg, if_label);
   }

   ureg_release_temporary(ureg, condition);
   /* 动态下标时 selection 是一个临时寄存器，用完后还给分配器。 */
   if (selection.File == TGSI_FILE_TEMPORARY)
      ureg_release_temporary(ureg, ureg_dst(selection));
   return true;
}

bool
Shader_tgsi_iface_opcode(struct Shader_xlate *sx,
                         const struct Shader_opcode *opcode)
{
   struct iface_xlate *iface = sx->iface;
   switch (opcode->type) {
   case DX11_SM5_OPCODE_DCL_FUNCTION_BODY:
      if (iface->num_bodies >= IFACE_MAX_BODIES) {
         SHADER_FATAL_FMT("more than %u function bodies", (unsigned)IFACE_MAX_BODIES);
         return false;
      }
      for (unsigned i = 0; i < iface->num_bodies; i++) {
         if (iface->body_ids[i] == opcode->function_body_id) {
            SHADER_FATAL_FMT("function body %u is declared more than once",
                             opcode->function_body_id);
            return false;
         }
      }
      iface->body_ids[iface->num_bodies++] = opcode->function_body_id;
      return true;

   case DX11_SM5_OPCODE_DCL_FUNCTION_TABLE: {
      struct iface_table *table;
      bool duplicate;

      table = iface_find_table(sx, opcode->function_table_id, &duplicate);
      if (duplicate || table) {
         SHADER_FATAL_FMT("function table %u is declared more than once",
                          opcode->function_table_id);
         return false;
      }
      if (iface->num_tables >= IFACE_MAX_TABLES) {
         SHADER_FATAL_FMT("more than %u function tables", (unsigned)IFACE_MAX_TABLES);
         return false;
      }
      for (unsigned i = 0; i < opcode->function_table_count; i++) {
         if (!iface_body_declared(sx, opcode->function_table_bodies[i])) {
            SHADER_FATAL_FMT("function table %u lists function body %u, which is "
                             "not declared", opcode->function_table_id,
                             opcode->function_table_bodies[i]);
            return false;
         }
      }
      table = &iface->tables[iface->num_tables];
      table->bodies = opcode->function_table_count ?
         MALLOC(opcode->function_table_count * sizeof *table->bodies) : NULL;
      if (opcode->function_table_count && !table->bodies) {
         SHADER_FATAL_FMT("out of memory for function table %u (%u functions)",
                          opcode->function_table_id,
                          opcode->function_table_count);
         return false;
      }
      iface->num_tables++;
      table->id = opcode->function_table_id;
      table->count = opcode->function_table_count;
      for (unsigned i = 0; i < table->count; i++)
         table->bodies[i] = opcode->function_table_bodies[i];
      return true;
   }

   case DX11_SM5_OPCODE_DCL_INTERFACE: {
      const struct dx10_interface_decl *decl = &opcode->interface_decl;
      struct iface_decl *dst;
      bool duplicate;

      dst = iface_find_decl(sx, decl->id, &duplicate);
      if (duplicate || dst) {
         SHADER_FATAL_FMT("interface %u is declared more than once", decl->id);
         return false;
      }
      if (iface->num_ifaces >= IFACE_MAX_INTERFACES) {
         SHADER_FATAL_FMT("more than %u interface declarations",
                          (unsigned)IFACE_MAX_INTERFACES);
         return false;
      }
      if (iface->total_instances + decl->array_length >
          IFACE_MAX_CLASS_INSTANCES) {
         SHADER_FATAL_FMT("interface %u adds %u class instances; at most %u are "
                          "supported", decl->id, decl->array_length,
                          (unsigned)IFACE_MAX_CLASS_INSTANCES);
         return false;
      }
      dst = &iface->ifaces[iface->num_ifaces];
      dst->tables = decl->num_tables ?
         MALLOC(decl->num_tables * sizeof *dst->tables) : NULL;
      if (decl->num_tables && !dst->tables) {
         SHADER_FATAL_FMT("out of memory for interface %u (%u function tables)",
                          decl->id, decl->num_tables);
         return false;
      }
      iface->num_ifaces++;
      dst->id = decl->id;
      dst->array_length = decl->array_length;
      dst->base_instance = iface->total_instances;
      dst->indexed = decl->indexed;
      dst->num_tables = decl->num_tables;
      for (unsigned i = 0; i < decl->num_tables; i++)
         dst->tables[i] = decl->tables[i];
      iface->total_instances += decl->array_length;
      return true;
   }

   case DX11_SM5_OPCODE_INTERFACE_CALL:
      return iface_emit_call(sx, opcode);

   default:
      return false;
   }
}

bool
Shader_tgsi_iface_this_src(struct Shader_xlate *sx,
                           const struct Shader_operand *operand,
                           struct ureg_src *reg)
{
   struct iface_xlate *iface = sx->iface;
   const struct Shader_index *index;
   bool relative;
   unsigned instance;

   if (operand->index_dim != 1) {
      SHADER_FATAL_FMT("this[] with %u index dimensions", operand->index_dim);
      return false;
   }

   /* this[立即数]、this[reg] 与 this[reg + 立即数] 都合法：接口数组的下标
    * 来自寄存器时 fxc 编出 this[r0.x + 0]，第二个接口是 this[r0.x + 2]
    * （立即数部分是接口的类实例基址）。 */
   index = &operand->index[0];
   relative = index->index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32;
   if (relative && index->index_rep != D3D10_SB_OPERAND_INDEX_RELATIVE &&
       index->index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) {
      SHADER_FATAL_FMT("this[] index representation %u is not supported",
                       (unsigned)index->index_rep);
      return false;
   }

   instance = index->imm;
   if (instance >= iface->total_instances) {
      SHADER_FATAL_FMT("this[%u] is out of range for %u class instances",
                       instance, iface->total_instances);
      return false;
   }

   iface_declare_cb(sx);
   if (dx10_shader_fatal_reason())
      return false;

   /* 指针数据在选择下标之后：第 N + instance 个 vec4。相对下标的运行时
    * 部分加到 vec4 下标上（tgsi_to_nir 的 UBO 偏移是 (Index + 间接值) * 16）。 */
   *reg = ureg_src_register(TGSI_FILE_CONSTANT,
                            iface->total_instances + instance);
   if (relative)
      *reg = ureg_src_indirect(*reg, Shader_tgsi_relative_src(sx, &index->rel));
   *reg = ureg_src_dimension(*reg, D3D10UMD_IFACE_CB_SLOT);
   return true;
}

/* 翻译收尾调一次：函数表列出的每个函数体都要有 label。缺 label 时回错写
 * 函数表号、调用点与函数体号；以前这里会在 CAL 的标号修补循环里断言。 */
void
Shader_tgsi_iface_end(struct Shader_xlate *sx)
{
   struct iface_xlate *iface = sx->iface;
   if (dx10_shader_fatal_reason())
      return;

   /* 每个调用点按它的接口逐张函数表展开：任何一张表的目标缺 label 都是
    * 坏字节码。表号与下标在 fcall 处已核过，这里只查 label。 */
   for (unsigned i = 0; i < iface->num_calls; i++) {
      const struct iface_call *call = &iface->calls[i];

      for (unsigned t = 0; t < call->decl->num_tables; t++) {
         bool duplicate;
         const struct iface_table *table =
            iface_find_table(sx, call->decl->tables[t], &duplicate);
         unsigned body;

         if (!table || call->function_index >= table->count)
            continue;
         body = table->bodies[call->function_index];
         if (!iface_body_has_label(sx, body)) {
            SHADER_FATAL_FMT("fcall site %u (interface %u, function table %u, "
                             "function index %u) calls function body %u, which "
                             "has no label", call->call_site, call->decl->id,
                             table->id, call->function_index, body);
            return;
         }
      }
   }

   /* 没有被 fcall 引用的表项也核：字节码给每个声明的函数体都发 label。 */
   for (unsigned i = 0; i < iface->num_tables; i++) {
      const struct iface_table *table = &iface->tables[i];

      for (unsigned j = 0; j < table->count; j++) {
         if (!iface_body_has_label(sx, table->bodies[j])) {
            SHADER_FATAL_FMT("function table %u lists function body %u, which has "
                             "no label", table->id, table->bodies[j]);
            return;
         }
      }
   }
}
