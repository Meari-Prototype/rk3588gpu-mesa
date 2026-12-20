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
 * ShaderParse.c --
 *    Functions for parsing shader tokens.
 *
 * 部分代码移植自 ref/virtio-win-mesa 的 ShaderParse.c：操作数与扩展
 * 记号的读取（ShaderParse.c）、声明专用字段与尾部
 * DWORD。改写处按本项目"第一个失败原因"的机制回错，不再
 * 用 yttrium 的日志宏，也不在坏输入上断言。
 */

#include <stdarg.h>

#include "Debug.h"
#include "ShaderParse.h"

#include "util/macros.h"
#include "util/u_memory.h"


void
Shader_parse_init(struct Shader_parser *parser,
                       const unsigned *code)
{
   parser->curr = parser->code = code;
   parser->error[0] = '\0';

   parser->header.type = DECODE_D3D10_SB_TOKENIZED_PROGRAM_TYPE(*parser->curr);
   parser->header.major_version = DECODE_D3D10_SB_TOKENIZED_PROGRAM_MAJOR_VERSION(*parser->curr);
   parser->header.minor_version = DECODE_D3D10_SB_TOKENIZED_PROGRAM_MINOR_VERSION(*parser->curr);
   parser->curr++;

   parser->header.size = DECODE_D3D10_SB_TOKENIZED_PROGRAM_LENGTH(*parser->curr);
   parser->curr++;
}

#define OP_NOT_DONE (1 << 0) /* not implemented yet */
#define OP_SATURATE (1 << 1) /* saturate in opcode specific control */
#define OP_TEST_BOOLEAN (1 << 2) /* test boolean in opcode specific control */
#define OP_DCL (1 << 3) /* custom opcode specific control */
#define OP_RESINFO_RET_TYPE (1 << 4) /* return type for resinfo */
#define OP_INSTR_RET_TYPE (1 << 5) /* sampleinfo 的返回类型 */

/* 解析时就回错的原因。写清是哪一项不支持，翻译层随后按
 * opcode.unsupported 丢掉整条着色器。 */
#define REASON_RESERVED "reserved opcode"
#define REASON_DEBUG "abort and debug_break are debug opcodes and are not supported"
#define REASON_FEEDBACK "tiled-resource feedback (Tier 2) is not supported"

struct dx10_opcode_info {
   D3D10_SB_OPCODE_TYPE type;
   const char *name;
   unsigned num_dst;
   unsigned num_src;
   unsigned flags;
   /* 非空表示解析时就回错，字符串写明哪一项不支持。 */
   const char *reject;
};

#define _(_opcode) _opcode, #_opcode

/* 表里的条目按下标初始化，名字用 um/d3d11TokenizedProgramFormat.hpp 的枚举名，便于日志
 * 与 SDK 对照。这些条目的操作数个数部分移植自 ref/virtio-win-mesa 的
 * ShaderParse.c。操作数个数、声明字段与回错原因按指令分别填写。 */
