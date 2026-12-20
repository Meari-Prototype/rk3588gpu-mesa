/* SPDX-License-Identifier: MIT */

/**************************************************************************
 *
 * Copyright  VMware, Inc.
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
 * ShaderTGSI_cs.c -- 计算阶段（cs_5_0）的声明、线程编号、sync 与组内共享
 * 内存的翻译。
 *
 * 部分代码移植自 ref/virtio-win-mesa 的 ShaderTGSI.c：
 *   - 线程编号 get_cs_block_id、get_cs_thread_id、get_cs_dispatch_thread_id、
 *     get_cs_group_index：；
 *   - DCL_THREAD_GROUP：（去掉参考实现的 thread_group_size 出参，
 *     本项目的调用者不需要另存一份线程组大小）；
 *   - DCL_INPUT 在计算阶段是空操作（系统值按需声明）：；
 *   - sync：参考实现 : 一律发一条 BARRIER。本文件按标志位发
 *     MEMBAR，理由见 Shader_tgsi_cs_sync 上方的注释；
 *   - 组内共享内存 get_tgsm_memory、tgsm_operand_slot、tgsm_byte_offset、
 *     DCL_TGSM_RAW / DCL_TGSM_STRUCTURED：、:。
 * 本文件按本项目的操作数结构与命名改写，32 KiB 上限、TGSM 槽位上限与回错
 * 文字是新增的。g# 的读写与原子和 u#、t# 共用 ShaderTGSI_uav.c 的一份地址
 * 换算与逐字读写，本文件只给出 g# 的声明参数（Shader_tgsi_cs_tgsm_target）。
 *
 * 计算阶段的翻译状态是 struct cs_xlate，挂在 Shader_xlate.cs 上。
 * Shader_tgsi_cs_begin 在 ShaderTGSI.c 建好 ureg 之后分配，每次翻译都从空状态
 * 开始，翻译结束时由 ShaderTGSI.c 释放。
 * 文档：D11-SM5-CS
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ShaderTGSI_priv.h"

#include "util/macros.h"

/* 组内共享内存的声明槽数。D3D 的 g# 名义上到 8191（SDK 头 d3d11.h 的
 * D3D11_CS_TGSM_REGISTER_COUNT 是 8192），参考实现只留 32 个槽
 * （vw ShaderTGSI.c）；超出的声明回错，不静默丢。 */
#define CS_MAX_TGSM 32

/* D3D11 每组共享内存的上限：8192 个 32 位字，即 32768 字节。 */
#define CS_TGSM_LIMIT 32768

struct cs_xlate {
   struct ureg_program *ureg;
   unsigned shader_type;
   unsigned group_size[3];
   bool group_declared;

   /* 每个 g# 声明在共享内存里的字节偏移、字节数与结构步长。
    * 偏移按声明顺序累加，总量不超过 CS_TGSM_LIMIT。 */
   struct {
      unsigned byte_offset;
      unsigned byte_count;
      unsigned structured_stride;
      bool declared;
   } tgsm[CS_MAX_TGSM];
   unsigned shared_memory_size;
   struct ureg_src shared_memory;
   bool shared_memory_declared;

   /* SV_GroupID 与 SV_GroupThreadID 是 TGSI 系统值；SV_DispatchThreadID 与
    * SV_GroupIndex 由它们算出来。TGSI 的临时寄存器不是 SSA：算式只发一次，
    * 而且必须在程序顶层，否则第一次读取落在 if 的一支里时，另一支与块外读到
    * 的是没写过的寄存器。所以 dcl_input 只登记要哪个编号（*_wanted），算式在
    * 第一条非声明指令之前由 Shader_tgsi_cs_before_opcode 一次发出（此时
    * dcl_thread_group 已读到，fxc 把它排在 dcl_input 之后）。存住的临时寄存器
    * 不交还，后续指令不会把它当空闲寄存器复用。 */
   struct ureg_src block_id;
   struct ureg_src thread_id;
   struct ureg_src dispatch_id;
   struct ureg_src group_index;
   bool block_id_declared;
   bool thread_id_declared;
   bool dispatch_id_wanted;
   bool group_index_wanted;
   bool dispatch_id_declared;
   bool group_index_declared;
   bool prologue_done;
};

