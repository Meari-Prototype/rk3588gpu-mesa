/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 着色器转储与重放的单测。
 *
 * 用法：pan_nir_replay_test [<样本目录> [<pan_nir_replay 程序的路径>
 *                           [<真实样本 .pnir 的路径> [<.pnir 的路径>...]]]]
 *
 * 用 nir_builder 造两个计算着色器：一个简单的；一个循环里同时活着 80 个以上
 * 32 位值的，寄存器只有 64 个，必然溢出。对每个着色器：
 *
 * 1. 编译之前把编译输入与 NIR 序列化，编译，把转储存进样本目录；
 * 2. 另造一份相同的 NIR，用"先内联 sysval、再调 bifrost_compile_shader_nir"
 *    编一遍，二进制须与 pan_shader_compile 的逐字节相同：编译入口加的转储不改
 *    生成的代码，同一个着色器编两次的结果也相同；
 * 3. 读回文件重放，散列须与文件名相同，二进制与统计须与第 1 步相同。
 *
 * 再把第一个着色器的转储改坏（魔数、版本、指针字节数、NIR 指令表指纹的指令数
 * 与散列、截断一半、多余字节、不认识的架构、常量缓冲超限、只剩头部、SSA 编号表
 * 的字数与个数），各项都须被拒绝，原因里有字段名与取值。
 *
 * 版本 3（没有 NIR 指令表指纹）：把第一个着色器的转储去掉指纹三个字、版本写成
 * 3，须按版本拒绝，见 check_old_version。
 *
 * 真实样本与第四个参数起的各份转储由 64 位进程写出（电脑上的 x64 构建的
 * panvk_spv_to_pnir，走驱动建计算管线的同一条路径）：32 位进程（x86
 * 构建）里它们须按"指针字节数不同"被拒绝，重编的各项跳过并写一行原因，见
 * foreign_pointer_size。
 *
 * 给了第二个参数时，另运行 pan_nir_replay 程序：对样本目录须全部 match、退出码
 * 0；对放坏样本的目录须全部被拒绝、退出码 1。
 *
 * 溢出的细分统计（struct pan_spill_stats）：第二个着色器的各项须满足恒等式——
 * 按来源分的存与取之和、按循环深度分的存与取之和都等于编译统计的溢出与填充
 * 次数（取要加上插入后被删掉的 dead_fills），按来源分的代价之和等于溢出代价。环境变量 BIFROST_MESA_DEBUG 含 nossara
 * 时（meson 里另注册一条测试）本程序只做这一项：不做 SSA 预溢出，预溢出的各项
 * 须为 0，溢出全部来自分配失败后的逐次溢出。编译器在一个进程里只读一次这个
 * 环境变量，所以两种情况分两次运行。
 *
 * 选溢出对象的规则（check_spill_choice，两种情况都做）：第三个着色器
 * replay-spill-cold 在循环外有一批只写一次、读一次的值，循环里的累加器冲突更
 * 多；逐次溢出选中的须全是循环外的那一批，逐次溢出的存与取都不在循环里。
 *
 * 按几种调度做法取优（细分统计的 passes、chosen_config、default_cost）：缺省一遍
 * 走进了逐次溢出的着色器（第二、第三个与真实样本）每种做法都编过一遍，留下的
 * 一遍线程数更多、或溢出代价不高于缺省一遍；不溢出的第一个只编一遍。
 *
 * 给了第三个参数时，另读入一份真实样本（驱动的编译路径写出的转储，与本文件同
 * 目录的 <散列>.pnir）并重编，见 check_real_sample。
 *
 * 给了第二个参数时，真实样本与第四个参数起的各份转储另核 IR 验证开与关时编出的
 * 二进制相同，见 check_validate_independent。
 *
 * 给了第二个参数时，另编一个按 IDVS 分成位置与 varying 两段的顶点着色器，存进
 * <样本目录>-idvs，核 pan_nir_replay 对它写两行：stage 列为 MESA_SHADER_VERTEX
 * 的一行是位置一段的统计，vertex.varying 的一行是 varying 一段的统计与溢出细分，
 * 见 check_idvs_rows。
 *
 * 样本目录每次运行先清掉上一次的样本（按 index.txt 里记的散列），再写本次的。
 * GPU 号取本板的 0xa8670005（开发板实测）。
 */
// 文档：UMC-CC-COMP

#include <inttypes.h>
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
#include "panfrost/compiler/bifrost/bifrost_compile.h"
#include "panfrost/compiler/pan_compiler.h"
#include "panfrost/compiler/pan_nir_dump.h"
#include "panfrost/model/pan_model.h"
#include "util/blob.h"
#include "util/detect_os.h"
#include "util/os_file.h"
#include "util/u_dynarray.h"
/* xxhash 在 mesa 里只有头文件：先定义 XXH_INLINE_ALL，把实现展开在本编译单元里 */
#define XXH_INLINE_ALL
#include "util/xxhash.h"

#if DETECT_OS_WINDOWS
#define PATH_SEP "\\"
#else
#define PATH_SEP "/"
#endif

/* 本板 Mali-G610（arch 10）的 GPU 号，开发板实测 */
#define GPU_ID_BOARD 0xa8670005u

/* 第二个着色器在循环里同时活着的 32 位值的个数，大于寄存器数 64 */
#define SPILL_LOOP_LIVE_VALUES 80

/* 核选溢出对象的着色器：循环里的累加器与冷的值各多少个。一轮里每个累加器的
 * 旧值与新值同时活着，占累加器个数的两倍；这个数小于寄存器数 64，加上冷的值
 * 大于 64：只溢出冷的值就分配得成 */
#define SPILL_COLD_HOT_VALUES 20
#define SPILL_COLD_VALUES     50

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

/* ---- 两个着色器的构造。返回的 NIR 还没有做驱动的降级，见 lower_for_compile ---- */

static nir_builder
begin_compute_shader(unsigned gpu_id, const char *name)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_COMPUTE,
      pan_get_nir_shader_compiler_options(pan_arch(gpu_id)), "%s", name);

   b.shader->info.workgroup_size[0] = 16;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;
   return b;
}

static nir_def *
global_addr(nir_builder *b, uint64_t base, unsigned word)
{
   return nir_imm_int64(b, base + 4ull * word);
}

/* 简单的着色器：读一个字，乘 3 加 1，写回另一处。没有循环，不溢出 */
static nir_shader *
build_simple_shader(unsigned gpu_id)
{
   nir_builder b = begin_compute_shader(gpu_id, "replay-simple");

   nir_def *x = nir_load_global(&b, 1, 32, global_addr(&b, 0x100000, 0),
                                .align_mul = 4);
   nir_def *y = nir_iadd_imm(&b, nir_imul_imm(&b, x, 3), 1);
   nir_store_global(&b, y, global_addr(&b, 0x300000, 0), .write_mask = 1,
                    .align_mul = 4);

   return b.shader;
}

/*
 * 迫使溢出的着色器：nr_live 个 32 位累加器，初值各从内存读一个字；循环次数也从
 * 内存读（编译时不知道，循环展不开）；每一轮
 *    acc[k] = acc[k] + (acc[(k + 1) % nr_live] ^ i)
 * 每个累加器都要用到相邻的一个，全部跨过循环的回边活着；循环之后逐个写回内存。
 * nr_live 大于 64 时寄存器不够，编译器必须把一部分值存到线程栈。
 *
 * nr_cold 不为 0 时另有 nr_cold 个冷的值，名字改为 replay-spill-cold：它们在
 * 累加器的初值之后、循环之前从内存读出，循环里不用，循环之后先于累加器写回
 * 内存。每个冷的值只有一次写、一次读，都在循环外。冷的值写回之后另有一段只用
 * 临时值的计算，这时累加器还活着，所以每个累加器的冲突都比冷的值多。寄存器
 * 不够时该溢出的是冷的值：每个只多一条存、一条取，循环里不多出线程栈访存。
 */
