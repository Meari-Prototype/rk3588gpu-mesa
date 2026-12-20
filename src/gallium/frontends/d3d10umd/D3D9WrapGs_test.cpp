/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9WrapGs_test.cpp --
 *    坐标环绕几何着色器生成（D3D9WrapGs.h 的 WrapGsBuild）的主机单测。每组键
 *    生成一份 TGSI，做三件事：
 *      a. 逐指令解释这份 TGSI（本文件的小解释器，只认生成器用到的 MOV、ADD、
 *         SLT、SGT、EMIT、ENDPRIM、END），发射的每个顶点与 D3D9Wrap.h 的参考
 *         换算 WrapReference 逐分量对照：位置与裁剪距离原样，掩码里的分量
 *         换算，其余分量原样。
 *      b. tgsi_to_nir 与 nir_validate_shader；核输入与输出图元、顶点数、发射
 *         次数，以及每项转发的 varying 在输入与输出两侧都有同一个槽位的变量。
 *      c. 按 panfrost v10 的路把几何着色器拆成几段程序并逐段编译
 *         （ShaderTestHarness.c 的 gs_chain_compiles）。
 *
 *    输入：
 *      1. 探针 -states 环绕相的三角形。像素着色器的输入清单取开发板实测的
 *         COLOR0 与 TEXCOORD0（-states 点精灵相，颜色掩码 0x01、纹理坐标掩码
 *         0x0001），WRAP0=D3DWRAPCOORD_0；左侧两个顶点 u=0.8、右侧顶点 u=0.2。
 *         电脑上 NVIDIA 原生 D3D9 实测读回左黄右红，即右侧顶点换算成 1.2。
 *      2. 线段，ps_3_0 声明 TEXCOORD0（掩码 0x3）与 TEXCOORD8（GENERIC 8，掩码
 *         0x8），另转发雾（GENERIC 16），两组用户裁剪面都有面打开。
 *      3. 三角形，掩码 0x1、0x2、0x4、0x8、0xF 各一项；顶点取差恰为 0.5 与
 *         -0.5、负坐标 -0.9 对 0.9。
 *      4. 三角形，没有一项掩码非零：程序是原样转发。
 *      5. 图元不是线段或三角形的键不生成。
 *
 *    构建：本目录 meson.build（x64 主机档，带 gallium panfrost 时）。
 * 文档：D9-DEV-STATE
 */

#include "D3D9WrapGs.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "nir/tgsi_to_nir.h"
#include "pipe/p_screen.h"
#include "tgsi/tgsi_parse.h"

/* ShaderTestHarness.c 的假屏与几何着色器编译链。它的头带进来的 panfrost 与
 * poly 头是 C 写法，这里只声明用到的三项。 */
extern "C" {
extern struct pipe_screen g_screen;
void init_screen(void);
bool gs_chain_compiles(nir_shader *nir, char *detail, size_t size);
}

using namespace d3d10umd_d9wrap;

static int s_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++s_failures; \
      } \
   } while (0)

static bool
Near(float a, float b)
{
   return fabsf(a - b) < 1e-5f;
}

/* ------------------------------------------------------------------ */
/* 小解释器 */
/* ------------------------------------------------------------------ */

static const unsigned MAX_REGS = 48;
static const unsigned MAX_VERTS = 3;

struct Program
{
   /* 声明：寄存器号 → 语义。 */
   unsigned in_semantic[MAX_REGS], in_index[MAX_REGS], num_in;
   unsigned out_semantic[MAX_REGS], out_index[MAX_REGS], num_out;
   union tgsi_immediate_data imm[MAX_REGS][4];
   unsigned num_imm;

   /* 运行状态。 */
   float in[MAX_VERTS][MAX_REGS][4];
   float temp[MAX_REGS][4];
   float out[MAX_REGS][4];
   float emitted[MAX_VERTS][MAX_REGS][4];
   unsigned emits, ends;
   bool ended;
   bool bad;   /* 遇到解释器不认的声明、指令或寄存器 */
};

