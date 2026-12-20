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
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * ShaderTGSI.c --
 *    Functions for translating shaders.
 */

#include "Debug.h"
#include "ShaderParse.h"
#include "ShaderTGSI.h"
#include "ShaderTGSI_priv.h"

#include <stdarg.h>
#include <stdio.h>

#include "pipe/p_state.h"
#include "tgsi/tgsi_ureg.h"
#include "tgsi/tgsi_dump.h"
#include "util/bitscan.h"
#include "util/macros.h"
#include "util/u_memory.h"

#include "ShaderDump.h"


/* enum dx10_opcode_format 在 ShaderTGSI_priv.h 中定义，SM5 翻译
 * 文件调用下面导出的操作数翻译入口时要用同一个格式枚举。 */

struct dx10_opcode_xlate {
   D3D10_SB_OPCODE_TYPE type;
   enum dx10_opcode_format format;
   uint tgsi_opcode;
};

/* Opcodes that we have not even attempted to implement:
 */
#define TGSI_LOG_UNSUPPORTED TGSI_OPCODE_LAST

/* Opcodes which do not translate directly to a TGSI opcode, but which
 * have at least a partial implemention coded below:
 */
#define TGSI_EXPAND          (TGSI_OPCODE_LAST+1)

static struct dx10_opcode_xlate opcode_xlate[D3D10_SB_NUM_OPCODES] = {
   {D3D10_SB_OPCODE_ADD,                              OF_FLOAT, TGSI_OPCODE_ADD},
   {D3D10_SB_OPCODE_AND,                              OF_UINT,  TGSI_OPCODE_AND},
   {D3D10_SB_OPCODE_BREAK,                            OF_FLOAT, TGSI_OPCODE_BRK},
   {D3D10_SB_OPCODE_BREAKC,                           OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_CALL,                             OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_CALLC,                            OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_CASE,                             OF_UINT,  TGSI_OPCODE_CASE},
   {D3D10_SB_OPCODE_CONTINUE,                         OF_FLOAT, TGSI_OPCODE_CONT},
   {D3D10_SB_OPCODE_CONTINUEC,                        OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_CUT,                              OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DEFAULT,                          OF_FLOAT, TGSI_OPCODE_DEFAULT},
   {D3D10_SB_OPCODE_DERIV_RTX,                        OF_FLOAT, TGSI_OPCODE_DDX},
   {D3D10_SB_OPCODE_DERIV_RTY,                        OF_FLOAT, TGSI_OPCODE_DDY},
   {D3D10_SB_OPCODE_DISCARD,                          OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_DIV,                              OF_FLOAT, TGSI_OPCODE_DIV},
   {D3D10_SB_OPCODE_DP2,                              OF_FLOAT, TGSI_OPCODE_DP2},
   {D3D10_SB_OPCODE_DP3,                              OF_FLOAT, TGSI_OPCODE_DP3},
   {D3D10_SB_OPCODE_DP4,                              OF_FLOAT, TGSI_OPCODE_DP4},
   {D3D10_SB_OPCODE_ELSE,                             OF_FLOAT, TGSI_OPCODE_ELSE},
   {D3D10_SB_OPCODE_EMIT,                             OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_EMITTHENCUT,                      OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_ENDIF,                            OF_FLOAT, TGSI_OPCODE_ENDIF},
   {D3D10_SB_OPCODE_ENDLOOP,                          OF_FLOAT, TGSI_OPCODE_ENDLOOP},
   {D3D10_SB_OPCODE_ENDSWITCH,                        OF_FLOAT, TGSI_OPCODE_ENDSWITCH},
   {D3D10_SB_OPCODE_EQ,                               OF_FLOAT, TGSI_OPCODE_FSEQ},
   {D3D10_SB_OPCODE_EXP,                              OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_FRC,                              OF_FLOAT, TGSI_OPCODE_FRC},
   {D3D10_SB_OPCODE_FTOI,                             OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_FTOU,                             OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_GE,                               OF_FLOAT, TGSI_OPCODE_FSGE},
   {D3D10_SB_OPCODE_IADD,                             OF_INT,   TGSI_OPCODE_UADD},
   {D3D10_SB_OPCODE_IF,                               OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_IEQ,                              OF_INT,   TGSI_OPCODE_USEQ},
   {D3D10_SB_OPCODE_IGE,                              OF_INT,   TGSI_OPCODE_ISGE},
   {D3D10_SB_OPCODE_ILT,                              OF_INT,   TGSI_OPCODE_ISLT},
   {D3D10_SB_OPCODE_IMAD,                             OF_INT,   TGSI_OPCODE_UMAD},
   {D3D10_SB_OPCODE_IMAX,                             OF_INT,   TGSI_OPCODE_IMAX},
   {D3D10_SB_OPCODE_IMIN,                             OF_INT,   TGSI_OPCODE_IMIN},
   {D3D10_SB_OPCODE_IMUL,                             OF_INT,   TGSI_EXPAND},
   {D3D10_SB_OPCODE_INE,                              OF_INT,   TGSI_OPCODE_USNE},
   {D3D10_SB_OPCODE_INEG,                             OF_INT,   TGSI_OPCODE_INEG},
   {D3D10_SB_OPCODE_ISHL,                             OF_INT,   TGSI_OPCODE_SHL},
   {D3D10_SB_OPCODE_ISHR,                             OF_INT,   TGSI_OPCODE_ISHR},
   {D3D10_SB_OPCODE_ITOF,                             OF_INT,   TGSI_OPCODE_I2F},
   {D3D10_SB_OPCODE_LABEL,                            OF_INT,   TGSI_EXPAND},
   {D3D10_SB_OPCODE_LD,                               OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_LD_MS,                            OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_LOG,                              OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_LOOP,                             OF_FLOAT, TGSI_OPCODE_BGNLOOP},
   {D3D10_SB_OPCODE_LT,                               OF_FLOAT, TGSI_OPCODE_FSLT},
   {D3D10_SB_OPCODE_MAD,                              OF_FLOAT, TGSI_OPCODE_MAD},
   {D3D10_SB_OPCODE_MIN,                              OF_FLOAT, TGSI_OPCODE_MIN},
   {D3D10_SB_OPCODE_MAX,                              OF_FLOAT, TGSI_OPCODE_MAX},
   {D3D10_SB_OPCODE_CUSTOMDATA,                       OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_MOV,                              OF_UINT,  TGSI_OPCODE_MOV},
   {D3D10_SB_OPCODE_MOVC,                             OF_UINT,  TGSI_OPCODE_UCMP},
   {D3D10_SB_OPCODE_MUL,                              OF_FLOAT, TGSI_OPCODE_MUL},
   {D3D10_SB_OPCODE_NE,                               OF_FLOAT, TGSI_OPCODE_FSNE},
   {D3D10_SB_OPCODE_NOP,                              OF_FLOAT, TGSI_OPCODE_NOP},
   {D3D10_SB_OPCODE_NOT,                              OF_UINT,  TGSI_OPCODE_NOT},
   {D3D10_SB_OPCODE_OR,                               OF_UINT,  TGSI_OPCODE_OR},
   {D3D10_SB_OPCODE_RESINFO,                          OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_RET,                              OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_RETC,                             OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_ROUND_NE,                         OF_FLOAT, TGSI_OPCODE_ROUND},
   {D3D10_SB_OPCODE_ROUND_NI,                         OF_FLOAT, TGSI_OPCODE_FLR},
   {D3D10_SB_OPCODE_ROUND_PI,                         OF_FLOAT, TGSI_OPCODE_CEIL},
   {D3D10_SB_OPCODE_ROUND_Z,                          OF_FLOAT, TGSI_OPCODE_TRUNC},
   {D3D10_SB_OPCODE_RSQ,                              OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_SAMPLE,                           OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_SAMPLE_C,                         OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_SAMPLE_C_LZ,                      OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_SAMPLE_L,                         OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_SAMPLE_D,                         OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_SAMPLE_B,                         OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_SQRT,                             OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_SWITCH,                           OF_UINT,  TGSI_OPCODE_SWITCH},
   {D3D10_SB_OPCODE_SINCOS,                           OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_UDIV,                             OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_ULT,                              OF_UINT,  TGSI_OPCODE_USLT},
   {D3D10_SB_OPCODE_UGE,                              OF_UINT,  TGSI_OPCODE_USGE},
   {D3D10_SB_OPCODE_UMUL,                             OF_UINT,  TGSI_EXPAND},
   {D3D10_SB_OPCODE_UMAD,                             OF_UINT,  TGSI_OPCODE_UMAD},
   {D3D10_SB_OPCODE_UMAX,                             OF_UINT,  TGSI_OPCODE_UMAX},
   {D3D10_SB_OPCODE_UMIN,                             OF_UINT,  TGSI_OPCODE_UMIN},
   {D3D10_SB_OPCODE_USHR,                             OF_UINT,  TGSI_OPCODE_USHR},
   {D3D10_SB_OPCODE_UTOF,                             OF_UINT,  TGSI_OPCODE_U2F},
   {D3D10_SB_OPCODE_XOR,                              OF_UINT,  TGSI_OPCODE_XOR},
   {D3D10_SB_OPCODE_DCL_RESOURCE,                     OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER,              OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_SAMPLER,                      OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_INDEX_RANGE,                  OF_FLOAT, TGSI_LOG_UNSUPPORTED},
   {D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY, OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_GS_INPUT_PRIMITIVE,           OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_MAX_OUTPUT_VERTEX_COUNT,      OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_INPUT,                        OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_INPUT_SGV,                    OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_INPUT_SIV,                    OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_INPUT_PS,                     OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_INPUT_PS_SGV,                 OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_INPUT_PS_SIV,                 OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_OUTPUT,                       OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_OUTPUT_SGV,                   OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_OUTPUT_SIV,                   OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_TEMPS,                        OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_INDEXABLE_TEMP,               OF_FLOAT, TGSI_EXPAND},
   {D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS,                 OF_FLOAT, TGSI_LOG_UNSUPPORTED},
   {D3D10_SB_OPCODE_RESERVED0,                        OF_FLOAT, TGSI_LOG_UNSUPPORTED},
   /* SM 4.1（FL 10_1）四条，翻法见 Shader_tgsi_translate 里的 case */
   {D3D10_1_SB_OPCODE_LOD,                            OF_FLOAT, TGSI_EXPAND},
   {D3D10_1_SB_OPCODE_GATHER4,                        OF_FLOAT, TGSI_EXPAND},
   {D3D10_1_SB_OPCODE_SAMPLE_POS,                     OF_FLOAT, TGSI_EXPAND},
   {D3D10_1_SB_OPCODE_SAMPLE_INFO,                    OF_UINT,  TGSI_EXPAND}
};

/* SHADER_MAX_* 容量、struct Shader_call / Shader_label /
 * Shader_resource / Shader_xlate 在 ShaderTGSI_priv.h 中定义，与 SM5 分派文件共用。 */

static uint
translate_interpolation(D3D10_SB_INTERPOLATION_MODE interpolation)
{
   switch (interpolation) {
   case D3D10_SB_INTERPOLATION_UNDEFINED:
      assert(0);
      return TGSI_INTERPOLATE_LINEAR;

   case D3D10_SB_INTERPOLATION_CONSTANT:
      return TGSI_INTERPOLATE_CONSTANT;
   case D3D10_SB_INTERPOLATION_LINEAR:
      return TGSI_INTERPOLATE_PERSPECTIVE;
   case D3D10_SB_INTERPOLATION_LINEAR_NOPERSPECTIVE:
      return TGSI_INTERPOLATE_LINEAR;

   /* centroid / sample（SM 4.1）的位置另由 translate_interp_location
    * 给出（ureg_DECL_fs_input_centroid），这里只给插值模式。 */
   case D3D10_SB_INTERPOLATION_LINEAR_CENTROID:
   case D3D10_SB_INTERPOLATION_LINEAR_SAMPLE: // DX10.1
      return TGSI_INTERPOLATE_PERSPECTIVE;

   case D3D10_SB_INTERPOLATION_LINEAR_NOPERSPECTIVE_CENTROID:
   case D3D10_SB_INTERPOLATION_LINEAR_NOPERSPECTIVE_SAMPLE: // DX10.1
      return TGSI_INTERPOLATE_LINEAR;
   }

   assert(0);
   return TGSI_INTERPOLATE_LINEAR;
}

/* 插值位置（只在多重采样渲染目标上有区别；tgsi_to_nir 落到
 * nir_variable 的 centroid / sample 位） */
static enum tgsi_interpolate_loc
translate_interp_location(D3D10_SB_INTERPOLATION_MODE interpolation)
{
   switch (interpolation) {
   case D3D10_SB_INTERPOLATION_LINEAR_CENTROID:
   case D3D10_SB_INTERPOLATION_LINEAR_NOPERSPECTIVE_CENTROID:
      return TGSI_INTERPOLATE_LOC_CENTROID;
   case D3D10_SB_INTERPOLATION_LINEAR_SAMPLE:
   case D3D10_SB_INTERPOLATION_LINEAR_NOPERSPECTIVE_SAMPLE:
      return TGSI_INTERPOLATE_LOC_SAMPLE;
   default:
      return TGSI_INTERPOLATE_LOC_CENTER;
   }
}

static uint
translate_system_name(D3D10_SB_NAME name)
{
   switch (name) {
   case D3D10_SB_NAME_UNDEFINED:
      assert(0);                /* should not happen */
      return TGSI_SEMANTIC_GENERIC;
   case D3D10_SB_NAME_POSITION:
      return TGSI_SEMANTIC_POSITION;
   case D3D10_SB_NAME_CLIP_DISTANCE:
   case D3D10_SB_NAME_CULL_DISTANCE:
      return TGSI_SEMANTIC_CLIPDIST;
   case D3D10_SB_NAME_PRIMITIVE_ID:
      return TGSI_SEMANTIC_PRIMID;
   case D3D10_SB_NAME_INSTANCE_ID:
      return TGSI_SEMANTIC_INSTANCEID;
   case D3D10_SB_NAME_VERTEX_ID:
      return TGSI_SEMANTIC_VERTEXID_NOBASE;
   case D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX:
      return TGSI_SEMANTIC_VIEWPORT_INDEX;
   case D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX:
      return TGSI_SEMANTIC_LAYER;
   case D3D10_SB_NAME_IS_FRONT_FACE:
      return TGSI_SEMANTIC_FACE;
   case D3D10_SB_NAME_SAMPLE_INDEX:
      /* SV_SampleIndex（SM 4.1，PS 输入 → 逐采样着色） */
      return TGSI_SEMANTIC_SAMPLEID;
   default:
      SHADER_FATAL("unsupported system-value name");
      return TGSI_SEMANTIC_GENERIC;
   }

   assert(0);
   return TGSI_SEMANTIC_GENERIC;
}

/* DDI 签名条目的系统值名字换算。签名的 UNDEFINED 是
 * 普通控制点（GENERIC），不是错误——dcl_input_siv 的名字来自代码，到不了
 * 这里；带名字的条目走同一张表，未支持的名字同样记原因丢整条着色器。 */
uint
Shader_tgsi_translate_sig_name(D3D10_SB_NAME name)
{
   if (name == D3D10_SB_NAME_UNDEFINED)
      return TGSI_SEMANTIC_GENERIC;
   return translate_system_name(name);
}

static enum tgsi_return_type
trans_dcl_ret_type(D3D10_SB_RESOURCE_RETURN_TYPE d3drettype) {
   switch (d3drettype) {
   case D3D10_SB_RETURN_TYPE_UNORM:
      return TGSI_RETURN_TYPE_UNORM;
   case D3D10_SB_RETURN_TYPE_SNORM:
      return TGSI_RETURN_TYPE_SNORM;
   case D3D10_SB_RETURN_TYPE_SINT:
      return TGSI_RETURN_TYPE_SINT;
   case D3D10_SB_RETURN_TYPE_UINT:
      return TGSI_RETURN_TYPE_UINT;
   case D3D10_SB_RETURN_TYPE_FLOAT:
      return TGSI_RETURN_TYPE_FLOAT;
   case D3D10_SB_RETURN_TYPE_MIXED:
   default:
      LOG_UNSUPPORTED(true);
      return TGSI_RETURN_TYPE_FLOAT;
   }
}

static void
declare_vertices_in(struct Shader_xlate *sx,
                    unsigned in)
{
   /* Make sure vertices_in is consistent with input primitive
    * and other input declarations.
    */
   if (sx->vertices_in) {
      assert(sx->vertices_in == in);
   } else {
      sx->vertices_in = in;
   }
}

struct swizzle_mapping {
   unsigned x;
   unsigned y;
   unsigned z;
   unsigned w;
};

/* mapping of writmask to swizzles */
static const struct swizzle_mapping writemask_to_swizzle[] = {
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_X, TGSI_SWIZZLE_X, TGSI_SWIZZLE_X }, //TGSI_WRITEMASK_NONE
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_X, TGSI_SWIZZLE_X, TGSI_SWIZZLE_X }, //TGSI_WRITEMASK_X
   { TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Y }, //TGSI_WRITEMASK_Y
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_X, TGSI_SWIZZLE_Y }, //TGSI_WRITEMASK_XY
   { TGSI_SWIZZLE_Z, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_Z }, //TGSI_WRITEMASK_Z
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_X, TGSI_SWIZZLE_Z }, //TGSI_WRITEMASK_XZ
   { TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Z }, //TGSI_WRITEMASK_YZ
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_X }, //TGSI_WRITEMASK_XYZ
   { TGSI_SWIZZLE_W, TGSI_SWIZZLE_W, TGSI_SWIZZLE_W, TGSI_SWIZZLE_W }, //TGSI_WRITEMASK_W
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_W, TGSI_SWIZZLE_X, TGSI_SWIZZLE_W }, //TGSI_WRITEMASK_XW
   { TGSI_SWIZZLE_Y, TGSI_SWIZZLE_W, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_W }, //TGSI_WRITEMASK_YW
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_W, TGSI_SWIZZLE_W }, //TGSI_WRITEMASK_XYW
   { TGSI_SWIZZLE_Z, TGSI_SWIZZLE_W, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_W }, //TGSI_WRITEMASK_ZW
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_W }, //TGSI_WRITEMASK_XZW
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_W }, //TGSI_WRITEMASK_YZW
   { TGSI_SWIZZLE_X, TGSI_SWIZZLE_Y, TGSI_SWIZZLE_Z, TGSI_SWIZZLE_W }, //TGSI_WRITEMASK_XYZW
};

static struct ureg_src
swizzle_reg(struct ureg_src src, uint writemask,
            unsigned siv_name)
{
   switch (siv_name) {
   case D3D10_SB_NAME_PRIMITIVE_ID:
   case D3D10_SB_NAME_INSTANCE_ID:
   case D3D10_SB_NAME_VERTEX_ID:
   case D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX:
   case D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX:
   case D3D10_SB_NAME_IS_FRONT_FACE:
   case D3D10_SB_NAME_SAMPLE_INDEX:
      return ureg_scalar(src, TGSI_SWIZZLE_X);
   default: {
      const struct swizzle_mapping *swizzle =
         &writemask_to_swizzle[writemask];
      return ureg_swizzle(src, swizzle->x, swizzle->y,
                          swizzle->z, swizzle->w);
   }
   }
}

/* 字节码给出的寄存器号按容量或声明的个数核对。超出时写原因（寄存器类型、
 * 下标与上限）返回 false；调用方改用临时寄存器，让翻译走完，整条着色器作废。
 * 发布构建里断言不生效，所以这里不用断言。 */
static bool
reg_index_ok(const char *file, unsigned index, unsigned limit)
{
   if (index < limit)
      return true;

   SHADER_FATAL_FMT("%s register %u is out of range (%u declared or "
                    "supported)", file, index, limit);
   return false;
}

/* 声明的操作数：下标维数是 dims，最后一维的立即数下标小于 limit。 */
static bool
dcl_index_ok(const char *file, const struct Shader_operand *operand,
             unsigned dims, unsigned limit)
{
   if (operand->index_dim != dims) {
      SHADER_FATAL_FMT("%s declaration with %u index dimensions, want %u",
                       file, operand->index_dim, dims);
      return false;
   }
   return reg_index_ok(file, operand->index[dims - 1].imm, limit);
}

/* ---- 裁剪与剔除距离的排布（struct Shader_clip_cull 的说明在 ShaderTGSI_priv.h） ---- */

static bool
is_clip_cull_name(unsigned name)
{
   return name == D3D10_SB_NAME_CLIP_DISTANCE ||
          name == D3D10_SB_NAME_CULL_DISTANCE;
}

/* 寄存器在排布里的槽号；不在时为 -1。 */
static int
clip_cull_slot(const struct Shader_clip_cull *cc, unsigned reg)
{
   for (unsigned k = 0; k < cc->num_regs; k++) {
      if (cc->reg[k] == reg)
         return (int)k;
   }
   return -1;
}

/* 求合并编号：按（寄存器号，分量）的次序先给裁剪分量 0..num_clip-1，再给剔除
 * 分量 num_clip..。 */
static void
clip_cull_build(struct Shader_clip_cull *cc)
{
   unsigned next = 0;

   if (cc->built)
      return;
   memset(cc->index, 0xff, sizeof cc->index);
   for (unsigned k = 0; k < cc->num_regs; k++) {
      for (unsigned c = 0; c < 4; c++) {
         if (cc->clip_mask[k] & (1u << c))
            cc->index[k][c] = next++;
      }
   }
   cc->num_clip = next;
   for (unsigned k = 0; k < cc->num_regs; k++) {
      for (unsigned c = 0; c < 4; c++) {
         if (cc->cull_mask[k] & (1u << c))
            cc->index[k][c] = next++;
      }
   }
   cc->num_cull = next - cc->num_clip;
   cc->num_tgsi = (next + 3) / 4;
   cc->built = true;
}

/* 收下一条距离（来自签名条目或字节码的声明）。排布已定下之后，来自签名的
 * 排布只核对声明在其中，来自声明的排布不再收新的距离。 */
static void
clip_cull_add(struct Shader_clip_cull *cc, const char *side, unsigned name,
              unsigned reg, unsigned mask)
{
   const bool clip = name == D3D10_SB_NAME_CLIP_DISTANCE;
   int k = clip_cull_slot(cc, reg);

   mask &= 0xf;
   if (!mask)
      mask = 0xf;

   if (cc->built) {
      const unsigned have = k < 0 ? 0 :
         (clip ? cc->clip_mask[k] : cc->cull_mask[k]);

      if ((have & mask) != mask) {
         SHADER_FATAL_FMT("%s %s distance in register %u, component mask 0x%x, "
                          "is not in the %s layout (%s)", side,
                          clip ? "clip" : "cull", reg, mask, side,
                          cc->from_signature ? "absent from the DDI signature" :
                          "declared after the first read or write");
      }
      return;
   }

   if (k < 0) {
      if (cc->num_regs == ARRAY_SIZE(cc->reg)) {
         SHADER_FATAL_FMT("%s clip/cull distance in a third register (%u, "
                          "component mask 0x%x); at most two registers hold "
                          "clip and cull distances", side, reg, mask);
         return;
      }
      /* 按寄存器号升序插入。 */
      k = (int)cc->num_regs;
      while (k > 0 && cc->reg[k - 1] > reg) {
         cc->reg[k] = cc->reg[k - 1];
         cc->clip_mask[k] = cc->clip_mask[k - 1];
         cc->cull_mask[k] = cc->cull_mask[k - 1];
         k--;
      }
      cc->reg[k] = reg;
      cc->clip_mask[k] = 0;
      cc->cull_mask[k] = 0;
      cc->num_regs++;
   }

   if ((clip ? cc->cull_mask[k] : cc->clip_mask[k]) & mask) {
      SHADER_FATAL_FMT("%s register %u component mask 0x%x is declared both as "
                       "a clip and as a cull distance", side, reg, mask);
      return;
   }
   if (clip)
      cc->clip_mask[k] |= mask;
   else
      cc->cull_mask[k] |= mask;
}