#define OP5(_opcode, _wdk_name, _num_dst, _num_src, _flags) \
   [_opcode] = {_opcode, #_wdk_name, _num_dst, _num_src, _flags, NULL}
#define OP5R(_opcode, _wdk_name, _num_dst, _num_src, _reason) \
   [_opcode] = {_opcode, #_wdk_name, _num_dst, _num_src, 0, _reason}

static const struct dx10_opcode_info
opcode_info[D3D10_SB_NUM_OPCODES] = {
   {_(D3D10_SB_OPCODE_ADD),                              1, 2, OP_SATURATE},
   {_(D3D10_SB_OPCODE_AND),                              1, 2, 0},
   {_(D3D10_SB_OPCODE_BREAK),                            0, 0, 0},
   {_(D3D10_SB_OPCODE_BREAKC),                           0, 1, OP_TEST_BOOLEAN},
   {_(D3D10_SB_OPCODE_CALL),                             0, 1, 0},
   {_(D3D10_SB_OPCODE_CALLC),                            0, 2, OP_TEST_BOOLEAN},
   {_(D3D10_SB_OPCODE_CASE),                             0, 1, 0},
   {_(D3D10_SB_OPCODE_CONTINUE),                         0, 0, 0},
   {_(D3D10_SB_OPCODE_CONTINUEC),                        0, 1, OP_TEST_BOOLEAN},
   {_(D3D10_SB_OPCODE_CUT),                              0, 0, 0},
   {_(D3D10_SB_OPCODE_DEFAULT),                          0, 0, 0},
   {_(D3D10_SB_OPCODE_DERIV_RTX),                        1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_DERIV_RTY),                        1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_DISCARD),                          0, 1, OP_TEST_BOOLEAN},
   {_(D3D10_SB_OPCODE_DIV),                              1, 2, OP_SATURATE},
   {_(D3D10_SB_OPCODE_DP2),                              1, 2, OP_SATURATE},
   {_(D3D10_SB_OPCODE_DP3),                              1, 2, OP_SATURATE},
   {_(D3D10_SB_OPCODE_DP4),                              1, 2, OP_SATURATE},
   {_(D3D10_SB_OPCODE_ELSE),                             0, 0, 0},
   {_(D3D10_SB_OPCODE_EMIT),                             0, 0, 0},
   {_(D3D10_SB_OPCODE_EMITTHENCUT),                      0, 0, 0},
   {_(D3D10_SB_OPCODE_ENDIF),                            0, 0, 0},
   {_(D3D10_SB_OPCODE_ENDLOOP),                          0, 0, 0},
   {_(D3D10_SB_OPCODE_ENDSWITCH),                        0, 0, 0},
   {_(D3D10_SB_OPCODE_EQ),                               1, 2, 0},
   {_(D3D10_SB_OPCODE_EXP),                              1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_FRC),                              1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_FTOI),                             1, 1, 0},
   {_(D3D10_SB_OPCODE_FTOU),                             1, 1, 0},
   {_(D3D10_SB_OPCODE_GE),                               1, 2, 0},
   {_(D3D10_SB_OPCODE_IADD),                             1, 2, 0},
   {_(D3D10_SB_OPCODE_IF),                               0, 1, OP_TEST_BOOLEAN},
   {_(D3D10_SB_OPCODE_IEQ),                              1, 2, 0},
   {_(D3D10_SB_OPCODE_IGE),                              1, 2, 0},
   {_(D3D10_SB_OPCODE_ILT),                              1, 2, 0},
   {_(D3D10_SB_OPCODE_IMAD),                             1, 3, 0},
   {_(D3D10_SB_OPCODE_IMAX),                             1, 2, 0},
   {_(D3D10_SB_OPCODE_IMIN),                             1, 2, 0},
   {_(D3D10_SB_OPCODE_IMUL),                             2, 2, 0},
   {_(D3D10_SB_OPCODE_INE),                              1, 2, 0},
   {_(D3D10_SB_OPCODE_INEG),                             1, 1, 0},
   {_(D3D10_SB_OPCODE_ISHL),                             1, 2, 0},
   {_(D3D10_SB_OPCODE_ISHR),                             1, 2, 0},
   {_(D3D10_SB_OPCODE_ITOF),                             1, 1, 0},
   {_(D3D10_SB_OPCODE_LABEL),                            0, 1, 0},
   {_(D3D10_SB_OPCODE_LD),                               1, 2, 0},
   {_(D3D10_SB_OPCODE_LD_MS),                            1, 3, 0},
   {_(D3D10_SB_OPCODE_LOG),                              1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_LOOP),                             0, 0, 0},
   {_(D3D10_SB_OPCODE_LT),                               1, 2, 0},
   {_(D3D10_SB_OPCODE_MAD),                              1, 3, OP_SATURATE},
   {_(D3D10_SB_OPCODE_MIN),                              1, 2, OP_SATURATE},
   {_(D3D10_SB_OPCODE_MAX),                              1, 2, OP_SATURATE},
   {_(D3D10_SB_OPCODE_CUSTOMDATA),                       0, 0, 0},
   {_(D3D10_SB_OPCODE_MOV),                              1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_MOVC),                             1, 3, OP_SATURATE},
   {_(D3D10_SB_OPCODE_MUL),                              1, 2, OP_SATURATE},
   {_(D3D10_SB_OPCODE_NE),                               1, 2, 0},
   {_(D3D10_SB_OPCODE_NOP),                              0, 0, 0},
   {_(D3D10_SB_OPCODE_NOT),                              1, 1, 0},
   {_(D3D10_SB_OPCODE_OR),                               1, 2, 0},
   {_(D3D10_SB_OPCODE_RESINFO),                          1, 2, OP_RESINFO_RET_TYPE},
   {_(D3D10_SB_OPCODE_RET),                              0, 0, 0},
   {_(D3D10_SB_OPCODE_RETC),                             0, 1, OP_TEST_BOOLEAN},
   {_(D3D10_SB_OPCODE_ROUND_NE),                         1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_ROUND_NI),                         1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_ROUND_PI),                         1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_ROUND_Z),                          1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_RSQ),                              1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_SAMPLE),                           1, 3, 0},
   {_(D3D10_SB_OPCODE_SAMPLE_C),                         1, 4, 0},
   {_(D3D10_SB_OPCODE_SAMPLE_C_LZ),                      1, 4, 0},
   {_(D3D10_SB_OPCODE_SAMPLE_L),                         1, 4, 0},
   {_(D3D10_SB_OPCODE_SAMPLE_D),                         1, 5, 0},
   {_(D3D10_SB_OPCODE_SAMPLE_B),                         1, 4, 0},
   {_(D3D10_SB_OPCODE_SQRT),                             1, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_SWITCH),                           0, 1, 0},
   {_(D3D10_SB_OPCODE_SINCOS),                           2, 1, OP_SATURATE},
   {_(D3D10_SB_OPCODE_UDIV),                             2, 2, 0},
   {_(D3D10_SB_OPCODE_ULT),                              1, 2, 0},
   {_(D3D10_SB_OPCODE_UGE),                              1, 2, 0},
   {_(D3D10_SB_OPCODE_UMUL),                             2, 2, 0},
   {_(D3D10_SB_OPCODE_UMAD),                             1, 3, 0},
   {_(D3D10_SB_OPCODE_UMAX),                             1, 2, 0},
   {_(D3D10_SB_OPCODE_UMIN),                             1, 2, 0},
   {_(D3D10_SB_OPCODE_USHR),                             1, 2, 0},
   {_(D3D10_SB_OPCODE_UTOF),                             1, 1, 0},
   {_(D3D10_SB_OPCODE_XOR),                              1, 2, 0},
   {_(D3D10_SB_OPCODE_DCL_RESOURCE),                     1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER),              0, 1, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_SAMPLER),                      1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_INDEX_RANGE),                  1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY), 0, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_GS_INPUT_PRIMITIVE),           0, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_MAX_OUTPUT_VERTEX_COUNT),      0, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_INPUT),                        1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_INPUT_SGV),                    1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_INPUT_SIV),                    1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_INPUT_PS),                     1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_INPUT_PS_SGV),                 1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_INPUT_PS_SIV),                 1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_OUTPUT),                       1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_OUTPUT_SGV),                   1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_OUTPUT_SIV),                   1, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_TEMPS),                        0, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_INDEXABLE_TEMP),               0, 0, OP_DCL},
   {_(D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS),                 0, 0, OP_DCL},
   [D3D10_SB_OPCODE_RESERVED0] = {
      D3D10_SB_OPCODE_RESERVED0, "D3D10_SB_OPCODE_RESERVED0", 0, 0, OP_NOT_DONE,
      NULL},
   /* SM 4.1 的四条（ps/vs/gs_4_1，FL 10_1）。操作数个数照 fxc 的反汇编：
    *   lod        dst, address, resource, sampler
    *   gather4    dst, address, resource, sampler   （可带 aoffimmi 扩展 token）
    *   samplepos  dst, resource|rasterizer, sample_index
    *   sampleinfo dst, resource|rasterizer            （[12:11] 返回类型，_uint 后缀） */
   {_(D3D10_1_SB_OPCODE_LOD),                            1, 3, 0},
   {_(D3D10_1_SB_OPCODE_GATHER4),                        1, 3, 0},
   {_(D3D10_1_SB_OPCODE_SAMPLE_POS),                     1, 2, 0},
   {_(D3D10_1_SB_OPCODE_SAMPLE_INFO),                    1, 1, OP_INSTR_RET_TYPE},

   /* SM 5.0、11.1 与 WDDM 1.3 反馈类。操作数个数照 D3D11 的指令格式。解析器
    * 读全操作数与声明字段，翻译由 ShaderTGSI.c 的 5.0 分派入口完成；调试指令、
    * 反馈类与保留项在这里回错并写原因。 */
   OP5R(DX10_1_SM5_OPCODE_RESERVED1, D3D10_1_SB_OPCODE_RESERVED1, 0, 0, REASON_RESERVED),
   OP5(DX11_SM5_OPCODE_HS_DECLS, D3D11_SB_OPCODE_HS_DECLS, 0, 0, 0),
   OP5(DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE, D3D11_SB_OPCODE_HS_CONTROL_POINT_PHASE, 0, 0, 0),
   OP5(DX11_SM5_OPCODE_HS_FORK_PHASE, D3D11_SB_OPCODE_HS_FORK_PHASE, 0, 0, 0),
   OP5(DX11_SM5_OPCODE_HS_JOIN_PHASE, D3D11_SB_OPCODE_HS_JOIN_PHASE, 0, 0, 0),
   /* 几何着色器的三条流指令各带一个流号操作数
    *（操作数类型 STREAM，一维立即数下标），流号本身不是 D3D 的寄存器。 */
   OP5(DX11_SM5_OPCODE_EMIT_STREAM, D3D11_SB_OPCODE_EMIT_STREAM, 0, 1, 0),
   OP5(DX11_SM5_OPCODE_CUT_STREAM, D3D11_SB_OPCODE_CUT_STREAM, 0, 1, 0),
   OP5(DX11_SM5_OPCODE_EMITTHENCUT_STREAM, D3D11_SB_OPCODE_EMITTHENCUT_STREAM, 0, 1, 0),
   /* fcall 带一个裸 DWORD（函数表内的下标）再跟一个接口操作数，
    * 三条声明只带裸 DWORD（操作数个数为 0），字段在下面“指令尾部的专用字段”
    * 里读。um/d3d11TokenizedProgramFormat.hpp 写明这些位置没有操作数记号。 */
   OP5(DX11_SM5_OPCODE_INTERFACE_CALL, D3D11_SB_OPCODE_INTERFACE_CALL, 0, 1, 0),
   OP5(DX10_SM5_OPCODE_BUFINFO, D3D11_SB_OPCODE_BUFINFO, 1, 1, 0),
   OP5(DX10_SM5_OPCODE_DERIV_RTX_COARSE, D3D11_SB_OPCODE_DERIV_RTX_COARSE, 1, 1, OP_SATURATE),
   OP5(DX10_SM5_OPCODE_DERIV_RTX_FINE, D3D11_SB_OPCODE_DERIV_RTX_FINE, 1, 1, OP_SATURATE),
   OP5(DX10_SM5_OPCODE_DERIV_RTY_COARSE, D3D11_SB_OPCODE_DERIV_RTY_COARSE, 1, 1, OP_SATURATE),
   OP5(DX10_SM5_OPCODE_DERIV_RTY_FINE, D3D11_SB_OPCODE_DERIV_RTY_FINE, 1, 1, OP_SATURATE),
   OP5(DX11_SM5_OPCODE_GATHER4_C, D3D11_SB_OPCODE_GATHER4_C, 1, 4, 0),
   OP5(DX11_SM5_OPCODE_GATHER4_PO, D3D11_SB_OPCODE_GATHER4_PO, 1, 4, 0),
   OP5(DX11_SM5_OPCODE_GATHER4_PO_C, D3D11_SB_OPCODE_GATHER4_PO_C, 1, 5, 0),
   OP5(DX10_SM5_OPCODE_RCP, D3D11_SB_OPCODE_RCP, 1, 1, OP_SATURATE),
   OP5(DX10_SM5_OPCODE_F32TOF16, D3D11_SB_OPCODE_F32TOF16, 1, 1, 0),
   OP5(DX10_SM5_OPCODE_F16TOF32, D3D11_SB_OPCODE_F16TOF32, 1, 1, 0),
   OP5(DX11_SM5_OPCODE_UADDC, D3D11_SB_OPCODE_UADDC, 2, 2, 0),
   OP5(DX11_SM5_OPCODE_USUBB, D3D11_SB_OPCODE_USUBB, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_COUNTBITS, D3D11_SB_OPCODE_COUNTBITS, 1, 1, 0),
   OP5(DX10_SM5_OPCODE_FIRSTBIT_HI, D3D11_SB_OPCODE_FIRSTBIT_HI, 1, 1, 0),
   OP5(DX10_SM5_OPCODE_FIRSTBIT_LO, D3D11_SB_OPCODE_FIRSTBIT_LO, 1, 1, 0),
   OP5(DX10_SM5_OPCODE_FIRSTBIT_SHI, D3D11_SB_OPCODE_FIRSTBIT_SHI, 1, 1, 0),
   OP5(DX10_SM5_OPCODE_UBFE, D3D11_SB_OPCODE_UBFE, 1, 3, 0),
   OP5(DX10_SM5_OPCODE_IBFE, D3D11_SB_OPCODE_IBFE, 1, 3, 0),
   OP5(DX10_SM5_OPCODE_BFI, D3D11_SB_OPCODE_BFI, 1, 4, 0),
   OP5(DX10_SM5_OPCODE_BFREV, D3D11_SB_OPCODE_BFREV, 1, 1, 0),
   OP5(DX10_SM5_OPCODE_SWAPC, D3D11_SB_OPCODE_SWAPC, 2, 3, 0),
   /* dcl_stream 也带一个流号操作数；流 0 与 1～3 的声明
    * 在翻译层只核范围，多流的输出声明与发射走同一条路。 */
   OP5(DX11_SM5_OPCODE_DCL_STREAM, D3D11_SB_OPCODE_DCL_STREAM, 0, 1, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_FUNCTION_BODY, D3D11_SB_OPCODE_DCL_FUNCTION_BODY, 0, 0, 0),
   OP5(DX11_SM5_OPCODE_DCL_FUNCTION_TABLE, D3D11_SB_OPCODE_DCL_FUNCTION_TABLE, 0, 0, 0),
   OP5(DX11_SM5_OPCODE_DCL_INTERFACE, D3D11_SB_OPCODE_DCL_INTERFACE, 0, 0, 0),
   OP5(DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, D3D11_SB_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, 0, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, D3D11_SB_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, 0, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_TESS_DOMAIN, D3D11_SB_OPCODE_DCL_TESS_DOMAIN, 0, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_TESS_PARTITIONING, D3D11_SB_OPCODE_DCL_TESS_PARTITIONING, 0, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE, D3D11_SB_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE, 0, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR, D3D11_SB_OPCODE_DCL_HS_MAX_TESSFACTOR, 0, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT, D3D11_SB_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT, 0, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT, D3D11_SB_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT, 0, 0, OP_DCL),
   OP5(DX10_SM5_OPCODE_DCL_THREAD_GROUP, D3D11_SB_OPCODE_DCL_THREAD_GROUP, 0, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED, D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED, 1, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW, D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW, 1, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED, D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED, 1, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW, D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW, 1, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED, D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED, 1, 0, OP_DCL),
   OP5(DX10_SM5_OPCODE_DCL_RESOURCE_RAW, D3D11_SB_OPCODE_DCL_RESOURCE_RAW, 1, 0, OP_DCL),
   OP5(DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED, D3D11_SB_OPCODE_DCL_RESOURCE_STRUCTURED, 1, 0, OP_DCL),
   OP5(DX11_SM5_OPCODE_LD_UAV_TYPED, D3D11_SB_OPCODE_LD_UAV_TYPED, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_STORE_UAV_TYPED, D3D11_SB_OPCODE_STORE_UAV_TYPED, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_LD_RAW, D3D11_SB_OPCODE_LD_RAW, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_STORE_RAW, D3D11_SB_OPCODE_STORE_RAW, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_LD_STRUCTURED, D3D11_SB_OPCODE_LD_STRUCTURED, 1, 3, 0),
   OP5(DX10_SM5_OPCODE_STORE_STRUCTURED, D3D11_SB_OPCODE_STORE_STRUCTURED, 1, 3, 0),
   OP5(DX10_SM5_OPCODE_ATOMIC_AND, D3D11_SB_OPCODE_ATOMIC_AND, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_ATOMIC_OR, D3D11_SB_OPCODE_ATOMIC_OR, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_ATOMIC_XOR, D3D11_SB_OPCODE_ATOMIC_XOR, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_ATOMIC_CMP_STORE, D3D11_SB_OPCODE_ATOMIC_CMP_STORE, 1, 3, 0),
   OP5(DX10_SM5_OPCODE_ATOMIC_IADD, D3D11_SB_OPCODE_ATOMIC_IADD, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_ATOMIC_IMAX, D3D11_SB_OPCODE_ATOMIC_IMAX, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_ATOMIC_IMIN, D3D11_SB_OPCODE_ATOMIC_IMIN, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_ATOMIC_UMAX, D3D11_SB_OPCODE_ATOMIC_UMAX, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_ATOMIC_UMIN, D3D11_SB_OPCODE_ATOMIC_UMIN, 1, 2, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC, D3D11_SB_OPCODE_IMM_ATOMIC_ALLOC, 2, 0, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME, D3D11_SB_OPCODE_IMM_ATOMIC_CONSUME, 2, 0, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_IADD, D3D11_SB_OPCODE_IMM_ATOMIC_IADD, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_AND, D3D11_SB_OPCODE_IMM_ATOMIC_AND, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_OR, D3D11_SB_OPCODE_IMM_ATOMIC_OR, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_XOR, D3D11_SB_OPCODE_IMM_ATOMIC_XOR, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_EXCH, D3D11_SB_OPCODE_IMM_ATOMIC_EXCH, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH, D3D11_SB_OPCODE_IMM_ATOMIC_CMP_EXCH, 2, 3, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_IMAX, D3D11_SB_OPCODE_IMM_ATOMIC_IMAX, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_IMIN, D3D11_SB_OPCODE_IMM_ATOMIC_IMIN, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_UMAX, D3D11_SB_OPCODE_IMM_ATOMIC_UMAX, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_IMM_ATOMIC_UMIN, D3D11_SB_OPCODE_IMM_ATOMIC_UMIN, 2, 2, 0),
   OP5(DX10_SM5_OPCODE_SYNC, D3D11_SB_OPCODE_SYNC, 0, 0, 0),
   /* 双精度：解析层仍然读操作数，回错在翻译层。这样
    * reject_double 也能解析到末尾，判据"每个语料都解析完"才成立。 */
   OP5(DX11_SM5_OPCODE_DADD, D3D11_SB_OPCODE_DADD, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_DMAX, D3D11_SB_OPCODE_DMAX, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_DMIN, D3D11_SB_OPCODE_DMIN, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_DMUL, D3D11_SB_OPCODE_DMUL, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_DEQ, D3D11_SB_OPCODE_DEQ, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_DGE, D3D11_SB_OPCODE_DGE, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_DLT, D3D11_SB_OPCODE_DLT, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_DNE, D3D11_SB_OPCODE_DNE, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_DMOV, D3D11_SB_OPCODE_DMOV, 1, 1, 0),
   OP5(DX11_SM5_OPCODE_DMOVC, D3D11_SB_OPCODE_DMOVC, 1, 3, 0),
   OP5(DX11_SM5_OPCODE_DTOF, D3D11_SB_OPCODE_DTOF, 1, 1, 0),
   OP5(DX11_SM5_OPCODE_FTOD, D3D11_SB_OPCODE_FTOD, 1, 1, 0),
   OP5(DX11_SM5_OPCODE_EVAL_SNAPPED, D3D11_SB_OPCODE_EVAL_SNAPPED, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_EVAL_SAMPLE_INDEX, D3D11_SB_OPCODE_EVAL_SAMPLE_INDEX, 1, 2, 0),
   OP5(DX11_SM5_OPCODE_EVAL_CENTROID, D3D11_SB_OPCODE_EVAL_CENTROID, 1, 1, 0),
   /* 几何着色器的实例数声明没有操作数，个数在操作码
    * 记号后面的 DWORD 里。 */
   OP5(DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT, D3D11_SB_OPCODE_DCL_GS_INSTANCE_COUNT, 0, 0, OP_DCL),
   OP5R(DX11_SM5_OPCODE_ABORT, D3D11_SB_OPCODE_ABORT, 0, 0, REASON_DEBUG),
   OP5R(DX11_SM5_OPCODE_DEBUG_BREAK, D3D11_SB_OPCODE_DEBUG_BREAK, 0, 0, REASON_DEBUG),
   OP5R(DX11_SM5_OPCODE_RESERVED0, D3D11_SB_OPCODE_RESERVED0, 0, 0, REASON_RESERVED),
   OP5(DX11_1_SM5_OPCODE_DDIV, D3D11_1_SB_OPCODE_DDIV, 1, 2, 0),
   OP5(DX11_1_SM5_OPCODE_DFMA, D3D11_1_SB_OPCODE_DFMA, 1, 3, 0),
   OP5(DX11_1_SM5_OPCODE_DRCP, D3D11_1_SB_OPCODE_DRCP, 1, 1, 0),
   OP5(DX11_1_SM5_OPCODE_MSAD, D3D11_1_SB_OPCODE_MSAD, 1, 3, 0),
   OP5(DX11_1_SM5_OPCODE_DTOI, D3D11_1_SB_OPCODE_DTOI, 1, 1, 0),
   OP5(DX11_1_SM5_OPCODE_DTOU, D3D11_1_SB_OPCODE_DTOU, 1, 1, 0),
   OP5(DX11_1_SM5_OPCODE_ITOD, D3D11_1_SB_OPCODE_ITOD, 1, 1, 0),
   OP5(DX11_1_SM5_OPCODE_UTOD, D3D11_1_SB_OPCODE_UTOD, 1, 1, 0),
   OP5R(DX11_1_SM5_OPCODE_RESERVED0, D3D11_1_SB_OPCODE_RESERVED0, 0, 0, REASON_RESERVED),
   OP5R(DXWDDM1_3_SM5_OPCODE_GATHER4_FEEDBACK, D3DWDDM1_3_SB_OPCODE_GATHER4_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_GATHER4_C_FEEDBACK, D3DWDDM1_3_SB_OPCODE_GATHER4_C_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_GATHER4_PO_FEEDBACK, D3DWDDM1_3_SB_OPCODE_GATHER4_PO_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_GATHER4_PO_C_FEEDBACK, D3DWDDM1_3_SB_OPCODE_GATHER4_PO_C_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_LD_FEEDBACK, D3DWDDM1_3_SB_OPCODE_LD_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_LD_MS_FEEDBACK, D3DWDDM1_3_SB_OPCODE_LD_MS_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_LD_UAV_TYPED_FEEDBACK, D3DWDDM1_3_SB_OPCODE_LD_UAV_TYPED_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_LD_RAW_FEEDBACK, D3DWDDM1_3_SB_OPCODE_LD_RAW_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_LD_STRUCTURED_FEEDBACK, D3DWDDM1_3_SB_OPCODE_LD_STRUCTURED_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_SAMPLE_L_FEEDBACK, D3DWDDM1_3_SB_OPCODE_SAMPLE_L_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_SAMPLE_C_LZ_FEEDBACK, D3DWDDM1_3_SB_OPCODE_SAMPLE_C_LZ_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_SAMPLE_CLAMP_FEEDBACK, D3DWDDM1_3_SB_OPCODE_SAMPLE_CLAMP_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_SAMPLE_B_CLAMP_FEEDBACK, D3DWDDM1_3_SB_OPCODE_SAMPLE_B_CLAMP_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_SAMPLE_D_CLAMP_FEEDBACK, D3DWDDM1_3_SB_OPCODE_SAMPLE_D_CLAMP_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_SAMPLE_C_CLAMP_FEEDBACK, D3DWDDM1_3_SB_OPCODE_SAMPLE_C_CLAMP_FEEDBACK, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_CHECK_ACCESS_FULLY_MAPPED, D3DWDDM1_3_SB_OPCODE_CHECK_ACCESS_FULLY_MAPPED, 0, 0, REASON_FEEDBACK),
   OP5R(DXWDDM1_3_SM5_OPCODE_RESERVED0, D3DWDDM1_3_SB_OPCODE_RESERVED0, 0, 0, REASON_RESERVED),
};