static void
FetchSrc(Program *p, const struct tgsi_full_src_register *src, float v[4])
{
   const unsigned index = (unsigned)src->Register.Index;
   float raw[4] = { 0, 0, 0, 0 };

   if (src->Register.Indirect || index >= MAX_REGS) {
      p->bad = true;
   } else if (src->Register.File == TGSI_FILE_INPUT) {
      /* 几何着色器的输入按顶点取，顶点下标必须是常量。 */
      const unsigned vertex = (unsigned)src->Dimension.Index;
      if (!src->Register.Dimension || src->Dimension.Indirect ||
          vertex >= MAX_VERTS || index >= p->num_in)
         p->bad = true;
      else
         memcpy(raw, p->in[vertex][index], sizeof(raw));
   } else if (src->Register.File == TGSI_FILE_TEMPORARY) {
      memcpy(raw, p->temp[index], sizeof(raw));
   } else if (src->Register.File == TGSI_FILE_IMMEDIATE) {
      if (index >= p->num_imm)
         p->bad = true;
      else
         for (unsigned c = 0; c < 4; ++c)
            raw[c] = p->imm[index][c].Float;
   } else {
      p->bad = true;
   }

   const unsigned swizzle[4] = { src->Register.SwizzleX, src->Register.SwizzleY,
                                 src->Register.SwizzleZ, src->Register.SwizzleW };
   for (unsigned c = 0; c < 4; ++c) {
      float x = raw[swizzle[c]];
      if (src->Register.Absolute)
         x = fabsf(x);
      if (src->Register.Negate)
         x = -x;
      v[c] = x;
   }
}

static void
StoreDst(Program *p, const struct tgsi_full_dst_register *dst, const float v[4])
{
   const unsigned index = (unsigned)dst->Register.Index;
   float *target = NULL;

   if (dst->Register.Indirect || dst->Register.Dimension || index >= MAX_REGS)
      p->bad = true;
   else if (dst->Register.File == TGSI_FILE_TEMPORARY)
      target = p->temp[index];
   else if (dst->Register.File == TGSI_FILE_OUTPUT && index < p->num_out)
      target = p->out[index];
   else
      p->bad = true;

   if (!target)
      return;
   for (unsigned c = 0; c < 4; ++c) {
      if (dst->Register.WriteMask & (1u << c))
         target[c] = v[c];
   }
}

/* 第一遍只收声明与立即数；输入值由调用方按语义填好之后再执行指令。 */
static void
ParseDecls(Program *p, const struct tgsi_token *tokens)
{
   struct tgsi_parse_context parse;
   memset(p, 0, sizeof(*p));
   if (tgsi_parse_init(&parse, tokens) != TGSI_PARSE_OK) {
      p->bad = true;
      return;
   }
   while (!tgsi_parse_end_of_tokens(&parse)) {
      tgsi_parse_token(&parse);
      if (parse.FullToken.Token.Type == TGSI_TOKEN_TYPE_DECLARATION) {
         const struct tgsi_full_declaration *d = &parse.FullToken.FullDeclaration;
         const unsigned file = d->Declaration.File;
         if (file != TGSI_FILE_INPUT && file != TGSI_FILE_OUTPUT)
            continue;
         /* 每个寄存器各自声明、各带语义。 */
         if (!d->Declaration.Semantic || d->Range.First != d->Range.Last ||
             d->Range.First >= MAX_REGS) {
            p->bad = true;
            continue;
         }
         if (file == TGSI_FILE_INPUT) {
            p->in_semantic[d->Range.First] = d->Semantic.Name;
            p->in_index[d->Range.First] = d->Semantic.Index;
            if (d->Range.First + 1u > p->num_in)
               p->num_in = d->Range.First + 1u;
         } else {
            p->out_semantic[d->Range.First] = d->Semantic.Name;
            p->out_index[d->Range.First] = d->Semantic.Index;
            if (d->Range.First + 1u > p->num_out)
               p->num_out = d->Range.First + 1u;
         }
      } else if (parse.FullToken.Token.Type == TGSI_TOKEN_TYPE_IMMEDIATE) {
         if (p->num_imm >= MAX_REGS) {
            p->bad = true;
            continue;
         }
         memcpy(p->imm[p->num_imm++], parse.FullToken.FullImmediate.u,
                sizeof(p->imm[0]));
      }
   }
   tgsi_parse_free(&parse);
}