static nir_shader *
build_spill_loop_shader(unsigned gpu_id, unsigned nr_live, unsigned nr_cold)
{
   nir_builder b = begin_compute_shader(
      gpu_id, nr_cold ? "replay-spill-cold" : "replay-spill-loop");
   nir_variable **acc = calloc(nr_live, sizeof(*acc));
   nir_def **old = calloc(nr_live, sizeof(*old));
   nir_def **cold = calloc(MAX2(nr_cold, 1), sizeof(*cold));
   nir_variable *iter =
      nir_local_variable_create(b.impl, glsl_uint_type(), "iter");

   for (unsigned k = 0; k < nr_live; ++k) {
      acc[k] = nir_local_variable_create(b.impl, glsl_uint_type(), NULL);
      nir_store_var(&b, acc[k],
                    nir_load_global(&b, 1, 32, global_addr(&b, 0x100000, k),
                                    .align_mul = 4),
                    1);
   }

   for (unsigned k = 0; k < nr_cold; ++k) {
      cold[k] = nir_load_global(&b, 1, 32, global_addr(&b, 0x400000, k),
                                .align_mul = 4);
   }

   nir_def *count = nir_load_global(&b, 1, 32, global_addr(&b, 0x200000, 0),
                                    .align_mul = 4);
   nir_store_var(&b, iter, nir_imm_int(&b, 0), 1);

   nir_push_loop(&b);
   {
      nir_def *i = nir_load_var(&b, iter);
      nir_break_if(&b, nir_uge(&b, i, count));

      for (unsigned k = 0; k < nr_live; ++k)
         old[k] = nir_load_var(&b, acc[k]);
      for (unsigned k = 0; k < nr_live; ++k) {
         nir_def *mixed = nir_ixor(&b, old[(k + 1) % nr_live], i);
         nir_store_var(&b, acc[k], nir_iadd(&b, old[k], mixed), 1);
      }

      nir_store_var(&b, iter, nir_iadd_imm(&b, i, 1), 1);
   }
   nir_pop_loop(&b, NULL);

   for (unsigned k = 0; k < nr_cold; ++k) {
      nir_store_global(&b, cold[k], global_addr(&b, 0x500000, k),
                       .write_mask = 1, .align_mul = 4);
   }

   /* 冷的值都写回之后、累加器写回之前的一段计算：每个临时值只活几条指令，但都
    * 与全部累加器冲突，使累加器的冲突数多于冷的值 */
   for (unsigned k = 0; k < 2 * nr_cold; ++k) {
      nir_def *t = nir_load_global(&b, 1, 32, global_addr(&b, 0x600000, k),
                                   .align_mul = 4);
      nir_store_global(&b, nir_iadd_imm(&b, nir_imul_imm(&b, t, 3), 1),
                       global_addr(&b, 0x700000, k), .write_mask = 1,
                       .align_mul = 4);
   }

   for (unsigned k = 0; k < nr_live; ++k) {
      nir_store_global(&b, nir_load_var(&b, acc[k]),
                       global_addr(&b, 0x300000, k), .write_mask = 1,
                       .align_mul = 4);
   }

   free(cold);
   free(old);
   free(acc);
   return b.shader;
}

/* 驱动在调 pan_shader_compile 之前做的降级：局部变量转成 SSA，再走编译器的
 * 预处理与后处理 */
static void
lower_for_compile(nir_shader *s, unsigned gpu_id)
{
   nir_lower_vars_to_ssa(s);
   pan_preprocess_nir(s, gpu_id);
   pan_postprocess_nir(s, gpu_id);
}

/* 编译输入：与 PanVK 一样把常量放进 FAU，values 至少 PAN_MAX_PUSH 个字 */
static struct pan_compile_inputs
test_compile_inputs(unsigned gpu_id, uint32_t *fau_values)
{
   struct pan_compile_inputs inputs = {
      .gpu_id = gpu_id,
      .gpu_variant = 0,
   };

   inputs.fau_consts.max_amount = 64;
   inputs.fau_consts.offset = 0;
   inputs.fau_consts.values = fau_values;
   return inputs;
}

/* 循环头上的 phi 一共多少个 32 位分量：进入每一轮时同时活着的值 */
static unsigned
count_loop_header_words(struct exec_list *list)
{
   unsigned n = 0;

   foreach_list_typed(nir_cf_node, node, node, list) {
      if (node->type == nir_cf_node_if) {
         nir_if *nif = nir_cf_node_as_if(node);
         n += count_loop_header_words(&nif->then_list) +
              count_loop_header_words(&nif->else_list);
      } else if (node->type == nir_cf_node_loop) {
         nir_loop *loop = nir_cf_node_as_loop(node);
         nir_foreach_phi(phi, nir_loop_first_block(loop)) {
            if (phi->def.bit_size == 32)
               n += phi->def.num_components;
         }
         n += count_loop_header_words(&loop->body);
      }
   }

   return n;
}

/* ---- 转储、重放与核对 ---- */

#define VALHALL_STATS(X)                                                       \
   X(instrs) X(cycles) X(fma) X(cvt) X(sfu) X(v) X(t) X(ls) X(code_size)       \
   X(threads) X(loops) X(spills) X(fills) X(spill_cost) X(registers_used)      \
   X(uniforms_used)

static bool
same_info(const struct pan_shader_info *a, const struct pan_spill_stats *sa,
          const struct pan_shader_info *b, const struct pan_spill_stats *sb)
{
   bool same = a->stats.isa == PAN_STAT_VALHALL &&
               b->stats.isa == PAN_STAT_VALHALL &&
               a->work_reg_count == b->work_reg_count &&
               a->tls_size == b->tls_size &&
               a->fau_consts_count == b->fau_consts_count;

#define X(field) same &= a->stats.valhall.field == b->stats.valhall.field;
   VALHALL_STATS(X)
#undef X
#define X(field) same &= sa->field == sb->field;
   PAN_SPILL_STATS_FIELDS(X)
#undef X

   return same;
}

/*
 * 细分统计的恒等式，对任何着色器、任何分配规则都成立：按来源分的存与取之和、
 * 按循环深度分的存与取之和等于溢出与填充次数，按来源分的代价之和等于溢出代价。
 * tag 写在名字后面，区分同一个着色器的几次编译。
 */
static void
check_spill_identities(const char *name, const char *tag,
                       const struct pan_shader_info *info,
                       const struct pan_spill_stats *sp)
{
   const struct valhall_stats *st = &info->stats.valhall;

   printf("pan_nir_replay: %s%s spills=%u fills=%u spill_cost=%u", name, tag,
          st->spills, st->fills, st->spill_cost);
#define X(field) printf(" " #field "=%u", sp->field);
   PAN_SPILL_STATS_FIELDS(X)
#undef X
   printf("\n");

   CHECK(sp->ssa_spills + sp->lcra_spills == st->spills,
         "%s: ssa_spills %u + lcra_spills %u != spills %u", name,
         sp->ssa_spills, sp->lcra_spills, st->spills);
   CHECK(sp->ssa_fills + sp->lcra_fills + sp->dead_fills == st->fills,
         "%s: ssa_fills %u + lcra_fills %u + dead_fills %u != fills %u", name,
         sp->ssa_fills, sp->lcra_fills, sp->dead_fills, st->fills);
   CHECK(sp->spills_d0 + sp->spills_d1 + sp->spills_d2 == st->spills,
         "%s: spills by depth %u + %u + %u != spills %u", name, sp->spills_d0,
         sp->spills_d1, sp->spills_d2, st->spills);
   CHECK(sp->fills_d0 + sp->fills_d1 + sp->fills_d2 + sp->dead_fills ==
            st->fills,
         "%s: fills by depth %u + %u + %u + dead_fills %u != fills %u", name,
         sp->fills_d0, sp->fills_d1, sp->fills_d2, sp->dead_fills, st->fills);
   CHECK(sp->cost_ssa + sp->cost_lcra + sp->cost_phi + sp->cost_tls ==
            st->spill_cost,
         "%s: cost by origin %u + %u + %u + %u != spill_cost %u", name,
         sp->cost_ssa, sp->cost_lcra, sp->cost_phi, sp->cost_tls,
         st->spill_cost);
   /* 每条访存的代价是 10 ×（深度 + 1），第三档是深度 2 及以上，所以是下限 */
   CHECK(10 * (sp->spills_d0 + sp->fills_d0) +
               20 * (sp->spills_d1 + sp->fills_d1) +
               30 * (sp->spills_d2 + sp->fills_d2) <=
            sp->cost_ssa + sp->cost_lcra,
         "%s: cost_ssa %u + cost_lcra %u is less than the depth buckets give",
         name, sp->cost_ssa, sp->cost_lcra);
   CHECK(sp->lcra_refills <= sp->lcra_fills,
         "%s: lcra_refills %u > lcra_fills %u", name, sp->lcra_refills,
         sp->lcra_fills);
   CHECK((sp->lcra_rounds == 0) == (sp->lcra_spills + sp->lcra_fills == 0),
         "%s: lcra_rounds %u, lcra_spills %u, lcra_fills %u", name,
         sp->lcra_rounds, sp->lcra_spills, sp->lcra_fills);

   /* 取优：只编一遍时留下的就是缺省一遍；编了几遍时每种做法各一遍，留下的
    * 一遍线程数更多，或溢出代价不高于缺省一遍（编了几遍说明缺省一遍走进了
    * 逐次溢出，线程数是 1） */
   CHECK(sp->passes == 1 || sp->passes == bifrost_alloc_pass_count(),
         "%s: %u pass(es), want 1 or %u", name, sp->passes,
         bifrost_alloc_pass_count());
   CHECK(sp->chosen_config < BIFROST_ALLOC_CONFIG_COUNT,
         "%s: chosen config %u, there are %u", name, sp->chosen_config,
         BIFROST_ALLOC_CONFIG_COUNT);
   if (sp->passes == 1) {
      CHECK(sp->chosen_config == 0 && sp->default_cost == st->spill_cost,
            "%s: one pass, but chosen config %u, default_cost %u, spill_cost %u",
            name, sp->chosen_config, sp->default_cost, st->spill_cost);
   } else {
      CHECK(st->threads == 2 || st->spill_cost <= sp->default_cost,
            "%s: kept pass costs %u with %u thread(s), the default pass %u",
            name, st->spill_cost, st->threads, sp->default_cost);
   }
}

