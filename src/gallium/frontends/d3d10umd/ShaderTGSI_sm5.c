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
 * ShaderTGSI_sm5.c -- SM 5.0 与 11.1 操作码的翻译分派。
 *
 * 主翻译循环遇到 SM5 操作码时调 Shader_tgsi_sm5_opcode。
 * 本文件对未分派的操作码回错，原因带名字与编号。
 * 各段翻译移植自 ref/virtio-win-mesa 的 ShaderTGSI.c
 * （主翻译函数从 :3731 起），每段在注释里写来源行号。
 * 文档：D11-SM5
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ShaderTGSI_priv.h"


/* 走到翻译分派的 SM5 操作码名字。解析层已经回错的项（第二部分、调试指令、
 * 反馈类、保留项）不会到这里。名字用 WDK 头的枚举名，与解析层的错误行一致。 */
const char *
Shader_tgsi_sm5_opcode_name(D3D10_SB_OPCODE_TYPE type)
{
   switch (type) {
   /* 操作码名字，按组排列；各组都要用，未分派的项也靠它写原因。 */
   case DX10_SM5_OPCODE_BUFINFO:
      return "D3D11_SB_OPCODE_BUFINFO";
   case DX10_SM5_OPCODE_COUNTBITS:
      return "D3D11_SB_OPCODE_COUNTBITS";
   case DX10_SM5_OPCODE_FIRSTBIT_HI:
      return "D3D11_SB_OPCODE_FIRSTBIT_HI";
   case DX10_SM5_OPCODE_FIRSTBIT_LO:
      return "D3D11_SB_OPCODE_FIRSTBIT_LO";
   case DX10_SM5_OPCODE_FIRSTBIT_SHI:
      return "D3D11_SB_OPCODE_FIRSTBIT_SHI";
   case DX10_SM5_OPCODE_UBFE:
      return "D3D11_SB_OPCODE_UBFE";
   case DX10_SM5_OPCODE_IBFE:
      return "D3D11_SB_OPCODE_IBFE";
   case DX10_SM5_OPCODE_BFI:
      return "D3D11_SB_OPCODE_BFI";
   case DX10_SM5_OPCODE_BFREV:
      return "D3D11_SB_OPCODE_BFREV";
   case DX10_SM5_OPCODE_SWAPC:
      return "D3D11_SB_OPCODE_SWAPC";
   case DX11_SM5_OPCODE_UADDC:
      return "D3D11_SB_OPCODE_UADDC";
   case DX11_SM5_OPCODE_USUBB:
      return "D3D11_SB_OPCODE_USUBB";
   case DX10_SM5_OPCODE_RCP:
      return "D3D11_SB_OPCODE_RCP";
   case DX10_SM5_OPCODE_F32TOF16:
      return "D3D11_SB_OPCODE_F32TOF16";
   case DX10_SM5_OPCODE_F16TOF32:
      return "D3D11_SB_OPCODE_F16TOF32";
   case DX11_1_SM5_OPCODE_MSAD:
      return "D3D11_1_SB_OPCODE_MSAD";

   /* 双精度：硬件没有 FP64，逐条回错并写名字。 */
   case DX11_SM5_OPCODE_DADD:
      return "D3D11_SB_OPCODE_DADD";
   case DX11_SM5_OPCODE_DMAX:
      return "D3D11_SB_OPCODE_DMAX";
   case DX11_SM5_OPCODE_DMIN:
      return "D3D11_SB_OPCODE_DMIN";
   case DX11_SM5_OPCODE_DMUL:
      return "D3D11_SB_OPCODE_DMUL";
   case DX11_SM5_OPCODE_DEQ:
      return "D3D11_SB_OPCODE_DEQ";
   case DX11_SM5_OPCODE_DGE:
      return "D3D11_SB_OPCODE_DGE";
   case DX11_SM5_OPCODE_DLT:
      return "D3D11_SB_OPCODE_DLT";
   case DX11_SM5_OPCODE_DNE:
      return "D3D11_SB_OPCODE_DNE";
   case DX11_SM5_OPCODE_DMOV:
      return "D3D11_SB_OPCODE_DMOV";
   case DX11_SM5_OPCODE_DMOVC:
      return "D3D11_SB_OPCODE_DMOVC";
   case DX11_SM5_OPCODE_DTOF:
      return "D3D11_SB_OPCODE_DTOF";
   case DX11_SM5_OPCODE_FTOD:
      return "D3D11_SB_OPCODE_FTOD";
   case DX11_1_SM5_OPCODE_DDIV:
      return "D3D11_1_SB_OPCODE_DDIV";
   case DX11_1_SM5_OPCODE_DFMA:
      return "D3D11_1_SB_OPCODE_DFMA";
   case DX11_1_SM5_OPCODE_DRCP:
      return "D3D11_1_SB_OPCODE_DRCP";
   case DX11_1_SM5_OPCODE_DTOI:
      return "D3D11_1_SB_OPCODE_DTOI";
   case DX11_1_SM5_OPCODE_DTOU:
      return "D3D11_1_SB_OPCODE_DTOU";
   case DX11_1_SM5_OPCODE_ITOD:
      return "D3D11_1_SB_OPCODE_ITOD";
   case DX11_1_SM5_OPCODE_UTOD:
      return "D3D11_1_SB_OPCODE_UTOD";

   /* 导数与采样变体。 */
   case DX10_SM5_OPCODE_DERIV_RTX_COARSE:
      return "D3D11_SB_OPCODE_DERIV_RTX_COARSE";
   case DX10_SM5_OPCODE_DERIV_RTX_FINE:
      return "D3D11_SB_OPCODE_DERIV_RTX_FINE";
   case DX10_SM5_OPCODE_DERIV_RTY_COARSE:
      return "D3D11_SB_OPCODE_DERIV_RTY_COARSE";
   case DX10_SM5_OPCODE_DERIV_RTY_FINE:
      return "D3D11_SB_OPCODE_DERIV_RTY_FINE";
   case DX11_SM5_OPCODE_GATHER4_C:
      return "D3D11_SB_OPCODE_GATHER4_C";
   case DX11_SM5_OPCODE_GATHER4_PO:
      return "D3D11_SB_OPCODE_GATHER4_PO";
   case DX11_SM5_OPCODE_GATHER4_PO_C:
      return "D3D11_SB_OPCODE_GATHER4_PO_C";

   /* 插值与像素阶段。 */
   case DX11_SM5_OPCODE_EVAL_SNAPPED:
      return "D3D11_SB_OPCODE_EVAL_SNAPPED";
   case DX11_SM5_OPCODE_EVAL_SAMPLE_INDEX:
      return "D3D11_SB_OPCODE_EVAL_SAMPLE_INDEX";
   case DX11_SM5_OPCODE_EVAL_CENTROID:
      return "D3D11_SB_OPCODE_EVAL_CENTROID";

   /* 几何着色器的实例数与多流。 */
   case DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT:
      return "D3D11_SB_OPCODE_DCL_GS_INSTANCE_COUNT";
   case DX11_SM5_OPCODE_DCL_STREAM:
      return "D3D11_SB_OPCODE_DCL_STREAM";
   case DX11_SM5_OPCODE_EMIT_STREAM:
      return "D3D11_SB_OPCODE_EMIT_STREAM";
   case DX11_SM5_OPCODE_CUT_STREAM:
      return "D3D11_SB_OPCODE_CUT_STREAM";
   case DX11_SM5_OPCODE_EMITTHENCUT_STREAM:
      return "D3D11_SB_OPCODE_EMITTHENCUT_STREAM";

   /* 计算阶段与组内共享内存。 */
   case DX10_SM5_OPCODE_DCL_THREAD_GROUP:
      return "D3D11_SB_OPCODE_DCL_THREAD_GROUP";
   case DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW:
      return "D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW";
   case DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED:
      return "D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED";
   case DX10_SM5_OPCODE_SYNC:
      return "D3D11_SB_OPCODE_SYNC";

   /* 可读写资源与原子。 */
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED:
      return "D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED";
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW:
      return "D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW";
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED:
      return "D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED";
   case DX10_SM5_OPCODE_DCL_RESOURCE_RAW:
      return "D3D11_SB_OPCODE_DCL_RESOURCE_RAW";
   case DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED:
      return "D3D11_SB_OPCODE_DCL_RESOURCE_STRUCTURED";
   case DX11_SM5_OPCODE_LD_UAV_TYPED:
      return "D3D11_SB_OPCODE_LD_UAV_TYPED";
   case DX11_SM5_OPCODE_STORE_UAV_TYPED:
      return "D3D11_SB_OPCODE_STORE_UAV_TYPED";
   case DX10_SM5_OPCODE_LD_RAW:
      return "D3D11_SB_OPCODE_LD_RAW";
   case DX10_SM5_OPCODE_STORE_RAW:
      return "D3D11_SB_OPCODE_STORE_RAW";
   case DX10_SM5_OPCODE_LD_STRUCTURED:
      return "D3D11_SB_OPCODE_LD_STRUCTURED";
   case DX10_SM5_OPCODE_STORE_STRUCTURED:
      return "D3D11_SB_OPCODE_STORE_STRUCTURED";
   case DX10_SM5_OPCODE_ATOMIC_AND:
      return "D3D11_SB_OPCODE_ATOMIC_AND";
   case DX10_SM5_OPCODE_ATOMIC_OR:
      return "D3D11_SB_OPCODE_ATOMIC_OR";
   case DX10_SM5_OPCODE_ATOMIC_XOR:
      return "D3D11_SB_OPCODE_ATOMIC_XOR";
   case DX10_SM5_OPCODE_ATOMIC_CMP_STORE:
      return "D3D11_SB_OPCODE_ATOMIC_CMP_STORE";
   case DX10_SM5_OPCODE_ATOMIC_IADD:
      return "D3D11_SB_OPCODE_ATOMIC_IADD";
   case DX10_SM5_OPCODE_ATOMIC_IMAX:
      return "D3D11_SB_OPCODE_ATOMIC_IMAX";
   case DX10_SM5_OPCODE_ATOMIC_IMIN:
      return "D3D11_SB_OPCODE_ATOMIC_IMIN";
   case DX10_SM5_OPCODE_ATOMIC_UMAX:
      return "D3D11_SB_OPCODE_ATOMIC_UMAX";
   case DX10_SM5_OPCODE_ATOMIC_UMIN:
      return "D3D11_SB_OPCODE_ATOMIC_UMIN";
   case DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_ALLOC";
   case DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_CONSUME";
   case DX10_SM5_OPCODE_IMM_ATOMIC_IADD:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_IADD";
   case DX10_SM5_OPCODE_IMM_ATOMIC_AND:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_AND";
   case DX10_SM5_OPCODE_IMM_ATOMIC_OR:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_OR";
   case DX10_SM5_OPCODE_IMM_ATOMIC_XOR:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_XOR";
   case DX10_SM5_OPCODE_IMM_ATOMIC_EXCH:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_EXCH";
   case DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_CMP_EXCH";
   case DX10_SM5_OPCODE_IMM_ATOMIC_IMAX:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_IMAX";
   case DX10_SM5_OPCODE_IMM_ATOMIC_IMIN:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_IMIN";
   case DX10_SM5_OPCODE_IMM_ATOMIC_UMAX:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_UMAX";
   case DX10_SM5_OPCODE_IMM_ATOMIC_UMIN:
      return "D3D11_SB_OPCODE_IMM_ATOMIC_UMIN";

   default:
      return "UNKNOWN";
   }
}