static void
Execute(Program *p, const struct tgsi_token *tokens)
{
   struct tgsi_parse_context parse;
   if (tgsi_parse_init(&parse, tokens) != TGSI_PARSE_OK) {
      p->bad = true;
      return;
   }
   while (!tgsi_parse_end_of_tokens(&parse) && !p->ended) {
      tgsi_parse_token(&parse);
      if (parse.FullToken.Token.Type != TGSI_TOKEN_TYPE_INSTRUCTION)
         continue;
      const struct tgsi_full_instruction *inst =
         &parse.FullToken.FullInstruction;
      float a[4], b[4], r[4];
      switch (inst->Instruction.Opcode) {
      case TGSI_OPCODE_MOV:
         FetchSrc(p, &inst->Src[0], r);
         StoreDst(p, &inst->Dst[0], r);
         break;
      case TGSI_OPCODE_ADD:
      case TGSI_OPCODE_SLT:
      case TGSI_OPCODE_SGT:
         FetchSrc(p, &inst->Src[0], a);
         FetchSrc(p, &inst->Src[1], b);
         for (unsigned c = 0; c < 4; ++c) {
            if (inst->Instruction.Opcode == TGSI_OPCODE_ADD)
               r[c] = a[c] + b[c];
            else if (inst->Instruction.Opcode == TGSI_OPCODE_SLT)
               r[c] = a[c] < b[c] ? 1.0f : 0.0f;
            else
               r[c] = a[c] > b[c] ? 1.0f : 0.0f;
         }
         StoreDst(p, &inst->Dst[0], r);
         break;
      case TGSI_OPCODE_EMIT:
         if (p->emits >= MAX_VERTS)
            p->bad = true;
         else
            memcpy(p->emitted[p->emits], p->out, sizeof(p->out));
         p->emits++;
         break;
      case TGSI_OPCODE_ENDPRIM:
         p->ends++;
         break;
      case TGSI_OPCODE_END:
         p->ended = true;
         break;
      default:
         p->bad = true;
         break;
      }
   }
   tgsi_parse_free(&parse);
}

static int
FindReg(const unsigned *semantics, const unsigned *indices, unsigned count,
        unsigned semantic, unsigned index)
{
   for (unsigned i = 0; i < count; ++i) {
      if (semantics[i] == semantic && indices[i] == index)
         return (int)i;
   }
   return -1;
}

/* ------------------------------------------------------------------ */
/* 一组键的全部检查 */
/* ------------------------------------------------------------------ */

/* tgsi_to_nir 给各语义定的槽位 [参考: src/gallium/auxiliary/nir/tgsi_to_nir.c 的
 * tgsi_varying_semantic_to_slot]。 */
static int
ExpectedSlot(unsigned semantic, unsigned index)
{
   switch (semantic) {
   case TGSI_SEMANTIC_COLOR: return VARYING_SLOT_COL0 + (int)index;
   case TGSI_SEMANTIC_GENERIC: return VARYING_SLOT_VAR0 + (int)index;
   case TGSI_SEMANTIC_TEXCOORD: return VARYING_SLOT_TEX0 + (int)index;
   default: return -1;
   }
}

static bool
HasVariable(nir_shader *nir, nir_variable_mode mode, int location)
{
   nir_foreach_variable_with_modes(var, nir, mode) {
      if (var->data.location == location)
         return true;
   }
   return false;
}

