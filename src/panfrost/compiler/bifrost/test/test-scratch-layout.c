/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 暂存区（scratch）大小与对齐的主机单测（pan_scratch_layout.h）。
 *
 * 该函数是 nir_lower_vars_to_scratch 的 size/align 回调，决定暂存区里每个局部变量
 * 占多少字节。暂存区落在 Valhall 的线程栈里，整块 TLS = 每线程栈（按 2 的幂进位）
 * × 每核实例数 × 核号范围，所以一个变量多占 4 倍就会让整块大 4 倍。
 *
 * 开发板这次的数是这条链的终点：llama.cpp 的
 * mul_mat_vecq（IQ1_S／IQ1_M 的 MMQ 路径，mul_mat_vec_iq1_s_q8_1_f32 一类）把
 * iq1s_grid_gpu_const[2048]（uint，自然 8 KiB）与 iq1s_grid_const[1024]（uint，
 * 自然 4 KiB）两张表放进局部变量。按 vec4 的 16 字节步长排，单是 [2048] 那张就是
 * 2048 × 16 = 32768 字节；一有溢出就进位成每线程 64 KiB 的栈，本板 19 × 2048 个
 * 实例 = 0x98000000 字节，GPU VA 堆分不出来。
 *
 * 覆盖：
 *   1. 开发板那几张表的步长：uint[2048]、uint[1024]、uvec2[1024] 按自然步长排，
 *      并且逐项与 glsl_get_vec4_size_align_bytes 的取值对照（后者是改动之前的
 *      口径，前两项要正好小 4 倍，uvec2 那一项小 2 倍）；
 *   2. 打包 TLS 的约束仍在：所有取到的元素步长都整除 16，元素的地址按步长对齐；
 *   3. 不能放宽的类型（vec3 的 12 字节、成员带 12 字节步长的结构体、64 位元素的
 *      向量）仍按 16 字节步长排，且大小不被截断；
 *   4. 变量口径（pan_scratch_size_align_bytes，pass 的 variable_size_align / 阈值）
 *      把整个变量记成不小于 16 字节的行对齐：16 字节的整块拷贝与行首对齐的访存按
 *      这一档算，数组、结构体与标量都一样；
 *   5. 端到端：真的把局部变量交给 nir_lower_vars_to_scratch（阈值口径与布局/偏移
 *      口径分开传，同 bifrost_compile.c），再从它生成的 load_scratch/store_scratch
 *      里读回元素步长、访存对齐与最深一次访存的末端。覆盖 uint[512]、uvec2[256]、
 *      float16_t[256]、float[8][3] 与含标量成员的结构体数组，外加相邻小数组之间的
 *      基址对齐（scratch_size）。
 *   6. 预先带暂存区的着色器（光追循环调度着色器按栈容量写 shader->scratch_size）：
 *      经 nir_lower_scratch_to_var 换成 uint[words] 后，再走 bifrost_preprocess_nir
 *      的两个回调（自然布局），核对数组不按 16 字节膨胀，读回的原字节偏移（4、
 *      1408）与 4 字节对齐保持原值，scratch_size 仍是原字节数。
 *   7. 打包 TLS 向量化合并的行内判定（pan_scratch_tls_vec_row_fits，mem_vectorize_cb
 *      用它）：4+4 在 offset 0/8 允许，在 offset 12 拒绝；对齐不足 16 时保守拒绝。
 * 建 NIR 着色器、跑这些 pass，不编着色器。
 */
// 文档：CMP-AI-BENCH、UMC-CC-COMP

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "panfrost/compiler/bifrost/bifrost_compile.h"
#include "panfrost/compiler/pan_scratch_layout.h"
#include "panfrost/model/pan_model.h"

static int failures;
static int checks;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      checks++;                                                                \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static void
sizes(const struct glsl_type *type, unsigned *size, unsigned *align)
{
   pan_scratch_size_align_bytes(type, size, align);
}

/* 元素口径：layout 与访存偏移用的那个回调（nir_lower_scratch.c 的
 * scratch_layout_size_align），元素步长就从它来 */
static void
elem_sizes(const struct glsl_type *type, unsigned *size, unsigned *align)
{
   pan_scratch_element_size_align_bytes(type, size, align);
}

/* 一种类型：本函数的取值与 vec4 口径的取值 */
static void
check_type(const char *name, const struct glsl_type *type, unsigned want_size,
           unsigned want_vec4_size)
{
   unsigned size = 0, align = 0;
   unsigned vec4_size = 0, vec4_align = 0;

   sizes(type, &size, &align);
   glsl_get_vec4_size_align_bytes(type, &vec4_size, &vec4_align);

   CHECK(size == want_size, "%s: size %u, want %u", name, size, want_size);
   CHECK(vec4_size == want_vec4_size, "%s: vec4 size %u, want %u", name,
         vec4_size, want_vec4_size);
   /* 变量口径（阈值的那个回调）把整变量记成不小于 16 字节的行对齐；真实布局走
    * 元素口径（自然对齐，见 test_end_to_end_layout） */
   CHECK(align >= PAN_SCRATCH_TLS_ROW, "%s: align %u is under the 16-byte row",
         name, align);

   /* 元素步长必须整除 16：元素地址按步长对齐，宽度不超过步长的访存因此不会跨行 */
   CHECK(size == 0 || (PAN_SCRATCH_TLS_ROW % MIN2(size, PAN_SCRATCH_TLS_ROW)) == 0 ||
            (size % PAN_SCRATCH_TLS_ROW) == 0,
         "%s: size %u is not a multiple of the row nor a divisor of it", name,
         size);

   printf("%-24s scratch %6u bytes (vec4 layout %6u), align %u\n", name, size,
          vec4_size, align);
}

/* 开发板这次涉及的三张表，按自然步长排 */
static void
test_board_tables(void)
{
   const struct glsl_type *u2048 = glsl_array_type(glsl_uint_type(), 2048, 0);
   const struct glsl_type *u1024 = glsl_array_type(glsl_uint_type(), 1024, 0);
   const struct glsl_type *v2_1024 = glsl_array_type(glsl_uvec2_type(), 1024, 0);

   /* iq1s_grid_gpu_const：自然 8 KiB，vec4 口径 32 KiB。32 KiB 正好卡在 2 的幂
    * 的边界上，任何一次溢出把栈顶到 64 KiB，整块 TLS 就是 0x98000000 字节 */
   check_type("uint[2048]", u2048, 2048 * 4, 2048 * 16);
   /* iq1s_grid_const：自然 4 KiB，vec4 口径 16 KiB */
   check_type("uint[1024]", u1024, 1024 * 4, 1024 * 16);
   /* iq2s_grid_const：8 字节元素，vec4 口径放大 2 倍 */
   check_type("uvec2[1024]", v2_1024, 1024 * 8, 1024 * 16);

   /* 两张 IQ1 的表一起也只占 12 KiB，进位成 16 KiB 的栈；改动之前是 48 KiB，
    * 进位成 64 KiB */
   unsigned size = 0, align = 0;

   sizes(u2048, &size, &align);
   unsigned total = size;
   sizes(u1024, &size, &align);
   total += size;

   CHECK(total == 12288, "the two IQ1 tables take %u bytes, want 12288", total);
   CHECK(total <= 16384, "the two IQ1 tables no longer fit a 16 KiB stack: %u",
         total);
}

