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
 * ShaderTGSI_hs.c -- 外壳着色器（hs_5_0）与域着色器（ds_5_0）的翻译。
 *
 * D3D 的外壳着色器由一段声明和最多三个阶段组成：控制点阶段、分叉阶段、
 * 合并阶段，前面是 dcl_hs_decls 开始的声明段。TGSI 只有一个外壳程序，所以
 * 这些阶段折进同一个程序：控制点阶段每个调用写自己那一份控制点输出；分叉
 * 与合并阶段（下称补丁阶段）的每个实例写补丁级的输出，实例在调用之间轮流
 * 分配，实例数超过输出控制点个数时一个调用循环跑多个实例。
 *
 * 域着色器没有阶段：它读域坐标（SV_DomainLocation）、按控制点编号读输入
 * 控制点、读补丁常量与细分因子，再把三个细分声明换算成 TGSI 的 TES_* 属性。
 * 这两个阶段共用同一份声明状态（控制点数与三个枚举在两边各声明一次），所以
 * 放在同一个文件里，用 is_hull / is_domain 分开各自的规则。
 *
 * 部分代码移植自 ref/virtio-win-mesa 的 ShaderTGSI.c：
 *   - 补丁阶段收尾 hs_end_patch_phase：；
 *   - 补丁阶段开启 hs_begin_patch_phase：；
 *   - 主翻译函数里四个阶段与实例数声明的处理：；
 *   - 输入控制点的声明：；
 *   - 控制点输出的声明：；
 *   - 编号输入的声明与读取：、:；
 *   - 细分因子输出的名字到分量：、:；
 *   - 域着色器的域坐标输入：、:；
 *   - 域、划分方式、输出拓扑与绕向换算成 TES_* 属性：、:；
 *   - 2 的幂划分在域里按等值间隔：3933。
 * 改写处：
 *   - 补丁常量（外壳补丁阶段的 o#、合并阶段与域的 vpc#）：参考实现按字节码
 *     声明逐种形态落点，这里按 dxbc-spirv 建（寄存器, 分量）映射表，数据取自
 *     DDI 补丁常量签名，见“补丁常量”一节；
 *   - 普通控制点输入输出：代码里的声明不带系统值名字（fxc 只写
 *     dcl_input v[..][..]、dcl_output o..），语义按 DDI 输入、输出签名的
 *     条目配对；
 *   - 隐式直通：参考实现在程序末尾按字节码声明配对，这里按 dxbc-spirv 只用
 *     DDI 输入、输出签名，在第一个补丁阶段之前发出，见
 *     hs_emit_implicit_control_point_passthrough 上方的注释；
 *   - 参考实现在阶段标记处就打开条件块、再由实例数声明替换，这里让阶段
 *     挂起到第一条指令再打开，避免发一个空的条件块和一条多余的屏障；
 *   - 参考实现的 YTTRIUM_WARN 换成本项目的"翻不了时记第一个原因"机制；
 *   - 四边形的两个内部因子（U inside、V inside）按 D3D 下标直接落到
 *     TESSINNER 的 x、y。参考实现落成 y、x，运行在 virgl 上；本项目的消费方
 *     是 src/poly 的微软参考细分器（见 p_tessellator.cpp:80-105 与
 *     tessellation.cl 的 factors[4]、factors[5]），它按 x=U inside、
 *     y=V inside 读，所以这里不跟参考实现换位。
 *
 * 翻译状态是 struct hs_xlate，挂在 Shader_xlate.hs 上：同一次翻译的四个阶段
 * 要共用控制点个数、阶段实例数与当前阶段的状态。Shader_tgsi_hs_begin 在
 * ShaderTGSI.c 建好 ureg 之后分配，翻译结束时由 ShaderTGSI.c 释放。
 * 文档：D11-TESS-DDI
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ShaderTGSI_priv.h"

/* D3D 的补丁：输入、输出控制点各 1～32 个，阶段实例数也在这个范围
 * （SDK 头 d3d11.h）。 */
#define HS_MAX_CONTROL_POINTS 32

/* 补丁常量映射表的一项：一个（寄存器, 分量）落到哪里。 */
enum hs_pc_kind {
   HS_PC_NONE = 0,   /* 不在接口上 */
   HS_PC_PATCH,      /* TGSI_SEMANTIC_PATCH[寄存器] 的第 comp 个分量 */
   HS_PC_OUTER,      /* TESSOUTER 的第 comp 个元素 */
   HS_PC_INNER,      /* TESSINNER 的第 comp 个元素 */
};

struct hs_pc_slot {
   uint8_t kind;     /* enum hs_pc_kind */
   uint8_t comp;
   uint16_t name;    /* 细分因子的系统值，回错原因用 */
};

/* dcl_indexrange 登记的补丁常量范围。output 为真时在外壳补丁阶段的 o# 上，
 * 为假时在 vpc# 上。外壳的范围只在声明它的阶段里有效。 */
struct hs_pc_range {
   bool output;
   unsigned first;
   unsigned count;
   unsigned mask;
};

/* 本条指令挂起的一笔补丁常量写：值在 value，指令收尾时按表搬。indexed 时
 * 下标在 index.x，按 [first, end) 逐个寄存器比较。 */
struct hs_pc_write {
   const struct Shader_dst_operand *operand;
   struct ureg_dst value;
   struct ureg_dst index;
   unsigned mask;
   bool indexed;
   unsigned first;
   unsigned end;
};

/* 一个阶段里补丁常量的范围、一条指令的写与读的个数上限。D3D 一条指令最多
 * 两个目的、三个源；范围个数超过时回错。 */
#define HS_MAX_PC_RANGES 32
#define HS_MAX_PC_WRITES 2
#define HS_MAX_PC_READS 4

struct hs_xlate {
   struct ureg_program *ureg;
   unsigned shader_type;
   bool is_hull;
   bool is_domain;

   /* 声明段读出的补丁形状。域、划分方式与输出拓扑在外壳里决定外壳程序的
    * 属性，在域里决定 TES_* 属性。 */
   unsigned vertices_in;
   unsigned vertices_out;
   bool vertices_in_declared;
   bool vertices_out_declared;
   unsigned domain;
   unsigned partitioning;
   unsigned output_primitive;

   /* 阶段状态。pending：阶段标记已经读到，条件块还没打开；active：条件块
    * 已经打开。loop：实例数超过输出控制点个数，条件块里再套一层循环。 */
   bool control_point_phase_seen;
   bool control_point_barrier_emitted;
   bool implicit_passthrough_done;
   bool phase_pending;
   bool phase_is_join;
   bool phase_active;
   bool phase_loop_active;
   unsigned phase_instance_count;
   /* 阶段条件块的 UIF 标号 token；关闭条件块时（hs_end_patch_phase）修补到
    * 那个 ENDIF，软件屏的 tgsi_exec 靠它跳过条件为假的调用。 */
   unsigned phase_if_label;

   /* 阶段体内的返回。phase_return_seen：子程序之外有阶段内返回（主翻译循环
    * 之前的预扫描给出，Shader_tgsi_hs_set_phase_return），有的话每个阶段体
    * 外面包一个单趟循环。phase_body_loop、cp_body_loop：那两个循环已经打开。
    * return_flag：返回标记，阶段体的循环入口清 0，从 D3D 的 loop/switch 里
    * 跳出时写全 1。flow_depth：阶段体里打开的 D3D loop/switch 层数（if 不算，
    * if 里的 BRK 跳的仍是最近的循环）；flow_return[]：那几层里有没有返回，关
    * 掉一层时用来决定要不要往外传一层跳出。 */
   bool phase_return_seen;
   bool phase_body_loop;
   bool cp_body_loop;
   struct ureg_dst return_flag;
   bool return_flag_declared;
   unsigned flow_depth;
   bool flow_return[D3D10_COMMONSHADER_FLOWCONTROL_NESTING_LIMIT];

   struct ureg_src invocation_id;
   bool invocation_declared;
   struct ureg_dst phase_instance_id;
   bool phase_instance_declared;

   /* 补丁常量的映射表、落点的 TGSI 寄存器、带下标访问的范围与本条指令挂起
    * 的写（见“补丁常量”一节）。控制点输出在 Shader_xlate.outputs[]，与这里
    * 不共用：同一个 D3D 输出下标在控制点阶段与补丁阶段表示不同的东西。 */
   struct hs_pc_slot pc_map[SHADER_MAX_OUTPUTS][4];
   struct ureg_src pc_reg[SHADER_MAX_OUTPUTS];  /* PATCH[寄存器]：外壳输出、域输入 */
   bool pc_reg_declared[SHADER_MAX_OUTPUTS];
   struct hs_pc_range pc_ranges[HS_MAX_PC_RANGES];
   unsigned num_pc_ranges;
   struct hs_pc_write pc_writes[HS_MAX_PC_WRITES];
   unsigned num_pc_writes;
   struct ureg_dst pc_read_temps[HS_MAX_PC_READS];
   unsigned num_pc_read_temps;

   struct ureg_dst tess_outer;
   struct ureg_dst tess_inner;
   bool tess_outer_declared;
   bool tess_inner_declared;

   /* 域着色器读细分因子：TESSOUTER/TESSINNER 在域里是输入。与外壳那一对
    * 输出分开存：同一次翻译只会是其中一边。 */
   struct ureg_src tess_outer_in;
   struct ureg_src tess_inner_in;
   bool tess_outer_in_declared;
   bool tess_inner_in_declared;

   /* 域坐标（SV_DomainLocation）。按需声明一次系统值。 */
   struct ureg_src tess_coord;
   bool tess_coord_declared;

   /* 声明过哪些编号输入。读取只关心值，声明用于核对 D3D 的形状。 */
   bool output_cp_id_declared;
   bool fork_instance_id_declared;
   bool join_instance_id_declared;
   bool prim_id_declared;

   /* 输入控制点寄存器由隐式直通按输入签名声明：后面阶段的 dcl_input 只并入
    * 分量，不再核对系统值名字（签名的名字与字节码声明的写法不必相同）。 */
   bool input_from_signature[SHADER_MAX_INPUTS];

   /* 创建入口传进的 DDI 签名（输入、输出、补丁常量三段，ShaderTGSI.h 的
    * Shader_tgsi_translate_tess）。外壳与域的接口只取这三段：输入、输出两段
    * 驱动控制点的配对与隐式直通（普通控制点输入与输出在字节码里没有系统值
    * 名字，按两段的条目配对）；补丁常量段在翻译开始时建补丁常量的映射表
    * （hs_pc_from_signature），之后的声明只与表核对。没有签名时
    * Shader_tgsi_hs_begin 回错，翻译不开始，所以外壳与域的翻译里它总不为
    * NULL。只在翻译期间有效。 */
   const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *signatures;
};

/* 阶段标记与实例数只属于外壳阶段。其它阶段收到这些操作码说明字节码坏了，
 * 或者解析层漏了一处，不能静默收下。 */
static bool
hs_hull_only(const struct Shader_xlate *sx, const char *name, unsigned opcode)
{
   struct hs_xlate *hs = sx->hs;
   if (hs->is_hull)
      return true;

   SHADER_FATAL_FMT("%s (%u) in a %s shader (type %u): only the hull stage allows it",
                    name, opcode, Shader_tgsi_stage_name(sx->hs->shader_type), hs->shader_type);
   return false;
}

/* 三个细分形状声明（域、划分方式、输出拓扑）与输入控制点数外壳和域各声明
 * 一份，两边都收。 */
static bool
hs_tess_stage_only(const struct Shader_xlate *sx, const char *name, unsigned opcode)
{
   struct hs_xlate *hs = sx->hs;
   if (hs->is_hull || hs->is_domain)
      return true;

   SHADER_FATAL_FMT("%s (%u) in a %s shader (type %u): only the hull and domain "
                    "stages allow it",
                    name, opcode, Shader_tgsi_stage_name(sx->hs->shader_type), hs->shader_type);
   return false;
}

static void
hs_pc_from_signature(struct Shader_xlate *sx);

bool
Shader_tgsi_hs_begin(struct Shader_xlate *sx, unsigned shader_type)
{
   struct hs_xlate *hs = CALLOC_STRUCT(hs_xlate);

   sx->hs = hs;
   if (!hs) {
      SHADER_FATAL_FMT("out of memory for the hull and domain translation "
                       "state (%u bytes)", (unsigned)sizeof(struct hs_xlate));
      return false;
   }
   hs->ureg = sx->ureg;
   hs->shader_type = shader_type;
   hs->is_hull = shader_type == D3D11_SB_HULL_SHADER;
   hs->is_domain = shader_type == D3D11_SB_DOMAIN_SHADER;
   /* 签名的有效性只到本次翻译结束；后面的声明与直通直接读这一份。 */
   hs->signatures = sx->tess_signatures;
   if ((hs->is_hull || hs->is_domain) && !hs->signatures) {
      /* 外壳与域的接口（控制点的语义、补丁常量与细分因子的落点）只取 DDI
       * 三段签名，不从字节码的声明另推一份。建入口总带签名
       * （CreateHullShader / CreateDomainShader 的 pSignatures），走到这里
       * 的是不带签名的翻译入口。 */
      SHADER_FATAL_FMT("%s shader (type %u) translated without the DDI "
                       "tessellation I/O signatures: the input, output and "
                       "patch constant sections are required",
                       Shader_tgsi_stage_name(shader_type), shader_type);
      return false;
   }
   hs_pc_from_signature(sx);
   return !dx10_shader_fatal_reason();
}

