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
 * ShaderTGSI_priv.h -- ShaderTGSI.c 与各子翻译文件（外壳与域、计算、可读写
 * 资源、接口、5.0 指令）共用的翻译状态、入口与失败机制。
 *
 * 一次翻译的全部状态在 struct Shader_xlate 里：主翻译函数在栈上建一份，
 * 各子翻译文件的状态是它的成员指针，由各自的 *_begin 分配、主翻译函数在
 * 返回前释放。翻译结果之外要交给建着色器入口的信息由主翻译函数收进
 * ShaderTGSI.h 的 struct Shader_tgsi_info。
 * 文档：D11-SM5
 */

#ifndef SHADER_TGSI_PRIV_H
#define SHADER_TGSI_PRIV_H

#include <stdbool.h>

#include "pipe/p_state.h"
#include "tgsi/tgsi_ureg.h"
#include "util/macros.h"
#include "util/u_memory.h"

#include "ShaderDump.h"
#include "ShaderParse.h"
#include "ShaderTGSI_uav.h"

/* 源操作数的立即数解释方式。SM5 翻译文件通过 Shader_tgsi_translate_src
 * 传同一个枚举。 */
enum dx10_opcode_format {
   OF_FLOAT,
   OF_INT,
   OF_UINT
};

/* 两个大表按这些容量堆分配，见 struct Shader_xlate 的 temps。 */
#define SHADER_MAX_TEMPS 4096
#define SHADER_MAX_INPUTS 32
#define SHADER_MAX_OUTPUTS 32
#define SHADER_MAX_CONSTS 4096
#define SHADER_MAX_RESOURCES PIPE_MAX_SHADER_SAMPLER_VIEWS
#define SHADER_MAX_SAMPLERS PIPE_MAX_SAMPLERS
#define SHADER_MAX_INDEXABLE_TEMPS 4096
/* TGSI 的立即数个数上限（tgsi_ureg.c 的 UREG_MAX_IMMEDIATE），立即数常量缓冲
 * 与字面量共用。 */
#define SHADER_MAX_IMMEDIATE_VEC4 4096

struct Shader_call {
   unsigned d3d_label;
   unsigned tgsi_label_token;
};

struct Shader_label {
   unsigned d3d_label;
   unsigned tgsi_insn_no;
};

struct Shader_resource {
   uint target;   /* TGSI_TEXTURE_x */
   /* 资源的四个返回类型（TGSI_RETURN_TYPE_x）。接口成员
    * 纹理没有 dcl_resource，按样本指令的扩展记号就地声明采样视图时，用它们
    * 判断能不能与同一槽上已有的声明共用。 */
   uint ret_types[4];
};

/* 输出一侧的裁剪与剔除距离排布（顶点、几何与域着色器）。读距离的下一阶段
 * 不用排布，按寄存器号读上游另写的 GENERIC[#]（outputs[].mirror_mask）。
 *
 * D3D 至多用 2 个寄存器、合计 8 个分量放裁剪与剔除距离，二者在寄存器里的
 * 先后不限（D3D11.3 功能规范 15.4.3 节只规定个数）；gallium 要求合并数组里
 * 裁剪距离在前、剔除距离在后，TGSI 的 CLIPDIST[0]、[1] 依次放合并编号
 * 0～3、4～7，NUM_CLIPDIST_ENABLED、NUM_CULLDIST_ENABLED 是两者的个数。合并
 * 编号按（寄存器号，分量）的次序给：先给全部裁剪分量，再给全部剔除分量。
 * dxbc-spirv 同样把裁剪、剔除分开编成两个数组，按签名的语义下标与分量定位
 * [参考: ext-src/dxbc-spirv/dxbc/dxbc_io_map.cpp:943-1010]；DDI 的签名条目没有
 * 语义下标，只有寄存器与分量 [SDK: um/d3d10umddi.h 的
 * D3D10DDIARG_SIGNATURE_ENTRY]，所以这里按
 * 寄存器号与分量排。合并数组只给光栅化器用，不跨阶段传。
 *
 * 排布的来源：有 DDI 签名时取签名（签名列出接口上全部的距离，字节码可能只
 * 声明用到的那些）；没有签名时取字节码的声明，第一次写距离时定下。 */
