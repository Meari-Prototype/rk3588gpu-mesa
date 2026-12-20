/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9NineShader_test.c --
 *    D3D9 着色器翻译（D3D9NineShader.c 的 nine_translate_shader）的主机单测。
 *    每个用例是一段手写的 SM1～SM3 字节码，按驱动（D3D9ShaderTranslate.cpp）
 *    的同一组参数翻译；交给 create_fs_state / create_vs_state 的 TGSI 由替身
 *    pipe 留下，再走 tgsi_to_nir 与 nir_validate_shader。
 *
 *    令牌的编码按 d3d9types.h：指令令牌的 0～15 位是操作码，24～27 位是
 *    SM2 起的指令长度（后随的 DWORD 个数）；参数令牌的 0～10 位是寄存器号，
 *    28～30 位与 11～12 位是寄存器类型的低三位与高两位，目的参数的 16～19 位
 *    是写掩码，源参数的 16～23 位是分量选择（0xe4 = xyzw）。
 *
 *    构建：本目录 meson.build（带 gallium panfrost 时）。假屏取
 *    ShaderTestHarness.c。
 * 文档：D9-SHD-XLAT
 */

#include <stdio.h>
#include <string.h>

#include "D3D9NineShader.h"
#include "pipe/p_defines.h"

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "nir/tgsi_to_nir.h"
#include "tgsi/tgsi_parse.h"
#include "util/ralloc.h"

/* ShaderTestHarness.c 的假屏与输出常量的读法。它的头带进 D3D10 的 DDI 头，
 * 与 d3d9.h 一起包含会重复定义，这里只声明用到的几项。 */
extern struct pipe_screen g_screen;
void init_screen(void);
bool nir_output_value(nir_shader *nir, int location, unsigned out[4]);

static unsigned s_failures;

#define CHECK(cond, ...)                                                      \
   do {                                                                       \
      if (!(cond)) {                                                          \
         fprintf(stderr, "FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);      \
         fprintf(stderr, __VA_ARGS__);                                        \
         fprintf(stderr, "\n");                                               \
         ++s_failures;                                                        \
      }                                                                       \
   } while (0)

#define D9_PS(maj, min) (0xffff0000u | ((maj) << 8) | (min))
#define D9_VS(maj, min) (0xfffe0000u | ((maj) << 8) | (min))
#define D9_INSN(op, len) ((DWORD)(op) | ((DWORD)(len) << 24))
#define D9_REG(type, idx) \
   (0x80000000u | (((DWORD)(type) & 7u) << 28) | \
    ((((DWORD)(type) >> 3) & 3u) << 11) | (DWORD)(idx))
#define D9_DST(type, idx, mask) (D9_REG(type, idx) | ((DWORD)(mask) << 16))
#define D9_SRC(type, idx) (D9_REG(type, idx) | (0xe4u << 16))
#define D9_END 0x0000ffffu

#define F_0_25 0x3e800000u
#define F_0_5  0x3f000000u
#define F_0_75 0x3f400000u
#define F_1_0  0x3f800000u
#define F_1_5  0x3fc00000u
#define F_2_0  0x40000000u
#define F_3_0  0x40400000u
#define F_M1_0 0xbf800000u /* -1.0 */

/* ---- 替身 pipe：留下翻译器交来的 TGSI ---- */

/* 立即数寄存器的取值：扫描时先收，选择指令的第二个源要用它判断是不是 0。 */
#define D9_TEST_MAX_IMM 16
/* TGSI 里记下的声明（输出或输入一侧）条数上限 */
#define D9_TEST_MAX_DECL 16

static struct tgsi_token *s_tokens;

static void *
fake_create_shader(struct pipe_context *pipe,
                   const struct pipe_shader_state *state)
{
   (void)pipe;
   s_tokens = tgsi_dup_tokens(state->tokens);
   return s_tokens;
}

static struct pipe_context s_pipe;

/* TGSI 的一条声明（输出或输入一侧）：寄存器号、语义名与下标、写掩码 */
struct d9_decl
{
   unsigned index;
   unsigned name;
   unsigned sem_index;
   unsigned mask;
};

struct d9_result {
   HRESULT hr;
   struct tgsi_token *tokens;  /* 翻译失败时为 NULL */
   nir_shader *nir;            /* tgsi_to_nir 失败时为 NULL */
   const char *nir_error;
   /* TGSI 里的子程序指令：个数、BGNSUB 的指令号与每条 CAL 的目标 */
   unsigned bgnsub, endsub, cal, ret;
   unsigned bgnsub_insn[4];
   unsigned cal_label[4];
   /* 丢弃指令：总条数与落在子程序（BGNSUB 与 ENDSUB 之间）里的条数 */
   unsigned kill, kill_in_sub;
   /* 声明为 POSITION 的输出寄存器号（像素着色器的深度输出），没有声明时为
    * ~0。深度先写临时寄存器，收尾里 MOV 到这个输出：条数与落在子程序里的
    * 条数。 */
   unsigned pos_out;
   unsigned depth_mov, depth_mov_in_sub;
   /* 选择指令（UCMP 或 CMP）的条数，以及其中一侧是带相对下标的常量读、另一
    * 侧是 0 的条数 */
   unsigned select_insn, select_const_zero;
   /* 装进地址寄存器（UARL 或 ARR）的下标来自夹取（IMIN/IMAX/MIN/MAX 写的临时
    * 寄存器）与否 */
   bool addr_from_clamp;
   /* 子程序里装地址寄存器的那条指令（UARL 或 ARR）的源寄存器，以及主程序里
    * 是否有一条以同一个临时寄存器为目的、写 .y 的 MOV */
   unsigned al_src_file, al_src_index;
   bool al_src_from_loop_counter;
   /* TGSI 的声明：输出与输入各前 16 条（语义与下标按 DCL 的用途换出） */
   struct d9_decl out_decl[D9_TEST_MAX_DECL];
   unsigned num_out_decl;
   struct d9_decl in_decl[D9_TEST_MAX_DECL];
   unsigned num_in_decl;
   /* TGSI 的立即数（前 16 条），以及以立即数为源的 MOV 的前 8 个 .x 取值 */
   unsigned imm[D9_TEST_MAX_IMM][4];
   unsigned num_imm;
   unsigned mov_imm[8];
   unsigned num_mov_imm;
   /* 翻译器交回的 nine_shader_info：输入映射（用途码）、常量表槽数、整数与
    * 布尔常量用过的槽、渲染目标掩码、采样器掩码与各采样器的 TGSI 纹理类型 */
   uint16_t input_map[PIPE_MAX_ATTRIBS];
   unsigned num_inputs;
   unsigned const_float_slots, const_int_slots, const_bool_slots;
   unsigned const_used_size;
   bool int_slots_used[NINE_MAX_CONST_I];
   bool bool_slots_used[NINE_MAX_CONST_B];
   uint8_t rt_mask, sampler_mask;
   uint8_t sampler_targets[NINE_MAX_SAMPLERS];
};

/* 声明查找：按 (语义, 下标) 回寄存器号与写掩码（定义在 d9_has_decl 之后）。 */
static bool d9_decl_lookup(const struct d9_decl *decls, unsigned count,
                           unsigned name, unsigned sem_index, unsigned *index,
                           unsigned *mask);

/* 源 i 的四个分量（按分量选择取）是不是全 0 的立即数 */
static bool
d9_src_is_zero_imm(const struct tgsi_full_instruction *in, unsigned i,
                   const unsigned imm[D9_TEST_MAX_IMM][4], unsigned num_imm)
{
   const struct tgsi_src_register *src = &in->Src[i].Register;
   const unsigned swz[4] = { src->SwizzleX, src->SwizzleY, src->SwizzleZ,
                             src->SwizzleW };
   unsigned c;

   if (src->File != TGSI_FILE_IMMEDIATE || src->Index >= num_imm)
      return false;
   for (c = 0; c < 4; c++)
      if (imm[src->Index][swz[c]] != 0)
         return false;
   return true;
}

/* 源 i 是不是带相对下标的常量读 */
static bool
d9_src_is_indirect_const(const struct tgsi_full_instruction *in, unsigned i)
{
   return in->Src[i].Register.File == TGSI_FILE_CONSTANT &&
          in->Src[i].Register.Indirect;
}

static void
d9_scan(struct d9_result *r)
{
   struct tgsi_parse_context ctx;
   unsigned insn = 0;
   /* 主程序里见过写 .y 的临时寄存器（循环体里的 aL 抄写），最多记 8 个 */
   unsigned mov_y_temp[8];
   unsigned num_mov_y = 0;
   /* 夹取指令（IMIN/IMAX/MIN/MAX）写过的临时寄存器，最多记 8 个 */
   unsigned clamp_temp[8];
   unsigned num_clamp = 0;
   unsigned imm_u[D9_TEST_MAX_IMM][4];
   unsigned num_imm = 0;
   unsigned sub_depth = 0;
   unsigned i;

   r->pos_out = ~0u;
   if (tgsi_parse_init(&ctx, r->tokens) != TGSI_PARSE_OK)
      return;
   while (!tgsi_parse_end_of_tokens(&ctx)) {
      const struct tgsi_full_instruction *in;

      tgsi_parse_token(&ctx);
      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
         const struct tgsi_full_declaration *decl =
            &ctx.FullToken.FullDeclaration;
         if (decl->Declaration.File == TGSI_FILE_OUTPUT &&
             decl->Semantic.Name == TGSI_SEMANTIC_POSITION)
            r->pos_out = decl->Range.First;
         if (decl->Declaration.File == TGSI_FILE_OUTPUT &&
             r->num_out_decl < ARRAY_SIZE(r->out_decl)) {
            struct d9_decl *d = &r->out_decl[r->num_out_decl++];
            d->index = decl->Range.First;
            d->name = decl->Semantic.Name;
            d->sem_index = decl->Semantic.Index;
            d->mask = decl->Declaration.UsageMask;
         } else if (decl->Declaration.File == TGSI_FILE_INPUT &&
                    r->num_in_decl < ARRAY_SIZE(r->in_decl)) {
            struct d9_decl *d = &r->in_decl[r->num_in_decl++];
            d->index = decl->Range.First;
            d->name = decl->Semantic.Name;
            d->sem_index = decl->Semantic.Index;
            d->mask = decl->Declaration.UsageMask;
         }
         continue;
      }
      if (ctx.FullToken.Token.Type == TGSI_TOKEN_TYPE_IMMEDIATE) {
         const struct tgsi_full_immediate *imm = &ctx.FullToken.FullImmediate;
         if (num_imm < D9_TEST_MAX_IMM &&
             imm->Immediate.NrTokens >= 5) {
            for (i = 0; i < 4; i++)
               imm_u[num_imm][i] = imm->u[i].Uint;
            num_imm++;
         }
         continue;
      }
      if (ctx.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;
      in = &ctx.FullToken.FullInstruction;
      switch (in->Instruction.Opcode) {
      case TGSI_OPCODE_BGNSUB:
         if (r->bgnsub < ARRAY_SIZE(r->bgnsub_insn))
            r->bgnsub_insn[r->bgnsub] = insn;
         r->bgnsub++;
         sub_depth++;
         break;
      case TGSI_OPCODE_ENDSUB:
         r->endsub++;
         if (sub_depth)
            sub_depth--;
         break;
      case TGSI_OPCODE_CAL:
         if (r->cal < ARRAY_SIZE(r->cal_label))
            r->cal_label[r->cal] = in->Instruction.Label ? in->Label.Label : ~0u;
         r->cal++;
         break;
      case TGSI_OPCODE_RET:
         r->ret++;
         break;
      case TGSI_OPCODE_KILL:
         r->kill++;
         if (sub_depth)
            r->kill_in_sub++;
         break;
      case TGSI_OPCODE_UARL:
      case TGSI_OPCODE_ARL:
      case TGSI_OPCODE_ARR:
         /* 下标先夹取再装进地址寄存器：源是夹取指令写过的临时寄存器 */
         if (in->Src[0].Register.File == TGSI_FILE_TEMPORARY) {
            for (i = 0; i < num_clamp; i++) {
               if (clamp_temp[i] == (unsigned)in->Src[0].Register.Index)
                  r->addr_from_clamp = true;
            }
         }
         if (!sub_depth)
            break;
         r->al_src_file = in->Src[0].Register.File;
         r->al_src_index = in->Src[0].Register.Index;
         if (r->al_src_file != TGSI_FILE_TEMPORARY)
            break;
         for (i = 0; i < num_mov_y; i++) {
            if (mov_y_temp[i] == r->al_src_index)
               r->al_src_from_loop_counter = true;
         }
         break;
      case TGSI_OPCODE_IMIN:
      case TGSI_OPCODE_IMAX:
      case TGSI_OPCODE_MIN:
      case TGSI_OPCODE_MAX:
         if (in->Dst[0].Register.File == TGSI_FILE_TEMPORARY &&
             num_clamp < ARRAY_SIZE(clamp_temp))
            clamp_temp[num_clamp++] = in->Dst[0].Register.Index;
         break;
      case TGSI_OPCODE_MOV:
         /* 深度输出：写声明为 POSITION 的那个输出寄存器的 MOV（收尾里
          * MOV 输出, oDepth 临时寄存器的 .x） */
         if (in->Dst[0].Register.File == TGSI_FILE_OUTPUT &&
             in->Dst[0].Register.Index == r->pos_out) {
            r->depth_mov++;
            if (sub_depth)
               r->depth_mov_in_sub++;
         }
         /* 只收主程序的（子程序里的寄存器不属于循环体） */
         if (!sub_depth && num_mov_y < ARRAY_SIZE(mov_y_temp) &&
             in->Dst[0].Register.File == TGSI_FILE_TEMPORARY &&
             (in->Dst[0].Register.WriteMask & TGSI_WRITEMASK_Y))
            mov_y_temp[num_mov_y++] = in->Dst[0].Register.Index;
         /* 直接从立即数读的 MOV（defi 的循环计数等）：记 .x 分量的取值 */
         if (in->Src[0].Register.File == TGSI_FILE_IMMEDIATE &&
             in->Src[0].Register.Index < num_imm &&
             r->num_mov_imm < ARRAY_SIZE(r->mov_imm))
            r->mov_imm[r->num_mov_imm++] =
               imm_u[in->Src[0].Register.Index][in->Src[0].Register.SwizzleX];
         break;
      case TGSI_OPCODE_UCMP:
      case TGSI_OPCODE_CMP:
         r->select_insn++;
         /* UCMP/CMP 的源 1 与源 2 是选与被选的两侧：一侧是带相对下标的常量
          * 读、另一侧是 0 的立即数，即越界时结果为 0。 */
         if ((d9_src_is_indirect_const(in, 1) &&
              d9_src_is_zero_imm(in, 2, imm_u, num_imm)) ||
             (d9_src_is_indirect_const(in, 2) &&
              d9_src_is_zero_imm(in, 1, imm_u, num_imm)))
            r->select_const_zero++;
         break;
      default:
         break;
      }
      insn++;
   }
   for (i = 0; i < num_imm; i++) {
      r->imm[i][0] = imm_u[i][0];
      r->imm[i][1] = imm_u[i][1];
      r->imm[i][2] = imm_u[i][2];
      r->imm[i][3] = imm_u[i][3];
   }
   r->num_imm = num_imm;
   tgsi_parse_free(&ctx);
}

/* 按驱动的参数翻译一段字节码（dwords 个 DWORD），成功时接着走 tgsi_to_nir。
 * alpha_test_emulation 是 nine_shader_info 里同名字段的取值（PIPE_FUNC_*）。 */
static void
d9_translate_opts(const char *name, const DWORD *code, unsigned dwords,
                  uint8_t alpha_test_emulation, struct d9_result *r)
{
   struct NineDevice9 dev;
   struct nine_shader_info info;
   const bool vs = (code[0] >> 16) == 0xfffe;

   memset(r, 0, sizeof(*r));
   memset(&dev, 0, sizeof(dev));
   memset(&info, 0, sizeof(info));
   dev.screen = &g_screen;
   dev.screen_sw = &g_screen;
   dev.max_vs_const_f = NINE_MAX_CONST_F;

   info.type = vs ? PIPE_SHADER_VERTEX : PIPE_SHADER_FRAGMENT;
   info.byte_code = code;
   info.byte_size = dwords * sizeof(DWORD);
   info.const_i_base =
      NINE_CONST_I_BASE(vs ? NINE_MAX_CONST_F : NINE_MAX_CONST_F_PS3) / 16;
   info.const_b_base =
      NINE_CONST_B_BASE(vs ? NINE_MAX_CONST_F : NINE_MAX_CONST_F_PS3) / 16;
   info.alpha_test_emulation = alpha_test_emulation;
   if (vs) {
      info.point_size_max = 8192.0f;
      d3d9_varying_map_init(&info.varying_map);
   }

   s_tokens = NULL;
   r->hr = nine_translate_shader(&dev, &info, &s_pipe);
   /* 翻译器把可观察的结果写回 nine_shader_info（输入映射、常量表槽与采样
    * 器），释放之前先抄一份断言用。 */
   memcpy(r->input_map, info.input_map, sizeof(r->input_map));
   r->num_inputs = info.num_inputs;
   r->const_float_slots = info.const_float_slots;
   r->const_int_slots = info.const_int_slots;
   r->const_bool_slots = info.const_bool_slots;
   r->const_used_size = info.const_used_size;
   memcpy(r->int_slots_used, info.int_slots_used, sizeof(r->int_slots_used));
   memcpy(r->bool_slots_used, info.bool_slots_used, sizeof(r->bool_slots_used));
   r->rt_mask = info.rt_mask;
   r->sampler_mask = info.sampler_mask;
   memcpy(r->sampler_targets, info.sampler_targets,
          sizeof(r->sampler_targets));
   FREE(info.const_ranges);
   FREE(info.lconstf.data);
   FREE(info.lconstf.ranges);
   if (FAILED(r->hr)) {
      /* 失败时翻译器不建着色器，不该留下 TGSI。 */
      CHECK(s_tokens == NULL, "%s: tokens left after a failed translation",
            name);
      FREE(s_tokens);
      return;
   }
   r->tokens = s_tokens;
   if (!r->tokens)
      return;

   d9_scan(r);
   r->nir = tgsi_to_nir(r->tokens, &g_screen, false);
   if (!r->nir) {
      r->nir_error = tgsi_to_nir_last_error();
      return;
   }
   nir_validate_shader(r->nir, "d3d9 nine shader test: after tgsi_to_nir");
}

/* 不关心 alpha 测试的一律用 NEVER：与改动之前被清零的 nine_shader_info 相同
 *（PIPE_FUNC_NEVER 的取值是 0），尾段发一条 KILL。需要指定取值的用例调
 * d9_translate_opts。 */
static void
d9_translate(const char *name, const DWORD *code, unsigned dwords,
             struct d9_result *r)
{
   d9_translate_opts(name, code, dwords, PIPE_FUNC_NEVER, r);
}

static void
d9_free(struct d9_result *r)
{
   if (r->nir)
      ralloc_free(r->nir);
   FREE(r->tokens);
   r->nir = NULL;
   r->tokens = NULL;
}

/* 像素着色器的颜色输出 0 是常量 (x, y, z, w)（tgsi_to_nir 的优化之后）。 */
static void
d9_check_color0(const char *name, struct d9_result *r, unsigned x, unsigned y,
                unsigned z, unsigned w)
{
   unsigned out[4] = {0, 0, 0, 0};
   bool is_const;

   if (!r->nir)
      return;
   is_const = nir_output_value(r->nir, FRAG_RESULT_DATA0, out);
   CHECK(is_const && out[0] == x && out[1] == y && out[2] == z && out[3] == w,
         "%s: color0 %s (0x%08x 0x%08x 0x%08x 0x%08x), want 0x%08x 0x%08x "
         "0x%08x 0x%08x", name, is_const ? "=" : "not constant",
         out[0], out[1], out[2], out[3], x, y, z, w);
}

/* 输出位置上的 store 的源是常量时，返回这个变量（单分量）的位型。
 * 深度输出（FRAG_RESULT_DEPTH）是标量，nir_output_value 要求 4 分量，因此单
 * 写一个取标量常量的。 */
static bool
nir_output_value_scalar(nir_shader *nir, int location, unsigned *out)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;
            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_store_deref)
               continue;
            nir_variable *var = nir_intrinsic_get_var(intr, 0);
            if (!var || var->data.mode != nir_var_shader_out ||
                var->data.location != location)
               continue;
            if (!nir_src_is_const(intr->src[1]))
               return false;
            *out = (unsigned)nir_src_comp_as_uint(intr->src[1], 0);
            return true;
         }
      }
   }
   return false;
}

