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
 * ShaderParse.h --
 *    Functions for parsing shader tokens.
 */

#ifndef SHADER_PARSE_H
#define SHADER_PARSE_H

#include "DriverIncludes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 像素着色器的模板参考值输出 oStencilRef（SV_StencilRef）。D3D11 的令牌头只
 * 定义到 40（周期计数器），41 只在 D3D12 版令牌头里
 * [SDK: um/d3d12TokenizedProgramFormat.hpp]。前端按同一个值收下，翻译成
 * TGSI 的 STENCIL 语义输出。 */
#define DX11_SB_OPERAND_TYPE_OUTPUT_STENCIL_REF ((D3D10_SB_OPERAND_TYPE)41)

struct Shader_header {
   D3D10_SB_TOKENIZED_PROGRAM_TYPE type;
   unsigned major_version;
   unsigned minor_version;
   unsigned size;
};

struct dx10_imm_const_buf {
   unsigned count;
   unsigned *data;
};

struct dx10_customdata {
   D3D10_SB_CUSTOMDATA_CLASS _class;
   union {
      struct dx10_imm_const_buf constbuf;
   } u;
};

struct dx10_indexable_temp {
   unsigned index;
   unsigned count;
   unsigned components;
};

/* dcl_globalFlags 的位域。位定义取自 um/d3d11TokenizedProgramFormat.hpp
 * um/d3d11TokenizedProgramFormat.hpp；参考实现只拆了前两位
 * （ref/virtio-win-mesa 的 ShaderParse.h）。 */
struct dx10_global_flags {
   unsigned refactoring_allowed:1;
   unsigned enable_double_precision_float_ops:1;
   unsigned force_early_depth_stencil:1;
   unsigned enable_raw_and_structured_buffers:1;
   unsigned skip_optimization:1;
   unsigned enable_minimum_precision:1;
   unsigned enable_double_extensions:1;
   unsigned enable_shader_extensions:1;
};

/* dcl_threadGroup 的三个维度。字段布局移植自
 * ref/virtio-win-mesa 的 ShaderParse.h。 */
struct dx10_thread_group {
   unsigned x;
   unsigned y;
   unsigned z;
};

/* dcl_tgsm_raw / dcl_tgsm_structured 的字节数与结构参数。
 * 字段布局移植自 ref/virtio-win-mesa 的 ShaderParse.h。 */
struct dx10_tgsm {
   unsigned byte_count;
   unsigned structured_stride;
   unsigned structured_count;
};

struct Shader_relative_index {
   unsigned imm;
};

struct Shader_relative_operand {
   D3D10_SB_OPERAND_TYPE type;
   struct Shader_relative_index index[2];
   D3D10_SB_4_COMPONENT_NAME comp;
};

struct Shader_index {
   unsigned imm;
   struct Shader_relative_operand rel;
   D3D10_SB_OPERAND_INDEX_REPRESENTATION index_rep;
};

struct Shader_operand {
   D3D10_SB_OPERAND_TYPE type;
   /* 分量个数与 4 分量选择方式原样存下，翻译各指令组时
    * 按它们决定读几个分量、掩码还是 swizzle。 */
   D3D10_SB_OPERAND_NUM_COMPONENTS num_components;
   D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE selection_mode;
   struct Shader_index index[2];
   unsigned index_dim;
   /* 带扩展操作数记号（OperandToken1）；min_precision 只在记号类型为
    * MODIFIER 时有效。 */
   bool extended;
   D3D11_SB_OPERAND_MIN_PRECISION min_precision;
};

struct Shader_dst_operand {
   struct Shader_operand base;
   unsigned mask;
};

/* 接口与动态链接的声明字段。dcl_function_table 与 dcl_interface 在操作码
 * 记号后面跟一串裸 DWORD（不是操作数记号），个数由指令长度决定
 * [SDK: um/d3d11TokenizedProgramFormat.hpp]。指令长度可以放在操作
 * 码记号之后的 DWORD 里，列表没有固定上限，按个数堆分配，由
 * Shader_opcode_free 释放。 */
struct dx10_interface_decl {
   unsigned id;
   unsigned array_length;
   unsigned table_length;   /* 铺设字节里的 TableLength，可能为 0 */
   unsigned indexed;        /* 操作码记号的 [11]，动态下标 */
   unsigned num_tables;     /* 实际读到的函数表个数 */
   unsigned *tables;        /* num_tables 项；为 0 时是 NULL */
};