/*
 * 缺省一遍走进了逐次溢出的着色器：每种做法都编过一遍。只编一遍、或少编了几种
 * 时本项不通过。缺省的调试选项下是 BIFROST_ALLOC_CONFIG_COUNT 种；关掉预溢出
 * 时预溢出目标不同的一种与缺省的一样，不重复编。
 */
static void
check_all_configs_tried(const char *name, const struct pan_spill_stats *sp)
{
   const char *debug = getenv("BIFROST_MESA_DEBUG");

   CHECK(sp->passes == bifrost_alloc_pass_count(),
         "%s: %u pass(es), want one per configuration (%u)", name, sp->passes,
         bifrost_alloc_pass_count());
   if (!debug || !*debug) {
      CHECK(bifrost_alloc_pass_count() == BIFROST_ALLOC_CONFIG_COUNT,
            "%s: %u distinct configuration(s) without debug options, want %u",
            name, bifrost_alloc_pass_count(), BIFROST_ALLOC_CONFIG_COUNT);
   } else if (strcmp(debug, "nossara") == 0) {
      CHECK(bifrost_alloc_pass_count() == BIFROST_ALLOC_CONFIG_COUNT - 1,
            "%s: %u distinct configuration(s) with nossara, want %u", name,
            bifrost_alloc_pass_count(), BIFROST_ALLOC_CONFIG_COUNT - 1);
   }
}

/*
 * 核对迫使溢出的着色器的细分统计。nossara 为真表示这次编译关掉了 SSA 预溢出。
 * 这个着色器只有一层循环，寄存器需求大于 64，用 32 个寄存器必然分配不成。
 */
static void
check_spill_detail(const char *name, const struct pan_shader_info *info,
                   const struct pan_spill_stats *sp, bool nossara)
{
   const struct valhall_stats *st = &info->stats.valhall;

   check_spill_identities(name, nossara ? " (nossara)" : "", info, sp);
   CHECK(st->spills > 0 && st->fills > 0, "%s: %u:%u spills:fills, want both",
         name, st->spills, st->fills);

   /* 溢出代价 = 10 × Σ(深度 + 1)。只有一层循环：深度 2 及以上一档为空，代价
    * 可由各档的条数算出；phi 的存取与着色器自身的访存不分档，另算 */
   CHECK(sp->spills_d2 == 0 && sp->fills_d2 == 0,
         "%s: %u:%u spills:fills at loop depth 2 or more, the shader has one"
         " loop",
         name, sp->spills_d2, sp->fills_d2);
   CHECK(10 * (sp->spills_d0 + sp->fills_d0) +
               20 * (sp->spills_d1 + sp->fills_d1) ==
            sp->cost_ssa + sp->cost_lcra,
         "%s: cost_ssa %u + cost_lcra %u does not follow from the depth"
         " buckets",
         name, sp->cost_ssa, sp->cost_lcra);
   CHECK(sp->fills_d1 > 0, "%s: no fill inside the loop", name);
   CHECK(sp->ra32_ok == 0, "%s: allocation with 32 registers succeeded", name);

   /* 预溢出到 64 个寄存器之后缺省一遍仍要逐次溢出（关掉预溢出时更是如此） */
   check_all_configs_tried(name, sp);

   if (nossara) {
      CHECK(sp->demand == 0 && sp->ssa_spills == 0 && sp->ssa_fills == 0 &&
               sp->dead_fills == 0 && sp->remats == 0 &&
               sp->phi_stores == 0 && sp->phi_loads == 0 &&
               sp->cost_ssa == 0 && sp->cost_phi == 0 &&
               sp->loop_entry_spilled == 0,
            "%s: SSA spilling is off but its counters are not all 0", name);
      CHECK(sp->lcra_rounds > 0 && sp->lcra_spills == st->spills &&
               sp->lcra_fills == st->fills,
            "%s: want every spill and fill from the LCRA rounds", name);
   } else {
      CHECK(sp->demand > 64, "%s: demand %u, want more than 64", name,
            sp->demand);
      CHECK(sp->ssa_spills > 0 && sp->ssa_fills > 0,
            "%s: %u:%u spills:fills from SSA spilling, want both", name,
            sp->ssa_spills, sp->ssa_fills);
      CHECK(sp->loop_entry_spilled > 0,
            "%s: no value used in the loop is spilled at the loop header",
            name);
   }
}

/*
 * 核选溢出对象的规则：编 replay-spill-cold，逐次溢出选中的须全是冷的值。冷的值
 * 每个只在循环外写一次、读一次，所以逐次溢出的存与取都不多于冷的值的个数，
 * 都不在循环里。只按冲突多少选溢出对象时选中的是循环里的累加器，本项不通过。
 * nossara 为真时 SSA 预溢出关掉，溢出对象全部由逐次溢出选出，这时整个着色器
 * 在循环里没有线程栈访存。
 */
static void
check_spill_choice(bool nossara)
{
   const char *name = "replay-spill-cold";
   uint32_t fau_values[PAN_MAX_PUSH];
   struct pan_compile_inputs inputs =
      test_compile_inputs(GPU_ID_BOARD, fau_values);
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   static struct pan_shader_info info;
   static struct pan_spill_stats spill[2];
   nir_shader *s = build_spill_loop_shader(GPU_ID_BOARD, SPILL_COLD_HOT_VALUES,
                                           SPILL_COLD_VALUES);

   inputs.spill_stats = spill;

   memset(&info, 0, sizeof(info));
   lower_for_compile(s, GPU_ID_BOARD);
   const unsigned live =
      count_loop_header_words(&nir_shader_get_entrypoint(s)->body);
   pan_shader_compile(s, &inputs, &binary, &info);
   CHECK(binary.size > 0, "%s: empty binary", name);

   const struct valhall_stats *st = &info.stats.valhall;
   const struct pan_spill_stats *sp = &spill[0];

   check_spill_identities(name, nossara ? " (nossara)" : "", &info, sp);
   check_all_configs_tried(name, sp);
   CHECK(live >= SPILL_COLD_HOT_VALUES && 2 * live < 64 &&
            2 * live + SPILL_COLD_VALUES > 64,
         "%s: %u 32-bit value(s) live around the loop, want at least %u, twice"
         " that below 64 and above 64 with the %u cold values",
         name, live, SPILL_COLD_HOT_VALUES, SPILL_COLD_VALUES);
   CHECK(st->spills > 0 && st->fills > 0 && st->loops == 1,
         "%s: %u:%u spills:fills and %u loop(s), want spills, fills and one"
         " loop",
         name, st->spills, st->fills, st->loops);
   /* 循环外的每条线程栈访存计 10，循环里的计 20：代价等于条数的 10 倍，就是
    * 逐次溢出的存与取全在循环外 */
   CHECK(sp->lcra_rounds > 0 &&
            sp->cost_lcra == 10 * (sp->lcra_spills + sp->lcra_fills),
         "%s: %u LCRA round(s), %u:%u spills:fills cost %u; want cost 10 each,"
         " none inside the loop: only the cold values may be spilled",
         name, sp->lcra_rounds, sp->lcra_spills, sp->lcra_fills,
         sp->cost_lcra);
   CHECK(sp->lcra_spills <= SPILL_COLD_VALUES &&
            sp->lcra_fills <= SPILL_COLD_VALUES,
         "%s: %u:%u spills:fills from the LCRA rounds, want at most one of"
         " each per cold value (%u)",
         name, sp->lcra_spills, sp->lcra_fills, SPILL_COLD_VALUES);
   if (nossara) {
      CHECK(sp->lcra_spills == st->spills &&
               sp->spills_d1 + sp->spills_d2 + sp->fills_d1 + sp->fills_d2 == 0,
            "%s: %u of %u spills from the LCRA rounds, %u store(s) and %u"
            " load(s) inside the loop; want all and none",
            name, sp->lcra_spills, st->spills, sp->spills_d1 + sp->spills_d2,
            sp->fills_d1 + sp->fills_d2);
   }

   util_dynarray_fini(&binary);
   ralloc_free(s);
}

static void
sample_path(char *path, size_t path_size, const char *dir, uint64_t hash)
{
   snprintf(path, path_size, "%s" PATH_SEP "%016" PRIx64 ".pnir", dir, hash);
}

struct sample {
   uint64_t hash;
   struct pan_shader_info info;
   /* 溢出的细分统计，编译时经 pan_compile_inputs::spill_stats 取回 */
   struct pan_spill_stats spill[2];
};

/*
 * 编一个着色器并存成样本，再读回重放核对。s 与 ref 是同一个构造函数造出的两份
 * NIR，都做过 lower_for_compile；本函数释放它们。ref 不用 nir_shader_clone 得到：
 * 克隆出的 NIR 的 SSA 编号是重新排的，溢出的着色器会编出不同的代码。
 */