/* 记"翻译分派没有这一条"，写操作码名与编号。 */
static void
sm5_reject_not_dispatched(const struct Shader_opcode *opcode)
{
   SHADER_FATAL_FMT("no translation dispatch for SM5 opcode %s (%u) yet",
                    Shader_tgsi_sm5_opcode_name(opcode->type), (unsigned)opcode->type);
}

/* 目的操作数可以是 null（结果丢弃）。返回空 dst，调用者不发这条指令：
 * tgsi_to_nir 不认 TGSI_FILE_NULL 的目的寄存器。 */
static struct ureg_dst
sm5_dst_operand(struct Shader_xlate *sx, const struct Shader_opcode *opcode,
                unsigned index)
{
   if (opcode->dst[index].base.type == D3D10_SB_OPERAND_TYPE_NULL)
      return ureg_dst_undef();
   return Shader_tgsi_translate_dst(sx, &opcode->dst[index], opcode->saturate);
}


/* gather4 只对 2D、2D 数组与立方体的采样视图有意义；3D、缓冲、多重采样纹理
 * 在 D3D 里也不允许 gather，翻译层回错而不是发出无效的 TGSI。 */
static bool
sm5_gather_target_supported(unsigned target)
{
   switch (target) {
   case TGSI_TEXTURE_2D:
   case TGSI_TEXTURE_2D_ARRAY:
   case TGSI_TEXTURE_CUBE:
   case TGSI_TEXTURE_CUBE_ARRAY:
      return true;
   default:
      return false;
   }
}

/* 比较形式的 gather 用带阴影的目标当载体（移植自 ref/virtio-win-mesa 的
 * ShaderTGSI.c 的 translate_shadow_texture_target）。维数不变，只让
 * tgsi_to_nir 知道要置 is_shadow。 */
static unsigned
sm5_shadow_texture_target(unsigned target)
{
   switch (target) {
   case TGSI_TEXTURE_2D:
      return TGSI_TEXTURE_SHADOW2D;
   case TGSI_TEXTURE_2D_ARRAY:
      return TGSI_TEXTURE_SHADOW2D_ARRAY;
   case TGSI_TEXTURE_CUBE:
      return TGSI_TEXTURE_SHADOWCUBE;
   case TGSI_TEXTURE_CUBE_ARRAY:
      return TGSI_TEXTURE_SHADOWCUBE_ARRAY;
   default:
      return TGSI_TEXTURE_UNKNOWN;
   }
}

/* 粗细两种导数：D3D 的 coarse 是每 2x2 四元组一次，对应 TGSI DDX / DDY；
 * fine 是每像素一次，对应 DDX_FINE / DDY_FINE。操作码分派参考 virtio-win-mesa
 * ShaderTGSI.c 表项；vw 的 fine 也映 DDX/DDY，fine 两行本项目新写。 */
static void
emit_deriv(struct Shader_xlate *sx, const struct Shader_opcode *opcode,
           bool ddx, bool fine)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   struct ureg_src src =
      Shader_tgsi_translate_src(sx, &opcode->src[0], OF_FLOAT);
   unsigned tgsi_opcode;

   if (ureg_dst_is_undef(dst))
      return;

   if (ddx)
      tgsi_opcode = fine ? TGSI_OPCODE_DDX_FINE : TGSI_OPCODE_DDX;
   else
      tgsi_opcode = fine ? TGSI_OPCODE_DDY_FINE : TGSI_OPCODE_DDY;

   ureg_insn(ureg, tgsi_opcode, &dst, 1, &src, 1, 0);
}

/* gather4_c / gather4_po / gather4_po_c。D3D 的源顺序：
 *   gather4_c    dst, coord, t#, s#, compare
 *   gather4_po   dst, coord, offset, t#, s#
 *   gather4_po_c dst, coord, offset, t#, s#, compare
 * 本项目的 D3D10 风格 TGSI 用（coord, SVIEW, SAMP）+ TexOffsets，读哪个通道
 * 看 SAMP 操作数的 .x（ttn 把它放进 nir_tex_instr::component）。比较形式另加
 * 一个比较值源，共四个源；GATHER4 在 TGSI 的元数据里只有三个源，所以比较
 * 形式借用四源的 SAMPLE_C，指令目标写阴影类型（SHADOW2D 等）。tgsi_to_nir
 * 看到带阴影目标的 SAMPLE_C 就发 nir_texop_tg4 加 nir_tex_src_comparator。
 * 采样比较函数由采样器状态给，翻译层不需要知道。
 * 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。 */