/* 从 DDI 签名的一段取排布。两种签名条目（10 与 11.1 的形状）字段名相同，
 * 各给一个入口。 */
static void
clip_cull_from_sig10(struct Shader_clip_cull *cc, const char *side,
                     const D3D10DDIARG_SIGNATURE_ENTRY *entries, unsigned num)
{
   if (num && !entries) {
      SHADER_FATAL_FMT("%s signature has %u entries but no entry pointer",
                       side, num);
      return;
   }
   for (unsigned i = 0; i < num; i++) {
      if (is_clip_cull_name(entries[i].SystemValue))
         clip_cull_add(cc, side, entries[i].SystemValue, entries[i].Register,
                       entries[i].Mask);
   }
   cc->from_signature = true;
   clip_cull_build(cc);
}

static void
clip_cull_from_sig11(struct Shader_clip_cull *cc, const char *side,
                     const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entries, unsigned num)
{
   if (num && !entries) {
      SHADER_FATAL_FMT("%s signature has %u entries but no entry pointer",
                       side, num);
      return;
   }
   for (unsigned i = 0; i < num; i++) {
      if (is_clip_cull_name(entries[i].SystemValue))
         clip_cull_add(cc, side, entries[i].SystemValue, entries[i].Register,
                       entries[i].Mask);
   }
   cc->from_signature = true;
   clip_cull_build(cc);
}

/* 输出一侧的 TGSI 声明：CLIPDIST[s] 放合并编号 4s..4s+3，两个个数写成属性。
 * 第一次写距离时或翻译结束时调。只有顶点、几何与域着色器有这一侧（光栅化
 * 之前的最后一级按它裁剪与剔除）。CLIPDIST 不进输出映射表：它的分量是合并
 * 编号，不对应 D3D 寄存器的分量；流输出与下一阶段的读都取另写份
 * GENERIC[reg]。 */
static void
clip_out_declare(struct Shader_xlate *sx)
{
   struct Shader_clip_cull *cc = &sx->clip_out;
   unsigned total;

   clip_cull_build(cc);
   if (cc->tgsi_declared)
      return;
   cc->tgsi_declared = true;
   total = cc->num_clip + cc->num_cull;

   for (unsigned s = 0; s < cc->num_tgsi; s++) {
      unsigned usage = 0;

      for (unsigned j = 0; j < 4; j++) {
         if (4 * s + j < total)
            usage |= 1u << j;
      }
      cc->out[s] = ureg_DECL_output_masked(sx->ureg, TGSI_SEMANTIC_CLIPDIST, s,
                                           usage, 0, 1);
   }

   if (cc->num_clip)
      ureg_property(sx->ureg, TGSI_PROPERTY_NUM_CLIPDIST_ENABLED, cc->num_clip);
   if (cc->num_cull)
      ureg_property(sx->ureg, TGSI_PROPERTY_NUM_CULLDIST_ENABLED, cc->num_cull);
}

/* 寄存器 reg 的系统值分量另写到 GENERIC[reg]（声明见 ShaderTGSI_priv.h 的
 * mirror_mask）。裁剪与剔除距离的寄存器在声明时已声明另写份并进输出映射表
 * （clip_cull_dcl_output）。其余系统值的 GENERIC[reg] 在第一次写时
 * 声明，用这个寄存器全部的系统值分量作用法掩码；寄存器里另有普通分量时，
 * dcl_output 已声明过同一个 GENERIC[reg]，ureg 把两次声明合成一个输出。第一次
 * 写在全部声明之后，这份输出不进输出映射表（流输出按寄存器号找的仍是系统值
 * 那一个输出，位置等系统值的分量与 D3D 寄存器一一对应）。 */
static void
output_mirror_value(struct Shader_xlate *sx, unsigned reg, unsigned c,
                    struct ureg_src value)
{
   if (!(sx->outputs[reg].mirror_mask & (1u << c)))
      return;
   if (!sx->outputs[reg].mirror_declared) {
      sx->outputs[reg].mirror = ureg_DECL_output_masked(
         sx->ureg, TGSI_SEMANTIC_GENERIC, reg, sx->outputs[reg].mirror_mask, 0,
         1);
      sx->outputs[reg].mirror_declared = true;
   }
   ureg_MOV(sx->ureg, ureg_writemask(sx->outputs[reg].mirror, 1u << c), value);
}

/* 声明输出寄存器 reg 的 mask 分量带系统值。顶点、几何与域着色器的这些分量
 * 另写一份到 GENERIC[reg]：D3D 的阶段之间按寄存器号对接，下一阶段可以把带
 * 系统值的寄存器当普通输入读（几何着色器读裁剪距离时 fxc 就这样声明输入）。
 * 读裁剪与剔除距离的下一阶段（几何、外壳、像素着色器）一律读这一份。
 * 外壳的控制点输出不另写：外壳把距离寄存器当普通的 GENERIC[reg] 输出
 *（ShaderTGSI_hs.c 的 hs_sig_semantic），本来就按寄存器号交给域。像素着色器
 * 的输出没有下一阶段。 */
static void
output_mark_mirror(struct Shader_xlate *sx, unsigned reg, unsigned mask)
{
   if (reg >= SHADER_MAX_OUTPUTS || reg >= 32)
      return;
   if (sx->shader_type != D3D10_SB_VERTEX_SHADER &&
       sx->shader_type != D3D10_SB_GEOMETRY_SHADER &&
       sx->shader_type != D3D11_SB_DOMAIN_SHADER)
      return;
   sx->outputs[reg].mirror_mask |= (mask & 0xf) ? (mask & 0xf) : 0xf;
}

/* 顶点、几何与域着色器声明一条裁剪或剔除距离输出。reg 是 D3D 寄存器号，mask
 * 是声明的分量（xyzw 四位），name 是 D3D10_SB_NAME_CLIP_DISTANCE 或
 * _CULL_DISTANCE。寄存器记为 clip_cull，写入经排布换算到 CLIPDIST，并另写
 * GENERIC[reg]；排布与声明不符时写原因。 */
static void
clip_cull_dcl_output(struct Shader_xlate *sx, unsigned reg, unsigned mask,
                     D3D10_SB_NAME name)
{
   if (!reg_index_ok("output", reg, SHADER_MAX_OUTPUTS))
      return;
   clip_cull_add(&sx->clip_out, "output", name, reg, mask);
   sx->outputs[reg].clip_cull = true;
   output_mark_mirror(sx, reg, mask);
   if (!sx->outputs[reg].mirror_mask)
      return;

   /* 距离寄存器的另写份在声明时就声明并进输出映射表：CLIPDIST 按合并编号
    * 跨寄存器压紧，它的分量不对应某个 D3D 寄存器的分量；流输出按寄存器与
    * 分量取值，要指向保持 D3D 布局的 GENERIC[reg]。同一寄存器的后续声明
    * 由 ureg 合进同一个输出，映射表里已有它。 */
   const unsigned slot = ureg_get_nr_outputs(sx->ureg);

   sx->outputs[reg].mirror = ureg_DECL_output_masked(
      sx->ureg, TGSI_SEMANTIC_GENERIC, reg, sx->outputs[reg].mirror_mask, 0, 1);
   sx->outputs[reg].mirror_declared = true;
   if (sx->output_mapping && ureg_get_nr_outputs(sx->ureg) > slot)
      sx->output_mapping[slot] = reg;
}

/* 写 o# 里带距离分量的寄存器：给这条指令一个临时寄存器，指令收尾时
 * flush_pending_outputs 按排布逐分量搬到 CLIPDIST 或寄存器里的其余输出。 */
static struct ureg_dst
clip_output_dst(struct Shader_xlate *sx, unsigned reg, unsigned writemask,
                bool saturate)
{
   struct ureg_dst temp;
   unsigned i;

   clip_out_declare(sx);

   for (i = 0; i < sx->num_pending_outputs; i++) {
      if (sx->pending_outputs[i].clip && sx->pending_outputs[i].clip_reg == reg)
         break;
   }
   if (i == sx->num_pending_outputs) {
      if (i == ARRAY_SIZE(sx->pending_outputs)) {
         SHADER_FATAL_FMT("too many distance or scalar outputs written by one "
                          "instruction (opcode %u)",
                          sx->cur_opcode ? (unsigned)sx->cur_opcode->type : 0u);
         return ureg_DECL_temporary(sx->ureg);
      }
      sx->pending_outputs[i].clip = true;
      sx->pending_outputs[i].clip_reg = reg;
      sx->pending_outputs[i].mask = 0;
      sx->pending_outputs[i].temp = ureg_DECL_temporary(sx->ureg);
      sx->num_pending_outputs++;
   }

   sx->pending_outputs[i].mask |= writemask;
   temp = ureg_writemask(sx->pending_outputs[i].temp, writemask);
   return saturate ? ureg_saturate(temp) : temp;
}

/* 指令收尾时搬一条距离寄存器（或带系统值、另写一份的寄存器）的写。 */
static void
clip_flush_output(struct Shader_xlate *sx, unsigned reg, unsigned mask,
                  struct ureg_dst temp)
{
   const struct Shader_clip_cull *cc = &sx->clip_out;
   const int k = clip_cull_slot(cc, reg);

   for (unsigned c = 0; c < 4; c++) {
      const unsigned i = k < 0 ? 0xffu : cc->index[k][c];
      struct ureg_src value = ureg_scalar(ureg_src(temp), c);

      if (!(mask & (1u << c)))
         continue;
      output_mirror_value(sx, reg, c, value);
      if (i != 0xffu) {
         ureg_MOV(sx->ureg,
                  ureg_writemask(cc->out[i / 4], 1u << (i % 4)), value);
      } else if (sx->outputs[reg].reg[c].File != TGSI_FILE_NULL) {
         ureg_MOV(sx->ureg, ureg_writemask(sx->outputs[reg].reg[c], 1u << c),
                  value);
      } else {
         SHADER_FATAL_FMT("output register o%u component %u written without a "
                          "dcl_output for that component", reg, c);
      }
   }
}

static void
dcl_base_output(struct Shader_xlate *sx,
                struct ureg_program *ureg,
                struct ureg_dst reg,
                const struct Shader_dst_operand *operand)
{
   unsigned writemask =
      operand->mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
   unsigned idx = operand->base.index[0].imm;
   unsigned i;

   if (!writemask) {
      sx->outputs[idx].reg[0] = reg;
      sx->outputs[idx].reg[1] = reg;
      sx->outputs[idx].reg[2] = reg;
      sx->outputs[idx].reg[3] = reg;
      return;
   }

   for (i = 0; i < 4; ++i) {
      unsigned mask = 1 << i;
      if ((writemask & mask)) {
         sx->outputs[idx].reg[i] = reg;
      }
   }
}

static void
dcl_base_input(struct Shader_xlate *sx,
               struct ureg_program *ureg,
               const struct Shader_dst_operand *operand,
               struct ureg_src dcl_reg,
               uint index,
               uint siv_name)
{
   unsigned writemask =
      operand->mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;

   if (sx->inputs[index].declared && !sx->inputs[index].overloaded) {
      struct ureg_dst temp = ureg_DECL_temporary(sx->ureg);

      ureg_MOV(ureg,
               ureg_writemask(temp, sx->inputs[index].writemask),
               swizzle_reg(sx->inputs[index].reg, sx->inputs[index].writemask,
                           sx->inputs[index].siv_name));
      ureg_MOV(ureg, ureg_writemask(temp, writemask),
               swizzle_reg(dcl_reg, writemask, siv_name));
      sx->inputs[index].reg = ureg_src(temp);
      sx->inputs[index].overloaded = true;
      sx->inputs[index].writemask |= writemask;
   } else if (sx->inputs[index].overloaded) {
      struct ureg_dst temp = ureg_dst(sx->inputs[index].reg);
      ureg_MOV(ureg, ureg_writemask(temp, writemask),
               swizzle_reg(dcl_reg, writemask, siv_name));
      sx->inputs[index].writemask |= writemask;
   } else {
      assert(!sx->inputs[index].declared);

      sx->inputs[index].reg = dcl_reg;
      sx->inputs[index].declared = true;
      sx->inputs[index].writemask = writemask;
      sx->inputs[index].siv_name = siv_name;
   }
}

static void
dcl_vs_input(struct Shader_xlate *sx,
             struct ureg_program *ureg,
             const struct Shader_dst_operand *dst)
{
   struct ureg_src reg;
   if (!dcl_index_ok("input", &dst->base, 1, SHADER_MAX_INPUTS))
      return;

   reg = ureg_DECL_vs_input(ureg, dst->base.index[0].imm);

   dcl_base_input(sx, ureg, dst, reg, dst->base.index[0].imm,
                  D3D10_SB_NAME_UNDEFINED);
}

/* 几何着色器的逐顶点普通输入 v[顶点][r]：GENERIC[r]，读上游同号 o# 的值。
 * 同一寄存器分几条声明（各声明一部分分量）时只声明一次。 */
static void
dcl_gs_generic_input(struct Shader_xlate *sx,
                     struct ureg_program *ureg,
                     const struct Shader_dst_operand *dst)
{
   if (!dcl_index_ok("input", &dst->base, 2, SHADER_MAX_INPUTS))
      return;

   declare_vertices_in(sx, dst->base.index[0].imm);

   /* XXX: Implement declaration masks in gallium.
    */
   if (!sx->inputs[dst->base.index[1].imm].reg.File) {
      struct ureg_src reg =
         ureg_DECL_input(ureg,
                         TGSI_SEMANTIC_GENERIC,
                         dst->base.index[1].imm,
                         0, 1);
      dcl_base_input(sx, ureg, dst, reg, dst->base.index[1].imm,
                     D3D10_SB_NAME_UNDEFINED);
   }
}

static void
dcl_gs_input(struct Shader_xlate *sx,
             struct ureg_program *ureg,
             const struct Shader_dst_operand *dst)
{
   if (dst->base.index_dim == 2) {
      dcl_gs_generic_input(sx, ureg, dst);
   } else {
      /* 0 维下标的几何着色器输入只有两个：vPrim 与 vGSInstanceID。按操作数
       * 类型分开声明，其余类型回错写原因，不停在断言上。
       * 实例编号落成 TGSI 的 INVOCATIONID，tgsi_to_nir 落成
       * nir_intrinsic_load_invocation_id，由 poly 的实例化改写按调用号给值。
       * 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。 */
      if ((dst->base.type == D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID ||
           dst->base.type == D3D11_SB_OPERAND_TYPE_INPUT_GS_INSTANCE_ID) &&
          dst->base.index_dim != 0) {
         /* 坏字节码可能给这两项带下标。断言会终止进程（驱动运行在 dwm 里），
          * 所以按操作数类型回错并写原因。 */
         SHADER_FATAL_FMT("geometry shader input declaration with operand "
                          "type %u and %u index dimensions: it takes no index",
                          (unsigned)dst->base.type,
                          (unsigned)dst->base.index_dim);
         return;
      }
      if (dst->base.type == D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID) {
         sx->prim_id = ureg_DECL_system_value(ureg, TGSI_SEMANTIC_PRIMID, 0);
      } else if (dst->base.type == D3D11_SB_OPERAND_TYPE_INPUT_GS_INSTANCE_ID) {
         sx->gs_instance_id =
            ureg_DECL_system_value(ureg, TGSI_SEMANTIC_INVOCATIONID, 0);
      } else {
         SHADER_FATAL_FMT("geometry shader input declaration with operand "
                          "type %u and %u index dimensions is not translated",
                          (unsigned)dst->base.type,
                          (unsigned)dst->base.index_dim);
      }
   }
}

static void
dcl_sgv_input(struct Shader_xlate *sx,
              struct ureg_program *ureg,
              const struct Shader_dst_operand *dst,
              uint dcl_siv_name)
{
   struct ureg_src reg;
   if (!dcl_index_ok("input", &dst->base, 1, SHADER_MAX_INPUTS))
      return;

   reg = ureg_DECL_system_value(ureg, translate_system_name(dcl_siv_name), 0);

   dcl_base_input(sx, ureg, dst, reg, dst->base.index[0].imm,
                  dcl_siv_name);
}

static void
dcl_siv_input(struct Shader_xlate *sx,
              struct ureg_program *ureg,
              const struct Shader_dst_operand *dst,
              uint dcl_siv_name)
{
   struct ureg_src reg;

   /* 几何着色器读裁剪与剔除距离按寄存器号对接，与像素着色器（dcl_ps_siv_input）
    * 同一规则：v[顶点][#] 读上游同号 o# 另写的 GENERIC[#]（output_mark_mirror），
    * 当普通输入读（功能规范 4.4.3.2 节：阶段之间的寄存器直接对接，下一阶段可以
    * 只声明一部分元素与分量）。不按几何着色器自己的签名求 CLIPDIST 的合并编号：
    * 输入签名可以只含上游距离寄存器中的一部分，合并编号就与上游对不上。 */
   if (is_clip_cull_name(dcl_siv_name)) {
      dcl_gs_generic_input(sx, ureg, dst);
      return;
   }

   if (!dcl_index_ok("input", &dst->base, 2, SHADER_MAX_INPUTS))
      return;

   declare_vertices_in(sx, dst->base.index[0].imm);

   reg = ureg_DECL_input(ureg, translate_system_name(dcl_siv_name), 0, 0, 1);

   dcl_base_input(sx, ureg, dst, reg, dst->base.index[1].imm,
                  dcl_siv_name);
}

/* PS 的三种深度输出。oDepth 与 oDepthGE/oDepthLE 互斥，
 * 后两者另要求 TGSI 的深度布局属性（NIR 的 info.fs.depth_layout）。 */
static bool
is_depth_output_type(D3D10_SB_OPERAND_TYPE type)
{
   return type == D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH ||
          type == D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL ||
          type == D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_LESS_EQUAL;
}

/* 覆盖输入 vCoverage（DCL_INPUT 的操作数类型 INPUT_COVERAGE_MASK）。TGSI 里
 * 它是系统值 TGSI_SEMANTIC_SAMPLEMASK，tgsi_to_nir 落成 load_sample_mask_in。
 * 按需声明一次。移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。 */
static struct ureg_src
get_sample_mask(struct Shader_xlate *sx)
{
   if (!sx->sample_mask_declared) {
      sx->sample_mask = ureg_DECL_system_value(sx->ureg,
                                               TGSI_SEMANTIC_SAMPLEMASK, 0);
      sx->sample_mask_declared = true;
   }

   return sx->sample_mask;
}

static void
dcl_ps_input(struct Shader_xlate *sx,
             struct ureg_program *ureg,
             const struct Shader_dst_operand *dst,
             uint dcl_in_ps_interp)
{
   struct ureg_src reg;

   /* 覆盖输入没有 v# 下标，也不参与普通插值。移植自 virtio-win-mesa
    * ShaderTGSI.c。 */
   if (dst->base.type == D3D11_SB_OPERAND_TYPE_INPUT_COVERAGE_MASK) {
      get_sample_mask(sx);
      return;
   }

   if (!dcl_index_ok("input", &dst->base, 1, SHADER_MAX_INPUTS))
      return;

   reg = ureg_DECL_fs_input_centroid(ureg,
                                     TGSI_SEMANTIC_GENERIC,
                                     dst->base.index[0].imm,
                                     translate_interpolation(dcl_in_ps_interp),
                                     translate_interp_location(dcl_in_ps_interp),
                                     0, 1);

   dcl_base_input(sx, ureg, dst, reg, dst->base.index[0].imm,
                  D3D10_SB_NAME_UNDEFINED);
}

static void
dcl_ps_sgv_input(struct Shader_xlate *sx,
                 struct ureg_program *ureg,
                 const struct Shader_dst_operand *dst,
                 uint dcl_siv_name)
{
   struct ureg_src reg;
   if (!dcl_index_ok("input", &dst->base, 1, SHADER_MAX_INPUTS))
      return;

   if (dcl_siv_name == D3D10_SB_NAME_POSITION) {
      ureg_property(ureg,
                    TGSI_PROPERTY_FS_COORD_ORIGIN,
                    TGSI_FS_COORD_ORIGIN_UPPER_LEFT);
      ureg_property(ureg,
                    TGSI_PROPERTY_FS_COORD_PIXEL_CENTER,
                    TGSI_FS_COORD_PIXEL_CENTER_HALF_INTEGER);
   }

   if (dcl_siv_name == D3D10_SB_NAME_SAMPLE_INDEX) {
      /* SV_SampleIndex 在 TGSI 里是系统值（不是 FS 输入）；
       * tgsi_to_nir 落成 load_sample_id 并置 uses_sample_shading，panfrost 在
       * 多重采样目标上据此逐采样着色（pan_csf.c 的 evaluate_per_sample）。 */
      reg = ureg_DECL_system_value(ureg, TGSI_SEMANTIC_SAMPLEID, 0);
      dcl_base_input(sx, ureg, dst, reg, dst->base.index[0].imm,
                     dcl_siv_name);
      return;
   }

   if (dcl_siv_name == D3D10_SB_NAME_PRIMITIVE_ID) {
      /* 像素着色器的 SV_PrimitiveID 也声明成 TGSI 系统值，tgsi_to_nir 落成
       * load_primitive_id。panfrost 的片元着色器从 57 号预载寄存器取图元号：
       * tiler 按 Primitive Index Enable 装自己的图元计数；前一段把号写进位置流时
       *（曲面细分的域输出补丁号、几何着色器输出的编号），按 Override 改装写进的号
       *（pan_csf.c）。声明成片元输入时 tgsi_to_nir 落成 VARYING_SLOT_PRIMITIVE_ID
       * 的 varying 读，而位置流里的号不进 varying 缓冲，读到的是没有阶段写的槽。 */
      reg = ureg_DECL_system_value(ureg, TGSI_SEMANTIC_PRIMID, 0);
      dcl_base_input(sx, ureg, dst, reg, dst->base.index[0].imm,
                     dcl_siv_name);
      return;
   }

   reg = ureg_DECL_fs_input(ureg,
                            translate_system_name(dcl_siv_name),
                            0,
                            TGSI_INTERPOLATE_CONSTANT);

   if (dcl_siv_name == D3D10_SB_NAME_IS_FRONT_FACE) {
      /* We need to map gallium's front_face to the one expected
       * by D3D10 */
      struct ureg_dst tmp = ureg_DECL_temporary(ureg);

      tmp = ureg_writemask(tmp, TGSI_WRITEMASK_X);

      ureg_CMP(ureg, tmp, reg,
               ureg_imm1i(ureg, 0), ureg_imm1i(ureg, -1));

      reg = ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_X);
   }

   dcl_base_input(sx, ureg, dst, reg, dst->base.index[0].imm,
                  dcl_siv_name);
}