/* 与 um/d3d11TokenizedProgramFormat.hpp 的同名枚举逐个同值核对。WDK 的 C++ 头由 d3d10umddi.h 带进来，
 * 这里不另行包含。 */
static_assert(DX10_1_SM5_OPCODE_RESERVED1 == D3D10_1_SB_OPCODE_RESERVED1, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_HS_DECLS == D3D11_SB_OPCODE_HS_DECLS, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE == D3D11_SB_OPCODE_HS_CONTROL_POINT_PHASE, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_HS_FORK_PHASE == D3D11_SB_OPCODE_HS_FORK_PHASE, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_HS_JOIN_PHASE == D3D11_SB_OPCODE_HS_JOIN_PHASE, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_EMIT_STREAM == D3D11_SB_OPCODE_EMIT_STREAM, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_CUT_STREAM == D3D11_SB_OPCODE_CUT_STREAM, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_EMITTHENCUT_STREAM == D3D11_SB_OPCODE_EMITTHENCUT_STREAM, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_INTERFACE_CALL == D3D11_SB_OPCODE_INTERFACE_CALL, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_BUFINFO == D3D11_SB_OPCODE_BUFINFO, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_DERIV_RTX_COARSE == D3D11_SB_OPCODE_DERIV_RTX_COARSE, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_DERIV_RTX_FINE == D3D11_SB_OPCODE_DERIV_RTX_FINE, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_DERIV_RTY_COARSE == D3D11_SB_OPCODE_DERIV_RTY_COARSE, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_DERIV_RTY_FINE == D3D11_SB_OPCODE_DERIV_RTY_FINE, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_GATHER4_C == D3D11_SB_OPCODE_GATHER4_C, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_GATHER4_PO == D3D11_SB_OPCODE_GATHER4_PO, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_GATHER4_PO_C == D3D11_SB_OPCODE_GATHER4_PO_C, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_RCP == D3D11_SB_OPCODE_RCP, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_F32TOF16 == D3D11_SB_OPCODE_F32TOF16, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_F16TOF32 == D3D11_SB_OPCODE_F16TOF32, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_UADDC == D3D11_SB_OPCODE_UADDC, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_USUBB == D3D11_SB_OPCODE_USUBB, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_COUNTBITS == D3D11_SB_OPCODE_COUNTBITS, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_FIRSTBIT_HI == D3D11_SB_OPCODE_FIRSTBIT_HI, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_FIRSTBIT_LO == D3D11_SB_OPCODE_FIRSTBIT_LO, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_FIRSTBIT_SHI == D3D11_SB_OPCODE_FIRSTBIT_SHI, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_UBFE == D3D11_SB_OPCODE_UBFE, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IBFE == D3D11_SB_OPCODE_IBFE, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_BFI == D3D11_SB_OPCODE_BFI, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_BFREV == D3D11_SB_OPCODE_BFREV, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_SWAPC == D3D11_SB_OPCODE_SWAPC, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_STREAM == D3D11_SB_OPCODE_DCL_STREAM, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_FUNCTION_BODY == D3D11_SB_OPCODE_DCL_FUNCTION_BODY, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_FUNCTION_TABLE == D3D11_SB_OPCODE_DCL_FUNCTION_TABLE, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_INTERFACE == D3D11_SB_OPCODE_DCL_INTERFACE, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT == D3D11_SB_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT == D3D11_SB_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_TESS_DOMAIN == D3D11_SB_OPCODE_DCL_TESS_DOMAIN, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_TESS_PARTITIONING == D3D11_SB_OPCODE_DCL_TESS_PARTITIONING, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE == D3D11_SB_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR == D3D11_SB_OPCODE_DCL_HS_MAX_TESSFACTOR, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT == D3D11_SB_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT == D3D11_SB_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_DCL_THREAD_GROUP == D3D11_SB_OPCODE_DCL_THREAD_GROUP, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED == D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW == D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED == D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW == D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED == D3D11_SB_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_DCL_RESOURCE_RAW == D3D11_SB_OPCODE_DCL_RESOURCE_RAW, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED == D3D11_SB_OPCODE_DCL_RESOURCE_STRUCTURED, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_LD_UAV_TYPED == D3D11_SB_OPCODE_LD_UAV_TYPED, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_STORE_UAV_TYPED == D3D11_SB_OPCODE_STORE_UAV_TYPED, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_LD_RAW == D3D11_SB_OPCODE_LD_RAW, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_STORE_RAW == D3D11_SB_OPCODE_STORE_RAW, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_LD_STRUCTURED == D3D11_SB_OPCODE_LD_STRUCTURED, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_STORE_STRUCTURED == D3D11_SB_OPCODE_STORE_STRUCTURED, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_ATOMIC_AND == D3D11_SB_OPCODE_ATOMIC_AND, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_ATOMIC_OR == D3D11_SB_OPCODE_ATOMIC_OR, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_ATOMIC_XOR == D3D11_SB_OPCODE_ATOMIC_XOR, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_ATOMIC_CMP_STORE == D3D11_SB_OPCODE_ATOMIC_CMP_STORE, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_ATOMIC_IADD == D3D11_SB_OPCODE_ATOMIC_IADD, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_ATOMIC_IMAX == D3D11_SB_OPCODE_ATOMIC_IMAX, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_ATOMIC_IMIN == D3D11_SB_OPCODE_ATOMIC_IMIN, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_ATOMIC_UMAX == D3D11_SB_OPCODE_ATOMIC_UMAX, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_ATOMIC_UMIN == D3D11_SB_OPCODE_ATOMIC_UMIN, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC == D3D11_SB_OPCODE_IMM_ATOMIC_ALLOC, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME == D3D11_SB_OPCODE_IMM_ATOMIC_CONSUME, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_IADD == D3D11_SB_OPCODE_IMM_ATOMIC_IADD, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_AND == D3D11_SB_OPCODE_IMM_ATOMIC_AND, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_OR == D3D11_SB_OPCODE_IMM_ATOMIC_OR, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_XOR == D3D11_SB_OPCODE_IMM_ATOMIC_XOR, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_EXCH == D3D11_SB_OPCODE_IMM_ATOMIC_EXCH, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH == D3D11_SB_OPCODE_IMM_ATOMIC_CMP_EXCH, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_IMAX == D3D11_SB_OPCODE_IMM_ATOMIC_IMAX, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_IMIN == D3D11_SB_OPCODE_IMM_ATOMIC_IMIN, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_UMAX == D3D11_SB_OPCODE_IMM_ATOMIC_UMAX, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_IMM_ATOMIC_UMIN == D3D11_SB_OPCODE_IMM_ATOMIC_UMIN, "opcode constants must match the WDK header");
static_assert(DX10_SM5_OPCODE_SYNC == D3D11_SB_OPCODE_SYNC, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DADD == D3D11_SB_OPCODE_DADD, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DMAX == D3D11_SB_OPCODE_DMAX, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DMIN == D3D11_SB_OPCODE_DMIN, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DMUL == D3D11_SB_OPCODE_DMUL, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DEQ == D3D11_SB_OPCODE_DEQ, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DGE == D3D11_SB_OPCODE_DGE, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DLT == D3D11_SB_OPCODE_DLT, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DNE == D3D11_SB_OPCODE_DNE, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DMOV == D3D11_SB_OPCODE_DMOV, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DMOVC == D3D11_SB_OPCODE_DMOVC, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DTOF == D3D11_SB_OPCODE_DTOF, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_FTOD == D3D11_SB_OPCODE_FTOD, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_EVAL_SNAPPED == D3D11_SB_OPCODE_EVAL_SNAPPED, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_EVAL_SAMPLE_INDEX == D3D11_SB_OPCODE_EVAL_SAMPLE_INDEX, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_EVAL_CENTROID == D3D11_SB_OPCODE_EVAL_CENTROID, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT == D3D11_SB_OPCODE_DCL_GS_INSTANCE_COUNT, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_ABORT == D3D11_SB_OPCODE_ABORT, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_DEBUG_BREAK == D3D11_SB_OPCODE_DEBUG_BREAK, "opcode constants must match the WDK header");
static_assert(DX11_SM5_OPCODE_RESERVED0 == D3D11_SB_OPCODE_RESERVED0, "opcode constants must match the WDK header");
static_assert(DX11_1_SM5_OPCODE_DDIV == D3D11_1_SB_OPCODE_DDIV, "opcode constants must match the WDK header");
static_assert(DX11_1_SM5_OPCODE_DFMA == D3D11_1_SB_OPCODE_DFMA, "opcode constants must match the WDK header");
static_assert(DX11_1_SM5_OPCODE_DRCP == D3D11_1_SB_OPCODE_DRCP, "opcode constants must match the WDK header");
static_assert(DX11_1_SM5_OPCODE_MSAD == D3D11_1_SB_OPCODE_MSAD, "opcode constants must match the WDK header");
static_assert(DX11_1_SM5_OPCODE_DTOI == D3D11_1_SB_OPCODE_DTOI, "opcode constants must match the WDK header");
static_assert(DX11_1_SM5_OPCODE_DTOU == D3D11_1_SB_OPCODE_DTOU, "opcode constants must match the WDK header");
static_assert(DX11_1_SM5_OPCODE_ITOD == D3D11_1_SB_OPCODE_ITOD, "opcode constants must match the WDK header");
static_assert(DX11_1_SM5_OPCODE_UTOD == D3D11_1_SB_OPCODE_UTOD, "opcode constants must match the WDK header");
static_assert(DX11_1_SM5_OPCODE_RESERVED0 == D3D11_1_SB_OPCODE_RESERVED0, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_GATHER4_FEEDBACK == D3DWDDM1_3_SB_OPCODE_GATHER4_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_GATHER4_C_FEEDBACK == D3DWDDM1_3_SB_OPCODE_GATHER4_C_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_GATHER4_PO_FEEDBACK == D3DWDDM1_3_SB_OPCODE_GATHER4_PO_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_GATHER4_PO_C_FEEDBACK == D3DWDDM1_3_SB_OPCODE_GATHER4_PO_C_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_LD_FEEDBACK == D3DWDDM1_3_SB_OPCODE_LD_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_LD_MS_FEEDBACK == D3DWDDM1_3_SB_OPCODE_LD_MS_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_LD_UAV_TYPED_FEEDBACK == D3DWDDM1_3_SB_OPCODE_LD_UAV_TYPED_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_LD_RAW_FEEDBACK == D3DWDDM1_3_SB_OPCODE_LD_RAW_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_LD_STRUCTURED_FEEDBACK == D3DWDDM1_3_SB_OPCODE_LD_STRUCTURED_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_SAMPLE_L_FEEDBACK == D3DWDDM1_3_SB_OPCODE_SAMPLE_L_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_SAMPLE_C_LZ_FEEDBACK == D3DWDDM1_3_SB_OPCODE_SAMPLE_C_LZ_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_SAMPLE_CLAMP_FEEDBACK == D3DWDDM1_3_SB_OPCODE_SAMPLE_CLAMP_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_SAMPLE_B_CLAMP_FEEDBACK == D3DWDDM1_3_SB_OPCODE_SAMPLE_B_CLAMP_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_SAMPLE_D_CLAMP_FEEDBACK == D3DWDDM1_3_SB_OPCODE_SAMPLE_D_CLAMP_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_SAMPLE_C_CLAMP_FEEDBACK == D3DWDDM1_3_SB_OPCODE_SAMPLE_C_CLAMP_FEEDBACK, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_CHECK_ACCESS_FULLY_MAPPED == D3DWDDM1_3_SB_OPCODE_CHECK_ACCESS_FULLY_MAPPED, "opcode constants must match the WDK header");
static_assert(DXWDDM1_3_SM5_OPCODE_RESERVED0 == D3DWDDM1_3_SB_OPCODE_RESERVED0, "opcode constants must match the WDK header");
static_assert(ARRAY_SIZE(opcode_info) == D3D10_SB_NUM_OPCODES, "the opcode table must have one entry per opcode");
static_assert(D3DWDDM1_3_SB_OPCODE_RESERVED0 + 1 == D3D10_SB_NUM_OPCODES, "the last WDDM 1.3 opcode must be the last table entry");
/* 操作数类型 41 是 D3D11 令牌头之后的第一个值（D3D12 版令牌头才定义），
 * 前端自定义的常量要跟 WDK 头的 40 接上。 */