/* 翻译收尾读声明段记下的输入控制点数（声明与取值的
 * 约束见 hs_dcl_input_control_point_count）。建入口把它记到着色器对象上
 *（State.h 的 tess_input_cp_count），绘制前的补丁检查读绑着的外壳这份。 */
unsigned
Shader_tgsi_hs_input_control_points(const struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   return hs->vertices_in_declared ? hs->vertices_in : 0u;
}

/* 调用号（SV_OutputControlPointID 一类的值）在 TGSI 里是 INVOCATIONID。
 * 控制点阶段每个调用写自己那一份输出，补丁阶段的实例也从它算起。 */
static struct ureg_src
hs_invocation_id(struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   if (!hs->invocation_declared) {
      hs->invocation_id =
         ureg_DECL_system_value(sx->ureg, TGSI_SEMANTIC_INVOCATIONID, 0);
      hs->invocation_declared = true;
   }

   return hs->invocation_id;
}

/* 外壳程序每个补丁的调用个数：输出控制点数，0 个输出控制点时按 1 个调用。
 * 补丁阶段的实例在这些调用之间轮流分配。规范允许外壳不输出控制点
 *（22.3.19），这时补丁常量函数仍要执行一次；GL 一侧的 tcs_vertices_out 为 0
 * 时的调用个数由驱动定（无参考，按 1 个调用推断：补丁常量函数的实例至少
 * 要有一个调用来跑）。 */
static unsigned
hs_invocations(const struct Shader_xlate *sx)
{
   return MAX2(sx->hs->vertices_out, 1u);
}

/* 补丁阶段：阶段标记读到了、条件块打开之前（pending）与之后（active）
 * 都算。补丁常量与细分因子的声明可以出现在阶段的第一条指令之前。 */
static bool
hs_in_patch_phase(const struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   return hs->phase_pending || hs->phase_active;
}

bool
Shader_tgsi_hs_in_patch_phase(const struct Shader_xlate *sx)
{
   return sx->hs && hs_in_patch_phase(sx);
}

/* 控制点的输入或输出签名段里找寄存器的条目；没有时返回 NULL。补丁常量段
 * 不经这里：它在翻译开始时整段建映射表（hs_pc_from_signature）。条目按寄存器号
 * 线性找（每段最多 32 条）。 */
static const D3D11_1DDIARG_SIGNATURE_ENTRY2 *
hs_sig_entry(const struct Shader_xlate *sx, bool input_section, unsigned reg)
{
   struct hs_xlate *hs = sx->hs;
   const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entries;
   unsigned num, i;

   entries = input_section ? hs->signatures->pInputSignature
                           : hs->signatures->pOutputSignature;
   num = input_section ? hs->signatures->NumInputSignatureEntries
                       : hs->signatures->NumOutputSignatureEntries;
   if (!entries)
      return NULL;
   for (i = 0; i < num; i++) {
      if (entries[i].Register == reg)
         return &entries[i];
   }
   return NULL;
}

/* 签名条目的系统值名字换算成 TGSI 语义。UNDEFINED 是普通控制点（GENERIC），
 * 不是错误。裁剪与剔除距离也是 GENERIC（下标是寄存器号）：外壳读上游另写的
 * GENERIC[#]，外壳的控制点输出把距离寄存器当普通寄存器交给域，域读同号的
 * GENERIC[#]，与几何、像素着色器读距离同一规则（功能规范 4.4.3.2 节：阶段之间
 * 按寄存器号直接对接，ShaderTGSI.c 的 output_mark_mirror）。合并编号的 CLIPDIST
 * 只在光栅化之前的最后一级（域）的输出一侧。 */
static uint
hs_sig_semantic(const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entry)
{
   if (entry->SystemValue == D3D10_SB_NAME_CLIP_DISTANCE ||
       entry->SystemValue == D3D10_SB_NAME_CULL_DISTANCE)
      return TGSI_SEMANTIC_GENERIC;
   return Shader_tgsi_translate_sig_name(entry->SystemValue);
}

/* 控制点输出按签名落成的语义：条目带名字时用它（例如 SV_Position →
 * POSITION，域按同一份签名声明输入，两边的语义对得上）；条目没有或名字是
 * UNDEFINED 时用调用方给的缺省（GENERIC，或隐式直通里输入声明的语义）。 */
static uint
hs_sig_output_semantic(const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entry,
                       uint fallback)
{
   if (!entry)
      return fallback;
   if (entry->SystemValue == D3D10_SB_NAME_UNDEFINED)
      return TGSI_SEMANTIC_GENERIC;
   return hs_sig_semantic(entry);
}

/* 十二个细分因子系统值各落在 TESSOUTER/TESSINNER 的哪一位。
 *
 * D3D 的因子名见 WDK 头 d3d11TokenizedProgramFormat.hpp。NIR 一侧
 * 的排列由本项目的消费方定：src/poly 把 GL 语义的 outer[0..3] 与 inner[0..1]
 * 依次交给微软参考细分器的 Ueq0、Veq0、Ueq1、Veq1、U inside、V inside
 * （p_tessellator.cpp:80-105），细分器再从 factors[0..3] 取 outer、
 * factors[4..5] 取 inner（tessellation.cl 的 poly_tess_tri/quad/isoline_process）。
 * 两边名字一一对应，所以 D3D 的 U inside 落在 TESSINNER.x、V inside 落在
 * TESSINNER.y。三行表：三角 o0..o2 = outer.xyz、o3 = inner.x；四边形
 * o0..o3 = outer.xyzw、o4/o5 = inner.xy；等值线 o0 = outer.x（density）、
 * o1 = outer.y（detail）。这张表也写在 rk3588gpu-win/docs/d3d11/sm5/hull/design.md。 */
static bool
hs_tess_factor_slot(D3D10_SB_NAME name, bool *inner, unsigned *mask)
{
   switch (name) {
   case D3D11_SB_NAME_FINAL_QUAD_U_EQ_0_EDGE_TESSFACTOR:
      *inner = false; *mask = TGSI_WRITEMASK_X; return true;
   case D3D11_SB_NAME_FINAL_QUAD_V_EQ_0_EDGE_TESSFACTOR:
      *inner = false; *mask = TGSI_WRITEMASK_Y; return true;
   case D3D11_SB_NAME_FINAL_QUAD_U_EQ_1_EDGE_TESSFACTOR:
      *inner = false; *mask = TGSI_WRITEMASK_Z; return true;
   case D3D11_SB_NAME_FINAL_QUAD_V_EQ_1_EDGE_TESSFACTOR:
      *inner = false; *mask = TGSI_WRITEMASK_W; return true;
   case D3D11_SB_NAME_FINAL_QUAD_U_INSIDE_TESSFACTOR:
      *inner = true;  *mask = TGSI_WRITEMASK_X; return true;
   case D3D11_SB_NAME_FINAL_QUAD_V_INSIDE_TESSFACTOR:
      *inner = true;  *mask = TGSI_WRITEMASK_Y; return true;
   case D3D11_SB_NAME_FINAL_TRI_U_EQ_0_EDGE_TESSFACTOR:
      *inner = false; *mask = TGSI_WRITEMASK_X; return true;
   case D3D11_SB_NAME_FINAL_TRI_V_EQ_0_EDGE_TESSFACTOR:
      *inner = false; *mask = TGSI_WRITEMASK_Y; return true;
   case D3D11_SB_NAME_FINAL_TRI_W_EQ_0_EDGE_TESSFACTOR:
      *inner = false; *mask = TGSI_WRITEMASK_Z; return true;
   case D3D11_SB_NAME_FINAL_TRI_INSIDE_TESSFACTOR:
      *inner = true;  *mask = TGSI_WRITEMASK_X; return true;
   case D3D11_SB_NAME_FINAL_LINE_DENSITY_TESSFACTOR:
      *inner = false; *mask = TGSI_WRITEMASK_X; return true;
   case D3D11_SB_NAME_FINAL_LINE_DETAIL_TESSFACTOR:
      *inner = false; *mask = TGSI_WRITEMASK_Y; return true;
   default:
      return false;
   }
}

/* 域坐标 SV_DomainLocation 在 TGSI 里是 TESSCOORD 系统值，tgsi_to_nir 落成
 * nir_load_tess_coord。移植自 ref/virtio-win-mesa 的
 * ShaderTGSI.c、:。 */
static struct ureg_src
hs_tess_coord(struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   if (!hs->tess_coord_declared) {
      hs->tess_coord =
         ureg_DECL_system_value(sx->ureg, TGSI_SEMANTIC_TESSCOORD, 0);
      hs->tess_coord_declared = true;
   }

   return hs->tess_coord;
}

/* -------------------------------------------------------------------------
 * 补丁常量：外壳补丁阶段的 o#、外壳合并阶段与域的 vpc#
 *
 * 外壳补丁阶段的输出、合并阶段的 vpc 输入与域的 vpc 输入是同一份接口
 *（功能规范 10.9 节：分叉、合并阶段的输出共用一组寄存器，合并阶段的 vpc 与
 * 分叉阶段的 o# 共用寄存器空间，细分因子也在这个空间里）。这里按参考
 * dxbc-spirv 的做法 [参考: ext-src/dxbc-spirv/dxbc/dxbc_io_map.cpp:
 * 的寄存器规范化、 的签名选择、 的 declareTessFactor]
 * 建一张以（寄存器, 分量）为键的映射表 pc_map：
 *   - 系统值是细分因子的分量落 TESSOUTER 或 TESSINNER 的一个元素（元素号见
 *     hs_tess_factor_slot）；
 *   - 其余分量落 TGSI_SEMANTIC_PATCH[寄存器] 的同名分量。
 * 数据来源只有 DDI 补丁常量签名（pPatchConstantSignature），与 dxbc-spirv 的
 * selectSignature 对补丁常量寄存器只取补丁常量签名相同：签名列出接口上的
 * 全部分量（包括只在后面的阶段才声明、却已在一个 dcl_indexrange 里的寄存器），
 * 字节码的 dcl_output、dcl_input 与 dcl_indexrange 只与表核对，不往表里添。
 * 补丁常量段为空时表是空的，任何补丁常量声明都回错并写出这一段的条数。
 *
 * 写、读、带下标写、带下标读都查这张表：
 *   - 写：目的先换成临时寄存器，指令收尾时（Shader_tgsi_hs_after_opcode）按表
 *     把各分量搬到各自的 TGSI 输出；带下标的写按 dcl_indexrange 的范围逐个
 *     寄存器比较下标后搬。一个寄存器里因子与补丁常量混排时同样逐分量落点，
 *     与 dxbc-spirv 的 handleDclIndexRange（dxbc_io_map.cpp:66-118）生成按分量
 *     分派的存取函数相同。
 *   - 读：分量都落 PATCH 时直接读那个 TGSI 寄存器；只有 .x 是因子时读那个
 *     元素；其余按分量拼进临时寄存器。带下标的读按范围逐个寄存器比较后选。
 * ------------------------------------------------------------------------- */

static const char *
hs_pc_kind_name(unsigned kind)
{
   switch (kind) {
   case HS_PC_PATCH: return "a patch constant";
   case HS_PC_OUTER: return "an edge tessellation factor";
   case HS_PC_INNER: return "an inside tessellation factor";
   default: return "nothing";
   }
}

/* 补丁常量寄存器在回错原因里的写法：外壳补丁阶段写 o#，读与域写 vpc#。 */
static const char *
hs_pc_reg_prefix(bool output)
{
   return output ? "o" : "vpc";
}

/* 一个分量按系统值应落的槽。name 为 UNDEFINED 时是补丁常量。 */
static bool
hs_pc_slot_for(const struct Shader_xlate *sx, bool output, unsigned reg,
               unsigned comp, D3D10_SB_NAME name, struct hs_pc_slot *slot)
{
   bool inner;
   unsigned factor_mask;

   if (name == D3D10_SB_NAME_UNDEFINED) {
      slot->kind = HS_PC_PATCH;
      slot->comp = (uint8_t)comp;
      slot->name = 0;
      return true;
   }

   if (!hs_tess_factor_slot(name, &inner, &factor_mask)) {
      SHADER_FATAL_FMT("%s shader patch constant %s%u.%c with system value %u: it "
                       "is not a tessellation factor",
                       Shader_tgsi_stage_name(sx->hs->shader_type),
                       hs_pc_reg_prefix(output), reg, "xyzw"[comp],
                       (unsigned)name);
      return false;
   }

   slot->kind = inner ? HS_PC_INNER : HS_PC_OUTER;
   slot->comp = (uint8_t)(ffs(factor_mask) - 1);
   slot->name = (uint16_t)name;
   return true;
}

/* 往表里记一个分量。表里已有不同的落点时回错：同一分量不能既是因子又是
 * 补丁常量，也不能是两个不同的因子。 */
static bool
hs_pc_set(struct Shader_xlate *sx, bool output, unsigned reg, unsigned comp,
          const struct hs_pc_slot *slot)
{
   struct hs_xlate *hs = sx->hs;
   struct hs_pc_slot *cur = &hs->pc_map[reg][comp];

   if (cur->kind == HS_PC_NONE) {
      *cur = *slot;
      return true;
   }
   if (cur->kind == slot->kind && cur->comp == slot->comp)
      return true;

   if (output) {
      SHADER_FATAL_FMT("hull shader output o%u.%c is declared both as %s and as %s "
                       "in the same component", reg, "xyzw"[comp],
                       hs_pc_kind_name(cur->kind), hs_pc_kind_name(slot->kind));
   } else {
      SHADER_FATAL_FMT("%s shader patch constant vpc%u.%c is declared twice, first "
                       "as %s (system value %u), then as %s (system value %u)",
                       Shader_tgsi_stage_name(hs->shader_type), reg, "xyzw"[comp],
                       hs_pc_kind_name(cur->kind), cur->name,
                       hs_pc_kind_name(slot->kind), slot->name);
   }
   return false;
}