static void
dcl_ps_siv_input(struct Shader_xlate *sx,
                 struct ureg_program *ureg,
                 const struct Shader_dst_operand *dst,
                 uint dcl_siv_name, uint dcl_in_ps_interp)
{
   struct ureg_src reg;
   if (!dcl_index_ok("input", &dst->base, 1, SHADER_MAX_INPUTS))
      return;

   /* 像素着色器读裁剪与剔除距离按寄存器号对接：v# 读上游同号 o# 的值
    *（功能规范 4.4.3.2 节：阶段之间的寄存器直接对接，下一阶段可以只声明一部分
    * 元素与分量）。上游的顶点、几何与域着色器把距离寄存器另写到 GENERIC[#]
    *（output_mark_mirror），这里把它当普通输入读。不按像素着色器自己的签名求
    * CLIPDIST 的合并编号：像素着色器的输入签名可以只含上游距离寄存器中的一部分
    *（例如只声明 SV_ClipDistance1），合并编号就与上游对不上。 */
   if (is_clip_cull_name(dcl_siv_name)) {
      reg = ureg_DECL_fs_input_centroid(ureg, TGSI_SEMANTIC_GENERIC,
                                        dst->base.index[0].imm,
                                        translate_interpolation(dcl_in_ps_interp),
                                        translate_interp_location(dcl_in_ps_interp),
                                        0, 1);
      dcl_base_input(sx, ureg, dst, reg, dst->base.index[0].imm,
                     D3D10_SB_NAME_UNDEFINED);
      return;
   }

   reg = ureg_DECL_fs_input_centroid(ureg,
                                     translate_system_name(dcl_siv_name), 0,
                                     translate_interpolation(dcl_in_ps_interp),
                                     translate_interp_location(dcl_in_ps_interp),
                                     0, 1);

   if (dcl_siv_name == D3D10_SB_NAME_POSITION) {
      /* D3D10 expects reciprocal of interpolated 1/w as 4th component,
       * gallium/GL just interpolated 1/w */
      struct ureg_dst tmp = ureg_DECL_temporary(ureg);

      ureg_MOV(ureg, tmp, reg);
      ureg_RCP(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_W),
               ureg_scalar(ureg_src(tmp), TGSI_SWIZZLE_W));
      reg = ureg_src(tmp);
   }

   /* 渲染目标数组下标与视口下标是标量，TGSI 的 LAYER 与 VIEWPORT_INDEX 输入
    * 只有 .x 有值。D3D 可以把它们放在 v# 的任一分量（例如 v1.z），所以按 .x
    * 广播，读 v1.z 也取到它。同一寄存器另有分量先声明时，dcl_base_input 的
    * 合并路径经 swizzle_reg 同样取 .x。 */
   if (dcl_siv_name == D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX ||
       dcl_siv_name == D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX)
      reg = ureg_scalar(reg, TGSI_SWIZZLE_X);

   dcl_base_input(sx, ureg, dst, reg, dst->base.index[0].imm,
                  dcl_siv_name);
}

/* r#：下标小于最近一条 dcl_temps 的个数。 */
static struct ureg_dst
temp_reg(struct Shader_xlate *sx, unsigned index)
{
   if (!reg_index_ok("temp", index, sx->num_temps))
      return ureg_DECL_temporary(sx->ureg);
   return sx->temps[sx->temp_offset + index];
}

/* x#[元素]：数组已声明且元素在声明的个数之内。 */
static struct ureg_dst
indexable_temp_reg(struct Shader_xlate *sx, unsigned array, unsigned element)
{
   if (!reg_index_ok("indexable temp array", array, SHADER_MAX_INDEXABLE_TEMPS) ||
       !reg_index_ok("indexable temp element", element,
                     sx->indexable_temp_counts[array]))
      return ureg_DECL_temporary(sx->ureg);
   return sx->temps[sx->indexable_temp_offsets[array] + element];
}

static struct ureg_src
translate_relative_operand(struct Shader_xlate *sx,
                           const struct Shader_relative_operand *operand)
{
   struct ureg_src reg;

   switch (operand->type) {
   case D3D10_SB_OPERAND_TYPE_TEMP:
      reg = ureg_src(temp_reg(sx, operand->index[0].imm));
      break;

   case D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID:
      reg = sx->prim_id;
      break;

   case D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP:
      reg = ureg_src(indexable_temp_reg(sx, operand->index[0].imm,
                                        operand->index[1].imm));
      break;

   default:
      /* 相对下标只收 r#、x# 与 vPrim；其余类型（v#、o#、立即数、cb#、icb、
       * 线程编号等）都回错并写类型与寄存器号，不改读临时寄存器后仍然翻译。 */
      SHADER_FATAL_FMT("relative-address operand type %u (register %u) is not "
                       "translated: the index register must be r#, x# or vPrim",
                       (unsigned)operand->type, operand->index[0].imm);
      reg = ureg_src(ureg_DECL_temporary(sx->ureg));
   }

   reg = ureg_scalar(reg, operand->comp);
   return reg;
}

/* 外壳读输出控制点时要翻控制点下标的相对操作数。
 * translate_relative_operand 是本文件的静态函数，包一层给 ShaderTGSI_hs.c
 * 用，避免把内部辅助函数搬出文件。 */
struct ureg_src
Shader_tgsi_relative_src(struct Shader_xlate *sx,
                         const struct Shader_relative_operand *operand)
{
   return translate_relative_operand(sx, operand);
}

/* 外壳补丁阶段的 o#（细分因子与补丁常量）不进这里，由 translate_dst_operand
 * 先交 ShaderTGSI_hs.c 的 Shader_tgsi_hs_patch_dst。 */
static struct ureg_dst
translate_operand(struct Shader_xlate *sx,
                  const struct Shader_operand *operand,
                  unsigned writemask)
{
   struct ureg_dst reg;

   /* 操作数类型 41（oStencilRef）不在 D3D10_SB_OPERAND_TYPE 枚举里，按无符号值
    * 分派，避免 -Wswitch 对枚举外的 case 报警。 */
   switch ((unsigned)operand->type) {
   case D3D10_SB_OPERAND_TYPE_TEMP:
      if (operand->index_dim != 1 ||
          operand->index[0].index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
         SHADER_FATAL_FMT("temp register with %u index dimensions and index "
                          "representation %u: r# takes one immediate index",
                          operand->index_dim,
                          (unsigned)operand->index[0].index_rep);
         reg = ureg_DECL_temporary(sx->ureg);
         break;
      }
      reg = temp_reg(sx, operand->index[0].imm);
      break;

   case D3D10_SB_OPERAND_TYPE_OUTPUT:
      if (operand->index_dim != 1) {
         SHADER_FATAL_FMT("output register with %u index dimensions: o# takes "
                          "one index", operand->index_dim);
         reg = ureg_DECL_temporary(sx->ureg);
         break;
      }

      /* 立即数下标与带下标写的基址都按 outputs[] 的容量核。 */
      if (!reg_index_ok("output", operand->index[0].imm, SHADER_MAX_OUTPUTS)) {
         reg = ureg_DECL_temporary(sx->ureg);
         break;
      }

      if (operand->index[0].index_rep == D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
         if (!writemask) {
            reg = sx->outputs[operand->index[0].imm].reg[0];
         } else {
            unsigned i;
            reg = sx->outputs[operand->index[0].imm].reg[0];
            for (i = 0; i < 4; ++i) {
               unsigned mask = 1 << i;
               if ((writemask & mask)) {
                  reg = sx->outputs[operand->index[0].imm].reg[i];
                  break;
               }
            }
         }
      } else {
         struct ureg_src addr;

         if (operand->index[0].index_rep !=
                 D3D10_SB_OPERAND_INDEX_RELATIVE &&
             operand->index[0].index_rep !=
                 D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) {
            SHADER_FATAL_FMT("output register written with a relative index "
                             "and no immediate base (index representation "
                             "%u) is not translated yet",
                             (unsigned)operand->index[0].index_rep);
            return ureg_DECL_temporary(sx->ureg);
         }

         addr = translate_relative_operand(sx, &operand->index[0].rel);

         /* fxc 对 o[r + 0] 这种基址为 0 的带下标输出写
          * 用纯相对下标。基址非 0 的形式照旧走下面的间接写。 */
         if (operand->index[0].index_rep !=
             D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) {
            SHADER_FATAL_FMT("output register written with a relative index "
                             "and no immediate base (index representation "
                             "%u) is not translated yet",
                             (unsigned)operand->index[0].index_rep);
            return ureg_DECL_temporary(sx->ureg);
         }
         /* 带下标的输出写要有一个已声明的输出寄存器做
          * 基址；没有时 ureg_dst_indirect 会断言中止进程。 */
         if (sx->outputs[operand->index[0].imm].reg[0].File ==
             TGSI_FILE_NULL) {
            SHADER_FATAL_FMT("output register o[%u] written with an index "
                             "without a dcl_output",
                             operand->index[0].imm);
            return ureg_DECL_temporary(sx->ureg);
         }
         reg = ureg_dst_indirect(sx->outputs[operand->index[0].imm].reg[0], addr);
      }

      /* 写了没声明的输出（或没声明的那一分量）。这里记原因并给临时寄存器：
       * 不能拿空寄存器往下走（ureg 的 writemask/swizzle 都会断言中止进程），
       * 整条着色器由第一条原因作废。 */
      if (reg.File == TGSI_FILE_NULL) {
         SHADER_FATAL_FMT("output register o[%u] written without a dcl_output "
                          "for component mask 0x%x",
                          operand->index[0].imm, writemask);
         reg = ureg_DECL_temporary(sx->ureg);
      }
      break;

   case D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH:
   case D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL:
   case D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_LESS_EQUAL:
      if (operand->index_dim != 0) {
         SHADER_FATAL_FMT("depth output written with index dimension %u: "
                          "oDepth, oDepthGE and oDepthLE take no index",
                          (unsigned)operand->index_dim);
         reg = ureg_DECL_temporary(sx->ureg);
         break;
      }

      /* 声明带下标时 dcl_output 只回错、没声明输出，
       * 整条没声明时 sx->output_depth 也是空。原样返回空寄存器，后面的
       * ureg_writemask 断言中止进程。这里记原因并给临时寄存器，让翻译走完，
       * 着色器由第一条原因整条作废。 */
      if (ureg_dst_is_undef(sx->output_depth)) {
         SHADER_FATAL_FMT("depth output written without a valid dcl_output "
                          "(operand type %u): oDepth, oDepthGE and oDepthLE "
                          "are declared without an index",
                          (unsigned)operand->type);
         reg = ureg_DECL_temporary(sx->ureg);
         break;
      }

      reg = sx->output_depth;
      break;

   case D3D10_SB_OPERAND_TYPE_OUTPUT_COVERAGE_MASK:
      /* oMask（SM 4.1） */
      if (ureg_dst_is_undef(sx->output_coverage)) {
         SHADER_FATAL("oMask written without dcl_output oMask");
         reg = ureg_DECL_temporary(sx->ureg);
         break;
      }
      reg = sx->output_coverage;
      break;

   case DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF:
      if (operand->index_dim != 0 ||
          ureg_dst_is_undef(sx->output_stencil_ref)) {
         SHADER_FATAL_FMT("stencil reference output written with %u index "
                          "dimensions or without dcl_output oStencilRef",
                          operand->index_dim);
         reg = ureg_DECL_temporary(sx->ureg);
         break;
      }
      reg = sx->output_stencil_ref;
      break;

   case D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID:
   case D3D10_SB_OPERAND_TYPE_INPUT:
   case D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP:
   case D3D10_SB_OPERAND_TYPE_IMMEDIATE32:
   case D3D10_SB_OPERAND_TYPE_IMMEDIATE64:
   case D3D10_SB_OPERAND_TYPE_SAMPLER:
   case D3D10_SB_OPERAND_TYPE_RESOURCE:
   case D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER:
   case D3D10_SB_OPERAND_TYPE_IMMEDIATE_CONSTANT_BUFFER:
   case D3D10_SB_OPERAND_TYPE_LABEL:
   case D3D10_SB_OPERAND_TYPE_NULL:
   case D3D10_SB_OPERAND_TYPE_RASTERIZER:
   default:
      /* vPrim 与 v# 是只读的输入，作目的一律回错。 */
      SHADER_FATAL_FMT("unsupported destination operand type %u with %u index "
                       "dimensions", (unsigned)operand->type,
                       operand->index_dim);
      reg = ureg_DECL_temporary(sx->ureg);
   }

   return reg;
}

static struct ureg_src
translate_indexable_temp(struct Shader_xlate *sx,
                         const struct Shader_operand *operand)
{
   struct ureg_src reg;

   /* x# 的数组号必须是立即数；带相对下标时立即数部分是基址，同样要落在
    * 数组之内，运行时的偏移由 TGSI 的数组下标处理。 */
   if (operand->index_dim != 2 ||
       operand->index[0].index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      SHADER_FATAL_FMT("indexable temp with %u index dimensions and array "
                       "index representation %u: x# takes an immediate array "
                       "number", operand->index_dim,
                       (unsigned)operand->index[0].index_rep);
      return ureg_src(ureg_DECL_temporary(sx->ureg));
   }

   switch (operand->index[1].index_rep) {
   case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
      reg = ureg_src(indexable_temp_reg(sx, operand->index[0].imm,
                                        operand->index[1].imm));
      break;
   case D3D10_SB_OPERAND_INDEX_RELATIVE:
      reg = ureg_src_indirect(
         ureg_src(indexable_temp_reg(sx, operand->index[0].imm, 0)),
         translate_relative_operand(sx,
                                    &operand->index[1].rel));
      break;
   case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE:
      reg = ureg_src_indirect(
         ureg_src(indexable_temp_reg(sx, operand->index[0].imm,
                                     operand->index[1].imm)),
         translate_relative_operand(sx,
                                    &operand->index[1].rel));
      break;
   default:
      /* XXX: Other index representations.
       */
      SHADER_FATAL("unsupported indexable-temp index representation");
      reg = ureg_src(ureg_DECL_temporary(sx->ureg));
   }
   return reg;
}

/* 像素着色器的 1 分量标量输出：oDepth、oDepthGE、oDepthLE、oMask、
 * oStencilRef。任何算术指令都可以写它们，写入的是运算结果的 x 分量
 *（fxc 对 "return a / b;" 直接发 div oDepth, r.z, r.w；对 (uint)f 的
 * SV_StencilRef 发 ftou oStencilRef）。 */
static bool
is_scalar_output_type(D3D10_SB_OPERAND_TYPE type)
{
   return is_depth_output_type(type) ||
          type == D3D10_SB_OPERAND_TYPE_OUTPUT_COVERAGE_MASK ||
          (unsigned)type == DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF;
}

/* 标量输出的目的操作数：给这条指令一个临时寄存器的 .x（带原指令的饱和），
 * 指令收尾时 flush_pending_outputs 把 .x 搬到输出带写掩码的那个分量。
 * 所有指令（4.x 的专门分支、按表翻的指令与 5.0 分派）都经这里，落点只有
 * 这一处。out 不是输出寄存器时（translate_operand 已写原因并给了临时寄存器）
 * 原样返回。 */
static struct ureg_dst
scalar_output_dst(struct Shader_xlate *sx, struct ureg_dst out, bool saturate)
{
   struct ureg_dst temp;
   unsigned i;

   if (out.File != TGSI_FILE_OUTPUT)
      return ureg_writemask(out, TGSI_WRITEMASK_X);

   for (i = 0; i < sx->num_pending_outputs; i++) {
      if (!sx->pending_outputs[i].clip &&
          sx->pending_outputs[i].out.Index == out.Index)
         break;
   }
   if (i == sx->num_pending_outputs) {
      if (i == ARRAY_SIZE(sx->pending_outputs)) {
         SHADER_FATAL_FMT("more than %u scalar outputs written by one "
                          "instruction (opcode %u)",
                          (unsigned)ARRAY_SIZE(sx->pending_outputs),
                          sx->cur_opcode ? (unsigned)sx->cur_opcode->type : 0u);
         return ureg_DECL_temporary(sx->ureg);
      }
      sx->pending_outputs[i].clip = false;
      sx->pending_outputs[i].out = out;
      sx->pending_outputs[i].temp = ureg_DECL_temporary(sx->ureg);
      sx->num_pending_outputs++;
   }

   temp = ureg_writemask(sx->pending_outputs[i].temp, TGSI_WRITEMASK_X);
   return saturate ? ureg_saturate(temp) : temp;
}

/* 指令收尾：把这条指令写到标量输出与距离寄存器的值从临时寄存器搬到输出。 */
static void
flush_pending_outputs(struct Shader_xlate *sx)
{
   for (unsigned i = 0; i < sx->num_pending_outputs; i++) {
      if (sx->pending_outputs[i].clip) {
         clip_flush_output(sx, sx->pending_outputs[i].clip_reg,
                           sx->pending_outputs[i].mask,
                           sx->pending_outputs[i].temp);
      } else {
         ureg_MOV(sx->ureg, sx->pending_outputs[i].out,
                  ureg_scalar(ureg_src(sx->pending_outputs[i].temp),
                              TGSI_SWIZZLE_X));
      }
      ureg_release_temporary(sx->ureg, sx->pending_outputs[i].temp);
   }
   sx->num_pending_outputs = 0;
}

static struct ureg_dst
translate_dst_operand(struct Shader_xlate *sx,
                      const struct Shader_dst_operand *operand,
                      bool saturate)
{
   struct ureg_dst reg;
   unsigned writemask =
      operand->mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;

   assert((D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT) == 4);
   assert((D3D10_SB_OPERAND_4_COMPONENT_MASK_X >> 4) == TGSI_WRITEMASK_X);
   assert((D3D10_SB_OPERAND_4_COMPONENT_MASK_Y >> 4) == TGSI_WRITEMASK_Y);
   assert((D3D10_SB_OPERAND_4_COMPONENT_MASK_Z >> 4) == TGSI_WRITEMASK_Z);
   assert((D3D10_SB_OPERAND_4_COMPONENT_MASK_W >> 4) == TGSI_WRITEMASK_W);

   /* 外壳补丁阶段的 o#：细分因子与补丁常量按补丁常量映射表落点，目的换成
    * 临时寄存器，指令收尾时搬（ShaderTGSI_hs.c）。 */
   if (operand->base.type == D3D10_SB_OPERAND_TYPE_OUTPUT &&
       Shader_tgsi_hs_patch_dst(sx, operand, writemask, &reg))
      return saturate ? ureg_saturate(reg) : reg;

   if (is_scalar_output_type(operand->base.type)) {
      struct ureg_dst out = translate_operand(sx, &operand->base, writemask);

      return scalar_output_dst(sx, out, saturate);
   }

   /* 放裁剪与剔除距离的输出寄存器按排布逐分量分发；带系统值、要另写一份
    * GENERIC[r] 的寄存器同走这一路（clip_flush_output 里另写）。外壳补丁阶段的
    * o# 是补丁常量与细分因子，不是控制点输出，不走这里。 */
   if (operand->base.type == D3D10_SB_OPERAND_TYPE_OUTPUT &&
       operand->base.index_dim == 1 &&
       operand->base.index[0].index_rep == D3D10_SB_OPERAND_INDEX_IMMEDIATE32 &&
       operand->base.index[0].imm < SHADER_MAX_OUTPUTS &&
       (sx->outputs[operand->base.index[0].imm].clip_cull ||
        sx->outputs[operand->base.index[0].imm].mirror_mask) &&
       !Shader_tgsi_hs_in_patch_phase(sx))
      return clip_output_dst(sx, operand->base.index[0].imm, writemask,
                             saturate);

   switch (operand->base.type) {
   case D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP:
      reg = ureg_dst(translate_indexable_temp(sx, &operand->base));
      break;

   default:
      reg = translate_operand(sx, &operand->base, writemask);
   }

   reg = ureg_writemask(reg, writemask);

   if (saturate) {
      reg = ureg_saturate(reg);
   }

   return reg;
}

/* 相对下标的资源操作数（接口成员纹理）按当前指令的
 * 扩展记号补声明采样视图，定义在 translate_resource_dimension 之后。 */
static bool
relative_resource_src(struct Shader_xlate *sx, unsigned base,
                      struct ureg_src *reg);

/* v[base + r.c]。TGSI 的 INPUT[n + addr] 按 TGSI 输入寄存器的次序取数，ureg
 * 按声明次序编号，而 D3D 的下标是寄存器号。只有已声明的 D3D 寄存器
 * base..last 都是普通寄存器（没有并入临时寄存器）、且映射到连续的 TGSI
 * 输入寄存器时，两者才一致；tgsi_to_nir 随后在这些寄存器中选择。其它情况
 * （中间有空号、FACE/POSITION 的修正在临时寄存器里）回错使整条着色器失败，
 * 不读错寄存器。 */
static struct ureg_src
translate_input_indirect(struct Shader_xlate *sx, unsigned base,
                         struct ureg_src addr)
{
   unsigned last = base, k;

   if (!reg_index_ok("input (relative base)", base, SHADER_MAX_INPUTS))
      return ureg_src(ureg_DECL_temporary(sx->ureg));

   for (k = base; k < SHADER_MAX_INPUTS; k++) {
      if (sx->inputs[k].declared)
         last = k;
   }
   for (k = base; k <= last; k++) {
      if (!sx->inputs[k].declared || sx->inputs[k].overloaded ||
          sx->inputs[k].reg.File != TGSI_FILE_INPUT ||
          sx->inputs[k].reg.Index != sx->inputs[base].reg.Index + (k - base)) {
         SHADER_FATAL("relative input addressing over non-contiguous inputs");
         return ureg_src(ureg_DECL_temporary(sx->ureg));
      }
   }
   return ureg_src_indirect(sx->inputs[base].reg, addr);
}