union Shader_immediate {
   float f32;
   int i32;
   unsigned u32;
};

struct Shader_src_operand {
   struct Shader_operand base;
   union Shader_immediate imm[4];
   D3D10_SB_4_COMPONENT_NAME swizzle[4];
   D3D10_SB_OPERAND_MODIFIER modifier;
};

#define SHADER_MAX_DST_OPERANDS 2
#define SHADER_MAX_SRC_OPERANDS 5

/* 10.1 的保留项以及着色器模型 5.0、11.1、WDDM 1.3 反馈类的操作码常量。数值
 * 逐个取自 WDK 头 d3d11TokenizedProgramFormat.hpp 的同名枚举，注释里的 :行号
 * 指那里。ShaderParse.c 用静态断言把这些常量与 WDK 头的名字逐个同值核对。
 * 部分代码移植自 ref/virtio-win-mesa 的 ShaderParse.h。
 * 名字沿用参考实现：参考实现已有的用 DX10_SM5_ 或 DX11_SM5_ 前缀，其余的
 * 按 WDK 的名字加 DX11_SM5_、DX11_1_SM5_ 或 DXWDDM1_3_SM5_ 前缀。 */

#define DX10_1_SM5_OPCODE_RESERVED1 ((D3D10_SB_OPCODE_TYPE)112) /* WDK :259 */