static void
dump_and_replay(const char *dir, nir_shader *s, nir_shader *ref,
                unsigned gpu_id, struct sample *out)
{
   const char *name = s->info.name;
   uint32_t fau_values[PAN_MAX_PUSH], ref_fau_values[PAN_MAX_PUSH];
   struct pan_compile_inputs inputs = test_compile_inputs(gpu_id, fau_values);
   inputs.spill_stats = out->spill;

   /* 序列化在编译之前：编译会改 NIR */
   struct blob blob;
   blob_init(&blob);
   pan_nir_dump_serialize(&blob, s, &inputs);

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   pan_shader_compile(s, &inputs, &binary, &out->info);
   CHECK(binary.size > 0, "%s: empty binary", name);

   /* 加转储之前 pan_shader_compile 对 Bifrost、Valhall 只做下面两步 */
   struct pan_compile_inputs ref_inputs =
      test_compile_inputs(gpu_id, ref_fau_values);
   struct util_dynarray ref_binary = UTIL_DYNARRAY_INIT;
   static struct pan_shader_info ref_info;
   memset(&ref_info, 0, sizeof(ref_info));
   nir_inline_sysval(ref, nir_intrinsic_load_printf_buffer_size,
                     PAN_PRINTF_BUFFER_SIZE - 8);
   bifrost_compile_shader_nir(ref, &ref_inputs, &ref_binary, &ref_info);
   CHECK(ref_binary.size == binary.size &&
            memcmp(ref_binary.data, binary.data, binary.size) == 0,
         "%s: pan_shader_compile gives %u bytes, the bare compiler %u bytes,"
         " or the bytes differ (the dump hook must not change the code)",
         name, binary.size, ref_binary.size);
   util_dynarray_fini(&ref_binary);
   ralloc_free(ref);

   CHECK(pan_nir_dump_save(dir, &blob, s, binary.data, binary.size, &out->info),
         "%s: pan_nir_dump_save failed for dir=%s", name, dir);
   blob_finish(&blob);

   /* 文件名里的散列按编出的二进制算，这里独立算一遍；index.txt 里要有这一行 */
   static struct pan_nir_replay r;
   struct util_dynarray replayed = UTIL_DYNARRAY_INIT;
   char path[1024], hash_text[17], err[256] = "";
   size_t size = 0;

   out->hash = XXH64(binary.data, binary.size, 0);
   snprintf(hash_text, sizeof(hash_text), "%016" PRIx64, out->hash);
   snprintf(path, sizeof(path), "%s" PATH_SEP "index.txt", dir);
   char *index = os_read_file(path, &size);
   const char *line = index ? strstr(index, hash_text) : NULL;
   CHECK(line != NULL && strstr(line, name) != NULL &&
            strstr(line, "MESA_SHADER_COMPUTE") != NULL,
         "%s: %s has no line with hash %s, the stage and the name", name, path,
         hash_text);
   free(index);

   sample_path(path, sizeof(path), dir, out->hash);
   char *data = os_read_file(path, &size);
   CHECK(data != NULL, "%s: cannot read the sample %s", name, path);
   if (data) {
      const bool ok =
         pan_nir_dump_replay(data, size, &replayed, &r, err, sizeof(err));
      CHECK(ok, "%s: replay rejected %s: %s", name, path, err);
      if (ok) {
         CHECK(r.hash == out->hash,
               "%s: replay hash %016" PRIx64 ", file name %016" PRIx64, name,
               r.hash, out->hash);
         CHECK(replayed.size == binary.size &&
                  memcmp(replayed.data, binary.data, binary.size) == 0,
               "%s: replayed binary is %u bytes, original %u bytes, or the"
               " bytes differ",
               name, replayed.size, binary.size);
         CHECK(same_info(&out->info, out->spill, &r.info, r.spill),
               "%s: replay statistics differ from the original compile", name);
         CHECK(r.stage == MESA_SHADER_COMPUTE && strcmp(r.name, name) == 0 &&
                  r.gpu_id == gpu_id && r.bin_size == binary.size,
               "%s: replay reports stage %d name %s gpu_id 0x%x bin_size %zu",
               name, (int)r.stage, r.name, r.gpu_id, r.bin_size);
      }
      free(data);
   }

   const struct valhall_stats *st = &out->info.stats.valhall;
   printf("pan_nir_replay: %-18s hash=%016" PRIx64 " bytes=%u instrs=%u loops=%u"
          " spills=%u fills=%u spill_cost=%u registers=%u threads=%u\n",
          name, out->hash, binary.size, st->instrs, st->loops, st->spills,
          st->fills, st->spill_cost, st->registers_used, st->threads);

   util_dynarray_fini(&replayed);
   util_dynarray_fini(&binary);
   ralloc_free(s);
}

/* ---- 改坏的转储 ---- */

static void
write_file(const char *path, const void *data, size_t size)
{
   FILE *fp = fopen(path, "wb");

   CHECK(fp != NULL, "cannot write %s", path);
   if (fp) {
      CHECK(fwrite(data, 1, size, fp) == size, "short write to %s", path);
      fclose(fp);
   }
}

/* 转储头部各个字的下标，见 pan_nir_dump.h 的文件格式 */
enum {
   WORD_MAGIC = 0,
   WORD_VERSION = 1,
   WORD_POINTER_BYTES = 2,
   WORD_NIR_OPCODES = 3,
   WORD_NIR_INTRINSICS = 4,
   WORD_NIR_TABLE_HASH = 5,
   WORD_GPU_ID = 6,
   WORD_FAU_MAX_AMOUNT = 17,
   /* 架构 9 及以上：字 19 是 valhall.use_ld_var_buf，其后是 SSA 编号表 */
   WORD_DEF_INDEX_WORDS = 20,
   WORD_DEF_COUNT = 22,
};

struct bad_case {
   const char *subdir;   /* 坏样本存到 <坏样本目录>/<subdir>/<散列>.pnir */
   int word;             /* 要改的字，-1 表示不改 */
   uint32_t value;       /* 写进该字的值；xor_value 为 true 时与原值按位异或 */
   bool xor_value;
   enum { SIZE_SAME, SIZE_HALF, SIZE_HEADER_ONLY, SIZE_EXTRA } size;
   const char *reason;   /* 拒绝原因里须有的文字：字段与取值 */
};

static const struct bad_case bad_cases[] = {
   {"bad-magic", WORD_MAGIC, 0x12345678, false, SIZE_SAME, "bad magic: magic=0x12345678"},
   {"bad-version", WORD_VERSION, 77, false, SIZE_SAME, "unsupported version: version=77, this build has 4"},
   /* 既不是 4 也不是 8：32 位与 64 位进程都须拒绝 */
   {"bad-ptr-bytes", WORD_POINTER_BYTES, 2, false, SIZE_SAME,
    "pointer size mismatch: pointer_bytes=2"},
   /* 早于本构建的 mesa 写的转储：指令数不同 */
   {"bad-nir-count", WORD_NIR_OPCODES, 1, false, SIZE_SAME,
    "NIR table mismatch: file has opcodes=1 "},
   /* 指令数相同、指令表的内容不同（指令改名或换位）：只有散列不同。原因里
    * 散列的取值由 check_rejects 另核 */
   {"bad-nir-hash", WORD_NIR_TABLE_HASH, 1, true, SIZE_SAME,
    "NIR table mismatch: file has opcodes="},
   {"truncated", -1, 0, false, SIZE_HALF, "truncated or trailing bytes: nir_size="},
   {"trailing", -1, 0, false, SIZE_EXTRA, "truncated or trailing bytes: nir_size="},
   {"header-only", -1, 0, false, SIZE_HEADER_ONLY, "truncated: size=4"},
   /* 架构 8 没有对应的编译器 */
   {"bad-arch", WORD_GPU_ID, 0x80000000, false, SIZE_SAME, "unknown arch: gpu_id=0x80000000, arch=8"},
   {"bad-fau", WORD_FAU_MAX_AMOUNT, 4096, false, SIZE_SAME, "fau_consts.max_amount out of range: max_amount=4096"},
   {"bad-ssa-words", WORD_DEF_INDEX_WORDS, 0x7fffffff, false, SIZE_SAME, "truncated: def_index_words=2147483647"},
   {"bad-ssa-count", WORD_DEF_COUNT, 1, false, SIZE_SAME, "SSA index table does not fit the NIR: table count=1"},
};

/* 把好样本逐项改坏，各项都须被拒绝；坏样本另存到 bad_dir 下，供程序的退出码
 * 核对用 */