static struct ureg_src
translate_src_operand(struct Shader_xlate *sx,
                      const struct Shader_src_operand *operand,
                      const enum dx10_opcode_format format)
{
   struct ureg_src reg;

   switch (operand->base.type) {
   case D3D10_SB_OPERAND_TYPE_INPUT:
   /* 外壳在分叉与合并阶段读输入控制点用操作数类型
    * 25（INPUT_CONTROL_POINT），下标形状与普通的两维输入寄存器相同。
    * 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。 */
   case D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT:
      if (operand->base.index_dim == 1) {
         switch (operand->base.index[0].index_rep) {
         case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
            if (!reg_index_ok("input", operand->base.index[0].imm,
                              SHADER_MAX_INPUTS)) {
               reg = ureg_src(ureg_DECL_temporary(sx->ureg));
               break;
            }
            /* 没有 dcl_input 的 v# 是空寄存器（TGSI_FILE_NULL）：交给 ureg 会在
             * swizzle 处断言，发布构建则把空文件交给 tgsi_to_nir。 */
            if (!sx->inputs[operand->base.index[0].imm].declared) {
               SHADER_FATAL_FMT("input register v%u read without dcl_input",
                                operand->base.index[0].imm);
               reg = ureg_src(ureg_DECL_temporary(sx->ureg));
               break;
            }
            reg = sx->inputs[operand->base.index[0].imm].reg;
            break;
         case D3D10_SB_OPERAND_INDEX_RELATIVE: {
            struct ureg_src tmp =
               translate_relative_operand(sx, &operand->base.index[0].rel);
            reg = translate_input_indirect(sx, 0, tmp);
         }
            break;
         case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE: {
            struct ureg_src tmp =
               translate_relative_operand(sx, &operand->base.index[0].rel);
            reg = translate_input_indirect(sx, operand->base.index[0].imm, tmp);
         }
            break;
         default:
            /* XXX: Other index representations.
             */
            SHADER_FATAL("unsupported input index representation");
             reg = ureg_src(ureg_DECL_temporary(sx->ureg));

         }
      } else {
         if (operand->base.index_dim != 2) {
            SHADER_FATAL_FMT("input operand with %u index dimensions",
                             operand->base.index_dim);
            reg = ureg_src(ureg_DECL_temporary(sx->ureg));
            break;
         }

         switch (operand->base.index[1].index_rep) {
         case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
            if (!reg_index_ok("input", operand->base.index[1].imm,
                              SHADER_MAX_INPUTS)) {
               reg = ureg_src(ureg_DECL_temporary(sx->ureg));
               break;
            }
            reg = sx->inputs[operand->base.index[1].imm].reg;
            /* 没声明的 v[n][i] 在此处 File 为 0（TGSI_FILE_NULL），会在下面的
             * ureg_src_dimension() 里命中 assert(reg.File != TGSI_FILE_NULL)
             * 并中止进程；并入临时寄存器（dcl_base_input）的寄存器会是二维
             * 临时寄存器。这里回错，使整条着色器失败。 */
            if (reg.File != TGSI_FILE_INPUT) {
               SHADER_FATAL("geometry shader input register not declared as a per-vertex input");
               reg = ureg_src(ureg_DECL_temporary(sx->ureg));
            }
            break;
         case D3D10_SB_OPERAND_INDEX_RELATIVE: {
            /* 与一维输入的做法相同，走 translate_input_indirect 按寄存器号
             * 换算。直接用 ureg_src_indirect(sx->inputs[0].reg, tmp) 时，已声明
             * 的输入不是连续的 TGSI 输入就会读错寄存器，v[][0] 没声明时读到
             * 空寄存器。 */
            struct ureg_src tmp =
               translate_relative_operand(sx, &operand->base.index[1].rel);
            reg = translate_input_indirect(sx, 0, tmp);
         }
            break;
         case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE: {
            struct ureg_src tmp =
               translate_relative_operand(sx, &operand->base.index[1].rel);
            reg = translate_input_indirect(sx, operand->base.index[1].imm, tmp);
         }
            break;
         default:
            /* XXX: Other index representations.
             */
            SHADER_FATAL("unsupported input index representation");
          reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         }

         switch (operand->base.index[0].index_rep) {
         case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
            reg = ureg_src_dimension(reg, operand->base.index[0].imm);
            break;
         case D3D10_SB_OPERAND_INDEX_RELATIVE:{
            struct ureg_src tmp =
               translate_relative_operand(sx, &operand->base.index[0].rel);
            reg = ureg_src_dimension_indirect(reg, tmp, 0);
         }
            break;
         case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE: {
            struct ureg_src tmp =
               translate_relative_operand(sx, &operand->base.index[0].rel);
            reg = ureg_src_dimension_indirect(reg, tmp, operand->base.index[0].imm);
         }
            break;
         default:
            /* XXX: Other index representations.
             */
            SHADER_FATAL("unsupported input vertex-index representation");
          reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         }
      }
      break;

   case D3D10_SB_OPERAND_TYPE_INDEXABLE_TEMP:
      reg = translate_indexable_temp(sx, &operand->base);
      break;

   case D3D10_SB_OPERAND_TYPE_IMMEDIATE32:
      switch (format) {
      case OF_FLOAT:
         reg = ureg_imm4f(sx->ureg,
                          operand->imm[0].f32,
                          operand->imm[1].f32,
                          operand->imm[2].f32,
                          operand->imm[3].f32);
         break;
      case OF_INT:
         reg = ureg_imm4i(sx->ureg,
                          operand->imm[0].i32,
                          operand->imm[1].i32,
                          operand->imm[2].i32,
                          operand->imm[3].i32);
         break;
      case OF_UINT:
         reg = ureg_imm4u(sx->ureg,
                          operand->imm[0].u32,
                          operand->imm[1].u32,
                          operand->imm[2].u32,
                          operand->imm[3].u32);
         break;
      default:
         assert(0);
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
      }
      break;

   case D3D10_SB_OPERAND_TYPE_SAMPLER:
      if (operand->base.index_dim != 1) {
         SHADER_FATAL_FMT("sampler operand with %u index dimensions: s# takes "
                          "one index", operand->base.index_dim);
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }
      if (operand->base.index[0].imm >= SHADER_MAX_SAMPLERS) {
         SHADER_FATAL_FMT("sampler index %u is out of range",
                          operand->base.index[0].imm);
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }

      if (operand->base.index[0].index_rep ==
          D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
         reg = sx->samplers[operand->base.index[0].imm];
         break;
      }

      /* s[r1.y + 0]。采样器没有 dcl_sampler 时按基址
       * 就地声明一个；运行时采样器槽 = 基址 + 相对寄存器值，tgsi_to_nir 把
       * 它落成 nir_tex_src_sampler_offset。 */
      {
         unsigned base = operand->base.index[0].imm;

         if (ureg_src_is_undef(sx->samplers[base]))
            sx->samplers[base] = ureg_DECL_sampler(sx->ureg, base);
         reg = ureg_src_indirect(
            sx->samplers[base],
            translate_relative_operand(sx, &operand->base.index[0].rel));
      }
      break;

   case D3D10_SB_OPERAND_TYPE_RESOURCE:
      if (operand->base.index_dim != 1) {
         SHADER_FATAL_FMT("resource operand with %u index dimensions: t# takes "
                          "one index", operand->base.index_dim);
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }
      if (operand->base.index[0].imm >= SHADER_MAX_RESOURCES) {
         SHADER_FATAL_FMT("resource index %u is out of range",
                          operand->base.index[0].imm);
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }

      if (operand->base.index[0].index_rep ==
          D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
         reg = sx->sv[operand->base.index[0].imm];
         break;
      }

      /* t[r1.x + 0]。接口成员纹理在字节码里没有
       * dcl_resource，目标与返回类型在样本指令的扩展记号里，按基址补一次
       * 采样视图声明；运行时资源槽 = 基址 + 相对寄存器值。 */
      {
         unsigned base = operand->base.index[0].imm;

         if (!relative_resource_src(sx, base, &reg))
            reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         else
            reg = ureg_src_indirect(
               reg, translate_relative_operand(sx, &operand->base.index[0].rel));
      }
      break;

   case D3D11_SB_OPERAND_TYPE_THIS_POINTER:
      /* this[i] 是第 i 个类实例的指针数据，放在隐藏
       * 常量缓冲槽 14 的指针数据段。 */
      if (!Shader_tgsi_iface_this_src(sx, &operand->base, &reg))
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
      break;

   case D3D10_SB_OPERAND_TYPE_CONSTANT_BUFFER: {
      const struct Shader_operand *cb = &operand->base;

      if (cb->index_dim != 2) {
         SHADER_FATAL_FMT("constant buffer operand with %u index dimensions",
                          cb->index_dim);
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }

      /* index[1] 是向量下标。 */
      switch (cb->index[1].index_rep) {
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
         if (cb->index[1].imm >= SHADER_MAX_CONSTS) {
            SHADER_FATAL_FMT("constant buffer vector index %u is out of range",
                             cb->index[1].imm);
            reg = ureg_src(ureg_DECL_temporary(sx->ureg));
            break;
         }
         reg = ureg_src_register(TGSI_FILE_CONSTANT, cb->index[1].imm);
         break;
      case D3D10_SB_OPERAND_INDEX_RELATIVE:
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE:
         /* 相对下标的立即数部分同样按容量核对：TGSI 的寄存器号是 16 位有符号
          * 位域，ureg_src_register 对 32768 以上断言，断言关掉时截断。 */
         if (cb->index[1].imm >= SHADER_MAX_CONSTS) {
            SHADER_FATAL_FMT("constant buffer vector index %u + relative is out "
                             "of range", cb->index[1].imm);
            reg = ureg_src(ureg_DECL_temporary(sx->ureg));
            break;
         }
         reg = ureg_src_register(TGSI_FILE_CONSTANT, cb->index[1].imm);
         reg = ureg_src_indirect(
            reg, translate_relative_operand(sx, &cb->index[1].rel));
         break;
      default:
         SHADER_FATAL("unsupported constant-buffer vector index representation");
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }

      /* index[0] 是常量缓冲槽号。接口的类数据成员读 cb[this.x][this.y]，
       * 槽号是运行时值（this.x 是 uCBID），所以用 TGSI 的维度间接。
       *
       * 寄存器里放 "槽号 - 1"，维度的静态部分写 1：tgsi_to_nir 把寄存器的值
       * 直接当 UBO 号，收尾的 nir_lower_uniforms_to_ubo 再加 1；tgsi_exec 一侧
       * 的常量缓冲号是 1 + (槽号 - 1) = 槽号。这与 nir_to_tgsi 对动态 UBO 的
       * first_ubo 约定相同。槽号 0 时寄存器是 0xffffffff，加返回 1 仍是 0。 */
      switch (cb->index[0].index_rep) {
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
         if (cb->index[0].imm >= PIPE_MAX_CONSTANT_BUFFERS) {
            SHADER_FATAL_FMT("constant buffer slot %u is out of range",
                             cb->index[0].imm);
            reg = ureg_src(ureg_DECL_temporary(sx->ureg));
            break;
         }
         reg = ureg_src_dimension(reg, cb->index[0].imm);
         break;
      case D3D10_SB_OPERAND_INDEX_RELATIVE:
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE: {
         struct ureg_src slot =
            translate_relative_operand(sx, &cb->index[0].rel);
         struct ureg_dst adjusted = ureg_DECL_temporary(sx->ureg);

         reg = ureg_src_dimension_indirect(reg, ureg_src(adjusted), 1);
         /* UADD 在此刻发出，读这个槽的指令在它之后。 */
         ureg_UADD(sx->ureg, adjusted, slot,
                   ureg_imm1u(sx->ureg, cb->index[0].imm - 1));
      }
         break;
      default:
         SHADER_FATAL("unsupported constant-buffer slot representation");
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }

      break;
   }

   case D3D10_SB_OPERAND_TYPE_IMMEDIATE_CONSTANT_BUFFER:
      if (operand->base.index_dim != 1) {
         SHADER_FATAL_FMT("immediate constant buffer operand with %u index "
                          "dimensions: icb takes one index",
                          operand->base.index_dim);
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }
      /* 没有立即数常量缓冲（customdata 块）时 sx->imms 是空寄存器；立即数下标
       * 与相对下标的基址都要落在块内。 */
      if (ureg_src_is_undef(sx->imms)) {
         SHADER_FATAL_FMT("icb[%u] read without an immediate constant buffer "
                          "declaration", operand->base.index[0].imm);
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }
      if (operand->base.index[0].imm >= sx->icb_vec4s) {
         SHADER_FATAL_FMT("icb index %u is past the %u vec4 of the immediate "
                          "constant buffer", operand->base.index[0].imm,
                          sx->icb_vec4s);
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }

      switch (operand->base.index[0].index_rep) {
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
         reg = sx->imms;
         reg.Index += operand->base.index[0].imm;
         break;
      case D3D10_SB_OPERAND_INDEX_RELATIVE:
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE:
         /* icb[r0.x + n] 的基址是 n；RELATIVE 时 imm = 0
          *（ShaderParse.c parse_index）。 */
         reg = sx->imms;
         reg.Index += operand->base.index[0].imm;
         reg = ureg_src_indirect(
            reg,
            translate_relative_operand(sx, &operand->base.index[0].rel));
         break;
      default:
         /* XXX: Other index representations.
          */
         SHADER_FATAL("unsupported icb index representation");
          reg = ureg_src(ureg_DECL_temporary(sx->ureg));
      }
      break;

   case D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID:
      /* vPrim 没声明就读。这里不能把空寄存器交给 ureg（swizzle 会断言
       * 中止进程），记原因后读临时寄存器。 */
      if (ureg_src_is_undef(sx->prim_id)) {
         SHADER_FATAL("vPrim read without dcl_input vPrim");
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }
      reg = sx->prim_id;
      break;

   /* vGSInstanceID。与 vPrim 同一条写法：没声明就读要
    * 记原因，不能把空寄存器交给 ureg。移植自 ref/virtio-win-mesa 的
    * ShaderTGSI.c。 */
   case D3D11_SB_OPERAND_TYPE_INPUT_GS_INSTANCE_ID:
      if (ureg_src_is_undef(sx->gs_instance_id)) {
         SHADER_FATAL("vGSInstanceID read without dcl_input vGSInstanceID");
         reg = ureg_src(ureg_DECL_temporary(sx->ureg));
         break;
      }
      reg = sx->gs_instance_id;
      break;

   /* 覆盖输入。移植自 ref/virtio-win-mesa 的
    * ShaderTGSI.c。 */
   case D3D11_SB_OPERAND_TYPE_INPUT_COVERAGE_MASK:
      reg = get_sample_mask(sx);
      break;

   /* 计算阶段的四个线程编号。移植自 ref/virtio-win-mesa
    * 的 ShaderTGSI.c，取值与换算在 ShaderTGSI_cs.c。 */
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_GROUP_ID:
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID:
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP:
   case D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID_IN_GROUP_FLATTENED:
      reg = Shader_tgsi_cs_input(sx, operand);
      break;

   /* 外壳的编号输入与补丁阶段的输入。控制点编号
    * （22）读 INVOCATIONID，分叉与合并的实例号（23、24）读阶段实例号，
    * 输出控制点（26）读控制点阶段的输出数组，补丁常量（27）读先前写出的
    * 补丁输出。形状检查与出错原因都在 ShaderTGSI_hs.c。 */
   case D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT_ID:
   case D3D11_SB_OPERAND_TYPE_INPUT_FORK_INSTANCE_ID:
   case D3D11_SB_OPERAND_TYPE_INPUT_JOIN_INSTANCE_ID:
   case D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT:
   case D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT:
   /* 域着色器的域坐标（SV_DomainLocation）。 */
   case D3D11_SB_OPERAND_TYPE_INPUT_DOMAIN_POINT:
      reg = Shader_tgsi_hs_src_operand(sx, operand);
      break;

   default:
      reg = ureg_src(translate_operand(sx, &operand->base, 0));
   }

   reg = ureg_swizzle(reg,
                      operand->swizzle[0],
                      operand->swizzle[1],
                      operand->swizzle[2],
                      operand->swizzle[3]);

   switch (operand->modifier) {
   case D3D10_SB_OPERAND_MODIFIER_NONE:
      break;
   case D3D10_SB_OPERAND_MODIFIER_NEG:
      reg = ureg_negate(reg);
      break;
   case D3D10_SB_OPERAND_MODIFIER_ABS:
      reg = ureg_abs(reg);
      break;
   case D3D10_SB_OPERAND_MODIFIER_ABSNEG:
      reg = ureg_negate(ureg_abs(reg));
      break;
   default:
      assert(0);
   }

   return reg;
}

/* SM5 翻译在另一个编译单元（ShaderTGSI_sm5.c）。操作数翻译
 * 函数 translate_dst_operand、translate_src_operand 是本文件的 static 函数，
 * 这里只加导出壳，翻译逻辑不动。 */
struct ureg_dst
Shader_tgsi_translate_dst(struct Shader_xlate *sx,
                          const struct Shader_dst_operand *operand,
                          bool saturate)
{
   return translate_dst_operand(sx, operand, saturate);
}

struct ureg_src
Shader_tgsi_translate_src(struct Shader_xlate *sx,
                          const struct Shader_src_operand *operand,
                          enum dx10_opcode_format format)
{
   return translate_src_operand(sx, operand, format);
}

static uint
translate_resource_dimension(D3D10_SB_RESOURCE_DIMENSION dim)
{
   switch (dim) {
   case D3D10_SB_RESOURCE_DIMENSION_UNKNOWN:
      return TGSI_TEXTURE_UNKNOWN;
   case D3D10_SB_RESOURCE_DIMENSION_BUFFER:
      return TGSI_TEXTURE_BUFFER;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE1D:
      return TGSI_TEXTURE_1D;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE2D:
      return TGSI_TEXTURE_2D;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE2DMS:
      return TGSI_TEXTURE_2D_MSAA;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE3D:
      return TGSI_TEXTURE_3D;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURECUBE:
      return TGSI_TEXTURE_CUBE;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE1DARRAY:
      return TGSI_TEXTURE_1D_ARRAY;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE2DARRAY:
      return TGSI_TEXTURE_2D_ARRAY;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURE2DMSARRAY:
      return TGSI_TEXTURE_2D_ARRAY_MSAA;
   case D3D10_SB_RESOURCE_DIMENSION_TEXTURECUBEARRAY:
      return TGSI_TEXTURE_CUBE_ARRAY;
   default:
      assert(0);
      return TGSI_TEXTURE_UNKNOWN;
   }
}

/* 相对下标的资源操作数（接口成员纹理）在字节码里没有
 * dcl_resource，目标与返回类型来自样本指令的扩展记号。第一次遇到时按基址
 * 声明一个采样视图；同一槽上已有同形声明时复用，形状不同时写原因丢整条
 * 着色器（同一个 D3D 槽不可能同时是两种目标）。 */
static bool
relative_resource_src(struct Shader_xlate *sx, unsigned base,
                      struct ureg_src *reg)
{
   const struct Shader_opcode *opcode = sx->cur_opcode;
   unsigned target;
   enum tgsi_return_type ret[4];

   /* 形状只由指令决定：没有 dcl_resource 时两者都必须在指令上。 */
   if (!opcode || !opcode->has_ext_resource_dim ||
       !opcode->has_ext_return_type) {
      SHADER_FATAL_FMT("resource %u is read with a relative index without a "
                       "dcl_resource; the instruction must carry the resource "
                       "dimension and the return type", base);
      return false;
   }

   target = translate_resource_dimension(opcode->ext_resource_dim);
   for (unsigned i = 0; i < 4; i++)
      ret[i] = trans_dcl_ret_type(opcode->dcl_resource_ret_type[i]);

   if (!ureg_src_is_undef(sx->sv[base])) {
      /* 已有声明（dcl_resource 或本函数先前声明的）：形状相同才能共用，
       * 否则同一个 D3D 槽会被当成两种资源。 */
      bool same = sx->resources[base].target == target;

      for (unsigned i = 0; i < 4; i++)
         same = same && sx->resources[base].ret_types[i] == (uint)ret[i];
      if (!same) {
         SHADER_FATAL_FMT("resource %u is declared as texture target %u and "
                          "read with a relative index as target %u",
                          base, sx->resources[base].target, target);
         return false;
      }
      *reg = sx->sv[base];
      return true;
   }

   sx->resources[base].target = target;
   for (unsigned i = 0; i < 4; i++)
      sx->resources[base].ret_types[i] = ret[i];
   sx->sv[base] = ureg_DECL_sampler_view(sx->ureg, base, target,
                                         ret[0], ret[1], ret[2], ret[3]);
   *reg = sx->sv[base];
   return true;
}

static uint
texture_dim_from_tgsi_target(unsigned tgsi_target)
{
   switch (tgsi_target) {
   case TGSI_TEXTURE_BUFFER:
   case TGSI_TEXTURE_1D:
   case TGSI_TEXTURE_1D_ARRAY:
      return 1;
   case TGSI_TEXTURE_2D:
   case TGSI_TEXTURE_2D_MSAA:
   case TGSI_TEXTURE_CUBE:
   case TGSI_TEXTURE_CUBE_ARRAY: /* 宽、高取倒数，立方体个数与 mip 数不取 */
   case TGSI_TEXTURE_2D_ARRAY:
   case TGSI_TEXTURE_2D_ARRAY_MSAA:
      return 2;
   case TGSI_TEXTURE_3D:
      return 3;
   case TGSI_TEXTURE_UNKNOWN:
   default:
      /* 调用方回错并写原因（断言会终止宿主进程）。 */
      return 0;
   }
}

static bool
operand_is_scalar(const struct Shader_src_operand *operand)
{
   return operand->swizzle[0] == operand->swizzle[1] &&
          operand->swizzle[1] == operand->swizzle[2] &&
          operand->swizzle[2] == operand->swizzle[3];
}

/* 接口的 fcall 也要登记 CAL 与 BGNSUB 的标号，所以这两个
 * 函数供本文件与 ShaderTGSI_iface.c 共用（声明在 ShaderTGSI_priv.h）。表满时
 * 写原因丢整条着色器，不断言；一次 fcall 会为每张函数表各发一条 CAL，比 SM4
 * 的调用密，容量按 D3D 指令条数的量级放宽。 */
void
Shader_tgsi_add_call(struct Shader_xlate *sx,
                     unsigned d3d_label,
                     unsigned tgsi_label_token)
{
   /* 表满时翻倍。接口的一条 fcall 为它的每张函数表各发一条 CAL，CAL 的个数
    * 不受 SDK 的调用点上限约束（调用点按 fcall 计，见 ShaderTGSI_iface.c）。 */
   if (sx->num_calls >= sx->max_calls) {
      unsigned new_max = sx->max_calls ? 2 * sx->max_calls : 64;
      struct Shader_call *calls =
         REALLOC(sx->calls, sx->max_calls * sizeof *calls,
                 new_max * sizeof *calls);

      if (!calls) {
         SHADER_FATAL_FMT("out of memory for %u call sites (CAL to label %u)",
                          new_max, d3d_label);
         return;
      }
      sx->calls = calls;
      sx->max_calls = new_max;
   }

   sx->calls[sx->num_calls].d3d_label = d3d_label;
   sx->calls[sx->num_calls].tgsi_label_token = tgsi_label_token;
   sx->num_calls++;
}

void
Shader_tgsi_add_label(struct Shader_xlate *sx,
                      unsigned d3d_label,
                      unsigned tgsi_insn_no)
{
   if (sx->num_labels >= sx->max_labels) {
      SHADER_FATAL("too many labels in one shader");
      return;
   }

   sx->labels[sx->num_labels].d3d_label = d3d_label;
   sx->labels[sx->num_labels].tgsi_insn_no = tgsi_insn_no;
   sx->num_labels++;
}


/* SM 4.1 "rasterizer"（当前渲染目标）的采样数 = CONST[RASTER_CB][0].x
 *（uint；前端在 SetRenderTargets 时写，Shader.cpp 按着色器需要绑到对应阶段） */
static struct ureg_src
raster_sample_count(struct Shader_xlate *sx)
{
   struct ureg_src reg;

   if (!sx->raster_cb_declared) {
      ureg_DECL_constant2D(sx->ureg, 0, 0, D3D10UMD_RASTER_CB_SLOT);
      sx->raster_cb_declared = true;
   }
   reg = ureg_src_register(TGSI_FILE_CONSTANT, 0);
   reg = ureg_src_dimension(reg, D3D10UMD_RASTER_CB_SLOT);
   return ureg_scalar(reg, TGSI_SWIZZLE_X);
}

