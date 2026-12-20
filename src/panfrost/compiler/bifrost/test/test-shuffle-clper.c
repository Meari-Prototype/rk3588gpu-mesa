/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * Valhall 上子组 shuffle 编法的单测：16 位与 32 位、常数与逐车道不同的下标、
 * 子组 16（v9、v10）与子组 8（v7，照旧降级）。
 *
 * 每个用例用 nir_builder 建一个 16 线程的计算程序：值是 lane * 3 + 1，按某种下标
 * shuffle 后写到全局内存。走 pan_preprocess_nir / pan_postprocess_nir 后先看 NIR：
 * 放过的用例仍是一条 shuffle（或 shuffle_xor），没有逐车道的循环；照旧降级的用例
 * 有循环。再用 pan_shader_compile 编出二进制，Valhall 的用例反汇编后逐条核对：
 *
 * - 常数下标 c：每个 32 位字一条 CLPER，车道操作 none、子组 16、车道号 c；
 * - lane ^ c 与掩码是常数的 shuffle_xor：每字一条 CLPER，车道操作 xor、车道号 c；
 * - (lane & ~(n - 1)) + c：每字一条 CLPER，车道操作 none、子组大小 n、车道号 c；
 * - 其他下标：每字 15 条 CLPER（xor，车道号 1～15 各一）加 15 条 CSEL。
 *
 * 16 位向量两个分量共用一个 32 位字，f16vec4 是 2 个字，32 位 vec4 是 4 个字。
 * 编译输入与 PanVK 一样把剩余的 FAU 留给常数。
 *
 * 另核 shuffle_xor(x, c) 与 shuffle(x, lane ^ c) 编出的二进制逐字节相同（两者在
 * 后端只有一份编法），c 取 3 与不小于子组大小的 19（只取低位）。
 * 文档：UMC-CC-COMP
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler/glsl_types.h"
/* nir_builder.h 有一处缩进告警，与本测无关；这里只关掉这一条。用 GCC 的写法，
 * GCC 与 clang 都认 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma GCC diagnostic pop
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/model/pan_model.h"
#include "util/u_dynarray.h"

/* 本板 Mali-G610（arch 10）、Mali-G57（arch 9）与 Mali-G52（arch 7）的 GPU 号，
 * 取 pan_model.c 的产品号 */
#define GPU_ID_V10 0xa8670005u
#define GPU_ID_V9  0x90010000u
#define GPU_ID_V7  0x72020000u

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

enum index_form {
   IDX_CONST,     /* 常数 5 */
   IDX_XOR,       /* lane ^ 3 */
   IDX_CLUSTER,   /* (lane & ~3) + 2：本车道所在 4 车道簇的第 2 个车道 */
   IDX_CLUSTER8,  /* (lane & ~7) | 5：8 车道簇的第 5 个车道 */
   IDX_REVERSE,   /* 15 - lane */
   IDX_REPEAT,    /* lane / 2 */
   IDX_CARRY,     /* (lane & ~3) + 4：加项超出被清的低位，不是簇内取数 */
   IDX_HOLE,      /* lane & ~4：清的不是低位，不是簇内取数 */
   IDX_XOR_CONST, /* shuffle_xor 掩码 1（不是通用 shuffle） */
};

enum shape {
   SHAPE_LANE,    /* 每字一条 CLPER：none、子组 16 */
   SHAPE_XOR,     /* 每字一条 CLPER：xor */
   SHAPE_CLUSTER, /* 每字一条 CLPER：none、子组 cluster */
   SHAPE_GENERIC, /* 每字 15 条 CLPER（xor）加 15 条 CSEL */
   SHAPE_LOWERED, /* 照旧降成逐车道的循环 */
};

struct shuffle_case {
   const char *name;
   unsigned gpu_id;
   unsigned bit_size;
   unsigned comps;
   enum index_form form;
   enum shape shape;
   unsigned lane;    /* LANE、XOR、CLUSTER 的车道号或掩码 */
   unsigned cluster; /* CLUSTER 的簇大小 */
   unsigned xor_c;   /* IDX_XOR 与 IDX_XOR_CONST 的常数；0 表示 IDX_XOR 用 3、
                      * IDX_XOR_CONST 用 1 */
};