/* 步长不能放宽、大小也不能被截断的类型 */
static void
test_conservative(void)
{
   const struct glsl_type *vec3_4 = glsl_array_type(glsl_vec_type(3), 4, 0);
   const struct glsl_type *dvec4_2 = glsl_array_type(glsl_dvec4_type(), 2, 0);
   const struct glsl_type *u8_64 = glsl_array_type(glsl_uint8_t_type(), 64, 0);
   const struct glsl_type *d_4 = glsl_array_type(glsl_double_type(), 4, 0);

   /* vec3 的 12 字节步长在行内会跨 16 字节：仍按 16 字节步长排，与改动之前相同 */
   check_type("vec3[4]", vec3_4, 4 * 16, 4 * 16);
   /* 64 位元素的向量：大小按 16 字节取整，不截断 */
   check_type("dvec4[2]", dvec4_2, 2 * 32, 2 * 32);
   /* 8 位元素：步长 1，仍整除 16 */
   check_type("uint8_t[64]", u8_64, 64, 64 * 16);
   /* 64 位标量：步长 8 */
   check_type("double[4]", d_4, 4 * 8, 4 * 16);

   /* 成员里带 12 字节步长的结构体：整份按 16 字节排 */
   const struct glsl_struct_field fields[] = {
      {.type = glsl_vec_type(3), .name = "v"},
      {.type = glsl_uint_type(), .name = "n"},
   };
   const struct glsl_type *st = glsl_struct_type(fields, 2, "s", false);
   unsigned size = 0, align = 0, vec4_size = 0, vec4_align = 0;

   sizes(st, &size, &align);
   glsl_get_vec4_size_align_bytes(st, &vec4_size, &vec4_align);
   CHECK(size == vec4_size && align >= PAN_SCRATCH_TLS_ROW,
         "struct with a vec3 member: %u/%u, want the vec4 layout %u and align "
         ">= 16",
         size, align, vec4_size);

   /* 结构体的数组跟着结构体走 */
   const struct glsl_type *st3 = glsl_array_type(st, 3, 0);

   sizes(st3, &size, &align);
   glsl_get_vec4_size_align_bytes(st3, &vec4_size, &vec4_align);
   CHECK(size == vec4_size && align >= PAN_SCRATCH_TLS_ROW,
         "struct[3]: %u/%u, want the vec4 layout %u and align >= 16", size,
         align, vec4_size);
}

/* 标量、向量本身的对齐与大小 */
static void
test_scalars(void)
{
   const struct glsl_type *types[] = {
      glsl_uint_type(), glsl_uvec2_type(), glsl_uvec4_type(),
      glsl_float_type(), glsl_double_type(), glsl_uint8_t_type(),
      glsl_uint16_t_type(),
   };
   const unsigned want[] = {4, 8, 16, 4, 8, 1, 2};

   for (unsigned i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      unsigned size = 0, align = 0;

      sizes(types[i], &size, &align);
      CHECK(size == want[i], "scalar %u: size %u, want %u", i, size, want[i]);
      CHECK(align >= PAN_SCRATCH_TLS_ROW, "scalar %u: align %u", i, align);
   }

   /* 0 大小的类型（空数组）不占地方，也不该被对齐到 16 */
   const struct glsl_type *empty = glsl_array_type(glsl_uint_type(), 0, 0);
   unsigned size = 1234, align = 0;

   sizes(empty, &size, &align);
   CHECK(size == 0, "empty array: size %u", size);
}

/*
 * 最深一次访存必须落在自己的那段暂存区里（暂存区布局的不变式；用途见 docs/ 的编译侧说明）。
 *
 * nir_lower_vars_to_scratch 的两个口径都走同一个回调：
 *   - 布局：var->data.location = ALIGN_POT(shader->scratch_size, var_align)，
 *     shader->scratch_size = location + var_size（var_size/var_align 由本文件的回调给出）；
 *   - 访存偏移：lower_load_store 里 offset = nir_build_deref_offset(deref, 回调) +
 *     var->data.location，而 nir_build_deref_offset 对数组下标用的元素步长也是本回调
 *     给的元素大小按元素对齐取整（数组那一支的 ALIGN_POT(esize, ealign)）。
 * 两处取同一个数 ⇒ 第 i 个元素的末端 (n-1) × stride + esize 一定 ≤ var_size，于是
 * shader->scratch_size（= pan_shader_info::tls_size）≥ 最深一次访存的末端。
 *
 * 这条不变式是本单第 3 条候选的判据：如果哪一处只抬了访存偏移、没抬布局（或者反过来
 * 把步长放宽到超过布局用的那一档），最深一次访存就会写到自己的段外、也就是 TLS 块外。
 * 反过来说，「每线程栈只按 1024 字节排、而某次访存到了 6144」这种情形要求
 * tls_size ≥ 6145（于是每线程栈 ≥ 8192），与 1024 矛盾——见 panvk_tls_layout 的
 * test_stack_covers_scratch。
 */