static_assert(D3D11_SB_OPERAND_TYPE_CYCLE_COUNTER == 40, "operand type constants must match the WDK header");
static_assert(DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF == D3D11_SB_OPERAND_TYPE_CYCLE_COUNTER + 1, "operand type constants must be consecutive");

#undef OP5R
#undef OP5
#undef _

static const char *
shader_stage_name(D3D10_SB_TOKENIZED_PROGRAM_TYPE type)
{
   switch (type) {
   case D3D10_SB_PIXEL_SHADER:    return "ps";
   case D3D10_SB_VERTEX_SHADER:   return "vs";
   case D3D10_SB_GEOMETRY_SHADER: return "gs";
   case D3D11_SB_HULL_SHADER:     return "hs";
   case D3D11_SB_DOMAIN_SHADER:   return "ds";
   case D3D11_SB_COMPUTE_SHADER:  return "cs";
   default:                       return "unknown";
   }
}

/* 只记第一个失败原因：后面的每一步都会在同一个坏着色器上再失败，覆盖了反而
 * 看不出根因。 */
static void
shader_parse_error(struct Shader_parser *parser, const char *fmt, ...)
{
   va_list ap;

   if (parser->error[0])
      return;

   va_start(ap, fmt);
   vsnprintf(parser->error, sizeof(parser->error), fmt, ap);
   va_end(ap);
}

const char *
Shader_parse_error(const struct Shader_parser *parser)
{
   return parser->error[0] ? parser->error : "";
}

/* 移植自 ref/virtio-win-mesa 的 ShaderParse.c。读一个 DWORD；
 * 越过指令末尾时返回 false，调用方按坏指令回错。 */
static bool
read_token(const unsigned **curr, const unsigned *end, unsigned *value)
{
   if (!curr || !*curr || !value || *curr >= end)
      return false;

   *value = *(*curr)++;
   return true;
}

/* 移植自 ref/virtio-win-mesa 的 ShaderParse.c，另把分量个数与
 * 4 分量选择方式存进操作数，供翻译各指令组使用。 */
static bool
parse_operand(const unsigned **curr,
              const unsigned *end,
              struct Shader_operand *operand)
{
   unsigned token;

   if (!operand || !read_token(curr, end, &token))
      return false;

   operand->type = DECODE_D3D10_SB_OPERAND_TYPE(token);
   operand->num_components = DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(token);
   operand->selection_mode =
      DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(token);
   operand->extended = DECODE_IS_D3D10_SB_OPERAND_EXTENDED(token) != 0;

   /* Index dimension. */
   switch (DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(token)) {
   case D3D10_SB_OPERAND_INDEX_0D:
      operand->index_dim = 0;
      break;
   case D3D10_SB_OPERAND_INDEX_1D:
      operand->index_dim = 1;
      break;
   case D3D10_SB_OPERAND_INDEX_2D:
      operand->index_dim = 2;
      break;
   default:
      /* SM5 没有 3D 下标；SM4 也没有合法指令用它。 */
      return false;
   }

   if (operand->index_dim >= 1) {
      operand->index[0].index_rep =
         DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, token);
      if (operand->index_dim >= 2) {
         operand->index[1].index_rep =
            DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, token);
      }
   }

   return true;
}

/* 移植自 ref/virtio-win-mesa 的 ShaderParse.c。相对下标本身必须
 * 是"取一个分量"的 4 分量操作数，且带立即数索引。 */
static bool
parse_relative_operand(const unsigned **curr,
                       const unsigned *end,
                       struct Shader_relative_operand *operand)
{
   D3D10_SB_OPERAND_INDEX_DIMENSION index_dim;
   unsigned token;

   if (!operand || !read_token(curr, end, &token))
      return false;

   if (DECODE_IS_D3D10_SB_OPERAND_EXTENDED(token) ||
       DECODE_D3D10_SB_OPERAND_NUM_COMPONENTS(token) !=
          D3D10_SB_OPERAND_4_COMPONENT ||
       DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(token) !=
          D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE)
      return false;

   operand->comp = DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(token);
   operand->type = DECODE_D3D10_SB_OPERAND_TYPE(token);
   if (operand->type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32)
      return false;

