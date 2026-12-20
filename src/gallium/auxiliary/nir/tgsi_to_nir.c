/*
 * Copyright © 2014-2015 Broadcom
 * Copyright (C) 2014 Rob Clark <robclark@freedesktop.org>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */
/*
 * tgsi_to_nir.c -- TGSI 到 NIR 的翻译。
 * 部分代码移植自 virtio-win-mesa 的 tgsi_to_nir.c：屏障、图像与
 * 缓冲声明、RESQ、原子、组内共享内存、两个细分因子属性，以及声明（输入与
 * 输出变量）、细分因子的上限与取 2 的幂、外壳与域的补丁变量。每段注释写
 * 来源行号。
 */

#include "c11/threads.h"
#include "util/blob.h"
#include "util/u_debug.h"
#include "util/disk_cache.h"
#include "util/u_memory.h"
#include "util/perf/cpu_trace.h"
#include "util/ralloc.h"
#include "pipe/p_screen.h"

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_control_flow.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_builtin_builder.h"
#include "compiler/nir/nir_serialize.h"
#include "compiler/shader_enums.h"

#include "tgsi_to_nir.h"
#include "tgsi/tgsi_parse.h"
#include "tgsi/tgsi_dump.h"
#include "tgsi/tgsi_info.h"
#include "tgsi/tgsi_scan.h"
#include "tgsi/tgsi_strings.h"
#include "tgsi/tgsi_from_mesa.h"

#define SWIZ(X, Y, Z, W) (unsigned[4]){      \
      TGSI_SWIZZLE_##X,                      \
      TGSI_SWIZZLE_##Y,                      \
      TGSI_SWIZZLE_##Z,                      \
      TGSI_SWIZZLE_##W,                      \
   }

struct ttn_reg_info {
   /** nir register handle containing this TGSI index. */
   nir_def *reg;
   nir_variable *var;
   /** Offset (in vec4s) from the start of var for this TGSI index. */
   int offset;
   /* 输出寄存器属于一个带 ArrayID 的 TGSI 数组声明：相对下标的写落在这个
    * 数组的寄存器（或变量）里。不属于数组的输出各是一个独立的寄存器，相对
    * 下标的写改为在候选输出上逐个条件写，见 ttn_store_output_candidates()。 */
   bool array;
};

/* TGSI 的 SWITCH/CASE/DEFAULT/ENDSWITCH。
 *
 * NIR 没有 switch 结构，因此 TGSI 的 switch 翻译成只执行一次的 NIR 循环
 * （"合成循环"）：循环体按顺序排列全部 CASE/DEFAULT 分支（TGSI 的贯穿执行
 * 因此自然成立）；BRK 是普通的 nir_jump_break（d3d10umd 已把 BREAKC 展开成
 * UIF+BRK+ENDIF）；ENDSWITCH 以无条件的 nir_jump_break 退出循环。
 *
 * 每个分支由 if(entered_k) 保护，entered_k 是 SSA 表达式
 * entered_{k-1} || (selector == case_k)，entered 的初值为假。DEFAULT 分支用
 * !(全部 case 匹配结果的或) 代替比较，且其后的链继续，因此位于 switch 中间的
 * DEFAULT 也符合 TGSI 规范。各分支不需要可变状态。
 *
 * 这里不跟踪 TGSI 的 IF/ENDIF（它们严格嵌套在一个分支体内），但跟踪
 * BGNLOOP/ENDLOOP 帧：switch 内的 CONT 属于 switch 外的循环，二者之间的
 * switch 必须先逐层退出（见 ttn_emit_instruction() 中 CONT 与 ENDSWITCH 的处理）。
 *
 * 帧栈必须容纳 D3D 允许的嵌套深度：流程控制最多嵌套
 * D3D10_COMMONSHADER_FLOWCONTROL_NESTING_LIMIT = 64 层（d3d10umddi.h），因此
 * 合法的着色器不会触发"嵌套过深"的拒绝。
 */
#define TTN_MAX_BLOCK_NESTING 64

enum ttn_block_kind {
   TTN_BLOCK_LOOP,
   TTN_BLOCK_SWITCH,
};

struct ttn_block_frame {
   enum ttn_block_kind kind;

   /* TTN_BLOCK_SWITCH */
   uint32_t *case_values;
   unsigned num_cases;
   unsigned next_case;

   /** 一个 CASE/DEFAULT 分支已打开：它的 if() 还需要弹出。 */
   bool arm_open;

   /* 本结构内的 TGSI CONT 指向结构外的循环时置位：本结构必须逐层退出；
    * 对循环之上最外层的 switch，在其循环弹出之后重新发出 continue（与普通的
    * break 或贯穿退出由 ttn_cont_flag() 寄存器区分）。
    */
   bool cont_unwind;
   bool cont_continue;

   /** Selector: SWITCH source, channel X. */
   nir_def *sel;

   /** "An arm has been entered at or before this point" chain. */
   nir_def *entered;

   /** 全部 case 的 (selector == case_value) 之或，供 DEFAULT 使用。 */
   nir_def *any_match;
};

/* TGSI 子程序。
 *
 * 前端把 D3D 的 label 翻成 BGNSUB/ENDSUB，把 call 与 callc 翻成 CAL（callc
 * 的条件块里放一条 CAL）。CAL 的 Label 与 tgsi_exec 的语义一致，是目标
 * BGNSUB 的指令号 [参考: mesa/src/mesa-26.0.8/src/gallium/auxiliary/tgsi/tgsi_exec.c]。
 *
 * 每个子程序体建一个 NIR 函数，调用处发 nir_call，解析完用
 * nir_lower_returns 与 nir_inline_functions 内联。NIR 的寄存器（decl_reg）
 * 不能跨函数引用，所以有子程序时 D3D 的 r#、o#、aL 改用着色器级变量：
 * 子程序与主程序体看到的是同一份，内联后由 nir_lower_global_vars_to_local
 * 与 nir_lower_vars_to_ssa 落回一个函数。
 *
 * D3D 不允许递归，只把调用嵌套限到 32（D3D10_COMMONSHADER_SUBROUTINE_NESTING_LIMIT，
 * [SDK: um/d3d10umddi.h]），所以先按调用图查环，有环回错；CAL 的目标
 * 没有对应的 BGNSUB 也回错。
 */
struct ttn_subroutine {
   /** CAL 的 Label 值，也就是 BGNSUB 的指令号。 */
   unsigned label;
   nir_function *func;
   nir_function_impl *impl;
};

struct ttn_sub_call {
   /** 发出这条 CAL 的子程序下标；~0u 表示主程序体。 */
   unsigned caller;
   unsigned target_label;
   /** 解析后的子程序下标；~0u 表示没有定义。 */
   unsigned target;
};

struct ttn_compile {
   union tgsi_full_token *token;
   nir_builder build;
   struct tgsi_shader_info *scan;

   struct ttn_reg_info *output_regs;
   struct ttn_reg_info *temp_regs;
   nir_def **imm_defs;

   unsigned num_samp_types;
   nir_alu_type *samp_types;
   unsigned *sview_targets; /* TGSI_TEXTURE_* from DCL SVIEW, for SAMPLE* */

   nir_def *addr_reg;

   nir_variable **inputs;
   nir_variable **outputs;
   nir_variable *samplers[PIPE_MAX_SAMPLERS];
   /* SAMPLE*-style texturing: separate texture (SVIEW) and sampler (SAMP) */
   nir_variable *sview_vars[PIPE_MAX_SHADER_SAMPLER_VIEWS];
   nir_variable *bare_samplers[PIPE_MAX_SAMPLERS];
   nir_variable *images[PIPE_MAX_SHADER_IMAGES];
   nir_variable *ssbo[PIPE_MAX_SHADER_BUFFERS];
   uint32_t ubo_sizes[PIPE_MAX_CONSTANT_BUFFERS];

   unsigned num_samplers;
   /* 相对下标的采样视图与采样器能落到的槽数，见 ttn_mark_indirect_slots()。 */
   unsigned indirect_sview_slots;
   unsigned indirect_sampler_slots;
   /* 顶点着色器输入寄存器的个数上限：PIPE_MAX_ATTRIBS，有屏时与屏报的
    * max_inputs 取小。 */
   unsigned vs_max_inputs;
   unsigned num_images;
   unsigned num_msaa_images;

   nir_variable *input_var_face;
   nir_variable *input_var_position;
   nir_variable *input_var_point;
   nir_variable *clipdist;

   /* How many TGSI_FILE_IMMEDIATE vec4s have been parsed so far. */
   unsigned next_imm;

   /* 全部立即数组成的 vec4 数组，在第一次间接读取立即数时创建
    * （见 ttn_imm_array()）。
    */
   nir_variable *imm_array;

   bool cap_face_is_sysval;
   bool cap_position_is_sysval;
   bool cap_point_is_sysval;
   bool cap_samplers_as_deref;
   bool cap_integers;
   bool cap_tg4_component_in_swizzle;
   /* rk3588gpu-win：驱动原生给的片元位置像素中心，取自
    * pipe_caps 的 fs_coord_pixel_center_integer 与
    * fs_coord_pixel_center_half_integer；用法见 ttn_frag_coord_center()。
    */
   bool cap_pixel_center_integer;
   bool cap_pixel_center_half_integer;

   /* 第一个"输入不支持"的原因（字符串字面量）。
    * 一旦设置，解析即停止，tgsi_to_nir() 返回 NULL，而不是以 abort() 结束进程；
    * 见 ttn_fail()。
    * 需要带上取值或语义名的原因写在 fail_msg 里，fail
    * 指向它；见 ttn_failf()。
    */
   const char *fail;
   char fail_msg[160];

   /* TGSI SWITCH/BGNLOOP 的嵌套状态；最内层的结构是
    * blocks[num_blocks - 1]。
    */
   struct ttn_block_frame blocks[TTN_MAX_BLOCK_NESTING];
   unsigned num_blocks;

   /* switch 内的 CONT 要继续外层循环时为 1；首次使用时创建
    * （并初始化为 0）。
    */
   nir_def *cont_flag;

   /* 主解析上下文，供 ttn_scan_switch() 从正在发出的 SWITCH 预扫描到
    * 对应的 ENDSWITCH。
    */
   struct tgsi_parse_context *parser;

   /* TGSI 子程序；见 struct ttn_subroutine。 */
   struct ttn_subroutine *subs;
   struct ttn_sub_call *sub_calls;
   unsigned num_subs;
   unsigned num_sub_calls;
   /** 解析到第几个 BGNSUB（与预扫描的顺序一致）。 */
   unsigned next_sub;
   /** 正在解析的子程序；NULL 表示主程序体。 */
   struct ttn_subroutine *cur_sub;
   /** 主程序体的构建器，进出子程序体时保存与恢复。 */
   nir_builder main_build;
   bool main_build_saved;
   /** 主程序体的 CONT 记号（见 ttn_cont_flag()）；子程序体各有各的。 */
   nir_def *main_cont_flag;
   /** 这个 TGSI 有子程序：寄存器改用着色器级变量，见 ttn_reg_var()。 */
   bool has_subs;
   /** has_subs 时的 aL；它与子程序共享同一份。 */
   nir_variable *addr_var;
};

/* 本线程最近一次 tgsi_to_nir() / tgsi_to_nir_noscreen() 的失败原因；那一次
 * 成功时为 NULL。原因写在编译上下文里，上下文在返回前释放，所以复制到这里。
 * 每个线程一份：多个线程同时建着色器时原因不串，入口先清空，成功的翻译之后
 * 不会读到上一个着色器的原因。 */
static thread_local const char *ttn_last_error;
static thread_local char ttn_last_error_msg[160];

const char *
tgsi_to_nir_last_error(void)
{
   return ttn_last_error;
}

#define ttn_fail(c, msg) \
   do { if (!(c)->fail) (c)->fail = (msg); } while (0)

/* 拒绝时带上对象与取值：写进编译上下文里的缓冲区。 */
#define ttn_failf(c, ...) \
   do { \
      if (!(c)->fail) { \
         snprintf((c)->fail_msg, sizeof((c)->fail_msg), __VA_ARGS__); \
         (c)->fail = (c)->fail_msg; \
      } \
   } while (0)

/* 回错原因里的语义名；越界的语义号给 "?"，号本身另行写出。 */
static const char *
ttn_semantic_name(unsigned name)
{
   return name < TGSI_SEMANTIC_COUNT ? tgsi_semantic_names[name] : "?";
}

#define ttn_swizzle(b, src, x, y, z, w) \
   nir_swizzle(b, src, SWIZ(x, y, z, w), 4)