/* 反汇编里数出的跨车道指令 */
struct disasm_counts {
   unsigned clper;
   unsigned clper_xor;
   unsigned clper_cluster[17]; /* 按子组修饰计数，16 表示没有修饰（子组 16） */
   unsigned csel;
   uint32_t lane_mask;         /* CLPER 车道号立即数出现过的值 */
};

static unsigned
count_loops(struct exec_list *list)
{
   unsigned n = 0;

   foreach_list_typed(nir_cf_node, node, node, list) {
      switch (node->type) {
      case nir_cf_node_if: {
         nir_if *nif = nir_cf_node_as_if(node);
         n += count_loops(&nif->then_list) + count_loops(&nif->else_list);
         break;
      }
      case nir_cf_node_loop:
         n += 1 + count_loops(&nir_cf_node_as_loop(node)->body);
         break;
      default:
         break;
      }
   }

   return n;
}

static unsigned
count_intrinsic(nir_shader *s, nir_intrinsic_op op)
{
   unsigned n = 0;

   nir_foreach_function_impl(impl, s) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_intrinsic &&
                nir_instr_as_intrinsic(instr)->intrinsic == op)
               n++;
         }
      }
   }

   return n;
}

/* 立即数在反汇编里写成"查表常数.b<字节><字节>"，例如 0x3020100.b22 是 2 */
static bool
parse_lane_imm(const char *line, unsigned *lane)
{
   const char *p = strrchr(line, ',');
   if (!p || !(p = strstr(p, "0x")))
      return false;

   char *end;
   unsigned long v = strtoul(p, &end, 16);
   if (end[0] != '.' || end[1] != 'b' || end[2] < '0' || end[2] > '3')
      return false;

   *lane = (unsigned)(v >> (8 * (end[2] - '0'))) & 0xff;
   return true;
}

static void
scan_disasm(const char *name, const struct util_dynarray *bin, unsigned gpu_id,
            struct disasm_counts *out)
{
   memset(out, 0, sizeof(*out));

   FILE *fp = tmpfile();
   CHECK(fp != NULL, "%s: tmpfile failed", name);
   if (!fp)
      return;

   pan_disassemble(fp, bin->data, bin->size, gpu_id, false);
   rewind(fp);

   char line[512];
   while (fgets(line, sizeof(line), fp)) {
      const char *p = line;
      while (*p == ' ' || *p == '\t')
         p++;

      if (strncmp(p, "CSEL", 4) == 0) {
         out->csel++;
      } else if (strncmp(p, "CLPER", 5) == 0) {
         out->clper++;
         if (strstr(p, ".xor"))
            out->clper_xor++;

         unsigned cluster = 16;
         if (strstr(p, ".subgroup2"))
            cluster = 2;
         else if (strstr(p, ".subgroup4"))
            cluster = 4;
         else if (strstr(p, ".subgroup8"))
            cluster = 8;
         out->clper_cluster[cluster]++;

         unsigned lane;
         if (parse_lane_imm(p, &lane) && lane < 32)
            out->lane_mask |= 1u << lane;
      }
   }

   fclose(fp);
}

static nir_def *
build_index(nir_builder *b, nir_def *lane, enum index_form form)
{
   switch (form) {
   case IDX_CONST:
      return nir_imm_int(b, 5);
   case IDX_CLUSTER:
      return nir_iadd_imm(b, nir_iand_imm(b, lane, ~3u), 2);
   case IDX_CLUSTER8:
      return nir_ior_imm(b, nir_iand_imm(b, lane, ~7u), 5);
   case IDX_REVERSE:
      return nir_isub(b, nir_imm_int(b, 15), lane);
   case IDX_REPEAT:
      return nir_ushr_imm(b, lane, 1);
   case IDX_CARRY:
      return nir_iadd_imm(b, nir_iand_imm(b, lane, ~3u), 4);
   case IDX_HOLE:
      return nir_iand_imm(b, lane, ~4u);
   default:
      UNREACHABLE("no index for this form");
   }
}