static void
emit_gather4(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   const bool has_dynamic_offset =
      opcode->type == DX11_SM5_OPCODE_GATHER4_PO ||
      opcode->type == DX11_SM5_OPCODE_GATHER4_PO_C;
   const bool is_comparison =
      opcode->type == DX11_SM5_OPCODE_GATHER4_C ||
      opcode->type == DX11_SM5_OPCODE_GATHER4_PO_C;
   const unsigned resource_src = has_dynamic_offset ? 2 : 1;
   const unsigned sampler_src = resource_src + 1;
   const unsigned compare_src = has_dynamic_offset ? 4 : 3;
   struct ureg_src srcreg[4];
   struct tgsi_texture_offset texoffset;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   struct ureg_dst offset_tmp = ureg_dst_undef();
   unsigned num_src = 3;
   unsigned num_offsets = 0;
   unsigned tgsi_opcode = TGSI_OPCODE_GATHER4;
   unsigned instruction_target = TGSI_TEXTURE_UNKNOWN;
   unsigned resource;
   unsigned target;

   memset(&texoffset, 0, sizeof texoffset);

   if (opcode->src[resource_src].base.type != D3D10_SB_OPERAND_TYPE_RESOURCE ||
       opcode->src[sampler_src].base.type != D3D10_SB_OPERAND_TYPE_SAMPLER) {
      SHADER_FATAL_FMT("%s: resource or sampler operand has an unexpected type",
                       Shader_tgsi_sm5_opcode_name(opcode->type));
      return;
   }

   resource = opcode->src[resource_src].base.index[0].imm;
   if (resource >= SHADER_MAX_RESOURCES) {
      SHADER_FATAL_FMT("%s: resource index %u is out of range",
                       Shader_tgsi_sm5_opcode_name(opcode->type), resource);
      return;
   }

   if (ureg_dst_is_undef(dst))
      return;

   srcreg[0] = Shader_tgsi_translate_src(sx, &opcode->src[0], OF_FLOAT);
   srcreg[1] = Shader_tgsi_translate_src(sx, &opcode->src[resource_src],
                                         OF_UINT);
   srcreg[2] = Shader_tgsi_translate_src(sx, &opcode->src[sampler_src],
                                         OF_UINT);

   /* 目标的取法必须排在翻译资源操作数之后：接口成员的纹理在字节码里没有
    * dcl_resource，它的目标与返回类型由 relative_resource_src 在翻译资源
    * 操作数时按指令的扩展记号登记进 sx->resources[]；在此之前那一项还是 0。 */
   target = sx->resources[resource].target;
   if (!sm5_gather_target_supported(target)) {
      SHADER_FATAL_FMT("%s: texture target %u of resource %u is not supported",
                       Shader_tgsi_sm5_opcode_name(opcode->type), target, resource);
      return;
   }

   if (is_comparison) {
      instruction_target = sm5_shadow_texture_target(target);
      if (instruction_target == TGSI_TEXTURE_UNKNOWN) {
         SHADER_FATAL_FMT("%s: texture target %u of resource %u has no shadow form",
                          Shader_tgsi_sm5_opcode_name(opcode->type), target, resource);
         return;
      }
      tgsi_opcode = TGSI_OPCODE_SAMPLE_C;
      srcreg[3] = Shader_tgsi_translate_src(sx, &opcode->src[compare_src],
                                            OF_FLOAT);
      num_src = 4;
   }

   if (has_dynamic_offset) {
      struct ureg_src offset_src =
         Shader_tgsi_translate_src(sx, &opcode->src[1], OF_INT);

      /* 每个偏移只取低 6 位，按有符号数解释（-32..31）[参考: ext-src/
       * d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:21197-21198，
       * 22.4.4 gather4_po]；dxbc-spirv 同样先 SBitExtract(offset, 0, 6)
       * [参考: ext-src/dxbc-spirv/dxbc/dxbc_converter.cpp:2452-2457]。
       * gather4 只对 2D 类目标，偏移只有 .xy。 */
      offset_tmp = ureg_DECL_temporary(ureg);
      ureg_IBFE(ureg, ureg_writemask(offset_tmp, TGSI_WRITEMASK_XY), offset_src,
                ureg_imm1u(ureg, 0), ureg_imm1u(ureg, 6));
      ureg_MOV(ureg, ureg_writemask(offset_tmp, TGSI_WRITEMASK_ZW),
               ureg_imm1i(ureg, 0));
      texoffset.File = TGSI_FILE_TEMPORARY;
      texoffset.Index = offset_tmp.Index;
      texoffset.SwizzleX = TGSI_SWIZZLE_X;
      texoffset.SwizzleY = TGSI_SWIZZLE_Y;
      texoffset.SwizzleZ = TGSI_SWIZZLE_Z;
      num_offsets = 1;
   } else if (opcode->imm_texel_offset.u ||
              opcode->imm_texel_offset.v ||
              opcode->imm_texel_offset.w) {
      struct ureg_src offset_src =
         ureg_imm3i(ureg, opcode->imm_texel_offset.u,
                    opcode->imm_texel_offset.v,
                    opcode->imm_texel_offset.w);

      texoffset.File = offset_src.File;
      texoffset.Index = offset_src.Index;
      texoffset.SwizzleX = offset_src.SwizzleX;
      texoffset.SwizzleY = offset_src.SwizzleY;
      texoffset.SwizzleZ = offset_src.SwizzleZ;
      num_offsets = 1;
   }

   /* 偏移走 TGSI TexOffsets：寄存器偏移已在上面抄进临时寄存器，tgsi_to_nir
    * 再把它变成 nir_tex_src_offset 的寄存器值。 */
   ureg_tex_insn(ureg, tgsi_opcode, &dst, 1, instruction_target,
                 &texoffset, num_offsets, srcreg, num_src);

   if (!ureg_dst_is_undef(offset_tmp))
      ureg_release_temporary(ureg, offset_tmp);
}

/* bufinfo dst, t# / u#：
 *   - 有类型缓冲 SRV：缓冲 SRV 是 TGSI 采样视图，尺寸用 SVIEWINFO（tgsi_to_nir
 *     的 nir_texop_txs）取；panfrost 对 PIPE_BUFFER 的 txs 有专门分支
 *     （pan_cmdstream.c 的 panfrost_upload_txs_sysval），不需要缓冲图像，也不经
 *     过 RESQ。D3D 对有类型缓冲的四个分量都给元素个数（MS Learn "bufinfo
 *     (sm5 - asm)"），所以把 .x 广播到四个分量。
 *   - 原始与结构化 SRV：同一份 txs 尺寸做字节数或结构数换算，算术在
 *     ShaderTGSI_uav.c。
 *   - 原始、结构化与有类型缓冲 UAV：用缓冲图像的 RESQ。
 * 纹理 UAV 的尺寸由 resinfo 翻，D3D 的 bufinfo 也只收缓冲。 */
static void
emit_bufinfo(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   struct ureg_dst info;
   unsigned resource;

   if (opcode->src[0].base.type ==
       D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW) {
      Shader_tgsi_uav_bufinfo_uav(sx, opcode, dst);
      return;
   }

   if (opcode->src[0].base.type != D3D10_SB_OPERAND_TYPE_RESOURCE) {
      SHADER_FATAL_FMT("bufinfo on operand type %u: only buffer SRVs and buffer UAVs "
                       "are translated", (unsigned)opcode->src[0].base.type);
      return;
   }

   resource = opcode->src[0].base.index[0].imm;
   if (resource >= SHADER_MAX_RESOURCES) {
      SHADER_FATAL_FMT("bufinfo: resource index %u is out of range", resource);
      return;
   }

   /* 原始与结构化 SRV 走 ShaderTGSI_uav.c 的换算，有类型缓冲走下面的 SVIEWINFO。 */
   if (Shader_tgsi_uav_bufinfo_srv(sx, dst, resource))
      return;

   if (sx->resources[resource].target != TGSI_TEXTURE_BUFFER) {
      SHADER_FATAL_FMT("bufinfo on resource %u: only buffers are translated "
                       "yet (texture target %u)", resource,
                       sx->resources[resource].target);
      return;
   }

   if (ureg_dst_is_undef(dst))
      return;

   info = ureg_DECL_temporary(ureg);
   ureg_SVIEWINFO(ureg, info, ureg_imm1u(ureg, 0), sx->sv[resource]);
   ureg_MOV(ureg, dst, ureg_scalar(ureg_src(info), TGSI_SWIZZLE_X));
   ureg_release_temporary(ureg, info);
}

/* 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。
 *
 * D3D 的 firstbithigh / firstbithigh(int) 从最高位数起（0 = 第 31 位），
 * TGSI 的 UMSB / IMSB 从最低位数起，且无位可数时返回 0xffffffff。换算：
 * adjusted = 31 - msb（unsigned 回绕），msb 为 0xffffffff 时结果仍是
 * 0xffffffff，不参与减法。 */
static void
expand_firstbit_hi(struct Shader_xlate *sx,
                   const struct Shader_opcode *opcode, bool is_signed)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst raw, adjusted, no_bits;
   struct ureg_src src = Shader_tgsi_translate_src(
      sx, &opcode->src[0], is_signed ? OF_INT : OF_UINT);
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);

   /* 临时寄存器在 null 目的判断之后申请：提前返回时不留下没交还的寄存器。 */
   if (ureg_dst_is_undef(dst))
      return;
   raw = ureg_DECL_temporary(ureg);
   adjusted = ureg_DECL_temporary(ureg);
   no_bits = ureg_DECL_temporary(ureg);

   if (is_signed)
      ureg_IMSB(ureg, raw, src);
   else
      ureg_UMSB(ureg, raw, src);

   ureg_INEG(ureg, adjusted, ureg_src(raw));
   ureg_UADD(ureg, adjusted, ureg_src(adjusted), ureg_imm1u(ureg, 31));
   ureg_USEQ(ureg, no_bits, ureg_src(raw), ureg_imm1u(ureg, 0xffffffff));
   ureg_UCMP(ureg, dst, ureg_src(no_bits),
             ureg_imm1u(ureg, 0xffffffff), ureg_src(adjusted));

   ureg_release_temporary(ureg, raw);
   ureg_release_temporary(ureg, adjusted);
   ureg_release_temporary(ureg, no_bits);
}

/* 位宽夹到 min(位宽, 32 - 偏移)。D3D 对位宽 + 偏移 ≥ 32 有定义：ibfe 与
 * ubfe 把 src 右移偏移位（取到最高位为止），bfi 的掩码截在第 31 位
 *（D3D11 功能规范 22.11.2 bfi、22.11.6 ibfe、22.11.11 ubfe）。TGSI 的
 * IBFE / UBFE / BFI 落成 NIR 的 ibitfield_extract / ubitfield_extract /
 * bitfield_insert，位宽 + 偏移超过 32 的结果未定义。夹过之后两边一致：
 * 位宽 0 仍是 0，位宽 + 偏移 < 32 时不变，否则恰好取到第 31 位。 */
static void
sm5_clamp_bitfield_width(struct ureg_program *ureg, struct ureg_dst width,
                         struct ureg_dst offset)
{
   struct ureg_dst room = ureg_DECL_temporary(ureg);

   ureg_INEG(ureg, room, ureg_src(offset));
   ureg_UADD(ureg, room, ureg_src(room), ureg_imm1u(ureg, 32));
   ureg_UMIN(ureg, width, ureg_src(width), ureg_src(room));
   ureg_release_temporary(ureg, room);
}

/* 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。
 * D3D 只取位宽与偏移的低 5 位；TGSI 的 UBFE / IBFE 在位宽为 0 时给 0。
 * 位宽 + 偏移 ≥ 32 时按 sm5_clamp_bitfield_width 夹位宽。 */