#define ttn_channel(b, src, swiz) \
   nir_channel(b, src, TGSI_SWIZZLE_##swiz)

/* 有子程序时寄存器改用着色器级变量。
 *
 * NIR 的寄存器是函数级的：decl_reg 的声明在某个函数的第一个块里，别的函数
 * 用 load_reg/store_reg 引用它会破坏 SSA 的作用域。D3D 的 r#、o#、aL 在
 * 整个着色器调用里是同一份，子程序与主程序体共用，所以改用
 * nir_var_shader_temp 变量。长度至少 1，让现有的数组偏移路径
 * （ttn_array_deref()）不必区分标量寄存器。
 */
static nir_variable *
ttn_reg_var(struct ttn_compile *c, const char *prefix, unsigned index,
            unsigned length)
{
   nir_shader *shader = c->build.shader;

   return nir_variable_create(shader, nir_var_shader_temp,
                              glsl_array_type(glsl_vec4_type(),
                                              MAX2(length, 1), 0),
                              ralloc_asprintf(shader, "%s_%u", prefix,
                                              index));
}

static int
ttn_find_sub(struct ttn_compile *c, unsigned label)
{
   for (unsigned i = 0; i < c->num_subs; i++) {
      if (c->subs[i].label == label)
         return (int)i;
   }
   return -1;
}

/* 按调用图查环。D3D 禁止递归，内联遇到它会无限展开。
 * 三色迭代（显式栈，避免按子程序个数递归）：
 *   0 = 未访问，1 = 在栈上，2 = 查完。
 * 指向"在栈上"的节点就是环。
 */
static bool
ttn_subs_recursive(struct ttn_compile *c, unsigned *cycle_label)
{
   const unsigned n = c->num_subs;
   unsigned *state = rzalloc_array(c, unsigned, MAX2(n, 1));
   unsigned *next = rzalloc_array(c, unsigned, MAX2(n, 1));
   unsigned *stack = rzalloc_array(c, unsigned, MAX2(n, 1));
   bool cycle = false;

   for (unsigned s = 0; s < n && !cycle; s++) {
      unsigned sp = 0;

      if (state[s])
         continue;

      state[s] = 1;
      stack[sp++] = s;
      while (sp > 0 && !cycle) {
         unsigned v = stack[sp - 1];
         bool pushed = false;

         for (unsigned i = next[v]; i < c->num_sub_calls; i++) {
            const struct ttn_sub_call *call = &c->sub_calls[i];

            if (call->caller != v)
               continue;

            next[v] = i + 1;
            if (state[call->target] == 1) {
               *cycle_label = c->subs[call->target].label;
               cycle = true;
               break;
            }
            if (state[call->target] == 0) {
               state[call->target] = 1;
               stack[sp++] = call->target;
               pushed = true;
               break;
            }
         }
         if (!pushed && !cycle) {
            state[v] = 2;
            sp--;
         }
      }
   }

   return cycle;
}

/* 解析前的预扫描。
 *
 * 调用的目标标号可以指向后面才出现的 BGNSUB（前端总是把子程序体排在主程序
 * 体之后），所以先扫一遍建标号表与调用表：每个 BGNSUB 建一个 NIR 函数，
 * 调用落到哪个函数在这里定下来。调用目标查不到、调用图有环都在这里回错，
 * 原因写标号。
 */
static void
ttn_scan_subroutines(struct ttn_compile *c, const void *tgsi_tokens)
{
   struct tgsi_parse_context parser;
   unsigned nr_subs = 0, nr_calls = 0;
   unsigned cycle_label = 0;
   ASSERTED int ret;

   /* 第一遍只数个数，按个数分配。 */
   ret = tgsi_parse_init(&parser, tgsi_tokens);
   assert(ret == TGSI_PARSE_OK);
   while (!tgsi_parse_end_of_tokens(&parser)) {
      tgsi_parse_token(&parser);

      if (parser.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;

      switch (parser.FullToken.FullInstruction.Instruction.Opcode) {
      case TGSI_OPCODE_BGNSUB:
         nr_subs++;
         break;
      case TGSI_OPCODE_CAL:
         nr_calls++;
         break;
      default:
         break;
      }
   }
   tgsi_parse_free(&parser);

   if (nr_subs == 0 && nr_calls == 0)
      return;

   c->subs = rzalloc_array(c, struct ttn_subroutine, MAX2(nr_subs, 1));
   c->sub_calls = rzalloc_array(c, struct ttn_sub_call, MAX2(nr_calls, 1));

   /* 第二遍记标号（BGNSUB 的指令号）、发 CAL 的位置，并建 NIR 函数。 */
   {
      unsigned insn_no = 0;
      int cur = -1;

      ret = tgsi_parse_init(&parser, tgsi_tokens);
      assert(ret == TGSI_PARSE_OK);
      while (!tgsi_parse_end_of_tokens(&parser)) {
         struct tgsi_full_instruction *inst;

         tgsi_parse_token(&parser);
         if (parser.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
            continue;

         inst = &parser.FullToken.FullInstruction;
         switch (inst->Instruction.Opcode) {
         case TGSI_OPCODE_BGNSUB: {
            struct ttn_subroutine *sub = &c->subs[c->num_subs];

            sub->label = insn_no;
            sub->func = nir_function_create(
               c->build.shader,
               ralloc_asprintf(c->build.shader, "sub_%u", insn_no));
            sub->impl = nir_function_impl_create(sub->func);
            cur = (int)c->num_subs++;
            break;
         }
         case TGSI_OPCODE_ENDSUB:
            cur = -1;
            break;
         case TGSI_OPCODE_CAL: {
            struct ttn_sub_call *call = &c->sub_calls[c->num_sub_calls++];

            call->caller = cur < 0 ? ~0u : (unsigned)cur;
            call->target = ~0u;
            if (!inst->Instruction.Label) {
               ttn_fail(c, "CAL without a label");
               break;
            }
            call->target_label = inst->Label.Label;
            break;
         }
         default:
            break;
         }
         insn_no++;
      }
      tgsi_parse_free(&parser);
   }

   c->has_subs = c->num_subs > 0;

   if (c->fail)
      return;

   for (unsigned i = 0; i < c->num_sub_calls; i++) {
      struct ttn_sub_call *call = &c->sub_calls[i];
      int target = ttn_find_sub(c, call->target_label);

      if (target < 0) {
         ttn_failf(c, "CAL to label %u, which has no BGNSUB (undefined label)",
                   call->target_label);
         return;
      }
      call->target = (unsigned)target;
   }

   if (ttn_subs_recursive(c, &cycle_label)) {
      ttn_failf(c, "recursive CAL to subroutine label %u: D3D does not allow "
                   "recursion", cycle_label);
   }
}

static gl_varying_slot
tgsi_varying_semantic_to_slot(unsigned semantic, unsigned index)
{
   switch (semantic) {
   case TGSI_SEMANTIC_POSITION:
      return VARYING_SLOT_POS;
   case TGSI_SEMANTIC_COLOR:
      if (index == 0)
         return VARYING_SLOT_COL0;
      else
         return VARYING_SLOT_COL1;
   case TGSI_SEMANTIC_BCOLOR:
      if (index == 0)
         return VARYING_SLOT_BFC0;
      else
         return VARYING_SLOT_BFC1;
   case TGSI_SEMANTIC_FOG:
      return VARYING_SLOT_FOGC;
   case TGSI_SEMANTIC_PSIZE:
      return VARYING_SLOT_PSIZ;
   case TGSI_SEMANTIC_GENERIC:
      assert(index < 32);
      return VARYING_SLOT_VAR0 + index;
   case TGSI_SEMANTIC_FACE:
      return VARYING_SLOT_FACE;
   case TGSI_SEMANTIC_EDGEFLAG:
      return VARYING_SLOT_EDGE;
   case TGSI_SEMANTIC_PRIMID:
      return VARYING_SLOT_PRIMITIVE_ID;
   case TGSI_SEMANTIC_CLIPDIST:
      if (index == 0)
         return VARYING_SLOT_CLIP_DIST0;
      else
         return VARYING_SLOT_CLIP_DIST1;
   case TGSI_SEMANTIC_CLIPVERTEX:
      return VARYING_SLOT_CLIP_VERTEX;
   case TGSI_SEMANTIC_TEXCOORD:
      assert(index < 8);
      return VARYING_SLOT_TEX0 + index;
   case TGSI_SEMANTIC_PCOORD:
      return VARYING_SLOT_PNTC;
   case TGSI_SEMANTIC_VIEWPORT_INDEX:
      return VARYING_SLOT_VIEWPORT;
   case TGSI_SEMANTIC_LAYER:
      return VARYING_SLOT_LAYER;
   case TGSI_SEMANTIC_TESSINNER:
      return VARYING_SLOT_TESS_LEVEL_INNER;
   case TGSI_SEMANTIC_TESSOUTER:
      return VARYING_SLOT_TESS_LEVEL_OUTER;
   /* 外壳与域阶段的补丁常量是补丁级变量，D3D 用
    * SV_TessFactor 之外的通路声明。来源 virtio-win-mesa 的
    * tgsi_to_nir.c。
    */
   case TGSI_SEMANTIC_PATCH:
      assert(index < 32);
      return VARYING_SLOT_PATCH0 + index;
   default:
      /* 不支持的输入；由调用方报告 */
      return VARYING_SLOT_MAX;
   }
}

static enum gl_frag_depth_layout
ttn_get_depth_layout(unsigned tgsi_fs_depth_layout)
{
   switch (tgsi_fs_depth_layout) {
   case TGSI_FS_DEPTH_LAYOUT_NONE:
      return FRAG_DEPTH_LAYOUT_NONE;
   case TGSI_FS_DEPTH_LAYOUT_ANY:
      return FRAG_DEPTH_LAYOUT_ANY;
   case TGSI_FS_DEPTH_LAYOUT_GREATER:
      return FRAG_DEPTH_LAYOUT_GREATER;
   case TGSI_FS_DEPTH_LAYOUT_LESS:
      return FRAG_DEPTH_LAYOUT_LESS;
   case TGSI_FS_DEPTH_LAYOUT_UNCHANGED:
      return FRAG_DEPTH_LAYOUT_UNCHANGED;
   default:
      UNREACHABLE("bad TGSI FS depth layout");
   }
}

static enum glsl_interp_mode
ttn_translate_interp_mode(unsigned tgsi_interp)
{
   switch (tgsi_interp) {
   case TGSI_INTERPOLATE_CONSTANT:
      return INTERP_MODE_FLAT;
   case TGSI_INTERPOLATE_LINEAR:
      return INTERP_MODE_NOPERSPECTIVE;
   case TGSI_INTERPOLATE_PERSPECTIVE:
      return INTERP_MODE_SMOOTH;
   case TGSI_INTERPOLATE_COLOR:
      return INTERP_MODE_NONE;
   default:
      UNREACHABLE("bad TGSI interpolation mode");
   }
}

static void
ttn_emit_declaration(struct ttn_compile *c)
{
   nir_builder *b = &c->build;
   struct tgsi_full_declaration *decl = &c->token->FullDeclaration;
   unsigned array_size = decl->Range.Last - decl->Range.First + 1;
   unsigned file = decl->Declaration.File;
   unsigned i;

   if (file == TGSI_FILE_TEMPORARY) {
      if (decl->Declaration.Array) {
         /* for arrays, we create variables instead of registers: */
         nir_variable *var =
            nir_variable_create(b->shader, nir_var_shader_temp,
                                glsl_array_type(glsl_vec4_type(), array_size, 0),
                                ralloc_asprintf(b->shader, "arr_%d",
                                                decl->Array.ArrayID));

         for (i = 0; i < array_size; i++) {
            /* point all the matching slots to the same var,
             * with appropriate offset set, mostly just so
             * we know what to do when tgsi does a non-indirect
             * access
             */
            c->temp_regs[decl->Range.First + i].reg = NULL;
            c->temp_regs[decl->Range.First + i].var = var;
            c->temp_regs[decl->Range.First + i].offset = i;
         }
      } else if (c->has_subs) {
         /* 子程序与主程序体共用 r#，见 ttn_reg_var()。 */
         for (i = 0; i < array_size; i++) {
            c->temp_regs[decl->Range.First + i].reg = NULL;
            c->temp_regs[decl->Range.First + i].var =
               ttn_reg_var(c, "temp", decl->Range.First + i, 1);
            c->temp_regs[decl->Range.First + i].offset = 0;
         }
      } else {
         for (i = 0; i < array_size; i++) {
            nir_def *reg = nir_decl_reg(b, 4, 32, 0);
            c->temp_regs[decl->Range.First + i].reg = reg;
            c->temp_regs[decl->Range.First + i].var = NULL;
            c->temp_regs[decl->Range.First + i].offset = 0;
         }
      }
   } else if (file == TGSI_FILE_ADDRESS) {
      /* aL 也要跨函数共用，见 ttn_reg_var()。 */
      if (c->has_subs)
         c->addr_var = ttn_reg_var(c, "addr", 0, 1);
      else
         c->addr_reg = nir_decl_reg(b, 4, 32, 0);
   } else if (file == TGSI_FILE_SYSTEM_VALUE) {
      /* Nothing to record for system values. */
   } else if (file == TGSI_FILE_BUFFER) {
      /* Nothing to record for buffers. */
   } else if (file == TGSI_FILE_IMAGE) {
      /* Nothing to record for images. */
   } else if (file == TGSI_FILE_MEMORY) {
      /* 组内共享内存按偏移访问，声明时不建变量
       * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
       */
      /* TGSI 的共享内存声明不带长度（tgsi_declaration 只有 MemType），翻译
       * 一侧不知道声明了多少字节，所以按 D3D 每组共享内存的上限 32768 字节
       * 写进 shared_size；panfrost 的 wls_size 直接取自它。按上限写挡不住
       * 越界：偏移不小于 32768 的访问照样越过本组的共享内存。知道声明总长的
       * 前端可以在翻译之后改写 shared_size，同时须把动态偏移限在总长之内
       * （D3D 规定越界只让本组共享内存的内容未定义，不能写到别的线程组）。 */
      if (decl->Declaration.MemType == TGSI_MEMORY_TYPE_SHARED)
         b->shader->info.shared_size = 32768;
   } else if (file == TGSI_FILE_SAMPLER) {
      /* Nothing to record for samplers. */
   } else if (file == TGSI_FILE_SAMPLER_VIEW) {
      struct tgsi_declaration_sampler_view *sview = &decl->SamplerView;
      nir_alu_type type;

      if (sview->ReturnTypeX != sview->ReturnTypeY ||
          sview->ReturnTypeX != sview->ReturnTypeZ ||
          sview->ReturnTypeX != sview->ReturnTypeW) {
         ttn_failf(c, "SVIEW[%u..%u] declared with mixed return types "
                      "%u/%u/%u/%u", decl->Range.First, decl->Range.Last,
                   sview->ReturnTypeX, sview->ReturnTypeY, sview->ReturnTypeZ,
                   sview->ReturnTypeW);
         return;
      }

      switch (sview->ReturnTypeX) {
      case TGSI_RETURN_TYPE_SINT:
         type = nir_type_int32;
         break;
      case TGSI_RETURN_TYPE_UINT:
         type = nir_type_uint32;
         break;
      case TGSI_RETURN_TYPE_FLOAT:
      default:
         type = nir_type_float32;
         break;
      }

      for (i = 0; i < array_size; i++) {
         c->samp_types[decl->Range.First + i] = type;
         c->sview_targets[decl->Range.First + i] = sview->Resource;
      }
   } else {
      bool is_array = (array_size > 1);

      if (file != TGSI_FILE_INPUT && file != TGSI_FILE_OUTPUT &&
          file != TGSI_FILE_CONSTANT) {
         ttn_failf(c, "declaration of %s[%u..%u] (file %u) is not supported",
                   tgsi_file_name(file), decl->Range.First, decl->Range.Last,
                   file);
         return;
      }

      /* tgsi_varying_semantic_to_slot() 把语义号直接加到槽号上：GENERIC 与
       * PATCH 各 32 个槽，TEXCOORD 8 个；插值方式只有 TGSI_INTERPOLATE_*
       * 几种。超出的声明回错，不越到别的槽上。 */
      if (file != TGSI_FILE_CONSTANT) {
         const unsigned sem = decl->Semantic.Name;
         const unsigned last = decl->Semantic.Index + array_size - 1;
         const unsigned slots =
            sem == TGSI_SEMANTIC_GENERIC || sem == TGSI_SEMANTIC_PATCH ? 32 :
            sem == TGSI_SEMANTIC_TEXCOORD ? 8 : ~0u;

         /* 顶点着色器的输入不按语义落槽，不查。 */
         const bool semantic_used =
            !(file == TGSI_FILE_INPUT &&
              c->scan->processor == MESA_SHADER_VERTEX);

         if (semantic_used && decl->Declaration.Semantic && last >= slots) {
            ttn_failf(c, "%s[%u..%u] declared with semantic %s[%u..%u]: %s has "
                         "%u slots", tgsi_file_name(file), decl->Range.First,
                      decl->Range.Last, ttn_semantic_name(sem),
                      decl->Semantic.Index, last, ttn_semantic_name(sem),
                      slots);
            return;
         }
         if (decl->Interp.Interpolate >= TGSI_INTERPOLATE_COUNT) {
            ttn_failf(c, "%s[%u..%u] declared with interpolation mode %u",
                      tgsi_file_name(file), decl->Range.First,
                      decl->Range.Last, decl->Interp.Interpolate);
            return;
         }
      }

      /* nothing to do for UBOs: */
      if ((file == TGSI_FILE_CONSTANT) && decl->Declaration.Dimension &&
          decl->Dim.Index2D != 0) {
         b->shader->info.num_ubos =
            MAX2(b->shader->info.num_ubos, decl->Dim.Index2D);
         c->ubo_sizes[decl->Dim.Index2D] =
            MAX2(c->ubo_sizes[decl->Dim.Index2D], decl->Range.Last * 16);
         return;
      }

      if ((file == TGSI_FILE_INPUT) || (file == TGSI_FILE_OUTPUT)) {
         is_array = (is_array && decl->Declaration.Array &&
                     (decl->Array.ArrayID != 0));
      }

      for (i = 0; i < array_size; i++) {
         unsigned idx = decl->Range.First + i;
         nir_variable *var = nir_variable_create_zeroed(b->shader);

         var->data.driver_location = idx;

         var->type = glsl_vec4_type();
         if (is_array)
            var->type = glsl_array_type(var->type, array_size, 0);

         switch (file) {
         case TGSI_FILE_INPUT:
            var->data.read_only = true;
            var->data.mode = nir_var_shader_in;
            nir_variable_set_namef(b->shader, var, "in_%d", idx);

            if (c->scan->processor == MESA_SHADER_FRAGMENT) {
               if (decl->Semantic.Name == TGSI_SEMANTIC_FACE) {
                  var->type = glsl_bool_type();
                  if (c->cap_face_is_sysval) {
                     var->data.mode = nir_var_system_value;
                     var->data.location = SYSTEM_VALUE_FRONT_FACE;
                  } else {
                     var->data.location = VARYING_SLOT_FACE;
                  }
                  c->input_var_face = var;
               } else if (decl->Semantic.Name == TGSI_SEMANTIC_POSITION) {
                  if (c->cap_position_is_sysval) {
                     var->data.mode = nir_var_system_value;
                     var->data.location = SYSTEM_VALUE_FRAG_COORD;
                  } else {
                     var->data.location = VARYING_SLOT_POS;
                  }
                  c->input_var_position = var;
               } else if (decl->Semantic.Name == TGSI_SEMANTIC_PCOORD) {
                  if (c->cap_point_is_sysval) {
                     var->data.mode = nir_var_system_value;
                     var->data.location = SYSTEM_VALUE_POINT_COORD;
                  } else {
                     var->data.location = VARYING_SLOT_PNTC;
                  }
                  c->input_var_point = var;
               } else {
                  var->data.location =
                     tgsi_varying_semantic_to_slot(decl->Semantic.Name,
                                                   decl->Semantic.Index);
                  if (var->data.location == VARYING_SLOT_MAX) {
                     ttn_failf(c, "unsupported pixel shader input semantic "
                                  "%s[%u] (%u) on IN[%u]",
                               ttn_semantic_name(decl->Semantic.Name),
                               decl->Semantic.Index, decl->Semantic.Name, idx);
                     return;
                  }
               }
            } else if (c->scan->processor == MESA_SHADER_GEOMETRY) {
               /* 几何着色器的输入 IN[][i] 按顶点组织：是 vertices_in 个 vec4
                * 组成的数组（NIR 要求的数组化 I/O），按 IN[vertex][i] 读取
                * （ttn_gs_input）。d3d10umd 把每个输入寄存器单独声明，因此 TGSI
                * 的输入数组会成为数组的数组：不支持。
                */
               if (is_array || !decl->Declaration.Semantic) {
                  ttn_failf(c, "unsupported geometry shader input declaration "
                               "IN[%u] (array %d, semantic %u): each input "
                               "register needs its own declaration with a "
                               "semantic", idx, is_array,
                            decl->Declaration.Semantic);
                  return;
               }
               var->type = glsl_array_type(glsl_vec4_type(),
                                           b->shader->info.gs.vertices_in, 0);
               var->data.location =
                  tgsi_varying_semantic_to_slot(decl->Semantic.Name,
                                                decl->Semantic.Index);
               if (var->data.location == VARYING_SLOT_MAX) {
                  ttn_failf(c, "unsupported geometry shader input semantic "
                               "%s[%u] (%u) on IN[%u]",
                            ttn_semantic_name(decl->Semantic.Name),
                            decl->Semantic.Index, decl->Semantic.Name, idx);
                  return;
               }
            } else if (c->scan->processor == MESA_SHADER_TESS_CTRL ||
                       c->scan->processor == MESA_SHADER_TESS_EVAL) {
               /* 外壳与域着色器的输入分两种。补丁级
                * （TESSINNER、TESSOUTER、PATCH）是每个补丁一份，细分因子
                * 在 NIR 里是标量数组（外 4、内 2）；其余是每个控制点一份，
                * TGSI 里一个输入寄存器按控制点下标读，NIR 里是控制点数组。
                * D3D 不声明控制点个数，按 NIR 的最大补丁宽度 32 声明。
                * 来源 virtio-win-mesa 的 tgsi_to_nir.c。
                */
               bool patch_input =
                  decl->Semantic.Name == TGSI_SEMANTIC_TESSINNER ||
                  decl->Semantic.Name == TGSI_SEMANTIC_TESSOUTER ||
                  decl->Semantic.Name == TGSI_SEMANTIC_PATCH;

               var->data.patch = patch_input;
               var->data.compact =
                  decl->Semantic.Name == TGSI_SEMANTIC_TESSINNER ||
                  decl->Semantic.Name == TGSI_SEMANTIC_TESSOUTER;
               var->data.location =
                  tgsi_varying_semantic_to_slot(decl->Semantic.Name,
                                                decl->Semantic.Index);
               /* VARYING_SLOT_PATCH0 与
                * VARYING_SLOT_MAX 同值，补丁常量语义不能按哨兵判失败。
                */
               if (var->data.location == VARYING_SLOT_MAX &&
                   decl->Semantic.Name != TGSI_SEMANTIC_PATCH) {
                  ttn_failf(c, "unsupported tessellation input semantic %u/%u",
                            decl->Semantic.Name, decl->Semantic.Index);
                  return;
               }
               if (!patch_input) {
                  var->type = glsl_array_type(glsl_vec4_type(), 32, 0);
               } else if (var->data.location ==
                          VARYING_SLOT_TESS_LEVEL_OUTER) {
                  var->type = glsl_array_type(glsl_float_type(), 4, 0);
               } else if (var->data.location ==
                          VARYING_SLOT_TESS_LEVEL_INNER) {
                  var->type = glsl_array_type(glsl_float_type(), 2, 0);
               }
            } else {
               /* 顶点着色器的输入按寄存器号落到通用属性槽，语义不用。D3D11
                * 有 32 个顶点输入寄存器（D3D11_VS_INPUT_REGISTER_COUNT），
                * gallium 的上限是 PIPE_MAX_ATTRIBS（32）。location 取
                * VERT_ATTRIB_GENERIC0 + 寄存器号，与 spirv_to_nir 对 Vulkan
                * 顶点输入（location 0～31）的取法相同：16 号起越过 GL 的
                * VERT_ATTRIB_GENERIC15，落在 EDGEFLAG 与其后的位上，info 的
                * inputs_read 是 64 位，放得下；驱动取属性号用的是
                * driver_location（= 寄存器号），不按 location 查 GL 的
                * 固定功能属性。屏报的 max_inputs 小于寄存器号时回错。 */
               const unsigned max_inputs =
                  MIN2(c->vs_max_inputs, PIPE_MAX_ATTRIBS);
               if (idx >= max_inputs) {
                  ttn_failf(c, "%s shader input IN[%u] is past the %u vertex "
                               "attributes",
                            _mesa_shader_stage_to_string(c->scan->processor),
                            idx, max_inputs);
                  return;
               }
               var->data.location = VERT_ATTRIB_GENERIC0 + idx;
            }
            var->data.index = 0;
            var->data.interpolation =
               ttn_translate_interp_mode(decl->Interp.Interpolate);
            /* 插值位置记进变量：d3d10umd 对 "linear centroid"（SM 4.0）发出
             * LOC_CENTROID，对 "linear sample"（SM 4.1）发出 LOC_SAMPLE。不记时
             * 每个像素着色器输入都按像素中心插值；只在多重采样目标上有区别。
             */
            /* 位置是系统值（cap_position_is_sysval）时同样记下插值位置：
             * D3D10.1 起位置可以声明成按采样或按质心（D3D11 功能规范 25.2、
             * 16.9.3.2），读位置时由 ttn_frag_position() 按它取值。按采样的
             * 位置要求逐采样执行。 */
            if (c->scan->processor == MESA_SHADER_FRAGMENT &&
                decl->Declaration.Interpolate) {
               var->data.centroid =
                  decl->Interp.Location == TGSI_INTERPOLATE_LOC_CENTROID;
               var->data.sample =
                  decl->Interp.Location == TGSI_INTERPOLATE_LOC_SAMPLE;
               if (var->data.mode == nir_var_system_value &&
                   var->data.location == SYSTEM_VALUE_FRAG_COORD &&
                   var->data.sample)
                  b->shader->info.fs.uses_sample_shading = true;
            }

            c->inputs[idx] = var;

            /* 补丁常量记进 patch_inputs_read，细分因子
             * 与按控制点编号的输入各占一槽，不再按声明范围展开。来源
             * virtio-win-mesa 的 tgsi_to_nir.c。
             */
            if (var->data.patch &&
                var->data.location >= VARYING_SLOT_PATCH0) {
               b->shader->info.patch_inputs_read |=
                  BITFIELD_BIT(var->data.location - VARYING_SLOT_PATCH0);
            } else if (c->scan->processor == MESA_SHADER_TESS_CTRL ||
                       c->scan->processor == MESA_SHADER_TESS_EVAL) {
               b->shader->info.inputs_read |= 1ull << var->data.location;
            } else {
               for (int i = 0; i < array_size; i++)
                  b->shader->info.inputs_read |=
                     1ull << (var->data.location + i);
            }

            break;
         case TGSI_FILE_OUTPUT: {
            int semantic_name = decl->Semantic.Name;
            int semantic_index = decl->Semantic.Index;
            /* 外壳的输出分补丁级与每个控制点一份两种。
             * 补丁级（细分因子与补丁常量）不按控制点编号，控制点输出在 NIR
             * 里是每个控制点一份的数组。来源 virtio-win-mesa 的
             * tgsi_to_nir.c。
             */
            bool patch_output = semantic_name == TGSI_SEMANTIC_TESSINNER ||
                                semantic_name == TGSI_SEMANTIC_TESSOUTER ||
                                semantic_name == TGSI_SEMANTIC_PATCH;
            const bool tcs = c->scan->processor == MESA_SHADER_TESS_CTRL;
            bool tcs_per_vertex_output = tcs && !patch_output;
            bool tcs_vertex_array = false;

            /* 外壳的每一次输出写都直接落成输出变量上的 store_deref（控制点
             * 输出 [调用号][寄存器]，补丁输出直接下标），与 GLSL 到 NIR 的
             * TCS 做法相同：补丁阶段要读别的调用写的输出，经寄存器、收尾才
             * 存的写排在读之后。所以外壳的输出不建寄存器，也不支持 TGSI 的
             * 输出数组声明（D3D10 前端不发 ArrayID）。 */
            if (tcs && is_array) {
               ttn_failf(c, "hull shader output array OUT[%u..%u] (array id %u) "
                            "is not supported", decl->Range.First,
                         decl->Range.Last, decl->Array.ArrayID);
               return;
            }

            /* Since we can't load from outputs in the IR, we make temporaries
             * for the outputs and emit stores to the real outputs at the end of
             * the shader.
             */
            nir_def *reg = NULL;
            nir_variable *reg_var = NULL;
            /* 有子程序时输出寄存器也改用变量（见
             * ttn_reg_var()）：子程序里写的 o# 与主程序体写的是同一份。
             */
            if (tcs) {
               /* 外壳没有输出寄存器，见上。 */
            } else if (c->has_subs) {
               reg_var = ttn_reg_var(c, "out_reg", idx,
                                     is_array ? array_size : 1);
            } else {
               reg = nir_decl_reg(b, 4, 32, is_array ? array_size : 0);
            }

            var->data.mode = nir_var_shader_out;
            nir_variable_set_namef(b->shader, var, "out_%d", idx);
            var->data.index = 0;
            var->data.interpolation =
               ttn_translate_interp_mode(decl->Interp.Interpolate);
            var->data.patch = semantic_name == TGSI_SEMANTIC_TESSINNER ||
                              semantic_name == TGSI_SEMANTIC_TESSOUTER ||
                              semantic_name == TGSI_SEMANTIC_PATCH;
            /* 细分因子在 NIR 里是标量数组，compact 让
             * 按分量打包，与 GL 的 gl_TessLevelOuter/Inner 同形。来源
             * virtio-win-mesa 的 tgsi_to_nir.c。
             */
            var->data.compact = semantic_name == TGSI_SEMANTIC_TESSINNER ||
                                semantic_name == TGSI_SEMANTIC_TESSOUTER;

            if (c->scan->processor == MESA_SHADER_FRAGMENT) {
               switch (semantic_name) {
               case TGSI_SEMANTIC_COLOR: {
                  /* TODO tgsi loses some information, so we cannot
                   * actually differentiate here between DSB and MRT
                   * at this point.  But so far no drivers using tgsi-
                   * to-nir support dual source blend:
                   */
                  bool dual_src_blend = false;
                  if (dual_src_blend && (semantic_index == 1)) {
                     var->data.location = FRAG_RESULT_DATA0;
                     var->data.index = 1;
                  } else {
                     if (c->scan->properties[TGSI_PROPERTY_FS_COLOR0_WRITES_ALL_CBUFS])
                        var->data.location = FRAG_RESULT_COLOR;
                     else
                        var->data.location = FRAG_RESULT_DATA0 + semantic_index;
                  }
                  break;
               }
               case TGSI_SEMANTIC_POSITION:
                  var->data.location = FRAG_RESULT_DEPTH;
                  var->type = glsl_float_type();
                  break;
               case TGSI_SEMANTIC_STENCIL:
                  var->data.location = FRAG_RESULT_STENCIL;
                  var->type = glsl_int_type();
                  break;
               case TGSI_SEMANTIC_SAMPLEMASK:
                  var->data.location = FRAG_RESULT_SAMPLE_MASK;
                  var->type = glsl_int_type();
                  break;

               default:
                  ttn_failf(c, "unsupported fragment output semantic %s[%u] "
                               "(%d) on OUT[%u]",
                            ttn_semantic_name(semantic_name), semantic_index,
                            semantic_name, idx);
                  return;
               }
            } else {
               var->data.location =
                  tgsi_varying_semantic_to_slot(semantic_name, semantic_index);
               /* PATCH0 与 VARYING_SLOT_MAX 同值。 */
               if (var->data.location == VARYING_SLOT_MAX &&
                   semantic_name != TGSI_SEMANTIC_PATCH) {
                  ttn_failf(c, "unsupported %s shader output semantic %s[%u] "
                               "(%d) on OUT[%u]",
                            _mesa_shader_stage_to_string(c->scan->processor),
                            ttn_semantic_name(semantic_name), semantic_index,
                            semantic_name, idx);
                  return;
               }
               if (var->data.location == VARYING_SLOT_FOGC ||
                   var->data.location == VARYING_SLOT_PSIZ) {
                  var->type = glsl_float_type();
               } else if (var->data.location == VARYING_SLOT_LAYER ||
                          var->data.location == VARYING_SLOT_VIEWPORT ||
                          var->data.location == VARYING_SLOT_PRIMITIVE_ID) {
                  /* VIEWPORT 与 PRIMITIVE_ID（D3D 几何着色器输出的
                   * SV_ViewportArrayIndex 与 SV_PrimitiveID）与 LAYER 一样是
                   * 标量整数；见 ttn_add_output_stores()。
                   */
                  var->type = glsl_int_type();
               } else if (var->data.location ==
                          VARYING_SLOT_TESS_LEVEL_OUTER) {
                  var->type = glsl_array_type(glsl_float_type(), 4, 0);
               } else if (var->data.location ==
                          VARYING_SLOT_TESS_LEVEL_INNER) {
                  var->type = glsl_array_type(glsl_float_type(), 2, 0);
               } else if (b->shader->options->compact_arrays &&
                          var->data.location == VARYING_SLOT_CLIP_DIST0) {
                  var->type = glsl_array_type(
                     glsl_float_type(),
                     b->shader->info.clip_distance_array_size +
                        b->shader->info.cull_distance_array_size,
                     sizeof(float));
                  c->clipdist = var;
               } else if (tcs_per_vertex_output) {
                  /* 控制点输出按外壳输出的控制点个数
                   * 声明成数组，写时用 TGSI 的源维度作下标。来源
                   * virtio-win-mesa 的 tgsi_to_nir.c。
                   */
                  if (!b->shader->info.tess.tcs_vertices_out) {
                     ttn_failf(c,
                               "hull shader without a control point count (output %u)",
                               idx);
                     return;
                  }
                  var->type =
                     glsl_array_type(var->type,
                                     b->shader->info.tess.tcs_vertices_out, 0);
                  tcs_vertex_array = true;
               }
            }

            /* 控制点输出只支持按控制点个数声明的 vec4 数组；标量语义（点大小、
             * 层号、视口号、图元号）与裁剪距离的控制点输出没有每个控制点一份
             * 的 NIR 形状，写进去会落到补丁级变量上，所以回错。 */
            if (tcs_per_vertex_output && !tcs_vertex_array) {
               ttn_failf(c, "hull shader control point output %u with semantic "
                            "%s[%u] (%d) is not supported: only vec4 control "
                            "point outputs are", idx,
                         ttn_semantic_name(semantic_name), semantic_index,
                         semantic_name);
               return;
            }

            if (is_array) {
               unsigned j;
               for (j = 0; j < array_size; j++) {
                  c->output_regs[idx + j].offset = i + j;
                  c->output_regs[idx + j].reg = reg;
                  c->output_regs[idx + j].var = reg_var;
                  c->output_regs[idx + j].array = true;
               }
            } else {
               c->output_regs[idx].offset = i;
               c->output_regs[idx].reg = reg;
               c->output_regs[idx].var = reg_var;
               c->output_regs[idx].array = false;
            }

            c->outputs[idx] = var;

            if (b->shader->options->compact_arrays && var->data.location == VARYING_SLOT_CLIP_DIST1) {
               /* ignore this entirely */
               continue;
            }

            /* 补丁常量记进 patch_outputs_written。来源
             * virtio-win-mesa 的 tgsi_to_nir.c。
             */
            if (var->data.patch &&
                var->data.location >= VARYING_SLOT_PATCH0) {
               b->shader->info.patch_outputs_written |=
                  BITFIELD_BIT(var->data.location - VARYING_SLOT_PATCH0);
            } else {
               for (int i = 0; i < array_size; i++)
                  b->shader->info.outputs_written |=
                     1ull << (var->data.location + i);
            }
         }
            break;
         case TGSI_FILE_CONSTANT:
            var->data.mode = nir_var_uniform;
            nir_variable_set_namef(b->shader, var, "uniform_%d", idx);
            var->data.location = idx;
            break;
         default:
            UNREACHABLE("bad declaration file");
            return;
         }

         nir_shader_add_variable(b->shader, var);

         if (is_array)
            break;
      }

   }
}

static void
ttn_emit_immediate(struct ttn_compile *c)
{
   nir_builder *b = &c->build;
   struct tgsi_full_immediate *tgsi_imm = &c->token->FullImmediate;
   nir_load_const_instr *load_const;
   int i;

   load_const = nir_load_const_instr_create(b->shader, 4, 32);
   c->imm_defs[c->next_imm] = &load_const->def;
   c->next_imm++;

   for (i = 0; i < load_const->def.num_components; i++)
      load_const->value[i].u32 = tgsi_imm->u[i].Uint;

   nir_builder_instr_insert(b, &load_const->instr);
}

static nir_def *
ttn_src_for_indirect(struct ttn_compile *c, struct tgsi_ind_register *indirect);

static nir_src
ttn_input_indirect(struct ttn_compile *c, unsigned index,
                   struct tgsi_ind_register *indirect,
                   struct tgsi_dimension *dim,
                   struct tgsi_ind_register *dimind, bool src_is_float);

static nir_src
ttn_gs_input(struct ttn_compile *c, unsigned index, struct tgsi_dimension *dim,
             struct tgsi_ind_register *dimind);

static void
ttn_add_output_stores(struct ttn_compile *c);

/* rk3588gpu-win：片元位置按着色器要的像素中心补齐。
 *
 * TGSI 的 FS_COORD_PIXEL_CENTER 属性写着色器要的像素中心；D3D10 前端写
 * HALF_INTEGER，即像素 (x, y) 的位置是 (x + 0.5, y + 0.5)。驱动只原生给另
 * 一种时，差值要由前端补；GL 的状态跟踪器用 nir_lower_wpos_ytransform 补，
 * TGSI 进来的着色器不经过它。panfrost 在 v6 及以后只原生给整数中心
 * （pan_screen.c），后端的 nir_lower_frag_coord_to_pixel_coord 把
 * load_frag_coord 换成整数像素坐标，按约定不再加 0.5。不补时 SV_Position.xy
 * 少半个像素：按位置算出的纹理坐标落在纹素角上，gather 的 2x2 取到左上
 * 一格，按位置算出的值也差 0.5。因此在这里比较两边并补差值。
 * 只改 .xy；.z（深度）与 .w 和像素中心无关。驱动两种都给时不改。
 */
static nir_def *
ttn_frag_coord_center(struct ttn_compile *c, nir_def *pos)
{
   nir_builder *b = &c->build;
   float adj;

   if (b->shader->info.fs.pixel_center_integer)
      adj = c->cap_pixel_center_integer ? 0.0f : -0.5f;
   else
      adj = c->cap_pixel_center_half_integer ? 0.0f : 0.5f;
   if (adj == 0.0f)
      return pos;

   nir_def *comps[NIR_MAX_VEC_COMPONENTS];
   for (unsigned i = 0; i < pos->num_components; i++) {
      comps[i] = nir_channel(b, pos, i);
      if (i < 2)
         comps[i] = nir_fadd_imm(b, comps[i], adj);
   }
   return nir_vec(b, comps, pos->num_components);
}

/* 像素着色器读声明成输入的位置（D3D 的 SV_Position）。
 *
 * 位置是输入变量时，按采样与按质心的插值由驱动按变量的 sample、centroid
 * 落实。位置是系统值（load_frag_coord）时没有插值：按采样的位置在像素中心上
 * 加当前采样相对中心的偏移（load_sample_pos 减 0.5），与 Vulkan 在逐采样
 * 执行时 FragCoord 含采样位置的做法相同
 * [参考: mesa/src/mesa-26.0.8/src/compiler/nir/nir_lower_wpos_center.c]。
 * .z、.w 取 load_frag_coord 原值。按质心的位置无参考：系统值没有质心的取法，
 * 仍取像素中心。 */
static nir_def *
ttn_frag_position(struct ttn_compile *c)
{
   nir_builder *b = &c->build;
   nir_variable *var = c->input_var_position;
   nir_def *pos = ttn_frag_coord_center(c, nir_load_var(b, var));

   if (var->data.mode != nir_var_system_value || !var->data.sample)
      return pos;

   nir_def *offset = nir_fadd_imm(b, nir_load_sample_pos(b), -0.5f);
   return nir_vec4(b,
                   nir_fadd(b, nir_channel(b, pos, 0), nir_channel(b, offset, 0)),
                   nir_fadd(b, nir_channel(b, pos, 1), nir_channel(b, offset, 1)),
                   nir_channel(b, pos, 2), nir_channel(b, pos, 3));
}

/* generate either a constant or indirect deref chain for accessing an
 * array variable.
 */
static nir_deref_instr *
ttn_array_deref(struct ttn_compile *c, nir_variable *var, unsigned offset,
                struct tgsi_ind_register *indirect)
{
   nir_deref_instr *deref = nir_build_deref_var(&c->build, var);
   nir_def *index = nir_imm_int(&c->build, offset);
   if (indirect)
      index = nir_iadd(&c->build, index, ttn_src_for_indirect(c, indirect));
   return nir_build_deref_array(&c->build, deref, index);
}

/* TGSI_FILE_IMMEDIATE 的间接读取。d3d10umd 把 D3D10 的立即数常量缓冲声明为
 * 一段连续的立即数，把 icb[r0.x + n] 发成带间接寻址的 IMM[first + n]。ureg
 * 把所有立即数排在第一条指令之前，因此第一次这样读取时全部立即数都已解析：
 * 把它们一次复制进一个 vec4 数组变量（存放在函数开头），再按 TGSI 临时数组
 * 的方式读取。
 */
static nir_variable *
ttn_imm_array(struct ttn_compile *c)
{
   if (!c->imm_array) {
      /* 有子程序时第一次间接读立即数可能发生在子程序体
       * 里；数组的初值必须落在入口函数的开头，否则主程序体在第一次调用之前
       * 读到的是 0。 */
      nir_function_impl *impl = c->main_build_saved ? c->main_build.impl
                                                    : c->build.impl;
      nir_builder b = nir_builder_at(nir_before_impl(impl));
      nir_variable *var =
         nir_variable_create(c->build.shader, nir_var_shader_temp,
                             glsl_array_type(glsl_vec4_type(), c->next_imm, 0),
                             "imm_array");

      for (unsigned i = 0; i < c->next_imm; i++) {
         nir_load_const_instr *imm = nir_def_as_load_const(c->imm_defs[i]);
         nir_store_deref(&b,
                         nir_build_deref_array_imm(&b, nir_build_deref_var(&b, var), i),
                         nir_build_imm(&b, 4, 32, imm->value), 0xf);
      }
      c->imm_array = var;
   }
   return c->imm_array;
}

/* 每顶点输入输出数组的一层下标：几何着色器的输入顶点、外壳与域的输入控制
 * 点、外壳的输出控制点。TGSI 一侧是源或目的的维度（Dimension.Index，加上
 * DimIndirect 给的相对部分），length 是 NIR 数组的长度。
 *
 * NIR 的数组访问必须在界内：常量下标越过数组长度回错并写下标；动态下标夹到
 * 最后一个元素。外壳与域的输入数组按 D3D 的上限 32 个控制点声明，比实际的
 * 补丁宽，clamp_to_patch 时动态下标另夹到本补丁的控制点个数减一
 * （load_patch_vertices_in），越界的下标读到本补丁的最后一个控制点，不读到
 * 别的补丁。D3D 对越界的控制点下标不作规定。 */
static nir_def *
ttn_vertex_index(struct ttn_compile *c, const struct tgsi_dimension *dim,
                 struct tgsi_ind_register *dimind, unsigned length,
                 bool clamp_to_patch, const char *what, unsigned reg)
{
   nir_builder *b = &c->build;

   if (!dim) {
      ttn_failf(c, "%s %u accessed without a vertex index", what, reg);
      return NULL;
   }
   if (!length) {
      ttn_failf(c, "%s %u has no vertices to index", what, reg);
      return NULL;
   }

   if (dimind) {
      nir_def *v = nir_iadd_imm(b, ttn_src_for_indirect(c, dimind),
                                dim->Index);
      if (clamp_to_patch)
         v = nir_umin(b, v,
                      nir_iadd_imm(b, nir_load_patch_vertices_in(b), -1));
      return nir_umin(b, v, nir_imm_int(b, length - 1));
   }

   if (dim->Index >= length) {
      ttn_failf(c, "%s %u: vertex index %u out of range (%u vertices)", what,
                reg, dim->Index, length);
      return NULL;
   }
   return nir_imm_int(b, dim->Index);
}

static bool
ttn_is_tess_level(const nir_variable *var)
{
   return var->data.patch &&
          (var->data.location == VARYING_SLOT_TESS_LEVEL_OUTER ||
           var->data.location == VARYING_SLOT_TESS_LEVEL_INNER);
}

/* 读细分因子：因子在 NIR 里是紧凑的标量数组（外 4、内 2），TGSI 一侧是打包
 * 的一个寄存器，逐元素载入拼回四分量，内因子的后两个分量补 0，再由调用方套
 * TGSI 的 swizzle。域读因子输入与外壳的合并阶段读因子输出共用。
 * 移植自 virtio-win-mesa 的 tgsi_to_nir.c。 */
static nir_def *
ttn_load_tess_levels(struct ttn_compile *c, nir_variable *var)
{
   nir_builder *b = &c->build;
   nir_deref_instr *deref = nir_build_deref_var(b, var);
   nir_def *components[4];
   const unsigned count = MIN2(glsl_get_length(var->type),
                               ARRAY_SIZE(components));

   for (unsigned i = 0; i < ARRAY_SIZE(components); i++)
      components[i] = nir_imm_float(b, 0.0f);
   for (unsigned i = 0; i < count; i++)
      components[i] = nir_load_deref(b, nir_build_deref_array_imm(b, deref, i));
   return nir_vec(b, components, ARRAY_SIZE(components));
}

/* Special case: Turn the frontface varying into a load of the
 * frontface variable, and create the vector as required by TGSI.
 * int_form：SYSTEM_VALUE FACE（整数）；否则为 INPUT FACE（浮点）。变量是正面
 * 朝向系统值时（cap_face_is_sysval 且按 INPUT 声明，d3d10umd 即这样发出），
 * INPUT FACE 仍保持浮点语义。
 */
static nir_def *
ttn_emulate_tgsi_front_face(struct ttn_compile *c, bool int_form)
{
   nir_def *tgsi_frontface[4];

   if (int_form) {
      /* When it's a system value, it should be an integer vector: (F, 0, 0, 1)
       * F is 0xffffffff if front-facing, 0 if not.
       */

      nir_def *frontface = nir_load_front_face(&c->build, 1);

      tgsi_frontface[0] = nir_bcsel(&c->build,
                             frontface,
                             nir_imm_int(&c->build, 0xffffffff),
                             nir_imm_int(&c->build, 0));
      tgsi_frontface[1] = nir_imm_int(&c->build, 0);
      tgsi_frontface[2] = nir_imm_int(&c->build, 0);
      tgsi_frontface[3] = nir_imm_int(&c->build, 1);
   } else {
      /* When it's an input, it should be a float vector: (F, 0.0, 0.0, 1.0)
       * F is positive if front-facing, negative if not.
       */

      assert(c->input_var_face);
      nir_def *frontface = nir_load_var(&c->build, c->input_var_face);

      tgsi_frontface[0] = nir_bcsel(&c->build,
                             frontface,
                             nir_imm_float(&c->build, 1.0),
                             nir_imm_float(&c->build, -1.0));
      tgsi_frontface[1] = nir_imm_float(&c->build, 0.0);
      tgsi_frontface[2] = nir_imm_float(&c->build, 0.0);
      tgsi_frontface[3] = nir_imm_float(&c->build, 1.0);
   }

   return nir_vec(&c->build, tgsi_frontface, 4);
}

static nir_src
ttn_src_for_file_and_index(struct ttn_compile *c, unsigned file, unsigned index,
                           struct tgsi_ind_register *indirect,
                           struct tgsi_dimension *dim,
                           struct tgsi_ind_register *dimind,
                           bool src_is_float)
{
   nir_builder *b = &c->build;
   nir_src src;

   memset(&src, 0, sizeof(src));

   switch (file) {
   case TGSI_FILE_TEMPORARY:
      if (c->temp_regs[index].var) {
         unsigned offset = c->temp_regs[index].offset;
         nir_variable *var = c->temp_regs[index].var;
         nir_def *load = nir_load_deref(&c->build,
               ttn_array_deref(c, var, offset, indirect));

         src = nir_src_for_ssa(load);
      } else {
         /* 临时寄存器不是数组时不支持间接读取：着色器按失败处理，
          * Create*Shader 报告错误并转储着色器。
          */
         if (indirect) {
            ttn_failf(c, "indirect read of the non-array temporary TEMP[%u]",
                      index);
            return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
         }
         src = nir_src_for_ssa(nir_load_reg(b, c->temp_regs[index].reg));
      }
      assert(!dim);
      break;

   case TGSI_FILE_ADDRESS:
      if (c->addr_var) {
         /* 有子程序时 aL 是着色器级变量。 */
         src = nir_src_for_ssa(
            nir_load_deref(b, ttn_array_deref(c, c->addr_var, 0, NULL)));
      } else {
         src = nir_src_for_ssa(nir_load_reg(b, c->addr_reg));
      }
      assert(!dim);
      break;

   case TGSI_FILE_IMMEDIATE:
      assert(!dim);
      /* 读取超出已解析立即数的范围时会越界读 imm_defs[]，因此按失败处理。
       */
      if (index >= c->next_imm) {
         ttn_failf(c, "read of IMM[%u] before it is declared (%u immediates "
                      "so far)", index, c->next_imm);
         return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
      }
      if (indirect) {
         src = nir_src_for_ssa(nir_load_deref(b,
               ttn_array_deref(c, ttn_imm_array(c), index, indirect)));
      } else if (c->cur_sub) {
         /* 立即数只在入口函数里定义一次（ureg 把所有
          * 立即数排在第一条指令之前），子程序体用同一份 SSA 值会跨函数引用。
          * 子程序里按同样的值就地造一个常量。 */
         nir_load_const_instr *imm =
            nir_def_as_load_const(c->imm_defs[index]);

         src = nir_src_for_ssa(nir_build_imm(b, 4, 32, imm->value));
      } else {
         src = nir_src_for_ssa(c->imm_defs[index]);
      }
      break;

   case TGSI_FILE_SYSTEM_VALUE: {
      nir_def *load;

      /* 系统值不支持间接读取，按失败处理 */
      if (indirect) {
         ttn_failf(c, "indirect read of system value SV[%u]", index);
         return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
      }
      assert(!dim);

      switch (c->scan->system_value_semantic_name[index]) {
      case TGSI_SEMANTIC_VERTEXID_NOBASE:
         load = nir_load_vertex_id_zero_base(b);
         break;
      case TGSI_SEMANTIC_VERTEXID:
         load = nir_load_vertex_id(b);
         break;
      case TGSI_SEMANTIC_BASEVERTEX:
         load = nir_load_base_vertex(b);
         break;
      case TGSI_SEMANTIC_INSTANCEID:
         load = nir_load_instance_id(b);
         break;
      case TGSI_SEMANTIC_FACE:
         assert(c->cap_face_is_sysval);
         load = ttn_emulate_tgsi_front_face(c, true);
         break;
      case TGSI_SEMANTIC_POSITION:
         /* TGSI 的系统值声明不带插值位置，按像素中心取。 */
         assert(c->cap_position_is_sysval);
         load = ttn_frag_coord_center(c, nir_load_frag_coord(b));
         break;
      case TGSI_SEMANTIC_PCOORD:
         assert(c->cap_point_is_sysval);
         load = nir_load_point_coord(b);
         break;
      case TGSI_SEMANTIC_THREAD_ID:
         load = nir_load_local_invocation_id(b);
         break;
      case TGSI_SEMANTIC_BLOCK_ID:
         load = nir_load_workgroup_id(b);
         break;
      case TGSI_SEMANTIC_BLOCK_SIZE:
         load = nir_load_workgroup_size(b);
         break;
      case TGSI_SEMANTIC_CS_USER_DATA_AMD:
         load = nir_load_user_data_amd(b);
         break;
      case TGSI_SEMANTIC_SAMPLEID:
         load = nir_load_sample_id(b);
         b->shader->info.fs.uses_sample_shading = true;
         break;
      case TGSI_SEMANTIC_SAMPLEMASK:
         /* 覆盖输入（D3D 的 vCoverage）落成 load_sample_mask_in；
          * 来源 virtio-win-mesa 的 tgsi_to_nir.c；panfrost 的
          * Valhall 后端支持这条（bifrost_compile.c）。 */
         load = nir_load_sample_mask_in(b);
         break;
      case TGSI_SEMANTIC_PRIMID:
         /* 几何着色器的 vPrim（d3d10umd：SV[n] PRIMID）。 */
         load = nir_load_primitive_id(b);
         break;
      case TGSI_SEMANTIC_INVOCATIONID:
         /* 几何着色器的实例号（仅 SM 5 有；为完整而保留） */
         load = nir_load_invocation_id(b);
         break;
      case TGSI_SEMANTIC_TESSCOORD:
         /* 域着色器的 SV_DomainLocation 是域坐标。
          * 来源 virtio-win-mesa 的 tgsi_to_nir.c。
          */
         load = nir_load_tess_coord(b);
         break;
      default:
         ttn_failf(c, "unsupported system value %s (%u) on SV[%u]",
                   ttn_semantic_name(c->scan->system_value_semantic_name[index]),
                   c->scan->system_value_semantic_name[index], index);
         load = nir_imm_zero(b, 4, 32);
         break;
      }

      /* 源操作数的 swizzle 按四分量取（ttn_get_src()），系统值统一补成四
       * 分量。一分量的系统值复制到四个分量：D3D10 前端保留操作数原有的
       * swizzle，打包在寄存器非 x 分量上的系统值（例如 v0.y 的
       * SV_VertexID）读的是 .yyyy。 */
      if (load->num_components == 1)
         load = nir_replicate(b, load, 4);
      else if (load->num_components == 2)
         load = nir_swizzle(b, load, SWIZ(X, Y, Y, Y), 4);
      else if (load->num_components == 3)
         load = nir_swizzle(b, load, SWIZ(X, Y, Z, Z), 4);

      src = nir_src_for_ssa(load);
      break;
   }

   /* 像素着色器按 INPUT 声明的 FACE / POSITION / PCOORD：驱动要求它们作为系统值
    * 时，ttn_emit_declaration 已把变量设为系统值，因此两种情况下载入都可行。
    */
   case TGSI_FILE_INPUT:
      if (c->scan->processor == MESA_SHADER_FRAGMENT &&
          c->scan->input_semantic_name[index] == TGSI_SEMANTIC_FACE) {
         assert(c->input_var_face);
         return nir_src_for_ssa(ttn_emulate_tgsi_front_face(c, false));
      } else if (c->scan->processor == MESA_SHADER_FRAGMENT &&
          c->scan->input_semantic_name[index] == TGSI_SEMANTIC_POSITION) {
         assert(c->input_var_position);
         return nir_src_for_ssa(ttn_frag_position(c));
      } else if (c->scan->processor == MESA_SHADER_FRAGMENT &&
          c->scan->input_semantic_name[index] == TGSI_SEMANTIC_PCOORD) {
         assert(c->input_var_point);
         return nir_src_for_ssa(nir_load_var(&c->build, c->input_var_point));
      } else {
         nir_variable *var = c->inputs[index];
         nir_deref_instr *deref = nir_build_deref_var(&c->build, var);
         /* 外壳与域着色器按控制点读输入时，控制点下标
          * 在 TGSI 的源维度里，NIR 里是输入变量数组的一层。补丁级输入没有
          * 这一层。来源 virtio-win-mesa 的 tgsi_to_nir.c。
          */
         if (!var->data.patch &&
             (c->scan->processor == MESA_SHADER_TESS_CTRL ||
              c->scan->processor == MESA_SHADER_TESS_EVAL)) {
            nir_def *vertex_index =
               ttn_vertex_index(c, dim, dimind, glsl_get_length(var->type),
                                true, "tessellation control point input",
                                index);
            if (!vertex_index)
               return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
            deref = nir_build_deref_array(&c->build, deref, vertex_index);
         } else if (dim && c->scan->processor != MESA_SHADER_GEOMETRY) {
            ttn_failf(c, "2D input register outside a geometry shader "
                         "(IN[%u] in a %s shader)", index,
                      _mesa_shader_stage_to_string(c->scan->processor));
            return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
         }
         if (indirect)
            return ttn_input_indirect(c, index, indirect, dim, dimind,
                                      src_is_float);
         if (c->scan->processor == MESA_SHADER_GEOMETRY)
            return ttn_gs_input(c, index, dim, dimind);

         if (c->scan->processor == MESA_SHADER_TESS_EVAL &&
             ttn_is_tess_level(var))
            return nir_src_for_ssa(ttn_load_tess_levels(c, var));
         return nir_src_for_ssa(nir_load_deref(&c->build, deref));
      }
      break;

   case TGSI_FILE_OUTPUT:
      if (c->scan->processor == MESA_SHADER_FRAGMENT) {
         c->outputs[index]->data.fb_fetch_output = 1;
         nir_deref_instr *deref = nir_build_deref_var(&c->build,
                                                      c->outputs[index]);
         return nir_src_for_ssa(nir_load_deref(&c->build, deref));
      } else if (c->scan->processor == MESA_SHADER_TESS_CTRL &&
                 c->outputs[index] && c->outputs[index]->data.patch) {
         /* 外壳的合并阶段读前面分支阶段写出的补丁输出，
          * 是输出变量上的直接载入。来源 virtio-win-mesa 的
          * tgsi_to_nir.c。
          */
         nir_variable *var = c->outputs[index];
         nir_deref_instr *deref;

         /* 合并阶段读分叉阶段写出的细分因子（D3D11 功能规范 22.3.10 允许把
          * 已写出的补丁常量声明为 vpc# 输入）：与域读因子输入同一种拼法。
          * 带相对下标的读与带下标的因子写对称：元素号 = 下标 + 偏移，取这
          * 一个元素复制成四分量。 */
         if (ttn_is_tess_level(var)) {
            if (!indirect)
               return nir_src_for_ssa(ttn_load_tess_levels(c, var));
            nir_def *element =
               nir_iadd_imm(b, ttn_src_for_indirect(c, indirect),
                            c->output_regs[index].offset);
            element = nir_umin(b, element,
                               nir_imm_int(b, glsl_get_length(var->type) - 1));
            deref = nir_build_deref_array(b, nir_build_deref_var(b, var),
                                          element);
            return nir_src_for_ssa(
               nir_replicate(b, nir_load_deref(b, deref), 4));
         }

         /* 外壳不收 TGSI 的输出数组声明，补丁常量各是单独的 vec4 变量。 */
         if (indirect) {
            ttn_failf(c, "indirect read of patch output %u (hull shader "
                         "output arrays are not supported)", index);
            return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
         }
         deref = nir_build_deref_var(&c->build, var);
         return nir_src_for_ssa(nir_load_deref(&c->build, deref));
      } else if (c->scan->processor == MESA_SHADER_TESS_CTRL &&
                 c->outputs[index] &&
                 glsl_type_is_array(c->outputs[index]->type)) {
         /* 外壳按控制点读输出（vocp[cp][reg]）。控制点
          * 下标在 TGSI 的源维度里，落成输出变量数组的一层下标；poly 的改写
          * 再把这条读换成从 tess 参数缓冲的逐顶点输出区读，与控制点阶段写
          * 出的那一份同一个槽（poly_nir_lower_tess.c 的 load_per_vertex_output
          * 一支）。没有控制点下标时读哪一份不定，回错。
          */
         nir_variable *var = c->outputs[index];
         nir_def *cp;

         if (indirect) {
            ttn_failf(c, "relative output register read (output %u)", index);
            return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
         }
         if (!dim) {
            ttn_failf(c, "tessellation output %u read without a control point "
                         "index", index);
            return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
         }
         cp = ttn_vertex_index(c, dim, dimind, glsl_get_length(var->type),
                               false, "hull shader control point output",
                               index);
         if (!cp)
            return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
         nir_deref_instr *deref = nir_build_deref_var(b, var);
         deref = nir_build_deref_array(b, deref, cp);
         return nir_src_for_ssa(nir_load_deref(&c->build, deref));
      }
      /* 像素着色器以外不支持读取输出 */
      ttn_failf(c, "output register read outside fragment shader (OUT[%u] in "
                   "a %s shader)", index,
                _mesa_shader_stage_to_string(c->scan->processor));
      return nir_src_for_ssa(nir_imm_zero(b, 4, 32));

   case TGSI_FILE_CONSTANT: {
      nir_intrinsic_instr *load;
      nir_intrinsic_op op;
      unsigned srcn = 0;

      if (dim && (dim->Index > 0 || dim->Indirect)) {
         op = nir_intrinsic_load_ubo;
      } else {
         op = nir_intrinsic_load_uniform;
      }

      load = nir_intrinsic_instr_create(b->shader, op);
      if (op == nir_intrinsic_load_uniform) {
         nir_intrinsic_set_dest_type(load, src_is_float ? nir_type_float :
                                                          nir_type_int);
      }

      load->num_components = 4;
      if (dim && (dim->Index > 0 || dim->Indirect)) {
         if (dimind) {
            /* 维度寄存器的 swizzle 选一个分量，与
             * ttn_src_for_indirect 的写法一致。整条 vec4 当 UBO 号会让
             * panfrost 的 NIR→BIR 报 "Unexpected vector width"（类数据成员的
             * cb[this.x][this.y] 走的就是这条）。 */
            load->src[srcn] =
               nir_src_for_ssa(ttn_src_for_indirect(c, dimind));
         } else {
            /* UBOs start at index 1 in TGSI: */
            load->src[srcn] =
               nir_src_for_ssa(nir_imm_int(b, dim->Index - 1));
         }
         srcn++;
      }

      nir_def *offset;
      if (op == nir_intrinsic_load_ubo) {
         /* UBO loads don't have a base offset. */
         offset = nir_imm_int(b, index);
         if (indirect) {
            offset = nir_iadd(b, offset, ttn_src_for_indirect(c, indirect));
         }
         /* UBO offsets are in bytes, but TGSI gives them to us in vec4's */
         offset = nir_ishl_imm(b, offset, 4);
         nir_intrinsic_set_align(load, 16, 0);

         /* Set a very conservative base/range of the access: 16 bytes if not
          * indirect at all, offset to the end of the UBO if the offset is
          * indirect, and totally unknown if the block number is indirect.
          */
         uint32_t base = index * 16;
         nir_intrinsic_set_range_base(load, base);
         if (dimind)
            nir_intrinsic_set_range(load, ~0);
         else if (indirect)
            nir_intrinsic_set_range(load, c->ubo_sizes[dim->Index] - base);
         else
            nir_intrinsic_set_range(load, base + 16);
      } else {
         nir_intrinsic_set_base(load, index);
         if (indirect) {
            offset = ttn_src_for_indirect(c, indirect);
            nir_intrinsic_set_range(load, c->build.shader->num_uniforms * 16 - index);
         } else {
            offset = nir_imm_int(b, 0);
            nir_intrinsic_set_range(load, 1);
         }
      }
      load->src[srcn++] = nir_src_for_ssa(offset);

      nir_def_init(&load->instr, &load->def, 4, 32);
      nir_builder_instr_insert(b, &load->instr);

      src = nir_src_for_ssa(&load->def);
      break;
   }

   default:
      ttn_failf(c, "unsupported source register file %s (%u), index %u",
                tgsi_file_name(file), file, index);
      src = nir_src_for_ssa(nir_imm_zero(b, 4, 32));
      break;
   }


   return src;
}

static nir_def *
ttn_src_for_indirect(struct ttn_compile *c, struct tgsi_ind_register *indirect)
{
   nir_builder *b = &c->build;
   nir_alu_src src;
   memset(&src, 0, sizeof(src));
   for (int i = 0; i < 4; i++)
      src.swizzle[i] = indirect->Swizzle;
   src.src = ttn_src_for_file_and_index(c,
                                        indirect->File,
                                        indirect->Index,
                                        NULL, NULL, NULL,
                                        false);
   return nir_mov_alu(b, src, 1);
}

/* INPUT[index + addr]。输入是相互独立的 NIR 变量（每个声明的 TGSI 寄存器一个，
 * 不是数组），因此在声明的寄存器 index..file_max 上建一条选择链：addr == k -
 * index 时选寄存器 k。地址越界时读到 0（D3D 未定义该情况）。每个候选都经普通的
 * INPUT 路径，因此 FACE / POSITION / PCOORD 保留各自的特殊处理。几何着色器的
 * 输入 IN[vertex][index + addr] 把顶点下标（dim / dimind）传给每个候选。
 */
static nir_src
ttn_input_indirect(struct ttn_compile *c, unsigned index,
                   struct tgsi_ind_register *indirect,
                   struct tgsi_dimension *dim,
                   struct tgsi_ind_register *dimind, bool src_is_float)
{
   nir_builder *b = &c->build;
   nir_def *addr = ttn_src_for_indirect(c, indirect);
   nir_def *result = nir_imm_zero(b, 4, 32);

   for (int k = (int)b->shader->num_inputs - 1; k >= (int)index; k--) {
      if (!c->inputs[k])
         continue;
      nir_src v = ttn_src_for_file_and_index(c, TGSI_FILE_INPUT, k, NULL, dim,
                                             dimind, src_is_float);
      result = nir_bcsel(b, nir_ieq_imm(b, addr, k - (int)index), v.ssa,
                         result);
   }
   return nir_src_for_ssa(result);
}

/* 几何着色器的输入 IN[vertex][index]。输入变量是按输入图元的顶点组织的数组
 * （ttn_emit_declaration）；顶点号是 Dimension.Index，d3d10umd 翻译相对顶点
 * 下标时另加 DimIndirect（v[r0.x][1]：ANGLE 的三角形几何着色器循环遍历其顶点）。
 * 相对顶点下标钳到最后一个顶点：D3D 对越界值未定义，而 NIR 的数组访问必须
 * 不越界。
 */
static nir_src
ttn_gs_input(struct ttn_compile *c, unsigned index, struct tgsi_dimension *dim,
             struct tgsi_ind_register *dimind)
{
   nir_builder *b = &c->build;
   nir_def *vertex;

   if (index >= b->shader->num_inputs || !c->inputs[index]) {
      ttn_failf(c, "read of an undeclared geometry shader input %u", index);
      return nir_src_for_ssa(nir_imm_zero(b, 4, 32));
   }

   vertex = ttn_vertex_index(c, dim, dimind, b->shader->info.gs.vertices_in,
                             false, "geometry shader input", index);
   if (!vertex)
      return nir_src_for_ssa(nir_imm_zero(b, 4, 32));

   nir_deref_instr *deref =
      nir_build_deref_array(b, nir_build_deref_var(b, c->inputs[index]),
                            vertex);
   return nir_src_for_ssa(nir_load_deref(b, deref));
}

static nir_variable *
ttn_get_var(struct ttn_compile *c, struct tgsi_full_dst_register *tgsi_fdst)
{
   struct tgsi_dst_register *tgsi_dst = &tgsi_fdst->Register;
   unsigned index = tgsi_dst->Index;

   if (tgsi_dst->File == TGSI_FILE_TEMPORARY) {
      /* we should not have an indirect when there is no var!
       * 这种情况由 ttn_emit_instruction 的存储路径按着色器失败处理。
       */
      return c->temp_regs[index].var;
   }

   /* 有子程序时 aL 也是变量，见 ttn_reg_var()。输出
    * 寄存器的写由 ttn_store_output_dst() 处理，不经这里。
    */
   if (tgsi_dst->File == TGSI_FILE_ADDRESS)
      return c->addr_var;

   return NULL;
}

static nir_def *
ttn_get_src(struct ttn_compile *c, struct tgsi_full_src_register *tgsi_fsrc,
            int src_idx)
{
   nir_builder *b = &c->build;
   struct tgsi_src_register *tgsi_src = &tgsi_fsrc->Register;
   enum tgsi_opcode opcode = c->token->FullInstruction.Instruction.Opcode;
   unsigned tgsi_src_type = tgsi_opcode_infer_src_type(opcode, src_idx);
   /* INTERP_SAMPLE 的源 1 是采样号（整数），其余源按默认类型。
    * 移植自 virtio-win-mesa 的 tgsi_to_nir.c。 */
   if (opcode == TGSI_OPCODE_INTERP_SAMPLE && src_idx == 1)
      tgsi_src_type = TGSI_TYPE_SIGNED;
   bool src_is_float = (tgsi_src_type == TGSI_TYPE_FLOAT ||
                        tgsi_src_type == TGSI_TYPE_DOUBLE ||
                        tgsi_src_type == TGSI_TYPE_UNTYPED);
   nir_alu_src src;

   memset(&src, 0, sizeof(src));

   if (tgsi_src->File == TGSI_FILE_NULL) {
      return nir_imm_float(b, 0.0);
   } else if (tgsi_src->File == TGSI_FILE_SAMPLER ||
              tgsi_src->File == TGSI_FILE_SAMPLER_VIEW ||
              tgsi_src->File == TGSI_FILE_IMAGE ||
              tgsi_src->File == TGSI_FILE_BUFFER ||
              /* 共享内存的 src[0] 只给编号，取偏移另有一源
               * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
               */
              tgsi_src->File == TGSI_FILE_MEMORY) {
      /* Only the index of the resource gets used in texturing, and it will
       * handle looking that up on its own instead of using the nir_alu_src.
       *
       * 采样视图与采样器的相对下标（D3D 的 t[r1.x + 0]、s[r1.y + 0]）由各
       * 取数函数处理：ttn_sample() 落成 nir_tex_src_texture_offset 与
       * sampler_offset，其余取数与查询函数回错。其余文件的相对下标不支持。
       */
      if (tgsi_src->Indirect &&
          tgsi_src->File != TGSI_FILE_SAMPLER &&
          tgsi_src->File != TGSI_FILE_SAMPLER_VIEW)
         ttn_failf(c, "indirect resource index on %s[%u]: only sampler views "
                      "and samplers take one",
                   tgsi_file_name(tgsi_src->File), tgsi_src->Index);
      return NULL;
   } else {
      struct tgsi_ind_register *ind = NULL;
      struct tgsi_dimension *dim = NULL;
      struct tgsi_ind_register *dimind = NULL;
      if (tgsi_src->Indirect)
         ind = &tgsi_fsrc->Indirect;
      if (tgsi_src->Dimension) {
         dim = &tgsi_fsrc->Dimension;
         if (dim->Indirect)
            dimind = &tgsi_fsrc->DimIndirect;
      }
      src.src = ttn_src_for_file_and_index(c,
                                           tgsi_src->File,
                                           tgsi_src->Index,
                                           ind, dim, dimind,
                                           src_is_float);
   }

   src.swizzle[0] = tgsi_src->SwizzleX;
   src.swizzle[1] = tgsi_src->SwizzleY;
   src.swizzle[2] = tgsi_src->SwizzleZ;
   src.swizzle[3] = tgsi_src->SwizzleW;

   nir_def *def = nir_mov_alu(b, src, 4);

   if (tgsi_type_is_64bit(tgsi_src_type))
      def = nir_bitcast_vector(b, def, 64);

   if (tgsi_src->Absolute) {
      assert(src_is_float);
      def = nir_fabs(b, def);
   }

   if (tgsi_src->Negate) {
      if (src_is_float)
         def = nir_fneg(b, def);
      else
         def = nir_ineg(b, def);
   }

   return def;
}

/* TGSI 的 INTERP_CENTROID / INTERP_SAMPLE / INTERP_OFFSET。
 * 移植自 virtio-win-mesa 的 tgsi_to_nir.c（那里只有
 * INTERP_SAMPLE），另两条按同样写法补。
 *
 * 源 0 要的是输入变量的 deref，不能走 ttn_get_src：后者已经按声明时的插值
 * 位置取了一次值，再在别的采样位置插值就没有意义。源上的 swizzle 与修饰符
 * 在取到插值结果之后才应用，与 GLSL 的 interpolateAt 一致。
 * 输入间接寻址与非常规声明由 ttn_fail 回错（移植处是 abort）。 */
static nir_def *
ttn_interp_deref(struct ttn_compile *c, struct tgsi_full_instruction *inst,
                nir_intrinsic_op op, nir_def *offset)
{
   nir_builder *b = &c->build;
   struct tgsi_src_register *src = &inst->Src[0].Register;

   if (b->shader->info.stage != MESA_SHADER_FRAGMENT ||
       src->File != TGSI_FILE_INPUT || src->Indirect || src->Dimension ||
       src->Index >= b->shader->num_inputs) {
      ttn_failf(c, "unsupported INTERP input addressing (%s[%u], indirect %u, "
                   "2D %u, %s shader)", tgsi_file_name(src->File), src->Index,
                src->Indirect, src->Dimension,
                _mesa_shader_stage_to_string(b->shader->info.stage));
      return nir_imm_zero(b, 4, 32);
   }

   nir_variable *var = c->inputs[src->Index];
   if (!var || var->data.mode != nir_var_shader_in ||
       var->type != glsl_vec4_type()) {
      ttn_failf(c, "unsupported INTERP input declaration IN[%u]: it must be "
                   "a declared vec4 pixel shader input", src->Index);
      return nir_imm_zero(b, 4, 32);
   }

   /* 常量（flat）输入在每个采样位置都是同一个值。 */
   if (var->data.interpolation == INTERP_MODE_FLAT)
      return ttn_get_src(c, &inst->Src[0], 0);

   nir_deref_instr *deref = nir_build_deref_var(b, var);
   nir_def *value;

   switch (op) {
   case nir_intrinsic_interp_deref_at_centroid:
      value = nir_interp_deref_at_centroid(b, 4, 32, &deref->def);
      break;
   case nir_intrinsic_interp_deref_at_sample:
      value = nir_interp_deref_at_sample(b, 4, 32, &deref->def,
                                        nir_channel(b, offset, 0));
      break;
   case nir_intrinsic_interp_deref_at_offset:
      /* 偏移在 NIR 里是 vec2，TGSI 源是 4 分量，只取 .xy。 */
      value = nir_interp_deref_at_offset(b, 4, 32, &deref->def,
                                        nir_channels(b, offset, 0x3));
      break;
   default:
      ttn_fail(c, "unsupported INTERP intrinsic");
      return nir_imm_zero(b, 4, 32);
   }

   unsigned swizzle[4] = {
      src->SwizzleX, src->SwizzleY, src->SwizzleZ, src->SwizzleW,
   };
   value = nir_swizzle(b, value, swizzle, 4);

   /* 修饰符作用于插值结果，不作用于顶点的值。 */
   if (src->Absolute)
      value = nir_fabs(b, value);
   if (src->Negate)
      value = nir_fneg(b, value);

   return value;
}

static nir_def *
ttn_alu(nir_builder *b, nir_op op, unsigned dest_bitsize, nir_def **src)
{
   nir_def *def = nir_build_alu_src_arr(b, op, src);
   if (def->bit_size == 1)
      def = nir_ineg(b, nir_b2iN(b, def, dest_bitsize));
   assert(def->bit_size == dest_bitsize);
   if (dest_bitsize == 64) {
      /* Replicate before bitcasting, so we end up with 4x32 at the end */
      if (def->num_components == 1)
         def = nir_replicate(b, def, 2);

      if (def->num_components > 2) {
         /* 32 -> 64 bit conversion ops are supposed to only convert the first
          * two components, and we need to truncate here to avoid creating a
          * vec8 after bitcasting the destination.
          */
         def = nir_trim_vector(b, def, 2);
      }
      def = nir_bitcast_vector(b, def, 32);
   }
   return def;
}

/* EXP - Approximate Exponential Base 2
 *  dst.x = 2^{\lfloor src.x\rfloor}
 *  dst.y = src.x - \lfloor src.x\rfloor
 *  dst.z = 2^{src.x}
 *  dst.w = 1.0
 */
static nir_def *
ttn_exp(nir_builder *b, nir_def **src)
{
   nir_def *srcx = ttn_channel(b, src[0], X);

   return nir_vec4(b, nir_fexp2(b, nir_ffloor(b, srcx)),
                      nir_fsub(b, srcx, nir_ffloor(b, srcx)),
                      nir_fexp2(b, srcx),
                      nir_imm_float(b, 1.0));
}

/* LOG - Approximate Logarithm Base 2
 *  dst.x = \lfloor\log_2{|src.x|}\rfloor
 *  dst.y = \frac{|src.x|}{2^{\lfloor\log_2{|src.x|}\rfloor}}
 *  dst.z = \log_2{|src.x|}
 *  dst.w = 1.0
 */
static nir_def *
ttn_log(nir_builder *b, nir_def **src)
{
   nir_def *abs_srcx = nir_fabs(b, ttn_channel(b, src[0], X));
   nir_def *log2 = nir_flog2(b, abs_srcx);

   return nir_vec4(b, nir_ffloor(b, log2),
                      nir_fdiv(b, abs_srcx, nir_fexp2(b, nir_ffloor(b, log2))),
                      nir_flog2(b, abs_srcx),
                      nir_imm_float(b, 1.0));
}

/* DST - Distance Vector
 *   dst.x = 1.0
 *   dst.y = src0.y \times src1.y
 *   dst.z = src0.z
 *   dst.w = src1.w
 */
static nir_def *
ttn_dst(nir_builder *b, nir_def **src)
{
   return nir_vec4(b, nir_imm_float(b, 1.0),
                      nir_fmul(b, ttn_channel(b, src[0], Y),
                                  ttn_channel(b, src[1], Y)),
                      ttn_channel(b, src[0], Z),
                      ttn_channel(b, src[1], W));
}

/* LIT - Light Coefficients
 *  dst.x = 1.0
 *  dst.y = max(src.x, 0.0)
 *  dst.z = (src.x > 0.0) ? max(src.y, 0.0)^{clamp(src.w, -128.0, 128.0))} : 0
 *  dst.w = 1.0
 */
static nir_def *
ttn_lit(nir_builder *b, nir_def **src)
{
   nir_def *src0_y = ttn_channel(b, src[0], Y);
   nir_def *wclamp = nir_fmax(b, nir_fmin(b, ttn_channel(b, src[0], W),
                                              nir_imm_float(b, 128.0)),
                                  nir_imm_float(b, -128.0));
   nir_def *pow = nir_fpow(b, nir_fmax(b, src0_y, nir_imm_float(b, 0.0)),
                               wclamp);
   nir_def *z = nir_bcsel(b, nir_flt_imm(b, ttn_channel(b, src[0], X), 0.0),
                                 nir_imm_float(b, 0.0), pow);

   return nir_vec4(b, nir_imm_float(b, 1.0),
                      nir_fmax(b, ttn_channel(b, src[0], X),
                                  nir_imm_float(b, 0.0)),
                      z, nir_imm_float(b, 1.0));
}

static void
ttn_barrier(nir_builder *b)
{
   /* 共享内存的读写要由屏障排定次序，所以写明内存范围与
    * 获取/释放语义（移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
    * 外壳的控制点阶段与补丁阶段之间的屏障还要覆盖输出，
    * 否则补丁阶段可能看不到别的调用写的补丁常量与细分因子。
    */
   nir_variable_mode memory_modes = nir_var_mem_shared;

   if (b->shader->info.stage == MESA_SHADER_TESS_CTRL)
      memory_modes |= nir_var_shader_out;

   nir_barrier(b,
               .execution_scope = SCOPE_WORKGROUP,
               .memory_scope = SCOPE_WORKGROUP,
               .memory_semantics = NIR_MEMORY_ACQ_REL,
               .memory_modes = memory_modes);
}

/* TGSI 的 MEMBAR 带 TGSI_MEMBAR_* 位掩码（源 0 是立即数）。
 * D3D 的 sync 用它表达四个范围：
 *   THREAD_GROUP    -> 工作组执行屏障。只有它带执行范围：D3D11 功能规范
 *                      22.17.7 里只有 sync 的 _t 是线程组同步，_g、_u 只是
 *                      内存栅栏；
 *   SHARED          -> 共享内存屏障，工作组范围；
 *   SHADER_BUFFER / ATOMIC_BUFFER
 *                   -> 着色器缓冲（ssbo）与全局内存的屏障，设备范围；
 *   SHADER_IMAGE    -> 图像的屏障，设备范围。UAV 的纹理与有类型缓冲在 NIR 里
 *                      是 nir_var_image 变量。
 * 内存类别的取法与 GLSL 到 NIR 的 memoryBarrierBuffer、memoryBarrierImage
 * 相同 [参考: mesa/src/mesa-26.0.8/src/compiler/glsl/glsl_to_nir.cpp]。
 * TGSI 没有作用域位，D3D 的组内范围（u）也按设备范围发，是保守的过度同步。
 * 一条 MEMBAR 的位可以组合，落成一条 NIR 屏障。 */
static void
ttn_membar(nir_builder *b, unsigned flags)
{
   mesa_scope exec_scope = SCOPE_NONE;
   mesa_scope memory_scope = SCOPE_NONE;
   nir_memory_semantics semantics = (nir_memory_semantics) 0;
   nir_variable_mode modes = 0;

   if (flags & TGSI_MEMBAR_THREAD_GROUP)
      exec_scope = SCOPE_WORKGROUP;

   if (flags & TGSI_MEMBAR_SHARED) {
      modes |= nir_var_mem_shared;
      memory_scope = SCOPE_WORKGROUP;
   }

   if (flags & (TGSI_MEMBAR_SHADER_BUFFER | TGSI_MEMBAR_ATOMIC_BUFFER)) {
      modes |= nir_var_mem_ssbo | nir_var_mem_global;
      memory_scope = SCOPE_DEVICE;
   }

   if (flags & TGSI_MEMBAR_SHADER_IMAGE) {
      modes |= nir_var_image;
      memory_scope = SCOPE_DEVICE;
   }

   if (modes)
      semantics = NIR_MEMORY_ACQ_REL;

   nir_barrier(b,
               .execution_scope = exec_scope,
               .memory_scope = memory_scope,
               .memory_semantics = semantics,
               .memory_modes = modes);
}

static void
ttn_kill(nir_builder *b)
{
   nir_discard(b);
   b->shader->info.fs.uses_discard = true;
}

static void
ttn_kill_if(nir_builder *b, nir_def **src)
{
   /* flt must be exact, because NaN shouldn't discard. (apps rely on this) */
   b->fp_math_ctrl = nir_fp_exact;
   nir_def *cmp = nir_bany(b, nir_flt_imm(b, src[0], 0.0));
   b->fp_math_ctrl = nir_fp_fast_math;

   nir_discard_if(b, cmp);
   b->shader->info.fs.uses_discard = true;
}

static void
get_texture_info(unsigned texture,
                 enum glsl_sampler_dim *dim,
                 bool *is_shadow,
                 bool *is_array)
{
   assert(is_array);
   *is_array = false;

   if (is_shadow)
      *is_shadow = false;

   switch (texture) {
   case TGSI_TEXTURE_BUFFER:
      *dim = GLSL_SAMPLER_DIM_BUF;
      break;
   case TGSI_TEXTURE_1D:
      *dim = GLSL_SAMPLER_DIM_1D;
      break;
   case TGSI_TEXTURE_1D_ARRAY:
      *dim = GLSL_SAMPLER_DIM_1D;
      *is_array = true;
      break;
   case TGSI_TEXTURE_SHADOW1D:
      *dim = GLSL_SAMPLER_DIM_1D;
      *is_shadow = true;
      break;
   case TGSI_TEXTURE_SHADOW1D_ARRAY:
      *dim = GLSL_SAMPLER_DIM_1D;
      *is_shadow = true;
      *is_array = true;
      break;
   case TGSI_TEXTURE_2D:
      *dim = GLSL_SAMPLER_DIM_2D;
      break;
   case TGSI_TEXTURE_2D_ARRAY:
      *dim = GLSL_SAMPLER_DIM_2D;
      *is_array = true;
      break;
   case TGSI_TEXTURE_2D_MSAA:
      *dim = GLSL_SAMPLER_DIM_MS;
      break;
   case TGSI_TEXTURE_2D_ARRAY_MSAA:
      *dim = GLSL_SAMPLER_DIM_MS;
      *is_array = true;
      break;
   case TGSI_TEXTURE_SHADOW2D:
      *dim = GLSL_SAMPLER_DIM_2D;
      *is_shadow = true;
      break;
   case TGSI_TEXTURE_SHADOW2D_ARRAY:
      *dim = GLSL_SAMPLER_DIM_2D;
      *is_shadow = true;
      *is_array = true;
      break;
   case TGSI_TEXTURE_3D:
      *dim = GLSL_SAMPLER_DIM_3D;
      break;
   case TGSI_TEXTURE_CUBE:
      *dim = GLSL_SAMPLER_DIM_CUBE;
      break;
   case TGSI_TEXTURE_CUBE_ARRAY:
      *dim = GLSL_SAMPLER_DIM_CUBE;
      *is_array = true;
      break;
   case TGSI_TEXTURE_SHADOWCUBE:
      *dim = GLSL_SAMPLER_DIM_CUBE;
      *is_shadow = true;
      break;
   case TGSI_TEXTURE_SHADOWCUBE_ARRAY:
      *dim = GLSL_SAMPLER_DIM_CUBE;
      *is_shadow = true;
      *is_array = true;
      break;
   case TGSI_TEXTURE_RECT:
      *dim = GLSL_SAMPLER_DIM_RECT;
      break;
   case TGSI_TEXTURE_SHADOWRECT:
      *dim = GLSL_SAMPLER_DIM_RECT;
      *is_shadow = true;
      break;
   default:
      fprintf(stderr, "Unknown TGSI texture target %d\n", texture);
      abort();
   }
}

static enum glsl_base_type
base_type_for_alu_type(nir_alu_type type)
{
   type = nir_alu_type_get_base_type(type);

   switch (type) {
   case nir_type_float:
      return GLSL_TYPE_FLOAT;
   case nir_type_int:
      return GLSL_TYPE_INT;
   case nir_type_uint:
      return GLSL_TYPE_UINT;
   default:
      UNREACHABLE("invalid type");
   }
}

static nir_variable *
get_sampler_var(struct ttn_compile *c, int binding,
                enum glsl_sampler_dim dim,
                bool is_shadow,
                bool is_array,
                enum glsl_base_type base_type,
                nir_texop op)
{
   nir_variable *var = c->samplers[binding];
   if (!var) {
      const struct glsl_type *type =
         glsl_sampler_type(dim, is_shadow, is_array, base_type);
      var = nir_variable_create(c->build.shader, nir_var_uniform, type,
                                "sampler");
      var->data.binding = binding;
      var->data.explicit_binding = true;

      c->samplers[binding] = var;
      c->num_samplers = MAX2(c->num_samplers, binding + 1);

      /* Record textures used */
      BITSET_SET(c->build.shader->info.textures_used, binding);
      if (op == nir_texop_txf || op == nir_texop_txf_ms)
         BITSET_SET(c->build.shader->info.textures_used_by_txf, binding);
      BITSET_SET(c->build.shader->info.samplers_used, binding);
   }

   return var;
}

static nir_variable *
get_image_var(struct ttn_compile *c, int binding,
              enum glsl_sampler_dim dim,
              bool is_array,
              enum glsl_base_type base_type,
              enum gl_access_qualifier access,
              enum pipe_format format)
{
   nir_variable *var = c->images[binding];

   if (!var) {
      const struct glsl_type *type = glsl_image_type(dim, is_array, base_type);

      var = nir_variable_create(c->build.shader, nir_var_image, type, "image");
      var->data.binding = binding;
      var->data.explicit_binding = true;
      var->data.access = access;
      var->data.image.format = format;

      c->images[binding] = var;
      c->num_images = MAX2(c->num_images, binding + 1);
      if (dim == GLSL_SAMPLER_DIM_MS)
         c->num_msaa_images = c->num_images;
   }

   return var;
}

static void
add_ssbo_var(struct ttn_compile *c, int binding)
{
   nir_variable *var = c->ssbo[binding];

   if (!var) {
      /* A length of 0 is used to denote unsized arrays */
      const struct glsl_type *type = glsl_array_type(glsl_uint_type(), 0, 0);

      struct glsl_struct_field field = {
            .type = type,
            .name = "data",
            .location = -1,
      };

      var = nir_variable_create(c->build.shader, nir_var_mem_ssbo, type, "ssbo");
      var->data.binding = binding;
      var->interface_type =
         glsl_interface_type(&field, 1, GLSL_INTERFACE_PACKING_STD430,
                             false, "data");
      c->ssbo[binding] = var;
   }
}

/* 坐标一族的源（TXD 的梯度、纹理偏移）长度：与坐标等长，数组纹理少一层。
 * 两类源触发"少一层"的条件不同，照上游 nir_tex_instr_src_size（nir.c）的
 * ddx/ddy、offset 分支写全：ddx/ddy 在 is_array 且 !array_is_lowered_cube
 * 时取 coord_components-1，已降层的立方体数组（该标志置位）梯度与坐标同
 * 宽；offset 不看该标志，is_array 即取 coord_components-1。此标志本库无
 * 人置位，分支照抄上游只为对齐同一套规则。长度不能经
 * nir_tex_instr_src_size 取：它按槽里的 src_type 判型，而这个槽在取长度时
 * 还没赋值——nir_tex_instr_create 用 gc_alloc 建 src 数组、不清零，读出来
 * 是堆垃圾：恰为 nir_tex_src_texture_handle / nir_tex_src_sampler_handle 的
 * 枚举值时长度算出 0，nir_trim_vector 里的 nir_component_mask 对 0 分量数
 * 断言（nir_num_components_valid），进程当场结束；其余取值把源截成别的
 * 长度，nir 校验按期望长度拒绝。所以按 instr 字段现算，不走它。 */
static unsigned
ttn_tex_coord_like_size(const nir_tex_instr *instr, bool is_gradient)
{
   if (instr->is_array && (!is_gradient || !instr->array_is_lowered_cube))
      return instr->coord_components - 1;
   return instr->coord_components;
}

/* 旧式取数指令（ttn_tex()）与 TXQ（ttn_txq()）的采样器操作数是第几个源；
 * 不属这两类的操作码返回 -1。输入校验按它核对操作数的文件，翻译时按它取
 * 采样器。 */
static int
ttn_legacy_tex_sampler_src(unsigned opcode)
{
   switch (opcode) {
   case TGSI_OPCODE_TEX:
   case TGSI_OPCODE_TEX_LZ:
   case TGSI_OPCODE_TXP:
   case TGSI_OPCODE_TXB:
   case TGSI_OPCODE_TXL:
   case TGSI_OPCODE_TXF:
   case TGSI_OPCODE_TXF_LZ:
   case TGSI_OPCODE_LODQ:
   case TGSI_OPCODE_TXQ:
      return 1;
   case TGSI_OPCODE_TEX2:
   case TGSI_OPCODE_TXB2:
   case TGSI_OPCODE_TXL2:
   case TGSI_OPCODE_TG4:
      return 2;
   case TGSI_OPCODE_TXD:
      return 3;
   default:
      return -1;
   }
}

static nir_def *
ttn_tex(struct ttn_compile *c, nir_def **src)
{
   nir_builder *b = &c->build;
   struct tgsi_full_instruction *tgsi_inst = &c->token->FullInstruction;
   const unsigned samp =
      ttn_legacy_tex_sampler_src(tgsi_inst->Instruction.Opcode);
   nir_tex_instr *instr;
   nir_texop op;
   unsigned num_srcs, sview, i;

   switch (tgsi_inst->Instruction.Opcode) {
   case TGSI_OPCODE_TEX:
      op = nir_texop_tex;
      num_srcs = 1;
      break;
   case TGSI_OPCODE_TEX2:
      op = nir_texop_tex;
      num_srcs = 1;
      break;
   case TGSI_OPCODE_TXP:
      op = nir_texop_tex;
      num_srcs = 2;
      break;
   case TGSI_OPCODE_TXB:
      op = nir_texop_txb;
      num_srcs = 2;
      break;
   case TGSI_OPCODE_TXB2:
      op = nir_texop_txb;
      num_srcs = 2;
      break;
   case TGSI_OPCODE_TXL:
   case TGSI_OPCODE_TEX_LZ:
      op = nir_texop_txl;
      num_srcs = 2;
      break;
   case TGSI_OPCODE_TXL2:
      op = nir_texop_txl;
      num_srcs = 2;
      break;
   case TGSI_OPCODE_TXF:
   case TGSI_OPCODE_TXF_LZ:
      if (tgsi_inst->Texture.Texture == TGSI_TEXTURE_2D_MSAA ||
          tgsi_inst->Texture.Texture == TGSI_TEXTURE_2D_ARRAY_MSAA) {
         op = nir_texop_txf_ms;
      } else {
         op = nir_texop_txf;
      }
      num_srcs = 2;
      break;
   case TGSI_OPCODE_TXD:
      op = nir_texop_txd;
      num_srcs = 3;
      break;
   case TGSI_OPCODE_LODQ:
      op = nir_texop_lod;
      num_srcs = 1;
      break;
   case TGSI_OPCODE_TG4:
      /* TODO: Shadow cube samplers unsupported. */
      assert(tgsi_inst->Texture.Texture != TGSI_TEXTURE_SHADOWCUBE_ARRAY);
      op = nir_texop_tg4;
      num_srcs = 1;
      break;

   default:
      ttn_failf(c, "unsupported texture opcode %s (%u)",
                tgsi_get_opcode_name(tgsi_inst->Instruction.Opcode),
                tgsi_inst->Instruction.Opcode);
      return NULL;
   }

   if (tgsi_inst->Texture.Texture == TGSI_TEXTURE_SHADOW1D ||
       tgsi_inst->Texture.Texture == TGSI_TEXTURE_SHADOW1D_ARRAY ||
       tgsi_inst->Texture.Texture == TGSI_TEXTURE_SHADOW2D ||
       tgsi_inst->Texture.Texture == TGSI_TEXTURE_SHADOW2D_ARRAY ||
       tgsi_inst->Texture.Texture == TGSI_TEXTURE_SHADOWRECT ||
       tgsi_inst->Texture.Texture == TGSI_TEXTURE_SHADOWCUBE ||
       tgsi_inst->Texture.Texture == TGSI_TEXTURE_SHADOWCUBE_ARRAY) {
      num_srcs++;
   }

   /* Deref sources */
   num_srcs += 2;

   num_srcs += tgsi_inst->Texture.NumOffsets;

   /* 相对下标的采样器只在 D3D 式取数指令（ttn_sample()）上支持。旧式取数指令
    * 只按基址取采样器，带相对下标时回错，原因写操作码与 SAMP[n]。 */
   if (tgsi_inst->Src[samp].Register.Indirect) {
      ttn_failf(c, "indirect sampler / resource index (%s on SAMP[%u])",
                tgsi_get_opcode_name(tgsi_inst->Instruction.Opcode),
                tgsi_inst->Src[samp].Register.Index);
      return NULL;
   }

   instr = nir_tex_instr_create(b->shader, num_srcs);
   instr->op = op;
   instr->can_speculate = true; /* No shaders come from SPIR-V or GLSL. */

   get_texture_info(tgsi_inst->Texture.Texture,
                    &instr->sampler_dim, &instr->is_shadow, &instr->is_array);

   instr->coord_components =
      glsl_get_sampler_dim_coordinate_components(instr->sampler_dim);

   if (instr->is_array)
      instr->coord_components++;

   assert(tgsi_inst->Src[samp].Register.File == TGSI_FILE_SAMPLER);

   /* TODO if we supported any opc's which take an explicit SVIEW
    * src, we would use that here instead.  But for the "legacy"
    * texture opc's the SVIEW index is same as SAMP index:
    */
   sview = tgsi_inst->Src[samp].Register.Index;

   nir_alu_type sampler_type =
      sview < c->num_samp_types ? c->samp_types[sview] : nir_type_float32;

   if (op == nir_texop_lod) {
      instr->dest_type = nir_type_float32;
   } else {
      instr->dest_type = sampler_type;
   }

   nir_variable *var =
      get_sampler_var(c, sview, instr->sampler_dim,
                      instr->is_shadow,
                      instr->is_array,
                      base_type_for_alu_type(sampler_type),
                      op);

   nir_deref_instr *deref = nir_build_deref_var(b, var);

   unsigned src_number = 0;

   instr->src[src_number] = nir_tex_src_for_ssa(nir_tex_src_texture_deref,
                                                &deref->def);
   src_number++;
   instr->src[src_number] = nir_tex_src_for_ssa(nir_tex_src_sampler_deref,
                                                &deref->def);
   src_number++;

   instr->src[src_number] =
      nir_tex_src_for_ssa(nir_tex_src_coord,
                          nir_trim_vector(b, src[0], instr->coord_components));
   src_number++;

   if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TXP) {
      instr->src[src_number] = nir_tex_src_for_ssa(nir_tex_src_projector,
                                                   ttn_channel(b, src[0], W));
      src_number++;
   }

   if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TXB) {
      instr->src[src_number] = nir_tex_src_for_ssa(nir_tex_src_bias,
                                                   ttn_channel(b, src[0], W));
      src_number++;
   }

   if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TXB2) {
      instr->src[src_number] = nir_tex_src_for_ssa(nir_tex_src_bias,
                                                   ttn_channel(b, src[1], X));
      src_number++;
   }

   if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TXL ||
       tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TEX_LZ) {
      if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TEX_LZ)
         instr->src[src_number].src = nir_src_for_ssa(nir_imm_int(b, 0));
      else
         instr->src[src_number].src = nir_src_for_ssa(ttn_channel(b, src[0], W));
      instr->src[src_number].src_type = nir_tex_src_lod;
      src_number++;
   }

   if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TXL2) {
      instr->src[src_number] = nir_tex_src_for_ssa(nir_tex_src_lod,
                                                   ttn_channel(b, src[1], X));
      src_number++;
   }

   if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TXF ||
       tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TXF_LZ) {
      if (op == nir_texop_txf_ms) {
         instr->src[src_number] = nir_tex_src_for_ssa(nir_tex_src_ms_index,
                                                      ttn_channel(b, src[0], W));
      } else {
         if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TXF_LZ)
            instr->src[src_number].src = nir_src_for_ssa(nir_imm_int(b, 0));
         else
            instr->src[src_number].src = nir_src_for_ssa(ttn_channel(b, src[0], W));
         instr->src[src_number].src_type = nir_tex_src_lod;
      }
      src_number++;
   }

   if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TXD) {
      instr->src[src_number] =
         nir_tex_src_for_ssa(nir_tex_src_ddx,
               nir_trim_vector(b, src[1], ttn_tex_coord_like_size(instr, true)));
      src_number++;
      instr->src[src_number] =
         nir_tex_src_for_ssa(nir_tex_src_ddy,
               nir_trim_vector(b, src[2], ttn_tex_coord_like_size(instr, true)));
      src_number++;
   }

   if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_TG4) {
      if (c->cap_tg4_component_in_swizzle)
         instr->component = tgsi_inst->Src[samp].Register.SwizzleX;
      else
         instr->component = nir_scalar_as_uint(nir_scalar_resolved(src[1], 0));
   }

   if (instr->is_shadow) {
      if (instr->coord_components == 4)
         instr->src[src_number].src = nir_src_for_ssa(ttn_channel(b, src[1], X));
      else if (instr->coord_components == 3)
         instr->src[src_number].src = nir_src_for_ssa(ttn_channel(b, src[0], W));
      else
         instr->src[src_number].src = nir_src_for_ssa(ttn_channel(b, src[0], Z));

      instr->src[src_number].src_type = nir_tex_src_comparator;
      src_number++;
   }

   for (i = 0; i < tgsi_inst->Texture.NumOffsets; i++) {
      struct tgsi_texture_offset *tex_offset = &tgsi_inst->TexOffsets[i];
      /* since TexOffset ins't using tgsi_full_src_register we get to
       * do some extra gymnastics:
       */
      nir_alu_src src;

      memset(&src, 0, sizeof(src));

      src.src = ttn_src_for_file_and_index(c,
                                           tex_offset->File,
                                           tex_offset->Index,
                                           NULL, NULL, NULL,
                                           true);

      src.swizzle[0] = tex_offset->SwizzleX;
      src.swizzle[1] = tex_offset->SwizzleY;
      src.swizzle[2] = tex_offset->SwizzleZ;
      src.swizzle[3] = TGSI_SWIZZLE_W;

      instr->src[src_number] = nir_tex_src_for_ssa(nir_tex_src_offset,
                                                   nir_mov_alu(b, src,
                                                               ttn_tex_coord_like_size(instr, false)));
      src_number++;
   }

   assert(src_number == num_srcs);
   assert(src_number == instr->num_srcs);

   nir_def_init(&instr->instr, &instr->def,
                nir_tex_instr_dest_size(instr), 32);
   nir_builder_instr_insert(b, &instr->instr);
   return nir_pad_vector_imm_int(b, &instr->def, 0, 4);
}