static void
check_rejects(const char *dir, const char *bad_dir, uint64_t hash)
{
   char path[1024];
   size_t size = 0;

   sample_path(path, sizeof(path), dir, hash);
   char *good = os_read_file(path, &size);
   CHECK(good != NULL && size > 64, "cannot read the sample %s", path);
   if (!good)
      return;

   for (unsigned i = 0; i < ARRAY_SIZE(bad_cases); ++i) {
      const struct bad_case *c = &bad_cases[i];
      size_t bad_size = size;
      char *bad = malloc(size + 4);

      memcpy(bad, good, size);
      memset(bad + size, 0, 4);
      uint32_t word = 0;
      if (c->word >= 0) {
         memcpy(&word, bad + 4 * c->word, 4);
         word = c->xor_value ? word ^ c->value : c->value;
         memcpy(bad + 4 * c->word, &word, 4);
      }
      if (c->size == SIZE_HALF)
         bad_size = size / 2;
      else if (c->size == SIZE_HEADER_ONLY)
         bad_size = 4;
      else if (c->size == SIZE_EXTRA)
         bad_size = size + 4;

      struct util_dynarray binary = UTIL_DYNARRAY_INIT;
      static struct pan_nir_replay r;
      char err[256] = "";
      const bool ok =
         pan_nir_dump_replay(bad, bad_size, &binary, &r, err, sizeof(err));
      CHECK(!ok && binary.size == 0, "%s: a broken dump was accepted", c->subdir);
      CHECK(strstr(err, c->reason) != NULL,
            "%s: reject reason is \"%s\", want it to contain \"%s\"", c->subdir,
            err, c->reason);
      if (c->word == WORD_NIR_TABLE_HASH) {
         /* 原因里须有文件里改过的散列，与本构建的散列 */
         struct pan_nir_dump_nir_table table;
         char want[128];

         pan_nir_dump_nir_table(&table);
         snprintf(want, sizeof(want), "table_hash=0x%08" PRIx32, word);
         CHECK(strstr(err, want) != NULL, "%s: reject reason \"%s\" lacks \"%s\"",
               c->subdir, err, want);
         snprintf(want, sizeof(want), "this build has opcodes=%" PRIu32
                  " intrinsics=%" PRIu32 " table_hash=0x%08" PRIx32,
                  table.num_opcodes, table.num_intrinsics, table.table_hash);
         CHECK(strstr(err, want) != NULL, "%s: reject reason \"%s\" lacks \"%s\"",
               c->subdir, err, want);
      }
      printf("pan_nir_replay: reject %-13s %s\n", c->subdir, err);
      util_dynarray_fini(&binary);

      snprintf(path, sizeof(path), "%s" PATH_SEP "%s", bad_dir, c->subdir);
      os_mkdir(path, 0755);
      snprintf(path, sizeof(path), "%s" PATH_SEP "%s" PATH_SEP "%016" PRIx64 ".pnir",
               bad_dir, c->subdir, hash);
      write_file(path, bad, bad_size);
      free(bad);
   }

   free(good);
}

/*
 * 版本 3 的转储（头部没有 NIR 指令表的指纹，开发板上旧驱动写的文件）：读不出
 * 写它的构建的指令表，交给 nir_deserialize 可能在断言里中止，须按版本拒绝。
 * 把好样本去掉指纹三个字、版本写成 3，32 位与 64 位进程都须拒绝，原因里有文件
 * 的版本与本构建的版本。
 */
static void
check_old_version(const char *dir, uint64_t hash)
{
   char path[1024];
   size_t size = 0;

   sample_path(path, sizeof(path), dir, hash);
   char *good = os_read_file(path, &size);
   CHECK(good != NULL && size > 64, "version 3: cannot read the sample %s", path);
   if (!good)
      return;

   const size_t v3_size = size - 12;
   char *v3 = malloc(v3_size);
   const uint32_t version = 3;
   memcpy(v3, good, 4 * WORD_NIR_OPCODES);
   memcpy(v3 + 4 * WORD_VERSION, &version, 4);
   memcpy(v3 + 4 * WORD_NIR_OPCODES, good + 4 * (WORD_NIR_TABLE_HASH + 1),
          size - 4 * (WORD_NIR_TABLE_HASH + 1));

   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   static struct pan_nir_replay r;
   char err[256] = "";
   const bool ok =
      pan_nir_dump_replay(v3, v3_size, &binary, &r, err, sizeof(err));
   CHECK(!ok && binary.size == 0 &&
            strstr(err, "unsupported version: version=3, this build has 4") != NULL,
         "version 3: want a version reject, got %s (%s)",
         ok ? "ok" : "rejected", err);
   printf("pan_nir_replay: version 3 rejected: %s\n", err);

   util_dynarray_fini(&binary);
   free(v3);
   free(good);
}

/*
 * 别的指针字节数的进程写出的转储（开发板上 64 位驱动写的样本，在 32 位构建里）
 * 不能在本进程重编：读头部，确认被拒绝的原因正是指针字节数，写一行跳过的原因，
 * 返回 true。可以重编的返回 false。what 是写在日志里的用途。
 */
static bool
foreign_pointer_size(const char *what, const char *path, const void *data,
                     size_t size)
{
   struct pan_nir_dump dump;
   char err[256] = "";

   if (pan_nir_dump_read(data, size, &dump, err, sizeof(err)) ||
       strstr(err, "pointer size mismatch") == NULL)
      return false;

   /* 只有 32 位构建读 64 位写出的样本这一种情形是预期内的 */
   CHECK(sizeof(void *) == 4 &&
            strstr(err, "pointer size mismatch: pointer_bytes=8") != NULL,
         "%s: %s rejected: %s", what, path, err);
   printf("pan_nir_replay: %s skipped on this %u-bit build: %s: %s\n", what,
          (unsigned)sizeof(void *) * 8, path, err);
   return true;
}

/* ---- 上一次运行留下的样本 ---- */

/* 按 dir/index.txt 里记的散列删掉 dir 与坏样本目录里的样本，再删 index.txt。
 * 编译器的改动会让散列变化，旧样本留着就会被当成不符 */
static void
remove_old_samples(const char *dir, const char *bad_dir)
{
   char path[1024];
   size_t size = 0;

   snprintf(path, sizeof(path), "%s" PATH_SEP "index.txt", dir);
   char *index = os_read_file(path, &size);
   if (!index)
      return;
   remove(path);

   for (const char *line = index; line[0];) {
      const uint64_t hash = strtoull(line, NULL, 16);

      sample_path(path, sizeof(path), dir, hash);
      remove(path);
      for (unsigned i = 0; i < ARRAY_SIZE(bad_cases); ++i) {
         snprintf(path, sizeof(path),
                  "%s" PATH_SEP "%s" PATH_SEP "%016" PRIx64 ".pnir", bad_dir,
                  bad_cases[i].subdir, hash);
         remove(path);
      }

      const char *end = strchr(line, '\n');
      if (!end)
         break;
      line = end + 1;
   }

   free(index);
}

/* ---- pan_nir_replay 程序的退出码与输出 ---- */

static int
run_tool(const char *tool, const char *input, const char *out_dir,
         const char *tag, char **csv, char **err)
{
   char cmd[4096], csv_path[1024], err_path[1024];
   size_t size;

   snprintf(csv_path, sizeof(csv_path), "%s" PATH_SEP "%s.csv", out_dir, tag);
   snprintf(err_path, sizeof(err_path), "%s" PATH_SEP "%s.err", out_dir, tag);
   /* Windows 的命令解释器会去掉整条命令最外面的一对引号，所以再包一层 */
   snprintf(cmd, sizeof(cmd),
            DETECT_OS_WINDOWS ? "\"\"%s\" \"%s\" > \"%s\" 2> \"%s\"\""
                              : "\"%s\" \"%s\" > \"%s\" 2> \"%s\"",
            tool, input, csv_path, err_path);

   int status = system(cmd);
#if !DETECT_OS_WINDOWS
   status = (status >> 8) & 0xff;
#endif

   *csv = os_read_file(csv_path, &size);
   *err = os_read_file(err_path, &size);
   CHECK(*csv && *err, "%s: cannot read %s or %s", tag, csv_path, err_path);
   return status;
}

static unsigned
count_lines(const char *text)
{
   unsigned n = 0;

   for (const char *c = text; *c; c++)
      n += *c == '\n';
   return n;
}

