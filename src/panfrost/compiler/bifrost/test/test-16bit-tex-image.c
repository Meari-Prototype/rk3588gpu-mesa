/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 纹理与图像结果的 16 位折叠（bifrost_compile.c 的 bi_opt_16bit_tex_image）的
 * 单测。
 *
 * 每个用例用 nir_builder 建一个计算程序，走 pan_preprocess_nir、
 * pan_postprocess_nir 与 pan_shader_compile，反汇编后核对：
 *
 * - 纹理指令 TEX_SINGLE 的结果宽度（.16 或 .32）；
 * - 图像读 LD_TEX 与图像写 ST_CVT 的寄存器格式（.f16、.f32、.u32、.u16、.auto）；
 * - 16 位与 32 位浮点之间的转换指令（F32_TO_F16、V2F32_TO_V2F16、F16_TO_F32）
 *   的条数。
 *
 * 折叠的用例：结果只转成 16 位浮点的采样与图像读，16 位浮点或 16 位无符号整数
 * 扩宽后写图像。不折叠的用例：结果同时有 32 位用途、第 9 代、着色器规定了 16 位
 * 舍入方式、显式 f2f16_rtz、整数结果转 16 位。
 *
 * 同一套编译与反汇编另核对 Valhall 的采样器偏置：带梯度的采样（txd）求梯度描述
 * 的 TEX_GRADIENT 与 LOD 查询的 TEX_GRADIENT 都不置 lod_bias_disable，偏置由
 * TEX_GRADIENT 加进 LOD（bifrost_compile.c 的 bi_emit_tex_valhall）。
 * 文档：UMC-CC-COMP
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/shader_enums.h"
/* nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条。用 GCC 的写法，
 * GCC 与 clang 都认 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma GCC diagnostic pop
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/model/pan_model.h"
#include "util/u_dynarray.h"

/* 开发板实测的 Mali-G610 GPU 号（第 10 代）与 Mali-G57（第 9 代），取
 * pan_model.c 的产品号 */
#define GPU_ID_V10 0xa8670005u
#define GPU_ID_V9  0x90010000u

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

enum program {
   PROG_TEX_F2F16,       /* txl 的结果 f2f16 后自乘，写 16 位 */
   PROG_TEX_F2F16_RTZ,   /* 同上，转换是显式 f2f16_rtz */
   PROG_TEX_MIXED,       /* txl 的结果既写 32 位，又 f2f16 后写 16 位 */
   PROG_IMAGE_F16,       /* 图像读 f2f16、加 1，f2f32 后写图像 */
   PROG_IMAGE_U2U16,     /* 32 位无符号图像读 u2u16 后写 16 位 */
   PROG_IMAGE_STORE_U16, /* 16 位无符号数 u2u32 后写图像 */
   PROG_TXD,             /* 带梯度的采样 txd，结果写 32 位 */
   PROG_LOD,             /* LOD 查询 nir_texop_lod，两个分量都写出 */
};

struct fold_case {
   const char *name;
   unsigned gpu_id;
   enum program prog;
   unsigned exec_mode; /* float_controls_execution_mode */

   /* 期望值 */
   unsigned tex_bits;     /* TEX_SINGLE 的结果宽度；0 表示没有纹理指令 */
   const char *ld_fmt;    /* LD_TEX 的寄存器格式；NULL 表示没有图像读 */
   const char *st_fmt;    /* ST_CVT 的寄存器格式；NULL 表示没有图像写 */
   bool want_f32_to_f16;  /* 是否仍有 32 位转 16 位浮点的指令 */
   bool want_f16_to_f32;  /* 是否仍有 16 位转 32 位浮点的指令 */
   unsigned tex_gradient; /* TEX_GRADIENT 的条数 */
};

/* 反汇编里数出的指令 */
struct disasm_scan {
   unsigned tex;
   unsigned tex16, tex32;
   unsigned ld_tex;
   char ld_fmt[8];
   unsigned st_cvt;
   char st_fmt[8];
   unsigned f32_to_f16; /* F32_TO_F16 与 V2F32_TO_V2F16 */
   unsigned f16_to_f32;
   unsigned tex_gradient;          /* TEX_GRADIENT 的条数 */
   unsigned tex_gradient_bias_off; /* 其中置 lod_bias_disable 的条数 */
};