/* 资源操作数本身（SVIEW，不带 D3D 的 swizzle——ureg_swizzle 是复合，
 * 恒等 swizzle 去不掉已有的，这里直接改字段；swizzle 由调用方作用于结果） */
static struct ureg_src
resource_src_noswizzle(struct Shader_xlate *sx,
                       const struct Shader_src_operand *operand)
{
   struct ureg_src reg = translate_src_operand(sx, operand, OF_UINT);

   reg.SwizzleX = TGSI_SWIZZLE_X;
   reg.SwizzleY = TGSI_SWIZZLE_Y;
   reg.SwizzleZ = TGSI_SWIZZLE_Z;
   reg.SwizzleW = TGSI_SWIZZLE_W;
   return reg;
}

static void
sample_ureg_emit(struct ureg_program *ureg,
                 unsigned tgsi_opcode,
                 unsigned num_src,
                 struct Shader_opcode *opcode,
                 struct ureg_dst dst,
                 struct ureg_src *src)
{
   unsigned num_offsets = 0;
   struct tgsi_texture_offset texoffsets;

   memset(&texoffsets, 0, sizeof texoffsets);

   if (opcode->imm_texel_offset.u ||
       opcode->imm_texel_offset.v ||
       opcode->imm_texel_offset.w) {
      struct ureg_src offsetreg;
      num_offsets = 1;
      /* don't actually always need all 3 values */
      offsetreg = ureg_imm3i(ureg,
                             opcode->imm_texel_offset.u,
                             opcode->imm_texel_offset.v,
                             opcode->imm_texel_offset.w);
      texoffsets.File = offsetreg.File;
      texoffsets.Index = offsetreg.Index;
      texoffsets.SwizzleX = offsetreg.SwizzleX;
      texoffsets.SwizzleY = offsetreg.SwizzleY;
      texoffsets.SwizzleZ = offsetreg.SwizzleZ;
   }

   ureg_tex_insn(ureg,
                 tgsi_opcode,
                 &dst, 1,
                 TGSI_TEXTURE_UNKNOWN,
                 &texoffsets, num_offsets,
                 src, num_src);
}

typedef void (*unary_ureg_func)(struct ureg_program *ureg, struct ureg_dst dst,
                                struct ureg_src src);
static void
expand_unary_to_scalarf(struct ureg_program *ureg, unary_ureg_func func,
                        struct Shader_xlate *sx, struct Shader_opcode *opcode)
{
   struct ureg_dst tmp = ureg_DECL_temporary(ureg);
   struct ureg_dst dst = translate_dst_operand(sx, &opcode->dst[0],
                                               opcode->saturate);
   struct ureg_src src = translate_src_operand(sx, &opcode->src[0], OF_FLOAT);
   struct ureg_dst scalar_dst;
   ureg_MOV(ureg, tmp, src);
   src = ureg_src(tmp);

   scalar_dst = ureg_writemask(dst, TGSI_WRITEMASK_X);
   if (scalar_dst.WriteMask != TGSI_WRITEMASK_NONE) {
      func(ureg, scalar_dst,
           ureg_scalar(src, TGSI_SWIZZLE_X));
   }
   scalar_dst = ureg_writemask(dst, TGSI_WRITEMASK_Y);
   if (scalar_dst.WriteMask != TGSI_WRITEMASK_NONE) {
      func(ureg, scalar_dst,
           ureg_scalar(src, TGSI_SWIZZLE_Y));
   }
   scalar_dst = ureg_writemask(dst, TGSI_WRITEMASK_Z);
   if (scalar_dst.WriteMask != TGSI_WRITEMASK_NONE) {
      func(ureg, scalar_dst,
           ureg_scalar(src, TGSI_SWIZZLE_Z));
   }
   scalar_dst = ureg_writemask(dst, TGSI_WRITEMASK_W);
   if (scalar_dst.WriteMask != TGSI_WRITEMASK_NONE) {
      func(ureg, scalar_dst,
           ureg_scalar(src, TGSI_SWIZZLE_W));
   }
   ureg_release_temporary(ureg, tmp);
}

void
Shader_tgsi_fatal(const char *function, unsigned line, const char *fmt, ...)
{
   /* 解析层的原因（SHADER_PARSE_ERROR_MAX）再加阶段与取值放得下。
    * dx10_shader_fatal 保存的是拷贝，这里用栈上的缓冲。 */
   char reason[SHADER_PARSE_ERROR_MAX + 96];
   va_list ap;

   if (dx10_shader_fatal_reason())
      return;

   va_start(ap, fmt);
   vsnprintf(reason, sizeof reason, fmt, ap);
   va_end(ap);
   dx10_shader_fatal(function, line, reason);
}

/* 5.0 操作码（编号 113 起）的唯一分派入口。外壳的阶段标记、声明与实例数在
 * 外壳与域里交 ShaderTGSI_hs.c，其余交 ShaderTGSI_sm5.c。opcode_xlate 表只
 * 填到 4.1，5.0 的下标落在未初始化的表项上，不能按表翻。失败时分派函数已写
 * 原因，返回值不再需要。 */
static void
translate_sm5_opcode(struct Shader_xlate *sx,
                     D3D10_SB_TOKENIZED_PROGRAM_TYPE shader_type,
                     const struct Shader_opcode *opcode)
{
   if ((shader_type == D3D11_SB_HULL_SHADER ||
        shader_type == D3D11_SB_DOMAIN_SHADER) &&
       Shader_tgsi_opcode_is_hs_stage(opcode->type))
      (void)Shader_tgsi_hs_opcode(sx, opcode);
   else
      (void)Shader_tgsi_sm5_opcode(sx, opcode);
}

/* 翻译结束时交给建着色器入口的信息。只在翻译成功时调。 */
static void
xlate_fill_info(const struct Shader_xlate *sx, struct Shader_tgsi_info *info)
{
   memset(info, 0, sizeof *info);
   info->input_control_points = Shader_tgsi_hs_input_control_points(sx);
   info->uses_raster_cb = sx->raster_cb_declared;
   info->tgsm_bytes = Shader_tgsi_cs_shared_bytes(sx);
   Shader_tgsi_uav_counter_map_get(sx, info->uav_counter_map);
   for (unsigned r = 0; r < SHADER_MAX_OUTPUTS && r < 32; r++) {
      if (sx->outputs[r].mirror_declared && !sx->outputs[r].generic)
         info->register_mirrors |= 1u << r;
   }
}

/* 释放一次翻译的全部分配：两个大表、调用与标号表、子翻译文件的状态。
 * 接口状态挂着随声明分配的列表，由 Shader_tgsi_iface_release 释放；其余
 * 子状态是平铺的数据。 */
static void
xlate_release(struct Shader_xlate *sx)
{
   FREE(sx->labels);
   FREE(sx->calls);
   FREE(sx->indexable_temp_counts);
   FREE(sx->indexable_temp_offsets);
   FREE(sx->temps);
   Shader_tgsi_iface_release(sx);
   FREE(sx->hs);
   FREE(sx->uav);
   FREE(sx->cs);
}

/* 裁剪与剔除距离的输出排布先取 DDI 签名：顶点、几何着色器取 10 形状的输出
 * 签名，域取三段签名的输出段（域总带签名，见 Shader_tgsi_hs_begin）。顶点、
 * 几何着色器没有签名时按字节码的声明求。只有输出一侧有排布：读距离的下一
 * 阶段（几何、外壳、域、像素着色器）按寄存器号读上游另写的 GENERIC[#]
 *（dcl_gs_generic_input、Shader_tgsi_hs_dcl_input、dcl_ps_siv_input），外壳的
 * 控制点输出也是普通的 GENERIC[#]，它们的签名不在这里用。 */
static void
clip_cull_from_signatures(struct Shader_xlate *sx)
{
   const D3D10DDIARG_STAGE_IO_SIGNATURES *sig = sx->signatures;
   const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *tess = sx->tess_signatures;

   if (sig && (sx->shader_type == D3D10_SB_VERTEX_SHADER ||
               sx->shader_type == D3D10_SB_GEOMETRY_SHADER))
      clip_cull_from_sig10(&sx->clip_out, "output", sig->pOutputSignature,
                           sig->NumOutputSignatureEntries);
   if (tess && sx->shader_type == D3D11_SB_DOMAIN_SHADER)
      clip_cull_from_sig11(&sx->clip_out, "output", tess->pOutputSignature,
                           tess->NumOutputSignatureEntries);
}

/* customdata 块（D3D10_SB_OPCODE_CUSTOMDATA）不是指令：立即数常量缓冲在这里
 * 声明，其余的类（注释、调试信息、着色器消息等）解析层已按长度跳过，这里不做
 * 事。主循环在外壳与计算的指令前钩子之前调它，块出现在补丁阶段标记与实例数
 * 声明之间时也不会提前打开阶段。 */
static void
translate_customdata(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   if (opcode->customdata._class !=
       D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER)
      return;

   const unsigned vec4s = (opcode->customdata.u.constbuf.count + 3) / 4;

   /* D3D 的立即数常量缓冲至多 4096 个 vec4
    * [SDK: um/d3d11.h 的 D3D11_REQ_IMMEDIATE_CONSTANT_BUFFER_ELEMENT_COUNT]，
    * TGSI 的立即数也只有 4096 个 vec4，块本身超过时写块的大小。
    * 与字面量合起来超过时由翻译结束时的 ureg_has_error 回错。 */
   if (vec4s > SHADER_MAX_IMMEDIATE_VEC4) {
      SHADER_FATAL_FMT("immediate constant buffer of %u dwords (%u vec4) "
                       "exceeds %u vec4", opcode->customdata.u.constbuf.count,
                       vec4s, (unsigned)SHADER_MAX_IMMEDIATE_VEC4);
      return;
   }
   sx->imms = ureg_DECL_immediate_block_uint(sx->ureg,
                                             opcode->customdata.u.constbuf.data,
                                             opcode->customdata.u.constbuf.count);
   sx->icb_vec4s = vec4s;
}

/* 外壳与域的两个入口由 ShaderTGSI_hs.c 提供。原型通常写在 ShaderTGSI_priv.h，
 * 这里写在文件内：这两个入口只给本文件的翻译主循环用，头文件里不声明。 */
void
Shader_tgsi_hs_set_phase_return(struct Shader_xlate *sx, bool seen);
void
Shader_tgsi_hs_phase_return(struct Shader_xlate *sx,
                            const struct Shader_opcode *opcode);

/* 主翻译循环之前扫一遍令牌流：子程序之外有没有阶段内的返回，也就是有没有
 * 会提前结束本阶段的 ret、retc。判定与翻译走同一份嵌套定义：
 *  - 任一 retc 算（外壳里它翻成有条件地跳出阶段的单趟循环）；
 *  - 嵌套（if、loop、switch）里的 ret 算；
 *  - 不在嵌套里的 ret，后面紧跟的不是阶段标记（hs_control_point_phase、
 *    hs_fork_phase、hs_join_phase）、label 或流末尾时算——紧跟阶段标记的那一条
 *    是 D3D 每个阶段的收尾 ret，紧跟 label 的那一条是主程序的最后一条。
 * 第一个 label 之后是子程序体，里面的返回返回调用方，不是阶段内的返回；
 * 子程序体排在主程序之后，所以扫到这里就可以停。
 *
 * 外壳没有阶段内返回时，阶段体不包单趟循环，TGSI 与改动前逐条相同；域没有
 * 阶段内返回时，条件块里的 ret 一条也没有，什么都不变。 */
static bool
shader_has_phase_return(const struct Shader_parser *parser)
{
   /* 副本：扫描不能动主循环的解析位置。解析层只读 code 与 header。 */
   struct Shader_parser scan = *parser;
   struct Shader_opcode opcode;
   unsigned depth = 0;
   bool pending_ret = false;   /* 嵌套外的 ret，等下一个操作码定性质 */
   bool found = false;

   while (!found && Shader_parse_opcode(&scan, &opcode)) {
      bool phase_marker =
         opcode.type == DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE ||
         opcode.type == DX11_SM5_OPCODE_HS_FORK_PHASE ||
         opcode.type == DX11_SM5_OPCODE_HS_JOIN_PHASE;

      if (pending_ret) {
         pending_ret = false;
         /* 后面不是阶段标记或 label：这条 ret 提前结束了阶段。 */
         if (!phase_marker && opcode.type != D3D10_SB_OPCODE_LABEL)
            found = true;
      }

      if (!found && opcode.type == D3D10_SB_OPCODE_LABEL) {
         /* 子程序体从这里开始，后面都不是阶段内的返回。 */
         Shader_opcode_free(&opcode);
         break;
      }

      if (!found) {
         switch (opcode.type) {
         case D3D10_SB_OPCODE_RETC:
            found = true;
            break;
         case D3D10_SB_OPCODE_RET:
            if (depth != 0)
               found = true;
            else
               pending_ret = true;
            break;
         case D3D10_SB_OPCODE_IF:
         case D3D10_SB_OPCODE_LOOP:
         case D3D10_SB_OPCODE_SWITCH:
            depth++;
            break;
         case D3D10_SB_OPCODE_ENDIF:
         case D3D10_SB_OPCODE_ENDLOOP:
         case D3D10_SB_OPCODE_ENDSWITCH:
            if (depth)
               depth--;
            break;
         default:
            break;
         }
      }
      Shader_opcode_free(&opcode);
   }

   return found;
}

/* 外壳阶段里的 ret 是不是阶段收尾的那一条：后面紧跟阶段标记、label 或已是流
 * 末尾。这一类 ret 由阶段体的收尾 BRK 完成同样的事（跳出的都是阶段体的单趟
 * 循环），翻译时不再单独发 BRK；shader_has_phase_return 也按这一条把它们排除
 * 在"阶段内返回"之外，两边同一口径。预扫描与翻译都只看下一个操作码，扫描用
 * 解析器的副本，不动主循环的位置。 */
static bool
shader_ret_ends_phase(struct Shader_parser *parser)
{
   struct Shader_parser scan = *parser;
   struct Shader_opcode next;
   bool ends = true;   /* 流末尾：后面没有指令，这一条就是阶段收尾 */

   if (Shader_parse_opcode(&scan, &next)) {
      ends = next.type == DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE ||
             next.type == DX11_SM5_OPCODE_HS_FORK_PHASE ||
             next.type == DX11_SM5_OPCODE_HS_JOIN_PHASE ||
             next.type == D3D10_SB_OPCODE_LABEL;
      Shader_opcode_free(&next);
   }

   return ends;
}

/* 翻译主体。tess_signatures 是外壳与域创建入口传进的 DDI 签名，signatures
 * 是顶点、几何、像素着色器的输入输出签名；其它阶段对应参数为 NULL。info
 * 非空时，翻译成功后填入元数据（失败时各项为 0）。 */
static const struct tgsi_token *
tgsi_translate(const unsigned *code,
               unsigned *output_mapping,
               const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *tess_signatures,
               const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures,
               struct Shader_tgsi_info *info)
{
   struct Shader_xlate sx;
   struct Shader_parser parser;
   struct ureg_program *ureg = NULL;
   struct Shader_opcode opcode;
   const struct tgsi_token *tokens = NULL;
   uint nr_tokens;
   bool shader_dumped = false;
   bool inside_sub = false;
   /* 外壳与域：子程序之外有没有阶段内的返回（预扫描得出，见
    * shader_has_phase_return）。外壳据此决定阶段体要不要包单趟循环，域的
    * 条件块里的 ret 发不发也按它。 */
   bool phase_return = false;
   /* 域的 if 之外的两层：loop 与 switch 的嵌套深度（if 用上面的 if_depth）。
    * 域的 ret 在这个深度不为 0 时结束整个着色器。 */
   unsigned flow_depth = 0;
   /* 正在打开的 if 各留一个待修补的标号令牌：if 的 UIF 指向 ELSE 或
    * ENDIF，else 的 ELSE 指向 ENDIF。tgsi_to_nir 按 UIF/ELSE/ENDIF 的结构
    * 还原分支、不看标号；软件屏的 tgsi_exec 在没有分量走这一支时跳到标号，
    * 标号留 0 会跳回指令 0，条件栈越压越深直到断言。层数上限是 D3D 的
    * 流控嵌套上限。 */
   unsigned if_labels[D3D10_COMMONSHADER_FLOWCONTROL_NESTING_LIMIT];
   unsigned if_depth = 0;
   uint i, j;

   memset(&sx, 0, sizeof sx);
   sx.tess_signatures = tess_signatures;
   sx.signatures = signatures;
   sx.output_mapping = output_mapping;
   dx10_shader_fatal_reset();
   if (info) {
      memset(info, 0, sizeof *info);
      memset(info->uav_counter_map, UAV_COUNTER_SLOT_NONE,
             sizeof info->uav_counter_map);
   }

   /* temps 与两张可下标临时寄存器表放堆上（各 4096 项，放栈上会使栈帧过大，
    * dwm 里有栈溢出的风险）。所有分配在 xlate_release 里一起释放。 */
   sx.temps = (struct ureg_dst *)CALLOC(SHADER_MAX_TEMPS,
                                        sizeof(struct ureg_dst));
   sx.indexable_temp_offsets = (uint *)CALLOC(SHADER_MAX_INDEXABLE_TEMPS,
                                              sizeof(uint));
   sx.indexable_temp_counts = (uint *)CALLOC(SHADER_MAX_INDEXABLE_TEMPS,
                                             sizeof(uint));
   if (!sx.temps || !sx.indexable_temp_offsets || !sx.indexable_temp_counts) {
      SHADER_FATAL("out of memory for temp tables");
      goto out;
   }

   Shader_parse_init(&parser, code);

   /* 外壳与域先扫一遍：有没有阶段内的返回决定外壳的阶段体要不要包单趟
    * 循环（下面交给 Shader_tgsi_hs_set_phase_return），域的条件块里的 ret
    * 发不发也按它。 */
   if (parser.header.type == D3D11_SB_HULL_SHADER ||
       parser.header.type == D3D11_SB_DOMAIN_SHADER)
      phase_return = shader_has_phase_return(&parser);

   if (st_debug & ST_DEBUG_TGSI) {
      dx10_shader_dump_tokens(code);
      shader_dumped = true;
   }

   /* CAL 的修补表按需增长（Shader_tgsi_add_call）：接口的一次 fcall 会为每张
    * 函数表各发一条 CAL。标号表按 SDK 的 D3D11_SHADER_MAX_INTERFACE_CALL_SITES
    *（4096）定长，函数体的个数不受 SM4 的 64 个标号限制；超出时
    * Shader_tgsi_add_label 写原因丢整条着色器。 */
   sx.max_calls = 256;
   sx.calls = (struct Shader_call *)MALLOC(sx.max_calls *
                                           sizeof(struct Shader_call));
   sx.num_calls = 0;

   sx.max_labels = 4096;
   sx.labels = (struct Shader_label *)MALLOC(sx.max_labels *
                                             sizeof(struct Shader_label));
   sx.num_labels = 0;

   if (!sx.calls || !sx.labels) {
      SHADER_FATAL_FMT("out of memory for the call and label tables (%u "
                       "entries each)", sx.max_calls);
      goto out;
   }

   /* Header. */
   switch (parser.header.type) {
   case D3D10_SB_PIXEL_SHADER:
      ureg = ureg_create(MESA_SHADER_FRAGMENT);
      break;
   case D3D10_SB_VERTEX_SHADER:
      ureg = ureg_create(MESA_SHADER_VERTEX);
      break;
   case D3D10_SB_GEOMETRY_SHADER:
      ureg = ureg_create(MESA_SHADER_GEOMETRY);
      break;
   case D3D11_SB_COMPUTE_SHADER:
      /* 计算着色器放行 cs_4_0、cs_4_1 与 cs_5_0。cs_4_x 是 vs_4_x 的指令集
       * 加计算着色器的四个线程号输入、一个 UAV、原始与结构化缓冲的声明与
       * 读写、结构化的组共享内存和 sync，这些都是 cs_5_0 已有的操作码与
       * 操作数编码，翻译与 cs_5_0 走同一条路 [参考: ext-src/d3d11-functional-spec/
       * D3D11_3_FunctionalSpec.htm 18.7.2.5 节 "Compute Shaders on Downlevel HW:
       * cs_4_0/cs_4_1"]。11_0 设备照样收 cs_4_x：DXSDK 的 NBodyGravityCS11、
       * HDRToneMappingCS11 与 ComputeShaderSort11 只编 cs_4_0。 */
      if (parser.header.major_version != 5 &&
          !(parser.header.major_version == 4 &&
            parser.header.minor_version <= 1)) {
         SHADER_FATAL_FMT("compute shader %u.%u is not supported (4.0, 4.1 "
                          "and 5.0 only)",
                          parser.header.major_version,
                          parser.header.minor_version);
         break;
      }
      ureg = ureg_create(MESA_SHADER_COMPUTE);
      break;
   case D3D11_SB_HULL_SHADER:
      /* 外壳着色器 5.0 放行；声明与控制点、分叉、合并
       * 三个阶段由 ShaderTGSI_hs.c 折成一个 TGSI 外壳程序。 */
      if (parser.header.major_version != 5) {
         SHADER_FATAL_FMT("hull shader %u.%u is not supported (5.0 only)",
                          parser.header.major_version,
                          parser.header.minor_version);
         break;
      }
      ureg = ureg_create(MESA_SHADER_TESS_CTRL);
      /* 外壳与域的输入输出声明要能指定任意寄存器范围（补丁输出按通道
       * 数组声明）。 */
      if (ureg)
         ureg_set_any_inout_decl_range(ureg, true);
      break;
   case D3D11_SB_DOMAIN_SHADER:
      /* 域着色器 5.0 放行。域没有阶段，输入（域坐标、
       * 控制点、补丁常量与细分因子）与三个细分声明由 ShaderTGSI_hs.c
       * 翻译，声明换算成 TES_* 属性。 */
      if (parser.header.major_version != 5) {
         SHADER_FATAL_FMT("domain shader %u.%u is not supported (5.0 only)",
                          parser.header.major_version,
                          parser.header.minor_version);
         break;
      }
      ureg = ureg_create(MESA_SHADER_TESS_EVAL);
      /* 域的补丁输入按通道声明，要能指定任意寄存器范围。 */
      if (ureg)
         ureg_set_any_inout_decl_range(ureg, true);
      break;
   default:
      SHADER_FATAL_FMT("unsupported shader program type %u",
                       (unsigned)parser.header.type);
      break;
   }

   /* 头部放行失败时 ureg 为空，与末尾的失败出口一样由 Create*Shader 上报。 */
   if (!ureg) {
      if (!shader_dumped) {
         dx10_shader_dump_tokens(code);
         shader_dumped = true;
      }
      goto out;
   }

   sx.ureg = ureg;
   sx.shader_type = parser.header.type;