static void
test_deepest_access_fits(void)
{
   struct {
      const char *name;
      const struct glsl_type *type;
   } cases[] = {
      /* 开发板 llama.cpp mul_mat_vecq 的两张查表，与 dequant 的那张 uvec2 表 */
      {"uint[1024]  iq1s_grid_const", glsl_array_type(glsl_uint_type(), 1024, 0)},
      {"uint[2048]  iq1s_grid_gpu_const", glsl_array_type(glsl_uint_type(), 2048, 0)},
      {"uvec2[1024] dequant_iq2_s", glsl_array_type(glsl_vector_type(GLSL_TYPE_UINT, 2), 1024, 0)},
      /* 步长不能放宽的几个：vec3 的 12 字节、更宽的向量、64 位元素 */
      {"vec3[64]", glsl_array_type(glsl_vector_type(GLSL_TYPE_FLOAT, 3), 64, 0)},
      {"vec4[32]", glsl_array_type(glsl_vector_type(GLSL_TYPE_FLOAT, 4), 32, 0)},
      {"uint64_t[128]", glsl_array_type(glsl_uint64_t_type(), 128, 0)},
      {"float[1]", glsl_array_type(glsl_float_type(), 1, 0)},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const struct glsl_type *type = cases[i].type;
      const struct glsl_type *elem = glsl_get_array_element(type);
      unsigned var_size = 0, var_align = 0, esize = 0, ealign = 0;

      pan_scratch_size_align_bytes(type, &var_size, &var_align);
      /* 元素步长取元素口径——也就是 nir_build_deref_offset（type_get_array_stride）
       * 真正调的那个回调；端到端（真的生成的 load_scratch/store_scratch）见下面
       * test_end_to_end_layout */
      elem_sizes(elem, &esize, &ealign);

      const unsigned stride = ALIGN_POT(esize, ealign);
      const unsigned nelem = glsl_get_length(type);
      const unsigned deepest = (nelem - 1) * stride + esize;

      CHECK(deepest <= var_size, "%s: deepest access ends at %u, layout is %u",
            cases[i].name, deepest, var_size);
      CHECK(nelem == 0 || ALIGN_POT(esize, ealign) * nelem == var_size,
            "%s: %u x stride %u, layout is %u", cases[i].name, nelem, stride,
            var_size);

      printf("deepest: %-34s elements %4u x stride %3u, deepest end %6u of %6u\n",
             cases[i].name, nelem, stride, deepest, var_size);
   }
}

/* ---------------------------------------------------------------------------
 * 端到端：让真正的 nir_lower_vars_to_scratch 排一遍暂存区，再从生成的
 * load_scratch / store_scratch 里读回元素步长、访存对齐与最深一次访存的末端。
 *
 * 为什么只测回调不够：这个 pass 的两个入口共用一个回调（scratch_layout_size_align）——
 *   - 变量布局（nir_lower_scratch.c）：var->data.location = ALIGN_POT(
 *     shader->scratch_size, var_align)、scratch_size = location + var_size；
 *   - 访存偏移（nir_build_deref_offset → type_get_array_stride）：对**元素类型**
 *     再调一次同一个回调，元素步长 = ALIGN_POT(element_size, element_align)。
 * 一旦这个回调把元素的对齐抬到 16，元素步长就变成 16 的倍数，而变量大小仍按自然
 * 步长算：第 i 个元素的写落在 base + i × 16，越过 var_size 甚至 scratch_size。
 * 开发板 T490 的页错误（0x1fb000000 / 0x1fb000100 / 0x1fb000900）就是这一步——旧
 * 代码把 pan_scratch_size_align_bytes（含 16 抬升）同时传给两个参数，这里的调用
 * 也按那个口径传，等于把真实路径照搬过来。修后传的两个回调不同：
 * variable_size_align 仍是变量口径（只判阈值），scratch_layout_size_align 是元素
 * 自然口径（pan_scratch_element_size_align_bytes）。
 * 本节盯生成出来的指令：步长 == 元素自然步长、align_mul == 元素的自然对齐、
 * 最深一次访问的末端 ≤ nir->scratch_size。旧口径在三条上都红。
 */

enum e2e_kind {
   E2E_WHOLE,  /* 元素整体存取（标量或向量） */
   E2E_TRIPLE, /* 元素是 float[3]：再走一层常量下标，取单个分量 */
   E2E_STRUCT, /* 元素是含标量成员的结构体：走成员下标 */
};

struct e2e_case {
   const char *name;
   enum e2e_kind kind;
   const struct glsl_type *type;
};

/* 一条常量下标访问的清单项：第 k 个元素，是否走最后一层分量/成员 */
struct e2e_acc {
   unsigned k;
   bool sub_last;
};

/* 从生成的指令里读回的一条暂存区访存 */
struct e2e_obs {
   bool is_const;
   unsigned offset;    /* 常量偏移，字节 */
   unsigned width;     /* 一次访存的字节数 */
   unsigned align_mul; /* 指令上的对齐 */
};

/* 结构体成员在自然布局里的偏移（与 nir_deref.c 的 struct_type_get_field_offset
 * 同一套算法，只把回调换成内层的自然布局） */
static unsigned
e2e_struct_field_offset(const struct glsl_type *st, unsigned field)
{
   unsigned offset = 0;

   for (unsigned i = 0; i <= field; i++) {
      unsigned size = 0, align = 0;

      pan_scratch_type_size_align(glsl_get_struct_field(st, i), &size, &align);
      offset = ALIGN_POT(offset, align);
      if (i < field)
         offset += size;
   }

   return offset;
}

/* 分量/成员两种下标都用 0 或"最后一层"两档 */
static unsigned
e2e_sub_index(enum e2e_kind kind, bool sub_last)
{
   if (kind == E2E_TRIPLE)
      return sub_last ? 2 : 0;
   if (kind == E2E_STRUCT)
      return sub_last ? 1 : 0;
   return 0;
}

static nir_def *
e2e_value(nir_builder *b, const struct glsl_type *type)
{
   if (glsl_type_is_vector(type)) {
      nir_def *comps[NIR_MAX_VEC_COMPONENTS];

      for (unsigned i = 0; i < glsl_get_components(type); i++)
         comps[i] = nir_imm_int(b, 1 + i);

      return nir_vec(b, comps, glsl_get_components(type));
   }

   /* float16_t 是 GLSL_TYPE_FLOAT16，不是 GLSL_TYPE_FLOAT：按位宽分两支，
    * 否则落进下面的整数分支，store 成了 32 位的值（访存宽度对不上） */
   if (glsl_get_base_type(type) == GLSL_TYPE_FLOAT16 ||
       (glsl_get_base_type(type) == GLSL_TYPE_FLOAT &&
        glsl_get_bit_size(type) == 16))
      return nir_imm_float16(b, 1.5f);

   if (glsl_get_base_type(type) == GLSL_TYPE_FLOAT)
      return nir_imm_float(b, 1.5f);

   return nir_imm_int(b, 0x5a5a);
}

static nir_deref_instr *
e2e_deref(nir_builder *b, nir_variable *var, nir_def *index,
          enum e2e_kind kind, bool sub_last)
{
   nir_deref_instr *deref =
      nir_build_deref_array(b, nir_build_deref_var(b, var), index);