static void
emit_bfe(struct Shader_xlate *sx, const struct Shader_opcode *opcode,
         bool is_signed)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst width, offset;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   struct ureg_src src[3];

   if (ureg_dst_is_undef(dst))
      return;
   width = ureg_DECL_temporary(ureg);
   offset = ureg_DECL_temporary(ureg);

   ureg_AND(ureg, width,
            Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT),
            ureg_imm1u(ureg, 31));
   ureg_AND(ureg, offset,
            Shader_tgsi_translate_src(sx, &opcode->src[1], OF_UINT),
            ureg_imm1u(ureg, 31));
   sm5_clamp_bitfield_width(ureg, width, offset);

   src[0] = Shader_tgsi_translate_src(sx, &opcode->src[2],
                                      is_signed ? OF_INT : OF_UINT);
   src[1] = ureg_src(offset);
   src[2] = ureg_src(width);
   ureg_insn(ureg, is_signed ? TGSI_OPCODE_IBFE : TGSI_OPCODE_UBFE,
             &dst, 1, src, 3, 0);

   ureg_release_temporary(ureg, width);
   ureg_release_temporary(ureg, offset);
}

/* 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。
 * D3D 的 bfi 操作数顺序是位宽、偏移、插入值、底值；TGSI 的 BFI 是底值、
 * 插入值、偏移、位宽。位宽为 0 时掩码为 0，结果是底值（D3D 同样）。
 * 位宽 + 偏移 ≥ 32 时按 sm5_clamp_bitfield_width 夹位宽。 */
static void
emit_bfi(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst width, offset;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);

   if (ureg_dst_is_undef(dst))
      return;
   width = ureg_DECL_temporary(ureg);
   offset = ureg_DECL_temporary(ureg);

   ureg_AND(ureg, width,
            Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT),
            ureg_imm1u(ureg, 31));
   ureg_AND(ureg, offset,
            Shader_tgsi_translate_src(sx, &opcode->src[1], OF_UINT),
            ureg_imm1u(ureg, 31));
   sm5_clamp_bitfield_width(ureg, width, offset);
   ureg_BFI(ureg, dst,
            Shader_tgsi_translate_src(sx, &opcode->src[3], OF_UINT),
            Shader_tgsi_translate_src(sx, &opcode->src[2], OF_UINT),
            ureg_src(offset), ureg_src(width));

   ureg_release_temporary(ureg, width);
   ureg_release_temporary(ureg, offset);
}

/* 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。
 * cond 非 0 时两个目的交换写入；源先抄进临时寄存器，目的与源同寄存器时
 * 后一条 UCMP 仍读到原值。 */
static void
emit_swapc(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst src1_tmp, src2_tmp;
   struct ureg_src cond =
      Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);
   struct ureg_src src1 =
      Shader_tgsi_translate_src(sx, &opcode->src[1], OF_UINT);
   struct ureg_src src2 =
      Shader_tgsi_translate_src(sx, &opcode->src[2], OF_UINT);
   struct ureg_dst dst0 = sm5_dst_operand(sx, opcode, 0);
   struct ureg_dst dst1 = sm5_dst_operand(sx, opcode, 1);

   if (ureg_dst_is_undef(dst0) && ureg_dst_is_undef(dst1))
      return;
   src1_tmp = ureg_DECL_temporary(ureg);
   src2_tmp = ureg_DECL_temporary(ureg);

   ureg_MOV(ureg, src1_tmp, src1);
   ureg_MOV(ureg, src2_tmp, src2);

   if (!ureg_dst_is_undef(dst0))
      ureg_UCMP(ureg, dst0, cond, ureg_src(src2_tmp), ureg_src(src1_tmp));
   if (!ureg_dst_is_undef(dst1))
      ureg_UCMP(ureg, dst1, cond, ureg_src(src1_tmp), ureg_src(src2_tmp));

   ureg_release_temporary(ureg, src1_tmp);
   ureg_release_temporary(ureg, src2_tmp);
}

/* D3D 的 uaddc 给和与进位（0 或 1）。TGSI 没有带进位的加法，virtio-win-mesa
 * 也没有这条指令的翻译，这里自写：
 * 和用 UADD，进位是“和小于被加数”的无符号比较，再折成 0/1。 */
static void
emit_uaddc(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst sum, carry;
   struct ureg_src a =
      Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);
   struct ureg_src b =
      Shader_tgsi_translate_src(sx, &opcode->src[1], OF_UINT);
   struct ureg_dst dst0 = sm5_dst_operand(sx, opcode, 0);
   struct ureg_dst dst1 = sm5_dst_operand(sx, opcode, 1);

   if (ureg_dst_is_undef(dst0) && ureg_dst_is_undef(dst1))
      return;
   sum = ureg_DECL_temporary(ureg);
   carry = ureg_DECL_temporary(ureg);

   ureg_UADD(ureg, sum, a, b);
   ureg_USLT(ureg, carry, ureg_src(sum), a);
   if (!ureg_dst_is_undef(dst0))
      ureg_MOV(ureg, dst0, ureg_src(sum));
   if (!ureg_dst_is_undef(dst1))
      ureg_UCMP(ureg, dst1, ureg_src(carry),
                ureg_imm1u(ureg, 1), ureg_imm1u(ureg, 0));

   ureg_release_temporary(ureg, sum);
   ureg_release_temporary(ureg, carry);
}

/* D3D 的 usubb 给差与借位（0 或 1）。ref/virtio-win-mesa 没有这条指令的
 * 翻译，这里自写：差用 UADD(a, -b) 算（模 2^32 与减法相同），借位是
 * “a 小于 b”的无符号比较，再折成 0/1。 */
static void
emit_usubb(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst diff, borrow, neg_b;
   struct ureg_src a =
      Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);
   struct ureg_src b =
      Shader_tgsi_translate_src(sx, &opcode->src[1], OF_UINT);
   struct ureg_dst dst0 = sm5_dst_operand(sx, opcode, 0);
   struct ureg_dst dst1 = sm5_dst_operand(sx, opcode, 1);

   if (ureg_dst_is_undef(dst0) && ureg_dst_is_undef(dst1))
      return;
   diff = ureg_DECL_temporary(ureg);
   borrow = ureg_DECL_temporary(ureg);
   neg_b = ureg_DECL_temporary(ureg);

   ureg_INEG(ureg, neg_b, b);
   ureg_UADD(ureg, diff, a, ureg_src(neg_b));
   ureg_USLT(ureg, borrow, a, b);
   if (!ureg_dst_is_undef(dst0))
      ureg_MOV(ureg, dst0, ureg_src(diff));
   if (!ureg_dst_is_undef(dst1))
      ureg_UCMP(ureg, dst1, ureg_src(borrow),
                ureg_imm1u(ureg, 1), ureg_imm1u(ureg, 0));

   ureg_release_temporary(ureg, diff);
   ureg_release_temporary(ureg, borrow);
   ureg_release_temporary(ureg, neg_b);
}

/* 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。
 *
 * D3D 的 rcp 按分量取倒数，TGSI 的 RCP 是标量指令；先把源抄进临时寄存器，
 * 再逐个分量发 RCP，目的写掩码为空的份不发。 */
static void
emit_rcp(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   static const unsigned char swizzle[4] = {
      TGSI_SWIZZLE_X, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_W};
   static const unsigned writemask[4] = {
      TGSI_WRITEMASK_X, TGSI_WRITEMASK_Y,
      TGSI_WRITEMASK_Z, TGSI_WRITEMASK_W};
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst tmp;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   struct ureg_src src =
      Shader_tgsi_translate_src(sx, &opcode->src[0], OF_FLOAT);

   if (ureg_dst_is_undef(dst))
      return;
   tmp = ureg_DECL_temporary(ureg);

   ureg_MOV(ureg, tmp, src);
   src = ureg_src(tmp);

   for (unsigned i = 0; i < 4; i++) {
      struct ureg_dst scalar_dst = ureg_writemask(dst, writemask[i]);

      if (scalar_dst.WriteMask != TGSI_WRITEMASK_NONE)
         ureg_RCP(ureg, scalar_dst, ureg_scalar(src, swizzle[i]));
   }

   ureg_release_temporary(ureg, tmp);
}

/* 按 ref/virtio-win-mesa 的 ShaderTGSI.c 的位拆分重写。
 *
 * D3D 的 f16tof32 是加宽的数值转换：次正规数转成正规的 float，Inf 与 NaN
 * 原样保留，所以不能只按指数加偏移了事。ref 的实现只在正规范围成立，指数
 * 31 会溢出到 32 位以上的位。这里改为：
 *   正规：float 指数 = 半精度指数 + 112；
 *   次正规：值 = 尾数 × 2^-24，用整数运算把最高位规格化；
 *   零、Inf、NaN 单独选。
 * 源只取低 16 位，与指令定义的 LSB 16 位一致。 */