static void
check_tool(const char *tool, const char *dir, const char *bad_dir,
           const char *out_dir, const struct sample *samples)
{
   char *csv = NULL, *err = NULL;
   char want[128];

   int status = run_tool(tool, dir, out_dir, "good", &csv, &err);
   CHECK(status == 0, "tool on %s: exit code %d, want 0", dir, status);
   if (csv && err) {
      CHECK(strstr(err, "total=2 match=2 mismatch=0 rejected=0") != NULL,
            "tool on %s: summary is \"%s\"", dir, err);
      CHECK(count_lines(csv) == 3 && strncmp(csv, "hash,stage,name,status,", 23) == 0,
            "tool on %s: want a header and 2 rows, got:\n%s", dir, csv);

      /* 两行按散列从小到大 */
      const uint64_t lo = MIN2(samples[0].hash, samples[1].hash);
      const uint64_t hi = MAX2(samples[0].hash, samples[1].hash);
      snprintf(want, sizeof(want), "\n%016" PRIx64 ",MESA_SHADER_COMPUTE,", lo);
      const char *first = strstr(csv, want);
      snprintf(want, sizeof(want), "\n%016" PRIx64 ",MESA_SHADER_COMPUTE,", hi);
      const char *second = strstr(csv, want);
      CHECK(first && second && first < second,
            "tool on %s: rows are not sorted by file name:\n%s", dir, csv);

      /* 溢出的那个着色器这一行的七项统计 */
      const struct valhall_stats *st = &samples[1].info.stats.valhall;
      snprintf(want, sizeof(want),
               "\n%016" PRIx64 ",MESA_SHADER_COMPUTE,replay-spill-loop,match,"
               "%u,%u,%u,%u,%u,%u,%u,",
               samples[1].hash, st->instrs, st->loops, st->spills, st->fills,
               st->spill_cost, st->registers_used, st->threads);
      const char *row = strstr(csv, want);
      CHECK(row != NULL, "tool on %s: no row \"%s\" in:\n%s", dir, want + 1,
            csv);

      /* 表头与这一行都以细分的各列结尾，列的次序与字段表相同。行尾可能是
       * 回车加换行 */
      char detail[512];
      int n = 0;
#define X(field) n += snprintf(detail + n, sizeof(detail) - n, "," #field);
      PAN_SPILL_STATS_FIELDS(X)
#undef X
      const char *eol = csv + strcspn(csv, "\r\n");
      CHECK(eol - csv > n && strncmp(eol - n, detail, n) == 0,
            "tool on %s: the header does not end with \"%s\"", dir, detail);

      n = 0;
#define X(field)                                                               \
   n += snprintf(detail + n, sizeof(detail) - n, ",%u",                        \
                 samples[1].spill[0].field);
      PAN_SPILL_STATS_FIELDS(X)
#undef X
      if (row) {
         eol = row + 1 + strcspn(row + 1, "\r\n");
         CHECK(eol - row > n && strncmp(eol - n, detail, n) == 0,
               "tool on %s: the replay-spill-loop row does not end with"
               " \"%s\"",
               dir, detail);
      }
   }
   free(csv);
   free(err);

   status = run_tool(tool, bad_dir, out_dir, "bad", &csv, &err);
   CHECK(status == 1, "tool on %s: exit code %d, want 1", bad_dir, status);
   if (csv && err) {
      snprintf(want, sizeof(want), "total=%u match=0 mismatch=0 rejected=%u",
               (unsigned)ARRAY_SIZE(bad_cases), (unsigned)ARRAY_SIZE(bad_cases));
      CHECK(strstr(err, want) != NULL, "tool on %s: summary is not \"%s\":\n%s",
            bad_dir, want, err);
      for (unsigned i = 0; i < ARRAY_SIZE(bad_cases); ++i) {
         CHECK(strstr(err, bad_cases[i].reason) != NULL &&
                  strstr(err, bad_cases[i].subdir) != NULL,
               "tool on %s: no reject line with \"%s\" for %s:\n%s", bad_dir,
               bad_cases[i].reason, bad_cases[i].subdir, err);
      }
      CHECK(count_lines(csv) == 1 + ARRAY_SIZE(bad_cases) &&
               strstr(csv, ",REJECTED,") != NULL,
            "tool on %s: want a header and %u REJECTED rows, got:\n%s", bad_dir,
            (unsigned)ARRAY_SIZE(bad_cases), csv);
   }
   free(csv);
   free(err);
}

/* ---- IDVS 顶点着色器的两行 ---- */

static int
vs_type_size(const struct glsl_type *type, bool bindless)
{
   return glsl_count_attribute_slots(type, false);
}

/* 视口变换读的两条系统值换成常数：离线编译没有驱动给它们降低 */
static bool
inline_viewport_sysvals(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_viewport_scale &&
       intr->intrinsic != nir_intrinsic_load_viewport_offset)
      return false;

   b->cursor = nir_before_instr(&intr->instr);
   nir_def_replace(&intr->def, nir_imm_vec3(b, 512.0f, 256.0f, 0.5f));
   return true;
}

/*
 * 写位置与一个 vec4 varying 的顶点着色器，按驱动的次序降到 store_output：输出换成
 * 临时变量、预处理、分配 I/O 位置、降 I/O、后处理（视口变换），再把视口系统值换成
 * 常数。开发板 GPU 号的 Valhall 按 IDVS 编成位置与 varying 两段。
 */
static nir_shader *
build_idvs_vertex_shader(unsigned gpu_id)
{
   nir_builder b = nir_builder_init_simple_shader(
      MESA_SHADER_VERTEX,
      pan_get_nir_shader_compiler_options(pan_arch(gpu_id)),
      "replay-idvs-vertex");
   nir_shader *s = b.shader;

   nir_variable *pos = nir_variable_create(s, nir_var_shader_out,
                                           glsl_vec4_type(), "gl_Position");
   pos->data.location = VARYING_SLOT_POS;
   nir_variable *color =
      nir_variable_create(s, nir_var_shader_out, glsl_vec4_type(), "color");
   color->data.location = VARYING_SLOT_VAR0;

   nir_store_var(&b, pos, nir_imm_vec4(&b, 0.25f, -0.5f, 0.75f, 1.0f), 0xf);
   nir_store_var(&b, color, nir_imm_vec4(&b, 1.0f, 0.5f, 0.25f, 1.0f), 0xf);
   s->info.outputs_written = VARYING_BIT_POS | VARYING_BIT_VAR(0);

   nir_lower_io_vars_to_temporaries(s, nir_shader_get_entrypoint(s),
                                    nir_var_shader_out);
   nir_lower_system_values(s);
   pan_preprocess_nir(s, gpu_id);
   nir_assign_io_var_locations(s, nir_var_shader_out);
   nir_lower_io(s, nir_var_shader_out, vs_type_size, 0);
   pan_postprocess_nir(s, gpu_id);
   nir_shader_intrinsics_pass(s, inline_viewport_sysvals,
                              nir_metadata_control_flow, NULL);
   return s;
}

/*
 * Some shaders optimize away the PSIZ store_output (for example when no
 * other position output remains), yet nir->info.outputs_written still has
 * the PSIZ bit set. The old code asserted write != NULL when looking for
 * the STORE_I16 (BI_SEG_POS) to patch out. Build that state: a non-internal
 * vertex shader writing POS/VAR0 with the PSIZ bit set. It must compile
 * without crashing and leave no_psiz_offset at 0; the test also proves the
 * PSIZ bit alone does not disable IDVS.
 */
static void
check_psiz_without_store(void)
{
   const char *name = "psiz-output-without-store";
   uint32_t fau_values[PAN_MAX_PUSH];
   struct pan_compile_inputs inputs =
      test_compile_inputs(GPU_ID_BOARD, fau_values);
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   static struct pan_shader_info info;

   memset(&info, 0, sizeof(info));

   nir_shader *s = build_idvs_vertex_shader(GPU_ID_BOARD);
   s->info.internal = false;
   s->info.outputs_written |= VARYING_BIT_PSIZ;
   bifrost_compile_shader_nir(s, &inputs, &binary, &info);

   CHECK(binary.size > 0, "%s: empty binary", name);
   CHECK(info.vs.idvs,
         "%s: IDVS was disabled, the position variant was not compiled", name);
   CHECK(info.vs.no_psiz_offset == 0,
         "%s: no_psiz_offset is %u, want 0 when there is no PSIZ store to"
         " patch out", name, info.vs.no_psiz_offset);

   util_dynarray_fini(&binary);
   ralloc_free(s);
}

static void
check_idvs_rows(const char *tool, const char *dir, const char *bad_dir,
                const char *out_dir)
{
   const char *name = "replay-idvs-vertex";
   static struct pan_shader_info info;
   struct pan_spill_stats spill[2];
   uint32_t fau_values[PAN_MAX_PUSH];
   struct pan_compile_inputs inputs =
      test_compile_inputs(GPU_ID_BOARD, fau_values);
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct blob blob;
   char want[512];

   os_mkdir(dir, 0755);
   remove_old_samples(dir, bad_dir);

   memset(&info, 0, sizeof(info));
   memset(spill, 0, sizeof(spill));
   inputs.spill_stats = spill;

   nir_shader *s = build_idvs_vertex_shader(GPU_ID_BOARD);

   blob_init(&blob);
   pan_nir_dump_serialize(&blob, s, &inputs);
   pan_shader_compile(s, &inputs, &binary, &info);
   CHECK(binary.size > 0, "%s: empty binary", name);
   CHECK(info.vs.idvs && info.vs.secondary_enable &&
            info.vs.secondary_offset != 0,
         "%s: idvs %u secondary_enable %u secondary_offset %u, want a separate"
         " varying shader",
         name, info.vs.idvs, info.vs.secondary_enable,
         info.vs.secondary_offset);
   CHECK(pan_nir_dump_save(dir, &blob, s, binary.data, binary.size, &info),
         "%s: pan_nir_dump_save failed for dir=%s", name, dir);
   blob_finish(&blob);

   const uint64_t hash = XXH64(binary.data, binary.size, 0);
   char *csv = NULL, *err = NULL;
   const int status = run_tool(tool, dir, out_dir, "idvs", &csv, &err);

   CHECK(status == 0, "tool on %s: exit code %d, want 0", dir, status);
   if (csv && err) {
      CHECK(count_lines(csv) == 3,
            "tool on %s: want a header, the position row and the varying row,"
            " got:\n%s",
            dir, csv);

      const struct valhall_stats *p = &info.stats.valhall;
      snprintf(want, sizeof(want),
               "\n%016" PRIx64 ",MESA_SHADER_VERTEX,%s,match,"
               "%u,%u,%u,%u,%u,%u,%u,",
               hash, name, p->instrs, p->loops, p->spills, p->fills,
               p->spill_cost, p->registers_used, p->threads);
      CHECK(strstr(csv, want) != NULL, "tool on %s: no row \"%s\" in:\n%s",
            dir, want + 1, csv);

      const struct valhall_stats *v = &info.stats_idvs_varying.valhall;
      snprintf(want, sizeof(want),
               "\n%016" PRIx64 ",vertex.varying,%s,match,"
               "%u,%u,%u,%u,%u,%u,%u,",
               hash, name, v->instrs, v->loops, v->spills, v->fills,
               v->spill_cost, v->registers_used, v->threads);
      const char *row = strstr(csv, want);
      CHECK(row != NULL, "tool on %s: no row \"%s\" in:\n%s", dir, want + 1,
            csv);

      /* varying 一行以 varying 一段的溢出细分结尾。行尾可能是回车加换行 */
      char detail[512];
      int n = 0;
#define X(field)                                                               \
   n += snprintf(detail + n, sizeof(detail) - n, ",%u", spill[1].field);
      PAN_SPILL_STATS_FIELDS(X)
#undef X
      if (row) {
         const char *eol = row + 1 + strcspn(row + 1, "\r\n");
         CHECK(eol - row > n && strncmp(eol - n, detail, n) == 0,
               "tool on %s: the vertex.varying row does not end with \"%s\"",
               dir, detail);
      }
   }

   printf("pan_nir_replay: %-18s hash=%016" PRIx64 " bytes=%u varying_offset=%u"
          " position_instrs=%u varying_instrs=%u\n",
          name, hash, binary.size, info.vs.secondary_offset,
          info.stats.valhall.instrs, info.stats_idvs_varying.valhall.instrs);

   free(csv);
   free(err);
   util_dynarray_fini(&binary);
   ralloc_free(s);
}