   switch (kind) {
   case E2E_TRIPLE:
      return nir_build_deref_array_imm(b, deref,
                                       e2e_sub_index(kind, sub_last));
   case E2E_STRUCT:
      return nir_build_deref_struct(b, deref, e2e_sub_index(kind, sub_last));
   case E2E_WHOLE:
      return deref;
   }

   return deref;
}

static void
e2e_store_and_load(nir_builder *b, nir_variable *var, nir_def *index,
                   enum e2e_kind kind, bool sub_last)
{
   nir_deref_instr *deref = e2e_deref(b, var, index, kind, sub_last);
   const unsigned mask = nir_component_mask(glsl_get_components(deref->type));

   nir_store_deref(b, deref, e2e_value(b, deref->type), mask);
   deref = e2e_deref(b, var, index, kind, sub_last);
   nir_load_deref(b, deref);
}

static void
run_e2e_case(const struct e2e_case *c)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL,
                                                  "scratch-%s", c->name);
   nir_variable *var = nir_local_variable_create(b.impl, c->type, "tbl");
   const enum e2e_kind kind = c->kind;
   const struct glsl_type *elem = glsl_get_array_element(c->type);
   const unsigned nelem = glsl_get_length(c->type);
   const bool has_sub = (kind != E2E_WHOLE);

   /* 元素自然步长：元素口径的 ALIGN_POT(size, align)，也是下面要比对的数 */
   unsigned esize = 0, ealign = 0;

   pan_scratch_element_size_align_bytes(elem, &esize, &ealign);
   const unsigned stride = ALIGN_POT(esize, ealign);

   CHECK(nelem >= 2, "%s: 用例至少要两个元素", c->name);

   /* 常量下标：第 0 个、第 1 个、最后一个；有分量/成员时再加一条"最后一个元素的
    * 最后一层"，用来量最深一次访存 */
   struct e2e_acc acc[4];
   unsigned n_acc = 0;

   acc[n_acc++] = (struct e2e_acc) {.k = 0};
   acc[n_acc++] = (struct e2e_acc) {.k = 1};
   acc[n_acc++] = (struct e2e_acc) {.k = nelem - 1};
   if (has_sub)
      acc[n_acc++] = (struct e2e_acc) {.k = nelem - 1, .sub_last = true};

   /* 每条清单项一次 store + 一次 load，偏移相同：生成出来的暂存区指令按这个顺序
    * 出现（pass 在原指令前插一条、删掉原指令） */
   for (unsigned i = 0; i < n_acc; i++)
      e2e_store_and_load(&b, var, nir_imm_int(&b, acc[i].k), kind,
                         acc[i].sub_last);

   /* 动态下标：函数内的局部变量只有存在间接下标时才会被搬进暂存区 */
   nir_def *dyn = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);

   e2e_store_and_load(&b, var, dyn, kind, false);

   /* 真实调用：阈值口径（只判 256 字节）与布局/偏移口径分开传。旧代码两个参数
    * 都传 pan_scratch_size_align_bytes，元素步长被抬到 16，下面三条断言都红。 */
   CHECK(nir_lower_vars_to_scratch(b.shader, 0, pan_scratch_size_align_bytes,
                                   pan_scratch_element_size_align_bytes),
         "%s: nir_lower_vars_to_scratch 没有把变量搬进暂存区", c->name);

   /* 偏移是 iadd(base, imul(index, stride)) 的链，常量下标折叠后才是单个常量 */
   nir_opt_constant_folding(b.shader);

   struct e2e_obs obs[16];
   unsigned n_obs = 0;

   nir_foreach_block(block, b.impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic != nir_intrinsic_load_scratch &&
             intr->intrinsic != nir_intrinsic_store_scratch)
            continue;

         if (n_obs >= ARRAY_SIZE(obs)) {
            CHECK(false, "%s: 暂存区访存多于 %u 条", c->name,
                  (unsigned)ARRAY_SIZE(obs));
            break;
         }

         const bool is_store = (intr->intrinsic == nir_intrinsic_store_scratch);
         nir_src off = intr->src[is_store ? 1 : 0];
         nir_def *value = is_store ? intr->src[0].ssa : &intr->def;

         obs[n_obs].is_const = nir_src_is_const(off);
         obs[n_obs].width = value->num_components * value->bit_size / 8;
         obs[n_obs].align_mul = nir_intrinsic_align_mul(intr);
         if (obs[n_obs].is_const)
            obs[n_obs].offset = nir_src_as_uint(off);
         n_obs++;
      }
   }

   const unsigned base = var->data.location;
   const unsigned scratch_size = b.shader->scratch_size;
   const unsigned n_const = 2 * n_acc;
   unsigned max_end = 0, observed_stride = 0;

   CHECK(n_obs == n_const + 2, "%s: %u 条暂存区访存，期望 %u 条常量、2 条动态",
         c->name, n_obs, n_const);

   for (unsigned i = 0; i < n_acc; i++) {
      const unsigned sub = e2e_sub_index(kind, acc[i].sub_last);
      const struct glsl_type *leaf = elem;
      unsigned sub_off = 0;

      if (kind == E2E_TRIPLE) {
         unsigned isize = 0, ialign = 0;

         leaf = glsl_get_array_element(elem);
         pan_scratch_type_size_align(leaf, &isize, &ialign);
         sub_off = sub * ALIGN_POT(isize, ialign);
      } else if (kind == E2E_STRUCT) {
         leaf = glsl_get_struct_field(elem, sub);
         sub_off = e2e_struct_field_offset(elem, sub);
      }

      unsigned lsize = 0, lalign = 0, nsize = 0, nalign = 0;

      pan_scratch_element_size_align_bytes(leaf, &lsize, &lalign);
      /* 自然大小用来核一次访存的字节数；对齐用本文件的口径 lalign，glsl 的自然
       * 对齐把向量按标量宽度算，和这里不一致（见下面的断言） */
      glsl_get_natural_size_align_bytes(leaf, &nsize, &nalign);
      (void)nalign;

      const unsigned want = base + acc[i].k * stride + sub_off;

      for (unsigned j = 0; j < 2; j++) {
         const unsigned idx = 2 * i + j;

         if (idx >= n_obs)
            break;

         CHECK(obs[idx].is_const, "%s: 第 %u 条暂存区访存应是常量偏移",
               c->name, idx);
         CHECK(obs[idx].offset == want,
               "%s: 第 %u 条（第 %u 个元素%s）偏移 %u，期望 %u（基址 %u + "
               "%u x 步长 %u + %u）",
               c->name, idx, acc[i].k, acc[i].sub_last ? " 的末层" : "",
               obs[idx].offset, want, base, acc[i].k, stride, sub_off);
         CHECK(obs[idx].width == nsize,
               "%s: 第 %u 条访存 %u 字节，元素%s 自然大小 %u", c->name, idx,
               obs[idx].width, acc[i].sub_last ? "末层" : "", nsize);
         /* 对齐是给后端的提示：不得超过元素自身的大小（1/2/4/8/16 这一档里的自身
          * 对齐），才不会被后端当成 16 字节的行内宽访存。glsl 的自然对齐把向量的
          * 对齐按标量宽度算（uvec2 是 4），和本文件的口径不同，所以这里比大小 */
         CHECK(obs[idx].align_mul <= nsize,
               "%s: 第 %u 条访存 align_mul %u 超过元素大小 %u", c->name, idx,
               obs[idx].align_mul, nsize);
         CHECK(obs[idx].align_mul == lalign,
               "%s: 第 %u 条访存 align_mul %u，元素布局对齐 %u", c->name, idx,
               obs[idx].align_mul, lalign);

         max_end = MAX2(max_end, obs[idx].offset + obs[idx].width);
      }

      if (acc[i].k == 1)
         observed_stride = obs[2 * i].offset - base;
   }

   for (unsigned idx = n_const; idx < n_obs; idx++)
      CHECK(!obs[idx].is_const,
            "%s: 第 %u 条（动态下标）的偏移应当是表达式", c->name, idx);

   CHECK(observed_stride == stride, "%s: 元素步长 %u，元素自然步长 %u",
         c->name, observed_stride, stride);

   unsigned var_size = 0, var_align = 0, layout_size = 0, layout_align = 0;

   pan_scratch_size_align_bytes(c->type, &var_size, &var_align);
   pan_scratch_element_size_align_bytes(c->type, &layout_size, &layout_align);
   /* 大小语义不变：两个回调只在对齐上不同（变量口径把对齐抬到 16），大小一路
    * 一致，所以暂存区不会被元素步长放大或缩小 */
   CHECK(layout_size == var_size,
         "%s: 元素口径的变量大小 %u，变量口径 %u", c->name, layout_size,
         var_size);
   /* 变量布局走元素口径，基址只按自身对齐；16 字节行首由 bifrost_compile.c 对
    * scratch_size 的对齐与「宽度不超过元素步长的访存不跨行」负责 */
   CHECK(layout_align <= PAN_SCRATCH_TLS_ROW && base % layout_align == 0,
         "%s: 基址 %u 没有对齐到元素口径的变量对齐 %u", c->name, base,
         layout_align);
   CHECK(scratch_size == base + var_size,
         "%s: scratch_size %u，变量基址 %u + 变量大小 %u", c->name,
         scratch_size, base, var_size);

   /* 最深一次访存的末端必须落在自己的那段暂存区里：旧口径（元素步长被抬到 16）
    * 在这里就越界，开发板上是页错误 */
   CHECK(max_end <= scratch_size,
         "%s: 最深一次访存末端 %u，scratch_size 只有 %u（越界 %u 字节）",
         c->name, max_end, scratch_size,
         max_end > scratch_size ? max_end - scratch_size : 0);

   printf("e2e: %-24s 元素 %4u x 步长 %3u, 基址 %4u, %2u 条常量 + 2 条动态访存, "
          "末端 %5u / scratch %5u\n",
          c->name, nelem, observed_stride, base, n_const, max_end,
          scratch_size);

   ralloc_free(b.shader);
}