struct Shader_clip_cull {
   unsigned num_regs;            /* 用到的 D3D 寄存器，按寄存器号升序 */
   unsigned reg[2];
   unsigned clip_mask[2];        /* 寄存器上的裁剪距离分量（xyzw 四位） */
   unsigned cull_mask[2];        /* 寄存器上的剔除距离分量 */
   bool from_signature;          /* 排布取自 DDI 签名，声明只核对 */
   bool built;                   /* index[] 已求出，之后不再收新的距离 */
   unsigned num_clip;
   unsigned num_cull;
   unsigned char index[2][4];    /* (寄存器槽, 分量) 的合并编号；0xff 不是距离 */
   bool tgsi_declared;           /* CLIPDIST 已声明 */
   unsigned num_tgsi;            /* 合并数组占的 CLIPDIST 个数 */
   struct ureg_dst out[2];       /* CLIPDIST[0]、[1] */
};

/* 各子翻译文件的状态，定义在各自的 .c 里。 */
struct hs_xlate;
struct cs_xlate;
struct uav_xlate;
struct iface_xlate;

struct Shader_xlate {
   struct ureg_program *ureg;

   /* 子翻译文件的状态：ShaderTGSI_hs.c、_cs.c、_uav.c、_iface.c 各一份，
    * 由 Shader_tgsi_*_begin 分配，主翻译函数返回前释放。 */
   struct hs_xlate *hs;
   struct cs_xlate *cs;
   struct uav_xlate *uav;
   struct iface_xlate *iface;

   /* 程序类型（D3D10_SB_TOKENIZED_PROGRAM_TYPE）。 */
   unsigned shader_type;

   /* 当前正在翻译的指令。操作数翻译要用到它的扩展
    * 记号（接口成员纹理没有 dcl_resource，目标与返回类型来自样本指令）。
    * 主翻译循环每条指令开头设置。 */
   const struct Shader_opcode *cur_opcode;

   uint vertices_in;
   /* temps 表里已用的项数（各次 dcl_temps 与 dcl_indexableTemp 累加），
    * 上限 SHADER_MAX_TEMPS。外壳的每个阶段各有一条 dcl_temps，也累加。 */
   uint declared_temps;
   /* 最近一条 dcl_temps 的个数：r# 的下标要小于它。 */
   uint num_temps;

   /* temps 与下面的两张可下标临时寄存器表放在堆上（各 SHADER_MAX_TEMPS /
    * SHADER_MAX_INDEXABLE_TEMPS 项，放栈上会使翻译函数的栈帧过大），翻译开始
    * 时分配，结束时释放。 */
   struct ureg_dst *temps;
   /* 像素着色器的三个标量输出：oDepth 一族落 POSITION.z，oMask 落
    * SAMPLEMASK.x，oStencilRef 落 STENCIL.y（tgsi_to_nir 取 STENCIL 输出的
    * 第 1 个分量）。各带写掩码；未声明时是空寄存器。 */
   struct ureg_dst output_depth;
   struct ureg_dst output_coverage;
   struct ureg_dst output_stencil_ref;

   /* 本条指令写到两类输出的值先落在临时寄存器，指令收尾时
    *（flush_pending_outputs）搬到输出：
    *  - 标量输出（clip 为假）：值在 temp 的 .x，搬到 out（带写掩码）；标量
    *    输出取运算结果的 x 分量，而各指令的翻译只管按写掩码写目的寄存器。
    *  - 放裁剪与剔除距离的输出寄存器（clip 为真）：值在 temp 的 mask 分量，
    *    按 clip_out 的排布逐分量搬到 CLIPDIST 或寄存器里的其余输出。
    * 同一个输出在一条指令里只占一项。 */
   struct {
      bool clip;
      unsigned clip_reg;
      unsigned mask;
      struct ureg_dst out;
      struct ureg_dst temp;
   } pending_outputs[4];
   uint num_pending_outputs;
   /* PS 的覆盖输入 vCoverage（TGSI_SEMANTIC_SAMPLEMASK 系统值）。
    * 按需声明一次，读取时按系统值取数。 */
   struct ureg_src sample_mask;
   bool sample_mask_declared;
   /* "rasterizer" 的采样数从常量缓冲 D3D10UMD_RASTER_CB_SLOT 的 [0].x 读
    *（前端在 SetRenderTargets 时更新，Shader.cpp），按需声明一次 */
   bool raster_cb_declared;
   struct Shader_resource resources[SHADER_MAX_RESOURCES];
   struct ureg_src sv[SHADER_MAX_RESOURCES];
   struct ureg_src samplers[SHADER_MAX_SAMPLERS];
   struct ureg_src imms;
   /* 立即数常量缓冲占的 vec4 个数（回错原因用）。 */
   uint icb_vec4s;
   struct ureg_src prim_id;
   /* 几何着色器的实例编号 vGSInstanceID
    *（TGSI_SEMANTIC_INVOCATIONID）。声明之前是空寄存器。 */
   struct ureg_src gs_instance_id;