static nir_shader *
build_shader(const struct shuffle_case *c)
{
   const unsigned xor_c = c->xor_c ? c->xor_c
                                   : c->form == IDX_XOR_CONST ? 1 : 3;
   const unsigned arch = pan_arch(c->gpu_id);
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(arch),
      "shuffle-clper");
   b.shader->info.workgroup_size[0] = 16;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_def *lane = nir_load_subgroup_invocation(&b);
   nir_def *x = nir_iadd_imm(&b, nir_imul_imm(&b, lane, 3), 1);

   /* 每个分量取不同的值，避免被合并成一个 */
   nir_def *chan[4];
   for (unsigned i = 0; i < c->comps; ++i)
      chan[i] = nir_u2uN(&b, nir_iadd_imm(&b, x, i * 100), c->bit_size);
   nir_def *val = nir_vec(&b, chan, c->comps);

   nir_def *res;
   if (c->form == IDX_XOR_CONST)
      res = nir_shuffle_xor(&b, val, nir_imm_int(&b, xor_c));
   else if (c->form == IDX_XOR)
      res = nir_shuffle(&b, val, nir_ixor(&b, lane, nir_imm_int(&b, xor_c)));
   else
      res = nir_shuffle(&b, val, build_index(&b, lane, c->form));

   nir_def *addr = nir_iadd(&b, nir_imm_int64(&b, 0x100000),
                            nir_u2u64(&b, nir_imul_imm(&b, lane, 16)));
   nir_store_global(&b, res, addr, .write_mask = BITFIELD_MASK(c->comps),
                    .align_mul = 16);

   return b.shader;
}

static void
run_case(const struct shuffle_case *c)
{
   const unsigned words = DIV_ROUND_UP(c->bit_size * c->comps, 32);
   nir_shader *s = build_shader(c);

   pan_preprocess_nir(s, c->gpu_id);
   pan_postprocess_nir(s, c->gpu_id);

   const unsigned nir_loops = count_loops(&nir_shader_get_entrypoint(s)->body);
   const unsigned nir_shuffles = count_intrinsic(s, nir_intrinsic_shuffle) +
                                 count_intrinsic(s, nir_intrinsic_shuffle_xor);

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

   const bool valhall = pan_arch(c->gpu_id) >= 9;
   const unsigned instrs =
      valhall ? info.stats.valhall.instrs : info.stats.bifrost.instrs;
   const unsigned loops =
      valhall ? info.stats.valhall.loops : info.stats.bifrost.loops;

   /* 只反汇编 Valhall：Bifrost 的反汇编器解不了循环里跳转的 PC 相对常数（断言），
    * 照旧降级的用例只看循环数 */
   struct disasm_counts d;
   memset(&d, 0, sizeof(d));
   if (valhall)
      scan_disasm(c->name, &binary, c->gpu_id, &d);

   if (c->shape == SHAPE_LOWERED) {
      CHECK(nir_shuffles == 0 && nir_loops >= 1,
            "%s: after postprocess %u shuffle(s) and %u loop(s), want 0 and"
            " at least 1 (this case still goes through the per-lane loop)",
            c->name, nir_shuffles, nir_loops);
      CHECK(loops >= 1, "%s: compiled with %u loop(s), want at least 1",
            c->name, loops);
   } else {
      CHECK(nir_shuffles == 1 && nir_loops == 0,
            "%s: after postprocess %u shuffle(s) and %u loop(s), want 1 and 0"
            " (the filter must keep the op for the backend)",
            c->name, nir_shuffles, nir_loops);
      CHECK(loops == 0, "%s: compiled with %u loop(s), want 0", c->name,
            loops);
   }

   switch (c->shape) {
   case SHAPE_LANE:
   case SHAPE_XOR:
   case SHAPE_CLUSTER: {
      const unsigned cluster = c->shape == SHAPE_CLUSTER ? c->cluster : 16;
      const unsigned xors = c->shape == SHAPE_XOR ? words : 0;
      CHECK(d.clper == words && d.csel == 0,
            "%s: %u CLPER and %u CSEL, want %u and 0 (one CLPER per 32-bit"
            " word)",
            c->name, d.clper, d.csel, words);
      CHECK(d.clper_xor == xors && d.clper_cluster[cluster] == words,
            "%s: %u xor CLPER and %u CLPER over %u-lane clusters, want %u"
            " and %u",
            c->name, d.clper_xor, d.clper_cluster[cluster], cluster, xors,
            words);
      CHECK(d.lane_mask == (1u << c->lane),
            "%s: CLPER lane immediates 0x%x, want only %u", c->name,
            d.lane_mask, c->lane);
      break;
   }
   case SHAPE_GENERIC:
      CHECK(d.clper == 15 * words && d.clper_xor == 15 * words &&
               d.clper_cluster[16] == 15 * words,
            "%s: %u CLPER (%u xor, %u over 16 lanes), want %u, all xor over"
            " 16 lanes",
            c->name, d.clper, d.clper_xor, d.clper_cluster[16], 15 * words);
      CHECK(d.csel == 15 * words, "%s: %u CSEL, want %u", c->name, d.csel,
            15 * words);
      CHECK(d.lane_mask == 0xfffe,
            "%s: CLPER lane immediates 0x%x, want each of 1..15 (0xfffe)",
            c->name, d.lane_mask);
      break;
   default:
      break;
   }

   printf("bifrost_shuffle: %-30s words=%u instrs=%u loops=%u clper=%u "
          "(xor %u) csel=%u lanes=0x%04x nir_shuffles=%u nir_loops=%u\n",
          c->name, words, instrs, loops, d.clper, d.clper_xor, d.csel,
          d.lane_mask, nir_shuffles, nir_loops);

   util_dynarray_fini(&binary);
   ralloc_free(s);
}