   index_dim = DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(token);
   if (index_dim != D3D10_SB_OPERAND_INDEX_1D &&
       index_dim != D3D10_SB_OPERAND_INDEX_2D)
      return false;

   if (DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(0, token) !=
       D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
      return false;
   if (index_dim == D3D10_SB_OPERAND_INDEX_2D &&
       DECODE_D3D10_SB_OPERAND_INDEX_REPRESENTATION(1, token) !=
          D3D10_SB_OPERAND_INDEX_IMMEDIATE32)
      return false;

   if (!read_token(curr, end, &operand->index[0].imm))
      return false;
   if (index_dim == D3D10_SB_OPERAND_INDEX_2D &&
       !read_token(curr, end, &operand->index[1].imm))
      return false;

   return true;
}

/* 移植自 ref/virtio-win-mesa 的 ShaderParse.c。64 位下标表示
 * 只在 SM4 的少数 64 位形式里出现，本项目的指令组不用；遇到回错。 */
static bool
parse_index(const unsigned **curr,
            const unsigned *end,
            struct Shader_index *index)
{
   if (!index)
      return false;

   switch (index->index_rep) {
   case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
      return read_token(curr, end, &index->imm);
   case D3D10_SB_OPERAND_INDEX_RELATIVE:
      index->imm = 0;
      return parse_relative_operand(curr, end, &index->rel);
   case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE:
      return read_token(curr, end, &index->imm) &&
             parse_relative_operand(curr, end, &index->rel);
   default:
      /* IMMEDIATE64 与 IMMEDIATE64_PLUS_RELATIVE 没有处理。 */
      return false;
   }
}

/* 移植自 ref/virtio-win-mesa 的 ShaderParse.c。 */
static bool
parse_operand_index(const unsigned **curr,
                    const unsigned *end,
                    struct Shader_operand *operand)
{
   if (!operand || operand->index_dim > 2)
      return false;

   if (operand->index_dim >= 1 &&
       !parse_index(curr, end, &operand->index[0]))
      return false;
   if (operand->index_dim >= 2 &&
       !parse_index(curr, end, &operand->index[1]))
      return false;

   return true;
}

/* 0 分量操作数只出现在这几类寄存器上（资源、采样器、可读写
 * 资源、组内共享内存、函数体与函数表、接口、this、标签、光栅器）。别的类型
 * 带 0 分量是坏输入，回错。 */
static bool
operand_type_is_zero_component(D3D10_SB_OPERAND_TYPE type)
{
   switch (type) {
   case D3D10_SB_OPERAND_TYPE_SAMPLER:
   case D3D10_SB_OPERAND_TYPE_RESOURCE:
   case D3D10_SB_OPERAND_TYPE_LABEL:
   case D3D10_SB_OPERAND_TYPE_RASTERIZER:
   case D3D11_SB_OPERAND_TYPE_FUNCTION_BODY:
   case D3D11_SB_OPERAND_TYPE_FUNCTION_TABLE:
   case D3D11_SB_OPERAND_TYPE_INTERFACE:
   case D3D11_SB_OPERAND_TYPE_THIS_POINTER:
   case D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW:
   case D3D11_SB_OPERAND_TYPE_THREAD_GROUP_SHARED_MEMORY:
      return true;
   /* 流号不是寄存器，也没有分量（um/d3d11TokenizedProgramFormat.hpp）。一维
    * 立即数下标里放的是流号，出现在 dcl_stream 与三条发射、切断指令上。 */
   case D3D11_SB_OPERAND_TYPE_STREAM:
      return true;
   default:
      return false;
   }
}

/* 操作数类型与下标表示的校验。操作数类型到 41（模板参考值
 * 输出）为止，42 及以上本前端不支持（42 是 D3D12 头的 `INNER_COVERAGE`，
 * 未接）；下标表示只实现了立即数、相对、立即数加相对三种，64 位的两种回错
 * 并写编号。 */
static bool
check_operand(struct Shader_parser *parser,
              const struct dx10_opcode_info *info,
              const struct Shader_operand *operand)
{
   if ((unsigned)operand->type > DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF) {
      shader_parse_error(parser,
                         "opcode %s (%u) in %s_%u_%u: unknown operand type %u",
                         info->name, (unsigned)info->type,
                         shader_stage_name(parser->header.type),
                         parser->header.major_version,
                         parser->header.minor_version,
                         (unsigned)operand->type);
      return false;
   }

   for (unsigned d = 0; d < operand->index_dim; d++) {
      switch (operand->index[d].index_rep) {
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
      case D3D10_SB_OPERAND_INDEX_RELATIVE:
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE:
         break;
      default:
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: operand index representation %u is not supported",
                            info->name, (unsigned)info->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            (unsigned)operand->index[d].index_rep);
         return false;
      }
   }

   return true;
}

/* 资源维度：0 是未定义，13 以上保留。只对 SM5 的声明校验；SM4 的
 * dcl_resource 保持原样，避免动到路径。 */
static bool
check_resource_dimension(struct Shader_parser *parser,
                         const char *name, unsigned type, unsigned dimension)
{
   if (dimension >= D3D10_SB_RESOURCE_DIMENSION_BUFFER &&
       dimension <= D3D11_SB_RESOURCE_DIMENSION_STRUCTURED_BUFFER)
      return true;

   shader_parse_error(parser,
                      "opcode %s (%u) in %s_%u_%u: %s resource dimension %u",
                      name, type, shader_stage_name(parser->header.type),
                      parser->header.major_version,
                      parser->header.minor_version,
                      dimension == D3D10_SB_RESOURCE_DIMENSION_UNKNOWN ?
                      "undefined" : "reserved",
                      dimension);
   return false;
}

/* 资源返回类型：1-7 与 9 是定义过的值；0 未定义，8 是 CONTINUED（多 DWORD
 * 的延续形式，本项目没实现），10 以上保留。 */
static bool
check_resource_return_types(struct Shader_parser *parser,
                            const char *name, unsigned type,
                            const unsigned values[4])
{
   for (unsigned i = 0; i < 4; i++) {
      unsigned value = values[i];

      if (value >= D3D10_SB_RETURN_TYPE_UNORM &&
          value <= D3D11_SB_RETURN_TYPE_DOUBLE)
         continue;
      if (value == D3D11_SB_RETURN_TYPE_UNUSED)
         continue;
      if (value == D3D11_SB_RETURN_TYPE_CONTINUED) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: resource return type CONTINUED (8) is not supported",
                            name, type, shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version);
         return false;
      }
      shader_parse_error(parser,
                         "opcode %s (%u) in %s_%u_%u: reserved resource return type %u in component %u",
                         name, type, shader_stage_name(parser->header.type),
                         parser->header.major_version,
                         parser->header.minor_version, value, i);
      return false;
   }
   return true;
}

static void
parse_resource_return_type_token(const unsigned token,
                                 D3D10_SB_RESOURCE_RETURN_TYPE types[4])
{
   types[0] = DECODE_D3D10_SB_RESOURCE_RETURN_TYPE(token, 0);
   types[1] = DECODE_D3D10_SB_RESOURCE_RETURN_TYPE(token, 1);
   types[2] = DECODE_D3D10_SB_RESOURCE_RETURN_TYPE(token, 2);
   types[3] = DECODE_D3D10_SB_RESOURCE_RETURN_TYPE(token, 3);
}

/* 扩展操作码记号可以连成一串（WDK 最多 3 个）。每个记号的
 * [31] 表示后面还有一个；RESOURCE_DIM 带维度与结构步长，RESOURCE_RETURN_TYPE
 * 带四个分量的返回类型，SAMPLE_CONTROLS 带立即数纹理偏移。移植自
 * ref/virtio-win-mesa 的 ShaderParse.c，按记号类型逐个解码。 */
static bool
parse_extended_opcode_tokens(struct Shader_parser *parser,
                             const unsigned **curr,
                             const unsigned *end,
                             struct Shader_opcode *opcode,
                             const char *name)
{
   bool more = true;

   while (more) {
      unsigned token;
      unsigned values[4];

      if (opcode->num_extended_opcodes >=
          D3D11_SB_MAX_SIMULTANEOUS_EXTENDED_OPCODES) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: more than %u extended opcode tokens",
                            name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            (unsigned)D3D11_SB_MAX_SIMULTANEOUS_EXTENDED_OPCODES);
         return false;
      }

      if (!read_token(curr, end, &token))
         return false;

      opcode->num_extended_opcodes++;
      more = ((token & D3D10_SB_OPERAND_DOUBLE_EXTENDED_MASK) >>
              D3D10_SB_OPERAND_DOUBLE_EXTENDED_SHIFT) != 0;

      switch (DECODE_D3D10_SB_EXTENDED_OPCODE_TYPE(token)) {
      case D3D10_SB_EXTENDED_OPCODE_EMPTY:
         break;
      case D3D10_SB_EXTENDED_OPCODE_SAMPLE_CONTROLS:
         opcode->imm_texel_offset.u =
            DECODE_IMMEDIATE_D3D10_SB_ADDRESS_OFFSET(
               D3D10_SB_IMMEDIATE_ADDRESS_OFFSET_U, token);
         opcode->imm_texel_offset.v =
            DECODE_IMMEDIATE_D3D10_SB_ADDRESS_OFFSET(
               D3D10_SB_IMMEDIATE_ADDRESS_OFFSET_V, token);
         opcode->imm_texel_offset.w =
            DECODE_IMMEDIATE_D3D10_SB_ADDRESS_OFFSET(
               D3D10_SB_IMMEDIATE_ADDRESS_OFFSET_W, token);
         break;
      case D3D11_SB_EXTENDED_OPCODE_RESOURCE_DIM:
         opcode->has_ext_resource_dim = true;
         opcode->ext_resource_dim =
            DECODE_D3D11_SB_EXTENDED_RESOURCE_DIMENSION(token);
         opcode->ext_structured_stride =
            DECODE_D3D11_SB_EXTENDED_RESOURCE_DIMENSION_STRUCTURE_STRIDE(token);
         break;
      case D3D11_SB_EXTENDED_OPCODE_RESOURCE_RETURN_TYPE:
         opcode->has_ext_return_type = true;
         for (unsigned i = 0; i < 4; i++) {
            values[i] = DECODE_D3D11_SB_EXTENDED_RESOURCE_RETURN_TYPE(token, i);
            opcode->dcl_resource_ret_type[i] =
               (D3D10_SB_RESOURCE_RETURN_TYPE)values[i];
         }
         if (!check_resource_return_types(parser, name,
                                          (unsigned)opcode->type, values))
            return false;
         break;
      default:
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: unknown extended opcode token type %u",
                            name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            (unsigned)DECODE_D3D10_SB_EXTENDED_OPCODE_TYPE(token));
         return false;
      }
   }

   return true;
}

/* 指令长度可以放在操作码记号之后一个 DWORD 里的四条指令（接口与动态链接）。 */
static bool
opcode_has_long_length_form(D3D10_SB_OPCODE_TYPE type)
{
   return type == DX11_SM5_OPCODE_DCL_FUNCTION_BODY ||
          type == DX11_SM5_OPCODE_DCL_FUNCTION_TABLE ||
          type == DX11_SM5_OPCODE_DCL_INTERFACE ||
          type == DX11_SM5_OPCODE_INTERFACE_CALL;
}