   /* 各子翻译文件的状态每次翻译从空状态开始，并记下阶段给各自的检查用。 */
   if (!Shader_tgsi_cs_begin(&sx, parser.header.type) ||
       !Shader_tgsi_uav_begin(&sx, parser.header.type) ||
       !Shader_tgsi_hs_begin(&sx, parser.header.type) ||
       !Shader_tgsi_iface_begin(&sx, parser.header.type))
      goto out;

   /* 预扫描的结果交给外壳：有阶段内返回时每个阶段体包一个单趟循环。 */
   Shader_tgsi_hs_set_phase_return(&sx, phase_return);

   clip_cull_from_signatures(&sx);

   while (Shader_parse_opcode(&parser, &opcode)) {
      const struct dx10_opcode_xlate *ox;

      /* 接口成员纹理没有 dcl_resource，操作数翻译要按
       * 当前指令的扩展记号补声明。 */
      sx.cur_opcode = &opcode;

      /* 每条指令走同一个顺序：解析失败的写原因；customdata 块不是指令，单独
       * 处理；否则先让外壳打开挂起的补丁阶段，再按操作码分派（5.0 操作码只经
       * translate_sm5_opcode 一个入口），最后到循环末尾的收尾。 */
      if (opcode.unsupported) {
         /* 原因取解析层记下的第一条（含操作码名字与编号）。parser.error 在
          * 下一次解析时可能改写，抄进失败原因。 */
         const char *parse_error = Shader_parse_error(&parser);

         if (parse_error[0])
            SHADER_FATAL_FMT("%s", parse_error);
         else
            SHADER_FATAL_FMT("opcode %u was rejected by the parser without a "
                             "reason", (unsigned)opcode.type);
         goto next_opcode;
      }

      if (opcode.type == D3D10_SB_OPCODE_CUSTOMDATA) {
         translate_customdata(&sx, &opcode);
         goto next_opcode;
      }

      Shader_tgsi_hs_before_opcode(&sx, opcode.type);
      Shader_tgsi_cs_before_opcode(&sx, opcode.type);

      /* 域的返回按 if/loop/switch 的嵌套深度决定发不发（见下面 RET 分支）：
       * 两层循环（loop、switch）在这里计，if 用 if_depth。 */
      if (parser.header.type == D3D11_SB_DOMAIN_SHADER) {
         switch (opcode.type) {
         case D3D10_SB_OPCODE_LOOP:
         case D3D10_SB_OPCODE_SWITCH:
            flow_depth++;
            break;
         case D3D10_SB_OPCODE_ENDLOOP:
         case D3D10_SB_OPCODE_ENDSWITCH:
            if (flow_depth)
               flow_depth--;
            break;
         default:
            break;
         }
      }

      if (Shader_tgsi_opcode_is_sm5(opcode.type)) {
         translate_sm5_opcode(&sx, parser.header.type, &opcode);
         goto next_opcode;
      }

      assert(opcode.type < D3D10_SB_NUM_OPCODES);
      ox = &opcode_xlate[opcode.type];

      switch (opcode.type) {
      case D3D10_SB_OPCODE_EXP:
         expand_unary_to_scalarf(ureg, ureg_EX2, &sx, &opcode);
         break;
      case D3D10_SB_OPCODE_SQRT:
         expand_unary_to_scalarf(ureg, ureg_SQRT, &sx, &opcode);
         break;
      case D3D10_SB_OPCODE_RSQ:
         expand_unary_to_scalarf(ureg, ureg_RSQ, &sx, &opcode);
         break;
      case D3D10_SB_OPCODE_LOG:
         expand_unary_to_scalarf(ureg, ureg_LG2, &sx, &opcode);
         break;
      case D3D10_SB_OPCODE_IMUL:
         if (opcode.dst[0].base.type != D3D10_SB_OPERAND_TYPE_NULL) {
            ureg_IMUL_HI(ureg,
                        translate_dst_operand(&sx, &opcode.dst[0], opcode.saturate),
                        translate_src_operand(&sx, &opcode.src[0], OF_INT),
                        translate_src_operand(&sx, &opcode.src[1], OF_INT));
         }

         if (opcode.dst[1].base.type != D3D10_SB_OPERAND_TYPE_NULL) {
            ureg_UMUL(ureg,
                      translate_dst_operand(&sx, &opcode.dst[1], opcode.saturate),
                      translate_src_operand(&sx, &opcode.src[0], OF_INT),
                      translate_src_operand(&sx, &opcode.src[1], OF_INT));
         }

         break;

      case D3D10_SB_OPCODE_FTOI: {
         /* XXX: tgsi (and just about everybody else, c, opencl, glsl) has
          * out-of-range (and NaN) values undefined for f2i/f2u, but d3d10
          * requires clamping to min and max representable value (as well as 0
          * for NaNs) (this applies to both ftoi and ftou). At least the online
          * docs state that - this is consistent with generic d3d10 conversion
          * rules.
          * For FTOI, we cheat a bit here - in particular depending on noone
          * caring about NaNs, and depending on the (undefined!) behavior of
          * F2I returning 0x80000000 for too negative values (which works with
          * x86 sse). Hence only need to clamp too positive values.
          * Note that it is impossible to clamp using a float, since 2^31 - 1
          * is not exactly representable with a float.
          */
         struct ureg_dst too_large = ureg_DECL_temporary(ureg);
         struct ureg_dst tmp = ureg_DECL_temporary(ureg);
         ureg_FSGE(ureg, too_large,
                   translate_src_operand(&sx, &opcode.src[0], OF_FLOAT),
                   ureg_imm1f(ureg, 2147483648.0f));
         ureg_F2I(ureg, tmp,
                  translate_src_operand(&sx, &opcode.src[0], OF_FLOAT));
         ureg_UCMP(ureg,
                   translate_dst_operand(&sx, &opcode.dst[0], opcode.saturate),
                   ureg_src(too_large),
                   ureg_imm1i(ureg, 0x7fffffff),
                   ureg_src(tmp));
         ureg_release_temporary(ureg, too_large);
         ureg_release_temporary(ureg, tmp);
      }
         break;

      case D3D10_SB_OPCODE_FTOU: {
         /* For ftou, we need to do both clamps, which as a bonus also
          * gets us correct NaN behavior.
          * Note that it is impossible to clamp using a float against the upper
          * limit, since 2^32 - 1 is not exactly representable with a float,
          * but the clamp against 0.0 certainly works just fine.
          */
         struct ureg_dst too_large = ureg_DECL_temporary(ureg);
         struct ureg_dst tmp = ureg_DECL_temporary(ureg);
         ureg_FSGE(ureg, too_large,
                   translate_src_operand(&sx, &opcode.src[0], OF_FLOAT),
                   ureg_imm1f(ureg, 4294967296.0f));
         /* clamp negative values + NaN to zero.
          * (Could be done slightly more efficient in llvmpipe due to
          * MAX NaN behavior handling.)
          */
         ureg_MAX(ureg, tmp,
                  ureg_imm1f(ureg, 0.0f),
                  translate_src_operand(&sx, &opcode.src[0], OF_FLOAT));
         ureg_F2U(ureg, tmp,
                  ureg_src(tmp));
         ureg_UCMP(ureg,
                   translate_dst_operand(&sx, &opcode.dst[0], opcode.saturate),
                   ureg_src(too_large),
                   ureg_imm1u(ureg, 0xffffffff),
                   ureg_src(tmp));
         ureg_release_temporary(ureg, too_large);
         ureg_release_temporary(ureg, tmp);
      }
         break;

      case D3D10_SB_OPCODE_LD_MS:
         /* 采样号用于 FL 10_1 的深度 MSAA 纹理当 SRV 读（ldms）：
          * SAMPLE_I_MS dst, coord, sview, sample（tgsi_to_nir → txf_ms）。 */
         if (!(st_debug & ST_DEBUG_OLD_TEX_OPS)) {
            struct ureg_src srcreg[3];
            srcreg[0] = translate_src_operand(&sx, &opcode.src[0], OF_INT);
            srcreg[1] = translate_src_operand(&sx, &opcode.src[1], OF_INT);
            srcreg[2] = translate_src_operand(&sx, &opcode.src[2], OF_INT);

            sample_ureg_emit(ureg, TGSI_OPCODE_SAMPLE_I_MS, 3, &opcode,
                             translate_dst_operand(&sx, &opcode.dst[0],
                                                   opcode.saturate),
                             srcreg);
            break;
         }
         FALLTHROUGH;
      case D3D10_SB_OPCODE_LD:
         if (st_debug & ST_DEBUG_OLD_TEX_OPS) {
            unsigned resource = opcode.src[1].base.index[0].imm;
            assert(opcode.src[1].base.index_dim == 1);
            assert(opcode.src[1].base.index[0].imm < SHADER_MAX_RESOURCES);

            if (ureg_src_is_undef(sx.samplers[resource])) {
               sx.samplers[resource] =
                  ureg_DECL_sampler(ureg, resource);
            }

            ureg_TXF(ureg,
                     translate_dst_operand(&sx, &opcode.dst[0], opcode.saturate),
                     sx.resources[resource].target,
                     translate_src_operand(&sx, &opcode.src[0], OF_FLOAT),
                     sx.samplers[resource]);
         }
         else {
            struct ureg_src srcreg[2];
            srcreg[0] = translate_src_operand(&sx, &opcode.src[0], OF_INT);
            srcreg[1] = translate_src_operand(&sx, &opcode.src[1], OF_INT);

            sample_ureg_emit(ureg, TGSI_OPCODE_SAMPLE_I, 2, &opcode,
                             translate_dst_operand(&sx, &opcode.dst[0],
                                                   opcode.saturate),
                             srcreg);
         }
         break;


      case D3D10_SB_OPCODE_RESINFO:
         if (st_debug & ST_DEBUG_OLD_TEX_OPS) {
            unsigned resource = opcode.src[1].base.index[0].imm;
            assert(opcode.src[1].base.index_dim == 1);
            assert(opcode.src[1].base.index[0].imm < SHADER_MAX_RESOURCES);

            if (ureg_src_is_undef(sx.samplers[resource])) {
               sx.samplers[resource] =
                  ureg_DECL_sampler(ureg, resource);
            }
            /* don't bother with swizzle, ret type etc. */
            ureg_TXQ(ureg,
                     translate_dst_operand(&sx, &opcode.dst[0],
                                           opcode.saturate),
                     sx.resources[resource].target,
                     translate_src_operand(&sx, &opcode.src[0], OF_UINT),
                     sx.samplers[resource]);
         }
         else {
            struct ureg_dst r0 = ureg_DECL_temporary(ureg);
            struct ureg_src tsrc = translate_src_operand(&sx, &opcode.src[1], OF_UINT);
            struct ureg_dst dstreg = translate_dst_operand(&sx, &opcode.dst[0],
                                                           opcode.saturate);

            /* while specs say swizzle is ignored better safe than sorry */
            tsrc.SwizzleX = TGSI_SWIZZLE_X;
            tsrc.SwizzleY = TGSI_SWIZZLE_Y;
            tsrc.SwizzleZ = TGSI_SWIZZLE_Z;
            tsrc.SwizzleW = TGSI_SWIZZLE_W;

            ureg_SVIEWINFO(ureg, r0,
                           translate_src_operand(&sx, &opcode.src[0], OF_UINT),
                           tsrc);

            tsrc = ureg_src(r0);
            tsrc.SwizzleX = opcode.src[1].swizzle[0];
            tsrc.SwizzleY = opcode.src[1].swizzle[1];
            tsrc.SwizzleZ = opcode.src[1].swizzle[2];
            tsrc.SwizzleW = opcode.src[1].swizzle[3];

            if (opcode.specific.resinfo_ret_type ==
                D3D10_SB_RESINFO_INSTRUCTION_RETURN_UINT) {
               ureg_MOV(ureg, dstreg, tsrc);
            }
            else if (opcode.specific.resinfo_ret_type ==
                     D3D10_SB_RESINFO_INSTRUCTION_RETURN_FLOAT) {
                ureg_I2F(ureg, dstreg, tsrc);
            }
            else { /* D3D10_SB_RESINFO_INSTRUCTION_RETURN_RCPFLOAT */
               unsigned i;
               /*
                * Must apply rcp only to parts determined by dims,
                * (width/height/depth) but NOT to array size nor mip levels
                * hence need to figure that out here.
                * This is one sick modifier if you ask me!
                */
               unsigned res_index = opcode.src[1].base.index[0].imm;
               unsigned target = res_index < SHADER_MAX_RESOURCES ?
                  sx.resources[res_index].target : TGSI_TEXTURE_UNKNOWN;
               unsigned dims = texture_dim_from_tgsi_target(target);

               /* 槽号越界（translate_src_operand 已回错，这里不再越过
                * resources 数组）或资源没有声明维度：没有可取倒数的分量。 */
               if (!dims)
                  SHADER_FATAL_FMT("resinfo_rcpFloat on t%u with resource target "
                                   "%u: no dimension to invert", res_index,
                                   target);

               ureg_I2F(ureg, r0, ureg_src(r0));
               tsrc = ureg_src(r0);
               for (i = 0; i < 4; i++) {
                  unsigned dst_swizzle = opcode.src[1].swizzle[i];
                  struct ureg_dst dstregmasked = ureg_writemask(dstreg, 1 << i);
                  /*
                   * could do one mov with multiple write mask bits set
                   * but rcp is scalar anyway.
                   */
                  if (dst_swizzle < dims) {
                     ureg_RCP(ureg, dstregmasked, ureg_scalar(tsrc, dst_swizzle));
                  }
                  else {
                     ureg_MOV(ureg, dstregmasked, ureg_scalar(tsrc, dst_swizzle));
                  }
               }
            }
            ureg_release_temporary(ureg, r0);
         }
         break;

      case D3D10_SB_OPCODE_SAMPLE:
         if (st_debug & ST_DEBUG_OLD_TEX_OPS) {
            assert(opcode.src[1].base.index_dim == 1);
            assert(opcode.src[1].base.index[0].imm < SHADER_MAX_RESOURCES);

            LOG_UNSUPPORTED(opcode.src[1].base.index[0].imm != opcode.src[2].base.index[0].imm);

            ureg_TEX(ureg,
                     translate_dst_operand(&sx, &opcode.dst[0],
                                           opcode.saturate),
                     sx.resources[opcode.src[1].base.index[0].imm].target,
                     translate_src_operand(&sx, &opcode.src[0], OF_FLOAT),
                     translate_src_operand(&sx, &opcode.src[2], OF_FLOAT));
         }
         else {
            struct ureg_src srcreg[3];
            srcreg[0] = translate_src_operand(&sx, &opcode.src[0], OF_FLOAT);
            srcreg[1] = translate_src_operand(&sx, &opcode.src[1], OF_UINT);
            srcreg[2] = translate_src_operand(&sx, &opcode.src[2], OF_UINT);

            sample_ureg_emit(ureg, TGSI_OPCODE_SAMPLE, 3, &opcode,
                             translate_dst_operand(&sx, &opcode.dst[0],
                                                   opcode.saturate),
                             srcreg);
         }
         break;

      case D3D10_SB_OPCODE_SAMPLE_C:
         if (st_debug & ST_DEBUG_OLD_TEX_OPS) {
            struct ureg_dst r0 = ureg_DECL_temporary(ureg);

            /* XXX: Support only 2D texture targets for now.
             *      Need to figure out how to pack the compare value
             *      for other dimensions and if there is enough space
             *      in a single operand for all possible cases.
             */
            LOG_UNSUPPORTED(sx.resources[opcode.src[1].base.index[0].imm].target !=
                            TGSI_TEXTURE_2D);

            assert(opcode.src[1].base.index_dim == 1);
            assert(opcode.src[1].base.index[0].imm < SHADER_MAX_RESOURCES);

            /* Insert the compare value into .z component.
             */
            ureg_MOV(ureg,
                     ureg_writemask(r0, TGSI_WRITEMASK_XYW),
                     translate_src_operand(&sx, &opcode.src[0], OF_FLOAT));
            ureg_MOV(ureg,
                     ureg_writemask(r0, TGSI_WRITEMASK_Z),
                     translate_src_operand(&sx, &opcode.src[3], OF_FLOAT));

            /* XXX: Pass explicit Lod=0 in D3D10_SB_OPCODE_SAMPLE_C_LZ case.
             */

            ureg_TEX(ureg,
                     translate_dst_operand(&sx, &opcode.dst[0],
                                           opcode.saturate),
                     sx.resources[opcode.src[1].base.index[0].imm].target,
                     ureg_src(r0),
                     translate_src_operand(&sx, &opcode.src[2], OF_FLOAT));

            ureg_release_temporary(ureg, r0);
         }
         else {
            struct ureg_src srcreg[4];
            srcreg[0] = translate_src_operand(&sx, &opcode.src[0], OF_FLOAT);
            srcreg[1] = translate_src_operand(&sx, &opcode.src[1], OF_UINT);
            srcreg[2] = translate_src_operand(&sx, &opcode.src[2], OF_UINT);
            srcreg[3] = translate_src_operand(&sx, &opcode.src[3], OF_FLOAT);

            sample_ureg_emit(ureg, TGSI_OPCODE_SAMPLE_C, 4, &opcode,
                             translate_dst_operand(&sx, &opcode.dst[0],
                                                   opcode.saturate),
                             srcreg);
         }
         break;

      case D3D10_SB_OPCODE_SAMPLE_C_LZ:
         if (st_debug & ST_DEBUG_OLD_TEX_OPS) {
            struct ureg_dst r0 = ureg_DECL_temporary(ureg);

            assert(opcode.src[1].base.index_dim == 1);
            assert(opcode.src[1].base.index[0].imm < SHADER_MAX_RESOURCES);

            /* XXX: Support only 2D texture targets for now.
             *      Need to figure out how to pack the compare value
             *      for other dimensions and if there is enough space
             *      in a single operand for all possible cases.
             */
            LOG_UNSUPPORTED(sx.resources[opcode.src[1].base.index[0].imm].target !=
                            TGSI_TEXTURE_2D);

            /* Insert the compare value into .z component.
             * Insert 0 into .w component.
             */
            ureg_MOV(ureg,
                     ureg_writemask(r0, TGSI_WRITEMASK_XY),
                     translate_src_operand(&sx, &opcode.src[0], OF_FLOAT));
            ureg_MOV(ureg,
                     ureg_writemask(r0, TGSI_WRITEMASK_Z),
                     translate_src_operand(&sx, &opcode.src[3], OF_FLOAT));
            ureg_MOV(ureg,
                     ureg_writemask(r0, TGSI_WRITEMASK_W),
                     ureg_imm1f(ureg, 0.0f));

            ureg_TXL(ureg,
                     translate_dst_operand(&sx, &opcode.dst[0],
                                           opcode.saturate),
                     sx.resources[opcode.src[1].base.index[0].imm].target,
                     ureg_src(r0),
                     translate_src_operand(&sx, &opcode.src[2], OF_FLOAT));

            ureg_release_temporary(ureg, r0);
         }
         else {
            struct ureg_src srcreg[4];
            srcreg[0] = translate_src_operand(&sx, &opcode.src[0], OF_FLOAT);
            srcreg[1] = translate_src_operand(&sx, &opcode.src[1], OF_UINT);
            srcreg[2] = translate_src_operand(&sx, &opcode.src[2], OF_UINT);
            srcreg[3] = translate_src_operand(&sx, &opcode.src[3], OF_FLOAT);

            sample_ureg_emit(ureg, TGSI_OPCODE_SAMPLE_C_LZ, 4, &opcode,
                             translate_dst_operand(&sx, &opcode.dst[0],
                                                   opcode.saturate),
                             srcreg);
         }
         break;

      case D3D10_SB_OPCODE_SAMPLE_L:
         if (st_debug & ST_DEBUG_OLD_TEX_OPS) {
            struct ureg_dst r0 = ureg_DECL_temporary(ureg);

            assert(opcode.src[1].base.index_dim == 1);
            assert(opcode.src[1].base.index[0].imm < SHADER_MAX_RESOURCES);

            /* Insert LOD into .w component.
             */
            ureg_MOV(ureg,
                     ureg_writemask(r0, TGSI_WRITEMASK_XYZ),
                     translate_src_operand(&sx, &opcode.src[0], OF_FLOAT));
            ureg_MOV(ureg,
                     ureg_writemask(r0, TGSI_WRITEMASK_W),
                     translate_src_operand(&sx, &opcode.src[3], OF_FLOAT));

            ureg_TXL(ureg,
                     translate_dst_operand(&sx, &opcode.dst[0],
                                           opcode.saturate),
                     sx.resources[opcode.src[1].base.index[0].imm].target,
                     ureg_src(r0),
                     translate_src_operand(&sx, &opcode.src[2], OF_FLOAT));

            ureg_release_temporary(ureg, r0);
         }
         else {
            struct ureg_src srcreg[4];
            srcreg[0] = translate_src_operand(&sx, &opcode.src[0], OF_FLOAT);
            srcreg[1] = translate_src_operand(&sx, &opcode.src[1], OF_UINT);
            srcreg[2] = translate_src_operand(&sx, &opcode.src[2], OF_UINT);
            srcreg[3] = translate_src_operand(&sx, &opcode.src[3], OF_FLOAT);

            sample_ureg_emit(ureg, TGSI_OPCODE_SAMPLE_L, 4, &opcode,
                             translate_dst_operand(&sx, &opcode.dst[0],
                                                   opcode.saturate),
                             srcreg);
         }
         break;

      case D3D10_SB_OPCODE_SAMPLE_D:
         if (st_debug & ST_DEBUG_OLD_TEX_OPS) {
            assert(opcode.src[1].base.index_dim == 1);
            assert(opcode.src[1].base.index[0].imm < SHADER_MAX_RESOURCES);

            ureg_TXD(ureg,
                     translate_dst_operand(&sx, &opcode.dst[0],
                                           opcode.saturate),
                     sx.resources[opcode.src[1].base.index[0].imm].target,
                     translate_src_operand(&sx, &opcode.src[0], OF_FLOAT),
                     translate_src_operand(&sx, &opcode.src[3], OF_FLOAT),
                     translate_src_operand(&sx, &opcode.src[4], OF_FLOAT),
                     translate_src_operand(&sx, &opcode.src[2], OF_FLOAT));
         }
         else {
            struct ureg_src srcreg[5];
            srcreg[0] = translate_src_operand(&sx, &opcode.src[0], OF_FLOAT);
            srcreg[1] = translate_src_operand(&sx, &opcode.src[1], OF_UINT);
            srcreg[2] = translate_src_operand(&sx, &opcode.src[2], OF_UINT);
            srcreg[3] = translate_src_operand(&sx, &opcode.src[3], OF_FLOAT);
            srcreg[4] = translate_src_operand(&sx, &opcode.src[4], OF_FLOAT);

            sample_ureg_emit(ureg, TGSI_OPCODE_SAMPLE_D, 5, &opcode,
                             translate_dst_operand(&sx, &opcode.dst[0],
                                                   opcode.saturate),
                             srcreg);
         }
         break;

      case D3D10_SB_OPCODE_SAMPLE_B:
         if (st_debug & ST_DEBUG_OLD_TEX_OPS) {
            struct ureg_dst r0 = ureg_DECL_temporary(ureg);

            assert(opcode.src[1].base.index_dim == 1);
            assert(opcode.src[1].base.index[0].imm < SHADER_MAX_RESOURCES);

            /* Insert LOD bias into .w component.
             */
            ureg_MOV(ureg,
                     ureg_writemask(r0, TGSI_WRITEMASK_XYZ),
                     translate_src_operand(&sx, &opcode.src[0], OF_FLOAT));
            ureg_MOV(ureg,
                     ureg_writemask(r0, TGSI_WRITEMASK_W),
                     translate_src_operand(&sx, &opcode.src[3], OF_FLOAT));

            ureg_TXB(ureg,
                     translate_dst_operand(&sx, &opcode.dst[0],
                                           opcode.saturate),
                     sx.resources[opcode.src[1].base.index[0].imm].target,
                     ureg_src(r0),
                     translate_src_operand(&sx, &opcode.src[2], OF_FLOAT));

            ureg_release_temporary(ureg, r0);
         }
         else {
            struct ureg_src srcreg[4];
            srcreg[0] = translate_src_operand(&sx, &opcode.src[0], OF_FLOAT);
            srcreg[1] = translate_src_operand(&sx, &opcode.src[1], OF_UINT);
            srcreg[2] = translate_src_operand(&sx, &opcode.src[2], OF_UINT);
            srcreg[3] = translate_src_operand(&sx, &opcode.src[3], OF_FLOAT);

            sample_ureg_emit(ureg, TGSI_OPCODE_SAMPLE_B, 4, &opcode,
                             translate_dst_operand(&sx, &opcode.dst[0],
                                                   opcode.saturate),
                             srcreg);
         }
         break;

      /* SM 4.1（FL 10_1）。
       * gather4 dst, addr, t#.swz, s#.c / lod dst, addr, t#.swz, s#：同 sample 的
       * D3D10 风格 TGSI（SVIEW + SAMP 两个操作数，资源的 swizzle 作用于结果；
       * gather4 读哪个通道看采样器操作数的 .x——4.1 恒为 r）。gather4 的
       * aoffimmi 走 sample_ureg_emit 的 TexOffsets。 */
      case D3D10_1_SB_OPCODE_GATHER4:
      case D3D10_1_SB_OPCODE_LOD: {
         struct ureg_src srcreg[3];
         srcreg[0] = translate_src_operand(&sx, &opcode.src[0], OF_FLOAT);
         srcreg[1] = translate_src_operand(&sx, &opcode.src[1], OF_UINT);
         srcreg[2] = translate_src_operand(&sx, &opcode.src[2], OF_UINT);

         sample_ureg_emit(ureg,
                          opcode.type == D3D10_1_SB_OPCODE_GATHER4 ? TGSI_OPCODE_GATHER4
                                                                   : TGSI_OPCODE_LOD,
                          3, &opcode,
                          translate_dst_operand(&sx, &opcode.dst[0], opcode.saturate),
                          srcreg);
      }
         break;

      /* sampleinfo[_uint] dst, t#.swz | rasterizer.swz：(采样数, 0, 0, 0) 再按操作数
       * swizzle 取，缺省返回 float（utof），_uint 原样。资源走 TGSI SAMPLE_INFO
       *（tgsi_to_nir → texture_samples，panfrost 由 sysval 给）；rasterizer 读
       * CB D3D10UMD_RASTER_CB_SLOT 的 [0].x。 */
      case D3D10_1_SB_OPCODE_SAMPLE_INFO: {
         struct ureg_dst tmp = ureg_DECL_temporary(ureg);
         struct ureg_dst dstreg = translate_dst_operand(&sx, &opcode.dst[0],
                                                        opcode.saturate);
         struct ureg_src res;

         if (opcode.src[0].base.type == D3D10_SB_OPERAND_TYPE_RASTERIZER) {
            ureg_MOV(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_X),
                     raster_sample_count(&sx));
            ureg_MOV(ureg, ureg_writemask(tmp, TGSI_WRITEMASK_YZW),
                     ureg_imm1u(ureg, 0));
         } else {
            struct ureg_src srcs[2];
            srcs[0] = resource_src_noswizzle(&sx, &opcode.src[0]);
            srcs[1] = ureg_imm1u(ureg, 0);
            ureg_insn(ureg, TGSI_OPCODE_SAMPLE_INFO, &tmp, 1, srcs, 2, 0);
         }
         res = ureg_swizzle(ureg_src(tmp),
                            opcode.src[0].swizzle[0], opcode.src[0].swizzle[1],
                            opcode.src[0].swizzle[2], opcode.src[0].swizzle[3]);
         if (opcode.specific.instr_ret_type == D3D10_SB_INSTRUCTION_RETURN_UINT)
            ureg_MOV(ureg, dstreg, res);
         else
            ureg_U2F(ureg, dstreg, res);
         ureg_release_temporary(ureg, tmp);
      }
         break;

      /* samplepos dst, t#.swz | rasterizer.swz, index：第 index 个采样相对像素中心的
       * 位置 (x, y, 0, 0)（像素为单位，D3D 标准样式），再按操作数 swizzle 取。
       * TGSI SAMPLE_POS 给的是 [0, 1]、0.5 = 中心（tgsi.rst），这里减 0.5；
       * rasterizer 时源操作数是 CB 里的采样数（tgsi_to_nir 的约定，见 ttn_sample_pos）。 */
      case D3D10_1_SB_OPCODE_SAMPLE_POS: {
         struct ureg_dst tmp = ureg_DECL_temporary(ureg);
         struct ureg_dst dstreg = translate_dst_operand(&sx, &opcode.dst[0],
                                                        opcode.saturate);
         struct ureg_src srcs[2];

         if (opcode.src[0].base.type == D3D10_SB_OPERAND_TYPE_RASTERIZER) {
            srcs[0] = raster_sample_count(&sx);
         } else {
            srcs[0] = resource_src_noswizzle(&sx, &opcode.src[0]);
         }
         srcs[1] = translate_src_operand(&sx, &opcode.src[1], OF_UINT);
         ureg_insn(ureg, TGSI_OPCODE_SAMPLE_POS, &tmp, 1, srcs, 2, 0);
         ureg_ADD(ureg, tmp, ureg_src(tmp),
                  ureg_imm4f(ureg, -0.5f, -0.5f, 0.0f, 0.0f));
         ureg_MOV(ureg, dstreg,
                  ureg_swizzle(ureg_src(tmp),
                               opcode.src[0].swizzle[0], opcode.src[0].swizzle[1],
                               opcode.src[0].swizzle[2], opcode.src[0].swizzle[3]));
         ureg_release_temporary(ureg, tmp);
      }
         break;

      case D3D10_SB_OPCODE_SINCOS: {
         struct ureg_dst src0 = ureg_DECL_temporary(ureg);
         ureg_MOV(ureg, src0, translate_src_operand(&sx, &opcode.src[0], OF_FLOAT));
         if (opcode.dst[0].base.type != D3D10_SB_OPERAND_TYPE_NULL) {
            struct ureg_dst dst = translate_dst_operand(&sx, &opcode.dst[0],
                                                        opcode.saturate);
            struct ureg_src src = ureg_src(src0);
            ureg_SIN(ureg, ureg_writemask(dst, TGSI_WRITEMASK_X),
                     ureg_scalar(src, TGSI_SWIZZLE_X));
            ureg_SIN(ureg, ureg_writemask(dst, TGSI_WRITEMASK_Y),
                     ureg_scalar(src, TGSI_SWIZZLE_Y));
            ureg_SIN(ureg, ureg_writemask(dst, TGSI_WRITEMASK_Z),
                     ureg_scalar(src, TGSI_SWIZZLE_Z));
            ureg_SIN(ureg, ureg_writemask(dst, TGSI_WRITEMASK_W),
                     ureg_scalar(src, TGSI_SWIZZLE_W));
         }
         if (opcode.dst[1].base.type != D3D10_SB_OPERAND_TYPE_NULL) {
            struct ureg_dst dst = translate_dst_operand(&sx, &opcode.dst[1],
                                                        opcode.saturate);
            struct ureg_src src = ureg_src(src0);
            ureg_COS(ureg, ureg_writemask(dst, TGSI_WRITEMASK_X),
                     ureg_scalar(src, TGSI_SWIZZLE_X));
            ureg_COS(ureg, ureg_writemask(dst, TGSI_WRITEMASK_Y),
                     ureg_scalar(src, TGSI_SWIZZLE_Y));
            ureg_COS(ureg, ureg_writemask(dst, TGSI_WRITEMASK_Z),
                     ureg_scalar(src, TGSI_SWIZZLE_Z));
            ureg_COS(ureg, ureg_writemask(dst, TGSI_WRITEMASK_W),
                     ureg_scalar(src, TGSI_SWIZZLE_W));
         }
         ureg_release_temporary(ureg, src0);
      }
         break;

      case D3D10_SB_OPCODE_UDIV: {
         struct ureg_dst src0 = ureg_DECL_temporary(ureg);
         struct ureg_dst src1 = ureg_DECL_temporary(ureg);
         ureg_MOV(ureg, src0, translate_src_operand(&sx, &opcode.src[0], OF_UINT));
         ureg_MOV(ureg, src1, translate_src_operand(&sx, &opcode.src[1], OF_UINT));
         if (opcode.dst[0].base.type != D3D10_SB_OPERAND_TYPE_NULL) {
            ureg_UDIV(ureg,
                      translate_dst_operand(&sx, &opcode.dst[0],
                                            opcode.saturate),
                      ureg_src(src0), ureg_src(src1));
         }
         if (opcode.dst[1].base.type != D3D10_SB_OPERAND_TYPE_NULL) {
            ureg_UMOD(ureg,
                      translate_dst_operand(&sx, &opcode.dst[1],
                                            opcode.saturate),
                      ureg_src(src0), ureg_src(src1));
         }
         ureg_release_temporary(ureg, src0);
         ureg_release_temporary(ureg, src1);
      }
         break;
      case D3D10_SB_OPCODE_UMUL: {
         if (opcode.dst[0].base.type != D3D10_SB_OPERAND_TYPE_NULL) {
            ureg_UMUL_HI(ureg,
                         translate_dst_operand(&sx, &opcode.dst[0],
                                               opcode.saturate),
                         translate_src_operand(&sx, &opcode.src[0], OF_UINT),
                         translate_src_operand(&sx, &opcode.src[1], OF_UINT));
         }
         if (opcode.dst[1].base.type != D3D10_SB_OPERAND_TYPE_NULL) {
            ureg_UMUL(ureg,
                      translate_dst_operand(&sx, &opcode.dst[1],
                                            opcode.saturate),
                      translate_src_operand(&sx, &opcode.src[0], OF_UINT),
                      translate_src_operand(&sx, &opcode.src[1], OF_UINT));
         }
      }
         break;

      case D3D10_SB_OPCODE_DCL_RESOURCE:
      {
         unsigned target;
         unsigned res_index = opcode.dst[0].base.index[0].imm;
         if (!dcl_index_ok("resource", &opcode.dst[0].base, 1,
                           SHADER_MAX_RESOURCES))
            break;

         target = translate_resource_dimension(opcode.specific.dcl_resource_dimension);
         sx.resources[res_index].target = target;
         if (!(st_debug & ST_DEBUG_OLD_TEX_OPS)) {
            /* 返回类型记进资源表，接口成员纹理共用同一
             * 槽上的声明时要比它。 */
            for (unsigned i = 0; i < 4; i++)
               sx.resources[res_index].ret_types[i] =
                  (uint)trans_dcl_ret_type(opcode.dcl_resource_ret_type[i]);
            sx.sv[res_index] =
               ureg_DECL_sampler_view(ureg, res_index, target,
                                      trans_dcl_ret_type(opcode.dcl_resource_ret_type[0]),
                                      trans_dcl_ret_type(opcode.dcl_resource_ret_type[1]),
                                      trans_dcl_ret_type(opcode.dcl_resource_ret_type[2]),
                                      trans_dcl_ret_type(opcode.dcl_resource_ret_type[3]));
         }
         break;
      }

      case D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER: {
         unsigned num_constants = opcode.src[0].base.index[1].imm;

         if (!dcl_index_ok("constant buffer", &opcode.src[0].base, 2,
                           SHADER_MAX_CONSTS + 1) ||
             !reg_index_ok("constant buffer slot",
                           opcode.src[0].base.index[0].imm,
                           PIPE_MAX_CONSTANT_BUFFERS))
            break;

         if (num_constants == 0)
            num_constants = SHADER_MAX_CONSTS;

         ureg_DECL_constant2D(ureg,
                              0,
                              num_constants - 1,
                              opcode.src[0].base.index[0].imm);
         break;
      }

      case D3D10_SB_OPCODE_DCL_SAMPLER:
         if (!dcl_index_ok("sampler", &opcode.dst[0].base, 1,
                           SHADER_MAX_SAMPLERS))
            break;

         sx.samplers[opcode.dst[0].base.index[0].imm] =
            ureg_DECL_sampler(ureg,
                              opcode.dst[0].base.index[0].imm);
         break;

      case D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY:
         if (parser.header.type != D3D10_SB_GEOMETRY_SHADER) {
            SHADER_FATAL_FMT("dcl_outputtopology in a shader of type %u: only "
                             "geometry shaders declare it",
                             (unsigned)parser.header.type);
            break;
         }

         switch (opcode.specific.dcl_gs_output_primitive_topology) {
         case D3D10_SB_PRIMITIVE_TOPOLOGY_POINTLIST:
            ureg_property(sx.ureg,
                          TGSI_PROPERTY_GS_OUTPUT_PRIM,
                          MESA_PRIM_POINTS);
            break;

         case D3D10_SB_PRIMITIVE_TOPOLOGY_LINESTRIP:
            ureg_property(sx.ureg,
                          TGSI_PROPERTY_GS_OUTPUT_PRIM,
                          MESA_PRIM_LINE_STRIP);
            break;

         case D3D10_SB_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
            ureg_property(sx.ureg,
                          TGSI_PROPERTY_GS_OUTPUT_PRIM,
                          MESA_PRIM_TRIANGLE_STRIP);
            break;

         default:
            /* 断言会终止宿主进程（驱动可以运行在 dwm 里），回错并写取值。 */
            SHADER_FATAL_FMT("geometry shader output topology %u is not a point "
                             "list, line strip or triangle strip",
                             (unsigned)opcode.specific.dcl_gs_output_primitive_topology);
            break;
         }
         break;

      case D3D10_SB_OPCODE_DCL_GS_INPUT_PRIMITIVE:
         if (parser.header.type != D3D10_SB_GEOMETRY_SHADER) {
            SHADER_FATAL_FMT("dcl_inputprimitive in a shader of type %u: only "
                             "geometry shaders declare it",
                             (unsigned)parser.header.type);
            break;
         }

         /* Figure out the second dimension of GS inputs.
          */
         switch (opcode.specific.dcl_gs_input_primitive) {
         case D3D10_SB_PRIMITIVE_POINT:
            declare_vertices_in(&sx, 1);
            ureg_property(sx.ureg,
                          TGSI_PROPERTY_GS_INPUT_PRIM,
                          MESA_PRIM_POINTS);
            break;

         case D3D10_SB_PRIMITIVE_LINE:
            declare_vertices_in(&sx, 2);
            ureg_property(sx.ureg,
                          TGSI_PROPERTY_GS_INPUT_PRIM,
                          MESA_PRIM_LINES);
            break;

         case D3D10_SB_PRIMITIVE_TRIANGLE:
            declare_vertices_in(&sx, 3);
            ureg_property(sx.ureg,
                          TGSI_PROPERTY_GS_INPUT_PRIM,
                          MESA_PRIM_TRIANGLES);
            break;

         case D3D10_SB_PRIMITIVE_LINE_ADJ:
            declare_vertices_in(&sx, 4);
            ureg_property(sx.ureg,
                          TGSI_PROPERTY_GS_INPUT_PRIM,
                          MESA_PRIM_LINES_ADJACENCY);
            break;

         case D3D10_SB_PRIMITIVE_TRIANGLE_ADJ:
            declare_vertices_in(&sx, 6);
            ureg_property(sx.ureg,
                          TGSI_PROPERTY_GS_INPUT_PRIM,
                          MESA_PRIM_TRIANGLES_ADJACENCY);
            break;

         default:
            /* SM5 的几何着色器还可以收未细分的补丁（D3D11 功能规范 22.3.6
             * dcl_inputPrimitive 的 patch1～patch32，11.8.1.1），本翻译器不支持
             * 补丁输入；其余取值是坏字节码。原先停在断言上，终止宿主进程。 */
            SHADER_FATAL_FMT("geometry shader input primitive %u is not translated "
                             "(patch inputs are not supported)",
                             (unsigned)opcode.specific.dcl_gs_input_primitive);
            break;
         }
         break;

      case D3D10_SB_OPCODE_DCL_MAX_OUTPUT_VERTEX_COUNT:
         if (parser.header.type != D3D10_SB_GEOMETRY_SHADER) {
            SHADER_FATAL_FMT("dcl_maxout in a shader of type %u: only geometry "
                             "shaders declare it", (unsigned)parser.header.type);
            break;
         }

         ureg_property(sx.ureg,
                       TGSI_PROPERTY_GS_MAX_OUTPUT_VERTICES,
                       opcode.specific.dcl_max_output_vertex_count);
         break;

      case D3D10_SB_OPCODE_DCL_INPUT:
         if (parser.header.type == D3D10_SB_VERTEX_SHADER) {
            dcl_vs_input(&sx, ureg, &opcode.dst[0]);
         } else if (parser.header.type == D3D11_SB_HULL_SHADER ||
                    parser.header.type == D3D11_SB_DOMAIN_SHADER) {
            /* 外壳的控制点输入，[控制点数][寄存器]。
             * 域的控制点、补丁常量与域坐标输入也走这里
             * （dcl_input v[cp][reg]、vpc#、vDomain）。 */
            Shader_tgsi_hs_dcl_input(&sx, &opcode.dst[0],
                                     TGSI_SEMANTIC_GENERIC,
                                     D3D10_SB_NAME_UNDEFINED);
         } else if (parser.header.type == D3D11_SB_COMPUTE_SHADER) {
            /* cs_5_0 的 vThreadID 一类输入是 SM4 的 dcl_input
             * 带 SM5 操作数类型。系统值按需声明，这里只核类型与下标。 */
            Shader_tgsi_cs_dcl_input(&sx, &opcode);
         } else if (parser.header.type == D3D10_SB_PIXEL_SHADER) {
            /* ps_5_0 的覆盖输入 vCoverage 由 fxc 编成
             * DCL_INPUT 带 INPUT_COVERAGE_MASK。其余 PS 的 DCL_INPUT 形式回错
             * 并写出操作数类型。 */
            if (opcode.dst[0].base.type ==
                D3D11_SB_OPERAND_TYPE_INPUT_COVERAGE_MASK) {
               dcl_ps_input(&sx, ureg, &opcode.dst[0],
                            D3D10_SB_INTERPOLATION_UNDEFINED);
            } else {
               SHADER_FATAL_FMT("DCL_INPUT (%u) in pixel shader with operand "
                                "type %u is not translated yet",
                                (unsigned)D3D10_SB_OPCODE_DCL_INPUT,
                                (unsigned)opcode.dst[0].base.type);
            }
         } else {
            assert(parser.header.type == D3D10_SB_GEOMETRY_SHADER);
            dcl_gs_input(&sx, ureg, &opcode.dst[0]);
         }
         break;

      case D3D10_SB_OPCODE_DCL_INPUT_SGV:
         assert(parser.header.type == D3D10_SB_VERTEX_SHADER);
         dcl_sgv_input(&sx, ureg, &opcode.dst[0], opcode.dcl_siv_name);
         break;

      case D3D10_SB_OPCODE_DCL_INPUT_SIV:
         if (parser.header.type == D3D11_SB_HULL_SHADER ||
             parser.header.type == D3D11_SB_DOMAIN_SHADER) {
            /* 带系统值的控制点输入；外壳合并阶段与域的细分因子输入
             *（vpc#.x 带 SV_TessFactor 一类的名字）进补丁常量映射表，落到
             * TESSOUTER/TESSINNER 的一个元素。 */
            if (opcode.dst[0].base.type ==
                D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT)
               Shader_tgsi_hs_dcl_input_siv(&sx, &opcode.dst[0],
                                            opcode.dcl_siv_name);
            else
               Shader_tgsi_hs_dcl_input(&sx, &opcode.dst[0],
                                        translate_system_name(
                                           opcode.dcl_siv_name),
                                        opcode.dcl_siv_name);
            break;
         }
         assert(parser.header.type == D3D10_SB_GEOMETRY_SHADER);
         dcl_siv_input(&sx, ureg, &opcode.dst[0], opcode.dcl_siv_name);
         break;

      case D3D10_SB_OPCODE_DCL_INPUT_PS:
         assert(parser.header.type == D3D10_SB_PIXEL_SHADER);
         dcl_ps_input(&sx, ureg, &opcode.dst[0],
                      opcode.specific.dcl_in_ps_interp);
         break;

      case D3D10_SB_OPCODE_DCL_INPUT_PS_SGV:
         assert(parser.header.type == D3D10_SB_PIXEL_SHADER);
         dcl_ps_sgv_input(&sx, ureg, &opcode.dst[0],
                          opcode.dcl_siv_name);
         break;

      case D3D10_SB_OPCODE_DCL_INPUT_PS_SIV:
         assert(parser.header.type == D3D10_SB_PIXEL_SHADER);
         dcl_ps_siv_input(&sx, ureg, &opcode.dst[0],
                          opcode.dcl_siv_name,
                          opcode.specific.dcl_in_ps_interp);
         break;

      case D3D10_SB_OPCODE_DCL_OUTPUT:
         if (parser.header.type == D3D11_SB_HULL_SHADER) {
            /* 外壳的控制点输出。 */
            Shader_tgsi_hs_dcl_output(&sx, &opcode.dst[0]);
            break;
         }
         if (parser.header.type == D3D10_SB_PIXEL_SHADER) {
            /* Pixel shader outputs. */
            if (is_depth_output_type(opcode.dst[0].base.type)) {
               /* Depth output. SM 5.0 另有 oDepthGE 与
                * oDepthLE（保守深度），三者互斥。GE/LE 用 TGSI 的深度布局
                * 属性带到 NIR 的 info.fs.depth_layout。 */
               if (opcode.dst[0].base.index_dim != 0) {
                  SHADER_FATAL_FMT("depth output declared with index dimension %u "
                                   "(operand type %u): oDepth, oDepthGE and "
                                   "oDepthLE take no index",
                                   (unsigned)opcode.dst[0].base.index_dim,
                                   (unsigned)opcode.dst[0].base.type);
                  break;
               }

               if (!ureg_dst_is_undef(sx.output_depth)) {
                  SHADER_FATAL_FMT("more than one depth output declared "
                                   "(operand type %u): oDepth, oDepthGE and "
                                   "oDepthLE are mutually exclusive",
                                   (unsigned)opcode.dst[0].base.type);
               } else {
                  sx.output_depth = ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_POSITION, 0, TGSI_WRITEMASK_Z, 0, 1);
                  sx.output_depth = ureg_writemask(sx.output_depth, TGSI_WRITEMASK_Z);

                  if (opcode.dst[0].base.type ==
                      D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL) {
                     ureg_property(ureg, TGSI_PROPERTY_FS_DEPTH_LAYOUT,
                                   TGSI_FS_DEPTH_LAYOUT_GREATER);
                  } else if (opcode.dst[0].base.type ==
                             D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_LESS_EQUAL) {
                     ureg_property(ureg, TGSI_PROPERTY_FS_DEPTH_LAYOUT,
                                   TGSI_FS_DEPTH_LAYOUT_LESS);
                  }
               }
            } else if (opcode.dst[0].base.type == D3D10_SB_OPERAND_TYPE_OUTPUT_COVERAGE_MASK) {
               /* oMask（SM 4.1，SV_Coverage 输出）→ TGSI SAMPLEMASK，
                * tgsi_to_nir 落成 FRAG_RESULT_SAMPLE_MASK（panfrost 支持，GL 的
                * gl_SampleMask 同路）。只在多重采样目标上有效果。 */
               sx.output_coverage = ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_SAMPLEMASK, 0,
                                                            TGSI_WRITEMASK_X, 0, 1);
               sx.output_coverage = ureg_writemask(sx.output_coverage, TGSI_WRITEMASK_X);
            } else if (opcode.dst[0].base.type ==
                       DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF) {
               /* 模板参考值输出（SV_StencilRef）没有寄存器号，落成 TGSI 的
                * STENCIL 语义输出，落成 FRAG_RESULT_STENCIL。TGSI 约定模板
                * 参考值在这个输出寄存器的 .y（tgsi_to_nir 的 ttn_add_output_stores
                * 固定取第 1 个分量；GL 的 gl_FragStencilRefARB 同路），写 .x 会被丢掉。
                * 重复声明忽略。 */
               if (opcode.dst[0].base.index_dim != 0) {
                  SHADER_FATAL_FMT("stencil reference output declared with index "
                                   "dimension %u: oStencilRef takes no index",
                                   (unsigned)opcode.dst[0].base.index_dim);
               } else if (ureg_dst_is_undef(sx.output_stencil_ref)) {
                  sx.output_stencil_ref =
                     ureg_DECL_output_masked(ureg, TGSI_SEMANTIC_STENCIL, 0,
                                             TGSI_WRITEMASK_Y, 0, 1);
                  sx.output_stencil_ref =
                     ureg_writemask(sx.output_stencil_ref, TGSI_WRITEMASK_Y);
               }
            } else {
               /* Color outputs. */
               if (!dcl_index_ok("output", &opcode.dst[0].base, 1, SHADER_MAX_OUTPUTS))
                  break;

               dcl_base_output(&sx, ureg,
                               ureg_DECL_output(ureg,
                                                TGSI_SEMANTIC_COLOR,
                                                opcode.dst[0].base.index[0].imm),
                               &opcode.dst[0]);
            }
         } else {
            /* 模板参考值输出只属于像素着色器。 */
            if (opcode.dst[0].base.type ==
                DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF) {
               SHADER_FATAL_FMT("stencil reference output declared in shader "
                                "type %u: oStencilRef is a pixel shader output",
                                (unsigned)parser.header.type);
               break;
            }
            if (!dcl_index_ok("output", &opcode.dst[0].base, 1, SHADER_MAX_OUTPUTS))
               break;

            if (output_mapping) {
               unsigned nr_outputs = ureg_get_nr_outputs(ureg);
               output_mapping[nr_outputs]
                  = opcode.dst[0].base.index[0].imm;
            }
            dcl_base_output(&sx, ureg,
                            ureg_DECL_output(ureg,
                                             TGSI_SEMANTIC_GENERIC,
                                             opcode.dst[0].base.index[0].imm),
                            &opcode.dst[0]);
            sx.outputs[opcode.dst[0].base.index[0].imm].generic = true;
         }
         break;

      case D3D10_SB_OPCODE_DCL_OUTPUT_SIV:
         if (parser.header.type == D3D11_SB_HULL_SHADER) {
            /* 外壳的细分因子输出按排列表落到
             * TESSOUTER/TESSINNER 的分量，补丁阶段里其它系统值的输出回错
             * 写系统值编号。 */
            Shader_tgsi_hs_dcl_output_siv(&sx, &opcode.dst[0],
                                          opcode.dcl_siv_name);
            break;
         }
         if (!dcl_index_ok("output", &opcode.dst[0].base, 1, SHADER_MAX_OUTPUTS))
            break;

         /* 裁剪与剔除距离按排布声明 CLIPDIST（clip_out_declare），这里只
          * 记下；一个寄存器可以分几条声明（fxc 把 float2 的 SV_ClipDistance0、
          * float 的 SV_ClipDistance1 与 SV_CullDistance0 排成 o2.xy、o2.z、
          * o2.w 三条）。 */
         if (is_clip_cull_name(opcode.dcl_siv_name)) {
            clip_cull_dcl_output(
               &sx, opcode.dst[0].base.index[0].imm,
               opcode.dst[0].mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT,
               opcode.dcl_siv_name);
            break;
         }

         if (output_mapping) {
            unsigned nr_outputs = ureg_get_nr_outputs(ureg);
            output_mapping[nr_outputs]
               = opcode.dst[0].base.index[0].imm;
         }
         dcl_base_output(&sx, ureg,
                         ureg_DECL_output_masked(
                            ureg,
                            translate_system_name(opcode.dcl_siv_name), 0,
                            opcode.dst[0].mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT,
                            0, 1),
                         &opcode.dst[0]);
         output_mark_mirror(&sx, opcode.dst[0].base.index[0].imm,
                            opcode.dst[0].mask >>
                               D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT);
         break;

      case D3D10_SB_OPCODE_DCL_OUTPUT_SGV:
         if (!dcl_index_ok("output", &opcode.dst[0].base, 1, SHADER_MAX_OUTPUTS))
            break;

         if (output_mapping) {
            unsigned nr_outputs = ureg_get_nr_outputs(ureg);
            output_mapping[nr_outputs]
               = opcode.dst[0].base.index[0].imm;
         }
         dcl_base_output(&sx, ureg,
                         ureg_DECL_output(ureg,
                                          translate_system_name(opcode.dcl_siv_name),
                                          0),
                         &opcode.dst[0]);
         output_mark_mirror(&sx, opcode.dst[0].base.index[0].imm,
                            opcode.dst[0].mask >>
                               D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT);
         break;

      case D3D10_SB_OPCODE_DCL_TEMPS:
         {
            uint i;

            /* 外壳的每个阶段各有一条 dcl_temps，各阶段累加，总数超过表的
             * 容量时回错写两个数。 */
            if (opcode.specific.dcl_num_temps >
                SHADER_MAX_TEMPS - sx.declared_temps) {
               SHADER_FATAL_FMT("dcl_temps %u after %u temps already declared "
                                "exceeds %u temps",
                                opcode.specific.dcl_num_temps,
                                sx.declared_temps, (unsigned)SHADER_MAX_TEMPS);
               break;
            }

            sx.temp_offset = sx.declared_temps;
            sx.num_temps = opcode.specific.dcl_num_temps;

            for (i = 0; i < opcode.specific.dcl_num_temps; i++) {
               sx.temps[sx.declared_temps + i] = ureg_DECL_temporary(ureg);
            }
            sx.declared_temps += opcode.specific.dcl_num_temps;
         }
         break;

      case D3D10_SB_OPCODE_DCL_INDEXABLE_TEMP:
         {
            uint i;
            struct ureg_dst array;

            if (!reg_index_ok("indexable temp array",
                              opcode.specific.dcl_indexable_temp.index,
                              SHADER_MAX_INDEXABLE_TEMPS))
               break;
            if (opcode.specific.dcl_indexable_temp.count >
                SHADER_MAX_TEMPS - sx.declared_temps) {
               SHADER_FATAL_FMT("dcl_indexableTemp x%u[%u] after %u temps "
                                "already declared exceeds %u temps",
                                opcode.specific.dcl_indexable_temp.index,
                                opcode.specific.dcl_indexable_temp.count,
                                sx.declared_temps, (unsigned)SHADER_MAX_TEMPS);
               break;
            }

            sx.indexable_temp_offsets[opcode.specific.dcl_indexable_temp.index] =
               sx.declared_temps;
            sx.indexable_temp_counts[opcode.specific.dcl_indexable_temp.index] =
               opcode.specific.dcl_indexable_temp.count;

            array = ureg_DECL_array_temporary(
               ureg, opcode.specific.dcl_indexable_temp.count, false);
            /* ureg 只登记前 256 个数组（UREG_MAX_ARRAY_TEMPS），
             * 之后的拿不到 ArrayID。相对访问这样的项时，tgsi_to_nir 对非数组
             * temp 的相对读回错；这里先记一笔并落盘，不让它静默。 */
            if (array.ArrayID == 0)
               SHADER_FATAL("more than 256 indexable temp arrays");
            for (i = 0; i < opcode.specific.dcl_indexable_temp.count; i++) {
               sx.temps[sx.declared_temps + i] = ureg_dst_array_offset(array, i);
            }
            sx.declared_temps += opcode.specific.dcl_indexable_temp.count;
         }
         break;
      case D3D10_SB_OPCODE_IF: {
         unsigned label;
         if (opcode.specific.test_boolean == D3D10_SB_INSTRUCTION_TEST_ZERO) {
            struct ureg_src src =
               translate_src_operand(&sx, &opcode.src[0], OF_INT);
            struct ureg_dst src_nz = ureg_DECL_temporary(ureg);
            ureg_USEQ(ureg, src_nz, src, ureg_imm1u(ureg, 0));
            label = Shader_tgsi_uif_begin(ureg, ureg_src(src_nz));
            ureg_release_temporary(ureg, src_nz);
         } else {
            label = Shader_tgsi_uif_begin(
               ureg, translate_src_operand(&sx, &opcode.src[0], OF_INT));
         }
         if (if_depth == ARRAY_SIZE(if_labels))
            SHADER_FATAL_FMT("if nested deeper than %u levels",
                             (unsigned)ARRAY_SIZE(if_labels));
         else
            if_labels[if_depth++] = label;
      }
         break;
      case D3D10_SB_OPCODE_ELSE: {
         unsigned label = 0;

         if (if_depth == 0) {
            SHADER_FATAL_FMT("else without a matching if");
            break;
         }
         ureg_fixup_label(ureg, if_labels[if_depth - 1],
                          ureg_get_instruction_number(ureg));
         ureg_ELSE(ureg, &label);
         if_labels[if_depth - 1] = label;
      }
         break;
      case D3D10_SB_OPCODE_ENDIF:
         if (if_depth == 0) {
            SHADER_FATAL_FMT("endif without a matching if");
            break;
         }
         Shader_tgsi_uif_end(ureg, if_labels[--if_depth]);
         break;
      case D3D10_SB_OPCODE_RETC:
      case D3D10_SB_OPCODE_CONTINUEC:
      case D3D10_SB_OPCODE_CALLC:
      case D3D10_SB_OPCODE_DISCARD:
      case D3D10_SB_OPCODE_BREAKC:
      {
         unsigned label;
         assert(operand_is_scalar(&opcode.src[0]));
         /* 外壳阶段里的条件返回只结束本阶段的本实例（D3D11 功能规范第
          * 11660～11662 行），由 ShaderTGSI_hs.c 翻成有条件地跳出阶段体的单趟
          * 循环。照发 RET 会在 tgsi_to_nir 里结束整个外壳主程序，其后的阶段与
          * 屏障在这个调用上都不执行。 */
         if (opcode.type == D3D10_SB_OPCODE_RETC &&
             parser.header.type == D3D11_SB_HULL_SHADER && !inside_sub) {
            Shader_tgsi_hs_phase_return(&sx, &opcode);
            break;
         }
         if (opcode.specific.test_boolean == D3D10_SB_INSTRUCTION_TEST_ZERO) {
            struct ureg_src src =
               translate_src_operand(&sx, &opcode.src[0], OF_INT);
            struct ureg_dst src_nz = ureg_DECL_temporary(ureg);
            ureg_USEQ(ureg, src_nz, src, ureg_imm1u(ureg, 0));
            label = Shader_tgsi_uif_begin(ureg, ureg_src(src_nz));
            ureg_release_temporary(ureg, src_nz);
         }
         else {
            label = Shader_tgsi_uif_begin(
               ureg, translate_src_operand(&sx, &opcode.src[0], OF_INT));
         }
         switch (opcode.type) {
         case D3D10_SB_OPCODE_RETC:
            /* 外壳的阶段里已在上面转走：走到这里的是域（条件块里的 retc 本来
             * 就发 RET，tgsi_to_nir 在每个主程序 RET 之前存输出）与子程序。 */
            ureg_RET(ureg);
            break;
         case D3D10_SB_OPCODE_CONTINUEC:
            ureg_CONT(ureg);
            break;
         case D3D10_SB_OPCODE_CALLC: {
            unsigned label = opcode.src[1].base.index[0].imm;
            unsigned tgsi_token_label = 0;
            ureg_CAL(ureg, &tgsi_token_label);
            Shader_tgsi_add_call(&sx, label, tgsi_token_label);
         }
            break;
         case D3D10_SB_OPCODE_DISCARD:
            ureg_KILL(ureg);
            break;
         case D3D10_SB_OPCODE_BREAKC:
            ureg_BRK(ureg);
            break;
         default:
            assert(0);
            break;
         }
         Shader_tgsi_uif_end(ureg, label);
      }
         break;
      case D3D10_SB_OPCODE_RET:
         /* 子程序（label 之后）里的 ret 是从子程序返回调用方，外壳与域也照发：
          * 不发时子程序中途的 ret（例如条件块里的 ret）之后的指令照样执行。 */
         if (inside_sub) {
            ureg_RET(ureg);
            break;
         }
         /* 外壳的阶段以 ret 结束，阶段在收尾处已经接进同一个 TGSI 程序。直接发
          * RET 会让 tgsi_to_nir 把后面的屏障与补丁阶段变成死代码
          *（nir_jump_return 之后全被删掉）；不发则阶段里提前返回的 ret 之后的
          * 指令照样执行。阶段里的返回只结束本阶段的本实例（D3D11 功能规范第
          * 11660～11662 行），交给 ShaderTGSI_hs.c 翻成跳出阶段体的单趟循环。
          * 阶段收尾的那一条 ret（后面紧跟阶段标记、label 或已是流末尾）不发
          * BRK：阶段体的收尾 BRK 跳的是同一个地方，与预扫描同一口径。 */
         if (parser.header.type == D3D11_SB_HULL_SHADER) {
            if (!shader_ret_ends_phase(&parser))
               Shader_tgsi_hs_phase_return(&sx, NULL);
            break;
         }
         /* 域只有一个程序：条件块（if、loop、switch）里的 ret 结束整个着色器，
          * 发出后 tgsi_to_nir 在每个主程序 RET 之前存输出。嵌套深度为 0 的 ret
          * 是程序末尾的那一条，不发，只留指令流收尾处那一份输出存储（多一份重复
          * 的存储外加上 TGSI_OPCODE_RET 翻译时套上的 if (true) 分支没有好处）。 */
         if (parser.header.type == D3D11_SB_DOMAIN_SHADER) {
            if (phase_return && (if_depth != 0 || flow_depth != 0))
               ureg_RET(ureg);
            break;
         }
         /* 顶点、几何、像素、计算着色器照旧。 */
         ureg_RET(ureg);
         break;
      case D3D10_SB_OPCODE_LABEL: {
         unsigned label = opcode.src[0].base.index[0].imm;
         unsigned tgsi_inst_no = 0;
         if (inside_sub) {
            ureg_ENDSUB(ureg);
         }
         tgsi_inst_no = ureg_get_instruction_number(ureg);
         ureg_BGNSUB(ureg);
         inside_sub = true;
         Shader_tgsi_add_label(&sx, label, tgsi_inst_no);
      }
         break;
      case D3D10_SB_OPCODE_CALL: {
         unsigned label = opcode.src[0].base.index[0].imm;
         unsigned tgsi_token_label = 0;
         ureg_CAL(ureg, &tgsi_token_label);
         Shader_tgsi_add_call(&sx, label, tgsi_token_label);
      }
         break;
      case D3D10_SB_OPCODE_EMIT:
         ureg_EMIT(ureg, ureg_imm1u(ureg, 0));
         break;
      case D3D10_SB_OPCODE_CUT:
         ureg_ENDPRIM(ureg, ureg_imm1u(ureg, 0));
         break;
      case D3D10_SB_OPCODE_EMITTHENCUT:
         ureg_EMIT(ureg, ureg_imm1u(ureg, 0));
         ureg_ENDPRIM(ureg, ureg_imm1u(ureg, 0));
         break;
      case D3D10_SB_OPCODE_DCL_INDEX_RANGE:
         /* 外壳补丁阶段的 o# 与外壳、域的 vpc# 上的范围登记给带下标的补丁
          * 常量读写（ShaderTGSI_hs.c）。其它寄存器上的范围由通用的间接寻址
          * 处理，这里没有用途。 */
         Shader_tgsi_hs_dcl_index_range(&sx, &opcode);
         break;
      case D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS:
         /* [earlydepthstencil] 编成 global flags 的
          * forceEarlyDepthStencil 位（WDK 头 d3d11TokenizedProgramFormat.hpp 的
          * D3D11_SB_GLOBAL_FLAG_FORCE_EARLY_DEPTH_STENCIL）。TGSI 用属性
          * FS_EARLY_DEPTH_STENCIL 带到 NIR 的 info.fs.early_fragment_tests。
          * 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。
          * 位本身是 11.0 的，SM4 程序带它属非法输入；按版本只对 SM5 生效，
          * 保持 SM4 的翻译结果不变。 */
         if (parser.header.major_version >= 5 &&
             opcode.specific.global_flags.force_early_depth_stencil) {
            ureg_property(ureg, TGSI_PROPERTY_FS_EARLY_DEPTH_STENCIL, 1);
         }
         break;
      default:
         {
            uint i;
            struct ureg_dst dst[SHADER_MAX_DST_OPERANDS];
            struct ureg_src src[SHADER_MAX_SRC_OPERANDS];

            assert(ox->tgsi_opcode != TGSI_EXPAND);

            if (ox->tgsi_opcode == TGSI_LOG_UNSUPPORTED) {
               /* 跳过这条指令，整条着色器在翻译结束时作废。 */
               SHADER_FATAL_FMT("unsupported D3D10 opcode %u",
                                (unsigned)opcode.type);
               break;
            }

            /* Destination operands. 标量输出由 translate_dst_operand 换成临时
             * 寄存器的 .x，指令收尾时搬到输出。 */
            for (i = 0; i < opcode.num_dst; i++) {
               dst[i] = translate_dst_operand(&sx, &opcode.dst[i],
                                              opcode.saturate);
            }

            /* Source operands. */
            for (i = 0; i < opcode.num_src; i++) {
               src[i] = translate_src_operand(&sx, &opcode.src[i], ox->format);
            }

            ureg_insn(ureg,
                      ox->tgsi_opcode,
                      dst,
                      opcode.num_dst,
                      src,
                      opcode.num_src, 0);
         }
      }

   next_opcode:
      /* 指令的唯一收尾：标量输出从临时寄存器搬到输出；带下标的外壳输出写
       * 展开成逐槽的条件写；第一次失败时把字节码转储进日志一次（成功翻译的
       * 指令不转储）。 */
      flush_pending_outputs(&sx);
      Shader_tgsi_hs_after_opcode(&sx);
      if (!shader_dumped && dx10_shader_fatal_reason()) {
         dx10_shader_dump_tokens(code);
         shader_dumped = true;
      }
      Shader_opcode_free(&opcode);
   }

   if (if_depth != 0)
      SHADER_FATAL_FMT("%u if blocks are not closed by endif", if_depth);

   /* 核对函数表列出的函数体都有 label。缺 label 时写
    * 原因（函数表号、调用点、函数体号），下面的标号修补不再断言。 */
   Shader_tgsi_iface_end(&sx);

   if (inside_sub) {
      ureg_ENDSUB(ureg);
   }

   /* 收掉最后一个补丁阶段；没有控制点阶段时补隐式
    * 直通。 */
   Shader_tgsi_hs_end(&sx);

   /* 声明了距离但一次也没写的输出仍要声明 CLIPDIST 与两个个数。 */
   if (sx.clip_out.num_regs)
      clip_out_declare(&sx);

   ureg_END(ureg);

   for (i = 0; i < sx.num_calls; ++i) {
      for (j = 0; j < sx.num_labels; ++j) {
         if (sx.calls[i].d3d_label == sx.labels[j].d3d_label) {
            ureg_fixup_label(sx.ureg,
                             sx.calls[i].tgsi_label_token,
                             sx.labels[j].tgsi_insn_no);
            break;
         }
      }
      /* 未定义标号：接口一侧已由 Shader_tgsi_iface_end 写原因，SM4 的 call
       * 到这里仍可能对不上（前端修补标号时断言在前，正常字节码到不了）。
       * 不再断言，写原因丢整条着色器。 */
      if (j == sx.num_labels)
         SHADER_FATAL_FMT("call to label %u, which has no label in the shader",
                          sx.calls[i].d3d_label);
   }
   /* ureg 已进入错误令牌（立即数、声明个数超出容量或令牌缓冲分配失败）时
    * 不取令牌：ureg_get_tokens 会返回指向静态错误令牌的指针。 */
   if (!dx10_shader_fatal_reason() && ureg_has_error(ureg))
      SHADER_FATAL_FMT("the TGSI builder ran out of room (more than %u "
                       "immediate vec4 with the %u of the immediate constant "
                       "buffer, too many inputs, outputs or system values, or "
                       "no memory for the token buffer)",
                       (unsigned)SHADER_MAX_IMMEDIATE_VEC4, sx.icb_vec4s);

   if (!dx10_shader_fatal_reason()) {
      tokens = ureg_get_tokens(ureg, &nr_tokens);
      assert(tokens);
      if (st_debug & ST_DEBUG_TGSI)
         tgsi_dump(tokens, 0);
      if (info)
         xlate_fill_info(&sx, info);
   }

out:
   xlate_release(&sx);
   if (ureg)
      ureg_destroy(ureg);
   return tokens;
}

const struct tgsi_token *
Shader_tgsi_translate(const unsigned *code,
                      unsigned *output_mapping)
{
   /* 手写字节码的单测与不需要元数据的调用：声明语义只来自字节码。 */
   return tgsi_translate(code, output_mapping, NULL, NULL, NULL);
}

const struct tgsi_token *
Shader_tgsi_translate_info(const unsigned *code,
                           unsigned *output_mapping,
                           struct Shader_tgsi_info *info)
{
   return tgsi_translate(code, output_mapping, NULL, NULL, info);
}

const struct tgsi_token *
Shader_tgsi_translate_sig(const unsigned *code,
                          unsigned *output_mapping,
                          const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures,
                          struct Shader_tgsi_info *info)
{
   return tgsi_translate(code, output_mapping, NULL, signatures, info);
}

const struct tgsi_token *
Shader_tgsi_translate_tess(const unsigned *code,
                           unsigned *output_mapping,
                           const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *signatures,
                           struct Shader_tgsi_info *info)
{
   return tgsi_translate(code, output_mapping, signatures, NULL, info);
}