/* 翻译开始时按 DDI 补丁常量签名建表，这是表的唯一来源。段为空时表是空的
 *（功能规范 12.2.2 节：域只在要读细分因子时才声明对应的 vpc；dxbc-spirv 对
 * 空签名同样仍然翻），声明补丁常量的着色器在 hs_pc_declare 回错。 */
static void
hs_pc_from_signature(struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig = hs->signatures;

   if (!hs->is_hull && !hs->is_domain)
      return;
   if (sig->NumPatchConstantSignatureEntries && !sig->pPatchConstantSignature) {
      SHADER_FATAL_FMT("patch constant signature has %u entries but no entry "
                       "pointer", sig->NumPatchConstantSignatureEntries);
      return;
   }

   for (unsigned e = 0; e < sig->NumPatchConstantSignatureEntries; e++) {
      const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entry =
         &sig->pPatchConstantSignature[e];
      unsigned reg = entry->Register, mask = entry->Mask & 0xf;

      if (reg >= SHADER_MAX_OUTPUTS || !mask) {
         SHADER_FATAL_FMT("patch constant signature entry %u: register %u, mask "
                          "0x%x: registers are 0..%u and the mask must not be "
                          "empty", e, reg, mask, SHADER_MAX_OUTPUTS - 1);
         return;
      }
      if (entry->SystemValue != D3D10_SB_NAME_UNDEFINED &&
          util_bitcount(mask) != 1) {
         SHADER_FATAL_FMT("patch constant signature entry %u: register %u with "
                          "system value %u and mask 0x%x: factors are scalar (.x)",
                          e, reg, (unsigned)entry->SystemValue, mask);
         return;
      }
      for (unsigned c = 0; c < 4; c++) {
         struct hs_pc_slot slot;

         if (!(mask & (1u << c)))
            continue;
         if (!hs_pc_slot_for(sx, hs->is_hull, reg, c,
                             (D3D10_SB_NAME)entry->SystemValue, &slot) ||
             !hs_pc_set(sx, hs->is_hull, reg, c, &slot))
            return;
      }
   }
}

/* 一个分量落点的 TGSI 寄存器（外壳是输出，域是输入），第一次用到时声明。
 * 返回寄存器本身，不带写掩码与分量选择。 */
static struct ureg_src
hs_pc_tgsi_reg(struct Shader_xlate *sx, unsigned reg, unsigned comp)
{
   struct hs_xlate *hs = sx->hs;
   const struct hs_pc_slot *slot = &hs->pc_map[reg][comp];
   struct ureg_program *ureg = sx->ureg;

   switch (slot->kind) {
   case HS_PC_OUTER:
      if (hs->is_hull) {
         if (!hs->tess_outer_declared) {
            hs->tess_outer = ureg_DECL_output(ureg, TGSI_SEMANTIC_TESSOUTER, 0);
            hs->tess_outer_declared = true;
         }
         return ureg_src(hs->tess_outer);
      }
      if (!hs->tess_outer_in_declared) {
         hs->tess_outer_in =
            ureg_DECL_input(ureg, TGSI_SEMANTIC_TESSOUTER, 0, 0, 1);
         hs->tess_outer_in_declared = true;
      }
      return hs->tess_outer_in;
   case HS_PC_INNER:
      if (hs->is_hull) {
         if (!hs->tess_inner_declared) {
            hs->tess_inner = ureg_DECL_output(ureg, TGSI_SEMANTIC_TESSINNER, 0);
            hs->tess_inner_declared = true;
         }
         return ureg_src(hs->tess_inner);
      }
      if (!hs->tess_inner_in_declared) {
         hs->tess_inner_in =
            ureg_DECL_input(ureg, TGSI_SEMANTIC_TESSINNER, 0, 0, 1);
         hs->tess_inner_in_declared = true;
      }
      return hs->tess_inner_in;
   case HS_PC_PATCH:
   default:
      if (!hs->pc_reg_declared[reg]) {
         hs->pc_reg[reg] = hs->is_hull ?
            ureg_src(ureg_DECL_output(ureg, TGSI_SEMANTIC_PATCH, reg)) :
            ureg_DECL_input(ureg, TGSI_SEMANTIC_PATCH, reg, 0, 1);
         hs->pc_reg_declared[reg] = true;
      }
      return hs->pc_reg[reg];
   }
}

/* 补丁常量的声明：外壳补丁阶段的 dcl_output / dcl_output_siv o#、合并阶段与
 * 域的 dcl_input / dcl_input_siv vpc#。每个分量核对与补丁常量签名建的表一致
 *（不往表里添），随后声明落点用到的 TGSI 寄存器。 */
static void
hs_pc_declare(struct Shader_xlate *sx, bool output, unsigned reg, unsigned mask,
              D3D10_SB_NAME name)
{
   struct hs_xlate *hs = sx->hs;

   if (reg >= SHADER_MAX_OUTPUTS) {
      SHADER_FATAL_FMT("%s shader patch constant %s%u is out of range (0..%u)",
                       Shader_tgsi_stage_name(hs->shader_type),
                       hs_pc_reg_prefix(output), reg, SHADER_MAX_OUTPUTS - 1);
      return;
   }
   if (name != D3D10_SB_NAME_UNDEFINED && mask != TGSI_WRITEMASK_X) {
      SHADER_FATAL_FMT("%s shader tessellation factor %s%u declared with mask 0x%x "
                       "and system value %u: factors are scalar (.x)",
                       Shader_tgsi_stage_name(hs->shader_type),
                       hs_pc_reg_prefix(output), reg, mask, (unsigned)name);
      return;
   }

   for (unsigned c = 0; c < 4; c++) {
      struct hs_pc_slot slot;
      const struct hs_pc_slot *cur = &hs->pc_map[reg][c];

      if (!(mask & (1u << c)))
         continue;
      if (!hs_pc_slot_for(sx, output, reg, c, name, &slot))
         return;
      if (cur->kind != slot.kind || cur->comp != slot.comp) {
         SHADER_FATAL_FMT("%s shader declares %s%u.%c as %s (system value %u); "
                          "the patch constant signature has %s there (%u "
                          "entries in that section)",
                          Shader_tgsi_stage_name(hs->shader_type),
                          hs_pc_reg_prefix(output), reg, "xyzw"[c],
                          hs_pc_kind_name(slot.kind), (unsigned)name,
                          hs_pc_kind_name(cur->kind),
                          hs->signatures->NumPatchConstantSignatureEntries);
         return;
      }
      hs_pc_tgsi_reg(sx, reg, c);
   }
}

/* 带下标访问的范围：dcl_indexrange 在外壳补丁阶段的 o# 上（output 为真）或在
 * 合并阶段与域的 vpc# 上。范围只登记寄存器与分量，不改表：范围里的寄存器
 * 落在哪里由补丁常量签名定，签名里没有的分量在带下标的读写里跳过（读出 0）。 */
static void
hs_pc_add_range(struct Shader_xlate *sx, bool output, unsigned first,
                unsigned count, unsigned mask)
{
   struct hs_xlate *hs = sx->hs;
   struct hs_pc_range *range;

   if (hs->num_pc_ranges == HS_MAX_PC_RANGES) {
      SHADER_FATAL_FMT("%s shader declares more than %u dcl_indexrange on patch "
                       "constants in one phase",
                       Shader_tgsi_stage_name(hs->shader_type), HS_MAX_PC_RANGES);
      return;
   }

   range = &hs->pc_ranges[hs->num_pc_ranges++];
   range->output = output;
   range->first = first;
   range->count = count;
   range->mask = mask;
}

/* 包含 base 的范围；没有时返回 NULL。 */
static const struct hs_pc_range *
hs_pc_find_range(const struct Shader_xlate *sx, bool output, unsigned base)
{
   const struct hs_xlate *hs = sx->hs;

   for (unsigned i = 0; i < hs->num_pc_ranges; i++) {
      const struct hs_pc_range *range = &hs->pc_ranges[i];

      if (range->output == output && base >= range->first &&
          base < range->first + range->count)
         return range;
   }
   return NULL;
}

/* 读一个分量的值（标量源）。 */
static struct ureg_src
hs_pc_component_src(struct Shader_xlate *sx, unsigned reg, unsigned comp)
{
   return ureg_scalar(hs_pc_tgsi_reg(sx, reg, comp),
                      sx->hs->pc_map[reg][comp].comp);
}

/* 把 value 的 mask 分量写到 reg 的落点。落 PATCH 的分量合成一条 MOV（分量
 * 不换位），因子逐个分量一条。表里没有的分量跳过（带下标写的范围里可以有
 * 不在接口上的分量）。 */
static void
hs_pc_store(struct Shader_xlate *sx, unsigned reg, unsigned mask,
            struct ureg_src value)
{
   struct hs_xlate *hs = sx->hs;
   struct ureg_program *ureg = sx->ureg;
   unsigned patch_mask = 0;

   for (unsigned c = 0; c < 4; c++) {
      const struct hs_pc_slot *slot = &hs->pc_map[reg][c];

      if (!(mask & (1u << c)) || slot->kind == HS_PC_NONE)
         continue;
      if (slot->kind == HS_PC_PATCH) {
         patch_mask |= 1u << c;
         continue;
      }
      ureg_MOV(ureg, ureg_writemask(ureg_dst(hs_pc_tgsi_reg(sx, reg, c)),
                                    1u << slot->comp),
               ureg_scalar(value, c));
   }
   if (patch_mask) {
      unsigned c = ffs(patch_mask) - 1;

      ureg_MOV(ureg, ureg_writemask(ureg_dst(hs_pc_tgsi_reg(sx, reg, c)),
                                    patch_mask),
               value);
   }
}

/* 外壳补丁阶段的 o# 写：目的换成临时寄存器，指令收尾时按表搬到各自的输出。
 * 带下标的写按 dcl_indexrange 的范围展开。返回 false 表示不归这里管（不在
 * 外壳补丁阶段，或不是 o#）。同一条指令对同一个目的操作数多次取目的时给
 * 同一个临时寄存器。 */
bool
Shader_tgsi_hs_patch_dst(struct Shader_xlate *sx,
                         const struct Shader_dst_operand *operand,
                         unsigned writemask, struct ureg_dst *dst)
{
   struct hs_xlate *hs = sx->hs;
   struct ureg_program *ureg = sx->ureg;
   const struct Shader_operand *op = &operand->base;
   struct hs_pc_write *w;

   if (!hs->is_hull || !hs_in_patch_phase(sx) ||
       op->type != D3D10_SB_OPERAND_TYPE_OUTPUT)
      return false;

   for (unsigned i = 0; i < hs->num_pc_writes; i++) {
      if (hs->pc_writes[i].operand == operand) {
         *dst = ureg_writemask(hs->pc_writes[i].value, writemask);
         return true;
      }
   }

   if (op->index_dim != 1) {
      SHADER_FATAL_FMT("hull shader patch constant output with %u index "
                       "dimensions: o# takes one index", (unsigned)op->index_dim);
      *dst = ureg_DECL_temporary(ureg);
      return true;
   }
   if (hs->num_pc_writes == HS_MAX_PC_WRITES) {
      SHADER_FATAL_FMT("hull shader instruction writes more than %u patch "
                       "constant outputs", HS_MAX_PC_WRITES);
      *dst = ureg_DECL_temporary(ureg);
      return true;
   }

   w = &hs->pc_writes[hs->num_pc_writes];
   memset(w, 0, sizeof *w);
   w->operand = operand;
   w->mask = writemask;

   switch (op->index[0].index_rep) {
   case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
      w->first = op->index[0].imm;
      w->end = w->first + 1;
      if (w->first >= SHADER_MAX_OUTPUTS) {
         SHADER_FATAL_FMT("hull shader patch constant output o%u is out of range "
                          "(0..%u)", w->first, SHADER_MAX_OUTPUTS - 1);
         *dst = ureg_DECL_temporary(ureg);
         return true;
      }
      for (unsigned c = 0; c < 4; c++) {
         if ((writemask & (1u << c)) &&
             hs->pc_map[w->first][c].kind == HS_PC_NONE) {
            SHADER_FATAL_FMT("hull shader writes o%u.%c in a fork or join phase, "
                             "but it is not a declared patch constant or "
                             "tessellation factor", w->first, "xyzw"[c]);
            *dst = ureg_DECL_temporary(ureg);
            return true;
         }
      }
      break;
   case D3D10_SB_OPERAND_INDEX_RELATIVE:
   case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE: {
      unsigned base = op->index[0].index_rep == D3D10_SB_OPERAND_INDEX_RELATIVE ?
                      0 : op->index[0].imm;
      const struct hs_pc_range *range = hs_pc_find_range(sx, true, base);

      if (!range) {
         SHADER_FATAL_FMT("hull shader writes o[r + %u] in a fork or join phase "
                          "without a dcl_indexrange that covers o%u", base, base);
         *dst = ureg_DECL_temporary(ureg);
         return true;
      }
      w->indexed = true;
      w->first = range->first;
      w->end = range->first + range->count;
      /* 下标先快照：同一条指令的另一个目的操作数可能覆盖下标所在的寄存器。 */
      w->index = ureg_DECL_temporary(ureg);
      ureg_UADD(ureg, ureg_writemask(w->index, TGSI_WRITEMASK_X),
                Shader_tgsi_relative_src(sx, &op->index[0].rel),
                ureg_imm1u(ureg, base));
      break;
   }
   default:
      SHADER_FATAL_FMT("hull shader patch constant output with index "
                       "representation %u", (unsigned)op->index[0].index_rep);
      *dst = ureg_DECL_temporary(ureg);
      return true;
   }

   w->value = ureg_DECL_temporary(ureg);
   hs->num_pc_writes++;
   *dst = ureg_writemask(w->value, writemask);
   return true;
}