/* 指令名后的修饰里找第一个是寄存器格式的一段，写进 out */
static void
find_regfmt(const char *p, char *out, size_t size)
{
   static const char *const fmts[] = {".f16", ".f32", ".u16", ".u32",
                                      ".s16", ".s32", ".auto"};
   const char *end = strchr(p, ' ');
   size_t len = end ? (size_t)(end - p) : strlen(p);

   for (unsigned i = 0; i < ARRAY_SIZE(fmts); ++i) {
      const size_t n = strlen(fmts[i]);
      for (const char *q = p; q + n <= p + len; ++q) {
         if (strncmp(q, fmts[i], n) == 0 && (q[n] == '.' || q[n] == ' ')) {
            snprintf(out, size, "%s", fmts[i] + 1);
            return;
         }
      }
   }
   snprintf(out, size, "?");
}

static void
scan_disasm(const char *name, const struct util_dynarray *bin, unsigned gpu_id,
            struct disasm_scan *out)
{
   memset(out, 0, sizeof(*out));

   FILE *fp = tmpfile();
   CHECK(fp != NULL, "%s: tmpfile failed", name);
   if (!fp)
      return;

   /* 详细模式在每条指令前打出它的 8 个字节（低字节在前），TEX_GRADIENT 的修饰
    * 位从这里取 */
   pan_disassemble(fp, bin->data, bin->size, gpu_id, true);
   rewind(fp);

   char line[512];
   while (fgets(line, sizeof(line), fp)) {
      const char *p = line;
      while (*p == ' ' || *p == '\t')
         p++;

      uint64_t word = 0;
      unsigned bytes[8];
      int consumed = 0;
      if (sscanf(p, "%2x %2x %2x %2x %2x %2x %2x %2x%n", &bytes[0], &bytes[1],
                 &bytes[2], &bytes[3], &bytes[4], &bytes[5], &bytes[6],
                 &bytes[7], &consumed) == 8) {
         for (unsigned j = 0; j < 8; ++j)
            word |= (uint64_t)bytes[j] << (j * 8);
         p += consumed;
         while (*p == ' ' || *p == '\t')
            p++;
      }

      if (strncmp(p, "TEX_SINGLE", 10) == 0) {
         out->tex++;
         const char *end = strchr(p, ' ');
         const size_t len = end ? (size_t)(end - p) : strlen(p);
         /* 结果宽度是修饰里单独的一段 .16 或 .32 */
         for (const char *q = p; q + 4 <= p + len; ++q) {
            if (strncmp(q, ".16.", 4) == 0)
               out->tex16++;
            else if (strncmp(q, ".32.", 4) == 0)
               out->tex32++;
         }
      } else if (strncmp(p, "LD_TEX", 6) == 0) {
         out->ld_tex++;
         find_regfmt(p, out->ld_fmt, sizeof(out->ld_fmt));
      } else if (strncmp(p, "ST_CVT", 6) == 0) {
         out->st_cvt++;
         find_regfmt(p, out->st_fmt, sizeof(out->st_fmt));
      } else if (strncmp(p, "F32_TO_F16", 10) == 0 ||
                 strncmp(p, "V2F32_TO_V2F16", 14) == 0) {
         out->f32_to_f16++;
      } else if (strncmp(p, "F16_TO_F32", 10) == 0) {
         out->f16_to_f32++;
      } else if (strncmp(p, "TEX_GRADIENT", 12) == 0) {
         out->tex_gradient++;
         /* 反汇编把 lod_bias_disable（位 13）与 lod_clamp_disable（位 14）都
          * 打成 .lod_mode，分不出来，所以直接看指令字的位 13（va_pack.c） */
         if (word & (1ull << 13))
            out->tex_gradient_bias_off++;
      }
   }

   fclose(fp);
}

/* 描述符降低之后的形状：纹理与采样器用立即数下标，第 0 张表第 0 项 */
static nir_def *
build_txl(nir_builder *b, nir_def *coord)
{
   nir_tex_instr *tex = nir_tex_instr_create(b->shader, 2);
   tex->op = nir_texop_txl;
   tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
   tex->dest_type = nir_type_float32;
   tex->coord_components = 2;
   tex->texture_index = 0;
   tex->sampler_index = 0;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, coord);
   tex->src[1] = nir_tex_src_for_ssa(nir_tex_src_lod, nir_imm_float(b, 0.0f));
   nir_def_init(&tex->instr, &tex->def, 4, 32);
   nir_builder_instr_insert(b, &tex->instr);
   return &tex->def;
}