   uint temp_offset;
   /* x# 在 temps 表里的起点与声明的元素个数（个数为 0 表示没声明）。 */
   uint *indexable_temp_offsets;
   uint *indexable_temp_counts;

   /* outputs[r].reg[] 只放寄存器里不是裁剪与剔除距离的分量；clip_cull 为真时
    * 寄存器里另有距离分量，写入经 clip_out 的排布换算（ShaderTGSI.c 的
    * clip_output_dst）。输入一侧的距离寄存器是普通的 GENERIC[r] 输入。 */
   struct {
      bool declared;
      uint writemask;
      uint siv_name;
      bool overloaded;
      struct ureg_src reg;
   } inputs[SHADER_MAX_INPUTS];

   /* mirror_mask：寄存器里带系统值的分量（位置、裁剪与剔除距离、图元号、视口
    * 号、层号）在顶点、几何与域着色器里另写一份到 GENERIC[r] 的这几个分量
    * （output_mirror_value）。下一阶段把同一个寄存器当普通输入读时，按寄存器号
    * 读到的就是这份值 [D3D11 功能规范 4.4.3：o<r> 总是进 v<r>]。mirror 是
    * GENERIC[r]（mirror_declared）：裁剪与剔除距离的寄存器在声明时声明并进输出
    * 映射表，其余在第一次写时声明。generic 为真时寄存器
    * 另有普通分量（dcl_output），另写份与它们合成同一个 GENERIC[r]。 */
   struct {
      bool clip_cull;
      struct ureg_dst reg[4];
      bool generic;
      unsigned mirror_mask;
      bool mirror_declared;
      struct ureg_dst mirror;
   } outputs[SHADER_MAX_OUTPUTS];

   /* 输出一侧的裁剪与剔除距离排布。 */
   struct Shader_clip_cull clip_out;

   /* 翻译入口给的 TGSI 输出号到 D3D 寄存器号的表，可以为 NULL。 */
   unsigned *output_mapping;

   struct Shader_call *calls;
   uint num_calls;
   uint max_calls;
   struct Shader_label *labels;
   uint num_labels;
   uint max_labels;

   /* 顶点、几何、像素着色器创建入口收到的 DDI 输入输出签名。只在翻译期间
    * 有效；为 NULL 时裁剪与剔除距离的排布按字节码的声明求。 */
   const D3D10DDIARG_STAGE_IO_SIGNATURES *signatures;

   /* 外壳与域创建入口收到的 DDI 签名（SDK 头
    * d3d10umddi.h 的 D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES，输入、输出、
    * 补丁常量三段）。带签名的翻译入口（ShaderTGSI.h 的
    * Shader_tgsi_translate_tess）传入；普通翻译入口是 NULL，外壳与域的
    * 翻译在 Shader_tgsi_hs_begin 回错。只在翻译期间有效，着色器对象上的
    * 拷贝在 State.h。 */
   const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *tess_signatures;
};

/* SM4 与 4.1 的最后一条操作码是 111（SAMPLE_INFO），112 是
 * 10.1 的保留项，113 起是 11.0 的新操作码。主翻译循环只把后者分派到
 * ShaderTGSI_sm5.c；SM4 的操作码表没有这些下标，不能按表翻。 */