/* 线程组声明与组内共享内存（g#）只属于计算阶段，其它阶段收到是坏输入，不能
 * 静默收下。sync 在图形阶段另有规则，见 Shader_tgsi_cs_sync。 */
static bool
cs_compute_only(const struct Shader_xlate *sx, const char *name,
                unsigned opcode)
{
   struct cs_xlate *cs = sx->cs;
   if (cs->shader_type == D3D11_SB_COMPUTE_SHADER)
      return true;

   SHADER_FATAL_FMT("%s (%u) in a %s shader (type %u): only the compute stage allows "
                    "it", name, opcode, Shader_tgsi_stage_name(cs->shader_type),
                    cs->shader_type);
   return false;
}

bool
Shader_tgsi_cs_begin(struct Shader_xlate *sx, unsigned shader_type)
{
   struct cs_xlate *cs = CALLOC_STRUCT(cs_xlate);

   sx->cs = cs;
   if (!cs) {
      SHADER_FATAL_FMT("out of memory for the compute translation state "
                       "(%u bytes)", (unsigned)sizeof(struct cs_xlate));
      return false;
   }
   cs->ureg = sx->ureg;
   cs->shader_type = shader_type;
   return true;
}

/* g# 声明的总字节数：各声明按次序排开（起点按 4 字节对齐）之后的末端，向上
 * 取整到 4 字节；没有声明时为 0。建计算着色器时按它申请组内共享内存
 *（Compute.cpp），g# 的访问地址也夹在它之内（ShaderTGSI_uav.c 的
 * mem_dword_address）。 */
unsigned
Shader_tgsi_cs_shared_bytes(const struct Shader_xlate *sx)
{
   return sx->cs ? (sx->cs->shared_memory_size + 3u) & ~3u : 0u;
}

static struct ureg_src
cs_block_id(struct Shader_xlate *sx)
{
   struct cs_xlate *cs = sx->cs;
   if (!cs->block_id_declared) {
      cs->block_id =
         ureg_DECL_system_value(sx->ureg, TGSI_SEMANTIC_BLOCK_ID, 0);
      cs->block_id_declared = true;
   }

   return cs->block_id;
}

static struct ureg_src
cs_thread_id(struct Shader_xlate *sx)
{
   struct cs_xlate *cs = sx->cs;
   if (!cs->thread_id_declared) {
      cs->thread_id =
         ureg_DECL_system_value(sx->ureg, TGSI_SEMANTIC_THREAD_ID, 0);
      cs->thread_id_declared = true;
   }

   return cs->thread_id;
}

/* 线程组大小只由 dcl_thread_group 给定；缺它时算不出另外两个编号。 */
static bool
cs_check_group_declared(const struct Shader_xlate *sx, const char *what)
{
   struct cs_xlate *cs = sx->cs;
   if (cs->group_declared)
      return true;

   SHADER_FATAL_FMT("%s read before dcl_thread_group: the thread group size is "
                    "unknown", what);
   return false;
}

static unsigned
cs_group_dim(const struct Shader_xlate *sx, unsigned dim)
{
   struct cs_xlate *cs = sx->cs;
   return MAX2(cs->group_size[dim], 1);
}