/* 读 n 个裸 DWORD 进新分配的数组。n 为 0 时 *out 为 NULL。 */
static bool
read_token_array(const unsigned **curr, const unsigned *end, unsigned n,
                 unsigned **out)
{
   *out = NULL;
   if (n > (unsigned)(end - *curr))
      return false;
   if (n == 0)
      return true;
   *out = MALLOC(n * sizeof(unsigned));
   if (!*out)
      return false;
   memcpy(*out, *curr, n * sizeof(unsigned));
   *curr += n;
   return true;
}

bool
Shader_parse_opcode(struct Shader_parser *parser,
                         struct Shader_opcode *opcode)
{
   const unsigned *curr = parser->curr;
   const unsigned *end = parser->code + parser->header.size;
   const unsigned *insn_end;
   const struct dx10_opcode_info *info;
   unsigned length;
   unsigned i;
   bool opcode_is_extended;
   bool length_dword;

   if (curr >= end) {
      return false;
   }

   memset(opcode, 0, sizeof *opcode);

   /* Opcode type. */
   opcode->type = DECODE_D3D10_SB_OPCODE_TYPE(*curr);

   if (opcode->type == D3D10_SB_OPCODE_CUSTOMDATA) {
      unsigned total;
      unsigned count;

      opcode->customdata._class = DECODE_D3D10_SB_CUSTOMDATA_CLASS(*curr);

      /* 各类 customdata 的第二个 DWORD 都是含头两个 DWORD 在内的总长，最小为 2
       * [SDK: um/d3d11TokenizedProgramFormat.hpp]。长度读不出或越过程序
       * 末尾时回错，游标放到末尾。 */
      if (end - curr < 2 || curr[1] < 2 || curr[1] > (unsigned)(end - curr)) {
         shader_parse_error(parser,
                            "customdata class %u in %s_%u_%u has an invalid length %u "
                            "(%u dwords left in the program)",
                            (unsigned)opcode->customdata._class,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version, parser->header.minor_version,
                            end - curr < 2 ? 0u : curr[1],
                            (unsigned)(end - curr));
         opcode->unsupported = true;
         parser->curr = end;
         return true;
      }
      total = curr[1];

      /* 注释、调试信息、不透明数据、着色器消息与 9 级的裁剪平面映射不影响
       * 翻译，按长度跳过；dxbc-spirv 对这些类同样只跳过
       * [参考: ext-src/dxbc-spirv/dxbc/dxbc_converter.cpp:661-665]。 */
      if (opcode->customdata._class != D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER) {
         parser->curr = curr + total;
         return true;
      }

      curr += 2;
      count = total - 2;

      opcode->customdata.u.constbuf.count = count;
      opcode->customdata.u.constbuf.data =
         count ? MALLOC(count * sizeof(unsigned)) : NULL;
      if (count && !opcode->customdata.u.constbuf.data) {
         shader_parse_error(parser,
                            "out of memory for an immediate constant buffer of %u dwords",
                            count);
         opcode->unsupported = true;
         parser->curr = curr + count;
         return true;
      }

      memcpy(opcode->customdata.u.constbuf.data,
             curr,
             count * sizeof(unsigned));
      curr += count;

      parser->curr = curr;
      return true;
   }

   opcode->dcl_siv_name = D3D10_SB_NAME_UNDEFINED;

   /* Opcode length in DWORDs. 先算长度：不认识的操作码按长度跳过。
    * 接口的四条指令在 [31] 置位时，下一个 DWORD 是实际的指令长度（7 位的长度
    * 字段放不下时用），不是扩展操作码记号
    * [SDK: um/d3d11TokenizedProgramFormat.hpp]。 */
   length_dword = opcode_has_long_length_form(opcode->type) &&
                  DECODE_IS_D3D10_SB_OPCODE_EXTENDED(*curr);
   if (length_dword)
      length = end - curr >= 2 ? curr[1] : 0;
   else
      length = DECODE_D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH(*curr);
   if (length < (length_dword ? 2u : 1u) || length > (unsigned)(end - curr)) {
      shader_parse_error(parser,
                         "opcode %u in %s_%u_%u has an invalid instruction length %u",
                         (unsigned)opcode->type,
                         shader_stage_name(parser->header.type),
                         parser->header.major_version, parser->header.minor_version,
                         length);
      opcode->unsupported = true;
      parser->curr = end;
      return true;
   }
   insn_end = parser->curr + length;

   /* Lookup extra information based on opcode type. 表外（编号超出表尾、表项没有
    * 名字或下标与类型不一致）与标了回错原因的操作码都回错并写名字与编号；
    * 游标按长度前进，翻译器随后按 unsupported 丢掉整条着色器。 */
   if (opcode->type >= D3D10_SB_NUM_OPCODES) {
      shader_parse_error(parser,
                         "unknown opcode %u in %s_%u_%u (table has %u entries)",
                         (unsigned)opcode->type,
                         shader_stage_name(parser->header.type),
                         parser->header.major_version, parser->header.minor_version,
                         (unsigned)D3D10_SB_NUM_OPCODES);
      opcode->unsupported = true;
      goto skip;
   }

   info = &opcode_info[opcode->type];
   if (!info->name || info->type != opcode->type) {
      shader_parse_error(parser,
                         "opcode %u in %s_%u_%u is missing from the table",
                         (unsigned)opcode->type,
                         shader_stage_name(parser->header.type),
                         parser->header.major_version, parser->header.minor_version);
      opcode->unsupported = true;
      goto skip;
   }

   if (info->num_dst > SHADER_MAX_DST_OPERANDS ||
       info->num_src > SHADER_MAX_SRC_OPERANDS) {
      shader_parse_error(parser,
                         "opcode %s (%u) in %s_%u_%u has too many operands",
                         info->name, (unsigned)opcode->type,
                         shader_stage_name(parser->header.type),
                         parser->header.major_version, parser->header.minor_version);
      opcode->unsupported = true;
      goto skip;
   }

   if (info->reject) {
      shader_parse_error(parser,
                         "unsupported opcode %s (%u) in %s_%u_%u: %s",
                         info->name, (unsigned)opcode->type,
                         shader_stage_name(parser->header.type),
                         parser->header.major_version, parser->header.minor_version,
                         info->reject);
      opcode->unsupported = true;
      goto skip;
   }

   if (info->flags & OP_NOT_DONE) {
      /* SM4 的 reserved0 只写原因、按长度跳过，不让
       * opcode.unsupported 提前拦住翻译器：它自己会按表回
       * unsupported D3D10 opcode。 */
      LOG_UNSUPPORTED(true);
      shader_parse_error(parser,
                         "reserved opcode %s (%u) in %s_%u_%u",
                         info->name, (unsigned)opcode->type,
                         shader_stage_name(parser->header.type),
                         parser->header.major_version, parser->header.minor_version);
      opcode->num_dst = 0;
      opcode->num_src = 0;
      goto skip;
   }