/* 像素着色器的深度输出是常量 value 时通过。 */
static void
d9_check_depth(const char *name, struct d9_result *r, unsigned value)
{
   unsigned out = 0;
   bool is_const;

   if (!r->nir)
      return;
   is_const = nir_output_value_scalar(r->nir, FRAG_RESULT_DEPTH, &out);
   CHECK(is_const && out == value, "%s: depth %s (0x%08x), want 0x%08x", name,
         is_const ? "=" : "not constant", out, value);
}

/* ------------------------------------------------------------------ */
/* 子程序：call、label 与 ret                                          */
/* ------------------------------------------------------------------ */

/* 输入：ps_3_0，def c0 = (0.25, 0.5, 0.75, 1.0)；主程序 call l0、
 * mov oC0, r0、ret；子程序 label l0、mov r0, c0、ret。
 * 期望：翻译成功；TGSI 有一对 BGNSUB / ENDSUB，CAL 的目标是 BGNSUB 的指令号，
 * 没有 RET（主程序的 ret 后面是 label，子程序的 ret 后面是 end，都不发）；
 * tgsi_to_nir 成功，颜色输出 0 是 c0（收尾的颜色输出在调用之后执行）。 */
static const DWORD ps_call_one[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_CALL, 1), D9_SRC(D3DSPR_LABEL, 0),
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_TEMP, 0),
   D9_INSN(D3DSIO_RET, 0),
   D9_INSN(D3DSIO_LABEL, 1), D9_SRC(D3DSPR_LABEL, 0),
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEMP, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_INSN(D3DSIO_RET, 0),
   D9_END,
};

/* 输入：ps_3_0，def c0 = (0.25, 0.5, 0.75, 1.0)；主程序 call l7、
 * mov oC0, r0、ret；子程序 l7：call l2、add r0, r0, c0、ret；子程序 l2：
 * mov r0, c0、ret。标号不按顺序、子程序里再调子程序。
 * 期望：两对 BGNSUB / ENDSUB；第一条 CAL 指向第一个 BGNSUB（l7），第二条
 * 指向第二个（l2）；子程序 l7 的 ret 后面是 label，照发一条 RET；颜色输出 0
 * 是 c0 + c0 = (0.5, 1.0, 1.5, 2.0)。 */
static const DWORD ps_call_nested[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_CALL, 1), D9_SRC(D3DSPR_LABEL, 7),
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_TEMP, 0),
   D9_INSN(D3DSIO_RET, 0),
   D9_INSN(D3DSIO_LABEL, 1), D9_SRC(D3DSPR_LABEL, 7),
   D9_INSN(D3DSIO_CALL, 1), D9_SRC(D3DSPR_LABEL, 2),
   D9_INSN(D3DSIO_ADD, 3), D9_DST(D3DSPR_TEMP, 0, 0xf),
      D9_SRC(D3DSPR_TEMP, 0), D9_SRC(D3DSPR_CONST, 0),
   D9_INSN(D3DSIO_RET, 0),
   D9_INSN(D3DSIO_LABEL, 1), D9_SRC(D3DSPR_LABEL, 2),
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEMP, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_INSN(D3DSIO_RET, 0),
   D9_END,
};

/* 输入：ps_3_0，主程序 call l1，没有 label l1。
 * 期望：翻译失败（D3DERR_INVALIDCALL），不建着色器。 */
static const DWORD ps_call_undefined[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_CALL, 1), D9_SRC(D3DSPR_LABEL, 1),
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_INSN(D3DSIO_RET, 0),
   D9_END,
};

/* 输入：ps_3_0，label l0 出现两次。期望：翻译失败。 */
static const DWORD ps_label_twice[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_CALL, 1), D9_SRC(D3DSPR_LABEL, 0),
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_TEMP, 0),
   D9_INSN(D3DSIO_RET, 0),
   D9_INSN(D3DSIO_LABEL, 1), D9_SRC(D3DSPR_LABEL, 0),
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEMP, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_INSN(D3DSIO_RET, 0),
   D9_INSN(D3DSIO_LABEL, 1), D9_SRC(D3DSPR_LABEL, 0),
   D9_INSN(D3DSIO_RET, 0),
   D9_END,
};