/* TGSI_OPCODE_TXQ is actually two distinct operations:
 *
 *     dst.x = texture\_width(unit, lod)
 *     dst.y = texture\_height(unit, lod)
 *     dst.z = texture\_depth(unit, lod)
 *     dst.w = texture\_levels(unit)
 *
 * dst.xyz map to NIR txs opcode, and dst.w maps to query_levels
 */
static nir_def *
ttn_txq(struct ttn_compile *c, nir_def **src)
{
   nir_builder *b = &c->build;
   struct tgsi_full_instruction *tgsi_inst = &c->token->FullInstruction;
   nir_tex_instr *txs, *qlv;

   txs = nir_tex_instr_create(b->shader, 2);
   txs->op = nir_texop_txs;
   txs->dest_type = nir_type_uint32;
   txs->can_speculate = true;
   get_texture_info(tgsi_inst->Texture.Texture,
                    &txs->sampler_dim, &txs->is_shadow, &txs->is_array);

   qlv = nir_tex_instr_create(b->shader, 1);
   qlv->op = nir_texop_query_levels;
   qlv->dest_type = nir_type_uint32;
   qlv->can_speculate = true;
   get_texture_info(tgsi_inst->Texture.Texture,
                    &qlv->sampler_dim, &qlv->is_shadow, &qlv->is_array);

   assert(tgsi_inst->Src[1].Register.File == TGSI_FILE_SAMPLER);
   /* 与 ttn_tex() 相同，只按基址取采样器，相对下标回错。 */
   if (tgsi_inst->Src[1].Register.Indirect) {
      ttn_failf(c, "indirect sampler / resource index (TXQ on SAMP[%u])",
                tgsi_inst->Src[1].Register.Index);
      return NULL;
   }
   int sview = tgsi_inst->Src[1].Register.Index;

   nir_alu_type sampler_type =
      sview < c->num_samp_types ? c->samp_types[sview] : nir_type_float32;

   nir_variable *var =
      get_sampler_var(c, sview, txs->sampler_dim,
                      txs->is_shadow,
                      txs->is_array,
                      base_type_for_alu_type(sampler_type),
                      nir_texop_txs);

   nir_deref_instr *deref = nir_build_deref_var(b, var);

   txs->src[0] = nir_tex_src_for_ssa(nir_tex_src_texture_deref,
                                     &deref->def);

   qlv->src[0] = nir_tex_src_for_ssa(nir_tex_src_texture_deref,
                                     &deref->def);

   /* lod: */
   txs->src[1] = nir_tex_src_for_ssa(nir_tex_src_lod,
                                     ttn_channel(b, src[0], X));

   nir_def_init(&txs->instr, &txs->def, nir_tex_instr_dest_size(txs), 32);
   nir_builder_instr_insert(b, &txs->instr);

   nir_def_init(&qlv->instr, &qlv->def, 1, 32);
   nir_builder_instr_insert(b, &qlv->instr);

   return nir_vector_insert_imm(b,
                                nir_pad_vector_imm_int(b, &txs->def, 0, 4),
                                &qlv->def, 3);
}