static void
expand_f16tof32(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   /* 半精度位布局：符号 1 位、指数 5 位、尾数 10 位。 */
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst half, sign, exp, mant, mant_bits, normal, denorm, msb;
   struct ureg_dst shift, bits, special, pred;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   struct ureg_src src =
      Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);

   if (ureg_dst_is_undef(dst))
      return;
   half = ureg_DECL_temporary(ureg);
   sign = ureg_DECL_temporary(ureg);
   exp = ureg_DECL_temporary(ureg);
   mant = ureg_DECL_temporary(ureg);
   mant_bits = ureg_DECL_temporary(ureg);
   normal = ureg_DECL_temporary(ureg);
   denorm = ureg_DECL_temporary(ureg);
   msb = ureg_DECL_temporary(ureg);
   shift = ureg_DECL_temporary(ureg);
   bits = ureg_DECL_temporary(ureg);
   special = ureg_DECL_temporary(ureg);
   pred = ureg_DECL_temporary(ureg);

   ureg_AND(ureg, half, src, ureg_imm1u(ureg, 0xffff));
   ureg_AND(ureg, sign, ureg_src(half), ureg_imm1u(ureg, 0x8000));
   ureg_SHL(ureg, sign, ureg_src(sign), ureg_imm1u(ureg, 16));
   ureg_USHR(ureg, exp, ureg_src(half), ureg_imm1u(ureg, 10));
   ureg_AND(ureg, exp, ureg_src(exp), ureg_imm1u(ureg, 0x1f));
   ureg_AND(ureg, mant, ureg_src(half), ureg_imm1u(ureg, 0x3ff));
   ureg_SHL(ureg, mant_bits, ureg_src(mant), ureg_imm1u(ureg, 13));

   /* 正规数。 */
   ureg_UADD(ureg, normal, ureg_src(exp), ureg_imm1u(ureg, 112));
   ureg_SHL(ureg, normal, ureg_src(normal), ureg_imm1u(ureg, 23));
   ureg_OR(ureg, normal, ureg_src(normal), ureg_src(sign));
   ureg_OR(ureg, normal, ureg_src(normal), ureg_src(mant_bits));

   /* 次正规数：先把尾数的最高位移到 bit 23，指数按 127 - 24 + msb 填。 */
   ureg_UMSB(ureg, msb, ureg_src(mant));
   ureg_INEG(ureg, shift, ureg_src(msb));
   ureg_UADD(ureg, shift, ureg_src(shift), ureg_imm1u(ureg, 23));
   ureg_SHL(ureg, denorm, ureg_src(mant), ureg_src(shift));
   ureg_AND(ureg, denorm, ureg_src(denorm), ureg_imm1u(ureg, 0x7fffff));
   ureg_UADD(ureg, bits, ureg_src(msb), ureg_imm1u(ureg, 103));
   ureg_SHL(ureg, bits, ureg_src(bits), ureg_imm1u(ureg, 23));
   ureg_OR(ureg, denorm, ureg_src(denorm), ureg_src(bits));
   ureg_OR(ureg, denorm, ureg_src(denorm), ureg_src(sign));

   /* 指数 0：尾数 0 是 ±0，否则取次正规数。 */
   ureg_USEQ(ureg, pred, ureg_src(mant), ureg_imm1u(ureg, 0));
   ureg_UCMP(ureg, special, ureg_src(pred), ureg_src(sign),
             ureg_src(denorm));
   ureg_USEQ(ureg, pred, ureg_src(exp), ureg_imm1u(ureg, 0));
   ureg_UCMP(ureg, normal, ureg_src(pred), ureg_src(special),
             ureg_src(normal));

   /* 指数 31：尾数 0 是 ±Inf，否则 NaN（保留尾数，置静默位）。 */
   ureg_OR(ureg, special, ureg_src(sign), ureg_imm1u(ureg, 0x7f800000));
   ureg_OR(ureg, bits, ureg_src(sign), ureg_imm1u(ureg, 0x7fc00000));
   ureg_OR(ureg, bits, ureg_src(bits), ureg_src(mant_bits));
   ureg_USEQ(ureg, pred, ureg_src(mant), ureg_imm1u(ureg, 0));
   ureg_UCMP(ureg, bits, ureg_src(pred), ureg_src(special), ureg_src(bits));
   ureg_USEQ(ureg, pred, ureg_src(exp), ureg_imm1u(ureg, 31));
   ureg_UCMP(ureg, normal, ureg_src(pred), ureg_src(bits), ureg_src(normal));

   ureg_MOV(ureg, dst, ureg_src(normal));

   ureg_release_temporary(ureg, half);
   ureg_release_temporary(ureg, sign);
   ureg_release_temporary(ureg, exp);
   ureg_release_temporary(ureg, mant);
   ureg_release_temporary(ureg, mant_bits);
   ureg_release_temporary(ureg, normal);
   ureg_release_temporary(ureg, denorm);
   ureg_release_temporary(ureg, msb);
   ureg_release_temporary(ureg, shift);
   ureg_release_temporary(ureg, bits);
   ureg_release_temporary(ureg, special);
   ureg_release_temporary(ureg, pred);
}

/* 按 ref/virtio-win-mesa 的 ShaderTGSI.c 的位拆分重写。
 *
 * D3D 的 f32tof16 是数据转换，按“高精度转低精度”的规则向零舍入：尾数直接
 * 截掉低 13 位，f16 的次正规数被冲刷成 ±0，超出 f16 范围给 ±Inf（D3D 允许
 * ±Inf 或 ±MAX_FLOAT16）。ref 的实现只在正规范围成立，没有处理指数 31，
 * 结果的高位还会带出垃圾。这里补齐：Inf 给 ±Inf，NaN 给静默 NaN，其余按
 * 截断算，结果只写低 16 位。 */
static void
expand_f32tof16(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst raw, sign, exp, mant, frac, out, special, pred;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   struct ureg_src src =
      Shader_tgsi_translate_src(sx, &opcode->src[0], OF_FLOAT);

   if (ureg_dst_is_undef(dst))
      return;
   raw = ureg_DECL_temporary(ureg);
   sign = ureg_DECL_temporary(ureg);
   exp = ureg_DECL_temporary(ureg);
   mant = ureg_DECL_temporary(ureg);
   frac = ureg_DECL_temporary(ureg);
   out = ureg_DECL_temporary(ureg);
   special = ureg_DECL_temporary(ureg);
   pred = ureg_DECL_temporary(ureg);

   /* 源按 float 翻译，进临时寄存器后按位取符号、指数、尾数。 */
   ureg_MOV(ureg, raw, src);
   ureg_USHR(ureg, sign, ureg_src(raw), ureg_imm1u(ureg, 16));
   ureg_AND(ureg, sign, ureg_src(sign), ureg_imm1u(ureg, 0x8000));
   ureg_USHR(ureg, exp, ureg_src(raw), ureg_imm1u(ureg, 23));
   ureg_AND(ureg, exp, ureg_src(exp), ureg_imm1u(ureg, 0xff));
   ureg_USHR(ureg, mant, ureg_src(raw), ureg_imm1u(ureg, 13));
   ureg_AND(ureg, mant, ureg_src(mant), ureg_imm1u(ureg, 0x3ff));

   /* 正规范围：float 指数 113..142 对应 f16 指数 1..30。 */
   ureg_UADD(ureg, out, ureg_src(exp), ureg_imm1u(ureg, 0xffffff90));
   ureg_SHL(ureg, out, ureg_src(out), ureg_imm1u(ureg, 10));
   ureg_OR(ureg, out, ureg_src(out), ureg_src(sign));
   ureg_OR(ureg, out, ureg_src(out), ureg_src(mant));

   /* 太小：向零舍入成 ±0。 */
   ureg_USLT(ureg, pred, ureg_src(exp), ureg_imm1u(ureg, 113));
   ureg_UCMP(ureg, out, ureg_src(pred), ureg_src(sign), ureg_src(out));

   /* 溢出：给 ±Inf。 */
   ureg_OR(ureg, special, ureg_src(sign), ureg_imm1u(ureg, 0x7c00));
   ureg_USLT(ureg, pred, ureg_imm1u(ureg, 142), ureg_src(exp));
   ureg_UCMP(ureg, out, ureg_src(pred), ureg_src(special), ureg_src(out));

   /* 指数 31：尾数 0 是 ±Inf，否则静默 NaN。 */
   ureg_AND(ureg, frac, ureg_src(raw), ureg_imm1u(ureg, 0x7fffff));
   ureg_OR(ureg, mant, ureg_src(sign), ureg_imm1u(ureg, 0x7e00));
   ureg_USEQ(ureg, pred, ureg_src(frac), ureg_imm1u(ureg, 0));
   ureg_UCMP(ureg, special, ureg_src(pred), ureg_src(special),
             ureg_src(mant));
   ureg_USEQ(ureg, pred, ureg_src(exp), ureg_imm1u(ureg, 255));
   ureg_UCMP(ureg, out, ureg_src(pred), ureg_src(special), ureg_src(out));

   ureg_MOV(ureg, dst, ureg_src(out));

   ureg_release_temporary(ureg, raw);
   ureg_release_temporary(ureg, sign);
   ureg_release_temporary(ureg, exp);
   ureg_release_temporary(ureg, mant);
   ureg_release_temporary(ureg, frac);
   ureg_release_temporary(ureg, out);
   ureg_release_temporary(ureg, special);
   ureg_release_temporary(ureg, pred);
}

/* D3D 字节码的 msad（11.1）逐分量运算：目的第 c 个分量只看三个源的第 c 个
 * 分量，把参考值与源值各拆成 4 个字节，同位置的字节求绝对差，参考字节为 0
 * 的那一项不计（D3D 文档的 masked），4 项相加再加累计值。
 * HLSL 的 msad4(reference, source.xy, accum) 是另一层语义：源是 8 个字节，
 * 第 c 个分量取第 c..c+3 个字节。fxc 先用移位与加法把 source.xy 拼成 4 个
 * 32 位的窗口、把参考值复制到 4 个分量，再发一条逐分量的 msad。翻译层若再
 * 按 8 字节取源，等于把窗口又错开一次，第 1 到 3 个分量全错。
 * TGSI 没有对应的指令，这里按字节展开成 4 个分量一起算的整数运算：取字节、
 * 最大值减最小值求绝对差、按参考字节的掩码清零、累加；一条 msad 约 40 条
 * TGSI。结果先放临时寄存器，最后一次写目的：fxc 常让目的与参考值同寄存器
 * （msad r1.xyzw, r1.xxxx, ...），逐分量写目的会改掉后面分量要读的参考值。 */