static void
run_subroutine_tests(void)
{
   struct d9_result r;

   d9_translate("ps_call_one", ps_call_one, ARRAY_SIZE(ps_call_one), &r);
   CHECK(r.hr == D3D_OK, "ps_call_one: hr 0x%08lx", (unsigned long)r.hr);
   CHECK(r.bgnsub == 1 && r.endsub == 1 && r.cal == 1,
         "ps_call_one: BGNSUB %u ENDSUB %u CAL %u, want 1 1 1", r.bgnsub,
         r.endsub, r.cal);
   CHECK(r.cal >= 1 && r.bgnsub >= 1 && r.cal_label[0] == r.bgnsub_insn[0],
         "ps_call_one: CAL target %u, BGNSUB at %u", r.cal_label[0],
         r.bgnsub_insn[0]);
   CHECK(r.ret == 0, "ps_call_one: %u RET, want 0", r.ret);
   CHECK(r.nir != NULL, "ps_call_one: tgsi_to_nir failed (%s)",
         r.nir_error ? r.nir_error : "?");
   d9_check_color0("ps_call_one", &r, F_0_25, F_0_5, F_0_75, F_1_0);
   fprintf(stdout, "d3d9 call: ps_call_one hr=0x%08lx bgnsub=%u cal->%u nir=%s\n",
           (unsigned long)r.hr, r.bgnsub, r.cal_label[0],
           r.nir ? "ok" : "FAIL");
   d9_free(&r);

   d9_translate("ps_call_nested", ps_call_nested, ARRAY_SIZE(ps_call_nested),
                &r);
   CHECK(r.hr == D3D_OK, "ps_call_nested: hr 0x%08lx", (unsigned long)r.hr);
   CHECK(r.bgnsub == 2 && r.endsub == 2 && r.cal == 2,
         "ps_call_nested: BGNSUB %u ENDSUB %u CAL %u, want 2 2 2", r.bgnsub,
         r.endsub, r.cal);
   CHECK(r.cal == 2 && r.bgnsub == 2 &&
         r.cal_label[0] == r.bgnsub_insn[0] &&
         r.cal_label[1] == r.bgnsub_insn[1],
         "ps_call_nested: CAL targets %u %u, BGNSUB at %u %u",
         r.cal_label[0], r.cal_label[1], r.bgnsub_insn[0], r.bgnsub_insn[1]);
   CHECK(r.ret == 1, "ps_call_nested: %u RET, want 1", r.ret);
   CHECK(r.nir != NULL, "ps_call_nested: tgsi_to_nir failed (%s)",
         r.nir_error ? r.nir_error : "?");
   d9_check_color0("ps_call_nested", &r, F_0_5, F_1_0, F_1_5, F_2_0);
   fprintf(stdout, "d3d9 call: ps_call_nested hr=0x%08lx bgnsub=%u cal->%u,%u "
                   "nir=%s\n", (unsigned long)r.hr, r.bgnsub, r.cal_label[0],
           r.cal_label[1], r.nir ? "ok" : "FAIL");
   d9_free(&r);

   d9_translate("ps_call_undefined", ps_call_undefined,
                ARRAY_SIZE(ps_call_undefined), &r);
   CHECK(r.hr == D3DERR_INVALIDCALL, "ps_call_undefined: hr 0x%08lx",
         (unsigned long)r.hr);
   fprintf(stdout, "d3d9 call: reject ps_call_undefined hr=0x%08lx\n",
           (unsigned long)r.hr);
   d9_free(&r);

   d9_translate("ps_label_twice", ps_label_twice, ARRAY_SIZE(ps_label_twice),
                &r);
   CHECK(r.hr == D3DERR_INVALIDCALL, "ps_label_twice: hr 0x%08lx",
         (unsigned long)r.hr);
   fprintf(stdout, "d3d9 call: reject ps_label_twice hr=0x%08lx\n",
           (unsigned long)r.hr);
   d9_free(&r);
}

/* ------------------------------------------------------------------ */
/* 条件块里的 ret 与子程序里的 aL                                      */
/* ------------------------------------------------------------------ */

/* ps_3_0：def c0 = (0.25, 0.5, 0.75, 1.0)；defb b0 = cond；mov oC0, c0；
 * depth_swizzle >= 0 时再加一条 mov oDepth, c0.<depth_swizzle>；
 * if b0；ret；endif；add oC0, c0, c0；end。
 * 条件块里的 ret 之前已经写了 c0，条件成立时它直接返回；末尾的收尾（雾、
 * alpha 测试与 oC0 的写出）必须在返回之前执行，颜色输出才写得到。 */
static unsigned
ps_ret_in_if(DWORD *code, DWORD cond, int depth_swizzle)
{
   unsigned k = 0;

   code[k++] = D9_PS(3, 0);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_DEFB, 2);
   code[k++] = D9_DST(D3DSPR_CONSTBOOL, 0, 0xf);
   code[k++] = cond;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_COLOROUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   if (depth_swizzle >= 0) {
      code[k++] = D9_INSN(D3DSIO_MOV, 2);
      code[k++] = D9_DST(D3DSPR_DEPTHOUT, 0, 0xf);
      code[k++] = D9_REG(D3DSPR_CONST, 0) | ((DWORD)depth_swizzle << 16);
   }
   code[k++] = D9_INSN(D3DSIO_IF, 1);
   code[k++] = D9_SRC(D3DSPR_CONSTBOOL, 0);
   code[k++] = D9_INSN(D3DSIO_RET, 0);
   code[k++] = D9_INSN(D3DSIO_ENDIF, 0);
   code[k++] = D9_INSN(D3DSIO_ADD, 3);
   code[k++] = D9_DST(D3DSPR_COLOROUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_END;
   return k;
}