static inline bool
Shader_tgsi_opcode_is_sm5(D3D10_SB_OPCODE_TYPE type)
{
   return (unsigned)type >= (unsigned)DX11_SM5_OPCODE_HS_DECLS;
}

/* 程序类型（D3D10_SB_TOKENIZED_PROGRAM_TYPE）的阶段名，各子翻译文件的回错
 * 原因共用这一份。 */
static inline const char *
Shader_tgsi_stage_name(unsigned shader_type)
{
   switch (shader_type) {
   case D3D10_SB_PIXEL_SHADER: return "pixel";
   case D3D10_SB_VERTEX_SHADER: return "vertex";
   case D3D10_SB_GEOMETRY_SHADER: return "geometry";
   case D3D11_SB_HULL_SHADER: return "hull";
   case D3D11_SB_DOMAIN_SHADER: return "domain";
   case D3D11_SB_COMPUTE_SHADER: return "compute";
   default: return "unknown";
   }
}

/* 只有一个分支的条件块：Shader_tgsi_uif_begin 发 UIF 并返回它待修补的标号
 * 令牌，Shader_tgsi_uif_end 把标号修补到随后发出的 ENDIF 再发 ENDIF。两者成对
 * 用。标号必须修补：tgsi_to_nir 按 UIF/ENDIF 的结构还原分支、不看标号，但软件
 * 屏的 tgsi_exec 在条件为假时跳到标号，标号留 0 会跳回指令 0，条件栈越压越深
 * 直到断言。带 ELSE 的条件块在 ELSE 处另行修补（ShaderTGSI.c 的 if_labels）。 */
static inline unsigned
Shader_tgsi_uif_begin(struct ureg_program *ureg, struct ureg_src cond)
{
   unsigned label = 0;

   ureg_UIF(ureg, cond, &label);
   return label;
}

static inline void
Shader_tgsi_uif_end(struct ureg_program *ureg, unsigned label)
{
   ureg_fixup_label(ureg, label, ureg_get_instruction_number(ureg));
   ureg_ENDIF(ureg);
}

/* 5.0 与 11.1 操作码的名字（WDK 头的枚举名），回错原因用。不认识的编号给
 * "UNKNOWN"。 */
const char *
Shader_tgsi_sm5_opcode_name(D3D10_SB_OPCODE_TYPE type);

/* DDI 签名条目的系统值名字换算（ShaderTGSI.c 的
 * translate_system_name 加普通控制点的分支）。签名的 UNDEFINED 是普通控制
 * 点（GENERIC），不是错误；带名字的条目与 dcl_input_siv 的名字同一张表，
 * 未支持的名字同样记原因丢整条着色器。 */
uint
Shader_tgsi_translate_sig_name(D3D10_SB_NAME name);

/* SM5 操作码的分派入口。返回 true 表示这条指令已经翻成
 * TGSI；返回 false 表示记下了失败原因，整条着色器随后作废。按组往
 * ShaderTGSI_sm5.c 的 switch 里填。 */
bool
Shader_tgsi_sm5_opcode(struct Shader_xlate *sx,
                       const struct Shader_opcode *opcode);

/* 操作数翻译入口，给 SM5 翻译文件的各组指令共用。语义与
 * ShaderTGSI.c 里的翻译函数相同：处理寄存器、立即数、相对寻址、swizzle、修饰
 * 符与目的写掩码。 */
struct ureg_dst
Shader_tgsi_translate_dst(struct Shader_xlate *sx,
                          const struct Shader_dst_operand *operand,
                          bool saturate);

struct ureg_src
Shader_tgsi_translate_src(struct Shader_xlate *sx,
                          const struct Shader_src_operand *operand,
                          enum dx10_opcode_format format);

/* 子翻译文件的状态分配：主翻译函数建好 ureg 之后各调一次。返回 false 表示
 * 分配失败，原因已写，状态指针为 NULL，主翻译函数随即放弃这次翻译。 */
bool
Shader_tgsi_hs_begin(struct Shader_xlate *sx, unsigned shader_type);
bool
Shader_tgsi_cs_begin(struct Shader_xlate *sx, unsigned shader_type);
bool
Shader_tgsi_uav_begin(struct Shader_xlate *sx, unsigned shader_type);
bool
Shader_tgsi_iface_begin(struct Shader_xlate *sx, unsigned shader_type);