/* ---- 真实样本：驱动的编译路径写出的一份转储 ---- */

/*
 * 真实样本重编后的期望值。样本是 llama.cpp 读提示词用的矩阵乘管线
 * matmul_q4_0_q8_1 的中档分块，由驱动建计算管线的路径编译、编译入口写出
 * （电脑上用 panvk_spv_to_pnir 造，GPU 号是本板的 0xa8670005，开发板实测）。
 * 它有四个循环、两层嵌套，预溢出与逐次溢出都有。
 *
 * 寄存器分配规则、指令选择等的改动使这个着色器的二进制变化时，只更新这一处：
 * 运行单测，把输出里 "real sample" 一行的取值照填。样本文件不改名：文件名记的是
 * 造这份转储时的散列，hash 一项在编译器没有改动这个着色器时与文件名相同。
 *
 * mesa 的 NIR 指令表变了（增删或改动指令）时，源码树里的三份转储按"NIR table
 * mismatch"被拒绝，要用当前构建的 panvk_spv_to_pnir 从同一份 SPIR-V 与旁注重新
 * 写出，文件名随之换成新的散列（meson.build 的参数一并改）。重写的命令见
 * rk3588gpu-win/docs/compute/ai-inference/bench/testing.md 的"单测"一节。
 */
static const struct {
   const char *name;
   uint64_t hash;
   unsigned bin_size, instrs, loops, spills, fills, spill_cost, registers,
      threads;
} real_sample_expect = {
   .name = "matmul_q4_0_q8_1_1",
   .hash = 0xbed91cb7aae9c8c1ull,
   .bin_size = 15232,
   .instrs = 1888,
   .loops = 4,
   .spills = 59,
   .fills = 80,
   .spill_cost = 3420,
   .registers = 64,
   .threads = 1,
};

/*
 * 读入真实样本并重编。不随分配规则变化的性质直接核：读得进、编得完、GPU 号与
 * 名字、有循环、有溢出、细分的恒等式、同一份转储编两次的二进制相同。随分配规则
 * 变化的取值与 real_sample_expect 比。
 */
static void
check_real_sample(const char *path)
{
   static struct pan_nir_replay r, again;
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   struct util_dynarray binary_again = UTIL_DYNARRAY_INIT;
   char err[256] = "";
   size_t size = 0;

   /* 文件名是 <16 位十六进制散列>.pnir */
   const char *base = path;
   for (const char *c = path; *c; c++) {
      if (*c == '/' || *c == '\\')
         base = c + 1;
   }
   char *end = NULL;
   const uint64_t file_hash = strtoull(base, &end, 16);
   CHECK(end == base + 16 && strcmp(end, ".pnir") == 0,
         "real sample: file name %s is not 16 hex digits and .pnir", base);

   char *data = os_read_file(path, &size);
   CHECK(data != NULL, "real sample: cannot read %s", path);
   if (!data)
      return;
   if (foreign_pointer_size("real sample", path, data, size)) {
      free(data);
      return;
   }

   const bool ok =
      pan_nir_dump_replay(data, size, &binary, &r, err, sizeof(err));
   CHECK(ok, "real sample: replay rejected %s: %s", path, err);
   if (ok) {
      const struct valhall_stats *st = &r.info.stats.valhall;

      printf("pan_nir_replay: real sample %s file=%016" PRIx64
             " hash=0x%016" PRIx64 " bin_size=%zu instrs=%u loops=%u spills=%u"
             " fills=%u spill_cost=%u registers=%u threads=%u\n",
             r.name, file_hash, r.hash, r.bin_size, st->instrs, st->loops,
             st->spills, st->fills, st->spill_cost, st->registers_used,
             st->threads);

      CHECK(r.gpu_id == GPU_ID_BOARD && r.stage == MESA_SHADER_COMPUTE &&
               strcmp(r.name, real_sample_expect.name) == 0,
            "real sample: gpu_id 0x%x stage %d name %s", r.gpu_id,
            (int)r.stage, r.name);
      CHECK(binary.size > 0 && r.bin_size == binary.size &&
               r.hash == XXH64(binary.data, binary.size, 0),
            "real sample: binary is %u bytes, replay reports %zu bytes and"
            " hash %016" PRIx64,
            binary.size, r.bin_size, r.hash);
      CHECK(r.info.stats.isa == PAN_STAT_VALHALL && st->loops >= 2,
            "real sample: %u loop(s), want at least 2", st->loops);
      CHECK(st->spills > 0 && st->fills > 0,
            "real sample: %u:%u spills:fills, want both", st->spills,
            st->fills);
      CHECK(st->threads == 1 || st->threads == 2,
            "real sample: %u threads, want 1 or 2", st->threads);
      check_spill_identities(r.name, " (real sample)", &r.info, r.spill);
      check_all_configs_tried(r.name, &r.spill[0]);

      /* 编译器不能有跨着色器的残留状态：同一份转储再编一遍，结果相同 */
      const bool ok_again = pan_nir_dump_replay(data, size, &binary_again,
                                                &again, err, sizeof(err));
      CHECK(ok_again && binary_again.size == binary.size &&
               memcmp(binary_again.data, binary.data, binary.size) == 0 &&
               same_info(&r.info, r.spill, &again.info, again.spill),
            "real sample: compiling the same dump twice gives different"
            " results");

      /* 随分配规则变化的取值 */
      CHECK(r.hash == real_sample_expect.hash &&
               r.bin_size == real_sample_expect.bin_size &&
               st->instrs == real_sample_expect.instrs &&
               st->loops == real_sample_expect.loops &&
               st->spills == real_sample_expect.spills &&
               st->fills == real_sample_expect.fills &&
               st->spill_cost == real_sample_expect.spill_cost &&
               st->registers_used == real_sample_expect.registers &&
               st->threads == real_sample_expect.threads,
            "real sample: the compiler output changed; if that is intended,"
            " copy the values of the \"real sample\" line above into"
            " real_sample_expect (expected hash=0x%016" PRIx64 " bin_size=%u"
            " instrs=%u loops=%u spills=%u fills=%u spill_cost=%u"
            " registers=%u threads=%u)",
            real_sample_expect.hash, real_sample_expect.bin_size,
            real_sample_expect.instrs, real_sample_expect.loops,
            real_sample_expect.spills, real_sample_expect.fills,
            real_sample_expect.spill_cost, real_sample_expect.registers,
            real_sample_expect.threads);
   }

   util_dynarray_fini(&binary_again);
   util_dynarray_fini(&binary);
   free(data);
}

/* ---- 编译结果与 IR 验证是否运行无关 ---- */

/* 设或去掉本进程的环境变量 BIFROST_MESA_DEBUG，其后起的子进程继承它。value 为
 * NULL 时去掉。本进程的编译器此前已读过这个变量，不受影响 */
static void
set_debug_env(const char *value)
{
#if DETECT_OS_WINDOWS
   _putenv_s("BIFROST_MESA_DEBUG", value ? value : "");
#else
   if (value)
      setenv("BIFROST_MESA_DEBUG", value, 1);
   else
      unsetenv("BIFROST_MESA_DEBUG");
#endif
}

/* pan_nir_replay 的 CSV 里第一行数据的 replay_hash 列（按表头找列）。找不到时
 * 返回 0 */
static uint64_t
csv_replay_hash(const char *csv)
{
   const size_t header_len = strcspn(csv, "\r\n");
   const char *row = csv + header_len;
   unsigned col = 0, want = ~0u;

   row += strspn(row, "\r\n");
   for (const char *c = csv; c < csv + header_len; c += strcspn(c, ",") + 1) {
      const size_t len = MIN2(strcspn(c, ","), header_len - (c - csv));

      if (len == strlen("replay_hash") && strncmp(c, "replay_hash", len) == 0)
         want = col;
      col++;
   }

   for (col = 0; *row && *row != '\r' && *row != '\n'; col++) {
      if (col == want)
         return strtoull(row, NULL, 16);
      row += strcspn(row, ",\r\n");
      if (*row == ',')
         row++;
   }

   return 0;
}