/* 带梯度的采样。梯度取开发板上 sm68_cmp_sampler_bias 一项的 1/64（64x64 纹理
 * 上每个像素一个纹素，LOD 0） */
static nir_def *
build_txd(nir_builder *b, nir_def *coord)
{
   nir_tex_instr *tex = nir_tex_instr_create(b->shader, 3);
   tex->op = nir_texop_txd;
   tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
   tex->dest_type = nir_type_float32;
   tex->coord_components = 2;
   tex->texture_index = 0;
   tex->sampler_index = 0;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, coord);
   tex->src[1] = nir_tex_src_for_ssa(nir_tex_src_ddx,
                                     nir_imm_vec2(b, 1.0f / 64, 0.0f));
   tex->src[2] = nir_tex_src_for_ssa(nir_tex_src_ddy,
                                     nir_imm_vec2(b, 0.0f, 1.0f / 64));
   nir_def_init(&tex->instr, &tex->def, 4, 32);
   nir_builder_instr_insert(b, &tex->instr);
   return &tex->def;
}

/* LOD 查询：分量 0 是钳位、取整后的 LOD，分量 1 是不钳位的 LOD */
static nir_def *
build_lod(nir_builder *b, nir_def *coord)
{
   nir_tex_instr *tex = nir_tex_instr_create(b->shader, 1);
   tex->op = nir_texop_lod;
   tex->sampler_dim = GLSL_SAMPLER_DIM_2D;
   tex->dest_type = nir_type_float32;
   tex->coord_components = 2;
   tex->texture_index = 0;
   tex->sampler_index = 0;
   tex->src[0] = nir_tex_src_for_ssa(nir_tex_src_coord, coord);
   nir_def_init(&tex->instr, &tex->def, 2, 32);
   nir_builder_instr_insert(b, &tex->instr);
   return &tex->def;
}

static nir_def *
image_coord(nir_builder *b)
{
   nir_def *id = nir_load_local_invocation_id(b);
   return nir_vec4(b, nir_channel(b, id, 0), nir_channel(b, id, 1),
                   nir_imm_int(b, 0), nir_imm_int(b, 0));
}

static nir_shader *
build_shader(const struct fold_case *c)
{
   const unsigned arch = pan_arch(c->gpu_id);
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(arch),
      "16bit-tex-image");
   b.shader->info.workgroup_size[0] = 4;
   b.shader->info.workgroup_size[1] = 4;
   b.shader->info.workgroup_size[2] = 1;
   b.shader->info.float_controls_execution_mode = c->exec_mode;

   nir_def *in_addr = nir_imm_int64(&b, 0x100000);
   nir_def *out_addr = nir_imm_int64(&b, 0x200000);
   nir_def *out32_addr = nir_imm_int64(&b, 0x300000);
   nir_def *handle = nir_imm_int(&b, 0);

   switch (c->prog) {
   case PROG_TEX_F2F16:
   case PROG_TEX_F2F16_RTZ:
   case PROG_TEX_MIXED: {
      nir_def *coord = nir_load_global(&b, 2, 32, in_addr, .align_mul = 8);
      nir_def *t = build_txl(&b, coord);
      nir_def *h = c->prog == PROG_TEX_F2F16_RTZ ? nir_f2f16_rtz(&b, t)
                                                 : nir_f2f16(&b, t);
      nir_store_global(&b, nir_fmul(&b, h, h), out_addr, .align_mul = 8,
                       .write_mask = 0xf);
      if (c->prog == PROG_TEX_MIXED)
         nir_store_global(&b, t, out32_addr, .align_mul = 16,
                          .write_mask = 0xf);
      break;
   }
   case PROG_IMAGE_F16: {
      nir_def *coord = image_coord(&b);
      nir_def *v = nir_image_load(&b, 4, 32, handle, coord, nir_imm_int(&b, 0),
                                  nir_imm_int(&b, 0),
                                  .image_dim = GLSL_SAMPLER_DIM_2D,
                                  .dest_type = nir_type_float32);
      nir_def *h = nir_fadd_imm(&b, nir_f2f16(&b, v), 1.0);
      nir_image_store(&b, handle, coord, nir_imm_int(&b, 0), nir_f2f32(&b, h),
                      nir_imm_int(&b, 0), .image_dim = GLSL_SAMPLER_DIM_2D,
                      .src_type = nir_type_float32);
      break;
   }
   case PROG_IMAGE_U2U16: {
      nir_def *coord = image_coord(&b);
      nir_def *v = nir_image_load(&b, 4, 32, handle, coord, nir_imm_int(&b, 0),
                                  nir_imm_int(&b, 0),
                                  .image_dim = GLSL_SAMPLER_DIM_2D,
                                  .dest_type = nir_type_uint32);
      nir_store_global(&b, nir_u2u16(&b, v), out_addr, .align_mul = 8,
                       .write_mask = 0xf);
      break;
   }
   case PROG_IMAGE_STORE_U16: {
      nir_def *coord = image_coord(&b);
      nir_def *v = nir_load_global(&b, 4, 16, in_addr, .align_mul = 8);
      nir_image_store(&b, handle, coord, nir_imm_int(&b, 0), nir_u2u32(&b, v),
                      nir_imm_int(&b, 0), .image_dim = GLSL_SAMPLER_DIM_2D,
                      .src_type = nir_type_uint32);
      break;
   }
   case PROG_TXD:
   case PROG_LOD: {
      nir_def *coord = nir_load_global(&b, 2, 32, in_addr, .align_mul = 8);
      nir_def *t = c->prog == PROG_TXD ? build_txd(&b, coord)
                                       : build_lod(&b, coord);
      nir_store_global(&b, t, out32_addr, .align_mul = 16,
                       .write_mask = BITFIELD_MASK(t->num_components));
      break;
   }
   }

   return b.shader;
}