/* 合并阶段与域的 vpc# 读。返回值由调用方再套 swizzle 与修饰符。 */
static struct ureg_src
hs_pc_read(struct Shader_xlate *sx, const struct Shader_src_operand *operand)
{
   struct hs_xlate *hs = sx->hs;
   struct ureg_program *ureg = sx->ureg;
   const struct Shader_operand *op = &operand->base;
   struct ureg_dst value, pred;
   const struct hs_pc_range *range;
   struct ureg_src index;
   unsigned base, reg, kinds = 0;

   if (hs->is_hull && !hs_in_patch_phase(sx)) {
      SHADER_FATAL_FMT("hull shader reads vpc outside a fork or join phase");
      return ureg_src(ureg_DECL_temporary(ureg));
   }
   if (op->index_dim != 1) {
      SHADER_FATAL_FMT("%s shader patch constant read with index dimension %u: "
                       "vpc# takes one index",
                       Shader_tgsi_stage_name(hs->shader_type),
                       (unsigned)op->index_dim);
      return ureg_src(ureg_DECL_temporary(ureg));
   }
   if (hs->num_pc_read_temps == HS_MAX_PC_READS) {
      SHADER_FATAL_FMT("%s shader instruction reads more than %u patch constant "
                       "operands", Shader_tgsi_stage_name(hs->shader_type),
                       HS_MAX_PC_READS);
      return ureg_src(ureg_DECL_temporary(ureg));
   }

   if (op->index[0].index_rep == D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      reg = op->index[0].imm;
      if (reg >= SHADER_MAX_INPUTS) {
         SHADER_FATAL_FMT("%s shader patch constant vpc%u is out of range (0..%u)",
                          Shader_tgsi_stage_name(hs->shader_type), reg,
                          SHADER_MAX_INPUTS - 1);
         return ureg_src(ureg_DECL_temporary(ureg));
      }
      for (unsigned c = 0; c < 4; c++)
         kinds |= 1u << hs->pc_map[reg][c].kind;
      if (kinds == 1u << HS_PC_NONE) {
         SHADER_FATAL_FMT("%s shader patch constant vpc%u read without dcl_input "
                          "vpc%u", Shader_tgsi_stage_name(hs->shader_type), reg,
                          reg);
         return ureg_src(ureg_DECL_temporary(ureg));
      }
      /* 只有补丁常量：直接读那个 PATCH 寄存器，分量不换位。 */
      if (!(kinds & ((1u << HS_PC_OUTER) | (1u << HS_PC_INNER)))) {
         for (unsigned c = 0; c < 4; c++) {
            if (hs->pc_map[reg][c].kind == HS_PC_PATCH)
               return hs_pc_tgsi_reg(sx, reg, c);
         }
      }
      /* 只有 .x 一个因子：读那个元素，各分量都是它。 */
      if (hs->pc_map[reg][0].kind != HS_PC_PATCH &&
          hs->pc_map[reg][0].kind != HS_PC_NONE &&
          kinds == ((1u << HS_PC_NONE) | (1u << hs->pc_map[reg][0].kind)))
         return hs_pc_component_src(sx, reg, 0);

      value = ureg_DECL_temporary(ureg);
      hs->pc_read_temps[hs->num_pc_read_temps++] = value;
      for (unsigned c = 0; c < 4; c++) {
         ureg_MOV(ureg, ureg_writemask(value, 1u << c),
                  hs->pc_map[reg][c].kind == HS_PC_NONE ?
                     ureg_imm1u(ureg, 0) : hs_pc_component_src(sx, reg, c));
      }
      return ureg_src(value);
   }

   if (op->index[0].index_rep != D3D10_SB_OPERAND_INDEX_RELATIVE &&
       op->index[0].index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE) {
      SHADER_FATAL_FMT("%s shader patch constant read with index representation %u",
                       Shader_tgsi_stage_name(hs->shader_type),
                       (unsigned)op->index[0].index_rep);
      return ureg_src(ureg_DECL_temporary(ureg));
   }

   /* vpc[r + base]：按 dcl_indexrange 的范围逐个寄存器比较下标，选中的寄存器
    * 按分量取值；下标落在范围外时结果为 0。 */
   base = op->index[0].index_rep == D3D10_SB_OPERAND_INDEX_RELATIVE ?
          0 : op->index[0].imm;
   range = hs_pc_find_range(sx, false, base);
   if (!range) {
      SHADER_FATAL_FMT("%s shader reads vpc[r + %u] without a dcl_indexrange that "
                       "covers vpc%u", Shader_tgsi_stage_name(hs->shader_type),
                       base, base);
      return ureg_src(ureg_DECL_temporary(ureg));
   }

   value = ureg_DECL_temporary(ureg);
   hs->pc_read_temps[hs->num_pc_read_temps++] = value;
   pred = ureg_DECL_temporary(ureg);
   ureg_UADD(ureg, ureg_writemask(pred, TGSI_WRITEMASK_Y),
             Shader_tgsi_relative_src(sx, &op->index[0].rel),
             ureg_imm1u(ureg, base));
   index = ureg_scalar(ureg_src(pred), TGSI_SWIZZLE_Y);
   ureg_MOV(ureg, value, ureg_imm1u(ureg, 0));
   for (reg = range->first; reg < range->first + range->count; reg++) {
      ureg_USEQ(ureg, ureg_writemask(pred, TGSI_WRITEMASK_X), index,
                ureg_imm1u(ureg, reg));
      for (unsigned c = 0; c < 4; c++) {
         if (hs->pc_map[reg][c].kind == HS_PC_NONE)
            continue;
         ureg_UCMP(ureg, ureg_writemask(value, 1u << c),
                   ureg_scalar(ureg_src(pred), TGSI_SWIZZLE_X),
                   hs_pc_component_src(sx, reg, c),
                   ureg_scalar(ureg_src(value), c));
      }
   }
   ureg_release_temporary(ureg, pred);
   return ureg_src(value);
}

/* 阶段体的返回与 D3D 循环层的记录：定义在"阶段内的返回"一节（hs_end_patch_phase
 * 之前），这里先用。 */
static void
hs_flow_close(struct Shader_xlate *sx);

/* 一条指令翻完之后调一次：把挂起的补丁常量写搬到各自的输出（带下标的写
 * 逐个寄存器比较下标后搬），交还本条指令的读写临时寄存器。 */
void
Shader_tgsi_hs_after_opcode(struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   struct ureg_program *ureg = sx->ureg;

   for (unsigned i = 0; i < hs->num_pc_writes; i++) {
      struct hs_pc_write *w = &hs->pc_writes[i];
      struct ureg_src value = ureg_src(w->value);

      if (!w->indexed) {
         hs_pc_store(sx, w->first, w->mask, value);
      } else {
         struct ureg_dst pred = ureg_DECL_temporary(ureg);

         for (unsigned reg = w->first; reg < w->end; reg++) {
            unsigned if_label;

            if (!(hs->pc_map[reg][0].kind | hs->pc_map[reg][1].kind |
                  hs->pc_map[reg][2].kind | hs->pc_map[reg][3].kind))
               continue;
            ureg_USEQ(ureg, ureg_writemask(pred, TGSI_WRITEMASK_X),
                      ureg_scalar(ureg_src(w->index), TGSI_SWIZZLE_X),
                      ureg_imm1u(ureg, reg));
            if_label = Shader_tgsi_uif_begin(
               ureg, ureg_scalar(ureg_src(pred), TGSI_SWIZZLE_X));
            hs_pc_store(sx, reg, w->mask, value);
            Shader_tgsi_uif_end(ureg, if_label);
         }
         ureg_release_temporary(ureg, pred);
         ureg_release_temporary(ureg, w->index);
      }
      ureg_release_temporary(ureg, w->value);
   }
   hs->num_pc_writes = 0;

   for (unsigned i = 0; i < hs->num_pc_read_temps; i++)
      ureg_release_temporary(ureg, hs->pc_read_temps[i]);
   hs->num_pc_read_temps = 0;

   /* endloop、endswitch 关掉一层时把里面的返回往外传一层。 */
   if (hs->is_hull)
      hs_flow_close(sx);
}

/* 补丁常量声明的操作数：外壳补丁阶段的 o#，外壳补丁阶段与域的 vpc#，都是
 * 一维立即数下标。没有分量掩码时按四个分量。 */
static void
hs_pc_declare_operand(struct Shader_xlate *sx,
                      const struct Shader_dst_operand *dst, D3D10_SB_NAME name)
{
   struct hs_xlate *hs = sx->hs;
   const struct Shader_operand *op = &dst->base;
   unsigned mask = dst->mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
   bool output = op->type == D3D10_SB_OPERAND_TYPE_OUTPUT;

   if (!output && op->type != D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT) {
      SHADER_FATAL_FMT("%s shader patch constant declaration with operand type %u "
                       "and system value %u: it must be o# or vpc#",
                       Shader_tgsi_stage_name(hs->shader_type),
                       (unsigned)op->type, (unsigned)name);
      return;
   }
   if (output ? !hs->is_hull : !(hs->is_domain || hs->is_hull)) {
      SHADER_FATAL_FMT("patch constant declaration in a %s shader (type %u)",
                       Shader_tgsi_stage_name(hs->shader_type), hs->shader_type);
      return;
   }
   if (hs->is_hull && !hs_in_patch_phase(sx)) {
      SHADER_FATAL_FMT("hull shader declares %s%u outside a fork or join phase: "
                       "patch constants belong to the patch phases",
                       hs_pc_reg_prefix(output),
                       op->index_dim ? op->index[0].imm : 0);
      return;
   }
   if (op->index_dim != 1 ||
       op->index[0].index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
      SHADER_FATAL_FMT("%s shader patch constant declared with index dimension %u "
                       "and representation %u: it takes [register]",
                       Shader_tgsi_stage_name(hs->shader_type),
                       (unsigned)op->index_dim,
                       (unsigned)(op->index_dim ? op->index[0].index_rep : 0));
      return;
   }
   if (!mask)
      mask = name == D3D10_SB_NAME_UNDEFINED ? TGSI_WRITEMASK_XYZW
                                             : TGSI_WRITEMASK_X;

   hs_pc_declare(sx, output, op->index[0].imm, mask, name);
}

/* dcl_input_siv vpc#.x, <因子系统值>：合并阶段与域读一个细分因子。 */
void
Shader_tgsi_hs_dcl_input_siv(struct Shader_xlate *sx,
                             const struct Shader_dst_operand *dst,
                             D3D10_SB_NAME name)
{
   hs_pc_declare_operand(sx, dst, name);
}

/* dcl_output_siv o#.x, <因子系统值>：外壳补丁阶段写一个细分因子。补丁阶段
 * 里其它系统值的输出回错写系统值编号。 */
void
Shader_tgsi_hs_dcl_output_siv(struct Shader_xlate *sx,
                              const struct Shader_dst_operand *dst,
                              D3D10_SB_NAME name)
{
   if (!hs_hull_only(sx, "hull shader tessellation output",
                     (unsigned)D3D10_SB_OPCODE_DCL_OUTPUT_SIV))
      return;
   if (!hs_in_patch_phase(sx)) {
      SHADER_FATAL_FMT("hull shader tessellation factor output with system value %u "
                       "outside a fork or join phase", (unsigned)name);
      return;
   }
   hs_pc_declare_operand(sx, dst, name);
}

/* dcl_indexrange：外壳补丁阶段的 o#、合并阶段与域的 vpc# 上的范围登记给
 * 带下标的读写。控制点的输入输出上的范围由 ShaderTGSI.c 的通用间接寻址
 * 处理（translate_input_indirect 与 ureg_dst_indirect），这里不登记。 */
void
Shader_tgsi_hs_dcl_index_range(struct Shader_xlate *sx,
                               const struct Shader_opcode *opcode)
{
   struct hs_xlate *hs = sx->hs;
   const struct Shader_operand *op = &opcode->dst[0].base;
   unsigned mask = opcode->dst[0].mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
   unsigned first, count;
   bool output;

   if (hs->is_hull && hs_in_patch_phase(sx) &&
       op->type == D3D10_SB_OPERAND_TYPE_OUTPUT)
      output = true;
   else if ((hs->is_hull || hs->is_domain) &&
            op->type == D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT)
      output = false;
   else
      return;

   if (op->index_dim != 1 ||
       op->index[0].index_rep != D3D10_SB_OPERAND_INDEX_IMMEDIATE32 || !mask) {
      SHADER_FATAL_FMT("%s shader dcl_indexrange on %s with index dimension %u, "
                       "representation %u and mask 0x%x: it must name an "
                       "immediate register and at least one component",
                       Shader_tgsi_stage_name(hs->shader_type),
                       output ? "outputs" : "patch constants",
                       (unsigned)op->index_dim,
                       (unsigned)op->index[0].index_rep, mask);
      return;
   }

   first = op->index[0].imm;
   count = opcode->specific.index_range_count;
   if (!count || first >= SHADER_MAX_OUTPUTS ||
       count > SHADER_MAX_OUTPUTS - first) {
      SHADER_FATAL_FMT("%s shader dcl_indexrange start %u with count %u: must be "
                       "1..%u registers", Shader_tgsi_stage_name(hs->shader_type),
                       first, count, SHADER_MAX_OUTPUTS);
      return;
   }

   hs_pc_add_range(sx, output, first, count, mask);
}