/* SM 5.0（D3D11.0），WDK :262-366。 */
#define DX11_SM5_OPCODE_HS_DECLS ((D3D10_SB_OPCODE_TYPE)113) /* WDK :262 */
#define DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE ((D3D10_SB_OPCODE_TYPE)114) /* WDK :263 */
#define DX11_SM5_OPCODE_HS_FORK_PHASE ((D3D10_SB_OPCODE_TYPE)115) /* WDK :264 */
#define DX11_SM5_OPCODE_HS_JOIN_PHASE ((D3D10_SB_OPCODE_TYPE)116) /* WDK :265 */
#define DX11_SM5_OPCODE_EMIT_STREAM ((D3D10_SB_OPCODE_TYPE)117) /* WDK :267 */
#define DX11_SM5_OPCODE_CUT_STREAM ((D3D10_SB_OPCODE_TYPE)118) /* WDK :268 */
#define DX11_SM5_OPCODE_EMITTHENCUT_STREAM ((D3D10_SB_OPCODE_TYPE)119) /* WDK :269 */
#define DX11_SM5_OPCODE_INTERFACE_CALL ((D3D10_SB_OPCODE_TYPE)120) /* WDK :270 */
#define DX10_SM5_OPCODE_BUFINFO ((D3D10_SB_OPCODE_TYPE)121) /* WDK :272 */
#define DX10_SM5_OPCODE_DERIV_RTX_COARSE ((D3D10_SB_OPCODE_TYPE)122) /* WDK :273 */
#define DX10_SM5_OPCODE_DERIV_RTX_FINE ((D3D10_SB_OPCODE_TYPE)123) /* WDK :274 */
#define DX10_SM5_OPCODE_DERIV_RTY_COARSE ((D3D10_SB_OPCODE_TYPE)124) /* WDK :275 */
#define DX10_SM5_OPCODE_DERIV_RTY_FINE ((D3D10_SB_OPCODE_TYPE)125) /* WDK :276 */
#define DX11_SM5_OPCODE_GATHER4_C ((D3D10_SB_OPCODE_TYPE)126) /* WDK :277 */
#define DX11_SM5_OPCODE_GATHER4_PO ((D3D10_SB_OPCODE_TYPE)127) /* WDK :278 */
#define DX11_SM5_OPCODE_GATHER4_PO_C ((D3D10_SB_OPCODE_TYPE)128) /* WDK :279 */
#define DX10_SM5_OPCODE_RCP ((D3D10_SB_OPCODE_TYPE)129) /* WDK :280 */
#define DX10_SM5_OPCODE_F32TOF16 ((D3D10_SB_OPCODE_TYPE)130) /* WDK :281 */
#define DX10_SM5_OPCODE_F16TOF32 ((D3D10_SB_OPCODE_TYPE)131) /* WDK :282 */
#define DX11_SM5_OPCODE_UADDC ((D3D10_SB_OPCODE_TYPE)132) /* WDK :283 */
#define DX11_SM5_OPCODE_USUBB ((D3D10_SB_OPCODE_TYPE)133) /* WDK :284 */
#define DX10_SM5_OPCODE_COUNTBITS ((D3D10_SB_OPCODE_TYPE)134) /* WDK :285 */
#define DX10_SM5_OPCODE_FIRSTBIT_HI ((D3D10_SB_OPCODE_TYPE)135) /* WDK :286 */
#define DX10_SM5_OPCODE_FIRSTBIT_LO ((D3D10_SB_OPCODE_TYPE)136) /* WDK :287 */
#define DX10_SM5_OPCODE_FIRSTBIT_SHI ((D3D10_SB_OPCODE_TYPE)137) /* WDK :288 */
#define DX10_SM5_OPCODE_UBFE ((D3D10_SB_OPCODE_TYPE)138) /* WDK :289 */
#define DX10_SM5_OPCODE_IBFE ((D3D10_SB_OPCODE_TYPE)139) /* WDK :290 */
#define DX10_SM5_OPCODE_BFI ((D3D10_SB_OPCODE_TYPE)140) /* WDK :291 */
#define DX10_SM5_OPCODE_BFREV ((D3D10_SB_OPCODE_TYPE)141) /* WDK :292 */
#define DX10_SM5_OPCODE_SWAPC ((D3D10_SB_OPCODE_TYPE)142) /* WDK :293 */
#define DX11_SM5_OPCODE_DCL_STREAM ((D3D10_SB_OPCODE_TYPE)143) /* WDK :295 */
#define DX11_SM5_OPCODE_DCL_FUNCTION_BODY ((D3D10_SB_OPCODE_TYPE)144) /* WDK :296 */
#define DX11_SM5_OPCODE_DCL_FUNCTION_TABLE ((D3D10_SB_OPCODE_TYPE)145) /* WDK :297 */
#define DX11_SM5_OPCODE_DCL_INTERFACE ((D3D10_SB_OPCODE_TYPE)146) /* WDK :298 */
#define DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT ((D3D10_SB_OPCODE_TYPE)147) /* WDK :300 */
#define DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT ((D3D10_SB_OPCODE_TYPE)148) /* WDK :301 */
#define DX11_SM5_OPCODE_DCL_TESS_DOMAIN ((D3D10_SB_OPCODE_TYPE)149) /* WDK :302 */
#define DX11_SM5_OPCODE_DCL_TESS_PARTITIONING ((D3D10_SB_OPCODE_TYPE)150) /* WDK :303 */
#define DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE ((D3D10_SB_OPCODE_TYPE)151) /* WDK :304 */
#define DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR ((D3D10_SB_OPCODE_TYPE)152) /* WDK :305 */
#define DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT ((D3D10_SB_OPCODE_TYPE)153) /* WDK :306 */
#define DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT ((D3D10_SB_OPCODE_TYPE)154) /* WDK :307 */
#define DX10_SM5_OPCODE_DCL_THREAD_GROUP ((D3D10_SB_OPCODE_TYPE)155) /* WDK :309 */
#define DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_TYPED ((D3D10_SB_OPCODE_TYPE)156) /* WDK :310 */
#define DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW ((D3D10_SB_OPCODE_TYPE)157) /* WDK :311 */
#define DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED ((D3D10_SB_OPCODE_TYPE)158) /* WDK :312 */
#define DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW ((D3D10_SB_OPCODE_TYPE)159) /* WDK :313 */
#define DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED ((D3D10_SB_OPCODE_TYPE)160) /* WDK :314 */
#define DX10_SM5_OPCODE_DCL_RESOURCE_RAW ((D3D10_SB_OPCODE_TYPE)161) /* WDK :315 */
#define DX10_SM5_OPCODE_DCL_RESOURCE_STRUCTURED ((D3D10_SB_OPCODE_TYPE)162) /* WDK :316 */
#define DX11_SM5_OPCODE_LD_UAV_TYPED ((D3D10_SB_OPCODE_TYPE)163) /* WDK :317 */
#define DX11_SM5_OPCODE_STORE_UAV_TYPED ((D3D10_SB_OPCODE_TYPE)164) /* WDK :318 */
#define DX10_SM5_OPCODE_LD_RAW ((D3D10_SB_OPCODE_TYPE)165) /* WDK :319 */
#define DX10_SM5_OPCODE_STORE_RAW ((D3D10_SB_OPCODE_TYPE)166) /* WDK :320 */
#define DX10_SM5_OPCODE_LD_STRUCTURED ((D3D10_SB_OPCODE_TYPE)167) /* WDK :321 */
#define DX10_SM5_OPCODE_STORE_STRUCTURED ((D3D10_SB_OPCODE_TYPE)168) /* WDK :322 */
#define DX10_SM5_OPCODE_ATOMIC_AND ((D3D10_SB_OPCODE_TYPE)169) /* WDK :323 */
#define DX10_SM5_OPCODE_ATOMIC_OR ((D3D10_SB_OPCODE_TYPE)170) /* WDK :324 */
#define DX10_SM5_OPCODE_ATOMIC_XOR ((D3D10_SB_OPCODE_TYPE)171) /* WDK :325 */
#define DX10_SM5_OPCODE_ATOMIC_CMP_STORE ((D3D10_SB_OPCODE_TYPE)172) /* WDK :326 */
#define DX10_SM5_OPCODE_ATOMIC_IADD ((D3D10_SB_OPCODE_TYPE)173) /* WDK :327 */
#define DX10_SM5_OPCODE_ATOMIC_IMAX ((D3D10_SB_OPCODE_TYPE)174) /* WDK :328 */
#define DX10_SM5_OPCODE_ATOMIC_IMIN ((D3D10_SB_OPCODE_TYPE)175) /* WDK :329 */
#define DX10_SM5_OPCODE_ATOMIC_UMAX ((D3D10_SB_OPCODE_TYPE)176) /* WDK :330 */
#define DX10_SM5_OPCODE_ATOMIC_UMIN ((D3D10_SB_OPCODE_TYPE)177) /* WDK :331 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_ALLOC ((D3D10_SB_OPCODE_TYPE)178) /* WDK :332 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_CONSUME ((D3D10_SB_OPCODE_TYPE)179) /* WDK :333 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_IADD ((D3D10_SB_OPCODE_TYPE)180) /* WDK :334 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_AND ((D3D10_SB_OPCODE_TYPE)181) /* WDK :335 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_OR ((D3D10_SB_OPCODE_TYPE)182) /* WDK :336 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_XOR ((D3D10_SB_OPCODE_TYPE)183) /* WDK :337 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_EXCH ((D3D10_SB_OPCODE_TYPE)184) /* WDK :338 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_CMP_EXCH ((D3D10_SB_OPCODE_TYPE)185) /* WDK :339 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_IMAX ((D3D10_SB_OPCODE_TYPE)186) /* WDK :340 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_IMIN ((D3D10_SB_OPCODE_TYPE)187) /* WDK :341 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_UMAX ((D3D10_SB_OPCODE_TYPE)188) /* WDK :342 */
#define DX10_SM5_OPCODE_IMM_ATOMIC_UMIN ((D3D10_SB_OPCODE_TYPE)189) /* WDK :343 */
#define DX10_SM5_OPCODE_SYNC ((D3D10_SB_OPCODE_TYPE)190) /* WDK :344 */
#define DX11_SM5_OPCODE_DADD ((D3D10_SB_OPCODE_TYPE)191) /* WDK :346 */
#define DX11_SM5_OPCODE_DMAX ((D3D10_SB_OPCODE_TYPE)192) /* WDK :347 */
#define DX11_SM5_OPCODE_DMIN ((D3D10_SB_OPCODE_TYPE)193) /* WDK :348 */
#define DX11_SM5_OPCODE_DMUL ((D3D10_SB_OPCODE_TYPE)194) /* WDK :349 */
#define DX11_SM5_OPCODE_DEQ ((D3D10_SB_OPCODE_TYPE)195) /* WDK :350 */
#define DX11_SM5_OPCODE_DGE ((D3D10_SB_OPCODE_TYPE)196) /* WDK :351 */
#define DX11_SM5_OPCODE_DLT ((D3D10_SB_OPCODE_TYPE)197) /* WDK :352 */
#define DX11_SM5_OPCODE_DNE ((D3D10_SB_OPCODE_TYPE)198) /* WDK :353 */
#define DX11_SM5_OPCODE_DMOV ((D3D10_SB_OPCODE_TYPE)199) /* WDK :354 */
#define DX11_SM5_OPCODE_DMOVC ((D3D10_SB_OPCODE_TYPE)200) /* WDK :355 */
#define DX11_SM5_OPCODE_DTOF ((D3D10_SB_OPCODE_TYPE)201) /* WDK :356 */
#define DX11_SM5_OPCODE_FTOD ((D3D10_SB_OPCODE_TYPE)202) /* WDK :357 */
#define DX11_SM5_OPCODE_EVAL_SNAPPED ((D3D10_SB_OPCODE_TYPE)203) /* WDK :359 */
#define DX11_SM5_OPCODE_EVAL_SAMPLE_INDEX ((D3D10_SB_OPCODE_TYPE)204) /* WDK :360 */
#define DX11_SM5_OPCODE_EVAL_CENTROID ((D3D10_SB_OPCODE_TYPE)205) /* WDK :361 */
#define DX11_SM5_OPCODE_DCL_GS_INSTANCE_COUNT ((D3D10_SB_OPCODE_TYPE)206) /* WDK :363 */
#define DX11_SM5_OPCODE_ABORT ((D3D10_SB_OPCODE_TYPE)207) /* WDK :365 */
#define DX11_SM5_OPCODE_DEBUG_BREAK ((D3D10_SB_OPCODE_TYPE)208) /* WDK :366 */