   /* Opcode specific fields in token0. */
   switch (opcode->type) {
   case D3D10_SB_OPCODE_DCL_RESOURCE:
      opcode->specific.dcl_resource_dimension =
         DECODE_D3D10_SB_RESOURCE_DIMENSION(*curr);
      /* SM4 的 dcl_resource 行为不变；SM5 起校验维度。 */
      if (parser->header.major_version >= 5 &&
          !check_resource_dimension(parser, info->name, (unsigned)opcode->type,
                                    (unsigned)opcode->specific.dcl_resource_dimension))
         goto malformed;
      break;
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED:
      opcode->specific.dcl_resource_dimension =
         DECODE_D3D10_SB_RESOURCE_DIMENSION(*curr);
      if (!check_resource_dimension(parser, info->name, (unsigned)opcode->type,
                                    (unsigned)opcode->specific.dcl_resource_dimension))
         goto malformed;
      /* fall through */
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW:
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED:
      opcode->dcl_uav_glc =
         DECODE_D3D11_SB_ACCESS_COHERENCY_FLAGS(*curr) ? 1 : 0;
      if (opcode->type == DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED)
         opcode->dcl_uav_counter =
            DECODE_D3D11_SB_UAV_FLAGS(*curr) ? 1 : 0;
      {
         /* [16] 是 glc；[23] 是计数标志，只有结构化 UAV 允许。[17:22] 与
          * typed 的 [23] 保留，置位就是坏输入。 */
         unsigned reserved = *curr & 0x00fe0000u;

         if (opcode->type == DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED)
            reserved &= ~D3D11_SB_UAV_HAS_ORDER_PRESERVING_COUNTER;

         if (reserved) {
            shader_parse_error(parser,
                               "opcode %s (%u) in %s_%u_%u: reserved declaration flags 0x%08x",
                               info->name, (unsigned)opcode->type,
                               shader_stage_name(parser->header.type),
                               parser->header.major_version,
                               parser->header.minor_version, reserved);
            goto malformed;
         }
      }
      break;
   case DX10_SM5_OPCODE_DCL_THREAD_GROUP:
   case DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW:
   case DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED:
   case DX10_SM5_OPCODE_DCL_RESOURCE_RAW:
   case DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED:
      /* 这些声明的 [23:11] 全部保留，必须为 0。 */
      if (*curr & 0x00fff800u) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: reserved declaration flags 0x%08x",
                            info->name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            *curr & 0x00fff800u);
         goto malformed;
      }
      break;
   case D3D10_SB_OPCODE_DCL_SAMPLER:
      opcode->specific.dcl_sampler_mode = DECODE_D3D10_SB_SAMPLER_MODE(*curr);
      break;
   case D3D10_SB_OPCODE_DCL_GS_OUTPUT_PRIMITIVE_TOPOLOGY:
      opcode->specific.dcl_gs_output_primitive_topology = DECODE_D3D10_SB_GS_OUTPUT_PRIMITIVE_TOPOLOGY(*curr);
      break;
   case D3D10_SB_OPCODE_DCL_GS_INPUT_PRIMITIVE:
      opcode->specific.dcl_gs_input_primitive = DECODE_D3D10_SB_GS_INPUT_PRIMITIVE(*curr);
      break;
   case D3D10_SB_OPCODE_DCL_INPUT_PS:
   case D3D10_SB_OPCODE_DCL_INPUT_PS_SIV:
      opcode->specific.dcl_in_ps_interp = DECODE_D3D10_SB_INPUT_INTERPOLATION_MODE(*curr);
      break;
   /* 外壳着色器的声明位域，掩码见 um/d3d11TokenizedProgramFormat.hpp。
    * 控制点数两个方向用同一段位；域、划分方式与输出拓扑都是三位一组。 */
   case DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT:
      opcode->specific.dcl_input_control_point_count =
         DECODE_D3D11_SB_INPUT_CONTROL_POINT_COUNT(*curr);
      break;
   case DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT:
      opcode->specific.dcl_output_control_point_count =
         DECODE_D3D11_SB_OUTPUT_CONTROL_POINT_COUNT(*curr);
      break;
   case DX11_SM5_OPCODE_DCL_TESS_DOMAIN:
      opcode->specific.dcl_tess_domain = DECODE_D3D11_SB_TESS_DOMAIN(*curr);
      break;
   case DX11_SM5_OPCODE_DCL_TESS_PARTITIONING:
      opcode->specific.dcl_tess_partitioning =
         DECODE_D3D11_SB_TESS_PARTITIONING(*curr);
      break;
   case DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE:
      opcode->specific.dcl_tess_output_primitive =
         DECODE_D3D11_SB_TESS_OUTPUT_PRIMITIVE(*curr);
      break;
   case D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS:
      /* 位定义见 um/d3d11TokenizedProgramFormat.hpp。 */
      opcode->specific.global_flags.refactoring_allowed =
         (DECODE_D3D10_SB_GLOBAL_FLAGS(*curr) &
          D3D10_SB_GLOBAL_FLAG_REFACTORING_ALLOWED) ? 1 : 0;
      opcode->specific.global_flags.enable_double_precision_float_ops =
         (DECODE_D3D10_SB_GLOBAL_FLAGS(*curr) &
          D3D11_SB_GLOBAL_FLAG_ENABLE_DOUBLE_PRECISION_FLOAT_OPS) ? 1 : 0;
      opcode->specific.global_flags.force_early_depth_stencil =
         (DECODE_D3D10_SB_GLOBAL_FLAGS(*curr) &
          D3D11_SB_GLOBAL_FLAG_FORCE_EARLY_DEPTH_STENCIL) ? 1 : 0;
      opcode->specific.global_flags.enable_raw_and_structured_buffers =
         (DECODE_D3D10_SB_GLOBAL_FLAGS(*curr) &
          D3D11_SB_GLOBAL_FLAG_ENABLE_RAW_AND_STRUCTURED_BUFFERS) ? 1 : 0;
      opcode->specific.global_flags.skip_optimization =
         (DECODE_D3D10_SB_GLOBAL_FLAGS(*curr) &
          D3D11_1_SB_GLOBAL_FLAG_SKIP_OPTIMIZATION) ? 1 : 0;
      opcode->specific.global_flags.enable_minimum_precision =
         (DECODE_D3D10_SB_GLOBAL_FLAGS(*curr) &
          D3D11_1_SB_GLOBAL_FLAG_ENABLE_MINIMUM_PRECISION) ? 1 : 0;
      opcode->specific.global_flags.enable_double_extensions =
         (DECODE_D3D10_SB_GLOBAL_FLAGS(*curr) &
          D3D11_1_SB_GLOBAL_FLAG_ENABLE_DOUBLE_EXTENSIONS) ? 1 : 0;
      opcode->specific.global_flags.enable_shader_extensions =
         (DECODE_D3D10_SB_GLOBAL_FLAGS(*curr) &
          D3D11_1_SB_GLOBAL_FLAG_ENABLE_SHADER_EXTENSIONS) ? 1 : 0;
      /* [23:19] 保留；SM4 的着色器不校验，保持路径的结果。 */
      if (parser->header.major_version >= 5 && (*curr & 0x00f80000u)) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: reserved global flags 0x%08x",
                            info->name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            *curr & 0x00f80000u);
         goto malformed;
      }
      break;
   case DX10_SM5_OPCODE_SYNC:
      opcode->specific.sync_flags = DECODE_D3D11_SB_SYNC_FLAGS(*curr);
      if (*curr & 0x00f80000u) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: reserved sync flags 0x%08x",
                            info->name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            *curr & 0x00f80000u);
         goto malformed;
      }
      break;
   case D3D10_SB_OPCODE_DCL_CONSTANT_BUFFER:
      opcode->specific.dcl_cb_access_pattern =
         DECODE_D3D10_SB_CONSTANT_BUFFER_ACCESS_PATTERN(*curr);
      break;
   default:
      /* Parse opcode-specific control bits */
      if (info->flags & OP_DCL) {
         /* no-op */
      } else if (info->flags & OP_SATURATE) {
         opcode->saturate =
            !!DECODE_IS_D3D10_SB_INSTRUCTION_SATURATE_ENABLED(*curr);
      } else if (info->flags & OP_TEST_BOOLEAN) {
         opcode->specific.test_boolean =
            DECODE_D3D10_SB_INSTRUCTION_TEST_BOOLEAN(*curr);
      } else if (info->flags & OP_RESINFO_RET_TYPE) {
         opcode->specific.resinfo_ret_type =
            DECODE_D3D10_SB_RESINFO_INSTRUCTION_RETURN_TYPE(*curr);
      } else if (info->flags & OP_INSTR_RET_TYPE) {
         opcode->specific.instr_ret_type =
            DECODE_D3D10_SB_INSTRUCTION_RETURN_TYPE(*curr);
      } else {
         /* Warn if there are bits set in the opcode-specific controls (bits 23:11 inclusive)*/
         if (*curr & ((1 << 24) - (1 << 11))) {
            debug_printf("warning: unexpected opcode-specific control in opcode %s\n",
                         info->name);
         }
      }
      break;
   }

   opcode_is_extended = !length_dword && DECODE_IS_D3D10_SB_OPCODE_EXTENDED(*curr);

   curr++;
   if (length_dword)
      curr++;

   if (opcode_is_extended) {
      if (!parse_extended_opcode_tokens(parser, &curr, insn_end, opcode,
                                        info->name))
         goto malformed;
   }

   opcode->num_dst = info->num_dst;
   opcode->num_src = info->num_src;

   /* Destination operands. */
   for (i = 0; i < info->num_dst; i++) {
      struct Shader_operand *base = &opcode->dst[i].base;
      unsigned token;

      if (curr >= insn_end)
         goto malformed;

      token = *curr;
      if (!parse_operand(&curr, insn_end, base) ||
          !check_operand(parser, info, base))
         goto malformed;

      if (base->num_components == D3D10_SB_OPERAND_4_COMPONENT) {
         if (base->selection_mode != D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE)
            goto malformed;

         opcode->dst[i].mask = DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(token);
      } else if (base->num_components == D3D10_SB_OPERAND_0_COMPONENT ||
                 base->num_components == D3D10_SB_OPERAND_1_COMPONENT) {
         opcode->dst[i].mask = D3D10_SB_OPERAND_4_COMPONENT_MASK_X;
      } else {
         goto malformed;
      }

      if (base->extended) {
         unsigned token1;

         if (!read_token(&curr, insn_end, &token1) ||
             ((token1 & D3D10_SB_OPERAND_DOUBLE_EXTENDED_MASK) >>
              D3D10_SB_OPERAND_DOUBLE_EXTENDED_SHIFT))
            goto malformed;

         switch (DECODE_D3D10_SB_EXTENDED_OPERAND_TYPE(token1)) {
         case D3D10_SB_EXTENDED_OPERAND_EMPTY:
            break;
         case D3D10_SB_EXTENDED_OPERAND_MODIFIER:
            base->min_precision =
               DECODE_D3D11_SB_OPERAND_MIN_PRECISION(token1);
            /* 目的操作数上的 NEG/ABS 不合规，记一次日志。 */
            LOG_UNSUPPORTED(
               DECODE_D3D10_SB_OPERAND_MODIFIER(token1) !=
               D3D10_SB_OPERAND_MODIFIER_NONE);
            break;
         default:
            goto malformed;
         }
      }

      if (!parse_operand_index(&curr, insn_end, base))
         goto malformed;
   }

   /* fcall 的操作码记号后面先是“函数表内的下标”（裸 DWORD），
    * 然后才是接口操作数（um/d3d11TokenizedProgramFormat.hpp）。接口操作数按普通操作数读，
    * 它的两个下标维是接口号与数组下标。 */
   if (opcode->type == DX11_SM5_OPCODE_INTERFACE_CALL) {
      if (!read_token(&curr, insn_end, &opcode->function_call_index))
         goto malformed;
   }

   /* Source operands. */
   for (i = 0; i < info->num_src; i++) {
      struct Shader_operand *base = &opcode->src[i].base;
      unsigned token;

      if (curr >= insn_end)
         goto malformed;

      token = *curr;
      if (!parse_operand(&curr, insn_end, base) ||
          !check_operand(parser, info, base))
         goto malformed;

      if (base->num_components == D3D10_SB_OPERAND_4_COMPONENT) {
         if (base->selection_mode == D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) {
            opcode->src[i].swizzle[0] = DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(token, 0);
            opcode->src[i].swizzle[1] = DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(token, 1);
            opcode->src[i].swizzle[2] = DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(token, 2);
            opcode->src[i].swizzle[3] = DECODE_D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_SOURCE(token, 3);
         } else if (base->selection_mode == D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE) {
            opcode->src[i].swizzle[0] =
               opcode->src[i].swizzle[1] =
               opcode->src[i].swizzle[2] =
               opcode->src[i].swizzle[3] =
               DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECT_1(token);
         } else if (base->selection_mode == D3D10_SB_OPERAND_4_COMPONENT_MASK_MODE &&
                    DECODE_D3D10_SB_OPERAND_4_COMPONENT_MASK(token) == 0 &&
                    base->type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32) {
            /* This case apparently happens only for 4-component 32-bit
             * immediate operands.
             */
            opcode->src[i].swizzle[0] = D3D10_SB_4_COMPONENT_X;
            opcode->src[i].swizzle[1] = D3D10_SB_4_COMPONENT_Y;
            opcode->src[i].swizzle[2] = D3D10_SB_4_COMPONENT_Z;
            opcode->src[i].swizzle[3] = D3D10_SB_4_COMPONENT_W;
         } else {
            goto malformed;
         }
      } else if (base->num_components == D3D10_SB_OPERAND_1_COMPONENT) {
         opcode->src[i].swizzle[0] =
            opcode->src[i].swizzle[1] =
            opcode->src[i].swizzle[2] =
            opcode->src[i].swizzle[3] = D3D10_SB_4_COMPONENT_X;
      } else if (base->num_components == D3D10_SB_OPERAND_0_COMPONENT &&
                 operand_type_is_zero_component(base->type)) {
         opcode->src[i].swizzle[0] = D3D10_SB_4_COMPONENT_X;
         opcode->src[i].swizzle[1] = D3D10_SB_4_COMPONENT_Y;
         opcode->src[i].swizzle[2] = D3D10_SB_4_COMPONENT_Z;
         opcode->src[i].swizzle[3] = D3D10_SB_4_COMPONENT_W;
      } else {
         goto malformed;
      }

      opcode->src[i].modifier = D3D10_SB_OPERAND_MODIFIER_NONE;
      if (base->extended) {
         unsigned token1;

         if (!read_token(&curr, insn_end, &token1) ||
             ((token1 & D3D10_SB_OPERAND_DOUBLE_EXTENDED_MASK) >>
              D3D10_SB_OPERAND_DOUBLE_EXTENDED_SHIFT))
            goto malformed;

         switch (DECODE_D3D10_SB_EXTENDED_OPERAND_TYPE(token1)) {
         case D3D10_SB_EXTENDED_OPERAND_EMPTY:
            break;
         case D3D10_SB_EXTENDED_OPERAND_MODIFIER:
            opcode->src[i].modifier =
               DECODE_D3D10_SB_OPERAND_MODIFIER(token1);
            base->min_precision =
               DECODE_D3D11_SB_OPERAND_MIN_PRECISION(token1);
            break;
         default:
            goto malformed;
         }
      }

      if (!parse_operand_index(&curr, insn_end, base))
         goto malformed;

      if (base->type == D3D10_SB_OPERAND_TYPE_IMMEDIATE32) {
         switch (base->num_components) {
         case D3D10_SB_OPERAND_1_COMPONENT:
            if (!read_token(&curr, insn_end,
                            &opcode->src[i].imm[0].u32))
               goto malformed;
            opcode->src[i].imm[1].u32 =
               opcode->src[i].imm[2].u32 =
               opcode->src[i].imm[3].u32 = opcode->src[i].imm[0].u32;
            break;

         case D3D10_SB_OPERAND_4_COMPONENT:
            if (!read_token(&curr, insn_end, &opcode->src[i].imm[0].u32) ||
                !read_token(&curr, insn_end, &opcode->src[i].imm[1].u32) ||
                !read_token(&curr, insn_end, &opcode->src[i].imm[2].u32) ||
                !read_token(&curr, insn_end, &opcode->src[i].imm[3].u32))
               goto malformed;
            break;

         default:
            /* XXX: Support other component sizes.
             */
            goto malformed;
         }
      }
   }

   /* Opcode specific trailing payload. 移植自 ref/virtio-win-mesa 的
    * ShaderParse.c。 */
   switch (opcode->type) {
   case D3D10_SB_OPCODE_DCL_RESOURCE:
   case DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED: {
      unsigned types;

      if (!read_token(&curr, insn_end, &types))
         goto malformed;

      parse_resource_return_type_token(types, opcode->dcl_resource_ret_type);

      /* SM5 的资源与可读写资源声明校验返回类型；SM4 保持原样。 */
      if (opcode->type != D3D10_SB_OPCODE_DCL_RESOURCE ||
          parser->header.major_version >= 5) {
         unsigned values[4] = {
            opcode->dcl_resource_ret_type[0],
            opcode->dcl_resource_ret_type[1],
            opcode->dcl_resource_ret_type[2],
            opcode->dcl_resource_ret_type[3],
         };

         if (!check_resource_return_types(parser, info->name,
                                          (unsigned)opcode->type, values))
            goto malformed;
      }
      break;
   }
   case D3D10_SB_OPCODE_DCL_MAX_OUTPUT_VERTEX_COUNT:
      if (!read_token(&curr, insn_end,
                      &opcode->specific.dcl_max_output_vertex_count))
         goto malformed;
      break;
   /* 几何着色器的实例数在操作码记号后面（um/d3d11TokenizedProgramFormat.hpp）。范围在翻译层核，这里只读。移植自 ref/virtio-win-mesa 的 ShaderParse.c。 */
   case DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT:
      if (!read_token(&curr, insn_end,
                      &opcode->specific.dcl_gs_instance_count))
         goto malformed;
      break;
   case D3D10_SB_OPCODE_DCL_INPUT_SGV:
   case D3D10_SB_OPCODE_DCL_INPUT_SIV:
   case D3D10_SB_OPCODE_DCL_INPUT_PS_SGV:
   case D3D10_SB_OPCODE_DCL_INPUT_PS_SIV:
   case D3D10_SB_OPCODE_DCL_OUTPUT_SIV:
   case D3D10_SB_OPCODE_DCL_OUTPUT_SGV: {
      unsigned name;

      if (!read_token(&curr, insn_end, &name))
         goto malformed;
      opcode->dcl_siv_name = DECODE_D3D10_SB_NAME(name);
      break;
   }
   case D3D10_SB_OPCODE_DCL_TEMPS:
      if (!read_token(&curr, insn_end, &opcode->specific.dcl_num_temps))
         goto malformed;
      break;
   case DX10_SM5_OPCODE_DCL_UAV_STRUCTURED:
   case DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED:
      if (!read_token(&curr, insn_end,
                      &opcode->dcl_structured_stride))
         goto malformed;
      break;
   case DX10_SM5_OPCODE_DCL_TGSM_RAW:
      if (!read_token(&curr, insn_end,
                      &opcode->specific.dcl_tgsm.byte_count))
         goto malformed;
      break;
   case DX10_SM5_OPCODE_DCL_TGSM_STRUCTURED:
      if (!read_token(&curr, insn_end,
                      &opcode->specific.dcl_tgsm.structured_stride) ||
          !read_token(&curr, insn_end,
                      &opcode->specific.dcl_tgsm.structured_count))
         goto malformed;
      if (opcode->specific.dcl_tgsm.structured_stride &&
          opcode->specific.dcl_tgsm.structured_count >
             ~0u / opcode->specific.dcl_tgsm.structured_stride) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: structured shared memory size overflows",
                            info->name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version);
         goto malformed;
      }
      opcode->specific.dcl_tgsm.byte_count =
         opcode->specific.dcl_tgsm.structured_stride *
         opcode->specific.dcl_tgsm.structured_count;
      break;
   case DX10_SM5_OPCODE_DCL_THREAD_GROUP:
      if (!read_token(&curr, insn_end,
                      &opcode->specific.dcl_thread_group.x) ||
          !read_token(&curr, insn_end,
                      &opcode->specific.dcl_thread_group.y) ||
          !read_token(&curr, insn_end,
                      &opcode->specific.dcl_thread_group.z))
         goto malformed;
      break;
   /* 外壳着色器的两个声明在操作码记号后面各跟一个
    * DWORD（um/d3d11TokenizedProgramFormat.hpp）。最大细分因子按浮点位形原样存，翻译时
    * 直接进 TGSI 属性；两个阶段的实例数在翻译时核范围。 */
   case DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR:
      if (!read_token(&curr, insn_end,
                      &opcode->specific.dcl_hs_max_tessfactor_bits))
         goto malformed;
      break;
   case DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT:
   case DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT:
      if (!read_token(&curr, insn_end,
                      &opcode->specific.dcl_hs_phase_instance_count))
         goto malformed;
      break;
   case D3D10_SB_OPCODE_DCL_INDEXABLE_TEMP:
      if (!read_token(&curr, insn_end,
                      &opcode->specific.dcl_indexable_temp.index) ||
          !read_token(&curr, insn_end,
                      &opcode->specific.dcl_indexable_temp.count) ||
          !read_token(&curr, insn_end,
                      &opcode->specific.dcl_indexable_temp.components))
         goto malformed;
      break;
   case D3D10_SB_OPCODE_DCL_INDEX_RANGE:
      if (!read_token(&curr, insn_end,
                      &opcode->specific.index_range_count))
         goto malformed;
      break;
   /* 接口的三条声明。记号后面是裸 DWORD，不是操作数
    * [SDK: um/d3d11TokenizedProgramFormat.hpp]：
    *   dcl_function_body  函数体号
    *   dcl_function_table 函数表号、函数体个数、逐个函数体号
    *   dcl_interface      接口号、期望的函数表长度、TableLength 与 ArrayLength
    *                      合在一个 DWORD、逐个函数表号
    * 函数表号与函数体号的个数优先按指令长度读（dcl_interface 在 fxc 把接口
    * 静态化之后 TableLength 为 0 却仍列出一个表），同时核字段里的个数，不
    * 一致时回错。两张列表按个数分配，个数只受指令长度限制（长度放在操作码
    * 记号之后的 DWORD 时可以超过 127）。 */
   case DX11_SM5_OPCODE_DCL_FUNCTION_BODY:
      if (!read_token(&curr, insn_end, &opcode->function_body_id))
         goto malformed;
      break;
   case DX11_SM5_OPCODE_DCL_FUNCTION_TABLE: {
      unsigned count;

      if (!read_token(&curr, insn_end, &opcode->function_table_id) ||
          !read_token(&curr, insn_end, &count))
         goto malformed;
      if (count != (unsigned)(insn_end - curr)) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: function table %u declares %u functions, %u fit in the instruction",
                            info->name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            opcode->function_table_id, count,
                            (unsigned)(insn_end - curr));
         goto malformed;
      }
      opcode->function_table_count = count;
      if (!read_token_array(&curr, insn_end, count,
                            &opcode->function_table_bodies)) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: out of memory for the %u functions of function table %u",
                            info->name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            count, opcode->function_table_id);
         goto malformed;
      }
      break;
   }
   case DX11_SM5_OPCODE_DCL_INTERFACE: {
      unsigned expected_table_length;
      unsigned packed;
      unsigned num_tables;

      if (!read_token(&curr, insn_end, &opcode->interface_decl.id) ||
          !read_token(&curr, insn_end, &expected_table_length) ||
          !read_token(&curr, insn_end, &packed))
         goto malformed;
      (void)expected_table_length;
      opcode->interface_decl.table_length =
         DECODE_D3D11_SB_INTERFACE_TABLE_LENGTH(packed);
      opcode->interface_decl.array_length =
         DECODE_D3D11_SB_INTERFACE_ARRAY_LENGTH(packed);
      opcode->interface_decl.indexed =
         DECODE_D3D11_SB_INTERFACE_INDEXED_BIT(*parser->curr) ? 1 : 0;
      num_tables = (unsigned)(insn_end - curr);
      /* TableLength 与列出的函数表个数要一致；fxc 把接口静态化之后会发
       * TableLength = 0 却仍列出一张表，0 视为"未给"，不核。 */
      if (opcode->interface_decl.table_length != 0 &&
          opcode->interface_decl.table_length != num_tables) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: interface %u declares TableLength %u but lists %u function tables",
                            info->name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            opcode->interface_decl.id,
                            opcode->interface_decl.table_length, num_tables);
         goto malformed;
      }
      opcode->interface_decl.num_tables = num_tables;
      if (!read_token_array(&curr, insn_end, num_tables,
                            &opcode->interface_decl.tables)) {
         shader_parse_error(parser,
                            "opcode %s (%u) in %s_%u_%u: out of memory for the %u function tables of interface %u",
                            info->name, (unsigned)opcode->type,
                            shader_stage_name(parser->header.type),
                            parser->header.major_version,
                            parser->header.minor_version,
                            num_tables, opcode->interface_decl.id);
         goto malformed;
      }
      break;
   }
   case D3D10_1_SB_OPCODE_SAMPLE_POS:
      /* fxc 对资源源（t#）的 samplepos 在操作数之后多出一个 0 DWORD
       *（rasterizer 源没有）；只在恰好多一个时吃掉，
       * 别的形状仍按"没读懂"回错。 */
      if (curr + 1 == insn_end && *curr == 0)
         curr++;
      break;
   default:
      break;
   }

   if (curr != insn_end) {
      /* 解析失败时报告错误，不以 assert 中止进程。 */
      shader_parse_error(parser,
                         "opcode %s (%u) in %s_%u_%u: instruction form not understood by the parser",
                         info->name, (unsigned)opcode->type,
                         shader_stage_name(parser->header.type),
                         parser->header.major_version,
                         parser->header.minor_version);
      opcode->unsupported = true;
   }

   goto skip;

malformed:
   shader_parse_error(parser,
                      "opcode %s (%u) in %s_%u_%u: instruction form not understood by the parser",
                      info->name, (unsigned)opcode->type,
                      shader_stage_name(parser->header.type),
                      parser->header.major_version,
                      parser->header.minor_version);
   opcode->unsupported = true;

skip:
   /* Advance to the next opcode. */
   parser->curr += length;

   return true;
}

void
Shader_opcode_free(struct Shader_opcode *opcode)
{
   if (opcode->type == D3D10_SB_OPCODE_CUSTOMDATA) {
      if (opcode->customdata._class == D3D10_SB_CUSTOMDATA_DCL_IMMEDIATE_CONSTANT_BUFFER) {
         FREE(opcode->customdata.u.constbuf.data);
      }
   }
   FREE(opcode->function_table_bodies);
   opcode->function_table_bodies = NULL;
   FREE(opcode->interface_decl.tables);
   opcode->interface_decl.tables = NULL;
}