static void
emit_msad(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   struct ureg_src ref =
      Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);
   struct ureg_src src =
      Shader_tgsi_translate_src(sx, &opcode->src[1], OF_UINT);
   struct ureg_src accum =
      Shader_tgsi_translate_src(sx, &opcode->src[2], OF_UINT);
   struct ureg_dst sum, ref_byte, src_byte, hi, lo, mask;

   if (ureg_dst_is_undef(dst))
      return;

   sum = ureg_DECL_temporary(ureg);
   ref_byte = ureg_DECL_temporary(ureg);
   src_byte = ureg_DECL_temporary(ureg);
   hi = ureg_DECL_temporary(ureg);
   lo = ureg_DECL_temporary(ureg);
   mask = ureg_DECL_temporary(ureg);

   ureg_MOV(ureg, sum, accum);
   for (unsigned j = 0; j < 4; j++) {
      struct ureg_src shift = ureg_imm1u(ureg, 8 * j);
      struct ureg_src byte_mask = ureg_imm1u(ureg, 0xff);

      ureg_USHR(ureg, ref_byte, ref, shift);
      ureg_AND(ureg, ref_byte, ureg_src(ref_byte), byte_mask);
      ureg_USHR(ureg, src_byte, src, shift);
      ureg_AND(ureg, src_byte, ureg_src(src_byte), byte_mask);
      /* |a - b| = max(a, b) - min(a, b)，两个字节都是无符号数。 */
      ureg_UMAX(ureg, hi, ureg_src(src_byte), ureg_src(ref_byte));
      ureg_UMIN(ureg, lo, ureg_src(src_byte), ureg_src(ref_byte));
      ureg_INEG(ureg, lo, ureg_src(lo));
      ureg_UADD(ureg, hi, ureg_src(hi), ureg_src(lo));
      /* 参考字节非 0 时掩码全 1，为 0 时掩码 0，这一项不计。 */
      ureg_USNE(ureg, mask, ureg_src(ref_byte), ureg_imm1u(ureg, 0));
      ureg_AND(ureg, hi, ureg_src(hi), ureg_src(mask));
      ureg_UADD(ureg, sum, ureg_src(sum), ureg_src(hi));
   }
   ureg_MOV(ureg, dst, ureg_src(sum));

   ureg_release_temporary(ureg, sum);
   ureg_release_temporary(ureg, ref_byte);
   ureg_release_temporary(ureg, src_byte);
   ureg_release_temporary(ureg, hi);
   ureg_release_temporary(ureg, lo);
   ureg_release_temporary(ureg, mask);
}

/* 双精度指令一律回错：Mali-G610 没有 FP64，翻译器不尝试拆成两条 32 位。
 * 原因写操作码名与编号。11.0 的 12 条与 11.1 的 7 条双精度指令都走这里。 */
static void
sm5_reject_double(const struct Shader_opcode *opcode)
{
   SHADER_FATAL_FMT("double-precision opcode %s (%u) is not supported: the "
                    "GPU has no FP64",
                    Shader_tgsi_sm5_opcode_name(opcode->type), (unsigned)opcode->type);
}

/* eval_sample_index / eval_centroid / eval_snapped 的源 0 必须是已声明的像素
 * 着色器输入寄存器。TGSI 的 INTERP_* 要的是输入寄存器的源，源上的 swizzle
 * 由 tgsi_to_nir 在插值之后应用。检查写法照 ref/virtio-win-mesa 的
 * ShaderTGSI.c。
 *
 * 源 0 可以带相对下标（v[r0.x + n]）：dcl_indexRange 同样适用于 eval* 对输入
 * 的引用 [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm
 * 16.5.1 节与 22.4.24、22.4.25]。tgsi_to_nir 的 INTERP 源不收间接寻址
 *（ttn_interp_deref 遇到间接下标即回错），PS 输入是逐寄存器的独立变量，
 * 所以带下标时对基址起的每个已声明输入各发一条 INTERP，再按下标选
 *（sm5_eval_emit）。范围取基址到最后一个已声明输入，中间的寄存器都要是普通
 * 输入寄存器，与 ShaderTGSI.c 的 translate_input_indirect 同一规则。 */
static bool
sm5_eval_input_operand(struct Shader_xlate *sx,
                       const struct Shader_opcode *opcode, bool *indexed,
                       unsigned *first, unsigned *last)
{
   const struct Shader_operand *in = &opcode->src[0].base;
   const char *name = Shader_tgsi_sm5_opcode_name(opcode->type);
   unsigned base, k;

   *indexed = false;
   if (in->type != D3D10_SB_OPERAND_TYPE_INPUT || in->index_dim != 1) {
      SHADER_FATAL_FMT("%s: source 0 is operand type %u with %u index dimensions, "
                       "not a declared pixel shader input register", name,
                       (unsigned)in->type, (unsigned)in->index_dim);
      return false;
   }

   switch (in->index[0].index_rep) {
   case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
      base = in->index[0].imm;
      if (base >= SHADER_MAX_INPUTS || !sx->inputs[base].declared ||
          sx->inputs[base].reg.File != TGSI_FILE_INPUT) {
         SHADER_FATAL_FMT("%s: source 0 v%u is not a declared pixel shader input "
                          "register", name, base);
         return false;
      }
      *first = *last = base;
      return true;
   case D3D10_SB_OPERAND_INDEX_RELATIVE:
   case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE:
      base = in->index[0].index_rep == D3D10_SB_OPERAND_INDEX_RELATIVE ?
             0 : in->index[0].imm;
      break;
   default:
      SHADER_FATAL_FMT("%s: source 0 with index representation %u is not a "
                       "declared pixel shader input register", name,
                       (unsigned)in->index[0].index_rep);
      return false;
   }

   if (base >= SHADER_MAX_INPUTS) {
      SHADER_FATAL_FMT("%s: source 0 v[r + %u] starts beyond the %u input "
                       "registers", name, base, SHADER_MAX_INPUTS);
      return false;
   }
   *last = base;
   for (k = base; k < SHADER_MAX_INPUTS; k++) {
      if (sx->inputs[k].declared)
         *last = k;
   }
   for (k = base; k <= *last; k++) {
      if (!sx->inputs[k].declared || sx->inputs[k].overloaded ||
          sx->inputs[k].reg.File != TGSI_FILE_INPUT) {
         SHADER_FATAL_FMT("%s: source 0 v[r + %u] covers v%u, which is not a "
                          "declared plain input register", name, base, k);
         return false;
      }
   }
   *indexed = true;
   *first = base;
   return true;
}

/* 发一条插值。extra 是 INTERP_SAMPLE 的采样号或 INTERP_OFFSET 的偏移
 *（num_src 为 2 时有效）。源 0 带相对下标时对 [first, last] 的每个输入各插值
 * 一次，按下标比较后选，最后按源 0 的修饰符写目的。 */
static void
sm5_eval_emit(struct Shader_xlate *sx, const struct Shader_opcode *opcode,
              unsigned tgsi_opcode, struct ureg_src extra, unsigned num_src,
              struct ureg_dst dst, bool indexed, unsigned first, unsigned last)
{
   struct ureg_program *ureg = sx->ureg;
   const struct Shader_src_operand *in = &opcode->src[0];
   struct ureg_dst index, value, result;
   struct ureg_src src[2], sel;
   unsigned base;

   src[1] = extra;
   if (!indexed) {
      src[0] = Shader_tgsi_translate_src(sx, in, OF_FLOAT);
      ureg_insn(ureg, tgsi_opcode, &dst, 1, src, num_src, 0);
      return;
   }

   base = in->base.index[0].index_rep == D3D10_SB_OPERAND_INDEX_RELATIVE ?
          0 : in->base.index[0].imm;
   index = ureg_DECL_temporary(ureg);
   value = ureg_DECL_temporary(ureg);
   result = ureg_DECL_temporary(ureg);
   ureg_UADD(ureg, ureg_writemask(index, TGSI_WRITEMASK_X),
             Shader_tgsi_relative_src(sx, &in->base.index[0].rel),
             ureg_imm1u(ureg, base));

   for (unsigned k = first; k <= last; k++) {
      src[0] = ureg_swizzle(sx->inputs[k].reg, in->swizzle[0], in->swizzle[1],
                            in->swizzle[2], in->swizzle[3]);
      ureg_insn(ureg, tgsi_opcode, k == first ? &result : &value, 1, src,
                num_src, 0);
      if (k == first)
         continue;
      ureg_USEQ(ureg, ureg_writemask(index, TGSI_WRITEMASK_Y),
                ureg_scalar(ureg_src(index), TGSI_SWIZZLE_X),
                ureg_imm1u(ureg, k));
      ureg_UCMP(ureg, result, ureg_scalar(ureg_src(index), TGSI_SWIZZLE_Y),
                ureg_src(value), ureg_src(result));
   }

   sel = ureg_src(result);
   switch (in->modifier) {
   case D3D10_SB_OPERAND_MODIFIER_NEG:
      sel = ureg_negate(sel);
      break;
   case D3D10_SB_OPERAND_MODIFIER_ABS:
      sel = ureg_abs(sel);
      break;
   case D3D10_SB_OPERAND_MODIFIER_ABSNEG:
      sel = ureg_negate(ureg_abs(sel));
      break;
   default:
      break;
   }
   ureg_MOV(ureg, dst, sel);