static void
test_end_to_end_layout(void)
{
   /* 含标量成员的结构体：本文件对结构体仍按 vec4 口径排（成员各自 16 字节），
    * 这里用的正是那条路径上的成员偏移与标量访存对齐 */
   const struct glsl_struct_field fields[] = {
      {.type = glsl_uint_type(), .name = "n"},
      {.type = glsl_float_type(), .name = "f"},
   };
   const struct glsl_type *st = glsl_struct_type(fields, 2, "e2e_pair", false);

   const struct e2e_case cases[] = {
      {"uint[512]", E2E_WHOLE,
       glsl_array_type(glsl_uint_type(), 512, 0)},
      {"uvec2[256]", E2E_WHOLE,
       glsl_array_type(glsl_uvec2_type(), 256, 0)},
      {"float16_t[256]", E2E_WHOLE,
       glsl_array_type(glsl_float16_t_type(), 256, 0)},
      /* vec3 的 12 字节步长做不到不跨行，元素仍按 16 字节排：这里量的是外层下标
       * 的 16 字节步长与内层分量的 4 字节步长能不能同时对上 */
      {"float[8][3]", E2E_TRIPLE, glsl_array_type(glsl_vec_type(3), 8, 0)},
      {"struct{uint,float}[64]", E2E_STRUCT,
       glsl_array_type(st, 64, 0)},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++)
      run_e2e_case(&cases[i]);
}

/*
 * 相邻小数组之间的基址对齐与 TLS 大小。
 *
 * 变量布局走元素自然口径，基址只按变量自身的对齐排（访存宽度 <= 8 字节时，4/8
 * 字节的基址对齐就够；元素步长整除 16，元素地址因此落在行内的步长倍数处，宽度
 * 不超过步长的访存不会跨行）。旧代码把变量的对齐一律抬到 16，相邻小数组之间因此
 * 留出空隙，scratch_size 跟着变大：
 *
 *   uint[1]（4 字节）之后的 float16_t[1]（2 字节）：
 *     旧口径：基址 ALIGN_POT(4, 16) = 16，scratch_size = 16 + 2 = 18
 *     新口径：基址 ALIGN_POT(4, 2)  =  4，scratch_size =  4 + 2 =  6
 */
static void
test_tls_size_padding(void)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL,
                                                  "scratch-padding");
   nir_variable *a = nir_local_variable_create(
      b.impl, glsl_array_type(glsl_uint_type(), 1, 0), "a");
   nir_variable *f16 = nir_local_variable_create(
      b.impl, glsl_array_type(glsl_float16_t_type(), 1, 0), "b");
   nir_def *dyn = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);

   e2e_store_and_load(&b, a, dyn, E2E_WHOLE, false);
   e2e_store_and_load(&b, f16, dyn, E2E_WHOLE, false);

   CHECK(nir_lower_vars_to_scratch(b.shader, 0, pan_scratch_size_align_bytes,
                                   pan_scratch_element_size_align_bytes),
         "padding: nir_lower_vars_to_scratch 没有动这两个变量");

   CHECK(a->data.location == 0, "padding: 第一个变量的基址 %u", a->data.location);
   CHECK(f16->data.location == 4,
         "padding: float16_t[1] 的基址 %u，期望按自身对齐排在 4",
         f16->data.location);
   CHECK(b.shader->scratch_size == 6,
         "padding: scratch_size %u，期望 6（旧口径把基址抬到 16 得 18）",
         b.shader->scratch_size);

   printf("padding: uint[1] + float16_t[1] -> 基址 %u, scratch_size %u\n",
          f16->data.location, b.shader->scratch_size);

   ralloc_free(b.shader);
}