/* 按 c 建程序、走前后处理并编译，二进制写进 *binary（调用方释放） */
static void
compile_case(const struct shuffle_case *c, struct util_dynarray *binary)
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

   struct pan_shader_info info;
   memset(&info, 0, sizeof(info));
   util_dynarray_init(binary, NULL);
   pan_shader_compile(s, &inputs, binary, &info);
   ralloc_free(s);
}

/* shuffle_xor(x, c) 与 shuffle(x, lane ^ c)：二进制逐字节相同 */
static void
check_xor_forms_match(unsigned gpu_id, unsigned bit_size, unsigned comps,
                      unsigned xor_c)
{
   const struct shuffle_case generic = {
      "shuffle(lane ^ c)", gpu_id, bit_size, comps, IDX_XOR, SHAPE_XOR, 0, 0,
      xor_c,
   };
   const struct shuffle_case intrinsic = {
      "shuffle_xor(c)", gpu_id, bit_size, comps, IDX_XOR_CONST, SHAPE_XOR, 0,
      0, xor_c,
   };
   struct util_dynarray a, b;

   compile_case(&generic, &a);
   compile_case(&intrinsic, &b);

   CHECK(a.size > 0 && a.size == b.size &&
            memcmp(a.data, b.data, a.size) == 0,
         "gpu 0x%x u%u x%u c=%u: shuffle(lane ^ c) is %u bytes, shuffle_xor(c) "
         "is %u bytes, want identical binaries",
         gpu_id, bit_size, comps, xor_c, a.size, b.size);

   printf("bifrost_shuffle: xor forms gpu 0x%x u%u x%u c=%u: %u bytes %s\n",
          gpu_id, bit_size, comps, xor_c, a.size,
          a.size == b.size && memcmp(a.data, b.data, a.size) == 0 ? "match"
                                                                   : "differ");

   util_dynarray_fini(&a);
   util_dynarray_fini(&b);
}