/* D3D11.0 的保留项，WDK :371。 */
#define DX11_SM5_OPCODE_RESERVED0 ((D3D10_SB_OPCODE_TYPE)209) /* WDK :371 */

/* 11.1，WDK :373-387。 */
#define DX11_1_SM5_OPCODE_DDIV ((D3D10_SB_OPCODE_TYPE)210) /* WDK :373 */
#define DX11_1_SM5_OPCODE_DFMA ((D3D10_SB_OPCODE_TYPE)211) /* WDK :374 */
#define DX11_1_SM5_OPCODE_DRCP ((D3D10_SB_OPCODE_TYPE)212) /* WDK :375 */
#define DX11_1_SM5_OPCODE_MSAD ((D3D10_SB_OPCODE_TYPE)213) /* WDK :377 */
#define DX11_1_SM5_OPCODE_DTOI ((D3D10_SB_OPCODE_TYPE)214) /* WDK :379 */
#define DX11_1_SM5_OPCODE_DTOU ((D3D10_SB_OPCODE_TYPE)215) /* WDK :380 */
#define DX11_1_SM5_OPCODE_ITOD ((D3D10_SB_OPCODE_TYPE)216) /* WDK :381 */
#define DX11_1_SM5_OPCODE_UTOD ((D3D10_SB_OPCODE_TYPE)217) /* WDK :382 */
#define DX11_1_SM5_OPCODE_RESERVED0 ((D3D10_SB_OPCODE_TYPE)218) /* WDK :387 */