/* 计算阶段（ShaderTGSI_cs.c）：线程编号输入、线程组声明、sync 与组内共享
 * 内存（g#）的声明。g# 的读写与原子和 u#、t# 共用 ShaderTGSI_uav.c 的
 * Shader_tgsi_mem_* 一份实现。 */
void
Shader_tgsi_cs_dcl_input(struct Shader_xlate *sx,
                         const struct Shader_opcode *opcode);
struct ureg_src
Shader_tgsi_cs_input(struct Shader_xlate *sx,
                     const struct Shader_src_operand *operand);
/* 每条指令进翻译之前调一次：计算阶段在第一条非声明指令之前于程序顶层发出
 * vThreadID 与 vThreadIDInGroupFlattened 的算式。 */
void
Shader_tgsi_cs_before_opcode(struct Shader_xlate *sx, D3D10_SB_OPCODE_TYPE type);
void
Shader_tgsi_cs_dcl_thread_group(struct Shader_xlate *sx,
                                const struct Shader_opcode *opcode);
void
Shader_tgsi_cs_sync(struct Shader_xlate *sx, unsigned flags);
void
Shader_tgsi_cs_dcl_tgsm(struct Shader_xlate *sx,
                        const struct Shader_opcode *opcode, bool structured);

/* g# 操作数的访问参数：核对阶段、槽号与声明，给出 TGSI 共享内存寄存器、
 * 本声明在共享内存里的起点（字节）与结构步长（原始声明为 0）。返回 false
 * 表示已写原因。 */
bool
Shader_tgsi_cs_tgsm_target(struct Shader_xlate *sx,
                           const struct Shader_operand *operand,
                           const char *what, unsigned opcode,
                           struct ureg_src *memory, unsigned *byte_base,
                           unsigned *stride);

/* g# 声明的总字节数，没有声明时为 0。 */
unsigned
Shader_tgsi_cs_shared_bytes(const struct Shader_xlate *sx);

/* 可读写资源（ShaderTGSI_uav.c）：t# 与 u# 的原始、结构化与有类型声明，
 * 有类型读写、追加与消耗计数器、bufinfo。 */
void
Shader_tgsi_uav_dcl_resource(struct Shader_xlate *sx,
                             const struct Shader_opcode *opcode,
                             bool structured);
void
Shader_tgsi_uav_dcl_uav(struct Shader_xlate *sx,
                        const struct Shader_opcode *opcode, bool typed,
                        bool structured);
void
Shader_tgsi_uav_ld_typed(struct Shader_xlate *sx,
                         const struct Shader_opcode *opcode);
void
Shader_tgsi_uav_store_typed(struct Shader_xlate *sx,
                            const struct Shader_opcode *opcode);

/* 原始与结构化访问（ld_raw、ld_structured、store_raw、store_structured）与
 * 原子（含追加与消耗计数器）。g#、u#、t# 三种存储共用一份地址换算与逐字
 * 读写，存储类别取自访存操作数的类型。 */
void
Shader_tgsi_mem_ld(struct Shader_xlate *sx, const struct Shader_opcode *opcode,
                   bool structured);
void
Shader_tgsi_mem_store(struct Shader_xlate *sx,
                      const struct Shader_opcode *opcode, bool structured);
void
Shader_tgsi_mem_atomic(struct Shader_xlate *sx,
                       const struct Shader_opcode *opcode);
void
Shader_tgsi_uav_bufinfo_uav(struct Shader_xlate *sx,
                            const struct Shader_opcode *opcode,
                            struct ureg_dst dst);
bool
Shader_tgsi_uav_bufinfo_srv(struct Shader_xlate *sx, struct ureg_dst dst,
                            unsigned slot);

/* 本次翻译分出的计数器映射表（项数与取值见 ShaderTGSI_uav.h）。 */
void
Shader_tgsi_uav_counter_map_get(const struct Shader_xlate *sx,
                                unsigned char out[UAV_COUNTER_MAP_SIZE]);

/* 接口与动态链接（ShaderTGSI_iface.c）。隐藏常量缓冲的槽号、布局与 fcall 的
 * 分派见 rk3588gpu-win/docs/d3d11/sm5/interfaces/。 */