static void
run_case(const struct fold_case *c)
{
   nir_shader *s = build_shader(c);

   pan_preprocess_nir(s, c->gpu_id);
   pan_postprocess_nir(s, c->gpu_id);

   uint32_t fau_values[128];
   struct pan_compile_inputs inputs = {
      .gpu_id = c->gpu_id,
      .gpu_variant = 0,
   };
   inputs.fau_consts.max_amount = 64;
   inputs.fau_consts.offset = 0;
   inputs.fau_consts.values = fau_values;

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   pan_shader_compile(s, &inputs, &binary, &info);
   CHECK(binary.size > 0, "%s: empty binary", c->name);

   struct disasm_scan d;
   scan_disasm(c->name, &binary, c->gpu_id, &d);

   if (c->tex_bits) {
      CHECK(d.tex == 1, "%s: %u TEX_SINGLE, want 1", c->name, d.tex);
      const unsigned got = d.tex16 ? 16 : d.tex32 ? 32 : 0;
      CHECK(got == c->tex_bits, "%s: TEX_SINGLE result width %u, want %u",
            c->name, got, c->tex_bits);
   } else {
      CHECK(d.tex == 0, "%s: %u TEX_SINGLE, want 0", c->name, d.tex);
   }

   if (c->ld_fmt) {
      CHECK(d.ld_tex == 1 && strcmp(d.ld_fmt, c->ld_fmt) == 0,
            "%s: %u LD_TEX with register format %s, want 1 with %s", c->name,
            d.ld_tex, d.ld_tex ? d.ld_fmt : "-", c->ld_fmt);
   } else {
      CHECK(d.ld_tex == 0, "%s: %u LD_TEX, want 0", c->name, d.ld_tex);
   }

   if (c->st_fmt) {
      CHECK(d.st_cvt == 1 && strcmp(d.st_fmt, c->st_fmt) == 0,
            "%s: %u ST_CVT with register format %s, want 1 with %s", c->name,
            d.st_cvt, d.st_cvt ? d.st_fmt : "-", c->st_fmt);
   } else {
      CHECK(d.st_cvt == 0, "%s: %u ST_CVT, want 0", c->name, d.st_cvt);
   }

   CHECK((d.f32_to_f16 > 0) == c->want_f32_to_f16,
         "%s: %u f32->f16 conversion(s), want %s", c->name, d.f32_to_f16,
         c->want_f32_to_f16 ? "some" : "none");
   CHECK((d.f16_to_f32 > 0) == c->want_f16_to_f32,
         "%s: %u f16->f32 conversion(s), want %s", c->name, d.f16_to_f32,
         c->want_f16_to_f32 ? "some" : "none");

   /* 梯度描述与 LOD 查询都要加采样器偏置，任何一条 TEX_GRADIENT 都不置
    * lod_bias_disable（bifrost_compile.c 的 bi_emit_tex_valhall） */
   CHECK(d.tex_gradient == c->tex_gradient,
         "%s: %u TEX_GRADIENT, want %u", c->name, d.tex_gradient,
         c->tex_gradient);
   CHECK(d.tex_gradient_bias_off == 0,
         "%s: %u TEX_GRADIENT with lod_bias_disable, want 0", c->name,
         d.tex_gradient_bias_off);

   printf("bifrost_16bit_tex_image: %-34s tex=%u(.16 %u .32 %u) ld_tex=%u(%s) "
          "st_cvt=%u(%s) f32_to_f16=%u f16_to_f32=%u "
          "tex_gradient=%u(lod_bias_disable %u) instrs=%u\n",
          c->name, d.tex, d.tex16, d.tex32, d.ld_tex,
          d.ld_tex ? d.ld_fmt : "-", d.st_cvt, d.st_cvt ? d.st_fmt : "-",
          d.f32_to_f16, d.f16_to_f32, d.tex_gradient,
          d.tex_gradient_bias_off, info.stats.valhall.instrs);

   util_dynarray_fini(&binary);
   ralloc_free(s);
}