/* WDDM 1.3 的反馈类与保留项，WDK :389-411。只属平铺资源 Tier 2，本项目不做。 */
#define DXWDDM1_3_SM5_OPCODE_GATHER4_FEEDBACK ((D3D10_SB_OPCODE_TYPE)219) /* WDK :389 */
#define DXWDDM1_3_SM5_OPCODE_GATHER4_C_FEEDBACK ((D3D10_SB_OPCODE_TYPE)220) /* WDK :390 */
#define DXWDDM1_3_SM5_OPCODE_GATHER4_PO_FEEDBACK ((D3D10_SB_OPCODE_TYPE)221) /* WDK :391 */
#define DXWDDM1_3_SM5_OPCODE_GATHER4_PO_C_FEEDBACK ((D3D10_SB_OPCODE_TYPE)222) /* WDK :392 */
#define DXWDDM1_3_SM5_OPCODE_LD_FEEDBACK ((D3D10_SB_OPCODE_TYPE)223) /* WDK :393 */
#define DXWDDM1_3_SM5_OPCODE_LD_MS_FEEDBACK ((D3D10_SB_OPCODE_TYPE)224) /* WDK :394 */
#define DXWDDM1_3_SM5_OPCODE_LD_UAV_TYPED_FEEDBACK ((D3D10_SB_OPCODE_TYPE)225) /* WDK :395 */
#define DXWDDM1_3_SM5_OPCODE_LD_RAW_FEEDBACK ((D3D10_SB_OPCODE_TYPE)226) /* WDK :396 */
#define DXWDDM1_3_SM5_OPCODE_LD_STRUCTURED_FEEDBACK ((D3D10_SB_OPCODE_TYPE)227) /* WDK :397 */
#define DXWDDM1_3_SM5_OPCODE_SAMPLE_L_FEEDBACK ((D3D10_SB_OPCODE_TYPE)228) /* WDK :398 */
#define DXWDDM1_3_SM5_OPCODE_SAMPLE_C_LZ_FEEDBACK ((D3D10_SB_OPCODE_TYPE)229) /* WDK :399 */
#define DXWDDM1_3_SM5_OPCODE_SAMPLE_CLAMP_FEEDBACK ((D3D10_SB_OPCODE_TYPE)230) /* WDK :401 */
#define DXWDDM1_3_SM5_OPCODE_SAMPLE_B_CLAMP_FEEDBACK ((D3D10_SB_OPCODE_TYPE)231) /* WDK :402 */
#define DXWDDM1_3_SM5_OPCODE_SAMPLE_D_CLAMP_FEEDBACK ((D3D10_SB_OPCODE_TYPE)232) /* WDK :403 */
#define DXWDDM1_3_SM5_OPCODE_SAMPLE_C_CLAMP_FEEDBACK ((D3D10_SB_OPCODE_TYPE)233) /* WDK :404 */
#define DXWDDM1_3_SM5_OPCODE_CHECK_ACCESS_FULLY_MAPPED ((D3D10_SB_OPCODE_TYPE)234) /* WDK :406 */
#define DXWDDM1_3_SM5_OPCODE_RESERVED0 ((D3D10_SB_OPCODE_TYPE)235) /* WDK :411 */