/* values[v][i] 是第 v 个顶点、键里第 i 项 varying 的输入值。 */
static void
CheckKey(const char *name, const WrapGsKey *key,
         const float values[MAX_VERTS][WRAP_GS_MAX_VARYINGS][4])
{
   const unsigned vertices = key->prim_vertices;

   struct ureg_program *ureg = WrapGsBuild(key);
   CHECK(ureg != NULL);
   if (!ureg)
      return;
   const struct tgsi_token *tokens = ureg_get_tokens(ureg, NULL);
   ureg_destroy(ureg);
   CHECK(tokens != NULL);
   if (!tokens)
      return;

   /* a. 逐指令解释，与参考换算对照。 */
   static Program p;
   ParseDecls(&p, tokens);
   CHECK(!p.bad);

   const unsigned clip_vectors =
      ((key->clip_plane_mask & 0x0fu) ? 1u : 0u) +
      ((key->clip_plane_mask & 0xf0u) ? 1u : 0u);
   CHECK(p.num_in == 1u + key->num_varyings + clip_vectors);
   CHECK(p.num_out == p.num_in);

   /* 输入：位置与裁剪距离各顶点各分量互不相同，varying 取调用方给的值。 */
   for (unsigned v = 0; v < vertices; ++v) {
      for (unsigned reg = 0; reg < p.num_in; ++reg) {
         for (unsigned c = 0; c < 4; ++c)
            p.in[v][reg][c] = 100.0f + 10.0f * (float)v + (float)reg +
                              0.25f * (float)c;
      }
      for (unsigned i = 0; i < key->num_varyings; ++i) {
         const int reg = FindReg(p.in_semantic, p.in_index, p.num_in,
                                 key->varyings[i].semantic,
                                 key->varyings[i].index);
         CHECK(reg >= 0);
         if (reg >= 0)
            memcpy(p.in[v][reg], values[v][i], sizeof(p.in[v][reg]));
      }
   }

   Execute(&p, tokens);
   CHECK(!p.bad);
   CHECK(p.ended);
   CHECK(p.emits == vertices);
   CHECK(p.ends == 1u);

   /* 每个输出寄存器都有同语义的输入，发射值按语义对照。 */
   for (unsigned out = 0; out < p.num_out && !p.bad; ++out) {
      const int in = FindReg(p.in_semantic, p.in_index, p.num_in,
                             p.out_semantic[out], p.out_index[out]);
      CHECK(in >= 0);
      if (in < 0)
         continue;

      /* 这个输出是键里的哪一项；位置与裁剪距离不在键的清单里，掩码为 0。 */
      unsigned mask = 0;
      for (unsigned i = 0; i < key->num_varyings; ++i) {
         if (key->varyings[i].semantic == p.out_semantic[out] &&
             key->varyings[i].index == p.out_index[out])
            mask = key->varyings[i].mask;
      }
      if (p.out_semantic[out] == TGSI_SEMANTIC_POSITION ||
          p.out_semantic[out] == TGSI_SEMANTIC_CLIPDIST)
         CHECK(mask == 0u);

      float expect[MAX_VERTS][4];
      for (unsigned v = 0; v < vertices; ++v)
         memcpy(expect[v], p.in[v][in], sizeof(expect[v]));
      WrapReference(expect, vertices, mask);

      for (unsigned v = 0; v < vertices && v < p.emits; ++v) {
         for (unsigned c = 0; c < 4; ++c) {
            const bool same = p.emitted[v][out][c] == expect[v][c];
            if (!same)
               fprintf(stderr, "%s: vertex %u semantic %u.%u component %u: "
                       "got %g expect %g (input %g, mask 0x%x)\n",
                       name, v, p.out_semantic[out], p.out_index[out], c,
                       p.emitted[v][out][c], expect[v][c], p.in[v][in][c],
                       mask);
            CHECK(same);
            /* 掩码外的分量与第 0 个顶点一定是原样。 */
            if (v == 0 || !(mask & (1u << c)))
               CHECK(p.emitted[v][out][c] == p.in[v][in][c]);
         }
      }
   }

   /* b. tgsi_to_nir 与 nir_validate。 */
   nir_shader *nir = tgsi_to_nir(tokens, &g_screen, false);
   CHECK(nir != NULL);
   if (!nir) {
      fprintf(stderr, "%s: tgsi_to_nir failed: %s\n", name,
              tgsi_to_nir_last_error());
      ureg_free_tokens(tokens);
      return;
   }
   nir_validate_shader(nir, "D3D9 wrap GS after tgsi_to_nir");

   CHECK(nir->info.stage == MESA_SHADER_GEOMETRY);
   CHECK(nir->info.gs.input_primitive ==
         (vertices == WRAP_PRIM_LINE ? MESA_PRIM_LINES : MESA_PRIM_TRIANGLES));
   CHECK(nir->info.gs.output_primitive ==
         (vertices == WRAP_PRIM_LINE ? MESA_PRIM_LINE_STRIP :
          MESA_PRIM_TRIANGLE_STRIP));
   CHECK(nir->info.gs.vertices_in == vertices);
   CHECK(nir->info.gs.vertices_out == vertices);
   CHECK(nir->info.gs.invocations == 1u);

   unsigned emit_count = 0;
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic ==
                   nir_intrinsic_emit_vertex)
               emit_count++;
         }
      }
   }
   CHECK(emit_count == vertices);

   /* 位置与键里的每一项在输入、输出两侧都有同一个槽位的变量；没有一个输入
    * 变量缺对应的输出。像素着色器的输入经同一个 tgsi_to_nir 定槽，语义相同
    * 即槽位相同。 */
   CHECK(HasVariable(nir, nir_var_shader_in, VARYING_SLOT_POS));
   CHECK(HasVariable(nir, nir_var_shader_out, VARYING_SLOT_POS));
   for (unsigned i = 0; i < key->num_varyings; ++i) {
      const int slot = ExpectedSlot(key->varyings[i].semantic,
                                    key->varyings[i].index);
      CHECK(slot >= 0);
      CHECK(HasVariable(nir, nir_var_shader_in, slot));
      CHECK(HasVariable(nir, nir_var_shader_out, slot));
   }
   /* 裁剪距离单独数：tgsi_to_nir 可以把两个向量并成一个变量。 */
   unsigned in_vars = 0, out_vars = 0, in_clip = 0, out_clip = 0;
   nir_foreach_variable_with_modes(var, nir, nir_var_shader_in) {
      if (var->data.location == VARYING_SLOT_CLIP_DIST0 ||
          var->data.location == VARYING_SLOT_CLIP_DIST1) {
         in_clip++;
         continue;
      }
      in_vars++;
      CHECK(HasVariable(nir, nir_var_shader_out, var->data.location));
   }
   nir_foreach_variable_with_modes(var, nir, nir_var_shader_out) {
      if (var->data.location == VARYING_SLOT_CLIP_DIST0 ||
          var->data.location == VARYING_SLOT_CLIP_DIST1)
         out_clip++;
      else
         out_vars++;
   }
   CHECK(in_vars == 1u + key->num_varyings);
   CHECK(out_vars == 1u + key->num_varyings);
   CHECK((in_clip != 0u) == (clip_vectors != 0u));
   CHECK((out_clip != 0u) == (clip_vectors != 0u));

   /* c. panfrost v10 的几何着色器编译。 */
   char detail[512];
   detail[0] = 0;
   const bool compiled = gs_chain_compiles(nir, detail, sizeof(detail));
   printf("%s: key=0x%08x prim_vertices=%u varyings=%u clip=0x%02x %s\n", name,
          WrapGsKeyHash(key), vertices, (unsigned)key->num_varyings,
          (unsigned)key->clip_plane_mask, detail);
   CHECK(compiled);

   ralloc_free(nir);
   ureg_free_tokens(tokens);
}