/* 接口的四条指令（dcl_function_body、dcl_function_table、dcl_interface、
 * fcall）。返回 true 表示已经翻成 TGSI；返回 false 表示记下了失败原因。 */
bool
Shader_tgsi_iface_opcode(struct Shader_xlate *sx,
                         const struct Shader_opcode *opcode);

/* this[i] 操作数：隐藏常量缓冲槽 14 里的指针数据。i 是类实例号（接口声明
 * 顺序、接口内按数组下标递增），可以带相对寄存器。返回 false 表示记下了
 * 失败原因。 */
bool
Shader_tgsi_iface_this_src(struct Shader_xlate *sx,
                           const struct Shader_operand *operand,
                           struct ureg_src *reg);

/* 翻译收尾调一次：函数表列出的每个函数体都要有 label，缺 label 时回错写
 * 函数表号、调用点与函数体号。 */
void
Shader_tgsi_iface_end(struct Shader_xlate *sx);

/* 释放接口翻译状态与它挂着的列表；主翻译函数返回前调一次。 */
void
Shader_tgsi_iface_release(struct Shader_xlate *sx);

/* 把 CAL 的修补与 BGNSUB 的标号登记开放给其他翻译文件；接口的 fcall 与
 * label 也走这两张表。 */
void
Shader_tgsi_add_call(struct Shader_xlate *sx, unsigned d3d_label,
                     unsigned tgsi_label_token);
void
Shader_tgsi_add_label(struct Shader_xlate *sx, unsigned d3d_label,
                      unsigned tgsi_insn_no);

/* 接口的隐藏常量缓冲槽。应用只能用 0～13
 *（SDK 头 d3d11.h 的 D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT），
 * 槽 15 已给 rasterizer（ShaderParse.h 的 D3D10UMD_RASTER_CB_SLOT），所以接口
 * 用 14。布局见 rk3588gpu-win/docs/d3d11/sm5/interfaces/design.md。 */
#define D3D10UMD_IFACE_CB_SLOT 14

/* 外壳正在补丁阶段（分叉或合并）：o# 是补丁常量与细分因子，不是控制点
 * 输出。其它阶段恒为假。 */
bool
Shader_tgsi_hs_in_patch_phase(const struct Shader_xlate *sx);

/* 每条指令进翻译之前调一次：上一条阶段标记挂起的分叉或合并阶段在这里按
 * 一个实例打开。实例数声明自己会把阶段按声明的个数打开，所以跳过它。 */
void
Shader_tgsi_hs_before_opcode(struct Shader_xlate *sx, D3D10_SB_OPCODE_TYPE type);

/* 返回 true 表示这条外壳指令已经翻成 TGSI 或记下了原因。 */
bool
Shader_tgsi_hs_opcode(struct Shader_xlate *sx,
                      const struct Shader_opcode *opcode);

/* 外壳的输入、输出声明走这里：语义由 ShaderTGSI.c 按系统值名字算好传进来，
 * 本文件不带 D3D 的系统值表。name 是 D3D 的系统值名字，没有系统值时是
 * D3D10_SB_NAME_UNDEFINED，用来核对同一个寄存器重复声明时的语义。 */
void
Shader_tgsi_hs_dcl_input(struct Shader_xlate *sx,
                         const struct Shader_dst_operand *dst,
                         enum tgsi_semantic semantic,
                         D3D10_SB_NAME name);
void
Shader_tgsi_hs_dcl_output(struct Shader_xlate *sx,
                          const struct Shader_dst_operand *dst);

/* 合并阶段与域读一个细分因子（dcl_input_siv vpc#.x, 因子系统值）。与外壳
 * 写因子同一张补丁常量映射表，落到 TESSOUTER/TESSINNER 的一个元素。 */
void
Shader_tgsi_hs_dcl_input_siv(struct Shader_xlate *sx,
                             const struct Shader_dst_operand *dst,
                             D3D10_SB_NAME name);

/* 翻译结束时调一次：外壳收掉最后一个补丁阶段、没有控制点阶段时补隐式
 * 直通；域把三个细分声明换算成 TES_* 属性。 */