/* SV_DispatchThreadID = SV_GroupID * 线程组大小 + SV_GroupThreadID。 */
static struct ureg_src
cs_dispatch_id(struct Shader_xlate *sx)
{
   struct cs_xlate *cs = sx->cs;
   struct ureg_program *ureg = sx->ureg;
   struct ureg_src block_id, thread_id;
   struct ureg_dst dst;

   if (!cs_check_group_declared(sx, "vThreadID"))
      return ureg_src(ureg_DECL_temporary(ureg));

   block_id = cs_block_id(sx);
   thread_id = cs_thread_id(sx);
   dst = ureg_DECL_temporary(ureg);

   ureg_UMUL(ureg, ureg_writemask(dst, TGSI_WRITEMASK_XYZ), block_id,
             ureg_imm4u(ureg, cs_group_dim(sx, 0), cs_group_dim(sx, 1),
                        cs_group_dim(sx, 2), 0));
   ureg_UADD(ureg, ureg_writemask(dst, TGSI_WRITEMASK_XYZ), ureg_src(dst),
             thread_id);
   ureg_MOV(ureg, ureg_writemask(dst, TGSI_WRITEMASK_W), ureg_imm1u(ureg, 0));

   cs->dispatch_id = ureg_src(dst);
   cs->dispatch_id_declared = true;
   return cs->dispatch_id;
}

/* SV_GroupIndex = x + y * 宽 + z * 宽 * 高。 */
static struct ureg_src
cs_group_index(struct Shader_xlate *sx)
{
   struct cs_xlate *cs = sx->cs;
   struct ureg_program *ureg = sx->ureg;
   struct ureg_src thread_id;
   struct ureg_dst index, term;

   if (!cs_check_group_declared(sx, "vThreadIDInGroupFlattened"))
      return ureg_src(ureg_DECL_temporary(ureg));

   thread_id = cs_thread_id(sx);
   index = ureg_DECL_temporary(ureg);
   term = ureg_DECL_temporary(ureg);

   ureg_UMUL(ureg, ureg_writemask(index, TGSI_WRITEMASK_X),
             ureg_scalar(thread_id, TGSI_SWIZZLE_Y),
             ureg_imm1u(ureg, cs_group_dim(sx, 0)));
   ureg_UADD(ureg, ureg_writemask(index, TGSI_WRITEMASK_X),
             ureg_scalar(ureg_src(index), TGSI_SWIZZLE_X),
             ureg_scalar(thread_id, TGSI_SWIZZLE_X));
   ureg_UMUL(ureg, ureg_writemask(term, TGSI_WRITEMASK_X),
             ureg_scalar(thread_id, TGSI_SWIZZLE_Z),
             ureg_imm1u(ureg, cs_group_dim(sx, 0) * cs_group_dim(sx, 1)));
   ureg_UADD(ureg, ureg_writemask(index, TGSI_WRITEMASK_X),
             ureg_scalar(ureg_src(index), TGSI_SWIZZLE_X),
             ureg_scalar(ureg_src(term), TGSI_SWIZZLE_X));
   ureg_MOV(ureg, ureg_writemask(index, TGSI_WRITEMASK_YZW),
            ureg_imm1u(ureg, 0));

   ureg_release_temporary(ureg, term);

   cs->group_index = ureg_src(index);
   cs->group_index_declared = true;
   return cs->group_index;
}

/* 计算阶段的输入只有四个线程编号。vThreadIDInGroup 与 vThreadGroupID 是 TGSI
 * 系统值，按需声明；vThreadID 与 vThreadIDInGroupFlattened 由临时寄存器算出，
 * 这里只登记，算式在程序顶层发（见 struct cs_xlate 的说明）。其它操作数类型
 * 回错，原因写操作数与声明。 */
void
Shader_tgsi_cs_dcl_input(struct Shader_xlate *sx,
                         const struct Shader_opcode *opcode)
{
   struct cs_xlate *cs = sx->cs;
   const struct Shader_dst_operand *dst = &opcode->dst[0];

   if (dst->base.type == D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID)
      cs->dispatch_id_wanted = true;
   if (dst->base.type == D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED)
      cs->group_index_wanted = true;

   switch (dst->base.type) {
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID:
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_GROUP_ID:
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP:
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED:
      if (dst->base.index_dim != 0) {
         SHADER_FATAL_FMT("DCL_INPUT (%u) with compute shader operand type %u "
                          "declared with index dimension %u: the thread ids take no "
                          "index", (unsigned)D3D10_SB_OPCODE_DCL_INPUT,
                          (unsigned)dst->base.type, (unsigned)dst->base.index_dim);
      }
      return;
   default:
      SHADER_FATAL_FMT("DCL_INPUT (%u) with compute shader operand type %u is not "
                       "supported", (unsigned)D3D10_SB_OPCODE_DCL_INPUT,
                       (unsigned)dst->base.type);
      return;
   }
}