/* 编号输入与补丁常量输入的读取。移植自 ref/virtio-win-mesa 的
 * ShaderTGSI.c（编号输入）与 :（补丁常量读先前输出）。 */
struct ureg_src
Shader_tgsi_hs_src_operand(struct Shader_xlate *sx,
                           const struct Shader_src_operand *operand)
{
   struct hs_xlate *hs = sx->hs;
   struct ureg_src reg;

   if (!hs->is_hull && !hs->is_domain) {
      SHADER_FATAL_FMT("%s in a %s shader (type %u): only the hull and domain stages "
                       "allow it", "tessellation input operand", Shader_tgsi_stage_name(sx->hs->shader_type),
                       hs->shader_type);
      return ureg_src(ureg_DECL_temporary(sx->ureg));
   }

   switch (operand->base.type) {
   case D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT_ID:
      if (!hs_hull_only(sx, "vOutputControlPointID", (unsigned)operand->base.type))
         break;
      if (operand->base.index_dim != 0) {
         SHADER_FATAL_FMT("vOutputControlPointID read with index dimension %u: it "
                          "takes no index", (unsigned)operand->base.index_dim);
         break;
      }
      return hs_invocation_id(sx);

   case D3D11_SB_OPERAND_TYPE_INPUT_FORK_INSTANCE_ID:
   case D3D11_SB_OPERAND_TYPE_INPUT_JOIN_INSTANCE_ID:
      if (!hs_hull_only(sx, "vForkInstanceID or vJoinInstanceID",
                        (unsigned)operand->base.type))
         break;
      if (operand->base.index_dim != 0) {
         SHADER_FATAL_FMT("vForkInstanceID or vJoinInstanceID read with index "
                          "dimension %u: it takes no index",
                          (unsigned)operand->base.index_dim);
         break;
      }
      /* 实例号是阶段打开时从调用号起算的临时寄存器，只在补丁阶段里
       * 有意义。 */
      if (!hs->phase_instance_declared || !hs_in_patch_phase(sx)) {
         SHADER_FATAL_FMT("hull shader %s read outside a fork or join phase",
                          operand->base.type ==
                             D3D11_SB_OPERAND_TYPE_INPUT_FORK_INSTANCE_ID ?
                             "vForkInstanceID" : "vJoinInstanceID");
         break;
      }
      return ureg_src(hs->phase_instance_id);

   case D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT: {
      unsigned index;

      if (!hs_hull_only(sx, "hull shader output control point",
                        (unsigned)operand->base.type))
         break;
      if (operand->base.index_dim != 2) {
         SHADER_FATAL_FMT("hull shader output control point read with index "
                          "dimension %u: it takes [control point][register]",
                          (unsigned)operand->base.index_dim);
         break;
      }
      /* 寄存器部分总是立即数（fxc 只对控制点下标出相对寻址）。 */
      if (operand->base.index[1].index_rep !=
          D3D10_SB_OPERAND_INDEX_IMMEDIATE32) {
         SHADER_FATAL_FMT("hull shader output control point read with register index "
                          "representation %u",
                          (unsigned)operand->base.index[1].index_rep);
         break;
      }
      index = operand->base.index[1].imm;
      if (index >= SHADER_MAX_OUTPUTS ||
          sx->outputs[index].reg[0].File == TGSI_FILE_NULL) {
         SHADER_FATAL_FMT("hull shader output control point o%u read without a "
                          "dcl_output in the control point phase", index);
         break;
      }

      reg = ureg_src(sx->outputs[index].reg[0]);
      switch (operand->base.index[0].index_rep) {
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32:
         return ureg_src_dimension(reg, operand->base.index[0].imm);
      case D3D10_SB_OPERAND_INDEX_RELATIVE:
         return ureg_src_dimension_indirect(
            reg,
            Shader_tgsi_relative_src(sx, &operand->base.index[0].rel), 0);
      case D3D10_SB_OPERAND_INDEX_IMMEDIATE32_PLUS_RELATIVE:
         return ureg_src_dimension_indirect(
            reg,
            Shader_tgsi_relative_src(sx, &operand->base.index[0].rel),
            operand->base.index[0].imm);
      default:
         SHADER_FATAL_FMT("hull shader output control point read with control point "
                          "index representation %u",
                          (unsigned)operand->base.index[0].index_rep);
         break;
      }
      break;
   }

   case D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT:
      return hs_pc_read(sx, operand);

   /* 域坐标（SV_DomainLocation）。D3D 用 dcl_input vDomain 声明，读取时按
    * 系统值取数。移植自 ref/virtio-win-mesa 的
    * ShaderTGSI.c。 */
   case D3D11_SB_OPERAND_TYPE_INPUT_DOMAIN_POINT:
      if (!hs->is_domain) {
         SHADER_FATAL_FMT("vDomain read in a %s shader (type %u): only the domain "
                          "stage has it", Shader_tgsi_stage_name(sx->hs->shader_type), hs->shader_type);
         break;
      }
      if (operand->base.index_dim != 0) {
         SHADER_FATAL_FMT("vDomain read with index dimension %u: it takes no index",
                          (unsigned)operand->base.index_dim);
         break;
      }
      return hs_tess_coord(sx);

   default:
      SHADER_FATAL_FMT("%s input operand type %u is not translated", Shader_tgsi_stage_name(sx->hs->shader_type),
                       (unsigned)operand->base.type);
      break;
   }

   return ureg_src(ureg_DECL_temporary(sx->ureg));
}

/* 阶段体内的返回（D3D11 功能规范第 11660～11662 行）：外壳的每个阶段是字节码
 * 里一个独立的程序，阶段里的 ret、retc 只结束本阶段的本实例。四个阶段折进
 * 同一个 TGSI 外壳程序之后，直接发 RET 会让 tgsi_to_nir 把后面的阶段与屏障
 * 变成死代码（nir_jump_return 之后全被删掉），不发则条件块里的 ret 之后的
 * 指令照样执行。
 *
 * 修法是不改结构、只加一层跳转：每个阶段体外面包一个单趟循环
 *（BGNLOOP、返回标记清 0、阶段体、BRK、ENDLOOP），阶段里的返回发成 BRK，跳出
 * 的就是这个循环。TGSI 的 BRK 结束的是最内层的 TGSI 循环或 switch，所以 D3D
 * 的 loop、switch 里的返回要先把返回标记写成全 1，关掉那一层之后再用
 * UIF 返回标记、BRK、ENDIF 往外传一层，直到阶段的单趟循环。参考 dxbc-spirv
 * 把每个阶段建成函数、ret 从函数返回（dxbc/dxbc_converter.cpp:、
 * :），效果相同；这里不照搬函数结构，因为 TGSI 的子程序必须整体排在
 * 主程序之外，而阶段体是一边解析一边发的。
 *
 * 没有阶段内返回的外壳不包循环、不发 BRK，TGSI 与改动前逐条相同；有没有阶段内
 * 返回由主翻译循环之前的预扫描判定（ShaderTGSI.c 的 shader_has_phase_return），
 * 预扫描与这里的翻译用同一份嵌套定义。 */

/* 返回标记：一个按需声明的临时寄存器，只用 .x。 */
static struct ureg_dst
hs_return_flag(struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;

   if (!hs->return_flag_declared) {
      hs->return_flag = ureg_DECL_temporary(sx->ureg);
      hs->return_flag_declared = true;
   }
   return hs->return_flag;
}

/* 阶段体的单趟循环：入口 BGNLOOP 并把返回标记清 0。 */
static void
hs_begin_phase_body(struct Shader_xlate *sx, bool *open)
{
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst flag = hs_return_flag(sx);

   ureg_BGNLOOP(ureg, NULL);
   ureg_MOV(ureg, ureg_writemask(flag, TGSI_WRITEMASK_X), ureg_imm1u(ureg, 0));
   sx->hs->flow_depth = 0;   /* 每个阶段体自己从 0 层算起 */
   *open = true;
}

/* 阶段体的收尾：BRK 是没走返回的那条路，返回的那条各自 BRK 到这里。 */
static void
hs_end_phase_body(struct Shader_xlate *sx, bool *open)
{
   if (!*open)
      return;
   ureg_BRK(sx->ureg);
   ureg_ENDLOOP(sx->ureg, NULL);
   *open = false;
}

/* 阶段体里正在翻译：D3D 的 loop/switch 各算一层，才需要往外传跳出。 */
static bool
hs_in_phase_body(const struct hs_xlate *hs)
{
   return hs->phase_body_loop || hs->cp_body_loop;
}

/* 每条指令进翻译之前调一次（before_opcode 里）。loop 与 switch 各开一层：
 * TGSI 的 BRK 在 tgsi_to_nir 与 tgsi_exec 里都结束最内层的循环或 switch，而
 * switch 在这里被翻成只执行一次的循环（tgsi_to_nir.c 的 TGSI_OPCODE_SWITCH）。 */
static void
hs_flow_open(struct Shader_xlate *sx, D3D10_SB_OPCODE_TYPE type)
{
   struct hs_xlate *hs = sx->hs;

   if (!hs_in_phase_body(hs))
      return;
   if (type != D3D10_SB_OPCODE_LOOP && type != D3D10_SB_OPCODE_SWITCH)
      return;

   if (hs->flow_depth == ARRAY_SIZE(hs->flow_return)) {
      SHADER_FATAL_FMT("hull shader %s nested deeper than %u levels in a phase "
                       "body: the break that carries a return out of it would "
                       "need another level",
                       type == D3D10_SB_OPCODE_SWITCH ? "switch" : "loop",
                       (unsigned)ARRAY_SIZE(hs->flow_return));
      return;
   }
   hs->flow_return[hs->flow_depth++] = false;
}

/* 每条指令翻完之后调一次（after_opcode 里）。endloop、endswitch 关掉一层：
 * 那一层里出现过返回时，紧跟 UIF 返回标记、BRK、ENDIF，把跳出往外面传一层。
 * 最外层的这一条 BRK 跳的就是阶段的单趟循环。 */
static void
hs_flow_close(struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   const struct Shader_opcode *opcode = sx->cur_opcode;
   struct ureg_program *ureg = sx->ureg;
   unsigned if_label;

   if (!opcode || !hs_in_phase_body(hs))
      return;
   if (opcode->type != D3D10_SB_OPCODE_ENDLOOP &&
       opcode->type != D3D10_SB_OPCODE_ENDSWITCH)
      return;
   /* 阶段之外开着的循环（子程序里的）没有计层，这里也不补跳出。 */
   if (hs->flow_depth == 0)
      return;

   hs->flow_depth--;
   if (!hs->flow_return[hs->flow_depth])
      return;

   /* 标记只在阶段体的入口清 0：条件返回没走时它是 0，UIF 跳过这条 BRK。 */
   if_label = Shader_tgsi_uif_begin(
      ureg, ureg_scalar(ureg_src(hs_return_flag(sx)), TGSI_SWIZZLE_X));
   ureg_BRK(ureg);
   Shader_tgsi_uif_end(ureg, if_label);
}

/* 主翻译循环之前的预扫描结果：子程序之外有没有阶段内返回。只有外壳用得上
 *（域只有一个程序，见 ShaderTGSI.c 的 RET 分支）。 */
void
Shader_tgsi_hs_set_phase_return(struct Shader_xlate *sx, bool seen)
{
   struct hs_xlate *hs = sx->hs;

   if (hs)
      hs->phase_return_seen = seen && hs->is_hull;
}

/* 外壳阶段体里的返回。opcode 为空是 ret（无条件返回），否则是 retc，测试值
 * 与现有 RETC 分支同样按 test 取反。调用方已经保证在外壳、不在子程序里。 */
void
Shader_tgsi_hs_phase_return(struct Shader_xlate *sx,
                            const struct Shader_opcode *opcode)
{
   struct hs_xlate *hs = sx->hs;
   struct ureg_program *ureg = sx->ureg;
   unsigned if_label = 0;

   /* 预扫描说没有阶段内返回时，阶段体外面没有单趟循环：这里的 BRK 会落到
    * 阶段之外（tgsi_to_nir 报 BRK outside loop/switch）。两者由同一份嵌套
    * 定义算出，到不了这里；到了就丢掉，与改动前的 TGSI 相同。 */
   if (!hs->is_hull || !hs->phase_return_seen || !hs_in_phase_body(hs))
      return;

   if (opcode) {
      struct ureg_src test =
         Shader_tgsi_translate_src(sx, &opcode->src[0], OF_INT);

      if (opcode->specific.test_boolean == D3D10_SB_INSTRUCTION_TEST_ZERO) {
         struct ureg_dst test_nz = ureg_DECL_temporary(ureg);

         ureg_USEQ(ureg, test_nz, test, ureg_imm1u(ureg, 0));
         if_label = Shader_tgsi_uif_begin(ureg, ureg_src(test_nz));
         ureg_release_temporary(ureg, test_nz);
      } else {
         if_label = Shader_tgsi_uif_begin(ureg, test);
      }
   }

   if (hs->flow_depth > 0) {
      struct ureg_dst flag = hs_return_flag(sx);

      /* 这一层与外面各层都记上：跳出要一层一层传到阶段的单趟循环。 */
      ureg_MOV(ureg, ureg_writemask(flag, TGSI_WRITEMASK_X),
               ureg_imm1u(ureg, 0xffffffffu));
      for (unsigned i = 0; i < hs->flow_depth; i++)
         hs->flow_return[i] = true;
   }
   ureg_BRK(ureg);

   if (opcode)
      Shader_tgsi_uif_end(ureg, if_label);
}