int
main(void)
{
   /* tgsi_to_nir 建变量类型要用 glsl 类型缓存。 */
   glsl_type_singleton_init_or_ref();
   init_screen();
   /* panfrost 的屏报 tgsi_texcoord [参考: src/gallium/drivers/panfrost/
    * pan_screen.c 的 panfrost_init_screen_caps]，前端据此把第 0～7 组纹理坐标
    * 声明成 TEXCOORD 语义。 */
   ((struct pipe_caps *)&g_screen.caps)->tgsi_texcoord = true;

   static float values[MAX_VERTS][WRAP_GS_MAX_VARYINGS][4];

   /* 1. 探针环绕相的三角形。 */
   {
      WrapGsKey key;
      WrapGsKeyInit(&key, WRAP_PRIM_TRIANGLE, 0u);
      CHECK(WrapGsKeyAddVarying(&key, TGSI_SEMANTIC_COLOR, 0u, 0u));
      CHECK(WrapGsKeyAddVarying(&key, TGSI_SEMANTIC_TEXCOORD, 0u, 0x1u));

      memset(values, 0, sizeof(values));
      const float u[3] = { 0.8f, 0.8f, 0.2f };
      for (unsigned v = 0; v < 3; ++v) {
         const float color[4] = { 1.0f, 0.5f, 0.25f, 1.0f };
         memcpy(values[v][0], color, sizeof(color));
         values[v][1][0] = u[v];
         values[v][1][1] = 0.5f;
         values[v][1][3] = 1.0f;
      }
      CheckKey("probe-triangle", &key, values);

      /* NVIDIA 实测：右侧顶点的 u 从 0.2 变成 1.2，其余不变。CheckKey 已与
       * 参考换算对照，这里把参考换算对这组输入的结果再写明一次。 */
      float ref[3][4] = { { 0.8f, 0.5f, 0.0f, 1.0f },
                          { 0.8f, 0.5f, 0.0f, 1.0f },
                          { 0.2f, 0.5f, 0.0f, 1.0f } };
      WrapReference(ref, 3, 0x1u);
      CHECK(ref[0][0] == 0.8f && ref[1][0] == 0.8f && Near(ref[2][0], 1.2f));
   }

   /* 2. 线段，两组纹理坐标、雾与两组裁剪距离。 */
   {
      WrapGsKey key;
      WrapGsKeyInit(&key, WRAP_PRIM_LINE, 0x21u);
      CHECK(WrapGsKeyAddVarying(&key, TGSI_SEMANTIC_TEXCOORD, 0u, 0x3u));
      CHECK(WrapGsKeyAddVarying(&key, TGSI_SEMANTIC_GENERIC, 8u, 0x8u));
      CHECK(WrapGsKeyAddVarying(&key, TGSI_SEMANTIC_GENERIC, 16u, 0u));

      memset(values, 0, sizeof(values));
      const float a[4] = { 0.875f, 0.125f, 0.875f, 0.125f };
      const float b[4] = { 0.125f, 0.875f, 0.125f, 0.875f };
      for (unsigned i = 0; i < 3; ++i) {
         memcpy(values[0][i], a, sizeof(a));
         memcpy(values[1][i], b, sizeof(b));
      }
      CheckKey("line-two-texcoords-fog-clip", &key, values);
   }

   /* 3. 三角形，五种掩码与边界取值。 */
   {
      WrapGsKey key;
      WrapGsKeyInit(&key, WRAP_PRIM_TRIANGLE, 0u);
      const unsigned masks[5] = { 0x1u, 0x2u, 0x4u, 0x8u, 0xfu };
      for (unsigned i = 0; i < 5; ++i)
         CHECK(WrapGsKeyAddVarying(&key, TGSI_SEMANTIC_TEXCOORD, i, masks[i]));

      memset(values, 0, sizeof(values));
      /* 分量 x：差恰为 0.5 与 -0.5（不改）；y：刚过 0.5 与 -0.5；
       * z：-0.9 对 0.9；w：差在 0.5 以内。 */
      const float v0[4] = { 0.25f, 0.5f, -0.9f, 0.5f };
      const float v1[4] = { 0.75f, 1.125f, 0.9f, 0.75f };
      const float v2[4] = { -0.25f, -0.125f, -0.9f, 0.125f };
      for (unsigned i = 0; i < 5; ++i) {
         memcpy(values[0][i], v0, sizeof(v0));
         memcpy(values[1][i], v1, sizeof(v1));
         memcpy(values[2][i], v2, sizeof(v2));
      }
      CheckKey("triangle-masks-boundaries", &key, values);

      float ref[3][4];
      memcpy(ref[0], v0, sizeof(v0));
      memcpy(ref[1], v1, sizeof(v1));
      memcpy(ref[2], v2, sizeof(v2));
      WrapReference(ref, 3, 0xfu);
      CHECK(ref[1][0] == 0.75f && ref[2][0] == -0.25f);
      CHECK(ref[1][1] == 0.125f && ref[2][1] == 0.875f);
      CHECK(Near(ref[1][2], -0.1f) && ref[2][2] == -0.9f);
      CHECK(ref[1][3] == 0.75f && ref[2][3] == 0.125f);
   }

   /* 4. 没有一项掩码非零：原样转发。绘制路径不会绑这样的着色器，生成器
    * 仍要给出正确的程序。 */
   {
      WrapGsKey key;
      WrapGsKeyInit(&key, WRAP_PRIM_TRIANGLE, 0x01u);
      CHECK(WrapGsKeyAddVarying(&key, TGSI_SEMANTIC_COLOR, 0u, 0u));
      CHECK(WrapGsKeyAddVarying(&key, TGSI_SEMANTIC_TEXCOORD, 0u, 0u));

      memset(values, 0, sizeof(values));
      values[0][1][0] = 0.9f;
      values[1][1][0] = 0.1f;
      values[2][1][0] = 0.1f;
      CheckKey("triangle-no-mask", &key, values);
   }

   /* 5. 图元不是线段或三角形：不生成。 */
   {
      WrapGsKey key;
      WrapGsKeyInit(&key, WRAP_PRIM_POINT, 0u);
      WrapGsKeyAddVarying(&key, TGSI_SEMANTIC_TEXCOORD, 0u, 0x1u);
      CHECK(WrapGsBuild(&key) == NULL);
      key.prim_vertices = 0;
      CHECK(WrapGsBuild(&key) == NULL);
      key.prim_vertices = 4;
      CHECK(WrapGsBuild(&key) == NULL);
   }

   glsl_type_singleton_decref();

   if (s_failures) {
      fprintf(stderr, "D3D9WrapGs_test: %d failure(s)\n", s_failures);
      return 1;
   }
   printf("D3D9WrapGs_test: OK\n");
   return 0;
}