/* 声明指令：D3D 的声明都排在第一条代码指令之前。customdata 块（含立即数
 * 常量缓冲）不是指令，主循环不对它调本文件的钩子。 */
static bool
cs_opcode_is_declaration(D3D10_SB_OPCODE_TYPE type)
{
   if ((unsigned)type >= (unsigned)D3D10_SB_OPCODE_DCL_RESOURCE &&
       (unsigned)type <= (unsigned)D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS)
      return true;

   switch (type) {
   case DX11_SM5_OPCODE_DCL_FUNCTION_BODY:
   case DX11_SM5_OPCODE_DCL_FUNCTION_TABLE:
   case DX11_SM5_OPCODE_DCL_INTERFACE:
   case DX10_SM5_OPCODE_DCL_THREAD_GROUP:
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED:
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW:
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED:
   case DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW:
   case DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED:
   case DX10_SM5_OPCODE_DCL_RESOURCE_RAW:
   case DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED:
      return true;
   default:
      return false;
   }
}

/* 计算阶段每条指令进翻译之前调一次：第一条非声明指令之前在程序顶层发出
 * 声明过的 vThreadID 与 vThreadIDInGroupFlattened 的算式。其它阶段不做事。 */
void
Shader_tgsi_cs_before_opcode(struct Shader_xlate *sx, D3D10_SB_OPCODE_TYPE type)
{
   struct cs_xlate *cs = sx->cs;

   if (cs->shader_type != D3D11_SB_COMPUTE_SHADER || cs->prologue_done ||
       cs_opcode_is_declaration(type))
      return;

   cs->prologue_done = true;
   if (cs->dispatch_id_wanted)
      (void)cs_dispatch_id(sx);
   if (cs->group_index_wanted)
      (void)cs_group_index(sx);
}

/* 四个线程编号作为源操作数时的寄存器。算出来的两个编号要有 dcl_input：没有
 * 声明时没有在顶层发的算式可读，回错。 */
struct ureg_src
Shader_tgsi_cs_input(struct Shader_xlate *sx,
                     const struct Shader_src_operand *operand)
{
   struct cs_xlate *cs = sx->cs;

   if (operand->base.index_dim != 0) {
      SHADER_FATAL_FMT("thread id operand type %u declared with index dimension %u: "
                       "the thread ids take no index", (unsigned)operand->base.type,
                       (unsigned)operand->base.index_dim);
      return ureg_src(ureg_DECL_temporary(sx->ureg));
   }

   switch (operand->base.type) {
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_GROUP_ID:
      return cs_block_id(sx);
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID:
      if (cs->dispatch_id_declared)
         return cs->dispatch_id;
      if (!cs->dispatch_id_wanted)
         SHADER_FATAL_FMT("vThreadID (operand type %u) read without dcl_input "
                          "vThreadID", (unsigned)operand->base.type);
      return ureg_src(ureg_DECL_temporary(sx->ureg));
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP:
      return cs_thread_id(sx);
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED:
      if (cs->group_index_declared)
         return cs->group_index;
      if (!cs->group_index_wanted)
         SHADER_FATAL_FMT("vThreadIDInGroupFlattened (operand type %u) read "
                          "without dcl_input vThreadIDInGroupFlattened",
                          (unsigned)operand->base.type);
      return ureg_src(ureg_DECL_temporary(sx->ureg));
   default:
      SHADER_FATAL_FMT("compute shader operand type %u is not a thread id",
                       (unsigned)operand->base.type);
      return ureg_src(ureg_DECL_temporary(sx->ureg));
   }
}