/* 阶段收尾：循环先补上实例号的推进与出口判断，再关条件块，最后发一条屏障
 * 让补丁级输出对后面的阶段可见。移植自 ref/virtio-win-mesa 的
 * ShaderTGSI.c。 */
static void
hs_end_patch_phase(struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   struct ureg_program *ureg = sx->ureg;

   if (!hs->phase_active)
      return;

   /* 阶段体的单趟循环先收掉：实例号的推进与出口判断在它之外（实例循环里），
    * 阶段的返回只结束本实例。 */
   hs_end_phase_body(sx, &hs->phase_body_loop);

   if (hs->phase_loop_active) {
      struct ureg_dst predicate = ureg_DECL_temporary(ureg);
      unsigned if_label;

      /* 下一个实例：实例号加调用个数；到声明的实例数就跳出。 */
      ureg_UADD(ureg, ureg_writemask(hs->phase_instance_id, TGSI_WRITEMASK_X),
                ureg_scalar(ureg_src(hs->phase_instance_id), TGSI_SWIZZLE_X),
                ureg_imm1u(ureg, hs_invocations(sx)));
      ureg_USGE(ureg, ureg_writemask(predicate, TGSI_WRITEMASK_X),
                ureg_scalar(ureg_src(hs->phase_instance_id), TGSI_SWIZZLE_X),
                ureg_imm1u(ureg, hs->phase_instance_count));
      if_label = Shader_tgsi_uif_begin(
         ureg, ureg_scalar(ureg_src(predicate), TGSI_SWIZZLE_X));
      ureg_BRK(ureg);
      Shader_tgsi_uif_end(ureg, if_label);
      ureg_release_temporary(ureg, predicate);

      ureg_ENDLOOP(ureg, NULL);
      hs->phase_loop_active = false;
   }

   /* 阶段条件块关闭。标号由 hs_begin_patch_phase 发 UIF 时留下，指向这个
    * ENDIF：条件为假的调用跳过整个补丁阶段，接着执行后面的 BARRIER。 */
   Shader_tgsi_uif_end(ureg, hs->phase_if_label);
   ureg_BARRIER(ureg);
   hs->phase_active = false;
}

/* 打开一个补丁阶段。实例在调用之间轮流分配：第 invocation 个调用跑
 * 第 invocation、invocation + 输出控制点个数、… 个实例，所以实例号从调用号
 * 起算。实例数不超过控制点个数时每个调用最多一个实例，不需要循环。
 * 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。 */
static void
hs_begin_patch_phase(struct Shader_xlate *sx, unsigned instance_count)
{
   struct hs_xlate *hs = sx->hs;
   struct ureg_program *ureg = sx->ureg;
   struct ureg_dst predicate;

   hs_end_patch_phase(sx);

   if (!hs->vertices_out_declared) {
      SHADER_FATAL_FMT("hull shader %s phase with instance count %u: the output "
                       "control point count must be declared first",
                       hs->phase_is_join ? "join" : "fork", instance_count);
      return;
   }
   if (instance_count < 1 || instance_count > HS_MAX_CONTROL_POINTS) {
      SHADER_FATAL_FMT("hull shader %s phase instance count %u: must be 1..%u",
                       hs->phase_is_join ? "join" : "fork", instance_count,
                       HS_MAX_CONTROL_POINTS);
      return;
   }

   /* dcl_indexrange 只在声明它的阶段里有效；本阶段的范围声明在打开之后
    * 才读到（见 Shader_tgsi_hs_before_opcode），这里清掉上一阶段的。 */
   hs->num_pc_ranges = 0;

   if (!hs->phase_instance_declared) {
      hs->phase_instance_id = ureg_DECL_temporary(ureg);
      hs->phase_instance_declared = true;
   }
   ureg_MOV(ureg, ureg_writemask(hs->phase_instance_id, TGSI_WRITEMASK_X),
            ureg_scalar(hs_invocation_id(sx), TGSI_SWIZZLE_X));

   predicate = ureg_DECL_temporary(ureg);
   ureg_USLT(ureg, ureg_writemask(predicate, TGSI_WRITEMASK_X),
             ureg_scalar(hs_invocation_id(sx), TGSI_SWIZZLE_X),
             ureg_imm1u(ureg, instance_count));
   hs->phase_if_label = Shader_tgsi_uif_begin(
      ureg, ureg_scalar(ureg_src(predicate), TGSI_SWIZZLE_X));
   ureg_release_temporary(ureg, predicate);

   hs->phase_active = true;
   hs->phase_instance_count = instance_count;
   hs->phase_loop_active = instance_count > hs_invocations(sx);
   if (hs->phase_loop_active)
      ureg_BGNLOOP(ureg, NULL);
   /* 阶段体的单趟循环在实例循环之内：一个实例里的返回只结束这个实例。 */
   if (hs->phase_return_seen)
      hs_begin_phase_body(sx, &hs->phase_body_loop);
}

/* 输入控制点寄存器按签名条目声明：语义取条目（SV_Position → POSITION，
 * UNDEFINED 落 GENERIC），与上一级的输出语义同槽。已声明时只并入分量。 */
static void
hs_declare_input_from_sig(struct Shader_xlate *sx,
                          const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entry)
{
   struct hs_xlate *hs = sx->hs;
   unsigned reg = entry->Register;

   if (sx->inputs[reg].declared) {
      sx->inputs[reg].writemask |= entry->Mask & TGSI_WRITEMASK_XYZW;
      return;
   }
   sx->inputs[reg].reg = ureg_DECL_input(
      sx->ureg, hs_sig_output_semantic(entry, TGSI_SEMANTIC_GENERIC), reg, 0, 1);
   sx->inputs[reg].declared = true;
   sx->inputs[reg].writemask = entry->Mask & TGSI_WRITEMASK_XYZW;
   sx->inputs[reg].siv_name = entry->SystemValue;
   hs->input_from_signature[reg] = true;
}

/* 没有控制点阶段时，输出控制点就是输入控制点，由驱动补上直通。按参考
 * dxbc-spirv 的 emitHsControlPointPhasePassthrough [参考: ext-src/dxbc-spirv/
 * dxbc/dxbc_io_map.cpp:] 与它的发出位置 [参考: ext-src/dxbc-spirv/
 * dxbc/dxbc_converter.cpp:] 写：
 *   - 输入、输出控制点数必须相等，否则回错写两个数；
 *   - 只用 DDI 签名：输入签名的条目全部声明成输入控制点，输出签名的条目
 *     全部声明成输出控制点，每个调用按调用号把输出签名的每个条目（寄存器与
 *     分量）从同号输入搬过来。fxc 会把纯直通外壳的控制点阶段整个优化掉，
 *     字节码里连输入声明都不剩，输出控制点的集合只能从输出签名拿；
 *   - 在第一个补丁阶段之前、程序顶层发出，随后发一条屏障，补丁阶段读
 *     输出控制点（vocp）时看得到直通的结果；
 *   - 输出控制点数为 0 时不补直通（规范 22.3.19：外壳可以不输出控制点）。
 * 裁剪与剔除距离的寄存器同样按寄存器搬（输入、输出都是 GENERIC[#]，见
 * hs_sig_semantic）。输出签名为空时没有要搬的条目，什么都不发，也不核控制
 * 点数。 */
static void
hs_emit_implicit_control_point_passthrough(struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig = hs->signatures;
   struct ureg_program *ureg = sx->ureg;
   struct ureg_src invocation;

   hs->implicit_passthrough_done = true;
   if (hs->control_point_phase_seen || !hs->vertices_out ||
       !sig->NumOutputSignatureEntries)
      return;

   if (hs->vertices_in != hs->vertices_out) {
      SHADER_FATAL_FMT("hull shader without a control point phase: the implicit "
                       "passthrough needs as many input control points (%u) as "
                       "output control points (%u)", hs->vertices_in,
                       hs->vertices_out);
      return;
   }

   invocation = hs_invocation_id(sx);

   for (unsigned e = 0; e < sig->NumInputSignatureEntries; e++) {
      const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entry = &sig->pInputSignature[e];

      if (entry->Register >= SHADER_MAX_INPUTS) {
         SHADER_FATAL_FMT("hull shader input signature entry %u: register %u is "
                          "out of range (0..%u)", e, entry->Register,
                          SHADER_MAX_INPUTS - 1);
         return;
      }
      hs_declare_input_from_sig(sx, entry);
   }

   for (unsigned e = 0; e < sig->NumOutputSignatureEntries; e++) {
      const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entry = &sig->pOutputSignature[e];
      unsigned reg = entry->Register;
      unsigned mask = entry->Mask & TGSI_WRITEMASK_XYZW;

      if (!mask)
         continue;
      if (reg >= SHADER_MAX_OUTPUTS) {
         SHADER_FATAL_FMT("hull shader output signature entry %u: register %u is "
                          "out of range (0..%u)", e, reg, SHADER_MAX_OUTPUTS - 1);
         return;
      }
      /* 输入签名没有这个寄存器时按输出条目声明输入：上一级按寄存器号给出
       * 同号的输出。 */
      hs_declare_input_from_sig(sx, entry);
      if (sx->inputs[reg].reg.File != TGSI_FILE_INPUT) {
         SHADER_FATAL_FMT("hull shader input register %u is not a per-control-point "
                          "input register: the implicit control point passthrough "
                          "cannot read it", reg);
         return;
      }
      if (sx->outputs[reg].reg[0].File == TGSI_FILE_NULL) {
         struct ureg_dst output = ureg_DECL_output(
            ureg, hs_sig_output_semantic(entry, TGSI_SEMANTIC_GENERIC), reg);

         for (unsigned c = 0; c < 4; c++)
            sx->outputs[reg].reg[c] = output;
      }
      ureg_MOV(ureg, ureg_writemask(sx->outputs[reg].reg[0], mask),
               ureg_src_dimension_indirect(sx->inputs[reg].reg, invocation, 0));
   }

   /* 直通的输出要先对补丁阶段可见。 */
   ureg_BARRIER(ureg);
   hs->control_point_barrier_emitted = true;
}

static void
hs_dcl_input_control_point_count(struct Shader_xlate *sx,
                                 const struct Shader_opcode *opcode)
{
   struct hs_xlate *hs = sx->hs;
   unsigned count = opcode->specific.dcl_input_control_point_count;

   if (count < 1 || count > HS_MAX_CONTROL_POINTS) {
      SHADER_FATAL_FMT("dcl_input_control_point_count (%u) with count %u: must be "
                       "1..%u", (unsigned)opcode->type, count,
                       HS_MAX_CONTROL_POINTS);
      return;
   }
   if (hs->vertices_in_declared && hs->vertices_in != count) {
      SHADER_FATAL_FMT("dcl_input_control_point_count (%u) declares %u control "
                       "points, an earlier declaration says %u",
                       (unsigned)opcode->type, count, hs->vertices_in);
      return;
   }

   hs->vertices_in = count;
   hs->vertices_in_declared = true;
}

static void
hs_dcl_output_control_point_count(struct Shader_xlate *sx,
                                  const struct Shader_opcode *opcode)
{
   struct hs_xlate *hs = sx->hs;
   unsigned count = opcode->specific.dcl_output_control_point_count;

   /* 规范 22.3.19：输出控制点数 0..32，外壳可以不输出控制点
    * [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:]。 */
   if (count > HS_MAX_CONTROL_POINTS) {
      SHADER_FATAL_FMT("dcl_output_control_point_count (%u) with count %u: must be "
                       "0..%u", (unsigned)opcode->type, count,
                       HS_MAX_CONTROL_POINTS);
      return;
   }
   if (hs->vertices_out_declared && hs->vertices_out != count) {
      SHADER_FATAL_FMT("dcl_output_control_point_count (%u) declares %u control "
                       "points, an earlier declaration says %u",
                       (unsigned)opcode->type, count, hs->vertices_out);
      return;
   }

   hs->vertices_out = count;
   hs->vertices_out_declared = true;
   ureg_property(sx->ureg, TGSI_PROPERTY_TCS_VERTICES_OUT, count);
}

/* 域、划分方式与输出拓扑在 D3D 里由外壳和域各声明一份。外壳这一份换算成
 * 外壳程序的属性，并在翻译末尾按
 * 自己的声明发一份 TES_* 属性；域这一份在翻译末尾发同一组属性（见
 * hs_emit_tes_properties）。真实管线的 ds_5_0 只声明域，划分方式与输出
 * 拓扑只在外壳里声明，所以下游取这两项要看外壳的 NIR。 */