/*
 * D3D10 风格的纹理采样（SAMPLE*、SAMPLE_I*、SVIEWINFO），由 d3d10umd 前端发出：
 * 纹理是一个 SVIEW 操作数，其声明带有目标与返回类型（指令自身的目标是
 * TGSI_TEXTURE_UNKNOWN）；采样器（若有）是单独的 SAMP 操作数。
 * 纹理与采样器各有自己的 uniform 变量，使 nir_lower_samplers 分别解析
 * texture_index 与 sampler_index。
 */
static nir_variable *
get_sview_var(struct ttn_compile *c, unsigned sview, enum glsl_sampler_dim dim,
              bool is_array, nir_texop op)
{
   assert(sview < ARRAY_SIZE(c->sview_vars) && sview < c->num_samp_types);
   nir_variable *var = c->sview_vars[sview];

   if (!var) {
      const struct glsl_type *type =
         glsl_texture_type(dim, is_array,
                           base_type_for_alu_type(c->samp_types[sview]));
      var = nir_variable_create(c->build.shader, nir_var_uniform, type,
                                "texture");
      var->data.binding = sview;
      var->data.explicit_binding = true;

      c->sview_vars[sview] = var;
      c->num_samplers = MAX2(c->num_samplers, sview + 1);
      BITSET_SET(c->build.shader->info.textures_used, sview);
   }
   if (op == nir_texop_txf || op == nir_texop_txf_ms)
      BITSET_SET(c->build.shader->info.textures_used_by_txf, sview);

   return var;
}

static nir_variable *
get_bare_sampler_var(struct ttn_compile *c, unsigned samp, bool is_shadow)
{
   assert(samp < ARRAY_SIZE(c->bare_samplers));
   nir_variable *var = c->bare_samplers[samp];

   if (!var) {
      const struct glsl_type *type = is_shadow ? glsl_bare_shadow_sampler_type()
                                               : glsl_bare_sampler_type();
      var = nir_variable_create(c->build.shader, nir_var_uniform, type,
                                "sampler");
      var->data.binding = samp;
      var->data.explicit_binding = true;

      c->bare_samplers[samp] = var;
      BITSET_SET(c->build.shader->info.samplers_used, samp);
   }

   return var;
}

/* 相对下标 t[r + n]、s[r + n] 在运行时可以落到 n 之后的任一槽，只登记基址时
 * 驱动按 textures_used 定的描述符表比实际访问的短（panfrost 的 texture_count
 * 取 BITSET_LAST_BIT(textures_used)），动态下标就读到表外，而不是 D3D 规定的
 * 未绑定资源。所以从 n 起到能落到的最后一个槽都登记。 */
static void
ttn_mark_indirect_sviews(struct ttn_compile *c, unsigned sview, nir_texop op)
{
   shader_info *info = &c->build.shader->info;

   for (unsigned i = sview; i < c->indirect_sview_slots; i++) {
      BITSET_SET(info->textures_used, i);
      if (op == nir_texop_txf || op == nir_texop_txf_ms)
         BITSET_SET(info->textures_used_by_txf, i);
   }
   if (sview < c->indirect_sview_slots)
      c->num_samplers = MAX2(c->num_samplers, c->indirect_sview_slots);
}

static void
ttn_mark_indirect_samplers(struct ttn_compile *c, unsigned samp)
{
   for (unsigned i = samp; i < c->indirect_sampler_slots; i++)
      BITSET_SET(c->build.shader->info.samplers_used, i);
}

/* SAMPLE dst, coord, sview, samp
 * SAMPLE_B / SAMPLE_C / SAMPLE_C_LZ / SAMPLE_L：另加 src3.x = bias / ref / ref / lod
 * SAMPLE_D：另加 src3 = ddx、src4 = ddy
 * SAMPLE_I dst, coord, sview：整数坐标，coord.w = lod（缓冲不用）
 * SAMPLE_I_MS dst, coord, sview, sample
 * SM 4.1（FL 10_1）：
 * GATHER4 dst, coord, sview, samp：一个通道在双线性覆盖范围内的四个纹素；
 *   通道取采样器操作数的 X swizzle（D3D10.1 的 gather4 总是读红色通道，
 *   SM 5 在采样器操作数上选择）。
 * LOD dst, coord, sview, samp：(钳位后的 LOD, 未钳位的 LOD, 0, 0)；coord
 *   不含数组层。
 * sview 操作数的 swizzle 作用于结果。
 */
static nir_def *
ttn_sample(struct ttn_compile *c, nir_def **src)
{
   nir_builder *b = &c->build;
   struct tgsi_full_instruction *tgsi_inst = &c->token->FullInstruction;
   unsigned opcode = tgsi_inst->Instruction.Opcode;
   struct tgsi_src_register *sview_reg = &tgsi_inst->Src[1].Register;

   assert(sview_reg->File == TGSI_FILE_SAMPLER_VIEW);
   unsigned sview = sview_reg->Index;
   assert(sview < c->num_samp_types);

   enum glsl_sampler_dim dim;
   bool is_array, target_shadow;
   get_texture_info(c->sview_targets[sview], &dim, &target_shadow, &is_array);

   nir_texop op;
   bool is_shadow = false, has_sampler = true;
   unsigned num_srcs = 1; /* coord */

   switch (opcode) {
   case TGSI_OPCODE_SAMPLE:
      op = nir_texop_tex;
      break;
   case TGSI_OPCODE_SAMPLE_B:
      op = nir_texop_txb;
      num_srcs += 1;
      break;
   case TGSI_OPCODE_SAMPLE_C:
      /* gather4_c / gather4_po_c 带比较值时用带阴影目标的
       * SAMPLE_C 作为载体（四个源：coord、SVIEW、SAMP、比较值）。D3D10 风格
       * 的普通 SAMPLE_C 不写指令目标（TGSI_TEXTURE_UNKNOWN），所以看到阴影
       * 目标就按 PCF gather 处理。 */
      op = tgsi_inst->Texture.Texture != TGSI_TEXTURE_UNKNOWN
              ? nir_texop_tg4 : nir_texop_tex;
      is_shadow = true;
      num_srcs += 1;
      break;
   case TGSI_OPCODE_SAMPLE_C_LZ:
      op = nir_texop_txl;
      is_shadow = true;
      num_srcs += 2;
      break;
   case TGSI_OPCODE_SAMPLE_L:
      op = nir_texop_txl;
      num_srcs += 1;
      break;
   case TGSI_OPCODE_SAMPLE_D:
      op = nir_texop_txd;
      num_srcs += 2;
      break;
   case TGSI_OPCODE_SAMPLE_I:
   case TGSI_OPCODE_SAMPLE_I_MS:
      op = dim == GLSL_SAMPLER_DIM_MS ? nir_texop_txf_ms : nir_texop_txf;
      has_sampler = false;
      if (dim != GLSL_SAMPLER_DIM_BUF)
         num_srcs += 1; /* lod or ms_index */
      break;
   case TGSI_OPCODE_GATHER4:
      op = nir_texop_tg4;
      break;
   case TGSI_OPCODE_LOD:
      op = nir_texop_lod;
      break;
   default:
      UNREACHABLE("not a SAMPLE* opcode");
   }

   num_srcs += has_sampler ? 2 : 1; /* texture (+ sampler) deref */
   /* 相对下标另占一个偏移源。采样视图的 Index 是引用的
    * 声明（目标与返回类型），运行时资源号 = Index + 相对寄存器值，与
    * nir_tex_src_texture_offset 的语义一致。 */
   if (sview_reg->Indirect)
      num_srcs++;
   if (has_sampler && tgsi_inst->Src[2].Register.Indirect)
      num_srcs++;
   num_srcs += tgsi_inst->Texture.NumOffsets;

   nir_tex_instr *instr = nir_tex_instr_create(b->shader, num_srcs);
   instr->op = op;
   instr->can_speculate = true; /* No shaders come from SPIR-V or GLSL. */
   instr->sampler_dim = dim;
   instr->is_array = is_array;
   instr->is_shadow = is_shadow;
   instr->dest_type = is_shadow || op == nir_texop_lod ? nir_type_float32
                                                       : c->samp_types[sview];

   /* 不含数组层的坐标分量数，即导数的分量数 */
   unsigned dim_comps = glsl_get_sampler_dim_coordinate_components(dim);
   /* LOD 不含数组层（textureQueryLod 与 D3D10.1 的 lod） */
   instr->coord_components = dim_comps + (op == nir_texop_lod ? 0 : is_array);

   if (op == nir_texop_tg4 && !is_shadow) {
      struct tgsi_src_register *samp_reg = &tgsi_inst->Src[2].Register;
      instr->component = samp_reg->SwizzleX;
   }

   unsigned n = 0;
   nir_variable *tex_var = get_sview_var(c, sview, dim, is_array, op);
   instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_texture_deref,
                                         &nir_build_deref_var(b, tex_var)->def);
   if (sview_reg->Indirect) {
      ttn_mark_indirect_sviews(c, sview, op);
      instr->src[n++] =
         nir_tex_src_for_ssa(nir_tex_src_texture_offset,
                             ttn_src_for_indirect(c, &tgsi_inst->Src[1].Indirect));
   }
   if (has_sampler) {
      struct tgsi_src_register *samp_reg = &tgsi_inst->Src[2].Register;
      assert(samp_reg->File == TGSI_FILE_SAMPLER);
      nir_variable *samp_var = get_bare_sampler_var(c, samp_reg->Index, is_shadow);
      instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_sampler_deref,
                                            &nir_build_deref_var(b, samp_var)->def);
      if (samp_reg->Indirect) {
         ttn_mark_indirect_samplers(c, samp_reg->Index);
         instr->src[n++] =
            nir_tex_src_for_ssa(nir_tex_src_sampler_offset,
                                ttn_src_for_indirect(c, &tgsi_inst->Src[2].Indirect));
      }
   }

   instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_coord,
                                         nir_trim_vector(b, src[0], instr->coord_components));

   switch (opcode) {
   case TGSI_OPCODE_SAMPLE_B:
      instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_bias, ttn_channel(b, src[3], X));
      break;
   case TGSI_OPCODE_SAMPLE_C:
      instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_comparator, ttn_channel(b, src[3], X));
      break;
   case TGSI_OPCODE_SAMPLE_C_LZ:
      instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_comparator, ttn_channel(b, src[3], X));
      instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_lod, nir_imm_float(b, 0.0));
      break;
   case TGSI_OPCODE_SAMPLE_L:
      instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_lod, ttn_channel(b, src[3], X));
      break;
   case TGSI_OPCODE_SAMPLE_D:
      instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_ddx, nir_trim_vector(b, src[3], dim_comps));
      instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_ddy, nir_trim_vector(b, src[4], dim_comps));
      break;
   case TGSI_OPCODE_SAMPLE_I:
   case TGSI_OPCODE_SAMPLE_I_MS:
      if (op == nir_texop_txf_ms) {
         nir_def *sample = opcode == TGSI_OPCODE_SAMPLE_I_MS
                              ? ttn_channel(b, src[2], X) : nir_imm_int(b, 0);
         instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_ms_index, sample);
      } else if (dim != GLSL_SAMPLER_DIM_BUF) {
         instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_lod, ttn_channel(b, src[0], W));
      }
      break;
   default:
      break;
   }

   for (unsigned i = 0; i < tgsi_inst->Texture.NumOffsets; i++) {
      struct tgsi_texture_offset *tex_offset = &tgsi_inst->TexOffsets[i];
      nir_alu_src offset;

      memset(&offset, 0, sizeof(offset));
      offset.src = ttn_src_for_file_and_index(c, tex_offset->File,
                                              tex_offset->Index,
                                              NULL, NULL, NULL, true);
      offset.swizzle[0] = tex_offset->SwizzleX;
      offset.swizzle[1] = tex_offset->SwizzleY;
      offset.swizzle[2] = tex_offset->SwizzleZ;
      offset.swizzle[3] = TGSI_SWIZZLE_W;

      instr->src[n++] = nir_tex_src_for_ssa(nir_tex_src_offset,
                                            nir_mov_alu(b, offset, dim_comps));
   }

   assert(n == instr->num_srcs);

   nir_def_init(&instr->instr, &instr->def, nir_tex_instr_dest_size(instr), 32);
   nir_builder_instr_insert(b, &instr->instr);

   unsigned swiz[4] = {sview_reg->SwizzleX, sview_reg->SwizzleY,
                       sview_reg->SwizzleZ, sview_reg->SwizzleW};
   return nir_swizzle(b, nir_pad_vector_imm_int(b, &instr->def, 0, 4), swiz, 4);
}

/* SVIEWINFO dst, lod, sview：dst.xyz 为第 lod 级 mip 的尺寸，dst.w 为 mip 级数，
 * 均为 uint（忽略 sview 的 swizzle，见 tgsi.rst）。
 *
 * D3D 的 resinfo 对越界的 mip 号给 xyz = 0，w 仍是级数（D3D11 功能规范
 * 22.4.14 Restrictions 4）；gallivm 对同一条 TGSI 也这样做
 * [参考: mesa/src/mesa-26.0.8/src/gallium/auxiliary/gallivm/lp_bld_sample_soa.c]。
 * mip 号是无符号数，lod >= levels 即越界。
 *
 * 相对下标的采样视图（SM5 的 resinfo t[r + n]）与 ttn_sample 同一写法：txs 与
 * query_levels 各带一个 nir_tex_src_texture_offset（运行时槽号 = Index + 相对
 * 寄存器值），目标与返回类型取 Index 那条声明，并把从 Index 起能落到的槽登记进
 * textures_used。驱动按动态槽号回尺寸（panfrost 见 pan_nir_lower_sysvals.c 的
 * 逐槽表）。
 */