/* dcl_thread_group 的三个维度进 TGSI 属性，tgsi_to_nir 落成
 * nir->info.workgroup_size。D3D11 的上限是每维 1..1024、总数 1024，
 * 线程组大小算不出来时整条着色器作废。 */
void
Shader_tgsi_cs_dcl_thread_group(struct Shader_xlate *sx,
                                const struct Shader_opcode *opcode)
{
   struct cs_xlate *cs = sx->cs;
   struct ureg_program *ureg = sx->ureg;
   const struct dx10_thread_group *tg = &opcode->specific.dcl_thread_group;

   if (!cs_compute_only(sx, "DCL_THREAD_GROUP", DX10_SM5_OPCODE_DCL_THREAD_GROUP))
      return;

   if (!tg->x || !tg->y || !tg->z ||
       tg->x > 1024 || tg->y > 1024 || tg->z > 1024 ||
       tg->x * tg->y * tg->z > 1024) {
      SHADER_FATAL_FMT("DCL_THREAD_GROUP (%u) with thread group size %u x %u x %u: "
                       "each dimension is 1..1024 and the total must not exceed 1024",
                       (unsigned)DX10_SM5_OPCODE_DCL_THREAD_GROUP,
                       tg->x, tg->y, tg->z);
      return;
   }

   cs->group_size[0] = tg->x;
   cs->group_size[1] = tg->y;
   cs->group_size[2] = tg->z;
   cs->group_declared = true;

   ureg_property(ureg, TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH, tg->x);
   ureg_property(ureg, TGSI_PROPERTY_CS_FIXED_BLOCK_HEIGHT, tg->y);
   ureg_property(ureg, TGSI_PROPERTY_CS_FIXED_BLOCK_DEPTH, tg->z);
}

/* sync 的四个标志位（WDK d3d11TokenizedProgramFormat.hpp）与规范的
 * 含义 [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm
 * 22.17.7 节 sync]：
 *   t 0x0800 线程组同步（执行屏障），只有它不得放在动态流控制里
 *            -> TGSI_MEMBAR_THREAD_GROUP
 *   g 0x1000 g# 内存栅栏，不同步线程 -> TGSI_MEMBAR_SHARED
 *   u 0x2000 UAV 组内范围的内存栅栏 -\
 *   s 0x4000 UAV 设备范围的内存栅栏 -/ 都用 SHADER_BUFFER | ATOMIC_BUFFER |
 *                                       SHADER_IMAGE
 * 执行范围只随 t：tgsi_to_nir 只在 TGSI_MEMBAR_THREAD_GROUP 时给工作组执行范围，
 * 其余位只给内存范围（tgsi_to_nir.c 的 ttn_membar）。TGSI 的 MEMBAR 没有作用域
 * 位，u 与 s 都落成设备范围的全局内存屏障，对 u 是保守的过度同步，功能正确。
 *
 * 阶段：计算阶段四个标志都收；图形阶段只允许 sync_uglobal（规范同节 "In
 * graphics shader stages, only sync_uglobal is allowed"），带 t、g 或 u 时回错，
 * 写阶段与标志值。
 *
 * 用 MEMBAR 而不是参考实现的 BARRIER：BARRIER 在 tgsi_to_nir 里写死成工作组
 * 执行屏障加共享内存，16 种标志组合落成同一条 NIR，范围无从核对。 */