static void
hs_dcl_tess_shape(struct Shader_xlate *sx, const struct Shader_opcode *opcode)
{
   struct hs_xlate *hs = sx->hs;
   unsigned value = 0;

   if (!hs_tess_stage_only(sx, "tessellation shape declaration",
                           (unsigned)opcode->type))
      return;

   switch (opcode->type) {
   case DX11_SM5_OPCODE_DCL_TESS_DOMAIN:
      value = opcode->specific.dcl_tess_domain;
      if (value < 1 || value > 3) {
         SHADER_FATAL_FMT("dcl_tess_domain (%u) with domain %u: must be 1..3 "
                          "(isoline, tri, quad)", (unsigned)opcode->type, value);
         return;
      }
      hs->domain = value;
      break;
   case DX11_SM5_OPCODE_DCL_TESS_PARTITIONING:
      value = opcode->specific.dcl_tess_partitioning;
      if (value < 1 || value > 4) {
         SHADER_FATAL_FMT("dcl_tess_partitioning (%u) with partitioning %u: must be "
                          "1..4 (integer, pow2, fractional odd, fractional even)",
                          (unsigned)opcode->type, value);
         return;
      }
      hs->partitioning = value;
      /* 2 的幂划分不在外壳里改因子：D3D11 的固定功能细分器把它当作整数划分
       * （Microsoft 参考细分器 src/gallium/auxiliary/tessellator/
       * tessellator.cpp 的 TessellateTriDomain/TessellateQuadDomain：
       * "pow2 or integer, round to next int (hw doesn't care about pow2
       * distinction)"），WARP 的产出点数与整数划分相同。域里按等值间隔，
       * 见 hs_emit_tes_properties。因此不设
       * TGSI_PROPERTY_TCS_TESS_FACTOR_ROUND_TO_POW2。 */
      break;
   case DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE:
      value = opcode->specific.dcl_tess_output_primitive;
      if (value < 1 || value > 4) {
         SHADER_FATAL_FMT("dcl_tess_output_primitive (%u) with primitive %u: must be "
                          "1..4 (point, line, triangle cw, triangle ccw)",
                          (unsigned)opcode->type, value);
         return;
      }
      hs->output_primitive = value;
      break;
   default:
      SHADER_FATAL_FMT("tessellation shape declaration %u is not handled",
                       (unsigned)opcode->type);
      break;
   }
}

/* 三个细分声明换算成 TES_* 属性。移植自 ref/virtio-win-mesa 的
 * ShaderTGSI.c（emit_tessellation_properties）。
 *
 * 外壳与域各声明一份，两边各按自己的声明发：hull 为真时是外壳的翻译末尾，
 * 只为声明过的项发属性；为假时是域，行为与移植前逐点相同。
 *
 * 域这一项必须有：tgsi_to_nir 对 TES_SPACING 与 TES_PRIM_MODE 都是逐个属性
 * 查表，属性缺省是 0，域 0 会被它判成非法（"invalid tessellation primitive
 * 0"）。真实 ds_5_0 只声明域这一项，划分方式按 D3D 的缺省（整数划分）发
 * 等值间隔；输出拓扑没声明时不写 point mode 与绕向，由域自己决定。 */
static void
hs_emit_tes_properties(struct Shader_xlate *sx, bool hull)
{
   struct hs_xlate *hs = sx->hs;
   struct ureg_program *ureg = sx->ureg;

   switch (hs->domain) {
   case D3D11_SB_TESSELLATOR_DOMAIN_ISOLINE:
      ureg_property(ureg, TGSI_PROPERTY_TES_PRIM_MODE, MESA_PRIM_LINES);
      break;
   case D3D11_SB_TESSELLATOR_DOMAIN_TRI:
      ureg_property(ureg, TGSI_PROPERTY_TES_PRIM_MODE, MESA_PRIM_TRIANGLES);
      break;
   case D3D11_SB_TESSELLATOR_DOMAIN_QUAD:
      ureg_property(ureg, TGSI_PROPERTY_TES_PRIM_MODE, MESA_PRIM_QUADS);
      break;
   default:
      break;
   }

   switch (hs->partitioning) {
   case D3D11_SB_TESSELLATOR_PARTITIONING_INTEGER:
      ureg_property(ureg, TGSI_PROPERTY_TES_SPACING,
                    PIPE_TESS_SPACING_EQUAL);
      break;
   case D3D11_SB_TESSELLATOR_PARTITIONING_POW2:
      /* D3D11 细分器把 2 的幂划分当作整数划分（见 hs_dcl_tess_shape），
       * 所以按等值间隔。 */
      ureg_property(ureg, TGSI_PROPERTY_TES_SPACING,
                    PIPE_TESS_SPACING_EQUAL);
      break;
   case D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD:
      ureg_property(ureg, TGSI_PROPERTY_TES_SPACING,
                    PIPE_TESS_SPACING_FRACTIONAL_ODD);
      break;
   case D3D11_SB_TESSELLATOR_PARTITIONING_FRACTIONAL_EVEN:
      ureg_property(ureg, TGSI_PROPERTY_TES_SPACING,
                    PIPE_TESS_SPACING_FRACTIONAL_EVEN);
      break;
   default:
      /* 域没声明时按 D3D 的缺省发等值间隔：不能留给 tgsi_to_nir，它把属性
       * 0 当成"奇分数间隔"。外壳没声明时不发，NIR 保持未指定，参数换算按
       * 域取缺省。 */
      if (!hull) {
         ureg_property(ureg, TGSI_PROPERTY_TES_SPACING,
                       PIPE_TESS_SPACING_EQUAL);
      }
      break;
   }

   switch (hs->output_primitive) {
   case D3D11_SB_TESSELLATOR_OUTPUT_POINT:
      ureg_property(ureg, TGSI_PROPERTY_TES_POINT_MODE, 1);
      break;
   case D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CW:
      ureg_property(ureg, TGSI_PROPERTY_TES_VERTEX_ORDER_CW, 1);
      break;
   case D3D11_SB_TESSELLATOR_OUTPUT_TRIANGLE_CCW:
      ureg_property(ureg, TGSI_PROPERTY_TES_VERTEX_ORDER_CW, 0);
      break;
   default:
      /* 等值线输出（2）：TGSI 没有对应的属性，细分器按域自己决定。 */
      break;
   }
}

void
Shader_tgsi_hs_before_opcode(struct Shader_xlate *sx, D3D10_SB_OPCODE_TYPE type)
{
   struct hs_xlate *hs = sx->hs;
   if (!hs->is_hull)
      return;

   /* 实例数声明必须是阶段里的第一条指令（D3D 的指令格式），它自己按声明的
    * 个数打开阶段。 */
   if (hs->phase_pending &&
       type != DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT &&
       type != DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT) {
      hs->phase_pending = false;
      hs_begin_patch_phase(sx, 1);
   }

   /* 阶段的单趟循环打开之后才计 D3D 的 loop/switch 层（顺序要在上面之后：
    * 阶段的第一条指令可能就是一个 loop）。 */
   hs_flow_open(sx, type);
}

bool
Shader_tgsi_hs_opcode(struct Shader_xlate *sx,
                      const struct Shader_opcode *opcode)
{
   struct hs_xlate *hs = sx->hs;
   if (!hs_tess_stage_only(sx, "tessellation stage declaration",
                           (unsigned)opcode->type))
      return false;

   switch (opcode->type) {
   case DX11_SM5_OPCODE_HS_DECLS:
      /* 声明段的开始只是一个标记，声明本身按操作码逐个声明。 */
      break;

   case DX11_SM5_OPCODE_HS_CONTROL_POINT_PHASE:
      if (!hs_hull_only(sx, "hull shader control point phase",
                        (unsigned)opcode->type))
         break;
      if (hs->phase_active || hs->phase_pending) {
         SHADER_FATAL_FMT("hull shader control point phase after a fork or join "
                          "phase");
         break;
      }
      if (hs->control_point_phase_seen) {
         SHADER_FATAL_FMT("hull shader has more than one control point phase");
         break;
      }
      hs->control_point_phase_seen = true;
      /* 控制点阶段体同样包一个单趟循环：一个调用的返回不结束别的调用，也不
       * 影响后面的阶段。它在控制点屏障之前（fork/join 分支）或翻译末尾
       * （Shader_tgsi_hs_end）收。 */
      if (hs->phase_return_seen)
         hs_begin_phase_body(sx, &hs->cp_body_loop);
      break;

   case DX11_SM5_OPCODE_HS_FORK_PHASE:
   case DX11_SM5_OPCODE_HS_JOIN_PHASE: {
      bool join = opcode->type == DX11_SM5_OPCODE_HS_JOIN_PHASE;

      if (!hs_hull_only(sx, join ? "hull shader join phase" :
                               "hull shader fork phase",
                        (unsigned)opcode->type))
         break;

      hs_end_patch_phase(sx);

      /* 控制点阶段的输出要先对补丁阶段可见。没有控制点阶段时在第一个补丁
       * 阶段之前补隐式直通，它自己发屏障。 */
      if (!hs->control_point_phase_seen && !hs->implicit_passthrough_done) {
         if (!hs->vertices_out_declared) {
            SHADER_FATAL_FMT("hull shader without a control point phase must "
                             "declare dcl_output_control_point_count before its "
                             "first fork or join phase");
            break;
         }
         hs_emit_implicit_control_point_passthrough(sx);
      }
      if (hs->control_point_phase_seen && !hs->control_point_barrier_emitted) {
         /* 控制点阶段体在屏障之前收尾：屏障不属于任何阶段。 */
         hs_end_phase_body(sx, &hs->cp_body_loop);
         ureg_BARRIER(sx->ureg);
         hs->control_point_barrier_emitted = true;
      }

      hs->phase_pending = true;
      hs->phase_is_join = join;
      break;
   }

   case DX11_SM5_OPCODE_DCL_INPUT_CONTROL_POINT_COUNT:
      /* 域也声明输入控制点数：它是对外壳输出控制点数的复核，域自己按控制点
       * 编号读输入。 */
      hs_dcl_input_control_point_count(sx, opcode);
      break;
   case DX11_SM5_OPCODE_DCL_OUTPUT_CONTROL_POINT_COUNT:
      if (!hs_hull_only(sx, "dcl_output_control_point_count",
                        (unsigned)opcode->type))
         break;
      hs_dcl_output_control_point_count(sx, opcode);
      break;
   case DX11_SM5_OPCODE_DCL_TESS_DOMAIN:
   case DX11_SM5_OPCODE_DCL_TESS_PARTITIONING:
   case DX11_SM5_OPCODE_DCL_TESS_OUTPUT_PRIMITIVE:
      hs_dcl_tess_shape(sx, opcode);
      break;

   case DX11_SM5_OPCODE_DCL_HS_MAX_TESSFACTOR:
      if (!hs_hull_only(sx, "dcl_hs_max_tessfactor", (unsigned)opcode->type))
         break;
      /* 上限由写细分因子时夹（tgsi_to_nir 读这个属性）。D3D 的上限是 64，
       * 属性里按浮点位形原样放。 */
      ureg_property(sx->ureg, TGSI_PROPERTY_TCS_TESS_FACTOR_MAX,
                    opcode->specific.dcl_hs_max_tessfactor_bits);
      break;

   case DX11_SM5_OPCODE_DCL_HS_FORK_PHASE_INSTANCE_COUNT:
   case DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT:
      if (!hs_hull_only(sx, "hull shader phase instance count",
                        (unsigned)opcode->type))
         break;
      if (!hs->phase_pending) {
         SHADER_FATAL_FMT("hull shader %s phase instance count %u: it must be the "
                          "first instruction of a fork or join phase",
                          hs->phase_active ? "fork or join" : "patch",
                          opcode->specific.dcl_hs_phase_instance_count);
         break;
      }
      if (hs->phase_is_join !=
          (opcode->type == DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT)) {
         SHADER_FATAL_FMT("hull shader %s phase instance count declared inside a %s "
                          "phase",
                          opcode->type == DX11_SM5_OPCODE_DCL_HS_JOIN_PHASE_INSTANCE_COUNT ?
                          "join" : "fork",
                          hs->phase_is_join ? "join" : "fork");
         break;
      }
      hs->phase_pending = false;
      hs_begin_patch_phase(sx, opcode->specific.dcl_hs_phase_instance_count);
      break;

   default:
      SHADER_FATAL_FMT("%s stage opcode %u is not handled", Shader_tgsi_stage_name(sx->hs->shader_type),
                       (unsigned)opcode->type);
      break;
   }

   return !dx10_shader_fatal_reason();
}