static nir_def *
ttn_sviewinfo(struct ttn_compile *c, nir_def **src)
{
   nir_builder *b = &c->build;
   struct tgsi_full_instruction *tgsi_inst = &c->token->FullInstruction;
   struct tgsi_src_register *sview_reg = &tgsi_inst->Src[1].Register;

   assert(sview_reg->File == TGSI_FILE_SAMPLER_VIEW);
   unsigned sview = sview_reg->Index;
   nir_def *sview_offset = NULL;
   if (sview_reg->Indirect) {
      ttn_mark_indirect_sviews(c, sview, nir_texop_txs);
      sview_offset = ttn_src_for_indirect(c, &tgsi_inst->Src[1].Indirect);
   }
   assert(sview < c->num_samp_types);

   enum glsl_sampler_dim dim;
   bool is_array, target_shadow;
   get_texture_info(c->sview_targets[sview], &dim, &target_shadow, &is_array);
   bool has_lod = dim != GLSL_SAMPLER_DIM_BUF && dim != GLSL_SAMPLER_DIM_MS;

   nir_variable *var = get_sview_var(c, sview, dim, is_array, nir_texop_txs);
   nir_deref_instr *deref = nir_build_deref_var(b, var);
   nir_def *lod = has_lod ? ttn_channel(b, src[0], X) : NULL;

   nir_tex_instr *txs =
      nir_tex_instr_create(b->shader, 1 + !!lod + !!sview_offset);
   unsigned n = 0;
   txs->op = nir_texop_txs;
   txs->dest_type = nir_type_uint32;
   txs->can_speculate = true;
   txs->sampler_dim = dim;
   txs->is_array = is_array;
   txs->src[n++] = nir_tex_src_for_ssa(nir_tex_src_texture_deref, &deref->def);
   if (sview_offset)
      txs->src[n++] =
         nir_tex_src_for_ssa(nir_tex_src_texture_offset, sview_offset);
   if (lod)
      txs->src[n++] = nir_tex_src_for_ssa(nir_tex_src_lod, lod);
   nir_def_init(&txs->instr, &txs->def, nir_tex_instr_dest_size(txs), 32);
   nir_builder_instr_insert(b, &txs->instr);

   nir_def *size = nir_pad_vector_imm_int(b, &txs->def, 0, 4);
   nir_def *levels;
   if (has_lod) {
      nir_tex_instr *qlv =
         nir_tex_instr_create(b->shader, 1 + !!sview_offset);
      qlv->op = nir_texop_query_levels;
      qlv->dest_type = nir_type_uint32;
      qlv->can_speculate = true;
      qlv->sampler_dim = dim;
      qlv->is_array = is_array;
      qlv->src[0] = nir_tex_src_for_ssa(nir_tex_src_texture_deref, &deref->def);
      if (sview_offset)
         qlv->src[1] =
            nir_tex_src_for_ssa(nir_tex_src_texture_offset, sview_offset);
      nir_def_init(&qlv->instr, &qlv->def, 1, 32);
      nir_builder_instr_insert(b, &qlv->instr);
      levels = &qlv->def;
      size = nir_bcsel(b, nir_uge(b, lod, levels), nir_imm_ivec4(b, 0, 0, 0, 0),
                       size);
   } else {
      levels = nir_imm_int(b, 1);
   }

   return nir_vector_insert_imm(b, size, levels, 3);
}

/* 采样视图的采样数（uint，非多重采样的一律为 1）。
 * 相对下标的采样视图带 `indirect`（与 ttn_sviewinfo 同一写法）：
 * texture_samples 另带 nir_tex_src_texture_offset，目标取 Index 那条声明；
 * 那条声明不是多重采样时整组按 1 回答，与常量下标相同。
 */
static nir_def *
ttn_sview_samples(struct ttn_compile *c, unsigned sview,
                  struct tgsi_ind_register *indirect)
{
   nir_builder *b = &c->build;

   assert(sview < c->num_samp_types);

   enum glsl_sampler_dim dim;
   bool is_array, target_shadow;
   get_texture_info(c->sview_targets[sview], &dim, &target_shadow, &is_array);
   if (dim != GLSL_SAMPLER_DIM_MS)
      return nir_imm_int(b, 1);

   nir_variable *var = get_sview_var(c, sview, dim, is_array,
                                     nir_texop_texture_samples);
   nir_deref_instr *deref = nir_build_deref_var(b, var);

   nir_tex_instr *tex = nir_tex_instr_create(b->shader, 1 + !!indirect);
   tex->op = nir_texop_texture_samples;
   tex->dest_type = nir_type_uint32;
   tex->can_speculate = true;
   tex->sampler_dim = dim;
   tex->is_array = is_array;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_texture_deref, &deref->def);
   if (indirect) {
      ttn_mark_indirect_sviews(c, sview, nir_texop_texture_samples);
      tex->src[1] = nir_tex_src_for_ssa(nir_tex_src_texture_offset,
                                        ttn_src_for_indirect(c, indirect));
   }
   nir_def_init(&tex->instr, &tex->def, 1, 32);
   nir_builder_instr_insert(b, &tex->instr);
   return &tex->def;
}

/* D3D10.1 对资源的 sampleinfo：
 * SAMPLE_INFO dst, sview, (unused)：dst = (samples, 0, 0, 0)，uint，再应用
 * sview 的 swizzle。渲染目标的采样数（"sampleinfo rasterizer"）由 d3d10umd
 * 从常量缓冲读取，d3d10umd 不对它发出这条指令。
 */
static nir_def *
ttn_sample_info(struct ttn_compile *c, nir_def **src)
{
   nir_builder *b = &c->build;
   struct tgsi_full_instruction *tgsi_inst = &c->token->FullInstruction;
   struct tgsi_src_register *sview_reg = &tgsi_inst->Src[0].Register;

   if (sview_reg->File != TGSI_FILE_SAMPLER_VIEW) {
      ttn_failf(c, "SAMPLE_INFO source is not a sampler view (%s[%u])",
                tgsi_file_name(sview_reg->File), sview_reg->Index);
      return NULL;
   }
   /* 相对下标的采样视图落成 texture_offset（ttn_sview_samples）。 */
   nir_def *zero = nir_imm_int(b, 0);
   nir_def *v = nir_vec4(b,
                         ttn_sview_samples(c, sview_reg->Index,
                                           sview_reg->Indirect
                                              ? &tgsi_inst->Src[0].Indirect
                                              : NULL),
                         zero, zero, zero);
   unsigned swiz[4] = {sview_reg->SwizzleX, sview_reg->SwizzleY,
                       sview_reg->SwizzleZ, sview_reg->SwizzleW};
   return nir_swizzle(b, v, swiz, 4);
}

/* D3D10.1 的 samplepos：
 * SAMPLE_POS dst, source, index：dst = (x, y, 0, 0)，即第 index.x 个采样点在
 * [0, 1] 中的位置，0.5 为像素中心（tgsi.rst）。source 是采样视图（取其采样数），
 * 或者是 .x 存放渲染目标采样数的任意其他寄存器（d3d10umd 表示"渲染目标"的形式）。
 * 位置采用 D3D 标准样式（D3D11_STANDARD_MULTISAMPLE_PATTERN，单位 1/16 像素）。
 * Mali 在 1/2/4/8/16 个采样时的样式与之完全相同
 * （src/panfrost/lib/pan_samples.c：ROTATED_2X/4X、D3D_8X/16X）；llvmpipe 的 4x
 * 也相同。下标超出采样数，或采样数没有标准样式时，返回像素中心。
 */
static nir_def *
ttn_sample_pos(struct ttn_compile *c, nir_def **src)
{
   static const int8_t pos16[31][2] = {
      /* 1 */  {0, 0},
      /* 2 */  {4, 4}, {-4, -4},
      /* 4 */  {-2, -6}, {6, -2}, {-6, 2}, {2, 6},
      /* 8 */  {1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7},
               {7, -7},
      /* 16 */ {1, 1}, {-1, -3}, {-3, 2}, {4, -1}, {-5, -2}, {2, 5}, {5, 3},
               {3, -5}, {-2, 6}, {0, -7}, {-4, -6}, {-6, 4}, {-8, 0}, {7, -4},
               {6, 7}, {-7, -8},
   };
   nir_builder *b = &c->build;
   struct tgsi_full_instruction *tgsi_inst = &c->token->FullInstruction;
   struct tgsi_src_register *src_reg = &tgsi_inst->Src[0].Register;
   nir_def *count;

   if (src_reg->File == TGSI_FILE_SAMPLER_VIEW) {
      /* 与 SAMPLE_INFO 相同，相对下标的采样视图落成 texture_offset。 */
      count = ttn_sview_samples(c, src_reg->Index,
                                src_reg->Indirect ? &tgsi_inst->Src[0].Indirect
                                                  : NULL);
   } else {
      count = nir_channel(b, src[0], 0);
   }

   nir_def *idx = nir_channel(b, src[1], 0);

   /* 表中依次存放 1、2、4、8、16 个采样的样式：n 个采样的样式从第 n - 1
    * 项开始 */
   nir_def *entry = nir_iadd(b, nir_iadd_imm(b, count, -1), idx);
   nir_def *x = nir_imm_float(b, 0.5f), *y = nir_imm_float(b, 0.5f);
   for (unsigned k = 0; k < ARRAY_SIZE(pos16); k++) {
      nir_def *hit = nir_ieq_imm(b, entry, k);
      x = nir_bcsel(b, hit, nir_imm_float(b, (pos16[k][0] + 8) / 16.0f), x);
      y = nir_bcsel(b, hit, nir_imm_float(b, (pos16[k][1] + 8) / 16.0f), y);
   }

   nir_def *pow2 = nir_ieq_imm(b, nir_iand(b, count, nir_iadd_imm(b, count, -1)), 0);
   nir_def *valid = nir_iand(b, nir_iand(b, pow2, nir_ult_imm(b, count, 17)),
                             nir_iand(b, nir_ine_imm(b, count, 0),
                                      nir_ult(b, idx, count)));
   x = nir_bcsel(b, valid, x, nir_imm_float(b, 0.5f));
   y = nir_bcsel(b, valid, y, nir_imm_float(b, 0.5f));

   nir_def *zero = nir_imm_float(b, 0.0f);
   nir_def *v = nir_vec4(b, x, y, zero, zero);
   if (src_reg->File != TGSI_FILE_SAMPLER_VIEW)
      return v;
   unsigned swiz[4] = {src_reg->SwizzleX, src_reg->SwizzleY,
                       src_reg->SwizzleZ, src_reg->SwizzleW};
   return nir_swizzle(b, v, swiz, 4);
}

static enum glsl_base_type
get_image_base_type(struct tgsi_full_instruction *tgsi_inst)
{
   const struct util_format_description *desc =
      util_format_description(tgsi_inst->Memory.Format);

   if (desc->channel[0].pure_integer) {
      if (desc->channel[0].type == UTIL_FORMAT_TYPE_SIGNED)
         return GLSL_TYPE_INT;
      else
         return GLSL_TYPE_UINT;
   }
   return GLSL_TYPE_FLOAT;
}

static enum gl_access_qualifier
get_mem_qualifier(struct tgsi_full_instruction *tgsi_inst)
{
   enum gl_access_qualifier access = 0;

   if (tgsi_inst->Memory.Qualifier & TGSI_MEMORY_COHERENT)
      access |= ACCESS_COHERENT;
   if (tgsi_inst->Memory.Qualifier & TGSI_MEMORY_RESTRICT)
      access |= ACCESS_RESTRICT;
   if (tgsi_inst->Memory.Qualifier & TGSI_MEMORY_VOLATILE)
      access |= ACCESS_VOLATILE;
   if (tgsi_inst->Memory.Qualifier & TGSI_MEMORY_STREAM_CACHE_POLICY)
      access |= ACCESS_NON_TEMPORAL;

   return access;
}

/* TGSI 的原子操作码到 NIR 原子操作的一对一映射
 * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
 */
static nir_atomic_op
ttn_atomic_op(unsigned tgsi_op)
{
   switch (tgsi_op) {
   case TGSI_OPCODE_ATOMUADD:
      return nir_atomic_op_iadd;
   case TGSI_OPCODE_ATOMXCHG:
      return nir_atomic_op_xchg;
   case TGSI_OPCODE_ATOMAND:
      return nir_atomic_op_iand;
   case TGSI_OPCODE_ATOMOR:
      return nir_atomic_op_ior;
   case TGSI_OPCODE_ATOMXOR:
      return nir_atomic_op_ixor;
   case TGSI_OPCODE_ATOMUMIN:
      return nir_atomic_op_umin;
   case TGSI_OPCODE_ATOMUMAX:
      return nir_atomic_op_umax;
   case TGSI_OPCODE_ATOMIMIN:
      return nir_atomic_op_imin;
   case TGSI_OPCODE_ATOMIMAX:
      return nir_atomic_op_imax;
   case TGSI_OPCODE_ATOMCAS:
      return nir_atomic_op_cmpxchg;
   default:
      UNREACHABLE("unexpected atomic opcode");
   }
}

/* 把图像的 deref 形式换成图像下标形式。
 *
 * 上游 tgsi_to_nir 照 GLSL 的做法，给图像建 nir_var_image 变量，再把变量的
 * deref 当 src[0] 传给 image_deref_*。panfrost 的后端只认非 deref 的 image_*：
 * Valhall 的取数与写入按 image_load / image_store 分派
 *（bifrost_compile.c），而缓冲图像要先经 lower_buf_image_access
 *（bifrost_compile.c）换成纹素缓冲取数，那个 pass 也只认非 deref。
 * 本项目没有 GLSL 的 gl_nir_lower_images 那一步，所以在这里按它的做法把 src[0]
 * 换成图像下标（nir.c），range_base 保持 0。
 *
 * 图像变量仍然建出来：nir->info.num_images 与声明过的槽位要靠它，变量本身在
 * 优化时按未使用删掉。 */
static void
ttn_image_index_form(nir_intrinsic_instr *instr, nir_def *index)
{
   nir_rewrite_image_intrinsic(instr, index, false);
}

static nir_def *
ttn_mem(struct ttn_compile *c, nir_def **src)
{
   nir_builder *b = &c->build;
   struct tgsi_full_instruction *tgsi_inst = &c->token->FullInstruction;
   nir_intrinsic_instr *instr = NULL;
   unsigned resource_index, addr_src_index, file;
   /* 原子指令只出一个分量，与载入的写掩码无关
    * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
    */
   bool is_atomic = false;

   switch (tgsi_inst->Instruction.Opcode) {
   case TGSI_OPCODE_LOAD:
      assert(!tgsi_inst->Src[0].Register.Indirect);
      resource_index = tgsi_inst->Src[0].Register.Index;
      file = tgsi_inst->Src[0].Register.File;
      addr_src_index = 1;
      break;
   case TGSI_OPCODE_RESQ:
      /* RESQ 只有一个资源操作数，尺寸由资源本身决定
       * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
       */
      assert(!tgsi_inst->Src[0].Register.Indirect);
      resource_index = tgsi_inst->Src[0].Register.Index;
      file = tgsi_inst->Src[0].Register.File;
      addr_src_index = 0;
      break;
   case TGSI_OPCODE_STORE:
      assert(!tgsi_inst->Dst[0].Register.Indirect);
      resource_index = tgsi_inst->Dst[0].Register.Index;
      file = tgsi_inst->Dst[0].Register.File;
      addr_src_index = 0;
      break;
   case TGSI_OPCODE_ATOMUADD:
   case TGSI_OPCODE_ATOMXCHG:
   case TGSI_OPCODE_ATOMCAS:
   case TGSI_OPCODE_ATOMAND:
   case TGSI_OPCODE_ATOMOR:
   case TGSI_OPCODE_ATOMXOR:
   case TGSI_OPCODE_ATOMUMIN:
   case TGSI_OPCODE_ATOMUMAX:
   case TGSI_OPCODE_ATOMIMIN:
   case TGSI_OPCODE_ATOMIMAX:
      /* src[0] 是资源，src[1] 是偏移，值从 src[2] 起
       * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
       */
      assert(!tgsi_inst->Src[0].Register.Indirect);
      resource_index = tgsi_inst->Src[0].Register.Index;
      file = tgsi_inst->Src[0].Register.File;
      addr_src_index = 1;
      is_atomic = true;
      break;
   default:
      UNREACHABLE("unexpected memory opcode");
   }

   /* 图像 intrinsic 在插进控制流之后换成下标形式，见
    * ttn_image_index_form。下标常量要在取数指令之前建，游标插入会把常量排到
    * 取数指令后面，破坏 SSA 的支配关系。 */
   nir_def *image_index = file == TGSI_FILE_IMAGE ?
      nir_imm_int(b, resource_index) : NULL;

   if (file == TGSI_FILE_BUFFER) {
      nir_intrinsic_op op;

      switch (tgsi_inst->Instruction.Opcode) {
      case TGSI_OPCODE_LOAD:
         op = nir_intrinsic_load_ssbo;
         break;
      case TGSI_OPCODE_STORE:
         op = nir_intrinsic_store_ssbo;
         break;
      /* 着色器缓冲上的原子（追加与消耗计数器）。ssbo_atomic
       * 的源是 { 缓冲槽, 字节偏移, 值 }，ssbo_atomic_swap 是
       * { 缓冲槽, 字节偏移, 比较值, 值 }（nir_intrinsics.py）。 */
      case TGSI_OPCODE_ATOMCAS:
         op = nir_intrinsic_ssbo_atomic_swap;
         break;
      case TGSI_OPCODE_ATOMUADD:
      case TGSI_OPCODE_ATOMXCHG:
      case TGSI_OPCODE_ATOMAND:
      case TGSI_OPCODE_ATOMOR:
      case TGSI_OPCODE_ATOMXOR:
      case TGSI_OPCODE_ATOMUMIN:
      case TGSI_OPCODE_ATOMUMAX:
      case TGSI_OPCODE_ATOMIMIN:
      case TGSI_OPCODE_ATOMIMAX:
         op = nir_intrinsic_ssbo_atomic;
         break;
      default:
         /* 其余的缓冲内存操作还没有翻译。回错并写原因，
          * 不中止进程。
          */
         ttn_failf(c, "unsupported buffer memory opcode %s on BUFFER[%u]",
                   tgsi_get_opcode_name(tgsi_inst->Instruction.Opcode),
                   resource_index);
         return NULL;
      }

      add_ssbo_var(c, resource_index);

      instr = nir_intrinsic_instr_create(b->shader, op);
      if (!is_atomic)
         instr->num_components =
            util_last_bit(tgsi_inst->Dst[0].Register.WriteMask);
      if (is_atomic)
         nir_intrinsic_set_access(instr, ACCESS_ATOMIC | ACCESS_COHERENT);
      else
         nir_intrinsic_set_access(instr, get_mem_qualifier(tgsi_inst));
      if (!is_atomic)
         nir_intrinsic_set_align(instr, 4, 0);

      unsigned i = 0;
      if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_STORE)
         instr->src[i++] = nir_src_for_ssa(nir_swizzle(b, src[1], SWIZ(X, Y, Z, W),
                                                       instr->num_components));
      instr->src[i++] = nir_src_for_ssa(nir_imm_int(b, resource_index));
      instr->src[i++] = nir_src_for_ssa(ttn_channel(b, src[addr_src_index], X));

      if (is_atomic) {
         nir_intrinsic_set_atomic_op(instr,
                                     ttn_atomic_op(tgsi_inst->Instruction.Opcode));
         if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_ATOMCAS) {
            /* TGSI ATOMCAS 先收比较值再收写入值；NIR 的 ssbo_atomic_swap
             * 同序（nir_lower_atomics.c）。 */
            instr->src[2] = nir_src_for_ssa(ttn_channel(b, src[2], X));
            instr->src[3] = nir_src_for_ssa(ttn_channel(b, src[3], X));
         } else {
            instr->src[2] = nir_src_for_ssa(ttn_channel(b, src[2], X));
         }
      }

      if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_STORE)
         nir_intrinsic_set_write_mask(instr, tgsi_inst->Dst[0].Register.WriteMask);

   } else if (file == TGSI_FILE_MEMORY) {
      /* 组内共享内存的载入、写入与原子，全部按字节偏移访问
       * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
       */
      nir_intrinsic_op op;

      switch (tgsi_inst->Instruction.Opcode) {
      case TGSI_OPCODE_LOAD:
         op = nir_intrinsic_load_shared;
         break;
      case TGSI_OPCODE_STORE:
         op = nir_intrinsic_store_shared;
         break;
      case TGSI_OPCODE_ATOMCAS:
         op = nir_intrinsic_shared_atomic_swap;
         break;
      case TGSI_OPCODE_ATOMUADD:
      case TGSI_OPCODE_ATOMXCHG:
      case TGSI_OPCODE_ATOMAND:
      case TGSI_OPCODE_ATOMOR:
      case TGSI_OPCODE_ATOMXOR:
      case TGSI_OPCODE_ATOMUMIN:
      case TGSI_OPCODE_ATOMUMAX:
      case TGSI_OPCODE_ATOMIMIN:
      case TGSI_OPCODE_ATOMIMAX:
         op = nir_intrinsic_shared_atomic;
         break;
      default:
         UNREACHABLE("unexpected shared memory opcode");
      }

      instr = nir_intrinsic_instr_create(b->shader, op);
      nir_intrinsic_set_base(instr, 0);

      switch (tgsi_inst->Instruction.Opcode) {
      case TGSI_OPCODE_LOAD:
         instr->num_components =
            util_last_bit(tgsi_inst->Dst[0].Register.WriteMask);
         instr->src[0] =
            nir_src_for_ssa(ttn_channel(b, src[addr_src_index], X));
         nir_intrinsic_set_access(instr, get_mem_qualifier(tgsi_inst));
         nir_intrinsic_set_align(instr, 4, 0);
         break;
      case TGSI_OPCODE_STORE:
         instr->num_components =
            util_last_bit(tgsi_inst->Dst[0].Register.WriteMask);
         instr->src[0] =
            nir_src_for_ssa(nir_swizzle(b, src[1], SWIZ(X, Y, Z, W),
                                        instr->num_components));
         instr->src[1] =
            nir_src_for_ssa(ttn_channel(b, src[addr_src_index], X));
         nir_intrinsic_set_access(instr, get_mem_qualifier(tgsi_inst));
         nir_intrinsic_set_write_mask(instr,
                                      tgsi_inst->Dst[0].Register.WriteMask);
         nir_intrinsic_set_align(instr, 4, 0);
         break;
      case TGSI_OPCODE_ATOMCAS:
         instr->src[0] =
            nir_src_for_ssa(ttn_channel(b, src[addr_src_index], X));
         instr->src[1] = nir_src_for_ssa(ttn_channel(b, src[2], X));
         instr->src[2] = nir_src_for_ssa(ttn_channel(b, src[3], X));
         nir_intrinsic_set_atomic_op(instr,
                                     ttn_atomic_op(tgsi_inst->Instruction.Opcode));
         break;
      default:
         instr->src[0] =
            nir_src_for_ssa(ttn_channel(b, src[addr_src_index], X));
         instr->src[1] = nir_src_for_ssa(ttn_channel(b, src[2], X));
         nir_intrinsic_set_atomic_op(instr,
                                     ttn_atomic_op(tgsi_inst->Instruction.Opcode));
         break;
      }

   } else if (file == TGSI_FILE_IMAGE) {
      nir_intrinsic_op op;

      switch (tgsi_inst->Instruction.Opcode) {
      case TGSI_OPCODE_LOAD:
         op = nir_intrinsic_image_deref_load;
         break;
      case TGSI_OPCODE_RESQ:
         /* RESQ 取图像尺寸（移植自 virtio-win-mesa 的
          * tgsi_to_nir.c）。
          */
         op = nir_intrinsic_image_deref_size;
         break;
      case TGSI_OPCODE_STORE:
         op = nir_intrinsic_image_deref_store;
         break;
      case TGSI_OPCODE_ATOMCAS:
         op = nir_intrinsic_image_deref_atomic_swap;
         break;
      case TGSI_OPCODE_ATOMUADD:
      case TGSI_OPCODE_ATOMXCHG:
      case TGSI_OPCODE_ATOMAND:
      case TGSI_OPCODE_ATOMOR:
      case TGSI_OPCODE_ATOMXOR:
      case TGSI_OPCODE_ATOMUMIN:
      case TGSI_OPCODE_ATOMUMAX:
      case TGSI_OPCODE_ATOMIMIN:
      case TGSI_OPCODE_ATOMIMAX:
         op = nir_intrinsic_image_deref_atomic;
         break;
      default:
         UNREACHABLE("unexpected file opcode");
      }

      instr = nir_intrinsic_instr_create(b->shader, op);

      /* Set the image variable dereference. */
      enum glsl_sampler_dim dim;
      bool is_array;
      get_texture_info(tgsi_inst->Memory.Texture, &dim, NULL, &is_array);

      enum glsl_base_type base_type = get_image_base_type(tgsi_inst);
      enum gl_access_qualifier access = get_mem_qualifier(tgsi_inst);

      nir_variable *image =
         get_image_var(c, resource_index,
                       dim, is_array, base_type, access,
                       tgsi_inst->Memory.Format);
      nir_deref_instr *image_deref = nir_build_deref_var(b, image);
      const struct glsl_type *type = image_deref->type;

      /* 多维与多重采样图像的降级要读这几个常量下标，缺了就按
       * 一维处理（移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
       */
      nir_intrinsic_set_image_dim(instr, dim);
      nir_intrinsic_set_image_array(instr, is_array);
      nir_intrinsic_set_format(instr, tgsi_inst->Memory.Format);
      nir_intrinsic_set_access(instr, image_deref->var->data.access);

      /* 换成下标形式以后没有图像变量的类型可查，取数与写入的
       * 数据类型要从 TGSI 的 Memory.Format 落进 intrinsic。panfrost 的寄存器
       * 格式按 dest_type / src_type 选（bifrost_compile.c），缺了就
       * 断言 "Invalid type for register format"。 */
      nir_alu_type image_type =
         nir_get_nir_type_for_glsl_base_type(base_type);
      if (nir_intrinsic_has_dest_type(instr))
         nir_intrinsic_set_dest_type(instr, image_type);
      if (nir_intrinsic_has_src_type(instr))
         nir_intrinsic_set_src_type(instr, image_type);

      if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_RESQ) {
         /* 尺寸分别是 1、2、3 维加数组层，结果补零到四分量
          * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
          * 分量数按维度的坐标分量计算。若把缓冲
          *（GLSL_SAMPLER_DIM_BUF）当 4 维，panfrost 的 sysval 按分量数推维度，
          * 得到 4 就断言失败（pan_cmdstream.c）；缓冲图像的 RESQ 是 bufinfo
          * 唯一能用的尺寸来源，必须给 1 个分量。
          */
         unsigned size_components = glsl_get_sampler_dim_coordinate_components(dim);
         if (glsl_sampler_type_is_array(type) && size_components < 4)
            size_components++;

         instr->src[0] = nir_src_for_ssa(&image_deref->def);
         instr->src[1] = nir_src_for_ssa(nir_imm_int(b, 0)); /* LOD */
         instr->num_components = size_components;
         nir_def_init(&instr->instr, &instr->def, size_components, 32);
         nir_builder_instr_insert(b, &instr->instr);
         ttn_image_index_form(instr, image_index);
         return nir_pad_vector_imm_int(b, &instr->def, 0, 4);
      }

      instr->src[0] = nir_src_for_ssa(&image_deref->def);
      instr->src[1] = nir_src_for_ssa(src[addr_src_index]);

      /* Set the sample argument, which is undefined for single-sample images. */
      if (glsl_get_sampler_dim(type) == GLSL_SAMPLER_DIM_MS) {
         instr->src[2] = nir_src_for_ssa(ttn_channel(b, src[addr_src_index], W));
      } else {
         instr->src[2] = nir_src_for_ssa(nir_undef(b, 1, 32));
      }

      if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_LOAD) {
         instr->src[3] = nir_src_for_ssa(nir_imm_int(b, 0)); /* LOD */
      }

      /* 原子只出一个分量，写掩码与之无关
       * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
       */
      unsigned num_components = is_atomic ?
         1 : util_last_bit(tgsi_inst->Dst[0].Register.WriteMask);

      if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_STORE) {
         instr->src[3] = nir_src_for_ssa(nir_swizzle(b, src[1], SWIZ(X, Y, Z, W),
                                                     num_components));
         instr->src[4] = nir_src_for_ssa(nir_imm_int(b, 0)); /* LOD */
      } else if (is_atomic) {
         /* ATOMCAS 的值在 src[2]（比较值）与 src[3]
          * （移植自 virtio-win-mesa 的 tgsi_to_nir.c）。
          */
         instr->src[3] = nir_src_for_ssa(ttn_channel(b, src[2], X));
         if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_ATOMCAS)
            instr->src[4] = nir_src_for_ssa(ttn_channel(b, src[3], X));
         nir_intrinsic_set_atomic_op(instr,
                                     ttn_atomic_op(tgsi_inst->Instruction.Opcode));
      }

      if (!is_atomic)
         instr->num_components = num_components;
   } else {
      UNREACHABLE("unexpected file");
   }


   /* 原子指令也要交出结果（移植自 virtio-win-mesa 的
    * tgsi_to_nir.c）。
    * 图像的下标形式在指令插进控制流之后换（nir_src_rewrite
    * 要 src 已经挂在指令上）。
    */
   if (tgsi_inst->Instruction.Opcode == TGSI_OPCODE_LOAD || is_atomic) {
      unsigned def_components = is_atomic ? 1 : instr->num_components;
      nir_def_init(&instr->instr, &instr->def, def_components, 32);
      nir_builder_instr_insert(b, &instr->instr);
      if (image_index)
         ttn_image_index_form(instr, image_index);
      return is_atomic ? &instr->def :
                         nir_pad_vector_imm_int(b, &instr->def, 0, 4);
   } else {
      nir_builder_instr_insert(b, &instr->instr);
      if (image_index)
         ttn_image_index_form(instr, image_index);
      return NULL;
   }
}