void
Shader_tgsi_cs_sync(struct Shader_xlate *sx, unsigned flags)
{
   struct cs_xlate *cs = sx->cs;
   unsigned tgsi_flags = 0;

   if (cs->shader_type != D3D11_SB_COMPUTE_SHADER &&
       (flags & (D3D11_SB_SYNC_THREADS_IN_GROUP |
                 D3D11_SB_SYNC_THREAD_GROUP_SHARED_MEMORY |
                 D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GROUP))) {
      SHADER_FATAL_FMT("SYNC (%u) with flags 0x%04x in a %s shader (type %u): "
                       "graphics stages allow only sync_uglobal (0x%04x); "
                       "_t, _g and _ugroup belong to the compute stage",
                       (unsigned)DX10_SM5_OPCODE_SYNC,
                       flags & D3D11_SB_SYNC_FLAGS_MASK,
                       Shader_tgsi_stage_name(cs->shader_type), cs->shader_type,
                       (unsigned)D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GLOBAL);
      return;
   }

   if (!(flags & D3D11_SB_SYNC_FLAGS_MASK)) {
      /* D3D 规定没有标志位的 sync 不起作用。 */
      return;
   }

   if (flags & D3D11_SB_SYNC_THREADS_IN_GROUP)
      tgsi_flags |= TGSI_MEMBAR_THREAD_GROUP;
   if (flags & D3D11_SB_SYNC_THREAD_GROUP_SHARED_MEMORY)
      tgsi_flags |= TGSI_MEMBAR_SHARED;
   if (flags & (D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GROUP |
                D3D11_SB_SYNC_UNORDERED_ACCESS_VIEW_MEMORY_GLOBAL)) {
      tgsi_flags |= TGSI_MEMBAR_SHADER_BUFFER | TGSI_MEMBAR_ATOMIC_BUFFER |
                    TGSI_MEMBAR_SHADER_IMAGE;
   }

   ureg_MEMBAR(sx->ureg, ureg_imm1u(sx->ureg, tgsi_flags));
}

/* -------------------------------------------------------------------------
 * 组内共享内存
 * ------------------------------------------------------------------------- */

/* g# 操作数：索引必须是 0 维之外的一个 32 位立即数。相对寻址的 g# 在 D3D 里
 * 不存在，遇到就回错，不当成 0 号槽。 */
static bool
cs_tgsm_slot(const struct Shader_operand *operand, const char *what,
             unsigned opcode, unsigned *slot)
{
   if (operand->type != D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY) {
      SHADER_FATAL_FMT("%s (%u) target operand type %u is not thread group shared "
                       "memory", what, opcode, (unsigned)operand->type);
      return false;
   }

   if (operand->index_dim != 1 ||
       operand->index[0].index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      SHADER_FATAL_FMT("%s (%u) with index dimension %u and index representation %u: "
                       "the g# slot must be a 32-bit immediate", what, opcode,
                       (unsigned)operand->index_dim,
                       (unsigned)(operand->index_dim ?
                          operand->index[0].index_rep :
                          D3D10_SB_OPERAND_INDEX_IMMEDIATE32));
      return false;
   }

   if (operand->index[0].imm >= CS_MAX_TGSM) {
      SHADER_FATAL_FMT("%s (%u) uses g%u: the translation table holds g0..g%u",
                       what, opcode, operand->index[0].imm, CS_MAX_TGSM - 1);
      return false;
   }

   *slot = operand->index[0].imm;
   return true;
}

/* 声明和使用都要求 g# 已经声明过；没有声明就访问时不能按偏移 0 处理。 */
static bool
cs_tgsm_declared(const struct Shader_xlate *sx, unsigned slot, const char *what, unsigned opcode)
{
   struct cs_xlate *cs = sx->cs;
   if (cs->tgsm[slot].declared)
      return true;

   SHADER_FATAL_FMT("%s (%u) reads or writes g%u before its dcl_tgsm_raw or "
                    "dcl_tgsm_structured", what, opcode, slot);
   return false;
}

static struct ureg_src
cs_tgsm_memory(struct Shader_xlate *sx)
{
   struct cs_xlate *cs = sx->cs;
   if (!cs->shared_memory_declared) {
      cs->shared_memory = ureg_DECL_memory(sx->ureg, TGSI_MEMORY_TYPE_SHARED);
      cs->shared_memory_declared = true;
   }

   return cs->shared_memory;
}