/*
 * 预先带暂存区的着色器：光追管线把整段暂存区声明为 scratch_size（例如
 * rec_tri_trace15 的容量加静态变量约 1412 字节），bifrost_preprocess_nir 先跑
 * nir_lower_scratch_to_var 把它换成 uint[ceil(scratch_size / 4)]，再跑
 * nir_lower_vars_to_scratch。旧代码对这类着色器传 glsl_get_vec4_size_align_bytes，
 * 每个 4 字节字占 16 字节，256 字涨成 4 KiB；自然布局下第 i 个字落在 i × 4，
 * 与原来的字节偏移完全一致，scratch_size 不放大。
 */
static void
test_preexisting_scratch_natural_layout(void)
{
   /* nir_lower_scratch_to_var 的收尾里有 nir_opt_algebraic，shader->options
    * 不能是 NULL（其余端到端用例只跑 nir_lower_vars_to_scratch，用不到它） */
   static const nir_shader_compiler_options options = { };
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options,
                                                  "scratch-preexisting");
   const unsigned orig_scratch = 1412; /* 353 个字，同 rec_tri_trace15 一档 */
   const unsigned words = DIV_ROUND_UP(orig_scratch, 4);

   b.shader->scratch_size = orig_scratch;

   nir_def *v = nir_imm_int(&b, 0x5a5a);
   nir_def *id = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);
   nir_def *dyn = nir_imul_imm(&b, id, 4);

   /* 原样按字节偏移读写：常量 4、1408（最后一个字）与动态下标各一条 */
   nir_store_scratch(&b, v, nir_imm_int(&b, 4), .align_mul = 4,
                     .write_mask = 0x1);
   nir_def *last = nir_load_scratch(&b, 1, 32, nir_imm_int(&b, 1408),
                                    .align_mul = 4);
   nir_store_scratch(&b, nir_iadd(&b, last, v), dyn, .align_mul = 4,
                     .write_mask = 0x1);

   CHECK(nir_lower_scratch_to_var(b.shader),
         "preexisting: nir_lower_scratch_to_var 没有换掉暂存区");
   CHECK(b.shader->scratch_size == 0,
         "preexisting: nir_lower_scratch_to_var 之后 scratch_size 是 %u",
         b.shader->scratch_size);

   nir_variable *scratch = NULL;

   /* 函数内局部变量挂在 impl->locals，不在 shader->variables 里 */
   nir_foreach_variable_in_list(var, &b.impl->locals) {
      if (strcmp(var->name, "scratch") == 0)
         scratch = var;
   }

   CHECK(scratch != NULL, "preexisting: 没找到 scratch 数组变量");
   if (scratch == NULL) {
      ralloc_free(b.shader);
      return;
   }

   CHECK(glsl_get_array_element(scratch->type) == glsl_uint_type(),
         "preexisting: scratch 数组元素不是 uint");
   CHECK(glsl_get_length(scratch->type) == words,
         "preexisting: scratch 数组 %u 个字，期望 %u",
         (unsigned)glsl_get_length(scratch->type), words);

   unsigned var_size = 0, var_align = 0, esize = 0, ealign = 0;

   pan_scratch_size_align_bytes(scratch->type, &var_size, &var_align);
   pan_scratch_element_size_align_bytes(glsl_uint_type(), &esize, &ealign);
   CHECK(var_size == orig_scratch,
         "preexisting: uint[%u] 的变量大小 %u，期望 %u（旧 vec4 口径是 %u）",
         words, var_size, orig_scratch, words * 16);
   CHECK(esize == 4 && ealign == 4,
         "preexisting: 数组元素 uint 的步长/对齐 %u/%u，期望 4/4", esize,
         ealign);

   /* bifrost_preprocess_nir 当前的两个回调（Valhall 全部走自然布局） */
   CHECK(nir_lower_vars_to_scratch(b.shader, 256, pan_scratch_size_align_bytes,
                                   pan_scratch_element_size_align_bytes),
         "preexisting: nir_lower_vars_to_scratch 没有把 scratch 数组降回去");
   nir_opt_constant_folding(b.shader);

   CHECK(b.shader->scratch_size == orig_scratch,
         "preexisting: 重新降完 scratch_size %u，期望 %u（旧 vec4 口径是 %u）",
         b.shader->scratch_size, orig_scratch, words * 16);

   bool saw_store4 = false, saw_load1408 = false, saw_dyn_store = false;

   nir_foreach_block(block, b.impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
         const bool is_store = intr->intrinsic == nir_intrinsic_store_scratch;
         const bool is_load = intr->intrinsic == nir_intrinsic_load_scratch;

         if (!is_store && !is_load)
            continue;

         nir_src off = intr->src[is_store ? 1 : 0];

         CHECK(nir_intrinsic_align_mul(intr) == 4,
               "preexisting: 暂存区访存 align_mul %u，期望 4",
               nir_intrinsic_align_mul(intr));

         if (!nir_src_is_const(off)) {
            CHECK(is_store, "preexisting: 只有动态下标的 store 应保持动态");
            saw_dyn_store = true;
            continue;
         }

         const unsigned byte_offset = nir_src_as_uint(off);

         CHECK((byte_offset % 16) + 4 <= 16,
               "preexisting: 4 B 访存在偏移 %u 跨 16 B 行", byte_offset);

         if (is_store && byte_offset == 4)
            saw_store4 = true;
         if (is_load && byte_offset == 1408)
            saw_load1408 = true;
      }
   }

   CHECK(saw_store4, "preexisting: 没看到偏移 4 的 store_scratch");
   CHECK(saw_load1408, "preexisting: 没看到偏移 1408 的 load_scratch");
   CHECK(saw_dyn_store, "preexisting: 没看到动态下标的 store_scratch");

   printf("preexisting: uint[%u] 自然步长 4，scratch_size %u（vec4 口径 %u）\n",
          words, b.shader->scratch_size, words * 16);

   ralloc_free(b.shader);
}