void
Shader_tgsi_hs_end(struct Shader_xlate *sx);

/* 补丁阶段的细分因子输出（dcl_output_siv 带十二个因子系统值之一），记进
 * 补丁常量映射表。 */
void
Shader_tgsi_hs_dcl_output_siv(struct Shader_xlate *sx,
                              const struct Shader_dst_operand *dst,
                              D3D10_SB_NAME name);

/* dcl_indexrange：外壳补丁阶段的 o# 与 vpc# 上的范围，登记给带下标的
 * 补丁常量读写。 */
void
Shader_tgsi_hs_dcl_index_range(struct Shader_xlate *sx,
                               const struct Shader_opcode *opcode);

/* 外壳补丁阶段的 o# 写：目的换成临时寄存器（已带写掩码），指令收尾时
 * 按补丁常量映射表搬到细分因子与补丁常量的 TGSI 输出；带下标的写按
 * dcl_indexrange 的范围展开。返回 false 表示不归这里管。 */
bool
Shader_tgsi_hs_patch_dst(struct Shader_xlate *sx,
                         const struct Shader_dst_operand *operand,
                         unsigned writemask, struct ureg_dst *dst);

/* 编号输入与补丁常量输入的读取：控制点编号（操作数类型 22）、分叉与合并
 * 的实例号（23、24）、补丁常量（27）、输出控制点（26）。前两个落到
 * INVOCATIONID 与阶段实例号，补丁常量查补丁常量映射表（立即数与带下标
 * 的读），输出控制点读控制点阶段的输出数组。 */
struct ureg_src
Shader_tgsi_hs_src_operand(struct Shader_xlate *sx,
                           const struct Shader_src_operand *operand);

/* 每条指令翻完之后调一次：把挂起的补丁常量写搬到各自的输出，交还本条
 * 指令读写补丁常量用的临时寄存器。 */
void
Shader_tgsi_hs_after_opcode(struct Shader_xlate *sx);

/* 相对下标的源操作数；外壳的输出控制点
 * 读也用它取控制点下标。 */
struct ureg_src
Shader_tgsi_relative_src(struct Shader_xlate *sx,
                         const struct Shader_relative_operand *operand);

/* 阶段标记、声明与实例数是 SM5 操作码，但翻译落在 ShaderTGSI_hs.c，主翻译
 * 函数据此决定把它们交给本文件还是 SM5 分派。 */
static inline bool
Shader_tgsi_opcode_is_hs_stage(D3D10_SB_OPCODE_TYPE type)
{
   switch (type) {
   case DX11_SM5_OPCODE_HS_DECLS:
   case DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE:
   case DX11_SM5_OPCODE_HS_FORK_PHASE:
   case DX11_SM5_OPCODE_HS_JOIN_PHASE:
   case DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT:
   case DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT:
   case DX11_SM5_OPCODE_DCL_TESS_DOMAIN:
   case DX11_SM5_OPCODE_DCL_TESS_PARTITIONING:
   case DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE:
   case DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR:
   case DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT:
   case DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT:
      return true;
   default:
      return false;
   }
}

/* 翻译失败的唯一入口：输入翻译不了、继续翻会得到错误着色器时写原因。只记
 * 第一个原因：已有原因时直接返回，不再写日志（后面的失败多半是第一个的后果）。
 * 原因按 printf 格式拼好后交 dx10_shader_fatal（它保存文字的拷贝、写日志并落盘
 * 字节码），整条着色器在翻译结束时作废。 */
void
Shader_tgsi_fatal(const char *function, unsigned line, const char *fmt, ...)
   PRINTFLIKE(3, 4);

#define SHADER_FATAL(reason) \
   Shader_tgsi_fatal(__func__, __LINE__, "%s", reason)
#define SHADER_FATAL_FMT(...) \
   Shader_tgsi_fatal(__func__, __LINE__, __VA_ARGS__)

/* 声明段记下的输入控制点数（dcl_input_control_point_count；外壳与域的声明
 * 走同一处理）。字节码没有这条声明时为 0。 */
unsigned
Shader_tgsi_hs_input_control_points(const struct Shader_xlate *sx);

#endif /* SHADER_TGSI_PRIV_H */