/* 参考实现用的名字，部分代码移植自 ref/virtio-win-mesa 的
 * ShaderParse.h。它的这几个前缀与 WDK 的枚举名不同，翻译代码移植过来
 * 时用这组别名，避免逐处改名。 */
#define DX10_SM5_OPCODE_DCL_UAV_RAW DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_RAW
#define DX10_SM5_OPCODE_DCL_UAV_STRUCTURED DX11_SM5_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED
#define DX10_SM5_OPCODE_DCL_TGSM_RAW DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_RAW
#define DX10_SM5_OPCODE_DCL_TGSM_STRUCTURED DX11_SM5_OPCODE_DCL_THREAD_GROUP_SHARED_MEMORY_STRUCTURED


/* SM 4.1 的 sampleinfo / samplepos 取 "rasterizer"（当前渲染目标）时，
 * 采样数由前端放在这个常量缓冲槽的 [0].x（uint）。D3D10 的着色器常量缓冲槽只有
 * 0..13（D3D10_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT = 14），运行时不会碰 15；
 * panfrost 有 16 个（PAN_MAX_CONST_BUFFERS），softpipe 32 个。 */
#define D3D10UMD_RASTER_CB_SLOT 15

struct Shader_opcode {
   D3D10_SB_OPCODE_TYPE type;
   /* 只表示解析失败：指令形状不认识、操作数没有恰好用完指令、表外或标了回错
    * 原因的操作码。原因在 Shader_parse_error 里；操作数字段没有意义，翻译器
    * 丢掉整条着色器。解析成功的指令（含全部 5.0 指令）都是 false。 */
   bool unsupported;
   unsigned num_dst;
   unsigned num_src;
   struct Shader_dst_operand dst[SHADER_MAX_DST_OPERANDS];
   struct Shader_src_operand src[SHADER_MAX_SRC_OPERANDS];