/*
 * 预先带暂存区且容量落在旧 256 B 阈值内的小着色器（光追 MISS 阶段
 * via_miss_multiple_invocations 的 248~256 B 栈、以及更小的 64 B）：
 * 走完整的 bifrost_preprocess_nir，动态下标的 load_scratch/store_scratch 必须先被
 * nir_lower_scratch_to_var 换成 uint[words]，再被 nir_lower_vars_to_scratch 降回
 * 暂存区。旧固定阈值 256 会因 var_size <= 256 把它留在函数临时变量里，交给
 * nir_lower_indirect_derefs_to_if_else_trees 展开成 64 路 if/else 二叉树
 * （scratch_size 归零、基本块增多）。这里断言 scratch_size 保持原值、没有残留
 * 函数临时变量、基本块总数 < 16。
 */
static void
test_preexisting_scratch_small_not_exploded(void)
{
   const unsigned gpu_id_v10 = 0xa8670005u;
   const unsigned gpu_arch = pan_arch(gpu_id_v10);

   CHECK(gpu_arch == 10, "小暂存区: 测试用 gpu_id 0x%x 的 pan_arch 是 %u",
         gpu_id_v10, gpu_arch);

   const unsigned scratch_sizes[] = {256, 64};

   for (unsigned i = 0; i < ARRAY_SIZE(scratch_sizes); i++) {
      const unsigned orig_scratch = scratch_sizes[i];

      nir_builder b = nir_builder_init_simple_shader(
         MESA_SHADER_COMPUTE, pan_get_nir_shader_compiler_options(gpu_arch),
         "scratch-preexisting-small-%u", orig_scratch);

      b.shader->scratch_size = orig_scratch;

      nir_def *id = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);
      nir_def *dyn = nir_imul_imm(&b, id, 4);
      nir_def *v = nir_load_global(&b, 1, 32, nir_imm_int64(&b, 0x2000),
                                   .access = ACCESS_NON_WRITEABLE);

      /* 先给每个字写入不同的常量，动态下标读回时不会因其余元素是 undef
       * 被优化成单个常量 */
      for (unsigned k = 0; k < orig_scratch / 4; k++) {
         nir_store_scratch(&b, nir_imm_int(&b, 0x1000 + k),
                           nir_imm_int(&b, k * 4), .align_mul = 4,
                           .write_mask = 0x1);
      }

      /* 动态下标的 store 与 load 都保留：存的值与读回的偏移都随运行期变化，
       * 结果写到全局内存，避免后续优化把整个分支树当成死代码或常量折叠掉 */
      nir_store_scratch(&b, v, dyn, .align_mul = 4, .write_mask = 0x1);
      nir_def *sum = v;
      for (unsigned k = 0; k < 4; k++) {
         nir_def *loaded = nir_load_scratch(
            &b, 1, 32, nir_iadd_imm(&b, dyn, (int)(k * 4)), .align_mul = 4);
         sum = nir_iadd(&b, sum, loaded);
      }
      nir_store_global(&b, sum, nir_imm_int64(&b, 0x1000), .write_mask = 0x1,
                       .align_mul = 4);

      bifrost_preprocess_nir(b.shader, gpu_id_v10);

      CHECK(b.shader->scratch_size == orig_scratch,
            "小暂存区 %u: 预处理后 scratch_size %u，期望 %u", orig_scratch,
            b.shader->scratch_size, orig_scratch);

      unsigned func_temps = 0, blocks = 0;

      nir_foreach_variable_in_shader(var, b.shader) {
         if (var->data.mode == nir_var_function_temp)
            func_temps++;
      }

      nir_foreach_function_impl(impl, b.shader) {
         nir_foreach_function_temp_variable(var, impl) {
            if (var->data.mode == nir_var_function_temp)
               func_temps++;
         }
         nir_foreach_block(block, impl) {
            blocks++;
         }
      }

      CHECK(func_temps == 0, "小暂存区 %u: 残留 %u 个函数临时变量", orig_scratch,
            func_temps);
      CHECK(blocks < 16,
            "小暂存区 %u: 基本块总数 %u，期望 < 16（被展开成 if/else 树）",
            orig_scratch, blocks);

      printf("preexisting small: scratch_size %u, blocks %u, func_temps %u\n",
             b.shader->scratch_size, blocks, func_temps);

      ralloc_free(b.shader);
   }
}

/*
 * 打包 TLS 向量化合并的行内判定：mem_vectorize_cb 对 Valhall 的 scratch 访存
 * 调用 pan_scratch_tls_vec_row_fits。4+4 两条 4 字节访存合并成 8 字节：
 * 低地址在行内偏移 0、8 时整段不超过 16 字节，允许；偏移 12 时 12+8=20 跨行，
 * 必须拒绝。动态偏移对齐只有 4 时最坏余数 12，8 字节合并保守拒绝。
 */
static void
test_tls_vec_row_fits(void)
{
   /* 常量偏移：entry 对齐给到 ≥ 16，行内位置由 align_offset 唯一确定 */
   CHECK(pan_scratch_tls_vec_row_fits(16, 0, 8),
         "tls vec: offset 0 的 4+4 合并应当允许");
   CHECK(pan_scratch_tls_vec_row_fits(16, 8, 8),
         "tls vec: offset 8 的 4+4 合并应当允许");
   CHECK(!pan_scratch_tls_vec_row_fits(16, 12, 8),
         "tls vec: offset 12 的 4+4 合并跨 16 B 行，必须拒绝");
   CHECK(pan_scratch_tls_vec_row_fits(1u << 30, 0, 8),
         "tls vec: 常量 offset 0（大 align_mul）应当允许");
   CHECK(pan_scratch_tls_vec_row_fits(1u << 30, 8, 8),
         "tls vec: 常量 offset 8（大 align_mul）应当允许");
   CHECK(!pan_scratch_tls_vec_row_fits(1u << 30, 12, 8),
         "tls vec: 常量 offset 12（大 align_mul）必须拒绝");
   CHECK(pan_scratch_tls_vec_row_fits(16, 0, 16),
         "tls vec: offset 0 的 16 B 整行访存应当允许");
   CHECK(!pan_scratch_tls_vec_row_fits(16, 4, 16),
         "tls vec: offset 4 的 16 B 访存跨行，必须拒绝");

   /* 动态偏移：align_mul < 16 时按最坏余数判 */
   CHECK(!pan_scratch_tls_vec_row_fits(4, 0, 8),
         "tls vec: 4 字节对齐的动态偏移合并 8 B 可能跨行，应当保守拒绝");
   CHECK(pan_scratch_tls_vec_row_fits(4, 0, 4),
         "tls vec: 4 字节对齐的单个 4 B 访存一定在行内");
   CHECK(pan_scratch_tls_vec_row_fits(8, 0, 8),
         "tls vec: 8 字节对齐偏移 0 或 8，合并 8 B 都在行内");
   CHECK(!pan_scratch_tls_vec_row_fits(8, 4, 16),
         "tls vec: 8 字节对齐偏移 4/12，合并 16 B 跨行，必须拒绝");

   printf("tls vec: offset 0/8 允许、offset 12 拒绝，动态对齐保守判定\n");
}