static void
run_ret_and_al_tests(void)
{
   static DWORD code[64];
   struct d9_result r;
   unsigned n;

   /* 输入：ps_ret_in_if(TRUE)。期望：翻译成功；1 对 BGNSUB/ENDSUB（收尾
    * 子程序）、2 条 CAL（条件块里一条、主程序末尾一条）、1 条 RET；
    * tgsi_to_nir 成功；颜色输出 0 是 c0。改前：条件块里的 ret 发 RET，
    * tgsi_to_nir 在这条 RET 处存输出后返回，收尾不执行，颜色输出 0 不是常量。 */
   n = ps_ret_in_if(code, 1, -1);
   d9_translate("ps_ret_in_if_true", code, n, &r);
   CHECK(r.hr == D3D_OK, "ps_ret_in_if_true: hr 0x%08lx", (unsigned long)r.hr);
   CHECK(r.bgnsub == 1 && r.endsub == 1 && r.cal == 2,
         "ps_ret_in_if_true: BGNSUB %u ENDSUB %u CAL %u, want 1 1 2",
         r.bgnsub, r.endsub, r.cal);
   CHECK(r.ret == 1, "ps_ret_in_if_true: %u RET, want 1", r.ret);
   CHECK(r.cal == 2 && r.bgnsub == 1 &&
         r.cal_label[0] == r.bgnsub_insn[0] &&
         r.cal_label[1] == r.bgnsub_insn[0],
         "ps_ret_in_if_true: CAL targets %u %u, BGNSUB at %u %u",
         r.cal_label[0], r.cal_label[1], r.bgnsub_insn[0], r.bgnsub_insn[1]);
   CHECK(r.nir != NULL, "ps_ret_in_if_true: tgsi_to_nir failed (%s)",
         r.nir_error ? r.nir_error : "?");
   d9_check_color0("ps_ret_in_if_true", &r, F_0_25, F_0_5, F_0_75, F_1_0);
   fprintf(stdout, "d3d9 ret: ps_ret_in_if_true hr=0x%08lx bgnsub=%u cal=%u "
                   "ret=%u nir=%s\n", (unsigned long)r.hr, r.bgnsub, r.cal,
           r.ret, r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps_ret_in_if(FALSE)。期望：同样的 TGSI 形状；条件不成立，
   * add oC0, c0, c0 执行，颜色输出 0 是 c0 + c0 = (0.5, 1.0, 1.5, 2.0)。 */
   n = ps_ret_in_if(code, 0, -1);
   d9_translate("ps_ret_in_if_false", code, n, &r);
   CHECK(r.hr == D3D_OK, "ps_ret_in_if_false: hr 0x%08lx", (unsigned long)r.hr);
   CHECK(r.bgnsub == 1 && r.endsub == 1 && r.cal == 2 && r.ret == 1,
         "ps_ret_in_if_false: BGNSUB %u ENDSUB %u CAL %u RET %u, want 1 1 2 1",
         r.bgnsub, r.endsub, r.cal, r.ret);
   CHECK(r.nir != NULL, "ps_ret_in_if_false: tgsi_to_nir failed (%s)",
         r.nir_error ? r.nir_error : "?");
   d9_check_color0("ps_ret_in_if_false", &r, F_0_5, F_1_0, F_1_5, F_2_0);
   fprintf(stdout, "d3d9 ret: ps_ret_in_if_false hr=0x%08lx bgnsub=%u cal=%u "
                   "ret=%u nir=%s\n", (unsigned long)r.hr, r.bgnsub, r.cal,
           r.ret, r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：同 ps_ret_in_if(TRUE)，alpha 测试取 NEVER：尾段在这个取值下发一条
    * ureg_KILL。期望：翻译成功；KILL 恰有 1 条且落在收尾子程序里（BGNSUB 与
    * ENDSUB 之间）；tgsi_to_nir 成功。 */
   n = ps_ret_in_if(code, 1, -1);
   d9_translate_opts("ps_ret_in_if_alpha", code, n, PIPE_FUNC_NEVER, &r);
   CHECK(r.hr == D3D_OK, "ps_ret_in_if_alpha: hr 0x%08lx", (unsigned long)r.hr);
   CHECK(r.bgnsub == 1 && r.endsub == 1,
         "ps_ret_in_if_alpha: BGNSUB %u ENDSUB %u, want 1 1", r.bgnsub,
         r.endsub);
   CHECK(r.kill == 1 && r.kill_in_sub == 1,
         "ps_ret_in_if_alpha: KILL %u (in subroutine %u), want 1 1", r.kill,
         r.kill_in_sub);
   CHECK(r.nir != NULL, "ps_ret_in_if_alpha: tgsi_to_nir failed (%s)",
         r.nir_error ? r.nir_error : "?");
   fprintf(stdout, "d3d9 ret: ps_ret_in_if_alpha hr=0x%08lx kill=%u "
                   "kill_in_sub=%u nir=%s\n", (unsigned long)r.hr, r.kill,
           r.kill_in_sub, r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：vs_3_0；dcl_position v0、o0；defi i0 = (3, 0, 1, 0)；mov r0, v0；
   * loop aL, i0；call l0；endloop；mov o0, r0；ret；label l0；
   * add r0, r0, c[aL + 0]；ret；end。子程序在循环里被调用，读的是调用方的
   * 循环计数。期望：翻译成功（改前子程序里读 aL 拿到未定义的寄存器）；
   * tgsi_to_nir 成功；子程序里装地址寄存器的指令的源是一个临时寄存器，
   * 且主程序的循环体里有一条以同一临时寄存器为目的、写 .y 的 MOV。 */
   n = 0;
   code[n++] = D9_VS(3, 0);
   code[n++] = D9_INSN(D3DSIO_DCL, 2);
   code[n++] = 0x80000000u;                        /* POSITION0 */
   code[n++] = D9_DST(D3DSPR_INPUT, 0, 0xf);
   code[n++] = D9_INSN(D3DSIO_DCL, 2);
   code[n++] = 0x80000000u;                        /* POSITION0 */
   code[n++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[n++] = D9_INSN(D3DSIO_DEFI, 5);
   code[n++] = D9_DST(D3DSPR_CONSTINT, 0, 0xf);
   code[n++] = 3; code[n++] = 0; code[n++] = 1; code[n++] = 0;
   code[n++] = D9_INSN(D3DSIO_MOV, 2);
   code[n++] = D9_DST(D3DSPR_TEMP, 0, 0xf);
   code[n++] = D9_SRC(D3DSPR_INPUT, 0);
   code[n++] = D9_INSN(D3DSIO_LOOP, 2);
   code[n++] = D9_SRC(D3DSPR_LOOP, 0);
   code[n++] = D9_SRC(D3DSPR_CONSTINT, 0);
   code[n++] = D9_INSN(D3DSIO_CALL, 1);
   code[n++] = D9_SRC(D3DSPR_LABEL, 0);
   code[n++] = D9_INSN(D3DSIO_ENDLOOP, 0);
   code[n++] = D9_INSN(D3DSIO_MOV, 2);
   code[n++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[n++] = D9_SRC(D3DSPR_TEMP, 0);
   code[n++] = D9_INSN(D3DSIO_RET, 0);
   code[n++] = D9_INSN(D3DSIO_LABEL, 1);
   code[n++] = D9_SRC(D3DSPR_LABEL, 0);
   /* add r0, r0, c[aL + 0]：第二个源的相对寻址位（13）置位，参数后跟一个
    * 地址令牌（aL） */
   code[n++] = D9_INSN(D3DSIO_ADD, 4);
   code[n++] = D9_DST(D3DSPR_TEMP, 0, 0xf);
   code[n++] = D9_SRC(D3DSPR_TEMP, 0);
   code[n++] = D9_REG(D3DSPR_CONST, 0) | (0xe4u << 16) | (1u << 13);
   code[n++] = D9_SRC(D3DSPR_LOOP, 0);
   code[n++] = D9_INSN(D3DSIO_RET, 0);
   code[n++] = D9_END;

   d9_translate("vs_al_in_sub", code, n, &r);
   CHECK(r.hr == D3D_OK, "vs_al_in_sub: hr 0x%08lx", (unsigned long)r.hr);
   CHECK(r.nir != NULL, "vs_al_in_sub: tgsi_to_nir failed (%s)",
         r.nir_error ? r.nir_error : "?");
   CHECK(r.al_src_file == TGSI_FILE_TEMPORARY,
         "vs_al_in_sub: address register loaded from file %u, want a "
         "temporary (%u)", r.al_src_file, TGSI_FILE_TEMPORARY);
   CHECK(r.al_src_from_loop_counter,
         "vs_al_in_sub: no main-program MOV writing .y to temp %u",
         r.al_src_index);
   /* 常量表：子程序里的相对读把浮点常量槽顶到设备的 256 个（使用大小按 4×4
    * 字节一槽算 4096 字节）；整数与布尔常量一个都没用，两个槽记录全为假；
    * 顶点着色器没有颜色输出，渲染目标掩码 0。 */
   CHECK(r.const_float_slots == 256 && r.const_used_size == 4096 &&
         r.const_int_slots == 0 && r.const_bool_slots == 0 &&
         !r.int_slots_used[0] && !r.bool_slots_used[0] && r.rt_mask == 0,
         "vs_al_in_sub: const float slots %u used size %u int %u bool %u "
         "int_slot0 %d bool_slot0 %d rt_mask 0x%x, want 256 4096 0 0 0 0 0x0",
         r.const_float_slots, r.const_used_size, r.const_int_slots,
         r.const_bool_slots, (int)r.int_slots_used[0],
         (int)r.bool_slots_used[0], r.rt_mask);
   fprintf(stdout, "d3d9 al: vs_al_in_sub hr=0x%08lx al_src=TEMP[%u] "
                   "written_in_loop=%u nir=%s\n", (unsigned long)r.hr,
           r.al_src_index, r.al_src_from_loop_counter, r.nir ? "ok" : "FAIL");
   d9_free(&r);
}

/* ------------------------------------------------------------------ */
/* 顶点着色器越界的相对读回 0，oDepth 的写掩码 */
/* ------------------------------------------------------------------ */

/* vs_3_0：dcl_position v0；dcl_position o0；def c1 = (c1x, 0, 0, 0)；
 * mova a0.x, c1.x；mov o0, c[a0.x + n]；end。地址分量取整后写进 a0（这里
 * c1.x 是整数，取整前后相同），相对读的下标是 取整(c1.x) + n。 */
static unsigned
vs_rel_const(DWORD *code, DWORD c1x, unsigned n)
{
   unsigned k = 0;

   code[k++] = D9_VS(3, 0);
   code[k++] = D9_INSN(D3DSIO_DCL, 2);
   code[k++] = 0x80000000u;                        /* POSITION0 输入 */
   code[k++] = D9_DST(D3DSPR_INPUT, 0, 0xf);
   code[k++] = D9_INSN(D3DSIO_DCL, 2);
   code[k++] = 0x80000000u;                        /* POSITION0 输出 */
   code[k++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 1, 0xf);
   code[k++] = c1x; code[k++] = 0; code[k++] = 0; code[k++] = 0;
   code[k++] = D9_INSN(D3DSIO_MOVA, 2);
   code[k++] = D9_DST(D3DSPR_ADDR, 0, 0x1);        /* a0.x */
   code[k++] = D9_REG(D3DSPR_CONST, 1) | (0x00u << 16); /* c1.x */
   /* mov o0, c[a0.x + n]：相对寻址位（13）置位，参数后跟一个地址令牌 */
   code[k++] = D9_INSN(D3DSIO_MOV, 3);
   code[k++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[k++] = D9_REG(D3DSPR_CONST, n) | (0xe4u << 16) | (1u << 13);
   code[k++] = D9_REG(D3DSPR_ADDR, 0) | (0x00u << 16); /* a0.x */
   code[k++] = D9_END;
   return k;
}

/* vs_3_0：dcl_position o0；def c0 = (0.25, 0.5, 0.75, 1.0)；mov o0, c0；end。
 * 位置直接写本地常量，不经相对寻址与地址寄存器。 */
static unsigned
vs_plain_pos(DWORD *code)
{
   unsigned k = 0;

   code[k++] = D9_VS(3, 0);
   code[k++] = D9_INSN(D3DSIO_DCL, 2);
   code[k++] = 0x80000000u;                        /* POSITION0 输出 */
   code[k++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_END;
   return k;
}

/* ps_3_0：def c0 = (0.25, 0.5, 0.75, 1.0)；mov oC0, c0；
 * mov oDepth<mask>, c0.<swizzle>；end。 */
static unsigned
ps_odepth(DWORD *code, DWORD mask, DWORD swizzle)
{
   unsigned k = 0;

   code[k++] = D9_PS(3, 0);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_COLOROUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_DEPTHOUT, 0, mask);
   code[k++] = D9_REG(D3DSPR_CONST, 0) | (swizzle << 16);
   code[k++] = D9_END;
   return k;
}

static void
run_const_rel_and_odepth_tests(void)
{
   static DWORD code[64];
   struct d9_result r;
   unsigned out[4];
   unsigned n;
   bool is_const;

   /* 输入：vs_plain_pos：位置直接写本地常量。期望：翻译成功；位置输出读得
    * 成常量（写的是 def 的立即数，不经地址寄存器）。这一例说明下面三例读不
    * 到常量不是位置的写出方式造成的。 */
   n = vs_plain_pos(code);
   d9_translate("vs_plain_pos", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "vs_plain_pos: hr 0x%08lx nir %s",
         (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   is_const = r.nir && nir_output_value(r.nir, VARYING_SLOT_POS, out);
   CHECK(is_const && out[0] == F_0_25 && out[1] == F_0_5 &&
         out[2] == F_0_75 && out[3] == F_1_0,
         "vs_plain_pos: position %s (0x%08x 0x%08x 0x%08x 0x%08x), want "
         "0x%08x 0x%08x 0x%08x 0x%08x", is_const ? "const" : "not constant",
         out[0], out[1], out[2], out[3], F_0_25, F_0_5, F_0_75, F_1_0);
   fprintf(stdout, "d3d9 const rel: vs_plain_pos position %s (0x%08x 0x%08x "
                   "0x%08x 0x%08x)\n", is_const ? "const" : "not constant",
           out[0], out[1], out[2], out[3]);
   d9_free(&r);

   /* 输入：vs_rel_const(c1.x = 3.0, n = 253)：下标 256，越过第 255 个浮点
    * 常量。期望：翻译成功；tgsi_to_nir 成功；TGSI 里是三步——下标先夹取、夹
    * 取的结果装进地址寄存器、读出值与 0 的立即数之间有一条选择指令。
    * 位置输出的常量值在这一族用例里读不到：下标是先把地址分量的取整结果读回
    * 临时寄存器再算的，而地址寄存器读回不是常量，整条下标链（加常量号、夹取、
    * 选择）都不折（同一段字节码不读地址寄存器的 vs_plain_pos 能读到常量）。
    * 因此这一族核 TGSI 的结构，值由下面像素着色器的深度用例核对。
    * 改前：下标不夹取、没有选择指令，常量读直接用地址寄存器。 */
   n = vs_rel_const(code, F_3_0, 253);
   d9_translate("vs_rel_oob_high", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "vs_rel_oob_high: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(r.addr_from_clamp,
         "vs_rel_oob_high: the index loaded into the address register is not "
         "clamped");
   CHECK(r.select_insn == 1 && r.select_const_zero == 1,
         "vs_rel_oob_high: %u select instructions (%u picking the zero), "
         "want 1 1", r.select_insn, r.select_const_zero);
   fprintf(stdout, "d3d9 const rel: vs_rel_oob_high hr=0x%08lx clamped=%u "
                   "select=%u zero=%u nir=%s\n", (unsigned long)r.hr,
           r.addr_from_clamp, r.select_insn, r.select_const_zero,
           r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：vs_rel_const(c1.x = 3.0, n = 252)：下标 255，是最后一个浮点常量。
    * 期望：翻译成功（回归保护：界内的读不变）；位置输出不是常量（读常量缓
    * 冲）；夹取与选择的结构同上一例。 */
   n = vs_rel_const(code, F_3_0, 252);
   d9_translate("vs_rel_in_range", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "vs_rel_in_range: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(!r.nir || !nir_output_value(r.nir, VARYING_SLOT_POS, out),
         "vs_rel_in_range: position folded to a constant, want a constant "
         "buffer read");
   CHECK(r.addr_from_clamp && r.select_insn == 1 && r.select_const_zero == 1,
         "vs_rel_in_range: clamped %u select %u zero %u, want 1 1 1",
         r.addr_from_clamp, r.select_insn, r.select_const_zero);
   fprintf(stdout, "d3d9 const rel: vs_rel_in_range hr=0x%08lx select=%u "
                   "nir=%s\n", (unsigned long)r.hr, r.select_insn,
           r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：vs_rel_const(c1.x = -1.0, n = 0)：下标 -1，越到浮点常量区之前。
    * 期望：翻译成功；负数按无符号比较落在界外（夹取到 0，结果为 0）。 */
   n = vs_rel_const(code, F_M1_0, 0);
   d9_translate("vs_rel_negative", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "vs_rel_negative: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(r.addr_from_clamp && r.select_insn == 1 && r.select_const_zero == 1,
         "vs_rel_negative: clamped %u select %u zero %u, want 1 1 1",
         r.addr_from_clamp, r.select_insn, r.select_const_zero);
   fprintf(stdout, "d3d9 const rel: vs_rel_negative hr=0x%08lx nir=%s\n",
           (unsigned long)r.hr, r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps_odepth(写掩码 0x1, c0.xyzw)：mov oDepth.x, c0，目的写掩码只有
    * .x。期望：深度输出是 c0.x = 0.25。改前：写的是 POSITION 的 .x，深度
    * （POSITION.z）没有写。 */
   n = ps_odepth(code, 0x1, 0xe4);
   d9_translate("ps_odepth_mask_x", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "ps_odepth_mask_x: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_depth("ps_odepth_mask_x", &r, F_0_25);
   CHECK(r.depth_mov == 1, "ps_odepth_mask_x: %u writes of depth, want 1",
         r.depth_mov);
   /* 输出声明恰两条：颜色 COLOR 0 在 o0、写满 0xf；深度是 POSITION 0 在 o1、
    * 只写 .z（收尾把 oDepth 临时寄存器的 .x 值写进深度），写掩码 0x4。
    * 声明只按 (语义, 下标) 查"在不在"时这里不会红，必须核掩码。 */
   {
      unsigned index = ~0u, mask = ~0u;

      CHECK(r.num_out_decl == 2,
            "ps_odepth_mask_x: %u output declarations, want 2 (COLOR 0 + "
            "POSITION 0)", r.num_out_decl);
      CHECK(d9_decl_lookup(r.out_decl, r.num_out_decl, TGSI_SEMANTIC_COLOR, 0,
                           &index, &mask) && index == 0 && mask == 0xf,
            "ps_odepth_mask_x: COLOR 0 on o%u mask 0x%x, want o0 mask 0xf",
            index, mask);
      index = ~0u;
      mask = ~0u;
      CHECK(d9_decl_lookup(r.out_decl, r.num_out_decl, TGSI_SEMANTIC_POSITION,
                           0, &index, &mask) && index == 1 &&
            mask == TGSI_WRITEMASK_Z,
            "ps_odepth_mask_x: POSITION 0 on o%u mask 0x%x, want o1 mask 0x%x "
            "(write .z only)", index, mask, TGSI_WRITEMASK_Z);
   }
   fprintf(stdout, "d3d9 oDepth: ps_odepth_mask_x hr=0x%08lx depth_mov=%u "
                   "nir=%s\n", (unsigned long)r.hr, r.depth_mov,
           r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps_odepth(写掩码 0xf, c0.xyzw)：mov oDepth, c0。期望：深度取
    * c0.x = 0.25。改前：取 .z = 0.75。 */
   n = ps_odepth(code, 0xf, 0xe4);
   d9_translate("ps_odepth_full_identity", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "ps_odepth_full_identity: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_depth("ps_odepth_full_identity", &r, F_0_25);
   fprintf(stdout, "d3d9 oDepth: ps_odepth_full_identity hr=0x%08lx nir=%s\n",
           (unsigned long)r.hr, r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps_odepth(写掩码 0xf, c0.yyyy)：四个分量都是 c0.y。期望：深度是
    * c0.y = 0.5（改前同值，回归保护）。 */
   n = ps_odepth(code, 0xf, 0x55);
   d9_translate("ps_odepth_replicate", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "ps_odepth_replicate: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_depth("ps_odepth_replicate", &r, F_0_5);
   fprintf(stdout, "d3d9 oDepth: ps_odepth_replicate hr=0x%08lx nir=%s\n",
           (unsigned long)r.hr, r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps_ret_in_if(TRUE, c0.yyyy)：条件块里的 ret 之前写了深度。期望：
    * 深度是 0.5；写深度的 MOV 只有 1 条且在收尾子程序里（条件成立时经过
    * 子程序返回）。 */
   n = ps_ret_in_if(code, 1, 0x55);
   d9_translate("ps_odepth_ret_in_if", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "ps_odepth_ret_in_if: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_depth("ps_odepth_ret_in_if", &r, F_0_5);
   CHECK(r.depth_mov == 1 && r.depth_mov_in_sub == 1,
         "ps_odepth_ret_in_if: depth MOV %u (in subroutine %u), want 1 1",
         r.depth_mov, r.depth_mov_in_sub);
   fprintf(stdout, "d3d9 oDepth: ps_odepth_ret_in_if hr=0x%08lx depth_mov=%u "
                   "in_sub=%u nir=%s\n", (unsigned long)r.hr, r.depth_mov,
           r.depth_mov_in_sub, r.nir ? "ok" : "FAIL");
   d9_free(&r);
}

/* ------------------------------------------------------------------ */
/* 令牌流的上界：翻译器按 byte_size 读，不越过运行时交来的缓冲 */
/* ------------------------------------------------------------------ */

/* 一段完整的 ps_3_0：def c0、mov oC0, c0、end。 */
static const DWORD ps_plain[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_END,
};

/* 版本令牌之后一个注释块，长度字段 0x7fff（越过缓冲），后面才是正文。 */
static const DWORD ps_comment_past_end[] = {
   D9_PS(3, 0),
   (0x7fffu << 16) | D3DSIO_COMMENT,
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_END,
};

/* mov 的指令长度字段写成 15（后随 15 个 DWORD），缓冲里只剩 3 个。 */
static const DWORD ps_length_past_end[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_MOV, 15), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_END,
};

static void
run_bounds_tests(void)
{
   struct d9_result r;

   /* 输入：完整的 ps_plain，byte_size 等于整段。期望：翻译成功，颜色输出 0
    * 是 c0。 */
   d9_translate("ps_plain", ps_plain, ARRAY_SIZE(ps_plain), &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "ps_plain: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_color0("ps_plain", &r, F_0_25, F_0_5, F_0_75, F_1_0);
   d9_free(&r);

   /* 输入：同一段，byte_size 少报最后一个 DWORD（end 令牌在缓冲之外，内存里
    * 紧随其后）。期望：回 D3DERR_INVALIDCALL；不按 byte_size 读的翻译器会读到
    * 缓冲外的 end 而翻译成功。 */
   d9_translate("ps_no_end", ps_plain, ARRAY_SIZE(ps_plain) - 1, &r);
   CHECK(r.hr == D3DERR_INVALIDCALL, "ps_no_end: hr 0x%08lx",
         (unsigned long)r.hr);
   fprintf(stdout, "d3d9 bounds: reject ps_no_end hr=0x%08lx\n",
           (unsigned long)r.hr);
   d9_free(&r);

   /* 输入：def 的 4 个浮点数只有 2 个在缓冲之内（byte_size = 5 个 DWORD）。
    * 期望：回 D3DERR_INVALIDCALL。 */
   d9_translate("ps_def_cut", ps_plain, 5, &r);
   CHECK(r.hr == D3DERR_INVALIDCALL, "ps_def_cut: hr 0x%08lx",
         (unsigned long)r.hr);
   fprintf(stdout, "d3d9 bounds: reject ps_def_cut hr=0x%08lx\n",
           (unsigned long)r.hr);
   d9_free(&r);

   /* 输入：ps_comment_past_end。期望：回 D3DERR_INVALIDCALL，不跳到缓冲外。 */
   d9_translate("ps_comment_past_end", ps_comment_past_end,
                ARRAY_SIZE(ps_comment_past_end), &r);
   CHECK(r.hr == D3DERR_INVALIDCALL, "ps_comment_past_end: hr 0x%08lx",
         (unsigned long)r.hr);
   fprintf(stdout, "d3d9 bounds: reject ps_comment_past_end hr=0x%08lx\n",
           (unsigned long)r.hr);
   d9_free(&r);

   /* 输入：ps_length_past_end。期望：回 D3DERR_INVALIDCALL。 */
   d9_translate("ps_length_past_end", ps_length_past_end,
                ARRAY_SIZE(ps_length_past_end), &r);
   CHECK(r.hr == D3DERR_INVALIDCALL, "ps_length_past_end: hr 0x%08lx",
         (unsigned long)r.hr);
   fprintf(stdout, "d3d9 bounds: reject ps_length_past_end hr=0x%08lx\n",
           (unsigned long)r.hr);
   d9_free(&r);
}

/* ------------------------------------------------------------------ */
/* 寄存器号与嵌套深度：坏字节码不越过翻译器的数组 */
/* ------------------------------------------------------------------ */

/* ps_3_0：dcl_2d s<n>，再 def c0、mov oC0, c0。 */
static unsigned
ps_dcl_sampler(DWORD *code, unsigned n)
{
   unsigned k = 0;

   code[k++] = D9_PS(3, 0);
   code[k++] = D9_INSN(D3DSIO_DCL, 2);
   code[k++] = 0x80000000u | D3DSTT_2D;
   code[k++] = D9_DST(D3DSPR_SAMPLER, n, 0xf);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_COLOROUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_END;
   return k;
}

/* ps_3_0：opens 层 if b0，closes 个 endif，再 def c0、mov oC0, c0。 */
static unsigned
ps_nested_if(DWORD *code, unsigned opens, unsigned closes)
{
   unsigned k = 0, i;

   code[k++] = D9_PS(3, 0);
   for (i = 0; i < opens; ++i) {
      code[k++] = D9_INSN(D3DSIO_IF, 1);
      code[k++] = D9_SRC(D3DSPR_CONSTBOOL, 0);
   }
   for (i = 0; i < closes; ++i)
      code[k++] = D9_INSN(D3DSIO_ENDIF, 0);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_COLOROUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_END;
   return k;
}

/* ps_3_0：mov oC0, <file><idx>。 */
static unsigned
ps_mov_from(DWORD *code, unsigned file, unsigned idx)
{
   unsigned k = 0;

   code[k++] = D9_PS(3, 0);
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_COLOROUT, 0, 0xf);
   code[k++] = D9_SRC(file, idx);
   code[k++] = D9_END;
   return k;
}

static void
expect_hr(const char *name, const DWORD *code, unsigned dwords, HRESULT want)
{
   struct d9_result r;

   d9_translate(name, code, dwords, &r);
   CHECK(r.hr == want, "%s: hr 0x%08lx, want 0x%08lx", name,
         (unsigned long)r.hr, (unsigned long)want);
   if (SUCCEEDED(want))
      CHECK(r.nir != NULL, "%s: tgsi_to_nir failed (%s)", name,
            r.nir_error ? r.nir_error : "?");
   fprintf(stdout, "d3d9 regs: %s hr=0x%08lx\n", name, (unsigned long)r.hr);
   d9_free(&r);
}

static void
run_register_tests(void)
{
   static DWORD code[512];
   struct d9_result r;
   unsigned n;

   /* 输入：dcl_2d s15（像素着色器的最后一个采样器）。期望：翻译成功。 */
   n = ps_dcl_sampler(code, 15);
   expect_hr("ps_dcl_s15", code, n, D3D_OK);
   /* 输入：dcl_2d s40。期望：回 D3DERR_INVALIDCALL；原先写 sampler_targets[40]
    *（容量 21）并算 1 << 40。 */
   n = ps_dcl_sampler(code, 40);
   expect_hr("ps_dcl_s40", code, n, D3DERR_INVALIDCALL);

   /* 输入：24 层 if b0 与 24 个 endif（在 64 层的标号数组容量之内）。期望：
    * 翻译成功。 */
   n = ps_nested_if(code, 24, 24);
   expect_hr("ps_if_24", code, n, D3D_OK);
   /* 输入：65 层 if b0。期望：回 D3DERR_INVALIDCALL；原先第 65 层写
    * cond_labels[64]（容量 64）。 */
   n = ps_nested_if(code, 65, 65);
   expect_hr("ps_if_65", code, n, D3DERR_INVALIDCALL);
   /* 输入：没有 if 的 endif。期望：回 D3DERR_INVALIDCALL。 */
   n = ps_nested_if(code, 0, 1);
   expect_hr("ps_endif_alone", code, n, D3DERR_INVALIDCALL);

   /* 输入：mov oC0, i100 与 mov oC0, b100（整数与布尔常量各 16 个）。期望：回
    * D3DERR_INVALIDCALL；原先写调用方 nine_shader_info 里 16 项的
    * int_slots_used[100] 与 bool_slots_used[100]。 */
   n = ps_mov_from(code, D3DSPR_CONSTINT, 100);
   expect_hr("ps_mov_i100", code, n, D3DERR_INVALIDCALL);
   n = ps_mov_from(code, D3DSPR_CONSTBOOL, 100);
   expect_hr("ps_mov_b100", code, n, D3DERR_INVALIDCALL);
   /* 输入：mov oC0, c2047（ps_3_0 有 224 个浮点常量）。期望：回
    * D3DERR_INVALIDCALL；原先写 slots_used[2047]（容量 287）。 */
   n = ps_mov_from(code, D3DSPR_CONST, 2047);
   expect_hr("ps_mov_c2047", code, n, D3DERR_INVALIDCALL);
   /* 输入：mov oC0, c223（ps_3_0 的最后一个浮点常量）。期望：翻译成功。 */
   n = ps_mov_from(code, D3DSPR_CONST, 223);
   expect_hr("ps_mov_c223", code, n, D3D_OK);
   /* 输入：mov oC0, i0（外部整数常量，不经 defi）。期望：翻译成功；常量表只
    * 占整数基址那一个槽（const_used_size 16 字节），const_int_slots 1、
    * int_slots_used[0] 真、[1] 假；浮点与布尔槽都没用；颜色输出 0 写过，
    * 渲染目标掩码 0x1。 */
   n = ps_mov_from(code, D3DSPR_CONSTINT, 0);
   d9_translate("ps_mov_i0", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "ps_mov_i0: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(r.const_int_slots == 1 && r.int_slots_used[0] &&
         !r.int_slots_used[1] && r.const_float_slots == 0 &&
         r.const_bool_slots == 0 && !r.bool_slots_used[0] &&
         r.const_used_size == 16 && r.rt_mask == 0x1,
         "ps_mov_i0: float %u int %u bool %u used_size %u int_slot0 %d "
         "int_slot1 %d bool_slot0 %d rt_mask 0x%x, want 0 1 0 16 1 0 0 0x1",
         r.const_float_slots, r.const_int_slots, r.const_bool_slots,
         r.const_used_size, (int)r.int_slots_used[0],
         (int)r.int_slots_used[1], (int)r.bool_slots_used[0], r.rt_mask);
   fprintf(stdout, "d3d9 regs: ps_mov_i0 hr=0x%08lx int_slots=%u used=%u\n",
           (unsigned long)r.hr, r.const_int_slots, r.const_used_size);
   d9_free(&r);

   /* 输入：mov oC0, b0（外部布尔常量）。期望：翻译成功；const_bool_slots 1、
    * bool_slots_used[0] 真、[1] 假；浮点与整数槽都没用；同样一个常量槽
    * （16 字节）与渲染目标掩码 0x1。 */
   n = ps_mov_from(code, D3DSPR_CONSTBOOL, 0);
   d9_translate("ps_mov_b0", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "ps_mov_b0: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(r.const_bool_slots == 1 && r.bool_slots_used[0] &&
         !r.bool_slots_used[1] && r.const_float_slots == 0 &&
         r.const_int_slots == 0 && !r.int_slots_used[0] &&
         r.const_used_size == 16 && r.rt_mask == 0x1,
         "ps_mov_b0: float %u int %u bool %u used_size %u bool_slot0 %d "
         "bool_slot1 %d int_slot0 %d rt_mask 0x%x, want 0 0 1 16 1 0 0 0x1",
         r.const_float_slots, r.const_int_slots, r.const_bool_slots,
         r.const_used_size, (int)r.bool_slots_used[0],
         (int)r.bool_slots_used[1], (int)r.int_slots_used[0], r.rt_mask);
   fprintf(stdout, "d3d9 regs: ps_mov_b0 hr=0x%08lx bool_slots=%u used=%u\n",
           (unsigned long)r.hr, r.const_bool_slots, r.const_used_size);
   d9_free(&r);
}

/* ------------------------------------------------------------------ */
/* 谓词的取反修饰（!p0）                                                */
/* ------------------------------------------------------------------ */

/* ps_3_0：def c0 = (x, 0, 0, 0)，c1 = A，c2 = B；mov r0, c1；
 * setp_gt p0, c0, c0.yyyy（p0.x = x > 0）；(!p0.x) mov r0, c2；mov oC0, r0。 */
static unsigned
ps_not_predicate(DWORD *code, DWORD x)
{
   unsigned k = 0;

   code[k++] = D9_PS(3, 0);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = x; code[k++] = 0; code[k++] = 0; code[k++] = 0;
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 1, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 2, 0xf);
   code[k++] = F_0_5; code[k++] = F_1_0; code[k++] = F_1_5; code[k++] = F_2_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_TEMP, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 1);
   code[k++] = D9_INSN(D3DSIO_SETP, 3) | ((DWORD)D3DSPC_GT << 16);
   code[k++] = D9_DST(D3DSPR_PREDICATE, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = (D9_REG(D3DSPR_CONST, 0) | (0x55u << 16)); /* c0.yyyy */
   /* 谓词令牌：p0.xxxx（分量选择 0x00），源修饰 NOT（13）。 */
   code[k++] = D9_INSN(D3DSIO_MOV, 3) | 0x10000000u;
   code[k++] = D9_DST(D3DSPR_TEMP, 0, 0xf);
   code[k++] = D9_REG(D3DSPR_PREDICATE, 0) | (13u << 24);
   code[k++] = D9_SRC(D3DSPR_CONST, 2);
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_COLOROUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_TEMP, 0);
   code[k++] = D9_END;
   return k;
}

static void
run_predicate_tests(void)
{
   static DWORD code[64];
   struct d9_result r;
   unsigned n;

   /* 输入：x = 1.0，p0.x 为真，!p0 为假，(!p0) mov 不写。期望：颜色输出 0
    * 是 c1 = (0.25, 0.5, 0.75, 1.0)。原先取反算了两次，写成 c2。 */
   n = ps_not_predicate(code, F_1_0);
   d9_translate("ps_not_p0_true", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "ps_not_p0_true: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_color0("ps_not_p0_true", &r, F_0_25, F_0_5, F_0_75, F_1_0);
   d9_free(&r);

   /* 输入：x = 0，p0.x 为假，!p0 为真，(!p0) mov 写 c2。期望：颜色输出 0 是
    * c2 = (0.5, 1.0, 1.5, 2.0)。 */
   n = ps_not_predicate(code, 0);
   d9_translate("ps_not_p0_false", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "ps_not_p0_false: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_color0("ps_not_p0_false", &r, F_0_5, F_1_0, F_1_5, F_2_0);
   d9_free(&r);
   fprintf(stdout, "d3d9 predicate: (!p0) mov checked with p0 true and false\n");
}

/* 输入：ps_3_0，defi i0、defb b0 各一条，def c0，mov oC0, c5（c5 是外部常量，
 * 不经相对寻址，翻译器走常量压缩的第二遍解析）。期望：两遍解析都成功，
 * 颜色输出读常量缓冲（不是常量）。局部整数与布尔常量表在第二遍之前与析构时
 * 释放（释放本身没有可观测的输出，本例保证这条路径走得通）。 */
static const DWORD ps_defi_defb_recompile[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DEFI, 5), D9_DST(D3DSPR_CONSTINT, 0, 0xf), 1, 0, 0, 0,
   D9_INSN(D3DSIO_DEFB, 2), D9_DST(D3DSPR_CONSTBOOL, 0, 0xf), 1,
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 5),
   D9_END,
};

static void
run_recompile_tests(void)
{
   struct d9_result r;
   unsigned out[4];

   d9_translate("ps_defi_defb_recompile", ps_defi_defb_recompile,
                ARRAY_SIZE(ps_defi_defb_recompile), &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "ps_defi_defb_recompile: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(!r.nir || !nir_output_value(r.nir, FRAG_RESULT_DATA0, out),
         "ps_defi_defb_recompile: color0 folded to a constant, want a "
         "constant buffer read");
   fprintf(stdout, "d3d9 recompile: ps_defi_defb_recompile hr=0x%08lx\n",
           (unsigned long)r.hr);
   d9_free(&r);
}

/* 不认识与本版本没有的操作码：翻译失败，不跳过。
 *   1. ps_3_0：def c0、操作码 0xf0（D3D9 没有这个操作码，长度 0）、
 *      mov oC0, c0。
 *   2. ps_2_0：dsx r0, c0（dsx 是 ps_2_x 与 ps_3_0 的指令），再 mov oC0, c0。
 *   3. ps_1_1：mov r0, v0、操作码 0xf0（SM1 没有指令长度，跳过时后面的令牌
 *      会当指令读）。
 * 期望：三例都回 D3DERR_INVALIDCALL（原先跳过这条指令，翻译成功）。 */
static const DWORD ps30_unknown_op[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(0xf0, 0),
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_END,
};

static const DWORD ps20_dsx[] = {
   D9_PS(2, 0),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_DSX, 2), D9_DST(D3DSPR_TEMP, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_END,
};

static const DWORD ps11_unknown_op[] = {
   D9_PS(1, 1),
   D3DSIO_MOV, D9_DST(D3DSPR_TEMP, 0, 0xf), D9_SRC(D3DSPR_INPUT, 0),
   0xf0,
   D9_END,
};

static void
run_unknown_opcode_tests(void)
{
   expect_hr("ps30_unknown_op", ps30_unknown_op, ARRAY_SIZE(ps30_unknown_op),
             D3DERR_INVALIDCALL);
   expect_hr("ps20_dsx", ps20_dsx, ARRAY_SIZE(ps20_dsx), D3DERR_INVALIDCALL);
   expect_hr("ps11_unknown_op", ps11_unknown_op, ARRAY_SIZE(ps11_unknown_op),
             D3DERR_INVALIDCALL);
}

/* ------------------------------------------------------------------ */
/* DCL 的用途码、TGSI 语义与采样器类型                                  */
/* ------------------------------------------------------------------ */

/* DCL 的用途令牌：bit31 置位，用途在低 4 位，用途下标在 16～19 位 */
#define D9_USAGE_TOKEN(usage, usage_idx) \
   (0x80000000u | ((DWORD)(usage_idx) << 16) | (DWORD)(usage))

static bool
d9_has_decl(const struct d9_decl *decls, unsigned count, unsigned name,
            unsigned index)
{
   unsigned i;

   for (i = 0; i < count; i++)
      if (decls[i].name == name && decls[i].sem_index == index)
         return true;
   return false;
}

/* 按 (语义, 下标) 找到声明，回它的寄存器号与写掩码；找不到时返回 false，
 * 两个出参不被写。d9_has_decl 只看"在不在"，这里连写掩码与寄存器号一起核。 */
static bool
d9_decl_lookup(const struct d9_decl *decls, unsigned count, unsigned name,
               unsigned sem_index, unsigned *index, unsigned *mask)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      if (decls[i].name == name && decls[i].sem_index == sem_index) {
         *index = decls[i].index;
         *mask = decls[i].mask;
         return true;
      }
   }
   return false;
}

/* TGSI 里有立即数 (x, y, z, w) 吗 */
static bool
d9_has_imm(const struct d9_result *r, unsigned x, unsigned y, unsigned z,
           unsigned w)
{
   unsigned i;

   for (i = 0; i < r->num_imm; i++)
      if (r->imm[i][0] == x && r->imm[i][1] == y && r->imm[i][2] == z &&
          r->imm[i][3] == w)
         return true;
   return false;
}

/* vs_3_0：十条 DCL 输入各用一种 D3DDECLUSAGE（含带下标的那几种），再
 * dcl_position o0、def c0、mov o0, c0。期望：nine_shader_info 的 input_map 是
 * 用途码 基本用途 + 下标 × 15（NINE_DECLUSAGE_i），num_inputs 是 10。 */
static unsigned
vs_dcl_inputs(DWORD *code)
{
   static const struct {
      unsigned usage, idx;
   } inputs[] = {
      { D3DDECLUSAGE_POSITION, 0 },       /* 0 */
      { D3DDECLUSAGE_NORMAL, 0 },         /* 3 */
      { D3DDECLUSAGE_TEXCOORD, 5 },       /* 4 + 5*15 = 79 */
      { D3DDECLUSAGE_PSIZE, 0 },          /* 9：不带下标 */
      { D3DDECLUSAGE_FOG, 0 },            /* 12：不带下标 */
      { D3DDECLUSAGE_BLENDWEIGHT, 2 },    /* 1 + 2*15 = 31 */
      { D3DDECLUSAGE_BLENDINDICES, 1 },   /* 2 + 15 = 17 */
      { D3DDECLUSAGE_TANGENT, 0 },        /* 5 */
      { D3DDECLUSAGE_BINORMAL, 3 },       /* 6 + 45 = 51 */
      { D3DDECLUSAGE_TESSFACTOR, 0 },     /* 10 */
   };
   unsigned k = 0, i;

   code[k++] = D9_VS(3, 0);
   for (i = 0; i < ARRAY_SIZE(inputs); i++) {
      code[k++] = D9_INSN(D3DSIO_DCL, 2);
      code[k++] = D9_USAGE_TOKEN(inputs[i].usage, inputs[i].idx);
      code[k++] = D9_DST(D3DSPR_INPUT, i, 0xf);
   }
   code[k++] = D9_INSN(D3DSIO_DCL, 2);
   code[k++] = D9_USAGE_TOKEN(D3DDECLUSAGE_POSITION, 0);
   code[k++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_END;
   return k;
}

/* ps_3_0：十个 DCL 输入（v0～v9）各用一种用途，再 def c0、mov oC0, c0。
 * 期望：input_map 是用途码（同 VS 一张表）；TGSI 的输入声明按
 * D3D9Varying.h 的式子换成语义与换槽表给出的槽：TEXCOORD 0/1 取 0/1，
 * GENERIC 的换槽按登记顺序取式子给的下标。 */
static unsigned
ps_dcl_inputs(DWORD *code)
{
   static const struct {
      unsigned usage, idx;
   } inputs[] = {
      { D3DDECLUSAGE_TEXCOORD, 0 },     /* 4  -> GENERIC 0 */
      { D3DDECLUSAGE_TEXCOORD, 1 },     /* 19 -> GENERIC 1 */
      { D3DDECLUSAGE_COLOR, 0 },        /* 7  -> COLOR 0 */
      { D3DDECLUSAGE_COLOR, 1 },        /* 22 -> GENERIC 8 */
      { D3DDECLUSAGE_NORMAL, 0 },       /* 3  -> GENERIC 21 */
      { D3DDECLUSAGE_FOG, 0 },          /* 12 -> GENERIC 16 */
      { D3DDECLUSAGE_BLENDWEIGHT, 0 },  /* 1  -> GENERIC 19 */
      { D3DDECLUSAGE_TANGENT, 0 },      /* 5  -> GENERIC 22 */
      { D3DDECLUSAGE_BINORMAL, 0 },     /* 6  -> GENERIC 23 */
      { D3DDECLUSAGE_BLENDINDICES, 0 }, /* 2  -> GENERIC 20 */
   };
   unsigned k = 0, i;

   code[k++] = D9_PS(3, 0);
   for (i = 0; i < ARRAY_SIZE(inputs); i++) {
      code[k++] = D9_INSN(D3DSIO_DCL, 2);
      code[k++] = D9_USAGE_TOKEN(inputs[i].usage, inputs[i].idx);
      code[k++] = D9_DST(D3DSPR_INPUT, i, 0xf);
   }
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_COLOROUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_END;
   return k;
}

/* vs_3_0：十一个 DCL 输出（o0～o11 里除 o8 之外的全用上），o8 用
 * dcl_blendindices2（GENERIC 下标 10*2+20 = 40，超出 0～31 的槽，像素着色器不
 * 读，写临时寄存器、不声明输出）。再 mov o0, c0。期望：输出声明按
 * D3D9Varying.h 的式子换出语义与槽，GENERIC 40 不在声明里。 */
static unsigned
vs_dcl_outputs(DWORD *code)
{
   static const struct {
      unsigned usage, idx, reg;
   } outputs[] = {
      { D3DDECLUSAGE_POSITION, 0, 0 },      /* POSITION 0 */
      { D3DDECLUSAGE_BLENDWEIGHT, 0, 1 },   /* GENERIC 19 */
      { D3DDECLUSAGE_NORMAL, 0, 2 },        /* GENERIC 21 */
      { D3DDECLUSAGE_TEXCOORD, 3, 3 },      /* GENERIC 3 */
      { D3DDECLUSAGE_COLOR, 1, 4 },         /* GENERIC 8 */
      { D3DDECLUSAGE_FOG, 0, 5 },           /* GENERIC 16 */
      { D3DDECLUSAGE_PSIZE, 0, 6 },         /* PSIZE 0 */
      { D3DDECLUSAGE_POSITION, 1, 7 },      /* GENERIC 17 */
      { D3DDECLUSAGE_BLENDINDICES, 2, 8 },  /* 40：丢弃 */
      { D3DDECLUSAGE_TESSFACTOR, 0, 9 },    /* GENERIC 24 */
      { D3DDECLUSAGE_COLOR, 2, 10 },        /* GENERIC 18 */
      { D3DDECLUSAGE_DEPTH, 0, 11 },        /* GENERIC 25 */
   };
   unsigned k = 0, i;

   code[k++] = D9_VS(3, 0);
   for (i = 0; i < ARRAY_SIZE(outputs); i++) {
      code[k++] = D9_INSN(D3DSIO_DCL, 2);
      code[k++] = D9_USAGE_TOKEN(outputs[i].usage, outputs[i].idx);
      code[k++] = D9_DST(D3DSPR_OUTPUT, outputs[i].reg, 0xf);
   }
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_END;
   return k;
}

/* ps_3_0：dcl_2d s0、dcl_cube s1、dcl_volume s2、dcl_1d s3，再 def c0、
 * mov oC0, c0。期望：采样器掩码 0xf，四个采样器的 TGSI 纹理类型依
 * D3DSTT_* 换成 2D、CUBE、3D、1D，其余仍是 UNKNOWN。 */
static const DWORD ps_dcl_sampler_types[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DCL, 2), 0x80000000u | D3DSTT_2D, D9_DST(D3DSPR_SAMPLER, 0, 0xf),
   D9_INSN(D3DSIO_DCL, 2), 0x80000000u | D3DSTT_CUBE, D9_DST(D3DSPR_SAMPLER, 1, 0xf),
   D9_INSN(D3DSIO_DCL, 2), 0x80000000u | D3DSTT_VOLUME, D9_DST(D3DSPR_SAMPLER, 2, 0xf),
   /* dcl_1d：D3D9 的公开枚举里没有 1D 采样器类型，翻译器把纹理类型字段的 1
    * 当作 1D（D3D9NineShader.h 的 NINED3DSTT_1D） */
   D9_INSN(D3DSIO_DCL, 2), 0x80000000u | (1u << D3DSP_TEXTURETYPE_SHIFT),
      D9_DST(D3DSPR_SAMPLER, 3, 0xf),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_END,
};

static void
run_declusage_tests(void)
{
   static DWORD code[512];
   struct d9_result r;
   unsigned n;

   /* 输入：vs_dcl_inputs（十条不同用途的输入声明）。期望：翻译成功；
    * input_map 是用途码 0、3、79、9、12、31、17、5、51、10，num_inputs 10。 */
   n = vs_dcl_inputs(code);
   d9_translate("vs_dcl_inputs", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "vs_dcl_inputs: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(r.num_inputs == 10, "vs_dcl_inputs: num_inputs %u, want 10",
         r.num_inputs);
   CHECK(r.input_map[0] == 0 && r.input_map[1] == 3 && r.input_map[2] == 79 &&
         r.input_map[3] == 9 && r.input_map[4] == 12 && r.input_map[5] == 31 &&
         r.input_map[6] == 17 && r.input_map[7] == 5 && r.input_map[8] == 51 &&
         r.input_map[9] == 10,
         "vs_dcl_inputs: input_map %u %u %u %u %u %u %u %u %u %u, want "
         "0 3 79 9 12 31 17 5 51 10", r.input_map[0], r.input_map[1],
         r.input_map[2], r.input_map[3], r.input_map[4], r.input_map[5],
         r.input_map[6], r.input_map[7], r.input_map[8], r.input_map[9]);
   fprintf(stdout, "d3d9 dcl: vs_dcl_inputs num_inputs=%u map=%u,%u,%u,%u,%u "
                   "nir=%s\n", r.num_inputs, r.input_map[0], r.input_map[1],
           r.input_map[2], r.input_map[3], r.input_map[4],
           r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps_dcl_inputs。期望：翻译成功；input_map 同上表的像素侧用途码；
    * TGSI 的输入声明恰好 10 条，且语义与换槽表给出的槽一一对上：TEXCOORD→
    * GENERIC 0/1、COLOR0 仍是 COLOR 0、COLOR1 落在保留槽 8、雾落 16。 */
   n = ps_dcl_inputs(code);
   d9_translate("ps_dcl_inputs", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "ps_dcl_inputs: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(r.num_inputs == 10 && r.num_in_decl == 10,
         "ps_dcl_inputs: num_inputs %u input declarations %u, want 10 10",
         r.num_inputs, r.num_in_decl);
   CHECK(r.input_map[0] == 4 && r.input_map[1] == 19 && r.input_map[2] == 7 &&
         r.input_map[3] == 22 && r.input_map[4] == 3 && r.input_map[5] == 12 &&
         r.input_map[6] == 1 && r.input_map[7] == 5 && r.input_map[8] == 6 &&
         r.input_map[9] == 2,
         "ps_dcl_inputs: input_map %u %u %u %u %u %u %u %u %u %u, want "
         "4 19 7 22 3 12 1 5 6 2", r.input_map[0], r.input_map[1],
         r.input_map[2], r.input_map[3], r.input_map[4], r.input_map[5],
         r.input_map[6], r.input_map[7], r.input_map[8], r.input_map[9]);
   CHECK(d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_GENERIC, 0) &&
         d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_GENERIC, 1) &&
         d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_COLOR, 0) &&
         d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_GENERIC, 8) &&
         d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_GENERIC, 21) &&
         d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_GENERIC, 16) &&
         d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_GENERIC, 19) &&
         d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_GENERIC, 22) &&
         d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_GENERIC, 23) &&
         d9_has_decl(r.in_decl, r.num_in_decl, TGSI_SEMANTIC_GENERIC, 20),
         "ps_dcl_inputs: input declarations do not match the usage-to-variant "
         "table (GENERIC 0/1/8/16/19/20/21/22/23 and COLOR 0)");
   fprintf(stdout, "d3d9 dcl: ps_dcl_inputs declarations=%u nir=%s\n",
           r.num_in_decl, r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：vs_dcl_outputs。期望：翻译成功；输出声明恰好 13 条——12 条 DCL 里
    * GENERIC 40（BLENDINDICES 2）被丢弃、其余 11 条按换槽表落位，另加收尾补写
    * 的两条隐式声明：像素着色器不读 TEXCOORD0 时的副本（本测试的 texcoord_sn
    * 是 GENERIC，落 GENERIC 0）与点大小副本 GENERIC 15（D3D9NineShader.h 的
    * D3D9_NINE_POINT_SIZE_GENERIC，声明过 PSIZE 才写）。逐条核寄存器号与写
    * 掩码；GENERIC 40 必须不在声明里。基线实测 13 条（改前失败文案写的 11 条
    * 与实测不符）。 */
   n = vs_dcl_outputs(code);
   d9_translate("vs_dcl_outputs", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "vs_dcl_outputs: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   {
      static const struct {
         unsigned name, sem, reg, mask;
      } want[] = {
         { TGSI_SEMANTIC_POSITION, 0, 0, 0xf },  /* POSITION 0 */
         { TGSI_SEMANTIC_GENERIC, 19, 1, 0xf },  /* BLENDWEIGHT 0 */
         { TGSI_SEMANTIC_GENERIC, 21, 2, 0xf },  /* NORMAL 0 */
         { TGSI_SEMANTIC_GENERIC, 3, 3, 0xf },   /* TEXCOORD 3 */
         { TGSI_SEMANTIC_GENERIC, 8, 4, 0xf },   /* COLOR 1 */
         { TGSI_SEMANTIC_GENERIC, 16, 5, 0xf },  /* FOG 0 */
         { TGSI_SEMANTIC_PSIZE, 0, 6, 0xf },     /* PSIZE 0 */
         { TGSI_SEMANTIC_GENERIC, 17, 7, 0xf },  /* POSITION 1 */
         { TGSI_SEMANTIC_GENERIC, 24, 8, 0xf },  /* TESSFACTOR 0 */
         { TGSI_SEMANTIC_GENERIC, 18, 9, 0xf },  /* COLOR 2 */
         { TGSI_SEMANTIC_GENERIC, 25, 10, 0xf }, /* DEPTH 0 */
         { TGSI_SEMANTIC_GENERIC, 0, 11, 0xf },  /* 收尾补的 TEXCOORD0 副本 */
         { TGSI_SEMANTIC_GENERIC, 15, 12, 0xf }, /* 收尾补的点大小副本 */
      };
      unsigned i;

      CHECK(r.num_out_decl == ARRAY_SIZE(want),
            "vs_dcl_outputs: %u output declarations, want 13 (11 kept DCL "
            "outputs + implicit TEXCOORD0 copy + point-size copy)",
            r.num_out_decl);
      for (i = 0; i < ARRAY_SIZE(want); i++) {
         unsigned index = ~0u, mask = ~0u;
         const bool found = d9_decl_lookup(r.out_decl, r.num_out_decl,
                                           want[i].name, want[i].sem,
                                           &index, &mask);
         CHECK(found, "vs_dcl_outputs: semantic %u index %u not declared",
               want[i].name, want[i].sem);
         if (found)
            CHECK(index == want[i].reg && mask == want[i].mask,
                  "vs_dcl_outputs: semantic %u index %u on o%u mask 0x%x, "
                  "want o%u mask 0x%x", want[i].name, want[i].sem, index,
                  mask, want[i].reg, want[i].mask);
      }
   }
   CHECK(!d9_has_decl(r.out_decl, r.num_out_decl, TGSI_SEMANTIC_GENERIC, 40),
         "vs_dcl_outputs: GENERIC 40 declared, want the dropped output to "
         "stay out of the declarations");
   fprintf(stdout, "d3d9 dcl: vs_dcl_outputs declarations=%u nir=%s\n",
           r.num_out_decl, r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps_dcl_sampler_types。期望：翻译成功；sampler_mask 0xf，
    * sampler_targets[0..3] 是 TGSI_TEXTURE_2D、CUBE、3D、1D，[4] 仍是
    * UNKNOWN。 */
   d9_translate("ps_dcl_sampler_types", ps_dcl_sampler_types,
                ARRAY_SIZE(ps_dcl_sampler_types), &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "ps_dcl_sampler_types: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(r.sampler_mask == 0xf, "ps_dcl_sampler_types: sampler_mask 0x%x, "
         "want 0xf", r.sampler_mask);
   CHECK(r.sampler_targets[0] == TGSI_TEXTURE_2D &&
         r.sampler_targets[1] == TGSI_TEXTURE_CUBE &&
         r.sampler_targets[2] == TGSI_TEXTURE_3D &&
         r.sampler_targets[3] == TGSI_TEXTURE_1D &&
         r.sampler_targets[4] == TGSI_TEXTURE_UNKNOWN,
         "ps_dcl_sampler_types: targets %u %u %u %u %u, want %u %u %u %u %u",
         r.sampler_targets[0], r.sampler_targets[1], r.sampler_targets[2],
         r.sampler_targets[3], r.sampler_targets[4], TGSI_TEXTURE_2D,
         TGSI_TEXTURE_CUBE, TGSI_TEXTURE_3D, TGSI_TEXTURE_1D,
         TGSI_TEXTURE_UNKNOWN);
   fprintf(stdout, "d3d9 dcl: ps_dcl_sampler_types mask=0x%x targets=%u,%u,%u,%u "
                   "nir=%s\n", r.sampler_mask, r.sampler_targets[0],
           r.sampler_targets[1], r.sampler_targets[2], r.sampler_targets[3],
           r.nir ? "ok" : "FAIL");
   d9_free(&r);
}

/* ------------------------------------------------------------------ */
/* 目的操作数的移位与饱和修饰、defi 的局部整数常量                      */
/* ------------------------------------------------------------------ */

/* ps_1_4：def c0 = (0.5, 0.5, 0.5, 0.5)、def c1 = (0.25, 0.5, 0.75, 1.0)；
 * mov r0, c0；mov r0<shift>, c1；end。目的寄存器令牌 24～27 位的 4 位有符号
 * 移位：1 是 _x2（乘 2），0xf 是 _d2（除以 2）。先给 r0 一个定义：ps1.x 的收
 * 尾要求 r0 存在（没写过 r0 时翻译器自己的断言会先触发，测不到移位）。 */
static unsigned
ps14_dst_shift(DWORD *code, DWORD shift)
{
   unsigned k = 0;

   code[k++] = D9_PS(1, 4);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_5; code[k++] = F_0_5; code[k++] = F_0_5; code[k++] = F_0_5;
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 1, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_TEMP, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_TEMP, 0, 0xf) | ((DWORD)shift << 24);
   code[k++] = D9_SRC(D3DSPR_CONST, 1);
   code[k++] = D9_END;
   return k;
}

/* ps_2_0：def c0 = (2.0, -1.0, 0.5, 3.0)；mov r0_sat, c0；mov oC0, r0；end。
 * 目的修饰饱和（令牌 20～23 位的 1）。 */
static unsigned
ps20_dst_saturate(DWORD *code)
{
   unsigned k = 0;

   code[k++] = D9_PS(2, 0);
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_2_0; code[k++] = F_M1_0; code[k++] = F_0_5; code[k++] = F_3_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_TEMP, 0, 0xf) | (1u << 20);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_COLOROUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_TEMP, 0);
   code[k++] = D9_END;
   return k;
}

/* vs_3_0：dcl_position v0；dcl_position o0；defi i0 = (3, 0, 1, 9)，
 * def c0 = (0.25, 0.5, 0.75, 1.0)；mov r0, c0；loop aL, i0；mov r0, r0；
 * endloop；mov o0, r0；end。循环计数读 defi 记下的局部整数常量 i0.x = 3；
 * 后三个分量不用，第 4 个取 9 让这条立即数与其它立即数（0、1 与浮点常量）
 * 区分开（ureg 会按分量合并相同的立即数）。 */
static unsigned
vs_defi_loop(DWORD *code)
{
   unsigned k = 0;

   code[k++] = D9_VS(3, 0);
   code[k++] = D9_INSN(D3DSIO_DCL, 2);
   code[k++] = D9_USAGE_TOKEN(D3DDECLUSAGE_POSITION, 0);
   code[k++] = D9_DST(D3DSPR_INPUT, 0, 0xf);
   code[k++] = D9_INSN(D3DSIO_DCL, 2);
   code[k++] = D9_USAGE_TOKEN(D3DDECLUSAGE_POSITION, 0);
   code[k++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[k++] = D9_INSN(D3DSIO_DEFI, 5);
   code[k++] = D9_DST(D3DSPR_CONSTINT, 0, 0xf);
   code[k++] = 3; code[k++] = 0; code[k++] = 1; code[k++] = 9;
   code[k++] = D9_INSN(D3DSIO_DEF, 5);
   code[k++] = D9_DST(D3DSPR_CONST, 0, 0xf);
   code[k++] = F_0_25; code[k++] = F_0_5; code[k++] = F_0_75; code[k++] = F_1_0;
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_TEMP, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_CONST, 0);
   code[k++] = D9_INSN(D3DSIO_LOOP, 2);
   code[k++] = D9_SRC(D3DSPR_LOOP, 0);
   code[k++] = D9_SRC(D3DSPR_CONSTINT, 0);
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_TEMP, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_TEMP, 0);
   code[k++] = D9_INSN(D3DSIO_ENDLOOP, 0);
   code[k++] = D9_INSN(D3DSIO_MOV, 2);
   code[k++] = D9_DST(D3DSPR_OUTPUT, 0, 0xf);
   code[k++] = D9_SRC(D3DSPR_TEMP, 0);
   code[k++] = D9_END;
   return k;
}

static void
run_dst_modifier_tests(void)
{
   static DWORD code[64];
   struct d9_result r;
   unsigned n, i;

   /* 输入：ps14_dst_shift(+1)（_x2）。期望：翻译成功；颜色输出 0 是 c1 乘
    * 2 = (0.5, 1.0, 1.5, 2.0)。改前：目的移位不动，输出是 c1 或 c0。 */
   n = ps14_dst_shift(code, 1);
   d9_translate("ps14_dst_x2", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "ps14_dst_x2: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_color0("ps14_dst_x2", &r, F_0_5, F_1_0, F_1_5, F_2_0);
   fprintf(stdout, "d3d9 dst: ps14_dst_x2 nir=%s\n", r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps14_dst_shift(0xf)（_d2，移位 -1）。期望：颜色输出 0 是 c1 除以
    * 2 = (0.125, 0.25, 0.375, 0.5)。改前：输出是 c1 或 c0。 */
   n = ps14_dst_shift(code, 0xf);
   d9_translate("ps14_dst_d2", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "ps14_dst_d2: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_color0("ps14_dst_d2", &r, 0x3e000000u /* 0.125 */, F_0_25,
                   0x3ec00000u /* 0.375 */, F_0_5);
   fprintf(stdout, "d3d9 dst: ps14_dst_d2 nir=%s\n", r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps20_dst_saturate。期望：颜色输出 0 是夹到 [0, 1] 的 c0 =
    * (1.0, 0.0, 0.5, 1.0)。 */
   n = ps20_dst_saturate(code);
   d9_translate("ps20_dst_sat", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "ps20_dst_sat: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_color0("ps20_dst_sat", &r, F_1_0, 0, F_0_5, F_1_0);
   fprintf(stdout, "d3d9 dst: ps20_dst_sat nir=%s\n", r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：vs_defi_loop。期望：翻译成功；defi 的局部整数常量是立即数
    * (3, 0, 1, 0)，循环计数的 MOV 直接读这个立即数（.x = 3）。改前：defi
    * 的处理或局部整数常量表不写，循环计数读常量缓冲。 */
   n = vs_defi_loop(code);
   d9_translate("vs_defi_loop", code, n, &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL, "vs_defi_loop: hr 0x%08lx nir %s",
         (unsigned long)r.hr, r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   CHECK(d9_has_imm(&r, 3, 0, 1, 9),
         "vs_defi_loop: no immediate (3, 0, 1, 9) in the TGSI (defi value is "
         "read from the constant buffer)");
   unsigned read3 = 0;
   for (i = 0; i < r.num_mov_imm; i++)
      if (r.mov_imm[i] == 3)
         read3++;
   CHECK(read3 >= 1, "vs_defi_loop: no MOV reading the loop counter immediate "
         "3 (%u MOVs read an immediate)", r.num_mov_imm);
   fprintf(stdout, "d3d9 dst: vs_defi_loop immediates=%u mov_imm=%u nir=%s\n",
           r.num_imm, r.num_mov_imm, r.nir ? "ok" : "FAIL");
   fprintf(stdout, "d3d9 dst: vs_defi_loop defi immediate %u %u %u %u\n",
           r.imm[0][0], r.imm[0][1], r.imm[0][2], r.imm[0][3]);
   d9_free(&r);
}

/* ------------------------------------------------------------------ */
/* 注释块与指令长度的重新同步                                            */
/* ------------------------------------------------------------------ */

/* ps_1_1：注释块（长度 2，正文两个 DWORD 都不是合法指令）；def c0；
 * mov r0, c0；end。SM1 没有指令长度，注释只能由跳过注释的那段代码按长度
 * 跳过。 */
static const DWORD ps11_comment[] = {
   D9_PS(1, 1),
   (2u << 16) | D3DSIO_COMMENT,
   0x12345678u, 0x9abcdef0u,
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_MOV, 2), D9_DST(D3DSPR_TEMP, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   D9_END,
};

/* ps_3_0：def c0；mov oC0, c0 的指令长度写成 3（这条指令只有 2 个参数），多
 * 出来一个不认识的操作码 0xf0。多出来的令牌由按长度重新同步的那段代码跳过。 */
static const DWORD ps_len_resync[] = {
   D9_PS(3, 0),
   D9_INSN(D3DSIO_DEF, 5), D9_DST(D3DSPR_CONST, 0, 0xf),
      F_0_25, F_0_5, F_0_75, F_1_0,
   D9_INSN(D3DSIO_MOV, 3), D9_DST(D3DSPR_COLOROUT, 0, 0xf),
      D9_SRC(D3DSPR_CONST, 0),
   0x000000f0u,
   D9_END,
};

static void
run_comment_and_length_tests(void)
{
   struct d9_result r;

   /* 输入：ps11_comment。期望：翻译成功，注释按长度跳过，颜色输出 0 是
    * c0 = (0.25, 0.5, 0.75, 1.0)。改前（跳过注释的那段代码删空）：正文被当
    * 指令读，不认识的操作码让翻译失败。 */
   d9_translate("ps11_comment", ps11_comment, ARRAY_SIZE(ps11_comment), &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "ps11_comment: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_color0("ps11_comment", &r, F_0_25, F_0_5, F_0_75, F_1_0);
   fprintf(stdout, "d3d9 comment: ps11_comment hr=0x%08lx nir=%s\n",
           (unsigned long)r.hr, r.nir ? "ok" : "FAIL");
   d9_free(&r);

   /* 输入：ps_len_resync。期望：翻译成功，多出来的 0xf0 被跳过，颜色输出 0
    * 是 c0。改前（重新同步的那段代码删空）：0xf0 当指令读，翻译失败。 */
   d9_translate("ps_len_resync", ps_len_resync, ARRAY_SIZE(ps_len_resync), &r);
   CHECK(r.hr == D3D_OK && r.nir != NULL,
         "ps_len_resync: hr 0x%08lx nir %s", (unsigned long)r.hr,
         r.nir ? "ok" : (r.nir_error ? r.nir_error : "-"));
   d9_check_color0("ps_len_resync", &r, F_0_25, F_0_5, F_0_75, F_1_0);
   fprintf(stdout, "d3d9 length: ps_len_resync hr=0x%08lx nir=%s\n",
           (unsigned long)r.hr, r.nir ? "ok" : "FAIL");
   d9_free(&r);
}

int
main(void)
{
   glsl_type_singleton_init_or_ref();
   init_screen();
   s_pipe.create_fs_state = fake_create_shader;
   s_pipe.create_vs_state = fake_create_shader;

   run_subroutine_tests();
   run_ret_and_al_tests();
   run_const_rel_and_odepth_tests();
   run_bounds_tests();
   run_register_tests();
   run_declusage_tests();
   run_dst_modifier_tests();
   run_comment_and_length_tests();
   run_predicate_tests();
   run_recompile_tests();
   run_unknown_opcode_tests();

   glsl_type_singleton_decref();

   if (s_failures) {
      fprintf(stderr, "d3d9 nine shader: %u failure(s)\n", s_failures);
      return 1;
   }
   fprintf(stdout, "d3d9 nine shader: all checks passed\n");
   return 0;
}