   ureg_release_temporary(ureg, result);
   ureg_release_temporary(ureg, value);
   ureg_release_temporary(ureg, index);
}

/* eval_centroid dst, src：按质心位置插值。TGSI 的 INTERP_CENTROID，
 * tgsi_to_nir 落成 nir_intrinsic_interp_deref_at_centroid，再经 nir_lower_io
 * 变成 load_barycentric_centroid；panfrost 的 Valhall 后端支持
 *（bifrost_compile.c、:376-377）。 */
static void
emit_eval_centroid(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   bool indexed;
   unsigned first, last;

   if (!sm5_eval_input_operand(sx, opcode, &indexed, &first, &last))
      return;
   if (ureg_dst_is_undef(dst))
      return;

   sm5_eval_emit(sx, opcode, TGSI_OPCODE_INTERP_CENTROID, ureg_src_undef(), 1,
                 dst, indexed, first, last);
}

/* eval_sample_index dst, src, sample：在指定采样位置插值。TGSI 的
 * INTERP_SAMPLE，tgsi_to_nir 落成 nir_intrinsic_interp_deref_at_sample，
 * 再变成 load_barycentric_at_sample；panfrost 把采样号放进 barycentric 的
 * 高 16 位（bifrost_compile.c）。移植自 ref/virtio-win-mesa 的
 * ShaderTGSI.c，源 1 的取数与回错按本项目的写法。 */
static void
emit_eval_sample_index(struct Shader_xlate *sx,
                       const struct Shader_opcode *opcode)
{
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   bool indexed;
   unsigned first, last;

   if (!sm5_eval_input_operand(sx, opcode, &indexed, &first, &last))
      return;
   if (ureg_dst_is_undef(dst))
      return;

   sm5_eval_emit(sx, opcode, TGSI_OPCODE_INTERP_SAMPLE,
                 ureg_scalar(Shader_tgsi_translate_src(sx, &opcode->src[1],
                                                       OF_UINT),
                             TGSI_SWIZZLE_X),
                 2, dst, indexed, first, last);
}

/* eval_snapped dst, src, offset：在像素中心加偏移处插值。
 *
 * D3D 的 offset 是 int2，单位 1/16 像素。TGSI 的 INTERP_OFFSET 的偏移是
 * float2，单位像素，相对像素中心。所以要把整数除以 16：
 *   - 立即数在翻译时直接折成 float 常量（x/16 在二进制里精确）；
 *   - 寄存器值发 I2F 再乘 1/16（0.0625 是 2 的负幂，乘除都精确）。
 * 参考实现（ref/virtio-win-mesa）没有这条指令，这里自写。
 *
 * 规范只用 U、V 两个分量的低 4 位，按 4 位有符号数解释（-8..7），其余位
 * 忽略 [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm
 * 22.4.25 eval_snapped，"Only the least significant 4 bits of the first two
 * components (U, V) of pixelOffset are used"]：立即数在翻译时按
 * ((v & 0xf) ^ 8) - 8 截，寄存器值先 IBFE(raw, 0, 4)。
 *
 * 精度边界：截出的偏移在 -8..7 内精确；panfrost 把 float 偏移换算成 8:8 定点
 *（1/256 像素，bifrost_compile.c），1/16 的整数倍正好落在该网格上，
 * 不再损失。插值本身（透视/线性）按输入声明的模式走，与
 * EvaluateAttributeAtSample 等同一条 NIR 路径。 */
static void
emit_eval_snapped(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
   struct ureg_dst scaled = ureg_dst_undef();
   struct ureg_src offset;
   bool indexed;
   unsigned first, last;

   if (!sm5_eval_input_operand(sx, opcode, &indexed, &first, &last))
      return;
   if (ureg_dst_is_undef(dst))
      return;

   if (opcode->src[1].base.type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32) {
      int u = (int)((opcode->src[1].imm[0].u32 & 0xf) ^ 8) - 8;
      int v = (int)((opcode->src[1].imm[1].u32 & 0xf) ^ 8) - 8;

      offset = ureg_imm4f(ureg, u * (1.0f / 16.0f), v * (1.0f / 16.0f),
                          0.0f, 0.0f);
   } else {
      struct ureg_src raw =
         Shader_tgsi_translate_src(sx, &opcode->src[1], OF_INT);

      scaled = ureg_DECL_temporary(ureg);
      ureg_IBFE(ureg, scaled, raw, ureg_imm1u(ureg, 0), ureg_imm1u(ureg, 4));
      ureg_I2F(ureg, scaled, ureg_src(scaled));
      ureg_MUL(ureg, scaled, ureg_src(scaled), ureg_imm1f(ureg, 1.0f / 16.0f));
      offset = ureg_src(scaled);
   }

   sm5_eval_emit(sx, opcode, TGSI_OPCODE_INTERP_OFFSET, offset, 2, dst,
                 indexed, first, last);

   if (!ureg_dst_is_undef(scaled))
      ureg_release_temporary(ureg, scaled);
}

/* -------------------------------------------------------------------------
 * 几何着色器 5.0：实例数与多流
 *
 * 实例数进 TGSI 属性 GS_INVOCATIONS，vGSInstanceID 的声明在 ShaderTGSI.c 的
 * dcl_gs_input 里落成 INVOCATIONID。三条发射、切断指令的流号直接进 TGSI 的
 * EMIT 与 ENDPRIM；多流的输出声明只是每个流各写一份 dcl_stream，输出寄存器
 * 仍按 D3D 的输出下标声明，TGSI 里没有"流"这个寄存器，流的归属由发射时的
 * 流号表达。tgsi_to_nir 按 EMIT 的流号算 active_stream_mask，poly 的几何
 * 着色器改写再按流分别计数与选光栅化流。
 *
 * 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c（实例数）与
 * :6015-6029（三条流指令）。参考实现把流号在解析时单独存进
 * opcode->specific.stream；本项目让解析器把它当普通源操作数读，这里按源 0
 * 的一维立即数下标取，少一个字段。
 * ------------------------------------------------------------------------- */

/* 流号的范围：D3D11 有 4 个输出流（d3d11.h 的 D3D11_SO_STREAM_COUNT）。 */
#define SM5_GS_STREAM_COUNT 4

/* 取流号。操作数不是流号（类型不对、不是一维立即数下标）时回错写取到的
 * 形状，不回落到 0 号流：错着发 EMIT 会把顶点写到不该去的流。 */
static bool
sm5_gs_stream(const struct Shader_opcode *opcode, unsigned *stream)
{
   const struct Shader_operand *op = &opcode->src[0].base;

   if (op->type != D3D11_SB_OPERAND_TYPE_STREAM || op->index_dim != 1 ||
       op->index[0].index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      SHADER_FATAL_FMT("%s (%u): the stream operand is operand type %u with %u "
                       "index dimensions, want a stream number (operand type %u with "
                       "one immediate index)",
                       Shader_tgsi_sm5_opcode_name(opcode->type), (unsigned)opcode->type,
                       (unsigned)op->type, (unsigned)op->index_dim,
                       (unsigned)D3D11_SB_OPERAND_TYPE_STREAM);
      return false;
   }

   if (op->index[0].imm >= SM5_GS_STREAM_COUNT) {
      SHADER_FATAL_FMT("%s (%u): stream %u does not exist, the geometry shader has "
                       "%u output streams (0..%u)",
                       Shader_tgsi_sm5_opcode_name(opcode->type), (unsigned)opcode->type,
                       op->index[0].imm, (unsigned)SM5_GS_STREAM_COUNT,
                       (unsigned)SM5_GS_STREAM_COUNT - 1);
      return false;
   }

   *stream = op->index[0].imm;
   return true;
}

/* dcl_gs_instance_count：声明的实例数进 GS_INVOCATIONS。范围 1～32
 *（d3d11.h）。0 与超出上限的值是坏输入，回错写取值。驱动按这个属性
 * 拆实例，前端不另记实例数。 */
static void
sm5_dcl_gs_instance_count(struct Shader_xlate *sx,
                          const struct Shader_opcode *opcode)
{
   const unsigned count = opcode->specific.dcl_gs_instance_count;

   if (count == 0 || count > 32) {
      SHADER_FATAL_FMT("dcl_gs_instance_count (%u) with count %u: must be 1..32 "
                       "(D3D11_GS_MAX_INSTANCE_COUNT)",
                       (unsigned)opcode->type, count);
      return;
   }

   ureg_property(sx->ureg, TGSI_PROPERTY_GS_INVOCATIONS, count);
}

/* dcl_stream：每个流各声明一份输出拓扑与输出寄存器。TGSI 没有流的声明，
 * 这里只核流号；输出寄存器本身由随后的 dcl_output 一族声明。 */
static void
sm5_dcl_stream(const struct Shader_opcode *opcode)
{
   unsigned stream;

   (void)sm5_gs_stream(opcode, &stream);
}

/* emit_stream / cut_stream / emitthencut_stream：流号原样进 TGSI 的 EMIT 与
 * ENDPRIM。输出值由前面的写输出指令准备好，与 SM4 的 emit / cut 相同。 */