/* dcl_tgsm_raw 与 dcl_tgsm_structured 共用一个入口。结构化声明的字节数是
 * 步长乘个数，解析层已经核过 32 位溢出，这里再核总量与 0 值。 */
void
Shader_tgsi_cs_dcl_tgsm(struct Shader_xlate *sx,
                        const struct Shader_opcode *opcode, bool structured)
{
   struct cs_xlate *cs = sx->cs;
   const char *name = structured ?
      "DCL_TGSM_STRUCTURED" : "DCL_TGSM_RAW";
   unsigned opcode_num = (unsigned)opcode->type;
   unsigned slot;
   unsigned bytes, base;
   unsigned long long total;

   if (!cs_compute_only(sx, name, opcode_num))
      return;

   if (!cs_tgsm_slot(&opcode->dst[0].base, name, opcode_num, &slot))
      return;

   if (cs->tgsm[slot].declared) {
      SHADER_FATAL_FMT("%s (%u) declares g%u twice", name, opcode_num, slot);
      return;
   }

   if (structured) {
      unsigned stride = opcode->specific.dcl_tgsm.structured_stride;
      unsigned count = opcode->specific.dcl_tgsm.structured_count;

      if (!stride || !count) {
         SHADER_FATAL_FMT("%s (%u) declares g%u with stride %u and count %u: both "
                          "must be nonzero", name, opcode_num, slot, stride, count);
         return;
      }

      /* 解析层已保证 stride * count 不溢出 32 位。 */
      bytes = opcode->specific.dcl_tgsm.byte_count;
   } else {
      bytes = opcode->specific.dcl_tgsm.byte_count;
      if (!bytes) {
         SHADER_FATAL_FMT("%s (%u) declares g%u with byte count 0", name, opcode_num,
                          slot);
         return;
      }
   }

   /* 访问按 32 位字进行，每个声明的起点按 4 字节对齐。 */
   base = (cs->shared_memory_size + 3u) & ~3u;
   total = (unsigned long long)base + bytes;
   if (total > CS_TGSM_LIMIT) {
      SHADER_FATAL_FMT("%s (%u) declares g%u with %u bytes, total shared memory "
                       "%llu bytes exceeds the %u-byte limit", name, opcode_num, slot,
                       bytes, total, CS_TGSM_LIMIT);
      return;
   }

   cs->tgsm[slot].byte_offset = base;
   cs->tgsm[slot].byte_count = bytes;
   cs->tgsm[slot].structured_stride = structured ?
      opcode->specific.dcl_tgsm.structured_stride : 0;
   cs->tgsm[slot].declared = true;
   cs->shared_memory_size = (unsigned)total;

   /* 声明一条 TGSI 共享内存：tgsi_to_nir 靠它知道这个程序用组内共享内存，
    * 从而把 shared_size 写进 NIR。 */
   cs_tgsm_memory(sx);
}

/* g# 访问的参数，给 ShaderTGSI_uav.c 的原始与结构化读写、原子用。g# 只在
 * 计算阶段存在，槽号是一维立即数，访问之前必须已声明。 */
bool
Shader_tgsi_cs_tgsm_target(struct Shader_xlate *sx,
                           const struct Shader_operand *operand,
                           const char *what, unsigned opcode,
                           struct ureg_src *memory, unsigned *byte_base,
                           unsigned *stride)
{
   struct cs_xlate *cs = sx->cs;
   unsigned slot;

   if (!cs_compute_only(sx, what, opcode))
      return false;
   if (!cs_tgsm_slot(operand, what, opcode, &slot))
      return false;
   if (!cs_tgsm_declared(sx, slot, what, opcode))
      return false;

   *memory = cs_tgsm_memory(sx);
   *byte_base = cs->tgsm[slot].byte_offset;
   *stride = cs->tgsm[slot].structured_stride;
   return true;
}