/*
 * 走真实的 nir_opt_load_store_vectorize + bifrost 回调 bi_mem_vectorize_cb：
 * 单测直接调 helper 抓不到架构门控错误（把 pan_arch 的结果再喂给 pan_arch 会
 * 把 v10 判成 0），这里按真实编译路径传完整 gpu_id。
 *
 * 构造两条相邻的 4 字节 scratch 访存（偏移 off0、off0+4），跑一遍向量化：
 *   - Valhall(v10) off0=0 或 8：合并后的 8 字节在同一 16 字节行内，允许合并；
 *   - Valhall(v10) off0=12：12+8=20 跨行，回调必须拒绝合并；
 *   - Bifrost(v8) off0=12：不是 packed TLS，行为不被误伤，仍允许合并。
 */
static void
check_scratch_vec_pair(unsigned gpu_id, bool is_store, unsigned off0,
                       bool want_merged)
{
   static const nir_shader_compiler_options options = { };
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE, &options, "scratch-vec-%s-%u-%u",
      is_store ? "st" : "ld", off0, gpu_id);

   if (is_store) {
      nir_store_scratch(&b, nir_imm_int(&b, 0x1111),
                        nir_imm_int(&b, (int)off0), .write_mask = 0x1,
                        .align_mul = 4);
      nir_store_scratch(&b, nir_imm_int(&b, 0x2222),
                        nir_imm_int(&b, (int)off0 + 4), .write_mask = 0x1,
                        .align_mul = 4);
   } else {
      nir_def *lo = nir_load_scratch(&b, 1, 32, nir_imm_int(&b, (int)off0),
                                     .align_mul = 4);
      nir_def *hi = nir_load_scratch(&b, 1, 32,
                                     nir_imm_int(&b, (int)off0 + 4),
                                     .align_mul = 4);
      nir_store_global(&b, nir_iadd(&b, lo, hi),
                       nir_imm_int64(&b, 0x1000), .write_mask = 0x1,
                       .align_mul = 4);
   }

   nir_load_store_vectorize_options opts = {
      .modes = nir_var_shader_temp,
      .callback = bi_mem_vectorize_cb,
      .cb_data = &gpu_id,
   };

   nir_opt_load_store_vectorize(b.shader, &opts);

   const nir_intrinsic_op want_op =
      is_store ? nir_intrinsic_store_scratch : nir_intrinsic_load_scratch;
   unsigned count = 0, merged_components = 0, merged_bit_size = 0;
   unsigned merged_offset = UINT32_MAX;

   nir_foreach_block(block, b.impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;

         nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

         if (intr->intrinsic != want_op)
            continue;

         count++;
         merged_components = intr->num_components;
         merged_bit_size = is_store ? nir_src_bit_size(intr->src[0])
                                    : intr->def.bit_size;
         nir_src off = intr->src[is_store ? 1 : 0];

         if (nir_src_is_const(off))
            merged_offset = nir_src_as_uint(off);
      }
   }

   const unsigned want_count = want_merged ? 1 : 2;

   CHECK(count == want_count,
         "cb %s gpu=0x%x off=%u: %u 条 scratch 访存，期望 %u（%s）",
         is_store ? "store" : "load", gpu_id, off0, count, want_count,
         want_merged ? "应合并" : "必须拒绝合并");
   if (want_merged && count == 1) {
      CHECK(merged_components == 2 && merged_bit_size == 32,
            "cb %s gpu=0x%x off=%u: 合并成 %u×%u bit，期望 2×32 bit",
            is_store ? "store" : "load", gpu_id, off0, merged_components,
            merged_bit_size);
      CHECK(merged_offset == off0,
            "cb %s gpu=0x%x off=%u: 合并后偏移 %u", is_store ? "store" : "load",
            gpu_id, off0, merged_offset);
   }

   ralloc_free(b.shader);
}

static void
test_mem_vectorize_cb_via_pass(void)
{
   const unsigned gpu_id_v10 = 0xa8670005u;
   const unsigned gpu_id_v8 = 0x80000000u;

   CHECK(pan_arch(gpu_id_v10) == 10, "测试用 gpu_id 0x%x 的 pan_arch 是 %u",
         gpu_id_v10, pan_arch(gpu_id_v10));
   CHECK(pan_arch(gpu_id_v8) == 8, "测试用 gpu_id 0x%x 的 pan_arch 是 %u",
         gpu_id_v8, pan_arch(gpu_id_v8));

   /* 4+4 落在同一 16 字节行内的两档：允许合并 */
   check_scratch_vec_pair(gpu_id_v10, false, 0, true);
   check_scratch_vec_pair(gpu_id_v10, false, 8, true);
   check_scratch_vec_pair(gpu_id_v10, true, 0, true);
   check_scratch_vec_pair(gpu_id_v10, true, 8, true);

   /* 4+4 跨 16 字节行：Valhall 必须拒绝，load 与 store 都测 */
   check_scratch_vec_pair(gpu_id_v10, false, 12, false);
   check_scratch_vec_pair(gpu_id_v10, true, 12, false);

   /* 非 Valhall 没有 packed TLS 行限制，不能被误伤 */
   check_scratch_vec_pair(gpu_id_v8, false, 12, true);
   check_scratch_vec_pair(gpu_id_v8, true, 12, true);

   printf("tls vec cb: 真实向量化 pass 经 bi_mem_vectorize_cb 验证 v10/v8 门控\n");
}

int
main(void)
{
   /* glsl_array_type 从类型缓存里取数组类型，缓存要先建起来 */
   glsl_type_singleton_init_or_ref();

   test_board_tables();
   test_conservative();
   test_scalars();
   test_deepest_access_fits();
   test_end_to_end_layout();
   test_tls_size_padding();
   test_preexisting_scratch_natural_layout();
   test_preexisting_scratch_small_not_exploded();
   test_tls_vec_row_fits();
   test_mem_vectorize_cb_via_pass();

   if (failures) {
      printf("pan_scratch_layout: %d of %d check(s) failed\n", failures, checks);
      return 1;
   }

   printf("pan_scratch_layout: all %d checks passed\n", checks);

   glsl_type_singleton_decref();
   return 0;
}