static const nir_op op_trans[TGSI_OPCODE_LAST] = {
   [TGSI_OPCODE_ARL] = 0,
   [TGSI_OPCODE_MOV] = nir_op_mov,
   [TGSI_OPCODE_FBFETCH] = nir_op_mov,
   [TGSI_OPCODE_LIT] = 0,
   [TGSI_OPCODE_RCP] = nir_op_frcp,
   [TGSI_OPCODE_RSQ] = nir_op_frsq,
   [TGSI_OPCODE_EXP] = 0,
   [TGSI_OPCODE_LOG] = 0,
   [TGSI_OPCODE_MUL] = nir_op_fmul,
   [TGSI_OPCODE_ADD] = nir_op_fadd,
   [TGSI_OPCODE_DP3] = 0,
   [TGSI_OPCODE_DP4] = 0,
   [TGSI_OPCODE_DST] = 0,
   [TGSI_OPCODE_MIN] = nir_op_fmin,
   [TGSI_OPCODE_MAX] = nir_op_fmax,
   [TGSI_OPCODE_SLT] = nir_op_slt,
   [TGSI_OPCODE_SGE] = nir_op_sge,
   [TGSI_OPCODE_MAD] = nir_op_ffma,
   [TGSI_OPCODE_TEX_LZ] = 0,
   [TGSI_OPCODE_LRP] = 0,
   [TGSI_OPCODE_SQRT] = nir_op_fsqrt,
   [TGSI_OPCODE_FRC] = nir_op_ffract,
   [TGSI_OPCODE_TXF_LZ] = 0,
   [TGSI_OPCODE_FLR] = nir_op_ffloor,
   [TGSI_OPCODE_ROUND] = nir_op_fround_even,
   [TGSI_OPCODE_EX2] = nir_op_fexp2,
   [TGSI_OPCODE_LG2] = nir_op_flog2,
   [TGSI_OPCODE_POW] = nir_op_fpow,
   [TGSI_OPCODE_COS] = nir_op_fcos,
   [TGSI_OPCODE_KILL] = 0,
   [TGSI_OPCODE_PK2H] = 0, /* XXX */
   [TGSI_OPCODE_PK2US] = 0, /* XXX */
   [TGSI_OPCODE_PK4B] = 0, /* XXX */
   [TGSI_OPCODE_PK4UB] = 0, /* XXX */
   [TGSI_OPCODE_SEQ] = nir_op_seq,
   [TGSI_OPCODE_SGT] = 0,
   [TGSI_OPCODE_SIN] = nir_op_fsin,
   [TGSI_OPCODE_SNE] = nir_op_sne,
   [TGSI_OPCODE_SLE] = 0,
   [TGSI_OPCODE_TEX] = 0,
   [TGSI_OPCODE_TXD] = 0,
   [TGSI_OPCODE_TXP] = 0,
   [TGSI_OPCODE_UP2H] = 0, /* XXX */
   [TGSI_OPCODE_UP2US] = 0, /* XXX */
   [TGSI_OPCODE_UP4B] = 0, /* XXX */
   [TGSI_OPCODE_UP4UB] = 0, /* XXX */
   [TGSI_OPCODE_ARR] = 0,

   /* No function calls, yet. */
   [TGSI_OPCODE_CAL] = 0, /* XXX */
   [TGSI_OPCODE_RET] = 0, /* Handled with nir_lower_returns */

   [TGSI_OPCODE_SSG] = nir_op_fsign,
   [TGSI_OPCODE_CMP] = 0,
   [TGSI_OPCODE_TXB] = 0,
   [TGSI_OPCODE_DIV] = nir_op_fdiv,
   [TGSI_OPCODE_DP2] = 0,
   [TGSI_OPCODE_TXL] = 0,

   [TGSI_OPCODE_BRK] = 0,
   [TGSI_OPCODE_IF] = 0,
   [TGSI_OPCODE_UIF] = 0,
   [TGSI_OPCODE_ELSE] = 0,
   [TGSI_OPCODE_ENDIF] = 0,

   [TGSI_OPCODE_CEIL] = nir_op_fceil,
   [TGSI_OPCODE_I2F] = nir_op_i2f32,
   [TGSI_OPCODE_NOT] = nir_op_inot,
   [TGSI_OPCODE_TRUNC] = nir_op_ftrunc,
   [TGSI_OPCODE_SHL] = nir_op_ishl,
   [TGSI_OPCODE_AND] = nir_op_iand,
   [TGSI_OPCODE_OR] = nir_op_ior,
   [TGSI_OPCODE_MOD] = nir_op_umod,
   [TGSI_OPCODE_XOR] = nir_op_ixor,
   [TGSI_OPCODE_TXF] = 0,
   [TGSI_OPCODE_TXQ] = 0,

   [TGSI_OPCODE_CONT] = 0,

   [TGSI_OPCODE_EMIT] = 0, /* 在 ttn_emit_instruction 中处理 */
   [TGSI_OPCODE_ENDPRIM] = 0, /* 在 ttn_emit_instruction 中处理 */

   [TGSI_OPCODE_BGNLOOP] = 0,
   [TGSI_OPCODE_BGNSUB] = 0, /* XXX: no function calls */
   [TGSI_OPCODE_ENDLOOP] = 0,
   [TGSI_OPCODE_ENDSUB] = 0, /* XXX: no function calls */

   [TGSI_OPCODE_NOP] = 0,
   [TGSI_OPCODE_FSEQ] = nir_op_feq,
   [TGSI_OPCODE_FSGE] = nir_op_fge,
   [TGSI_OPCODE_FSLT] = nir_op_flt,
   [TGSI_OPCODE_FSNE] = nir_op_fneu,

   [TGSI_OPCODE_KILL_IF] = 0,

   [TGSI_OPCODE_END] = 0,

   [TGSI_OPCODE_F2I] = nir_op_f2i32,
   [TGSI_OPCODE_IDIV] = nir_op_idiv,
   [TGSI_OPCODE_IMAX] = nir_op_imax,
   [TGSI_OPCODE_IMIN] = nir_op_imin,
   [TGSI_OPCODE_INEG] = nir_op_ineg,
   [TGSI_OPCODE_ISGE] = nir_op_ige,
   [TGSI_OPCODE_ISHR] = nir_op_ishr,
   [TGSI_OPCODE_ISLT] = nir_op_ilt,
   [TGSI_OPCODE_F2U] = nir_op_f2u32,
   [TGSI_OPCODE_U2F] = nir_op_u2f32,
   [TGSI_OPCODE_UADD] = nir_op_iadd,
   [TGSI_OPCODE_UDIV] = nir_op_udiv,
   [TGSI_OPCODE_UMAD] = 0,
   [TGSI_OPCODE_UMAX] = nir_op_umax,
   [TGSI_OPCODE_UMIN] = nir_op_umin,
   [TGSI_OPCODE_UMOD] = nir_op_umod,
   [TGSI_OPCODE_UMUL] = nir_op_imul,
   [TGSI_OPCODE_USEQ] = nir_op_ieq,
   [TGSI_OPCODE_USGE] = nir_op_uge,
   [TGSI_OPCODE_USHR] = nir_op_ushr,
   [TGSI_OPCODE_USLT] = nir_op_ult,
   [TGSI_OPCODE_USNE] = nir_op_ine,

   [TGSI_OPCODE_SWITCH] = 0, /* not emitted by glsl_to_tgsi.cpp */
   [TGSI_OPCODE_CASE] = 0, /* not emitted by glsl_to_tgsi.cpp */
   [TGSI_OPCODE_DEFAULT] = 0, /* not emitted by glsl_to_tgsi.cpp */
   [TGSI_OPCODE_ENDSWITCH] = 0, /* not emitted by glsl_to_tgsi.cpp */

   /* XXX: SAMPLE opcodes */

   [TGSI_OPCODE_UARL] = nir_op_mov,
   [TGSI_OPCODE_UCMP] = 0,
   [TGSI_OPCODE_IABS] = nir_op_iabs,
   [TGSI_OPCODE_ISSG] = nir_op_isign,

   [TGSI_OPCODE_LOAD] = 0,
   [TGSI_OPCODE_STORE] = 0,

   /* XXX: atomics */

   [TGSI_OPCODE_TEX2] = 0,
   [TGSI_OPCODE_TXB2] = 0,
   [TGSI_OPCODE_TXL2] = 0,

   [TGSI_OPCODE_IMUL_HI] = nir_op_imul_high,
   [TGSI_OPCODE_UMUL_HI] = nir_op_umul_high,

   [TGSI_OPCODE_TG4] = 0,
   [TGSI_OPCODE_LODQ] = 0,

   [TGSI_OPCODE_IBFE] = nir_op_ibitfield_extract,
   [TGSI_OPCODE_UBFE] = nir_op_ubitfield_extract,
   [TGSI_OPCODE_BFI] = nir_op_bitfield_insert,
   [TGSI_OPCODE_BREV] = nir_op_bitfield_reverse,
   [TGSI_OPCODE_POPC] = nir_op_bit_count,
   [TGSI_OPCODE_LSB] = nir_op_find_lsb,
   [TGSI_OPCODE_IMSB] = nir_op_ifind_msb,
   [TGSI_OPCODE_UMSB] = nir_op_ufind_msb,

   [TGSI_OPCODE_INTERP_CENTROID] = 0, /* 在 ttn_interp_deref 中处理 */
   [TGSI_OPCODE_INTERP_SAMPLE] = 0, /* 在 ttn_interp_deref 中处理 */
   [TGSI_OPCODE_INTERP_OFFSET] = 0, /* 在 ttn_interp_deref 中处理 */

   [TGSI_OPCODE_F2D] = nir_op_f2f64,
   [TGSI_OPCODE_D2F] = nir_op_f2f32,
   [TGSI_OPCODE_DMUL] = nir_op_fmul,
   [TGSI_OPCODE_D2U] = nir_op_f2u32,
   [TGSI_OPCODE_U2D] = nir_op_u2f64,

   [TGSI_OPCODE_U64ADD] = nir_op_iadd,
   [TGSI_OPCODE_U64MUL] = nir_op_imul,
   [TGSI_OPCODE_U64DIV] = nir_op_udiv,
   [TGSI_OPCODE_U64SNE] = nir_op_ine,
   [TGSI_OPCODE_I64NEG] = nir_op_ineg,
   [TGSI_OPCODE_I64ABS] = nir_op_iabs,
};

/* 当前最内层的 SWITCH/BGNLOOP 帧；没有时返回 NULL */
static struct ttn_block_frame *
ttn_current_block(struct ttn_compile *c)
{
   if (c->num_blocks == 0)
      return NULL;
   return &c->blocks[c->num_blocks - 1];
}

/* 发出跳转，并保证之后仍能在当前位置插入指令。
 *
 * NIR 要求跳转是所在块的最后一条指令，在跳转之后插入指令会触发断言；而 TGSI
 * 允许在 BRK 或 CONT 之后继续：在 switch 内，后面的令牌是开启下一个分支的
 * CASE/DEFAULT（对它们调用 ttn_get_src() 会在进入分支之前发出指令），D3D
 * 编译器也可能留下死代码。因此把跳转包在一个平凡的 if 里，与下面 RET 的处理
 * 相同；ttn_optimize_nir() 中的 pass 再清除这层包装（以及跳转之后的死代码）。
 */
static void
ttn_jump_wrapped(struct ttn_compile *c, nir_jump_type type)
{
   nir_builder *b = &c->build;

   nir_push_if(b, nir_imm_true(b));
   nir_jump(b, type);
   nir_pop_if(b, NULL);
}

/* 该寄存器把"switch 内的 CONT 要继续外层循环"从看到 CONT 的位置传到必须
 * 重新发出 continue 的 ENDSWITCH（见下面 CONT 的处理）。首次使用时在函数开头
 * 创建并初始化为 0，因此在从未写入它的路径上载入得到 0。
 */
static nir_def *
ttn_cont_flag(struct ttn_compile *c)
{
   if (c->cont_flag == NULL) {
      nir_builder *b = &c->build;

      c->cont_flag = nir_decl_reg(b, 1, 32, 0);

      nir_builder top =
         nir_builder_at(nir_after_instr(nir_def_instr(c->cont_flag)));
      nir_store_reg(&top, nir_imm_int(&top, 0), c->cont_flag);
   }
   return c->cont_flag;
}

/**
 * 从正在发出的 SWITCH 指令预扫描到与之匹配的 ENDSWITCH（计入嵌套的
 * SWITCH/ENDSWITCH 对），收集其间每个 CASE 的整数立即数值。
 *
 * 扫描在主解析上下文的副本上进行（struct tgsi_parse_context 没有堆上的状态，
 * tgsi_parse_free() 不做任何事），因此主循环的位置不变。与立即数的间接读取
 * 一样，CASE 的值从已发出的立即数中读取，这依赖于 d3d10umd 在第一条指令之前
 * 发出全部 TGSI_FILE_IMMEDIATE；源不是普通立即数的 CASE（例如常量寄存器）
 * 按失败处理并写出原因。
 */
static void
ttn_scan_switch(struct ttn_compile *c)
{
   struct ttn_block_frame *frame = ttn_current_block(c);
   struct tgsi_parse_context scan = *c->parser;
   unsigned depth = 1;

   assert(frame != NULL && frame->kind == TTN_BLOCK_SWITCH);

   while (!tgsi_parse_end_of_tokens(&scan)) {
      tgsi_parse_token(&scan);

      if (scan.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;

      switch (scan.FullToken.FullInstruction.Instruction.Opcode) {
      case TGSI_OPCODE_SWITCH:
         depth++;
         break;
      case TGSI_OPCODE_ENDSWITCH:
         if (--depth == 0)
            return;
         break;
      case TGSI_OPCODE_CASE: {
         struct tgsi_src_register *src;

         /* 只收集正在扫描的 switch 的 CASE；嵌套的 switch 各自收集
          * （ttn_emit_instruction() 中的断言依赖两边个数一致）。
          */
         if (depth != 1)
            break;

         src = &scan.FullToken.FullInstruction.Src[0].Register;

         if (src->File != TGSI_FILE_IMMEDIATE || src->Indirect ||
             src->Index >= c->next_imm) {
            ttn_fail(c, "unsupported TGSI CASE source (integer immediate expected)");
            return;
         }

         frame->case_values =
            reralloc(c, frame->case_values, uint32_t, frame->num_cases + 1);
         frame->case_values[frame->num_cases++] =
            nir_def_as_load_const(c->imm_defs[src->Index])
               ->value[src->SwizzleX].u32;
         break;
      }
      default:
         break;
      }
   }

   ttn_fail(c, "SWITCH without matching ENDSWITCH");
}

/* 输出寄存器的写。
 *
 * 外壳之外的阶段：输出先写进每个输出一份的函数寄存器（有子程序时是着色器
 * 级变量，见 ttn_reg_var()），收尾由 ttn_add_output_stores() 存进输出变量。
 * 外壳：每一次写都直接落成输出变量上的 store_deref，收尾不再存，与 GLSL 到
 * NIR 的 TCS 做法相同。控制点输出写 [控制点][寄存器]，控制点取维度给的下标，
 * 没有维度时取本调用的调用号（D3D 的控制点输出不带控制点下标，每个调用写
 * 自己那一份）；补丁输出（细分因子、补丁常量）直接下标。
 *
 * 寄存器相对下标 OUT[ADDR + n]：属于 TGSI 数组声明的输出在数组内寻址；其余
 * 输出各是独立的寄存器或变量，按 ttn_input_indirect() 读输入的同一办法，在
 * n 与之后声明的每个输出上做一次条件写（地址等于 k - n 时写第 k 个），各阶段
 * 共用。越界的地址不写任何输出（D3D 对越界的相对下标不作规定）。
 */
static void
ttn_store_output_reg(struct ttn_compile *c, unsigned index, nir_def *cp,
                     nir_def *value, unsigned writemask)
{
   nir_builder *b = &c->build;
   const struct ttn_reg_info *reg = &c->output_regs[index];

   if (b->shader->info.stage == MESA_SHADER_TESS_CTRL) {
      nir_deref_instr *deref = nir_build_deref_var(b, c->outputs[index]);

      nir_store_deref(b, nir_build_deref_array(b, deref, cp), value,
                      writemask);
   } else if (reg->var) {
      nir_store_deref(b, ttn_array_deref(c, reg->var, reg->offset, NULL),
                      value, writemask);
   } else {
      nir_build_store_reg(b, value, reg->reg, .base = reg->offset,
                          .write_mask = writemask);
   }
}

/* 第 k 个输出能否作相对下标写的落点：外壳里是声明过的控制点输出，其余阶段
 * 是有寄存器的输出。 */
static bool
ttn_output_is_candidate(struct ttn_compile *c, unsigned k)
{
   if (c->build.shader->info.stage == MESA_SHADER_TESS_CTRL)
      return c->outputs[k] && !c->outputs[k]->data.patch;
   return c->output_regs[k].reg || c->output_regs[k].var;
}

static void
ttn_store_output_candidates(struct ttn_compile *c, unsigned index,
                            struct tgsi_ind_register *indirect, nir_def *cp,
                            nir_def *value, unsigned writemask)
{
   nir_builder *b = &c->build;
   nir_def *addr = ttn_src_for_indirect(c, indirect);

   for (unsigned k = index; k < b->shader->num_outputs; k++) {
      if (!ttn_output_is_candidate(c, k))
         continue;
      nir_push_if(b, nir_ieq_imm(b, addr, k - index));
      ttn_store_output_reg(c, k, cp, value, writemask);
      nir_pop_if(b, NULL);
   }
}

/* 外壳写细分因子。因子在 NIR 里是紧凑的标量数组（外 4、内 2），TGSI 一侧
 * 是打包的一个寄存器：不带下标的写按写掩码逐分量落进数组元素；带下标的写
 * （分叉阶段按实例号写因子数组）只能写一个分量，元素号 = 下标 + 寄存器在
 * 声明里的偏移，动态元素号夹到最后一个元素，保持 NIR 的数组访问在界内。
 * 一笔带下标的多分量写没有落点，回错。
 * 移植自 virtio-win-mesa 的 tgsi_to_nir.c。 */
static void
ttn_store_tess_level(struct ttn_compile *c,
                     struct tgsi_full_dst_register *tgsi_dst, nir_def *dst)
{
   nir_builder *b = &c->build;
   unsigned index = tgsi_dst->Register.Index;
   nir_variable *var = c->outputs[index];
   nir_deref_instr *deref = nir_build_deref_var(b, var);
   const unsigned length = glsl_get_length(var->type);
   unsigned writemask = tgsi_dst->Register.WriteMask;
   float max_factor = 64.0f;
   unsigned max_factor_bits =
      c->scan->properties[TGSI_PROPERTY_TCS_TESS_FACTOR_MAX];

   /* dcl_hs_max_tessfactor 以浮点位形放在属性里；
    * D3D 的上限是 64，属性没写或越界时按 64。移植自 virtio-win-mesa
    * virtio-win-mesa 的 tgsi_to_nir.c。
    */
   if (max_factor_bits)
      memcpy(&max_factor, &max_factor_bits, sizeof(max_factor));
   if (!(max_factor >= 1.0f && max_factor <= 64.0f))
      max_factor = 64.0f;

   /* 夹取保留 NaN：D3D11 细分器裁掉外边因子为 NaN、0 或负数的补丁，
    * poly 细分器按 !(因子 > 0) 判，NaN 也裁。Mali 的 fmin 取非 NaN 的
    * 一边，fmin(NaN, 上限) 得上限，补丁就不会被裁，所以 NaN 原样
    * 留下。 */
   dst = nir_bcsel(b, nir_fisnan(b, dst), dst,
                   nir_fmin(b, dst, nir_imm_float(b, max_factor)));

   if (c->scan->properties[TGSI_PROPERTY_TCS_TESS_FACTOR_ROUND_TO_POW2]) {
      /* D3D 的 2 的幂划分把每个正的因子向上取整
       * 到 2 的幂。Vulkan 只有等值、奇分数、偶分数三种间隔，缺的这段
       * 归一化在外壳里做，域里按等值间隔。非正的因子归零，继续裁掉
       * 补丁。移植自 virtio-win-mesa 的 tgsi_to_nir.c。
       */
      nir_def *positive = nir_flt(b, nir_imm_float(b, 0.0f), dst);
      nir_def *clamped =
         nir_fmin(b, nir_fmax(b, dst, nir_imm_float(b, 1.0f)),
                  nir_imm_float(b, max_factor));
      nir_def *rounded = nir_fexp2(b, nir_fceil(b, nir_flog2(b, clamped)));
      rounded = nir_fmin(b, rounded, nir_imm_float(b, max_factor));
      dst = nir_bcsel(b, positive, rounded, nir_imm_float(b, 0.0f));
   }

   if (tgsi_dst->Register.Indirect || tgsi_dst->Register.Dimension) {
      nir_def *factor_index;
      unsigned component = ffs(writemask) - 1;

      if (!writemask || writemask != BITFIELD_BIT(component)) {
         ttn_failf(c, "indexed write to tessellation factor output %u with "
                      "write mask 0x%x: an indexed factor write takes one "
                      "component", index, writemask);
         return;
      }

      if (tgsi_dst->Register.Indirect) {
         factor_index = nir_iadd_imm(b, ttn_src_for_indirect(c, &tgsi_dst->Indirect),
                                     c->output_regs[index].offset);
      } else if (tgsi_dst->Dimension.Indirect) {
         factor_index = nir_iadd_imm(b,
                                     ttn_src_for_indirect(c, &tgsi_dst->DimIndirect),
                                     tgsi_dst->Dimension.Index);
      } else {
         factor_index = NULL;
         if (tgsi_dst->Dimension.Index >= length) {
            ttn_failf(c, "tessellation factor output %u written at element "
                         "%u, past its %u elements", index,
                      tgsi_dst->Dimension.Index, length);
            return;
         }
         deref = nir_build_deref_array_imm(b, deref, tgsi_dst->Dimension.Index);
      }
      if (factor_index) {
         factor_index = nir_umin(b, factor_index, nir_imm_int(b, length - 1));
         deref = nir_build_deref_array(b, deref, factor_index);
      }
      nir_store_deref(b, deref, nir_channel(b, dst, component), 0x1);
      return;
   }

   if (util_last_bit(writemask) > length) {
      ttn_failf(c, "tessellation factor output %u written with mask 0x%x, "
                   "past its %u elements", index, writemask, length);
      return;
   }
   u_foreach_bit(component, writemask) {
      nir_store_deref(b, nir_build_deref_array_imm(b, deref, component),
                      nir_channel(b, dst, component), 0x1);
   }
}

/* 外壳写补丁常量：补丁常量跨调用共享，合并阶段还要读，所以直接写进输出
 * 变量。外壳不收 TGSI 的输出数组声明，补丁常量各是单独的 vec4 变量，带相对
 * 下标的写回错。移植自 virtio-win-mesa 的 tgsi_to_nir.c。 */
static void
ttn_store_patch_output(struct ttn_compile *c,
                       struct tgsi_full_dst_register *tgsi_dst, nir_def *dst)
{
   nir_builder *b = &c->build;
   unsigned index = tgsi_dst->Register.Index;
   nir_variable *var = c->outputs[index];

   if (tgsi_dst->Register.Dimension) {
      ttn_failf(c, "patch output %u written with a control point index",
                index);
      return;
   }
   if (tgsi_dst->Register.Indirect) {
      ttn_failf(c, "indirect write to patch output %u (hull shader output "
                   "arrays are not supported)", index);
      return;
   }
   nir_store_deref(b, nir_build_deref_var(b, var), dst,
                   tgsi_dst->Register.WriteMask);
}

/* 外壳控制点输出写的控制点下标：维度给的下标（夹法见 ttn_vertex_index()），
 * 没有维度时取调用号。返回 NULL 表示已回错。 */
static nir_def *
ttn_tcs_output_vertex(struct ttn_compile *c,
                      struct tgsi_full_dst_register *tgsi_dst)
{
   nir_builder *b = &c->build;
   const unsigned index = tgsi_dst->Register.Index;

   if (!tgsi_dst->Register.Dimension)
      return nir_load_invocation_id(b);

   return ttn_vertex_index(c, &tgsi_dst->Dimension,
                           tgsi_dst->Dimension.Indirect ?
                              &tgsi_dst->DimIndirect : NULL,
                           glsl_get_length(c->outputs[index]->type), false,
                           "hull shader control point output", index);
}

static void
ttn_store_output_dst(struct ttn_compile *c,
                     struct tgsi_full_dst_register *tgsi_dst, nir_def *dst)
{
   nir_builder *b = &c->build;
   const unsigned index = tgsi_dst->Register.Index;
   const unsigned writemask = tgsi_dst->Register.WriteMask;
   struct tgsi_ind_register *indirect =
      tgsi_dst->Register.Indirect ? &tgsi_dst->Indirect : NULL;

   if (b->shader->info.stage == MESA_SHADER_TESS_CTRL) {
      nir_variable *var = c->outputs[index];

      if (!var) {
         ttn_failf(c, "write to undeclared hull shader output %u", index);
         return;
      }
      if (ttn_is_tess_level(var)) {
         ttn_store_tess_level(c, tgsi_dst, dst);
         return;
      }
      if (var->data.patch) {
         ttn_store_patch_output(c, tgsi_dst, dst);
         return;
      }

      nir_def *cp = ttn_tcs_output_vertex(c, tgsi_dst);
      if (!cp)
         return;
      if (indirect)
         ttn_store_output_candidates(c, index, indirect, cp, dst, writemask);
      else
         ttn_store_output_reg(c, index, cp, dst, writemask);
      return;
   }

   if (tgsi_dst->Register.Dimension) {
      ttn_failf(c, "output %u written with a 2D index in a %s shader: only "
                   "hull shader control point outputs take one", index,
                _mesa_shader_stage_to_string(b->shader->info.stage));
      return;
   }
   if (!c->output_regs[index].reg && !c->output_regs[index].var) {
      ttn_failf(c, "write to undeclared output %u", index);
      return;
   }

   if (!indirect) {
      ttn_store_output_reg(c, index, NULL, dst, writemask);
   } else if (!c->output_regs[index].array) {
      ttn_store_output_candidates(c, index, indirect, NULL, dst, writemask);
   } else if (c->output_regs[index].var) {
      nir_store_deref(b, ttn_array_deref(c, c->output_regs[index].var,
                                         c->output_regs[index].offset,
                                         indirect),
                      dst, writemask);
   } else {
      nir_store_reg_indirect(b, dst, c->output_regs[index].reg,
                             ttn_src_for_indirect(c, indirect),
                             .base = c->output_regs[index].offset,
                             .write_mask = writemask);
   }
}

static void
ttn_emit_instruction(struct ttn_compile *c)
{
   nir_builder *b = &c->build;
   struct tgsi_full_instruction *tgsi_inst = &c->token->FullInstruction;
   unsigned i;
   unsigned tgsi_op = tgsi_inst->Instruction.Opcode;
   struct tgsi_full_dst_register *tgsi_dst = &tgsi_inst->Dst[0];

   if (tgsi_op == TGSI_OPCODE_END)
      return;

   nir_def *src[TGSI_FULL_MAX_SRC_REGISTERS];
   for (i = 0; i < tgsi_inst->Instruction.NumSrcRegs; i++) {
      /* INTERP_* 的源 0 由 ttn_interp_deref 自己取输入
       * 变量的 deref，不能在这里按声明位置先取一次值。 */
      if (i == 0 && (tgsi_op == TGSI_OPCODE_INTERP_CENTROID ||
                     tgsi_op == TGSI_OPCODE_INTERP_SAMPLE ||
                     tgsi_op == TGSI_OPCODE_INTERP_OFFSET))
         continue;
      src[i] = ttn_get_src(c, &tgsi_inst->Src[i], i);
   }

   unsigned tgsi_dst_type = tgsi_opcode_infer_dst_type(tgsi_op, 0);

   /* The destination bitsize of the NIR opcode (not TGSI, where it's always
    * 32 bits). This needs to be passed into ttn_alu() because it can't be
    * inferred for comparison opcodes.
    */
   unsigned dst_bitsize = tgsi_type_is_64bit(tgsi_dst_type) ? 64 : 32;

   /* If this is non-NULL after the switch, it will be written to the
    * corresponding register/variable/etc after.
    */
   nir_def *dst = NULL;

   switch (tgsi_op) {
   case TGSI_OPCODE_INTERP_CENTROID:
      dst = ttn_interp_deref(c, tgsi_inst,
                             nir_intrinsic_interp_deref_at_centroid, NULL);
      break;

   case TGSI_OPCODE_INTERP_SAMPLE:
      dst = ttn_interp_deref(c, tgsi_inst,
                             nir_intrinsic_interp_deref_at_sample, src[1]);
      break;

   case TGSI_OPCODE_INTERP_OFFSET:
      dst = ttn_interp_deref(c, tgsi_inst,
                             nir_intrinsic_interp_deref_at_offset, src[1]);
      break;

   case TGSI_OPCODE_RSQ:
      dst = nir_frsq(b, ttn_channel(b, src[0], X));
      break;

   case TGSI_OPCODE_SQRT:
      dst = nir_fsqrt(b, ttn_channel(b, src[0], X));
      break;

   case TGSI_OPCODE_RCP:
      dst = nir_frcp(b, ttn_channel(b, src[0], X));
      break;

   case TGSI_OPCODE_EX2:
      dst = nir_fexp2(b, ttn_channel(b, src[0], X));
      break;

   case TGSI_OPCODE_LG2:
      dst = nir_flog2(b, ttn_channel(b, src[0], X));
      break;

   case TGSI_OPCODE_POW:
      dst = nir_fpow(b, ttn_channel(b, src[0], X), ttn_channel(b, src[1], X));
      break;

   case TGSI_OPCODE_COS:
      dst = nir_fcos(b, ttn_channel(b, src[0], X));
      break;

   case TGSI_OPCODE_SIN:
      dst = nir_fsin(b, ttn_channel(b, src[0], X));
      break;

   case TGSI_OPCODE_ARL:
      dst = nir_f2i32(b, nir_ffloor(b, src[0]));
      break;

   case TGSI_OPCODE_EXP:
      dst = ttn_exp(b, src);
      break;

   case TGSI_OPCODE_LOG:
      dst = ttn_log(b, src);
      break;

   case TGSI_OPCODE_DST:
      dst = ttn_dst(b, src);
      break;

   case TGSI_OPCODE_LIT:
      dst = ttn_lit(b, src);
      break;

   case TGSI_OPCODE_DP2:
      dst = nir_fdot2(b, src[0], src[1]);
      break;

   case TGSI_OPCODE_DP3:
      dst = nir_fdot3(b, src[0], src[1]);
      break;

   case TGSI_OPCODE_DP4:
      dst = nir_fdot4(b, src[0], src[1]);
      break;

   case TGSI_OPCODE_UMAD:
      dst = nir_iadd(b, nir_imul(b, src[0], src[1]), src[2]);
      break;

   case TGSI_OPCODE_LRP:
      dst = nir_flrp(b, src[2], src[1], src[0]);
      break;

   case TGSI_OPCODE_KILL:
      ttn_kill(b);
      break;

   case TGSI_OPCODE_ARR:
      dst = nir_f2i32(b, nir_fround_even(b, src[0]));
      break;

   case TGSI_OPCODE_CMP:
      dst = nir_bcsel(b, nir_flt(b, src[0], nir_imm_float(b, 0.0)),
                      src[1], src[2]);
      break;

   case TGSI_OPCODE_UCMP:
      dst = nir_bcsel(b, nir_ine(b, src[0], nir_imm_int(b, 0)),
                      src[1], src[2]);
      break;

   case TGSI_OPCODE_SGT:
      dst = nir_slt(b, src[1], src[0]);
      break;

   case TGSI_OPCODE_SLE:
      dst = nir_sge(b, src[1], src[0]);
      break;

   case TGSI_OPCODE_KILL_IF:
      ttn_kill_if(b, src);
      break;

   case TGSI_OPCODE_TEX:
   case TGSI_OPCODE_TEX_LZ:
   case TGSI_OPCODE_TXP:
   case TGSI_OPCODE_TXL:
   case TGSI_OPCODE_TXB:
   case TGSI_OPCODE_TXD:
   case TGSI_OPCODE_TEX2:
   case TGSI_OPCODE_TXL2:
   case TGSI_OPCODE_TXB2:
   case TGSI_OPCODE_TXF:
   case TGSI_OPCODE_TXF_LZ:
   case TGSI_OPCODE_TG4:
   case TGSI_OPCODE_LODQ:
      dst = ttn_tex(c, src);
      break;

   case TGSI_OPCODE_TXQ:
      dst = ttn_txq(c, src);
      break;

   case TGSI_OPCODE_SAMPLE:
   case TGSI_OPCODE_SAMPLE_B:
   case TGSI_OPCODE_SAMPLE_C:
   case TGSI_OPCODE_SAMPLE_C_LZ:
   case TGSI_OPCODE_SAMPLE_D:
   case TGSI_OPCODE_SAMPLE_L:
   case TGSI_OPCODE_SAMPLE_I:
   case TGSI_OPCODE_SAMPLE_I_MS:
   case TGSI_OPCODE_GATHER4:
   case TGSI_OPCODE_LOD:
      dst = ttn_sample(c, src);
      break;

   case TGSI_OPCODE_SVIEWINFO:
      dst = ttn_sviewinfo(c, src);
      break;

   case TGSI_OPCODE_SAMPLE_INFO:
      dst = ttn_sample_info(c, src);
      break;

   case TGSI_OPCODE_SAMPLE_POS:
      dst = ttn_sample_pos(c, src);
      break;

   case TGSI_OPCODE_LOAD:
   case TGSI_OPCODE_RESQ:
   case TGSI_OPCODE_STORE:
   case TGSI_OPCODE_ATOMUADD:
   case TGSI_OPCODE_ATOMXCHG:
   case TGSI_OPCODE_ATOMCAS:
   case TGSI_OPCODE_ATOMAND:
   case TGSI_OPCODE_ATOMOR:
   case TGSI_OPCODE_ATOMXOR:
   case TGSI_OPCODE_ATOMUMIN:
   case TGSI_OPCODE_ATOMUMAX:
   case TGSI_OPCODE_ATOMIMIN:
   case TGSI_OPCODE_ATOMIMAX:
      dst = ttn_mem(c, src);
      break;

   case TGSI_OPCODE_NOP:
      break;

   case TGSI_OPCODE_IF:
      nir_push_if(b, nir_fneu_imm(b, nir_channel(b, src[0], 0), 0.0));
      break;

   case TGSI_OPCODE_UIF:
      nir_push_if(b, nir_ine_imm(b, nir_channel(b, src[0], 0), 0));
      break;

   case TGSI_OPCODE_ELSE:
      nir_push_else(&c->build, NULL);
      break;

   case TGSI_OPCODE_ENDIF:
      nir_pop_if(&c->build, NULL);
      break;

   case TGSI_OPCODE_SWITCH: {
      /* TGSI 的 switch 成为只执行一次的 NIR 循环；翻译方案见
       * struct ttn_block_frame。
       */
      struct ttn_block_frame *frame;

      if (c->num_blocks == TTN_MAX_BLOCK_NESTING) {
         ttn_fail(c, "TGSI switch/loop nesting too deep");
         return;
      }

      frame = &c->blocks[c->num_blocks++];
      memset(frame, 0, sizeof(*frame));
      frame->kind = TTN_BLOCK_SWITCH;
      frame->sel = ttn_channel(b, src[0], X);

      /* 先收集 CASE 标号及其值：选择子只在这里求值一次，再与它们逐一比较。
       */
      ttn_scan_switch(c);
      if (c->fail)
         return;

      frame->entered = nir_imm_false(b);
      frame->any_match = nir_imm_false(b);
      for (unsigned i = 0; i < frame->num_cases; i++) {
         frame->any_match =
            nir_ior(b, frame->any_match,
                    nir_ieq(b, frame->sel,
                            nir_imm_int(b, (int)frame->case_values[i])));
      }

      nir_push_loop(b);
      break;
   }

   case TGSI_OPCODE_CASE: {
      struct ttn_block_frame *frame = ttn_current_block(c);

      if (frame == NULL || frame->kind != TTN_BLOCK_SWITCH) {
         ttn_fail(c, "CASE/DEFAULT outside SWITCH");
         return;
      }

      /* ttn_scan_switch() 恰好收集了本 SWITCH 与其 ENDSWITCH 之间的 CASE。
       */
      assert(frame->next_case < frame->num_cases);

      if (frame->arm_open) {
         nir_pop_if(b, NULL);
         frame->arm_open = false;
      }

      /* 从前面的分支（或从 DEFAULT）贯穿执行下来时也进入本分支。
       */
      frame->entered =
         nir_ior(b, frame->entered,
                 nir_ieq(b, frame->sel,
                         nir_imm_int(b,
                                     (int)frame->case_values[frame->next_case])));
      frame->next_case++;

      nir_push_if(b, frame->entered);
      frame->arm_open = true;
      break;
   }

   case TGSI_OPCODE_DEFAULT: {
      struct ttn_block_frame *frame = ttn_current_block(c);

      if (frame == NULL || frame->kind != TTN_BLOCK_SWITCH) {
         ttn_fail(c, "CASE/DEFAULT outside SWITCH");
         return;
      }

      if (frame->arm_open) {
         nir_pop_if(b, NULL);
         frame->arm_open = false;
      }

      /* switch 中没有任何 CASE 匹配时进入。DEFAULT 之后的 CASE（DEFAULT
       * 不必在最后）使链继续。
       */
      frame->entered = nir_ior(b, frame->entered, nir_inot(b, frame->any_match));

      nir_push_if(b, frame->entered);
      frame->arm_open = true;
      break;
   }

   case TGSI_OPCODE_ENDSWITCH: {
      struct ttn_block_frame *frame = ttn_current_block(c);

      if (frame == NULL || frame->kind != TTN_BLOCK_SWITCH) {
         ttn_fail(c, "ENDSWITCH outside SWITCH");
         return;
      }

      if (frame->arm_open)
         nir_pop_if(b, NULL);

      /* 离开 switch 的所有途径（执行完最后一个分支、BRK，或合成循环本身）
       * 都到达这里：结束这个只执行一次的循环。
       */
      nir_jump(b, nir_jump_break);
      nir_pop_loop(b, NULL);
      c->num_blocks--;

      if (frame->cont_unwind) {
         /* 本 switch 内的 CONT 指向了 switch 外的循环；中间的 switch 已先
          * 逐层退出到这里（见 CONT 的处理）。该标志表示当前是否在这样的退出
          * 路径上；只有循环之上最外层的 switch 重新发出 continue 并消耗（清零）
          * 该标志，其他 switch 继续逐层退出。
          */
         nir_def *flag = nir_load_reg(b, c->cont_flag);
         nir_push_if(b, nir_ine_imm(b, flag, 0));
         if (frame->cont_continue) {
            nir_store_reg(b, nir_imm_int(b, 0), c->cont_flag);
            nir_jump(b, nir_jump_continue);
         } else {
            nir_jump(b, nir_jump_break);
         }
         nir_pop_if(b, NULL);
      }
      break;
   }

   case TGSI_OPCODE_BGNLOOP:
      if (c->num_blocks == TTN_MAX_BLOCK_NESTING) {
         ttn_fail(c, "TGSI switch/loop nesting too deep");
         return;
      }
      memset(&c->blocks[c->num_blocks], 0, sizeof(c->blocks[0]));
      c->blocks[c->num_blocks].kind = TTN_BLOCK_LOOP;
      c->num_blocks++;
      nir_push_loop(&c->build);
      break;

   case TGSI_OPCODE_BRK:
      /* NIR 的 break 退出最内层循环，这与 TGSI 的 BRK 对 TGSI 循环和对合成的
       * switch 循环的含义相同。包装起来，使 break 之后的内容（通常是 switch
       * 的下一个 CASE/DEFAULT）仍能发出。
       */
      if (c->num_blocks == 0) {
         /* 循环外的 NIR break 会使 nir_jump() 崩溃；与循环外的 CONT 一样
          * 拒绝。
          */
         ttn_fail(c, "BRK outside loop/switch");
         return;
      }
      ttn_jump_wrapped(c, nir_jump_break);
      break;

   case TGSI_OPCODE_CONT: {
      /* 普通的 nir_jump_continue 会重新执行合成的 switch 循环，因此先找最内层的
       * 外围 TGSI 循环（跳过 switch 帧）：只有它是最内层结构时，continue 才足够。
       * 否则其上的 switch 必须先以 nir_jump_break 逐层退出，由最外层的 switch
       * 在自身循环弹出之后，于其 ENDSWITCH 处重新发出 continue。
       */
      int loop;

      for (loop = (int)c->num_blocks - 1; loop >= 0; loop--) {
         if (c->blocks[loop].kind == TTN_BLOCK_LOOP)
            break;
      }

      if (loop < 0) {
         ttn_fail(c, "CONT outside loop");
         return;
      }

      if (loop == (int)c->num_blocks - 1) {
         ttn_jump_wrapped(c, nir_jump_continue);
         return;
      }

      for (int i = loop + 1; i < (int)c->num_blocks; i++)
         c->blocks[i].cont_unwind = true;
      c->blocks[loop + 1].cont_continue = true;

      /* 中间的 switch 以 break 逐层退出；最外层的 switch 在其 ENDSWITCH 处
       * 重新发出 continue。标志的写入必须在 break 之前执行，因此也放在包装内。
       */
      nir_push_if(b, nir_imm_true(b));
      nir_store_reg(b, nir_imm_int(b, 1), ttn_cont_flag(c));
      nir_jump(b, nir_jump_break);
      nir_pop_if(b, NULL);
      break;
   }

   case TGSI_OPCODE_ENDLOOP:
      if (c->num_blocks == 0 ||
          c->blocks[c->num_blocks - 1].kind != TTN_BLOCK_LOOP) {
         ttn_fail(c, "ENDLOOP without matching BGNLOOP");
         return;
      }
      c->num_blocks--;
      nir_pop_loop(&c->build, NULL);
      break;

   case TGSI_OPCODE_BARRIER:
      ttn_barrier(b);
      break;

   /* MEMBAR 的源 0 是 TGSI_MEMBAR_* 位掩码，必须是立即数。
    * TGSI 的立即数按 .xxxx 取用，ttn_get_src 会把它变成一条 mov，取不到常量，
    * 所以直接读立即数表；不是立即数就回错，不猜。 */
   case TGSI_OPCODE_MEMBAR: {
      struct tgsi_src_register *s = &tgsi_inst->Src[0].Register;

      if (s->File != TGSI_FILE_IMMEDIATE || s->Indirect || s->Dimension ||
          s->Index >= c->next_imm) {
         ttn_failf(c, "MEMBAR with a non-immediate flag mask (%s[%u])",
                   tgsi_file_name(s->File), s->Index);
         return;
      }
      ttn_membar(b, nir_def_as_load_const(c->imm_defs[s->Index])
                       ->value[s->SwizzleX].u32);
      break;
   }

   case TGSI_OPCODE_DDX:
      dst = nir_ddx(b, src[0]);
      break;

   case TGSI_OPCODE_DDX_FINE:
      dst = nir_ddx_fine(b, src[0]);
      break;

   case TGSI_OPCODE_DDY:
      dst = nir_ddy(b, src[0]);
      break;

   case TGSI_OPCODE_DDY_FINE:
      dst = nir_ddy_fine(b, src[0]);
      break;

   case TGSI_OPCODE_EMIT:
   case TGSI_OPCODE_ENDPRIM: {
      /* 几何着色器的 EmitVertex / RestartStrip（d3d10umd：emit、cut、
       * emit_then_cut）。Src[0].x 是流号。输出在发出顶点之前一直存放在寄存器
       * 中，因此在每个 emit_vertex 之前存储（而不是在着色器末尾，见
       * ttn_add_output_stores() 的调用方）。
       * 流号原样落进 EMIT/ENDPRIM 的 stream_id。SM4 只有 0 号流，SM5 的几何
       * 着色器另有 1～3 号流，GL 的四条流与之同号同义，所以上限取 4；越界回错
       * 写取值。
       */
      const struct tgsi_full_src_register *s = &tgsi_inst->Src[0];
      unsigned stream;

      if (b->shader->info.stage != MESA_SHADER_GEOMETRY) {
         ttn_fail(c, "EMIT/ENDPRIM outside a geometry shader");
         return;
      }
      if (s->Register.File != TGSI_FILE_IMMEDIATE || s->Register.Indirect ||
          s->Register.Index >= c->next_imm) {
         ttn_failf(c, "geometry shader stream operand is not an immediate "
                      "(%s[%u])", tgsi_file_name(s->Register.File),
                   s->Register.Index);
         return;
      }

      stream = nir_def_as_load_const(c->imm_defs[s->Register.Index])
                  ->value[s->Register.SwizzleX].u32;
      if (stream >= 4) {
         ttn_failf(c, "geometry shader stream %u does not exist (there are 4 "
                      "output streams, 0..3)", stream);
         return;
      }

      if (tgsi_op == TGSI_OPCODE_EMIT) {
         ttn_add_output_stores(c);
         nir_emit_vertex(b, stream);
      } else {
         nir_end_primitive(b, stream);
      }
      break;
   }

   case TGSI_OPCODE_CAL: {
      /* D3D 的 call 与 callc（callc 的条件块里一条
       * CAL）。目标标号在预扫描里对到了子程序，这里发一条 nir_call，解析
       * 完统一内联。递归与未定义标号在预扫描里已经回错。
       */
      int target;

      if (!tgsi_inst->Instruction.Label) {
         ttn_fail(c, "CAL without a label");
         return;
      }
      target = ttn_find_sub(c, tgsi_inst->Label.Label);
      if (target < 0) {
         ttn_failf(c, "CAL to label %u, which has no BGNSUB (undefined label)",
                   tgsi_inst->Label.Label);
         return;
      }
      nir_build_call(b, c->subs[target].func, 0, NULL);
      break;
   }

   case TGSI_OPCODE_RET:
      /* NIR returns must be at the end of the block, while TGSI returns may not
       * be. Guarantee that by putting it inside a trivial if, which will be
       * cleaned up by nir_opt_dead_cf.
       */
      nir_push_if(b, nir_imm_true(b));
      nir_jump(b, nir_jump_return);
      nir_pop_if(b, NULL);
      break;

   default:
      if (op_trans[tgsi_op] != 0 || tgsi_op == TGSI_OPCODE_MOV) {
         dst = ttn_alu(b, op_trans[tgsi_op], dst_bitsize, src);
      } else {
         /* 不支持的操作码（没有对应的 NIR 翻译） */
         ttn_failf(c, "unsupported TGSI opcode %s (%u)",
                   tgsi_get_opcode_name(tgsi_op), tgsi_op);
         return;
      }
      break;
   }

   if (dst == NULL)
      return;

   if (tgsi_inst->Instruction.Saturate)
      dst = nir_fsat(b, dst);

   if (dst->num_components == 1)
      dst = nir_replicate(b, dst, 4);
   else if (dst->num_components == 2)
      dst = nir_pad_vector_imm_int(b, dst, 0, 4); /* for 64->32 conversions */

   assert(dst->num_components == 4);

   if (tgsi_dst->Register.File == TGSI_FILE_OUTPUT) {
      ttn_store_output_dst(c, tgsi_dst, dst);
      return;
   }

   /* Finally, copy the SSA def to the NIR variable/register */
   nir_variable *var = ttn_get_var(c, tgsi_dst);
   if (var) {
      unsigned index = tgsi_dst->Register.Index;
      unsigned offset = 0;
      if (tgsi_dst->Register.File == TGSI_FILE_TEMPORARY)
         offset = c->temp_regs[index].offset;
      struct tgsi_ind_register *indirect = tgsi_dst->Register.Indirect ?
                                           &tgsi_dst->Indirect : NULL;
      nir_store_deref(b, ttn_array_deref(c, var, offset, indirect), dst,
                      tgsi_dst->Register.WriteMask);
   } else {
      unsigned index = tgsi_dst->Register.Index;
      nir_def *reg = NULL;
      unsigned base_offset = 0;

      if (tgsi_dst->Register.File == TGSI_FILE_TEMPORARY) {
         assert(!c->temp_regs[index].var && "handled above");
         if (tgsi_dst->Register.Indirect) {   /* 按失败处理，不断言 */
            ttn_failf(c, "indirect write to the non-array temporary TEMP[%u]",
                      index);
            return;
         }

         reg = c->temp_regs[index].reg;
         base_offset = c->temp_regs[index].offset;
      } else if (tgsi_dst->Register.File == TGSI_FILE_ADDRESS) {
         assert(index == 0);
         reg = c->addr_reg;
      } else if (tgsi_dst->Register.File == TGSI_FILE_NULL) {
         /* 结果不要的写（例如不取旧值的原子）。 */
         return;
      }

      if (!reg) {
         ttn_failf(c, "write to %s[%u] (file %u) is not supported",
                   tgsi_file_name(tgsi_dst->Register.File), index,
                   tgsi_dst->Register.File);
         return;
      }

      if (tgsi_dst->Register.Indirect) {
         nir_def *indirect = ttn_src_for_indirect(c, &tgsi_dst->Indirect);
         nir_store_reg_indirect(b, dst, reg, indirect, .base = base_offset,
                                .write_mask = tgsi_dst->Register.WriteMask);
      } else {
         nir_build_store_reg(b, dst, reg, .base = base_offset,
                             .write_mask = tgsi_dst->Register.WriteMask);
      }
   }
}

/**
 * Puts a NIR intrinsic to store of each TGSI_FILE_OUTPUT value to the output
 * variables at the end of the shader.
 *
 * We don't generate these incrementally as the TGSI_FILE_OUTPUT values are
 * written, because there's no output load intrinsic, which means we couldn't
 * handle writemasks.
 */
static void
ttn_add_output_stores(struct ttn_compile *c)
{
   nir_builder *b = &c->build;
   const unsigned clip_cull_count =
      c->build.shader->info.clip_distance_array_size +
      c->build.shader->info.cull_distance_array_size;

   /* 外壳的输出在写出处直接落进输出变量（见 ttn_store_output_dst()），没有
    * 输出寄存器，收尾不存。 */
   if (c->build.shader->info.stage == MESA_SHADER_TESS_CTRL)
      return;

   for (int i = 0; i < c->build.shader->num_outputs; i++) {
      nir_variable *var = c->outputs[i];
      if (!var)
         continue;

      nir_def *store_value =
         c->output_regs[i].var ?
            nir_load_deref(b, ttn_array_deref(c, c->output_regs[i].var,
                                              c->output_regs[i].offset, NULL)) :
            nir_build_load_reg(b, 4, 32, c->output_regs[i].reg,
                               .base = c->output_regs[i].offset);

      uint32_t store_mask = BITFIELD_MASK(store_value->num_components);
      if (c->build.shader->info.stage == MESA_SHADER_FRAGMENT) {
         /* TGSI uses TGSI_SEMANTIC_POSITION.z for the depth output
          * and TGSI_SEMANTIC_STENCIL.y for the stencil output,
          * while NIR uses a single-component output.
          */
         if (var->data.location == FRAG_RESULT_DEPTH)
            store_value = nir_channel(b, store_value, 2);
         else if (var->data.location == FRAG_RESULT_STENCIL)
            store_value = nir_channel(b, store_value, 1);
         else if (var->data.location == FRAG_RESULT_SAMPLE_MASK)
            store_value = nir_channel(b, store_value, 0);
      } else {
         /* FOGC, LAYER, and PSIZ are scalar values.  VIEWPORT 与 PRIMITIVE_ID
          * 也是标量。TGSI 把它们放在 .x，但 d3d10umd 声明系统值输出时使用 DXBC
          * 打包它的分量（ANGLE 的点几何着色器："DCL OUT[2].y, LAYER"，o1 的另一半
          * 是纹理坐标），因此取第一个声明的分量。
          */
         if (var->data.location == VARYING_SLOT_FOGC ||
             var->data.location == VARYING_SLOT_LAYER ||
             var->data.location == VARYING_SLOT_PSIZ ||
             var->data.location == VARYING_SLOT_VIEWPORT ||
             var->data.location == VARYING_SLOT_PRIMITIVE_ID) {
            unsigned mask = c->scan->output_usagemask[i];
            unsigned chan = (mask & TGSI_WRITEMASK_X) || !mask ? 0 : ffs(mask) - 1;
            store_value = nir_channel(b, store_value, chan);
         }
         if (var->data.location == VARYING_SLOT_CLIP_DIST0)
            store_mask = BITFIELD_MASK(MIN2(clip_cull_count, 4));
         else if (var->data.location == VARYING_SLOT_CLIP_DIST1) {
            if (clip_cull_count > 4)
               store_mask = BITFIELD_MASK(clip_cull_count - 4);
            else
               store_mask = 0;
         }
      }

      if (b->shader->options->compact_arrays &&
          (var->data.location == VARYING_SLOT_CLIP_DIST0 ||
           var->data.location == VARYING_SLOT_CLIP_DIST1)) {
         if (!store_mask)
            continue;

         nir_deref_instr *deref = nir_build_deref_var(b, c->clipdist);
         nir_def *zero = nir_imm_zero(b, 1, 32);
         unsigned offset = var->data.location == VARYING_SLOT_CLIP_DIST1 ? 4 : 0;
         unsigned size = var->data.location == VARYING_SLOT_CLIP_DIST1 ?
                          clip_cull_count : MIN2(4, clip_cull_count);
         for (unsigned i = offset; i < size; i++) {
            /* deref the array member and store each component */
            nir_deref_instr *component_deref = nir_build_deref_array_imm(b, deref, i);
            nir_def *val = zero;
            if (store_mask & BITFIELD_BIT(i - offset))
               val = nir_channel(b, store_value, i - offset);
            nir_store_deref(b, component_deref, val, 0x1);
         }
      } else {
         nir_deref_instr *deref = nir_build_deref_var(b, var);
         nir_store_deref(b, deref, store_value, store_mask);
      }
   }
}

/**
 * 把构建器切到当前 BGNSUB 所属子程序的 NIR 函数。
 * 前端把每个 D3D 标号的子程序体排在主程序体之后，所以主程序体的构建器只
 * 保存一次，ENDSUB 时恢复。
 */
static void
ttn_enter_subroutine(struct ttn_compile *c)
{
   struct ttn_subroutine *sub;

   if (c->cur_sub) {
      ttn_fail(c, "BGNSUB inside a subroutine");
      return;
   }
   if (c->next_sub >= c->num_subs) {
      /* 预扫描与解析走的是一条 token 流，个数应当一致；不一致说明标号表
       * 与主体对不上，按坏输入回错。 */
      ttn_fail(c, "BGNSUB without a scanned subroutine");
      return;
   }

   sub = &c->subs[c->next_sub++];

   if (!c->main_build_saved) {
      c->main_build = c->build;
      c->main_build_saved = true;
   }

   c->build = nir_builder_create(sub->impl);
   c->build.cursor = nir_after_cf_list(&sub->impl->body);
   c->build.fp_math_ctrl = c->main_build.fp_math_ctrl;
   c->build.constant_fold_alu = c->main_build.constant_fold_alu;

   /* CONT 的记号也按函数分开：它是 decl_reg 的 SSA 值，不能跨函数引用。 */
   c->main_cont_flag = c->cont_flag;
   c->cont_flag = NULL;

   c->cur_sub = sub;
}

static void
ttn_leave_subroutine(struct ttn_compile *c)
{
   if (!c->cur_sub) {
      ttn_fail(c, "ENDSUB without BGNSUB");
      return;
   }

   c->cur_sub = NULL;
   c->build = c->main_build;
   c->cont_flag = c->main_cont_flag;
   c->main_cont_flag = NULL;
}

/**
 * Parses the given TGSI tokens.
 */
static void
ttn_parse_tgsi(struct ttn_compile *c, const void *tgsi_tokens)
{
   struct tgsi_parse_context parser;
   ASSERTED int ret;

   ret = tgsi_parse_init(&parser, tgsi_tokens);
   assert(ret == TGSI_PARSE_OK);

   /* ttn_scan_switch() 读取它来预扫描 switch。 */
   c->parser = &parser;

   /* 子程序的标号表与 NIR 函数要在解析声明之前建好：
   * 有子程序时临时寄存器与 aL 改用着色器级变量（ttn_reg_var()），声明阶段
   * 就要按 has_subs 分派。 */
   ttn_scan_subroutines(c, tgsi_tokens);
   if (c->fail)
      return;

   while (!c->fail && !tgsi_parse_end_of_tokens(&parser)) {
      tgsi_parse_token(&parser);
      c->token = &parser.FullToken;

      switch (parser.FullToken.Token.Type) {
      case TGSI_TOKEN_TYPE_DECLARATION:
         ttn_emit_declaration(c);
         break;

      case TGSI_TOKEN_TYPE_INSTRUCTION:
         if (parser.FullToken.FullInstruction.Instruction.Opcode ==
             TGSI_OPCODE_BGNSUB) {
            ttn_enter_subroutine(c);
            break;
         }
         if (parser.FullToken.FullInstruction.Instruction.Opcode ==
             TGSI_OPCODE_ENDSUB) {
            ttn_leave_subroutine(c);
            break;
         }
         if (parser.FullToken.FullInstruction.Instruction.Opcode == TGSI_OPCODE_RET &&
             c->cur_sub == NULL &&
             c->scan->processor != MESA_SHADER_GEOMETRY) {
            /* We have to be conservative and add output stores before each return.
             * Hopefully stores will be optimized out later if not actually required.
             * 几何着色器除外，其输出在每个 EMIT 处存储。
             * 子程序也除外：子程序的 RET 返回调用方，而不是从着色器返回。 */
            ttn_add_output_stores(c);
         }
         ttn_emit_instruction(c);
         break;

      case TGSI_TOKEN_TYPE_IMMEDIATE:
         ttn_emit_immediate(c);
         break;
      }
   }

   c->parser = NULL;
   tgsi_parse_free(&parser);
}

static void
ttn_read_pipe_caps(struct ttn_compile *c,
                   struct pipe_screen *screen)
{
   c->cap_samplers_as_deref = screen->caps.nir_samplers_as_deref;
   c->cap_face_is_sysval = screen->caps.fs_face_is_integer_sysval;
   c->cap_position_is_sysval = screen->caps.fs_position_is_sysval;
   c->cap_point_is_sysval = screen->caps.fs_point_is_sysval;
   c->cap_integers = screen->shader_caps[c->scan->processor].integers;
   c->cap_tg4_component_in_swizzle =
       screen->caps.tgsi_tg4_component_in_swizzle;
   c->cap_pixel_center_integer = screen->caps.fs_coord_pixel_center_integer;
   c->cap_pixel_center_half_integer =
      screen->caps.fs_coord_pixel_center_half_integer;
   c->indirect_sview_slots =
      MIN2(c->indirect_sview_slots,
           screen->shader_caps[c->scan->processor].max_sampler_views);
   c->indirect_sampler_slots =
      MIN2(c->indirect_sampler_slots,
           screen->shader_caps[c->scan->processor].max_texture_samplers);
   c->vs_max_inputs =
      MIN2(c->vs_max_inputs, screen->shader_caps[MESA_SHADER_VERTEX].max_inputs);
}

#define BITSET_SET32(bitset, u32_mask) do { \
   STATIC_ASSERT(sizeof((bitset)[0]) >= sizeof(u32_mask)); \
   BITSET_ZERO(bitset); \
   (bitset)[0] = (u32_mask); \
} while (0)