static const struct shuffle_case cases[] = {
   /* 子组 16（v10，本板）：四种下标形态 */
   {"v10 u32 const 5", GPU_ID_V10, 32, 1, IDX_CONST, SHAPE_LANE, 5, 0},
   {"v10 u32 lane ^ 3", GPU_ID_V10, 32, 1, IDX_XOR, SHAPE_XOR, 3, 0},
   {"v10 u32 (lane & ~3) + 2", GPU_ID_V10, 32, 1, IDX_CLUSTER, SHAPE_CLUSTER, 2, 4},
   {"v10 u32 (lane & ~7) | 5", GPU_ID_V10, 32, 1, IDX_CLUSTER8, SHAPE_CLUSTER, 5, 8},
   {"v10 u32 15 - lane", GPU_ID_V10, 32, 1, IDX_REVERSE, SHAPE_GENERIC, 0, 0},
   {"v10 u32 lane / 2", GPU_ID_V10, 32, 1, IDX_REPEAT, SHAPE_GENERIC, 0, 0},
   /* 形似簇内取数而不是的，必须走通用编法 */
   {"v10 u32 (lane & ~3) + 4", GPU_ID_V10, 32, 1, IDX_CARRY, SHAPE_GENERIC, 0, 0},
   {"v10 u32 lane & ~4", GPU_ID_V10, 32, 1, IDX_HOLE, SHAPE_GENERIC, 0, 0},
   /* 16 位：标量占一个字，向量两个分量一个字 */
   {"v10 u16 const 5", GPU_ID_V10, 16, 1, IDX_CONST, SHAPE_LANE, 5, 0},
   {"v10 u16 15 - lane", GPU_ID_V10, 16, 1, IDX_REVERSE, SHAPE_GENERIC, 0, 0},
   {"v10 u16vec4 (lane & ~3) + 2", GPU_ID_V10, 16, 4, IDX_CLUSTER, SHAPE_CLUSTER, 2, 4},
   {"v10 u16vec4 15 - lane", GPU_ID_V10, 16, 4, IDX_REVERSE, SHAPE_GENERIC, 0, 0},
   {"v10 u16vec3 lane / 2", GPU_ID_V10, 16, 3, IDX_REPEAT, SHAPE_GENERIC, 0, 0},
   {"v10 u16vec2 shuffle_xor 1", GPU_ID_V10, 16, 2, IDX_XOR_CONST, SHAPE_XOR, 1, 0},
   /* 32 位向量：每个分量一个字 */
   {"v10 u32vec4 15 - lane", GPU_ID_V10, 32, 4, IDX_REVERSE, SHAPE_GENERIC, 0, 0},
   {"v10 u32vec2 const 5", GPU_ID_V10, 32, 2, IDX_CONST, SHAPE_LANE, 5, 0},
   /* 子组 16（v9）同样放过 */
   {"v9 u32 15 - lane", GPU_ID_V9, 32, 1, IDX_REVERSE, SHAPE_GENERIC, 0, 0},
   {"v9 u16vec4 (lane & ~3) + 2", GPU_ID_V9, 16, 4, IDX_CLUSTER, SHAPE_CLUSTER, 2, 4},
   /* 照旧降级：8 位，以及子组 8 的 Bifrost */
   {"v10 u8 15 - lane", GPU_ID_V10, 8, 1, IDX_REVERSE, SHAPE_LOWERED, 0, 0},
   {"v7 u32 15 - lane", GPU_ID_V7, 32, 1, IDX_REVERSE, SHAPE_LOWERED, 0, 0},
};

int
main(void)
{
   /* 断言中止时已检查的用例仍要显示出来 */
   setvbuf(stdout, NULL, _IONBF, 0);
   glsl_type_singleton_init_or_ref();

   CHECK(pan_subgroup_size(10) == 16 && pan_subgroup_size(9) == 16 &&
            pan_subgroup_size(7) == 8,
         "subgroup sizes %u/%u/%u, want 16/16/8", pan_subgroup_size(10),
         pan_subgroup_size(9), pan_subgroup_size(7));

   for (unsigned i = 0; i < ARRAY_SIZE(cases); ++i)
      run_case(&cases[i]);

   static const unsigned xor_gpus[] = {GPU_ID_V10, GPU_ID_V9};
   static const unsigned xor_shapes[][2] = {{32, 1}, {32, 4}, {16, 2}, {16, 4}};
   static const unsigned xor_consts[] = {3, 19};

   for (unsigned g = 0; g < ARRAY_SIZE(xor_gpus); ++g) {
      for (unsigned t = 0; t < ARRAY_SIZE(xor_shapes); ++t) {
         for (unsigned k = 0; k < ARRAY_SIZE(xor_consts); ++k)
            check_xor_forms_match(xor_gpus[g], xor_shapes[t][0],
                                  xor_shapes[t][1], xor_consts[k]);
      }
   }

   glsl_type_singleton_decref();

   if (failures) {
      printf("bifrost_shuffle: %d check(s) failed\n", failures);
      return 1;
   }

   printf("bifrost_shuffle: all checks passed\n");
   return 0;
}