/*
 * 同一份转储在 IR 验证开与关时编出的二进制相同。开的一边在本进程里编：调试
 * 构建（没有 NDEBUG）里 bi_validate 在编译的各步之间运行。关的一边由
 * pan_nir_replay 程序编，它的 BIFROST_MESA_DEBUG 在本进程的之上另加 novalidate，
 * 与发布构建一样不运行 bi_validate：编译器在一个进程里只读一次这个变量，所以另起
 * 进程。bi_validate 会做一次活跃性分析，分析的结果不能影响其后的各步（见单测
 * bifrost_liveness_state）。发布构建里两边都不运行 bi_validate，本项必然通过。
 *
 * n 只用来给子进程的输出文件起不同的名字。
 */
static void
check_validate_independent(const char *tool, const char *out_dir,
                           const char *path, unsigned n)
{
   static struct pan_nir_replay r;
   struct util_dynarray binary = UTIL_DYNARRAY_INIT;
   char err[256] = "", tag[32], value[256];
   char *csv = NULL, *errs = NULL;
   size_t size = 0;

   char *data = os_read_file(path, &size);
   CHECK(data != NULL, "validate on/off: cannot read %s", path);
   if (!data)
      return;
   if (foreign_pointer_size("validate on/off", path, data, size)) {
      free(data);
      return;
   }

   const bool ok =
      pan_nir_dump_replay(data, size, &binary, &r, err, sizeof(err));
   CHECK(ok, "validate on/off: replay rejected %s: %s", path, err);

   const char *debug = getenv("BIFROST_MESA_DEBUG");
   char *saved = debug ? strdup(debug) : NULL;
   snprintf(value, sizeof(value), "%s%snovalidate", saved ? saved : "",
            saved && saved[0] ? "," : "");
   snprintf(tag, sizeof(tag), "novalidate-%u", n);

   set_debug_env(value);
   const int status = run_tool(tool, path, out_dir, tag, &csv, &errs);
   set_debug_env(saved);
   free(saved);

   if (ok && csv && errs) {
      const uint64_t off = csv_replay_hash(csv);

      printf("pan_nir_replay: validate on/off %s %s on=%016" PRIx64
             " off=%016" PRIx64 "\n",
             r.name, path, r.hash, off);
      /* 退出码 1 是散列与文件名不同（MISMATCH），编译器改过分配规则之后正常 */
      CHECK(status == 0 || status == 1,
            "validate on/off: tool with %s on %s: exit code %d:\n%s", value,
            path, status, errs);
      CHECK(off == r.hash,
            "validate on/off: %s (%s) compiles to %016" PRIx64
            " with IR validation and to %016" PRIx64 " with %s",
            r.name, path, r.hash, off, value);
   }

   free(csv);
   free(errs);
   util_dynarray_fini(&binary);
   free(data);
}

int
main(int argc, char **argv)
{
   const char *dir = argc > 1 ? argv[1] : "pan_nir_replay_samples";
   const char *tool = argc > 2 ? argv[2] : NULL;
   const char *real_sample = argc > 3 ? argv[3] : NULL;
   char bad_dir[1024], out_dir[1024], idvs_dir[1024];

   /* 断言中止时已检查的用例仍要显示出来 */
   setvbuf(stdout, NULL, _IONBF, 0);
   glsl_type_singleton_init_or_ref();
   check_psiz_without_store();

   snprintf(bad_dir, sizeof(bad_dir), "%s-bad", dir);
   snprintf(out_dir, sizeof(out_dir), "%s-out", dir);
   snprintf(idvs_dir, sizeof(idvs_dir), "%s-idvs", dir);
   os_mkdir(dir, 0755);
   os_mkdir(bad_dir, 0755);
   os_mkdir(out_dir, 0755);
   remove_old_samples(dir, bad_dir);

   static struct sample samples[2];

   const char *debug = getenv("BIFROST_MESA_DEBUG");
   if (debug && strstr(debug, "nossara")) {
      uint32_t fau_values[PAN_MAX_PUSH];
      struct pan_compile_inputs inputs =
         test_compile_inputs(GPU_ID_BOARD, fau_values);
      struct util_dynarray binary = UTIL_DYNARRAY_INIT;
      nir_shader *s =
         build_spill_loop_shader(GPU_ID_BOARD, SPILL_LOOP_LIVE_VALUES, 0);

      inputs.spill_stats = samples[0].spill;
      lower_for_compile(s, GPU_ID_BOARD);
      pan_shader_compile(s, &inputs, &binary, &samples[0].info);
      CHECK(binary.size > 0, "replay-spill-loop: empty binary");
      check_spill_detail("replay-spill-loop", &samples[0].info,
                         samples[0].spill, true);
      check_spill_choice(true);

      util_dynarray_fini(&binary);
      ralloc_free(s);
      glsl_type_singleton_decref();
      if (failures) {
         printf("pan_nir_replay: %d check(s) failed\n", failures);
         return 1;
      }

      printf("pan_nir_replay: all checks passed (nossara)\n");
      return 0;
   }

   nir_shader *simple = build_simple_shader(GPU_ID_BOARD);
   nir_shader *simple_ref = build_simple_shader(GPU_ID_BOARD);
   lower_for_compile(simple, GPU_ID_BOARD);
   lower_for_compile(simple_ref, GPU_ID_BOARD);
   dump_and_replay(dir, simple, simple_ref, GPU_ID_BOARD, &samples[0]);
   CHECK(samples[0].info.stats.valhall.spills == 0 &&
            samples[0].info.stats.valhall.loops == 0,
         "replay-simple: %u spill(s) and %u loop(s), want 0 and 0",
         samples[0].info.stats.valhall.spills,
         samples[0].info.stats.valhall.loops);

   nir_shader *spill =
      build_spill_loop_shader(GPU_ID_BOARD, SPILL_LOOP_LIVE_VALUES, 0);
   nir_shader *spill_ref =
      build_spill_loop_shader(GPU_ID_BOARD, SPILL_LOOP_LIVE_VALUES, 0);
   lower_for_compile(spill, GPU_ID_BOARD);
   lower_for_compile(spill_ref, GPU_ID_BOARD);
   const unsigned live =
      count_loop_header_words(&nir_shader_get_entrypoint(spill)->body);
   CHECK(live >= SPILL_LOOP_LIVE_VALUES,
         "replay-spill-loop: %u 32-bit value(s) live around the loop, want at"
         " least %u",
         live, SPILL_LOOP_LIVE_VALUES);
   dump_and_replay(dir, spill, spill_ref, GPU_ID_BOARD, &samples[1]);
   CHECK(samples[1].info.stats.valhall.spills > 0 &&
            samples[1].info.stats.valhall.fills > 0 &&
            samples[1].info.stats.valhall.loops >= 1,
         "replay-spill-loop: %u:%u spills:fills and %u loop(s), want spills,"
         " fills and a loop",
         samples[1].info.stats.valhall.spills,
         samples[1].info.stats.valhall.fills,
         samples[1].info.stats.valhall.loops);
   printf("pan_nir_replay: replay-spill-loop has %u 32-bit values live around"
          " the loop\n",
          live);
   check_spill_detail("replay-spill-loop", &samples[1].info, samples[1].spill,
                      false);
   check_spill_choice(false);

   /* 不溢出的着色器：细分里除 demand 与 ra32_ok 外都是 0，调度与分配只编一遍 */
   {
      struct pan_spill_stats want = {
         .demand = samples[0].spill[0].demand,
         .ra32_ok = 1,
         .passes = 1,
      };
      CHECK(memcmp(&samples[0].spill[0], &want, sizeof(want)) == 0 &&
               want.demand > 0 && want.demand <= 32,
            "replay-simple: spill detail is not all 0 besides demand %u,"
            " ra32_ok %u and passes %u (want 1)",
            samples[0].spill[0].demand, samples[0].spill[0].ra32_ok,
            samples[0].spill[0].passes);
   }

   CHECK(samples[0].hash != samples[1].hash, "both shaders have the same hash");
   check_rejects(dir, bad_dir, samples[0].hash);
   check_old_version(dir, samples[0].hash);

   if (tool) {
      check_tool(tool, dir, bad_dir, out_dir, samples);
      check_idvs_rows(tool, idvs_dir, bad_dir, out_dir);
   }

   if (real_sample)
      check_real_sample(real_sample);

   /* IR 验证开与关编出的二进制相同：真实样本，与第四个参数起的各份转储 */
   if (tool) {
      unsigned n = 0;

      if (real_sample)
         check_validate_independent(tool, out_dir, real_sample, n++);
      for (int i = 4; i < argc; ++i)
         check_validate_independent(tool, out_dir, argv[i], n++);
   }

   glsl_type_singleton_decref();

   if (failures) {
      printf("pan_nir_replay: %d check(s) failed\n", failures);
      return 1;
   }

   printf("pan_nir_replay: all checks passed\n");
   return 0;
}