/* 属性表把没出现的属性读成 0，而 0 又是间隔（奇分数）与绕向（逆时针）的
 * 合法取值。外壳与域各声明一份，收这四个属性之前先看令牌里有没有它：没出现
 * 的保留 NIR 的缺省，与收到之前的域着色器行为一致。 */
enum {
   TTN_TESS_PROP_PRIM_MODE = 1u << 0,
   TTN_TESS_PROP_SPACING = 1u << 1,
   TTN_TESS_PROP_VERTEX_ORDER_CW = 1u << 2,
   TTN_TESS_PROP_POINT_MODE = 1u << 3,
};

static unsigned
ttn_tess_property_mask(const struct tgsi_token *tokens)
{
   struct tgsi_parse_context ctx;
   unsigned mask = 0;

   if (tgsi_parse_init(&ctx, tokens) != TGSI_PARSE_OK)
      return 0;

   while (!tgsi_parse_end_of_tokens(&ctx)) {
      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_PROPERTY)
         continue;

      switch (ctx.FullToken.FullProperty.Property.PropertyName) {
      case TGSI_PROPERTY_TES_PRIM_MODE:
         mask |= TTN_TESS_PROP_PRIM_MODE;
         break;
      case TGSI_PROPERTY_TES_SPACING:
         mask |= TTN_TESS_PROP_SPACING;
         break;
      case TGSI_PROPERTY_TES_VERTEX_ORDER_CW:
         mask |= TTN_TESS_PROP_VERTEX_ORDER_CW;
         break;
      case TGSI_PROPERTY_TES_POINT_MODE:
         mask |= TTN_TESS_PROP_POINT_MODE;
         break;
      default:
         break;
      }
   }
   tgsi_parse_free(&ctx);

   return mask;
}

/* 输入校验。
 *
 * 翻译过程按寄存器号直接取表：c->inputs、c->outputs、c->output_regs、
 * c->temp_regs、c->imm_defs 与采样视图的类型表按声明的最大号分配，
 * c->samplers、c->images、c->ssbo 按 gallium 的槽上限分配；各翻译函数里的
 * 断言假定操作数落在这些表内、内存操作码的资源文件相配。tgsi_scan_shader
 * 的 file_max 只来自声明，不看指令的操作数，所以在解析之前按扫描结果把每条
 * 指令的操作数校验一遍：不合的整条着色器回错，原因写指令号、操作码名、操作数
 * 与取值。校验之后的断言是翻译器自身的不变量。 */
static bool
ttn_check_register(struct ttn_compile *c, unsigned insn, const char *op,
                   const char *role, unsigned file, int index, bool indirect,
                   bool dimension, int dim_index)
{
   const struct tgsi_shader_info *scan = c->scan;
   unsigned limit = 0;

   if (file >= TGSI_FILE_COUNT) {
      ttn_failf(c, "instruction %u (%s): %s uses register file %u, which does "
                   "not exist", insn, op, role, file);
      return false;
   }
   if (index < 0) {
      ttn_failf(c, "instruction %u (%s): %s %s[%d] has a negative index", insn,
                op, role, tgsi_file_name(file), index);
      return false;
   }

   switch (file) {
   case TGSI_FILE_INPUT:
      /* 带相对下标的输入读在声明过的输入上逐个选（ttn_input_indirect()），
       * 基址不取表。 */
      if (indirect)
         break;
      FALLTHROUGH;
   case TGSI_FILE_OUTPUT:
   case TGSI_FILE_TEMPORARY:
   case TGSI_FILE_IMMEDIATE:
   case TGSI_FILE_SYSTEM_VALUE:
   case TGSI_FILE_SAMPLER_VIEW:
      if (index > scan->file_max[file]) {
         ttn_failf(c, "instruction %u (%s): %s %s[%d] is not declared (the "
                      "highest declared index is %d)", insn, op, role,
                   tgsi_file_name(file), index, scan->file_max[file]);
         return false;
      }
      if (file == TGSI_FILE_SAMPLER_VIEW)
         limit = PIPE_MAX_SHADER_SAMPLER_VIEWS;
      break;
   case TGSI_FILE_ADDRESS:
      limit = 1;
      break;
   case TGSI_FILE_SAMPLER:
      limit = PIPE_MAX_SAMPLERS;
      break;
   case TGSI_FILE_IMAGE:
      limit = PIPE_MAX_SHADER_IMAGES;
      break;
   case TGSI_FILE_BUFFER:
      limit = PIPE_MAX_SHADER_BUFFERS;
      break;
   case TGSI_FILE_CONSTANT:
      if (dimension && dim_index >= PIPE_MAX_CONSTANT_BUFFERS) {
         ttn_failf(c, "instruction %u (%s): %s reads constant buffer %d (%u "
                      "buffers exist)", insn, op, role, dim_index,
                   PIPE_MAX_CONSTANT_BUFFERS);
         return false;
      }
      break;
   default:
      break;
   }

   if (limit && (unsigned)index >= limit) {
      ttn_failf(c, "instruction %u (%s): %s %s[%d] is past the %u registers "
                   "the translation supports", insn, op, role,
                tgsi_file_name(file), index, limit);
      return false;
   }

   if (dimension &&
       (file == TGSI_FILE_TEMPORARY || file == TGSI_FILE_ADDRESS ||
        file == TGSI_FILE_IMMEDIATE || file == TGSI_FILE_SYSTEM_VALUE)) {
      ttn_failf(c, "instruction %u (%s): %s %s[%d] has a 2D index", insn, op,
                role, tgsi_file_name(file), index);
      return false;
   }
   return true;
}

static bool
ttn_check_operand_file(struct ttn_compile *c, unsigned insn, const char *op,
                       const struct tgsi_full_instruction *inst, unsigned src,
                       unsigned want)
{
   const unsigned num_srcs = inst->Instruction.NumSrcRegs;

   if (src >= num_srcs) {
      ttn_failf(c, "instruction %u (%s): has %u sources, source %u (a %s "
                   "register) is missing", insn, op, num_srcs, src,
                tgsi_file_name(want));
      return false;
   }
   const unsigned file = inst->Src[src].Register.File;
   if (file != want) {
      ttn_failf(c, "instruction %u (%s): source %u is a %s register (file %u), "
                   "it must be a %s register", insn, op, src,
                tgsi_file_name(file), file, tgsi_file_name(want));
      return false;
   }
   return true;
}

static void
ttn_validate_instruction(struct ttn_compile *c,
                         const struct tgsi_full_instruction *inst,
                         unsigned insn)
{
   const unsigned opcode = inst->Instruction.Opcode;
   const unsigned num_srcs = inst->Instruction.NumSrcRegs;
   char role[32];

   if (opcode >= TGSI_OPCODE_LAST) {
      ttn_failf(c, "instruction %u: TGSI opcode %u does not exist", insn,
                opcode);
      return;
   }
   const char *op = tgsi_get_opcode_name(opcode);

   for (unsigned i = 0; i < num_srcs; i++) {
      const struct tgsi_full_src_register *s = &inst->Src[i];

      snprintf(role, sizeof(role), "source %u", i);
      if (!ttn_check_register(c, insn, op, role, s->Register.File,
                              s->Register.Index, s->Register.Indirect,
                              s->Register.Dimension, s->Dimension.Index))
         return;
      snprintf(role, sizeof(role), "source %u address", i);
      if (s->Register.Indirect &&
          !ttn_check_register(c, insn, op, role, s->Indirect.File,
                              s->Indirect.Index, false, false, 0))
         return;
      snprintf(role, sizeof(role), "source %u 2D address", i);
      if (s->Register.Dimension && s->Dimension.Indirect &&
          !ttn_check_register(c, insn, op, role, s->DimIndirect.File,
                              s->DimIndirect.Index, false, false, 0))
         return;
   }

   for (unsigned i = 0; i < inst->Instruction.NumDstRegs; i++) {
      const struct tgsi_full_dst_register *d = &inst->Dst[i];

      snprintf(role, sizeof(role), "destination %u", i);
      if (!ttn_check_register(c, insn, op, role, d->Register.File,
                              d->Register.Index, d->Register.Indirect,
                              d->Register.Dimension, d->Dimension.Index))
         return;
      snprintf(role, sizeof(role), "destination %u address", i);
      if (d->Register.Indirect &&
          !ttn_check_register(c, insn, op, role, d->Indirect.File,
                              d->Indirect.Index, false, false, 0))
         return;
      snprintf(role, sizeof(role), "destination %u 2D address", i);
      if (d->Register.Dimension && d->Dimension.Indirect &&
          !ttn_check_register(c, insn, op, role, d->DimIndirect.File,
                              d->DimIndirect.Index, false, false, 0))
         return;
   }

   if (inst->Instruction.Texture) {
      for (unsigned i = 0; i < inst->Texture.NumOffsets; i++) {
         snprintf(role, sizeof(role), "texel offset %u", i);
         if (!ttn_check_register(c, insn, op, role, inst->TexOffsets[i].File,
                                 inst->TexOffsets[i].Index, false, false, 0))
            return;
      }
   }

   /* 旧式取数指令与 TXQ 以采样器号同时作采样视图号，c->samplers 按
    * PIPE_MAX_SAMPLERS 分配：操作数是别的文件时，上面只按那个文件的上限查过。 */
   const int legacy_samp = ttn_legacy_tex_sampler_src(opcode);
   if (legacy_samp >= 0 &&
       !ttn_check_operand_file(c, insn, op, inst, legacy_samp,
                               TGSI_FILE_SAMPLER))
      return;

   switch (opcode) {
   case TGSI_OPCODE_SAMPLE_I:
   case TGSI_OPCODE_SAMPLE_I_MS:
   case TGSI_OPCODE_SVIEWINFO:
      ttn_check_operand_file(c, insn, op, inst, 1, TGSI_FILE_SAMPLER_VIEW);
      break;
   case TGSI_OPCODE_SAMPLE:
   case TGSI_OPCODE_SAMPLE_B:
   case TGSI_OPCODE_SAMPLE_C:
   case TGSI_OPCODE_SAMPLE_C_LZ:
   case TGSI_OPCODE_SAMPLE_D:
   case TGSI_OPCODE_SAMPLE_L:
   case TGSI_OPCODE_GATHER4:
   case TGSI_OPCODE_LOD:
      if (ttn_check_operand_file(c, insn, op, inst, 1, TGSI_FILE_SAMPLER_VIEW))
         ttn_check_operand_file(c, insn, op, inst, 2, TGSI_FILE_SAMPLER);
      break;
   case TGSI_OPCODE_LOAD:
   case TGSI_OPCODE_RESQ:
   case TGSI_OPCODE_STORE:
   case TGSI_OPCODE_ATOMUADD:
   case TGSI_OPCODE_ATOMXCHG:
   case TGSI_OPCODE_ATOMCAS:
   case TGSI_OPCODE_ATOMAND:
   case TGSI_OPCODE_ATOMOR:
   case TGSI_OPCODE_ATOMXOR:
   case TGSI_OPCODE_ATOMUMIN:
   case TGSI_OPCODE_ATOMUMAX:
   case TGSI_OPCODE_ATOMIMIN:
   case TGSI_OPCODE_ATOMIMAX: {
      /* ttn_mem() 的资源：STORE 在目的 0，其余在源 0。 */
      const bool store = opcode == TGSI_OPCODE_STORE;
      const struct tgsi_src_register *res = &inst->Src[0].Register;
      unsigned file, index;
      bool res_indirect;

      if (store ? !inst->Instruction.NumDstRegs : !num_srcs) {
         ttn_failf(c, "instruction %u (%s): the resource operand is missing",
                   insn, op);
         return;
      }
      if (store) {
         file = inst->Dst[0].Register.File;
         index = inst->Dst[0].Register.Index;
         res_indirect = inst->Dst[0].Register.Indirect;
      } else {
         file = res->File;
         index = res->Index;
         res_indirect = res->Indirect;
      }
      if (file != TGSI_FILE_BUFFER && file != TGSI_FILE_MEMORY &&
          file != TGSI_FILE_IMAGE) {
         ttn_failf(c, "instruction %u (%s): the resource is a %s register "
                      "(file %u); it must be a buffer, shared memory or image",
                   insn, op, tgsi_file_name(file), file);
         return;
      }
      if (res_indirect) {
         ttn_failf(c, "instruction %u (%s): indirect index on %s[%u]", insn,
                   op, tgsi_file_name(file), index);
         return;
      }
      if (opcode == TGSI_OPCODE_RESQ && file != TGSI_FILE_IMAGE) {
         ttn_failf(c, "instruction %u (%s): size query on %s[%u]: only images "
                      "are supported", insn, op, tgsi_file_name(file), index);
         return;
      }
      break;
   }
   default:
      break;
   }
}