static const struct fold_case cases[] = {
   /* 折叠 */
   {"v10 txl f2f16 fmul", GPU_ID_V10, PROG_TEX_F2F16, 0,
    16, NULL, NULL, false, false},
   {"v10 image f2f16 / f2f32 store", GPU_ID_V10, PROG_IMAGE_F16, 0,
    0, "f16", "f16", false, false},
   {"v10 image store u2u32(u16)", GPU_ID_V10, PROG_IMAGE_STORE_U16, 0,
    0, NULL, "u16", false, false},
   /* 不折叠：结果另有 32 位用途 */
   {"v10 txl f2f16 + 32-bit use", GPU_ID_V10, PROG_TEX_MIXED, 0,
    32, NULL, NULL, true, false},
   /* 不折叠：第 9 代 */
   {"v9 txl f2f16 fmul", GPU_ID_V9, PROG_TEX_F2F16, 0,
    32, NULL, NULL, true, false},
   {"v9 image f2f16 / f2f32 store", GPU_ID_V9, PROG_IMAGE_F16, 0,
    0, "f32", "auto", true, true},
   /* 不折叠：着色器规定了 16 位舍入方式，或转换显式规定舍入方式 */
   {"v10 txl f2f16 RTE fp16 shader", GPU_ID_V10, PROG_TEX_F2F16,
    FLOAT_CONTROLS_ROUNDING_MODE_RTE_FP16, 32, NULL, NULL, true, false},
   {"v10 txl f2f16 RTZ fp16 shader", GPU_ID_V10, PROG_TEX_F2F16,
    FLOAT_CONTROLS_ROUNDING_MODE_RTZ_FP16, 32, NULL, NULL, true, false},
   {"v10 txl f2f16_rtz", GPU_ID_V10, PROG_TEX_F2F16_RTZ, 0,
    32, NULL, NULL, true, false},
   /* 不折叠：整数结果转 16 位（硬件截断还是饱和没有资料） */
   {"v10 image u32 u2u16", GPU_ID_V10, PROG_IMAGE_U2U16, 0,
    0, "u32", NULL, false, false},
   /* 采样器偏置：带梯度的采样发一条 TEX_GRADIENT 求梯度描述，LOD 查询每个
    * 分量发一条，都不置 lod_bias_disable */
   {"v10 txd", GPU_ID_V10, PROG_TXD, 0,
    32, NULL, NULL, false, false, 1},
   {"v9 txd", GPU_ID_V9, PROG_TXD, 0,
    32, NULL, NULL, false, false, 1},
   {"v10 lod query", GPU_ID_V10, PROG_LOD, 0,
    0, NULL, NULL, false, false, 2},
};

int
main(void)
{
   /* 断言中止时已检查的用例仍要显示出来 */
   setvbuf(stdout, NULL, _IONBF, 0);
   glsl_type_singleton_init_or_ref();

   for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i)
      run_case(&cases[i]);

   glsl_type_singleton_decref();

   if (failures) {
      printf("bifrost_16bit_tex_image: %d check(s) failed\n", failures);
      return 1;
   }

   printf("bifrost_16bit_tex_image: all checks passed\n");
   return 0;
}