   /* Opcode specific data.
    */
   union {
      D3D10_SB_RESOURCE_DIMENSION dcl_resource_dimension;
      D3D10_SB_SAMPLER_MODE dcl_sampler_mode;
      D3D10_SB_CONSTANT_BUFFER_ACCESS_PATTERN dcl_cb_access_pattern;
      D3D10_SB_INTERPOLATION_MODE dcl_in_ps_interp;
      D3D10_SB_PRIMITIVE_TOPOLOGY dcl_gs_output_primitive_topology;
      D3D10_SB_PRIMITIVE dcl_gs_input_primitive;
      D3D10_SB_INSTRUCTION_TEST_BOOLEAN test_boolean;
      D3D10_SB_RESINFO_INSTRUCTION_RETURN_TYPE resinfo_ret_type;
      /* SM 4.1 sampleinfo 的返回类型（_uint 后缀，[12:11]） */
      D3D10_SB_INSTRUCTION_RETURN_TYPE instr_ret_type;
      unsigned dcl_max_output_vertex_count;
      unsigned dcl_num_temps;
      struct dx10_indexable_temp dcl_indexable_temp;
      unsigned index_range_count;
      struct dx10_global_flags global_flags;
      /* SM5 声明的专用字段。 */
      struct dx10_thread_group dcl_thread_group;
      struct dx10_tgsm dcl_tgsm;
      unsigned sync_flags;
      /* 外壳着色器的声明。控制点数、域、划分方式与
       * 输出拓扑在操作码记号的[16:11]或[13:11]；最大细分因子与两个阶段的
       * 实例数是操作码记号后面的 DWORD。 */
      unsigned dcl_input_control_point_count;
      unsigned dcl_output_control_point_count;
      unsigned dcl_tess_domain;
      unsigned dcl_tess_partitioning;
      unsigned dcl_tess_output_primitive;
      unsigned dcl_hs_max_tessfactor_bits;
      unsigned dcl_hs_phase_instance_count;
      /* 几何着色器的实例数在操作码记号后面的 DWORD
       *（um/d3d11TokenizedProgramFormat.hpp）。 */
      unsigned dcl_gs_instance_count;
   } specific;
   D3D10_SB_NAME dcl_siv_name;
   D3D10_SB_RESOURCE_RETURN_TYPE dcl_resource_ret_type[4];

   /* UAV 声明与结构化声明的字段同一时刻都要有效（维度、
    * glc、计数标志、步长），不能放进上面的 union。 */
   unsigned dcl_structured_stride;
   unsigned dcl_uav_glc;
   unsigned dcl_uav_counter;

   /* 扩展操作码记号（OpcodeToken1..n）里读出的字段。 */
   bool has_ext_resource_dim;
   D3D10_SB_RESOURCE_DIMENSION ext_resource_dim;
   unsigned ext_structured_stride;
   bool has_ext_return_type;
   unsigned num_extended_opcodes;

   /* 接口与动态链接。四条指令的裸 DWORD 字段第一次
    * 出现时都要有效，所以不放进上面的 union（不同指令的字段同时被翻译层
    * 读取的机会不大，但 dcl_interface 的三个字段要一起用）。 */
   unsigned function_body_id;
   unsigned function_table_id;
   unsigned function_table_count;
   unsigned *function_table_bodies;   /* function_table_count 项，堆分配 */
   struct dx10_interface_decl interface_decl;
   /* fcall 的“函数表内的下标”就在操作码记号后面，接口操作数之前。 */
   unsigned function_call_index;

   bool saturate;

   struct {
      int u:4;
      int v:4;
      int w:4;
   } imm_texel_offset;

   struct dx10_customdata customdata;
};

/* 第一个失败原因。解析层遇到不认识的或不支持的操作码时，把原因写在
 * 这里，不以断言中止；由翻译器并入整条失败原因。只写第一个，
 * 避免后续每一步都覆盖。长度够放阶段、版本、操作码名字与编号。 */
#define SHADER_PARSE_ERROR_MAX 160

struct Shader_parser {
   const unsigned *code;
   const unsigned *curr;

   struct Shader_header header;

   char error[SHADER_PARSE_ERROR_MAX];
};

void
Shader_parse_init(struct Shader_parser *parser,
                       const unsigned *code);

/* 返回第一个失败原因；没有失败时返回空串。 */
const char *
Shader_parse_error(const struct Shader_parser *parser);

bool
Shader_parse_opcode(struct Shader_parser *parser,
                         struct Shader_opcode *opcode);

void
Shader_opcode_free(struct Shader_opcode *opcode);

/* 不带签名、不要元数据的翻译入口。要元数据（几何着色器实例数、计数器映射表
 * 等）的调用走 ShaderTGSI.h 的 Shader_tgsi_translate_info。 */
const struct tgsi_token *
Shader_tgsi_translate(const unsigned *code,
                      unsigned *output_mapping);


#ifdef __cplusplus
}
#endif

#endif /* SHADER_PARSE_H */