static void
sm5_gs_emit_cut(struct Shader_xlate *sx,
                const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;
   unsigned stream;

   if (!sm5_gs_stream(opcode, &stream))
      return;

   if (opcode->type != DX11_SM5_OPCODE_CUT_STREAM)
      ureg_EMIT(ureg, ureg_imm1u(ureg, stream));
   if (opcode->type != DX11_SM5_OPCODE_EMIT_STREAM)
      ureg_ENDPRIM(ureg, ureg_imm1u(ureg, stream));
}

bool
Shader_tgsi_sm5_opcode(struct Shader_xlate *sx,
                       const struct Shader_opcode *opcode)
{
   struct ureg_program *ureg = sx->ureg;

   switch (opcode->type) {
   case DX10_SM5_OPCODE_COUNTBITS: {
      struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
      struct ureg_src src =
         Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);

      if (ureg_dst_is_undef(dst))
         return !dx10_shader_fatal_reason();
      ureg_POPC(ureg, dst, src);
      return !dx10_shader_fatal_reason();
   }
   case DX10_SM5_OPCODE_BFREV: {
      struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
      struct ureg_src src =
         Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);

      if (ureg_dst_is_undef(dst))
         return !dx10_shader_fatal_reason();
      ureg_BREV(ureg, dst, src);
      return !dx10_shader_fatal_reason();
   }
   case DX10_SM5_OPCODE_FIRSTBIT_LO: {
      struct ureg_dst dst = sm5_dst_operand(sx, opcode, 0);
      struct ureg_src src =
         Shader_tgsi_translate_src(sx, &opcode->src[0], OF_UINT);

      if (ureg_dst_is_undef(dst))
         return !dx10_shader_fatal_reason();
      ureg_LSB(ureg, dst, src);
      return !dx10_shader_fatal_reason();
   }
   case DX10_SM5_OPCODE_FIRSTBIT_HI:
      expand_firstbit_hi(sx, opcode, false);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_FIRSTBIT_SHI:
      expand_firstbit_hi(sx, opcode, true);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_UBFE:
      emit_bfe(sx, opcode, false);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_IBFE:
      emit_bfe(sx, opcode, true);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_BFI:
      emit_bfi(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_SWAPC:
      emit_swapc(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_UADDC:
      emit_uaddc(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_USUBB:
      emit_usubb(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_RCP:
      emit_rcp(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_F16TOF32:
      expand_f16tof32(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_F32TOF16:
      expand_f32tof16(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX11_1_SM5_OPCODE_MSAD:
      emit_msad(sx, opcode);
      return !dx10_shader_fatal_reason();

   /* 导数、gather4 的变体与 bufinfo。 */
   case DX10_SM5_OPCODE_DERIV_RTX_COARSE:
      emit_deriv(sx, opcode, true, false);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_DERIV_RTX_FINE:
      emit_deriv(sx, opcode, true, true);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_DERIV_RTY_COARSE:
      emit_deriv(sx, opcode, false, false);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_DERIV_RTY_FINE:
      emit_deriv(sx, opcode, false, true);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_GATHER4_C:
   case DX11_SM5_OPCODE_GATHER4_PO:
   case DX11_SM5_OPCODE_GATHER4_PO_C:
      emit_gather4(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_BUFINFO:
      emit_bufinfo(sx, opcode);
      return !dx10_shader_fatal_reason();

   /* 插值三条。 */
   case DX11_SM5_OPCODE_EVAL_SNAPPED:
      emit_eval_snapped(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_EVAL_SAMPLE_INDEX:
      emit_eval_sample_index(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_EVAL_CENTROID:
      emit_eval_centroid(sx, opcode);
      return !dx10_shader_fatal_reason();

   /* 接口与动态链接。 */
   case DX11_SM5_OPCODE_DCL_FUNCTION_BODY:
   case DX11_SM5_OPCODE_DCL_FUNCTION_TABLE:
   case DX11_SM5_OPCODE_DCL_INTERFACE:
   case DX11_SM5_OPCODE_INTERFACE_CALL:
      return Shader_tgsi_iface_opcode(sx, opcode);

   /* 几何着色器的实例数与多流。 */
   case DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT:
      sm5_dcl_gs_instance_count(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_DCL_STREAM:
      sm5_dcl_stream(opcode);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_EMIT_STREAM:
   case DX11_SM5_OPCODE_CUT_STREAM:
   case DX11_SM5_OPCODE_EMITTHENCUT_STREAM:
      sm5_gs_emit_cut(sx, opcode);
      return !dx10_shader_fatal_reason();

   /* 计算阶段的线程组声明与屏障。 */
   case DX10_SM5_OPCODE_DCL_THREAD_GROUP:
      Shader_tgsi_cs_dcl_thread_group(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_SYNC:
      Shader_tgsi_cs_sync(sx, opcode->specific.sync_flags);
      return !dx10_shader_fatal_reason();

   /* 组内共享内存。 */
   case DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW:
      Shader_tgsi_cs_dcl_tgsm(sx, opcode, false);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED:
      Shader_tgsi_cs_dcl_tgsm(sx, opcode, true);
      return !dx10_shader_fatal_reason();
   /* 原始与结构化访问：g#、u#、t# 共用一份（ShaderTGSI_uav.c），存储类别
    * 取自访存操作数。 */
   case DX10_SM5_OPCODE_LD_RAW:
      Shader_tgsi_mem_ld(sx, opcode, false);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_LD_STRUCTURED:
      Shader_tgsi_mem_ld(sx, opcode, true);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_STORE_RAW:
      Shader_tgsi_mem_store(sx, opcode, false);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_STORE_STRUCTURED:
      Shader_tgsi_mem_store(sx, opcode, true);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_ATOMIC_AND:
   case DX10_SM5_OPCODE_ATOMIC_OR:
   case DX10_SM5_OPCODE_ATOMIC_XOR:
   case DX10_SM5_OPCODE_ATOMIC_CMP_STORE:
   case DX10_SM5_OPCODE_ATOMIC_IADD:
   case DX10_SM5_OPCODE_ATOMIC_IMAX:
   case DX10_SM5_OPCODE_ATOMIC_IMIN:
   case DX10_SM5_OPCODE_ATOMIC_UMAX:
   case DX10_SM5_OPCODE_ATOMIC_UMIN:
   case DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC:
   case DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME:
   case DX10_SM5_OPCODE_IMM_ATOMIC_IADD:
   case DX10_SM5_OPCODE_IMM_ATOMIC_AND:
   case DX10_SM5_OPCODE_IMM_ATOMIC_OR:
   case DX10_SM5_OPCODE_IMM_ATOMIC_XOR:
   case DX10_SM5_OPCODE_IMM_ATOMIC_EXCH:
   case DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH:
   case DX10_SM5_OPCODE_IMM_ATOMIC_IMAX:
   case DX10_SM5_OPCODE_IMM_ATOMIC_IMIN:
   case DX10_SM5_OPCODE_IMM_ATOMIC_UMAX:
   case DX10_SM5_OPCODE_IMM_ATOMIC_UMIN:
      /* g# 与 u# 的原子、追加与消耗计数器共用一个入口。 */
      Shader_tgsi_mem_atomic(sx, opcode);
      return !dx10_shader_fatal_reason();

   /* 可读写资源的声明与只读访问。 */
   case DX10_SM5_OPCODE_DCL_RESOURCE_RAW:
      Shader_tgsi_uav_dcl_resource(sx, opcode, false);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED:
      Shader_tgsi_uav_dcl_resource(sx, opcode, true);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED:
      Shader_tgsi_uav_dcl_uav(sx, opcode, true, false);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_DCL_UAV_RAW:
      Shader_tgsi_uav_dcl_uav(sx, opcode, false, false);
      return !dx10_shader_fatal_reason();
   case DX10_SM5_OPCODE_DCL_UAV_STRUCTURED:
      Shader_tgsi_uav_dcl_uav(sx, opcode, false, true);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_LD_UAV_TYPED:
      Shader_tgsi_uav_ld_typed(sx, opcode);
      return !dx10_shader_fatal_reason();
   case DX11_SM5_OPCODE_STORE_UAV_TYPED:
      Shader_tgsi_uav_store_typed(sx, opcode);
      return !dx10_shader_fatal_reason();

   /* 双精度一律回错，原因含操作码名与编号。 */
   case DX11_SM5_OPCODE_DADD:
   case DX11_SM5_OPCODE_DMAX:
   case DX11_SM5_OPCODE_DMIN:
   case DX11_SM5_OPCODE_DMUL:
   case DX11_SM5_OPCODE_DEQ:
   case DX11_SM5_OPCODE_DGE:
   case DX11_SM5_OPCODE_DLT:
   case DX11_SM5_OPCODE_DNE:
   case DX11_SM5_OPCODE_DMOV:
   case DX11_SM5_OPCODE_DMOVC:
   case DX11_SM5_OPCODE_DTOF:
   case DX11_SM5_OPCODE_FTOD:
   case DX11_1_SM5_OPCODE_DDIV:
   case DX11_1_SM5_OPCODE_DFMA:
   case DX11_1_SM5_OPCODE_DRCP:
   case DX11_1_SM5_OPCODE_DTOI:
   case DX11_1_SM5_OPCODE_DTOU:
   case DX11_1_SM5_OPCODE_ITOD:
   case DX11_1_SM5_OPCODE_UTOD:
      sm5_reject_double(opcode);
      return false;
   default:
      break;
   }

   sm5_reject_not_dispatched(opcode);
   return false;
}