static void
ttn_validate_tgsi(struct ttn_compile *c, const void *tgsi_tokens)
{
   struct tgsi_parse_context parser;
   unsigned insn = 0;

   if (tgsi_parse_init(&parser, tgsi_tokens) != TGSI_PARSE_OK) {
      ttn_fail(c, "the TGSI tokens do not start with a valid header");
      return;
   }
   while (!c->fail && !tgsi_parse_end_of_tokens(&parser)) {
      tgsi_parse_token(&parser);
      if (parser.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;
      ttn_validate_instruction(c, &parser.FullToken.FullInstruction, insn);
      insn++;
   }
   tgsi_parse_free(&parser);
}

/**
 * Initializes a TGSI-to-NIR compiler.
 */
static struct ttn_compile *
ttn_compile_init(const void *tgsi_tokens,
                 const nir_shader_compiler_options *options,
                 struct pipe_screen *screen)
{
   struct ttn_compile *c;
   struct nir_shader *s;
   struct tgsi_shader_info scan;
   static int ttn_sh_counter = 0;

   assert(options || screen);
   c = rzalloc(NULL, struct ttn_compile);

   tgsi_scan_shader(tgsi_tokens, &scan);
   c->scan = &scan;

   /* 外壳与域各声明一份四个细分属性；属性表里零值分不出"发了 0"与"没发"，
    * 所以 TCS 只收令牌里实际出现的属性。 */
   const unsigned tess_props =
      scan.processor == MESA_SHADER_TESS_CTRL ?
         ttn_tess_property_mask(tgsi_tokens) : 0;

   if (!options)
      options = screen->nir_options[scan.processor];

   c->build = nir_builder_init_simple_shader(scan.processor, options, "TTN%d",
                                             (int)p_atomic_inc_return(&ttn_sh_counter));

   s = c->build.shader;
   _mesa_blake3_compute(&scan, sizeof(scan), s->info.source_blake3);

   /* 相对下标的资源在 TGSI 里没有声明范围（前端只按基址声明一个采样视图），
    * 能落到的槽只能取 D3D 的槽上限：t# 128 个、s# 16 个
    * [SDK: um/d3d11.h 的 D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT、
    * D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT]；有屏时再与屏的上限取小
    * （ttn_read_pipe_caps()）。数组与位图的大小是另一道上限。 */
   c->indirect_sview_slots = MIN2(128, PIPE_MAX_SHADER_SAMPLER_VIEWS);
   c->indirect_sampler_slots = MIN2(16, PIPE_MAX_SAMPLERS);
   c->vs_max_inputs = PIPE_MAX_ATTRIBS;

   if (screen) {
      ttn_read_pipe_caps(c, screen);
   } else {
      /* TTN used to be hard coded to always make FACE a sysval,
       * so it makes sense to preserve that behavior so users don't break. */
      c->cap_face_is_sysval = true;
      /* rk3588gpu-win：没有屏时不知道驱动给哪种像素中心，按两种都
       * 原生给处理，片元位置不改。 */
      c->cap_pixel_center_integer = true;
      c->cap_pixel_center_half_integer = true;
   }

   if (s->info.stage == MESA_SHADER_FRAGMENT)
      s->info.fs.untyped_color_outputs = true;

   s->num_inputs = scan.file_max[TGSI_FILE_INPUT] + 1;
   s->num_uniforms = scan.const_file_max[0] + 1;
   s->num_outputs = scan.file_max[TGSI_FILE_OUTPUT] + 1;
   s->info.num_ssbos = util_last_bit(scan.shader_buffers_declared);
   s->info.num_ubos = util_last_bit(scan.const_buffers_declared >> 1);
   s->info.num_images = util_last_bit(scan.images_declared);
   BITSET_SET32(s->info.images_used, scan.images_declared);
   BITSET_SET32(s->info.image_buffers, scan.images_buffers);
   BITSET_SET32(s->info.msaa_images, scan.msaa_images_declared);
   s->info.num_textures = util_last_bit(scan.samplers_declared);
   BITSET_SET32(s->info.textures_used, scan.samplers_declared);
   BITSET_ZERO(s->info.textures_used_by_txf); /* No scan information yet */
   BITSET_SET32(s->info.samplers_used, scan.samplers_declared);
   s->info.internal = false;

   /* Default for TGSI is separate, this is assumed throughout the tree */
   s->info.separate_shader = true;

   for (unsigned i = 0; i < TGSI_PROPERTY_COUNT; i++) {
      unsigned value = scan.properties[i];

      switch (i) {
      case TGSI_PROPERTY_FS_COLOR0_WRITES_ALL_CBUFS:
         break; /* handled in ttn_emit_declaration */
      case TGSI_PROPERTY_FS_COORD_ORIGIN:
         if (s->info.stage == MESA_SHADER_FRAGMENT)
            s->info.fs.origin_upper_left = value == TGSI_FS_COORD_ORIGIN_UPPER_LEFT;
         break;
      case TGSI_PROPERTY_FS_COORD_PIXEL_CENTER:
         if (s->info.stage == MESA_SHADER_FRAGMENT)
            s->info.fs.pixel_center_integer = value == TGSI_FS_COORD_PIXEL_CENTER_INTEGER;
         break;
      case TGSI_PROPERTY_FS_DEPTH_LAYOUT:
         if (value > TGSI_FS_DEPTH_LAYOUT_UNCHANGED) {
            ttn_failf(c, "invalid FS_DEPTH_LAYOUT property value %u", value);
            break;
         }
         if (s->info.stage == MESA_SHADER_FRAGMENT)
            s->info.fs.depth_layout = ttn_get_depth_layout(value);
         break;
      case TGSI_PROPERTY_FS_EARLY_DEPTH_STENCIL:
         /* D3D 的 forceEarlyDepthStencil，来源 virtio-win-mesa
          * virtio-win-mesa 的 tgsi_to_nir.c；panfrost 见 pan_earlyzs.c 选提前深度。 */
         if (s->info.stage == MESA_SHADER_FRAGMENT)
            s->info.fs.early_fragment_tests = value;
         break;
      case TGSI_PROPERTY_VS_WINDOW_SPACE_POSITION:
         if (s->info.stage == MESA_SHADER_VERTEX)
            s->info.vs.window_space_position = value;
         break;
      case TGSI_PROPERTY_NEXT_SHADER:
         s->info.next_stage = value;
         break;
      case TGSI_PROPERTY_VS_BLIT_SGPRS_AMD:
         if (s->info.stage == MESA_SHADER_VERTEX)
            s->info.vs.blit_sgprs_amd = value;
         break;
      case TGSI_PROPERTY_CS_FIXED_BLOCK_WIDTH:
         if (s->info.stage == MESA_SHADER_COMPUTE)
            s->info.workgroup_size[0] = value;
         break;
      case TGSI_PROPERTY_CS_FIXED_BLOCK_HEIGHT:
         if (s->info.stage == MESA_SHADER_COMPUTE)
            s->info.workgroup_size[1] = value;
         break;
      case TGSI_PROPERTY_CS_FIXED_BLOCK_DEPTH:
         if (s->info.stage == MESA_SHADER_COMPUTE)
            s->info.workgroup_size[2] = value;
         break;
      case TGSI_PROPERTY_CS_USER_DATA_COMPONENTS_AMD:
         if (s->info.stage == MESA_SHADER_COMPUTE)
            s->info.cs.user_data_components_amd = value;
         break;
      case TGSI_PROPERTY_NUM_CLIPDIST_ENABLED:
         s->info.clip_distance_array_size = value;
         break;
      case TGSI_PROPERTY_NUM_CULLDIST_ENABLED:
         s->info.cull_distance_array_size = value;
         break;
      case TGSI_PROPERTY_TCS_VERTICES_OUT:
         /* 外壳输出的控制点个数，NIR 的补丁输出按它
          * 声明数组。来源 virtio-win-mesa 的 tgsi_to_nir.c。
          */
         if (s->info.stage == MESA_SHADER_TESS_CTRL)
            s->info.tess.tcs_vertices_out = value;
         break;
      /* 细分因子的两个属性是给翻译器的指示，在外壳着色器
       * 写细分因子时消费，NIR 里没有对应字段（移植自 virtio-win-mesa
       * virtio-win-mesa 的 tgsi_to_nir.c）。第二部分才用到。
       */
      case TGSI_PROPERTY_TCS_TESS_FACTOR_ROUND_TO_POW2:
         break;
      case TGSI_PROPERTY_TCS_TESS_FACTOR_MAX:
         break;
      /* 域着色器的细分域、划分方式与输出拓扑。
       * D3D 给出的域与 GL 的枚举不同，先换成 mesa_prim。划分号按
       * enum pipe_tess_spacing：0 奇分数、1 偶分数、2 等值；NIR 的
       * gl_tess_spacing 是 1 等值、2 奇分数、3 偶分数，两者不能按取模
       * 互逆（见 nir_to_tgsi_info.c 的三条 STATIC_ASSERT）。来源
       * virtio-win-mesa 的 tgsi_to_nir.c。
       */
      case TGSI_PROPERTY_TES_PRIM_MODE:
         /* 外壳与域各声明一份：真实管线的域着色器只声明域，划分方式与输出
          * 拓扑写在外壳里，两个阶段都收；info.tess 是两阶段共用的一组字段。 */
         if (s->info.stage == MESA_SHADER_TESS_EVAL ||
             (s->info.stage == MESA_SHADER_TESS_CTRL &&
              (tess_props & TTN_TESS_PROP_PRIM_MODE))) {
            switch (value) {
            case MESA_PRIM_LINES:
               s->info.tess._primitive_mode = TESS_PRIMITIVE_ISOLINES;
               break;
            case MESA_PRIM_TRIANGLES:
               s->info.tess._primitive_mode = TESS_PRIMITIVE_TRIANGLES;
               break;
            case MESA_PRIM_QUADS:
               s->info.tess._primitive_mode = TESS_PRIMITIVE_QUADS;
               break;
            default:
               ttn_failf(c, "invalid tessellation primitive %u", value);
               break;
            }
         }
         break;
      case TGSI_PROPERTY_TES_SPACING:
         if (s->info.stage == MESA_SHADER_TESS_EVAL ||
             (s->info.stage == MESA_SHADER_TESS_CTRL &&
              (tess_props & TTN_TESS_PROP_SPACING))) {
            switch (value) {
            case PIPE_TESS_SPACING_FRACTIONAL_ODD:
               s->info.tess.spacing = TESS_SPACING_FRACTIONAL_ODD;
               break;
            case PIPE_TESS_SPACING_FRACTIONAL_EVEN:
               s->info.tess.spacing = TESS_SPACING_FRACTIONAL_EVEN;
               break;
            case PIPE_TESS_SPACING_EQUAL:
               s->info.tess.spacing = TESS_SPACING_EQUAL;
               break;
            default:
               ttn_failf(c, "invalid tessellation spacing %u", value);
               break;
            }
         }
         break;
      case TGSI_PROPERTY_TES_VERTEX_ORDER_CW:
         if (s->info.stage == MESA_SHADER_TESS_EVAL ||
             (s->info.stage == MESA_SHADER_TESS_CTRL &&
              (tess_props & TTN_TESS_PROP_VERTEX_ORDER_CW)))
            s->info.tess.ccw = !value;
         break;
      case TGSI_PROPERTY_TES_POINT_MODE:
         if (s->info.stage == MESA_SHADER_TESS_EVAL ||
             (s->info.stage == MESA_SHADER_TESS_CTRL &&
              (tess_props & TTN_TESS_PROP_POINT_MODE)))
            s->info.tess.point_mode = value;
         break;
      case TGSI_PROPERTY_LEGACY_MATH_RULES:
         s->info.use_legacy_math_rules = value;
         break;
      /* 几何着色器的属性（取值为 enum mesa_prim 或个数，与 d3d10umd 和
       * tgsi_scan 的用法一致）；在下面检查。
       */
      case TGSI_PROPERTY_GS_INPUT_PRIM:
         if (s->info.stage == MESA_SHADER_GEOMETRY)
            s->info.gs.input_primitive = value;
         break;
      case TGSI_PROPERTY_GS_OUTPUT_PRIM:
         if (s->info.stage == MESA_SHADER_GEOMETRY)
            s->info.gs.output_primitive = value;
         break;
      case TGSI_PROPERTY_GS_MAX_OUTPUT_VERTICES:
         if (s->info.stage == MESA_SHADER_GEOMETRY)
            s->info.gs.vertices_out = value;
         break;
      case TGSI_PROPERTY_GS_INVOCATIONS:
         if (s->info.stage == MESA_SHADER_GEOMETRY)
            s->info.gs.invocations = value;
         break;
      default:
         if (value) {
            /* 未知的属性落到这里 */
            ttn_failf(c, "unsupported TGSI property %s (%u) with value %u",
                      tgsi_property_names[i], i, value);
         }
      }
   }

   if (s->info.stage == MESA_SHADER_GEOMETRY) {
      /* TGSI_PROPERTY_GS_INPUT_PRIM 决定按顶点组织的输入数组的长度（tgsi_scan
       * 也据此推出二维输入的维度）。活动流掩码与 uses_end_primitive 来自
       * ttn_finalize_nir() 末尾的 nir_shader_gather_info()。
       */
      switch (s->info.gs.input_primitive) {
      case MESA_PRIM_POINTS:
      case MESA_PRIM_LINES:
      case MESA_PRIM_TRIANGLES:
      case MESA_PRIM_LINES_ADJACENCY:
      case MESA_PRIM_TRIANGLES_ADJACENCY:
         s->info.gs.vertices_in =
            mesa_vertices_per_prim(s->info.gs.input_primitive);
         break;
      default:
         ttn_failf(c, "unsupported geometry shader input primitive %u",
                   s->info.gs.input_primitive);
         break;
      }
      if (s->info.gs.output_primitive != MESA_PRIM_POINTS &&
          s->info.gs.output_primitive != MESA_PRIM_LINE_STRIP &&
          s->info.gs.output_primitive != MESA_PRIM_TRIANGLE_STRIP)
         ttn_failf(c, "unsupported geometry shader output primitive %u",
                   s->info.gs.output_primitive);
      if (!s->info.gs.invocations)
         s->info.gs.invocations = 1;
   }

   s->info.api_subgroup_size_draw_uniform = s->info.stage != MESA_SHADER_COMPUTE;

   if (s->info.stage == MESA_SHADER_COMPUTE &&
       (!s->info.workgroup_size[0] ||
        !s->info.workgroup_size[1] ||
        !s->info.workgroup_size[2]))
      s->info.workgroup_size_variable = true;

   c->inputs = rzalloc_array(c, struct nir_variable *, s->num_inputs);
   c->outputs = rzalloc_array(c, struct nir_variable *, s->num_outputs);

   c->output_regs = rzalloc_array(c, struct ttn_reg_info,
                                  scan.file_max[TGSI_FILE_OUTPUT] + 1);
   c->temp_regs = rzalloc_array(c, struct ttn_reg_info,
                                scan.file_max[TGSI_FILE_TEMPORARY] + 1);
   c->imm_defs = rzalloc_array(c, nir_def *,
                               scan.file_max[TGSI_FILE_IMMEDIATE] + 1);

   c->num_samp_types = scan.file_max[TGSI_FILE_SAMPLER_VIEW] + 1;
   c->samp_types = rzalloc_array(c, nir_alu_type, c->num_samp_types);
   c->sview_targets = rzalloc_array(c, unsigned, c->num_samp_types);

   if (!c->fail)
      ttn_validate_tgsi(c, tgsi_tokens);
   if (!c->fail)
      ttn_parse_tgsi(c, tgsi_tokens);
   if (c->fail)
      return c;   /* 着色器只建了一半，由调用方丢弃 */

   if (c->num_subs) {
      /* 子程序按 NIR 函数建好之后立刻内联。
       * nir_inline_functions 要求函数里的 RETURN 先降成结构化跳转，所以先
       * 运行 nir_lower_returns（ttn_finalize_nir() 里那一遍会成为空操作）。
       * 内联完只剩入口函数，之后的处理与没有子程序时同形。（直接调用：
       * NIR_PASS 里的 "UNUSED bool _" 在 clang-cl 上出 -Wunused 告警。）
       */
      nir_lower_returns(s);
      nir_inline_functions(s);
      nir_remove_non_entrypoints(s);
      /* 主程序的最后一条指令是收尾子程序的 CAL，内联后该节点被删、保存的
       * 构建游标悬空；把游标挪到主程序体末尾，末尾的 ttn_add_output_stores
       * 才有落点。 */
      if (c->main_build_saved)
         c->build.cursor = nir_after_cf_list(&c->build.impl->body);
   }

   /* 几何着色器在每个 EMIT 处存储输出，不在这里存储 */
   if (s->info.stage != MESA_SHADER_GEOMETRY)
      ttn_add_output_stores(c);

   nir_validate_shader(c->build.shader, "TTN: after parsing TGSI and creating the NIR shader");

   return c;
}

static void
ttn_optimize_nir(nir_shader *nir)
{
   bool progress;

   do {
      progress = false;

      NIR_PASS(progress, nir, nir_lower_vars_to_ssa);

      /* Linking deals with unused inputs/outputs, but here we can remove
       * things local to the shader in the hopes that we can cleanup other
       * things. This pass will also remove variables with only stores, so we
       * might be able to make progress after it.
       */
      NIR_PASS(progress, nir, nir_remove_dead_variables,
               nir_var_function_temp | nir_var_shader_temp |
               nir_var_mem_shared,
               NULL);

      NIR_PASS(progress, nir, nir_opt_copy_prop_vars);
      NIR_PASS(progress, nir, nir_opt_dead_write_vars);

      if (nir->options->lower_to_scalar) {
         NIR_PASS(progress, nir, nir_lower_alu_to_scalar,
                    nir->options->lower_to_scalar_filter, NULL);
         NIR_PASS(progress, nir, nir_lower_phis_to_scalar, NULL, NULL);
      }

      NIR_PASS(progress, nir, nir_lower_alu);
      NIR_PASS(progress, nir, nir_lower_pack);
      NIR_PASS(progress, nir, nir_opt_copy_prop);
      NIR_PASS(progress, nir, nir_opt_remove_phis);
      NIR_PASS(progress, nir, nir_opt_dce);
      if (nir_opt_loop(nir)) {
         progress = true;
         NIR_PASS(progress, nir, nir_opt_copy_prop);
         NIR_PASS(progress, nir, nir_opt_dce);
      }
      NIR_PASS(progress, nir, nir_opt_if, nir_opt_if_optimize_phi_true_false);
      NIR_PASS(progress, nir, nir_opt_dead_cf);
      NIR_PASS(progress, nir, nir_opt_cse);

      nir_opt_peephole_select_options peephole_select_options = {
         .limit = 8,
         .indirect_load_ok = true,
         .expensive_alu_ok = true,
      };
      NIR_PASS(progress, nir, nir_opt_peephole_select, &peephole_select_options);

      NIR_PASS(progress, nir, nir_opt_phi_precision);
      NIR_PASS(progress, nir, nir_opt_algebraic);
      NIR_PASS(progress, nir, nir_opt_constant_folding);

      if (!nir->info.flrp_lowered) {
         unsigned lower_flrp =
            (nir->options->lower_flrp16 ? 16 : 0) |
            (nir->options->lower_flrp32 ? 32 : 0) |
            (nir->options->lower_flrp64 ? 64 : 0);

         if (lower_flrp) {
            NIR_PASS(progress, nir, nir_lower_flrp,
                     lower_flrp, false /* always_precise */);
         }

         /* Nothing should rematerialize any flrps, so we only need to do this
          * lowering once.
          */
         nir->info.flrp_lowered = true;
      }

      NIR_PASS(progress, nir, nir_opt_undef);

      nir_opt_peephole_select_options peephole_discard_options = {
         .limit = 0,
         .discard_ok = true,
      };
      NIR_PASS(progress, nir, nir_opt_peephole_select, &peephole_discard_options);
      if (nir->options->max_unroll_iterations) {
         NIR_PASS(progress, nir, nir_opt_loop_unroll);
      }
   } while (progress);
}

static bool
lower_clipdistance_to_array(nir_shader *nir)
{
   bool progress = false;
   nir_variable *dist0 = nir_find_variable_with_location(nir, nir_var_shader_out, VARYING_SLOT_CLIP_DIST0);
   nir_variable *dist1 = nir_find_variable_with_location(nir, nir_var_shader_out, VARYING_SLOT_CLIP_DIST1);
   /* 把 VARYING_SLOT_CLIP_DIST0 的长度扩到裁剪与剔除距离的总数 */
   const unsigned clip_cull_count = nir->info.clip_distance_array_size +
                                    nir->info.cull_distance_array_size;
   dist0->type = glsl_array_type(glsl_float_type(), clip_cull_count, sizeof(float));
   struct set *deletes = _mesa_set_create(NULL, _mesa_hash_pointer, _mesa_key_pointer_equal);
   nir_foreach_function_impl(impl, nir) {
      bool func_progress = false;
      nir_builder b = nir_builder_at(nir_before_impl(impl));
      /* create a new deref for the arrayed clipdistance variable at the start of the function */
      nir_deref_instr *clipdist_deref = nir_build_deref_var(&b, dist0);
      nir_def *zero = nir_imm_zero(&b, 1, 32);
      nir_foreach_block(block, impl) {
         nir_foreach_instr_safe(instr, block) {
            /* filter through until a clipdistance store is reached */
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
            nir_variable *var = nir_deref_instr_get_variable(deref);
            if (var != dist0 && (!dist1 || var != dist1))
               continue;
            b.cursor = nir_before_instr(instr);
            uint32_t wrmask = nir_intrinsic_write_mask(intr);
            unsigned offset = var == dist1 ? 4 : 0;
            /* iterate over the store's writemask for components */
            for (unsigned i = 0; i < clip_cull_count; i++) {
               /* deref the array member and store each component */
               nir_deref_instr *component_deref = nir_build_deref_array_imm(&b, clipdist_deref, i);
               nir_def *val = zero;
               if (wrmask & BITFIELD_BIT(i - offset))
                  val = nir_channel(&b, intr->src[1].ssa, i - offset);
               nir_store_deref(&b, component_deref, val, 0x1);
            }
            func_progress = true;
            /* immediately remove the old store, save the original deref */
            nir_instr_remove(instr);
            _mesa_set_add(deletes, deref);
         }
      }
      nir_progress(func_progress, impl, nir_metadata_none);
      /* derefs must be queued for deletion to avoid deleting the same deref repeatedly */
      set_foreach_remove(deletes, he)
         nir_instr_remove((void*)he->key);
   }
   /* VARYING_SLOT_CLIP_DIST1 is no longer used and can be removed */
   if (dist1)
      exec_node_remove(&dist1->node);
   return progress;
}

/**
 * Finalizes the NIR in a similar way as st_glsl_to_nir does.
 *
 * Drivers expect that these passes are already performed,
 * so we have to do it here too.
 */
static void
ttn_finalize_nir(struct ttn_compile *c, struct pipe_screen *screen)
{
   struct nir_shader *nir = c->build.shader;

   MESA_TRACE_FUNC();

   NIR_PASS(_, nir, nir_lower_returns);

   /* ttn_parse_tgsi() 在每条 RET 之前存储输出，因此写出输出后提前返回的顶点
    * 着色器（D3D10 的 "if ... mov o0, ...; ret; endif"）会在控制流内部留下输出
    * 存储。后端假定每个输出在出口块中只有一次存储（panfrost 的
    * pan_nir_lower_store_component() 会跨块合并两次存储：SSA 无效，且提前返回的
    * 路径丢失输出）。因此让输出经过临时变量，在出口处只复制一次，即这些 pass
    * 期望的形式。（直接调用：NIR_PASS 的 "UNUSED bool _" 在 clang-cl 上产生告警；
    * 下面的 pass 会做验证。）
    * 域着色器同样在每条 RET 前补存输出，panfrost 把它转换成硬件顶点程序后
    * 走同一个 pan_nir_lower_store_component，所以同样经过临时变量；panvk
    * 对所有阶段都先做这一步
    * [参考: mesa/src/mesa-26.0.8/src/panfrost/vulkan/panvk_vX_shader.c]。
    * 外壳的输出在写出处直接存（跨调用可见），几何着色器在每次 EMIT 前存，
    * 都不经这一步。
    */
   if (nir->info.stage == MESA_SHADER_VERTEX ||
       nir->info.stage == MESA_SHADER_TESS_EVAL) {
      nir_lower_io_vars_to_temporaries(nir, nir_shader_get_entrypoint(nir),
                                       nir_var_shader_out);
   }

   NIR_PASS(_, nir, nir_lower_vars_to_ssa);
   NIR_PASS(_, nir, nir_lower_reg_intrinsics_to_ssa);

   NIR_PASS(_, nir, nir_lower_global_vars_to_local);
   NIR_PASS(_, nir, nir_split_var_copies);
   NIR_PASS(_, nir, nir_lower_var_copies);
   NIR_PASS(_, nir, nir_lower_system_values);
   NIR_PASS(_, nir, nir_lower_compute_system_values, NULL);

   if (!screen->caps.texrect) {
      const struct nir_lower_tex_options opts = { .lower_rect = true, };
      NIR_PASS(_, nir, nir_lower_tex, &opts);
   }

   /* driver needs clipdistance as array<float> */
   if ((nir->info.outputs_written &
        (VARYING_BIT_CLIP_DIST0 | VARYING_BIT_CLIP_DIST1)) &&
        nir->options->compact_arrays) {
      NIR_PASS(_, nir, lower_clipdistance_to_array);
   }

   if (nir->options->lower_uniforms_to_ubo)
      NIR_PASS(_, nir, nir_lower_uniforms_to_ubo, false, !c->cap_integers);

   if (nir->options->lower_int64_options)
      NIR_PASS(_, nir, nir_lower_int64);

   if (!c->cap_samplers_as_deref)
      NIR_PASS(_, nir, nir_lower_samplers);

   if (screen->finalize_nir) {
      screen->finalize_nir(screen, nir, true);
   } else {
      ttn_optimize_nir(nir);
   }
   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));

   nir->info.num_images = c->num_images;
   nir->info.num_textures = c->num_samplers;

   nir_validate_shader(nir, "TTN: after all optimizations");
}

static void save_nir_to_disk_cache(struct disk_cache *cache,
                                   uint8_t key[CACHE_KEY_SIZE],
                                   const nir_shader *s)
{
   struct blob blob = {0};

   blob_init(&blob);
   /* Because we cannot fully trust disk_cache_put
    * (EGL_ANDROID_blob_cache) we add the shader size,
    * which we'll check after disk_cache_get().
    */
   if (blob_reserve_uint32(&blob) != 0) {
      blob_finish(&blob);
      return;
   }

   nir_serialize(&blob, s, true);
   *(uint32_t *)blob.data = blob.size;

   disk_cache_put(cache, key, blob.data, blob.size, NULL);
   blob_finish(&blob);
}

static nir_shader *
load_nir_from_disk_cache(struct disk_cache *cache,
                         struct pipe_screen *screen,
                         uint8_t key[CACHE_KEY_SIZE],
                         unsigned processor)
{
   const nir_shader_compiler_options *options = screen->nir_options[processor];
   struct blob_reader blob_reader;
   size_t size;
   nir_shader *s;

   uint32_t *buffer = (uint32_t *)disk_cache_get(cache, key, &size);
   if (!buffer)
      return NULL;

   /* Match found. No need to check crc32 or other things.
    * disk_cache_get is supposed to do that for us.
    * However we do still check if the first element is indeed the size,
    * as we cannot fully trust disk_cache_get (EGL_ANDROID_blob_cache) */
   if (buffer[0] != size) {
      free(buffer);
      return NULL;
   }

   size -= 4;
   blob_reader_init(&blob_reader, buffer + 1, size);
   s = nir_deserialize(NULL, options, &blob_reader);
   free(buffer); /* buffer was malloc-ed */
   return s;
}

/* 记下一次失败的原因：写进本线程的最近原因，调用方给了缓冲区时也写进去。 */
static void
ttn_record_failure(const char *why, char *reason, size_t reason_size)
{
   snprintf(ttn_last_error_msg, sizeof(ttn_last_error_msg), "%s", why);
   ttn_last_error = ttn_last_error_msg;
   if (reason && reason_size)
      snprintf(reason, reason_size, "%s", why);
}

struct nir_shader *
tgsi_to_nir_reason(const void *tgsi_tokens,
                   struct pipe_screen *screen,
                   bool allow_disk_cache,
                   char *reason, size_t reason_size)
{
   struct disk_cache *cache = NULL;
   struct ttn_compile *c;
   struct nir_shader *s = NULL;
   uint8_t key[CACHE_KEY_SIZE];
   unsigned processor;

   ttn_last_error = NULL;
   if (reason && reason_size)
      reason[0] = '\0';

   if (allow_disk_cache)
      cache = screen->get_disk_shader_cache(screen);

   /* Look first in the cache */
   if (cache) {
      disk_cache_compute_key(cache,
                             tgsi_tokens,
                             tgsi_num_tokens(tgsi_tokens) * sizeof(struct tgsi_token),
                             key);
      processor = tgsi_get_processor_type(tgsi_tokens);
      s = load_nir_from_disk_cache(cache, screen, key, processor);
   }

   if (s)
      return s;

#ifndef NDEBUG
   nir_process_debug_variable();
#endif

   if (NIR_DEBUG(TGSI)) {
      fprintf(stderr, "TGSI before translation to NIR:\n");
      tgsi_dump(tgsi_tokens, 0);
   }

   /* Not in the cache */

   c = ttn_compile_init(tgsi_tokens, NULL, screen);
   s = c->build.shader;
   if (c->fail) {
      ttn_record_failure(c->fail, reason, reason_size);
      ralloc_free(s);
      ralloc_free(c);
      return NULL;
   }
   ttn_finalize_nir(c, screen);
   ralloc_free(c);

   if (NIR_DEBUG(TGSI)) {
      mesa_logi("NIR after translation from TGSI:\n");
      nir_log_shaderi(s);
   }

   if (cache)
      save_nir_to_disk_cache(cache, key, s);

   return s;
}

struct nir_shader *
tgsi_to_nir(const void *tgsi_tokens,
            struct pipe_screen *screen,
            bool allow_disk_cache)
{
   return tgsi_to_nir_reason(tgsi_tokens, screen, allow_disk_cache, NULL, 0);
}

struct nir_shader *
tgsi_to_nir_noscreen(const void *tgsi_tokens,
                     const nir_shader_compiler_options *options)
{
   struct ttn_compile *c;
   struct nir_shader *s;

   ttn_last_error = NULL;

   c = ttn_compile_init(tgsi_tokens, options, NULL);
   s = c->build.shader;
   if (c->fail) {
      ttn_record_failure(c->fail, NULL, 0);
      ralloc_free(s);
      s = NULL;
   }
   ralloc_free(c);

   return s;
}