void
Shader_tgsi_hs_dcl_input(struct Shader_xlate *sx,
                         const struct Shader_dst_operand *dst,
                         enum tgsi_semantic semantic,
                         D3D10_SB_NAME name)
{
   struct hs_xlate *hs = sx->hs;
   unsigned mask = dst->mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
   unsigned index;

   if (!hs->is_hull && !hs->is_domain) {
      SHADER_FATAL_FMT("tessellation input declaration in a %s shader",
                       Shader_tgsi_stage_name(sx->hs->shader_type));
      return;
   }

   switch (dst->base.type) {
   case D3D10_SB_OPERAND_TYPE_INPUT:
   case D3D11_SB_OPERAND_TYPE_INPUT_CONTROL_POINT:
      /* 外壳与域都按 [控制点][寄存器] 声明输入控制点。 */
      break;

   /* 控制点编号与阶段实例号没有寄存器，落到 TGSI 的
    * 系统值与阶段临时寄存器（读取见 Shader_tgsi_hs_src_operand）。
    * 移植自 ref/virtio-win-mesa 的 ShaderTGSI.c。 */
   case D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT_ID:
      if (!hs_hull_only(sx, "vOutputControlPointID", (unsigned)dst->base.type))
         return;
      if (dst->base.index_dim != 0) {
         SHADER_FATAL_FMT("vOutputControlPointID declared with index dimension %u: it "
                          "takes no index", (unsigned)dst->base.index_dim);
         return;
      }
      hs->output_cp_id_declared = true;
      (void)hs_invocation_id(sx);
      return;

   case D3D11_SB_OPERAND_TYPE_INPUT_FORK_INSTANCE_ID:
   case D3D11_SB_OPERAND_TYPE_INPUT_JOIN_INSTANCE_ID:
      if (!hs_hull_only(sx, "vForkInstanceID or vJoinInstanceID",
                        (unsigned)dst->base.type))
         return;
      if (dst->base.index_dim != 0) {
         SHADER_FATAL_FMT("vForkInstanceID or vJoinInstanceID declared with index "
                          "dimension %u: it takes no index",
                          (unsigned)dst->base.index_dim);
         return;
      }
      if (dst->base.type == D3D11_SB_OPERAND_TYPE_INPUT_FORK_INSTANCE_ID)
         hs->fork_instance_id_declared = true;
      else
         hs->join_instance_id_declared = true;
      return;

   /* vPrim 在 TGSI 里是 PRIMID 系统值。 */
   case D3D10_SB_OPERAND_TYPE_INPUT_PRIMITIVEID:
      if (dst->base.index_dim != 0) {
         SHADER_FATAL_FMT("vPrim declared with index dimension %u: it takes no index",
                          (unsigned)dst->base.index_dim);
         return;
      }
      if (ureg_src_is_undef(sx->prim_id))
         sx->prim_id =
            ureg_DECL_system_value(sx->ureg, TGSI_SEMANTIC_PRIMID, 0);
      hs->prim_id_declared = true;
      return;

   /* 补丁常量输入 vpc#：外壳的合并阶段读分叉阶段写出的补丁常量与细分因子
    *（同一寄存器空间），域读外壳写出的补丁级输出。两者都查补丁常量映射表，
    * 见“补丁常量”一节。 */
   case D3D11_SB_OPERAND_TYPE_INPUT_PATCH_CONSTANT:
      hs_pc_declare_operand(sx, dst, D3D10_SB_NAME_UNDEFINED);
      return;

   /* 域坐标 vDomain：只声明，读取走系统值（Shader_tgsi_hs_src_operand）。 */
   case D3D11_SB_OPERAND_TYPE_INPUT_DOMAIN_POINT:
      if (!hs->is_domain) {
         SHADER_FATAL_FMT("vDomain declared in a %s shader (type %u): only the domain "
                          "stage has it", Shader_tgsi_stage_name(sx->hs->shader_type), hs->shader_type);
         return;
      }
      if (dst->base.index_dim != 0) {
         SHADER_FATAL_FMT("vDomain declared with index dimension %u: it takes no index",
                          (unsigned)dst->base.index_dim);
         return;
      }
      (void)hs_tess_coord(sx);
      return;

   /* 读输出控制点（vocp[控制点][寄存器]）的声明只核对形状：值来自控制点
    * 阶段写出的输出控制点，不在输入命名空间里另建变量。读取翻成带控制点
    * 下标的 TGSI 输出源，由 tgsi_to_nir 落成输出变量数组上的一层下标，再
    * 经 poly 的改写读外壳输出缓冲（逐顶点输出区）。 */
   case D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT:
      if (!hs_hull_only(sx, "hull shader output control point",
                        (unsigned)dst->base.type))
         return;
      if (dst->base.index_dim != 2) {
         SHADER_FATAL_FMT("hull shader output control point declared with index "
                          "dimension %u: it takes [control point][register]",
                          (unsigned)dst->base.index_dim);
         return;
      }
      /* vocp 是控制点阶段写出的输出控制点（HLSL 的 OutputPatch），个数与
       * dcl_output_control_point_count 核对；输入控制点数可以不同（例如 3 个
       * 输入点扩成 16 个输出点）。dxbc-spirv 的 dxbc_io_map.cpp 同样按输出
       * 控制点数给这个数组定长。 */
      if (hs->vertices_out_declared &&
          dst->base.index[0].imm != hs->vertices_out) {
         SHADER_FATAL_FMT("hull shader output control point declared for %u control "
                          "points, dcl_output_control_point_count says %u",
                          dst->base.index[0].imm, hs->vertices_out);
      }
      return;

   default:
      SHADER_FATAL_FMT("%s input declaration with operand type %u is not translated "
                       "yet", Shader_tgsi_stage_name(sx->hs->shader_type), (unsigned)dst->base.type);
      return;
   }

   if (dst->base.index_dim != 2) {
      SHADER_FATAL_FMT("%s input register declared with index dimension %u: a control "
                       "point input takes [control point][register]",
                       Shader_tgsi_stage_name(sx->hs->shader_type), (unsigned)dst->base.index_dim);
      return;
   }

   if (hs->vertices_in_declared &&
       dst->base.index[0].imm != hs->vertices_in) {
      SHADER_FATAL_FMT("%s input register declared for %u control points, "
                       "dcl_input_control_point_count says %u", Shader_tgsi_stage_name(sx->hs->shader_type),
                       dst->base.index[0].imm, hs->vertices_in);
      return;
   }

   index = dst->base.index[1].imm;
   if (index >= SHADER_MAX_INPUTS) {
      SHADER_FATAL_FMT("%s input register v[%u][%u] is out of range", Shader_tgsi_stage_name(sx->hs->shader_type),
                       dst->base.index[0].imm, index);
      return;
   }

   if (!mask)
      mask = TGSI_WRITEMASK_XYZW;

   /* dcl_input_siv 带裁剪或剔除距离的控制点输入是普通的 GENERIC[#] 输入，读
    * 上游同号寄存器（hs_sig_semantic）。寄存器里的其余分量可以另由不带名字的
    * dcl_input 声明，两条按同一个寄存器合并，名字按 UNDEFINED 记。 */
   if (name == D3D10_SB_NAME_CLIP_DISTANCE ||
       name == D3D10_SB_NAME_CULL_DISTANCE) {
      name = D3D10_SB_NAME_UNDEFINED;
      semantic = TGSI_SEMANTIC_GENERIC;
   }

   if (sx->inputs[index].declared) {
      /* 同一寄存器在后面的阶段再声明一次是扩大用到的分量，不是另一个
       * 寄存器：控制点内容不变，把用到的分量并起来就行。隐式直通按签名
       * 声明的寄存器不核对系统值名字。 */
      if (!hs->input_from_signature[index] &&
          sx->inputs[index].siv_name != name) {
         SHADER_FATAL_FMT("%s input register %u is declared twice with different "
                          "system values (%u and %u)", Shader_tgsi_stage_name(sx->hs->shader_type), index,
                          sx->inputs[index].siv_name, (unsigned)name);
         return;
      }
      if (sx->inputs[index].reg.File != TGSI_FILE_INPUT) {
         SHADER_FATAL_FMT("%s input register %u is not a per-control-point input "
                          "register", Shader_tgsi_stage_name(sx->hs->shader_type), index);
         return;
      }
      sx->inputs[index].writemask |= mask;
      return;
   }

   /* 普通控制点输入（代码里没有系统值名字，fxc 的
    * dcl_input v[cp][reg]）按 DDI 的输入签名配对语义：条目带名字时用它，
    * 条目没有或名字是 UNDEFINED 时保持 GENERIC。dcl_input_siv 的名字在
    * 代码里，语义仍由声明决定；外壳与域同路（域的输入签名就是外壳输出
    * 签名那一份接口）。 */
   if (name == D3D10_SB_NAME_UNDEFINED) {
      const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entry =
         hs_sig_entry(sx, true, index);

      if (entry && entry->SystemValue != D3D10_SB_NAME_UNDEFINED)
         semantic = hs_sig_semantic(entry);
   }

   sx->inputs[index].reg = ureg_DECL_input(
      sx->ureg, semantic, index, 0, 1);
   sx->inputs[index].declared = true;
   sx->inputs[index].writemask = mask;
   sx->inputs[index].siv_name = name;
}

void
Shader_tgsi_hs_dcl_output(struct Shader_xlate *sx,
                          const struct Shader_dst_operand *dst)
{
   struct hs_xlate *hs = sx->hs;
   unsigned mask = dst->mask >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
   struct ureg_dst reg;
   unsigned index, c;

   if (!hs->is_hull) {
      SHADER_FATAL_FMT("hull output declaration in a %s shader", Shader_tgsi_stage_name(sx->hs->shader_type));
      return;
   }

   if (dst->base.type != D3D10_SB_OPERAND_TYPE_OUTPUT &&
       dst->base.type != D3D11_SB_OPERAND_TYPE_OUTPUT_CONTROL_POINT) {
      SHADER_FATAL_FMT("hull shader output declaration with operand type %u is not "
                       "translated yet", (unsigned)dst->base.type);
      return;
   }

   if (dst->base.index_dim != 1) {
      SHADER_FATAL_FMT("hull shader output register declared with index dimension %u: "
                       "a control point output takes [register]",
                       (unsigned)dst->base.index_dim);
      return;
   }

   /* 分叉与合并阶段里的输出是补丁常量，查补丁常量映射表（见“补丁常量”
    * 一节）。 */
   if (hs_in_patch_phase(sx)) {
      hs_pc_declare_operand(sx, dst, D3D10_SB_NAME_UNDEFINED);
      return;
   }

   index = dst->base.index[0].imm;
   if (index >= SHADER_MAX_OUTPUTS) {
      SHADER_FATAL_FMT("hull shader output register o[%u] is out of range", index);
      return;
   }

   if (!mask)
      mask = TGSI_WRITEMASK_XYZW;

   reg = sx->outputs[index].reg[0];
   if (reg.File == TGSI_FILE_NULL) {
      /* 普通控制点输出（代码里没有系统值名字）按 DDI
       * 的输出签名配对语义，条目带名字时用它（例如 SV_Position →
       * POSITION）；条目没有或名字是 UNDEFINED 时保持 GENERIC。 */
      const D3D11_1DDIARG_SIGNATURE_ENTRY2 *entry =
         hs_sig_entry(sx, false, index);
      uint semantic = hs_sig_output_semantic(entry, TGSI_SEMANTIC_GENERIC);

      reg = ureg_DECL_output(sx->ureg, semantic,
                             index);
      for (c = 0; c < 4; c++)
         sx->outputs[index].reg[c] = reg;
   }

   /* 输出只声明一次；后面的同名声明只是把用到的分量说全，寄存器已经
    * 指向同一个 TGSI 输出。 */
}

void
Shader_tgsi_hs_end(struct Shader_xlate *sx)
{
   struct hs_xlate *hs = sx->hs;
   /* 域没有阶段，只有三个细分声明要在翻译末尾换算成 TES_* 属性。 */
   if (hs->is_domain) {
      /* 翻译已经失败时不再发属性：令牌随后丢弃。 */
      if (!dx10_shader_fatal_reason()) {
         /* 域必须声明是哪种域：tgsi_to_nir 的 TES_PRIM_MODE 没有可用的
          * 缺省值，缺了它整条着色器会以 "invalid tessellation primitive 0"
          * 失败，原因不如在这里写清楚。 */
         if (!hs->domain) {
            SHADER_FATAL_FMT("domain shader without dcl_tess_domain (149): the "
                             "tessellation domain must be declared");
            return;
         }
         hs_emit_tes_properties(sx, false);
      }
      return;
   }

   if (!hs->is_hull)
      return;

   /* 翻译已经失败时不再补指令：令牌随后丢弃，补出来的结构也不完整。 */
   if (dx10_shader_fatal_reason()) {
      hs->phase_pending = false;
      hs->phase_active = false;
      return;
   }

   /* 没有补丁阶段的外壳：控制点阶段的单趟循环在这里收（有补丁阶段时已在
    * 控制点屏障之前收掉）。 */
   hs_end_phase_body(sx, &hs->cp_body_loop);

   /* 阶段标记后面没有任何指令（只有标记）：按一个实例打开再收掉，
    * 保证条件块与屏障成对。 */
   if (hs->phase_pending) {
      hs->phase_pending = false;
      hs_begin_patch_phase(sx, 1);
   }

   hs_end_patch_phase(sx);

   /* 没有补丁阶段也没有控制点阶段的外壳：直通在这里补（有补丁阶段时已在
    * 第一个补丁阶段之前发出）。 */
   if (!hs->control_point_phase_seen && !hs->vertices_out_declared) {
      SHADER_FATAL_FMT("hull shader without a control point phase must declare "
                       "dcl_output_control_point_count");
      return;
   }
   if (!hs->control_point_phase_seen && !hs->implicit_passthrough_done)
      hs_emit_implicit_control_point_passthrough(sx);

   /* 真实管线的域着色器只声明域，划分方式与输出拓扑只在外壳里声明：
    * 这里按外壳自己的声明发一份 TES_*，下游从外壳的 NIR 取这两项。 */
   hs_emit_tes_properties(sx, true);

   /* 线段输出拓扑（LINE）在三角与四边形域上画不出来：细分器只按域决定出点、
    * 出线还是出三角形（src/poly/cl/tessellator.h），这两种域没有线段输出，
    * hs_emit_tes_properties 也把 LINE 落成“两位都是假”（default 分支丢掉它），
    * 绘制一侧随后按三角形画。
    * 要写出原因：写阶段、字段（输出拓扑）与取值
    * （域类型）。同一原因限频（d3d10umd_log_slot：前 3 次全写，之后按详细开关
    * 每 60 / 1024 次一行），序号是这条原因的计数。 */
   if (hs->output_primitive == D3D11_SB_TESSELLATOR_OUTPUT_LINE &&
       (hs->domain == D3D11_SB_TESSELLATOR_DOMAIN_TRI ||
        hs->domain == D3D11_SB_TESSELLATOR_DOMAIN_QUAD)) {
      static unsigned line_out_cnt = 0;

      if (d3d10umd_log_slot(&line_out_cnt)) {
         DebugPrintf("hull shader: output primitive=%u (line) on "
                     "domain=%u (%s): this domain has no line output, the "
                     "patch is drawn as triangles (count=%u of this kind)\n",
                     hs->output_primitive, hs->domain,
                     hs->domain == D3D11_SB_TESSELLATOR_DOMAIN_TRI ? "tri"
                                                                  : "quad",
                     line_out_cnt);
      }
   }
}
