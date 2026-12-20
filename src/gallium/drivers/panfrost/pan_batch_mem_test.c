/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 批次的线程栈块与工作组共享内存块按多大建、什么时候换（pan_batch_mem.h），主机单测。
 *
 * 判定是 pan_batch_mem.h 的纯函数，pan_job.c 的 panfrost_batch_get_scratchpad /
 * panfrost_batch_get_shared_memory 调这一份（细分链在第一个作业派发之前经 pan_csf.c 的
 * csf_tess_take_stack 取一次线程栈块，走的也是 panfrost_batch_get_scratchpad）。这里按驱动的次序把一个批次里各步的请求依次传入给它，整块字节数用 libpanfrost
 * 的同一组换算（pan_get_total_stack_size、pan_calc_wls_instances、
 * pan_calc_total_wls_size），BO 大小按 pan_bo.c 的 panfrost_bo_create 对齐到 4096。每组
 * 核三件事：
 *   - 每一步的作业取得的块不小于它自己的需求（派发时取块的作业按程序自己的请求，批提交
 *     按 stack_size）；
 *   - 建块与换块的次数、最后那一块的大小；
 *   - 改前的写法（第一次按这一步的请求建块，之后只断言"已有块不小于请求"）在这组输入上
 *     撞不撞断言。开发板上撞过的那一组，改前的写法必须撞。
 *
 * 真实输入：
 *   - 开发板 GPU 的参数取自内核驱动的启动日志：shader_present 0x50005，线程寄存器
 *     "thread 00000800 00000400 00000400 04010000"（开发板实测）。gallium 的
 *     thread_tls_alloc 取 pan_query_thread_tls_alloc（2048），核号范围取
 *     pan_query_core_count（19）。
 *   - 细分器内核与前缀和的程序信息取自 mesa/pregen/libpan_shaders_v10.c（第 3 个字是
 *     tls_size，第 4 个字是 wls_size）：panlib_tess_tri 3600、panlib_tess_quad 6032、
 *     panlib_tess_isoline 0；panlib_tess_prefix_sum 与 panlib_gs_prefix_sum 的线程栈为 0、
 *     共享内存 192 字节。两个前缀和的工作组宽度都是 16 × 16（src/panfrost/libpan 的
 *     tessellation.cl 与 geometry.cl）。细分前缀和一次 1 个工作组，几何前缀和的工作组数
 *     是几何着色器的计数字数，取 1～4（src/poly/nir/poly_nir_lower_gs.c：发射数不是常量
 *     的流每个一个字，最多 4 个流）。
 *   - 开发板上那一笔（包，fl11probe -tess 的第一项 tess_domain_so，三角形
 *     域、整数划分）：细分链计入批次的线程栈取三角形域内核的 tls_size 3600，三个派发
 *     程序的日志只报 32 个寄存器、没有线程栈，按 0 计。调试构建在 pan_job.c 的
 *     "panfrost_bo_size(batch->scratchpad) >= size" 断言（开发板实测）。
 *   - 每线程字节数按 pan_get_total_stack_size 上取 2 的幂：三角形域 3600 → 4 KiB，四边形
 *     域 6032 → 8 KiB，等值线域不用线程栈。按开发板的 2048 与 19 算，整块分别是
 *     0x9800000（152 MiB）与 0x13000000（304 MiB）。
 *   - 几何链程序线程栈大于 8 KiB、同批后一笔绘制的线程栈更大，这两组是设想值（开发板上
 *     还没有遇到），用来核"已有块不够时另建一块换上"这一条。
 * 文档：D11-TESS-CHAIN
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "kmod/pan_kmod.h"
#include "pan_desc.h"
#include "pan_encoder.h"
#include "pan_props.h"

#include "pan_batch_mem.h"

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

/* 预编译程序的线程栈与共享内存（mesa/pregen/libpan_shaders_v10.c 的程序信息） */
#define TESS_TRI_TLS     3600u
#define TESS_QUAD_TLS    6032u
#define TESS_ISOLINE_TLS 0u
#define PREFIX_SUM_WLS   192u
#define PREFIX_SUM_WG    256u

/* 细分链计入批次的线程栈：取细分内核自己的 tls_size（pan_csf.c 的
 * csf_tess_take_stack 读预编译程序信息，只有这一个来源），三个派发程序没有线程栈 */
#define TESS_TRI_STACK  TESS_TRI_TLS
#define TESS_QUAD_STACK TESS_QUAD_TLS

static struct pan_kmod_dev_props
board_props(void)
{
   return (struct pan_kmod_dev_props){
      .shader_present = 0x50005,
      .max_threads_per_core = 0x800,
      .max_tasks_per_core = 0x04010000 >> 24,
      .max_threads_per_wg = 0x400,
      .max_tls_instance_per_core = 0x800,
   };
}

static unsigned board_tls_alloc;
static unsigned board_core_id_range;

/* BO 的实际大小：panfrost_bo_create 把请求按 4096 对齐 */
static uint64_t
bo_size(uint64_t size)
{
   return (size + 4095u) & ~(uint64_t)4095u;
}

/* 批次上的一块临时内存：have 是当前块的 BO 大小（0 = 还没有），另记建块与换块的次数。
 * 换下的旧块在驱动里留在批次上，已派发作业的描述符仍指向它；单测核的"每一步取得的
 * 块不小于自己的需求"就是那一刻的 have。 */
struct sim_slot {
   uint64_t have;
   unsigned creates;
   unsigned replaces;
};

/* 改后的取法：处置与 pan_job.c 的 panfrost_batch_get_temp_mem 相同，返回这一步取得的
 * 块的大小 */
static uint64_t
sim_get(struct sim_slot *s, uint64_t need)
{
   switch (pan_batch_mem_decide(s->have, need)) {
   case PAN_BATCH_MEM_REUSE:
      break;
   case PAN_BATCH_MEM_CREATE:
      s->have = bo_size(need);
      s->creates++;
      break;
   case PAN_BATCH_MEM_REPLACE:
      s->have = bo_size(need);
      s->replaces++;
      break;
   }

   return s->have;
}

/* 改前的取法：第一次按这一步的请求建，之后只断言已有块不小于请求。返回假表示改前的
 * 写法在这一步撞断言（发行构建里是这一步的作业越过块的末尾）。 */
static bool
old_get(uint64_t *have, uint64_t need)
{
   if (*have == 0) {
      *have = bo_size(need);
      return true;
   }

   return *have >= need;
}

static uint64_t
stack_total(unsigned per_thread)
{
   return pan_get_total_stack_size(per_thread, board_tls_alloc,
                                   board_core_id_range);
}

/* 线程栈的一步：request 是这一步按多少每线程字节取块（派发时取块的作业是程序的
 * tls_size，批提交是 stack_size），stack 是这一步之前批次已累计的 stack_size。
 * request 为 0 的作业不取块（驱动只在非 0 时调 panfrost_batch_get_scratchpad），
 * 照样列出来只为与驱动的派发次序对得上。 */
struct tls_step {
   const char *what;
   unsigned request;
   unsigned stack;
};

struct tls_want {
   bool old_asserts;
   unsigned creates;
   unsigned replaces;
   uint64_t final_bytes;
};

static void
run_tls(const char *name, const struct tls_step *steps, unsigned n,
        struct tls_want want)
{
   struct sim_slot s = {0};
   uint64_t old_have = 0;
   bool old_ok = true;
   const char *old_fail = NULL;

   for (unsigned i = 0; i < n; i++) {
      if (steps[i].request == 0)
         continue;

      const uint64_t own = stack_total(steps[i].request);
      const uint64_t need = stack_total(
         pan_batch_stack_request(steps[i].request, steps[i].stack));
      const uint64_t got = sim_get(&s, need);

      CHECK(got >= own,
            "%s, step %u (%s): block 0x%" PRIx64 " smaller than the job's own"
            " need 0x%" PRIx64,
            name, i, steps[i].what, got, own);

      if (!old_get(&old_have, own) && old_ok) {
         old_ok = false;
         old_fail = steps[i].what;
      }
   }

   CHECK(old_ok == !want.old_asserts,
         "%s: the old code %s, expected it %s", name,
         old_ok ? "never asserts" : "asserts",
         want.old_asserts ? "to assert" : "not to assert");
   CHECK(s.creates == want.creates && s.replaces == want.replaces,
         "%s: %u created, %u replaced, expected %u and %u", name, s.creates,
         s.replaces, want.creates, want.replaces);
   CHECK(s.have == want.final_bytes,
         "%s: final block 0x%" PRIx64 ", expected 0x%" PRIx64, name, s.have,
         want.final_bytes);

   printf("pan_batch_mem_test: %s: block 0x%" PRIx64 ", %u created, %u"
          " replaced; old code %s%s\n",
          name, s.have, s.creates, s.replaces,
          old_ok ? "passes" : "asserts at ", old_ok ? "" : old_fail);
}

/* 纯函数的取值：边界与 0 */
static void
test_decide_values(void)
{
   CHECK(pan_batch_mem_decide(0, 0) == PAN_BATCH_MEM_REUSE, "(0, 0)");
   CHECK(pan_batch_mem_decide(4096, 0) == PAN_BATCH_MEM_REUSE, "(4096, 0)");
   CHECK(pan_batch_mem_decide(0, 1) == PAN_BATCH_MEM_CREATE, "(0, 1)");
   CHECK(pan_batch_mem_decide(1, 1) == PAN_BATCH_MEM_REUSE, "(1, 1)");
   CHECK(pan_batch_mem_decide(4096, 4096) == PAN_BATCH_MEM_REUSE,
         "(4096, 4096)");
   CHECK(pan_batch_mem_decide(4096, 4097) == PAN_BATCH_MEM_REPLACE,
         "(4096, 4097)");
   CHECK(pan_batch_mem_decide(UINT64_MAX, UINT32_MAX) == PAN_BATCH_MEM_REUSE,
         "(UINT64_MAX, UINT32_MAX)");
   CHECK(pan_batch_mem_decide(UINT32_MAX, UINT64_MAX) ==
            PAN_BATCH_MEM_REPLACE,
         "(UINT32_MAX, UINT64_MAX)");

   CHECK(pan_batch_mem_fits(0, 1), "fits (0, 1)");
   CHECK(pan_batch_mem_fits(8192, 8192), "fits (8192, 8192)");
   CHECK(!pan_batch_mem_fits(8192, 8193), "fits (8192, 8193)");

   CHECK(pan_batch_stack_request(0, 0) == 0, "request (0, 0)");
   CHECK(pan_batch_stack_request(TESS_TRI_TLS, TESS_QUAD_STACK) ==
            TESS_QUAD_STACK,
         "request (3600, 8192)");
   CHECK(pan_batch_stack_request(TESS_QUAD_STACK, TESS_TRI_TLS) ==
            TESS_QUAD_STACK,
         "request (8192, 3600)");
   CHECK(pan_batch_stack_request(UINT32_MAX, 0) == UINT32_MAX,
         "request (UINT32_MAX, 0)");
}

/* 细分链计入的取值与开发板参数下的整块大小：三角形域每线程 4 KiB、四边形域 8 KiB、
 * 等值线域 0；按 2048 与 19 算，整块分别是 0x9800000 与 0x13000000，等值线域不要块 */
static void
test_board_sizes(void)
{
   CHECK(board_tls_alloc == 2048, "thread_tls_alloc %u", board_tls_alloc);
   CHECK(board_core_id_range == 19, "core_id_range %u", board_core_id_range);

   /* 细分链计入的取值就是内核自己的 tls_size：三角形域 3600、四边形域 6032、等值线域
    * 0；按每线程上取 2 的幂与开发板的 2048、19 换成整块 */
   CHECK(stack_total(TESS_TRI_STACK) == 0x9800000u, "tri block 0x%" PRIx64,
         stack_total(TESS_TRI_STACK));
   CHECK(stack_total(TESS_QUAD_STACK) == 0x13000000u, "quad block 0x%" PRIx64,
         stack_total(TESS_QUAD_STACK));
   CHECK(stack_total(TESS_ISOLINE_TLS) == 0, "isoline block 0x%" PRIx64,
         stack_total(TESS_ISOLINE_TLS));
}

/* 开发板上撞断言的那一笔：算数一遍，新批次。细分链先把三角形域内核的 3600 计入
 * stack_size，细分器计数段派发时按 3600 取块，前缀和不取，交批读回索引数时批提交按
 * stack_size 取 */
static void
test_board_count_pass(void)
{
   const struct tls_step steps[] = {
      {"panlib_tess_tri count", TESS_TRI_TLS, TESS_TRI_STACK},
      {"panlib_tess_prefix_sum", 0, TESS_TRI_STACK},
      {"batch submit", TESS_TRI_STACK, TESS_TRI_STACK},
   };

   run_tls("board tri count pass", steps, ARRAY_SIZE(steps),
           (struct tls_want){.old_asserts = false,
                             .creates = 1,
                             .replaces = 0,
                             .final_bytes = 0x9800000u});
}

/* 同一笔的整链那一遍（新批次）：计数、前缀和、写域点，之后是直通几何着色器的几何链
 *（它的各级程序用批次的线程存储描述符、不在派发时取块），最后批提交 */
static void
test_board_geometry_pass(void)
{
   const struct tls_step steps[] = {
      {"panlib_tess_tri count", TESS_TRI_TLS, TESS_TRI_STACK},
      {"panlib_tess_prefix_sum", 0, TESS_TRI_STACK},
      {"panlib_tess_tri write", TESS_TRI_TLS, TESS_TRI_STACK},
      {"batch submit", TESS_TRI_STACK, TESS_TRI_STACK},
   };

   run_tls("board tri geometry pass", steps, ARRAY_SIZE(steps),
           (struct tls_want){.old_asserts = false,
                             .creates = 1,
                             .replaces = 0,
                             .final_bytes = 0x9800000u});
}

/* 四边形域与等值线域：四边形域的内核上取整后就是 8 KiB，块按 8 KiB 建；等值线域的内核
 * 不用线程栈，细分链按 0 计入，这一批的细分各段都不取块 */
static void
test_quad_and_isoline(void)
{
   const struct tls_step quad[] = {
      {"panlib_tess_quad count", TESS_QUAD_TLS, TESS_QUAD_STACK},
      {"panlib_tess_quad write", TESS_QUAD_TLS, TESS_QUAD_STACK},
      {"batch submit", TESS_QUAD_STACK, TESS_QUAD_STACK},
   };
   const struct tls_step isoline[] = {
      {"panlib_tess_isoline count", TESS_ISOLINE_TLS, 0},
      {"panlib_tess_isoline write", TESS_ISOLINE_TLS, 0},
      {"batch submit", 0, 0},
   };

   run_tls("quad rast pass", quad, ARRAY_SIZE(quad),
           (struct tls_want){.old_asserts = false,
                             .creates = 1,
                             .replaces = 0,
                             .final_bytes = 0x13000000u});
   run_tls("isoline rast pass", isoline, ARRAY_SIZE(isoline),
           (struct tls_want){.old_asserts = false,
                             .creates = 0,
                             .replaces = 0,
                             .final_bytes = 0});
}

/* 同批先画三角形域、再画四边形域（开发板判据"同一批内连续换三种域"的形态）：每笔在
 * 第一个作业派发之前按本笔所需取一次块（csf_tess_take_stack），第一笔按三角形域建
 * 0x9800000 的块，第二笔要 0x13000000，按 pan_batch_mem.h 另建一块换上，不交批；第一笔
 * 已派发的内核仍用旧块，旧块随批次释放。反过来先四边形域后三角形域时大块覆盖小需求，
 * 不换。按批提交同样取到最后那一块。 */
static void
test_tri_then_quad(void)
{
   const struct tls_step tri_quad[] = {
      {"tri draw take", TESS_TRI_TLS, 0},
      {"panlib_tess_tri count", TESS_TRI_TLS, TESS_TRI_STACK},
      {"quad draw take", TESS_QUAD_TLS, TESS_TRI_STACK},
      {"panlib_tess_quad count", TESS_QUAD_TLS, TESS_QUAD_STACK},
      {"batch submit", TESS_QUAD_STACK, TESS_QUAD_STACK},
   };
   const struct tls_step quad_tri[] = {
      {"quad draw take", TESS_QUAD_TLS, 0},
      {"panlib_tess_quad count", TESS_QUAD_TLS, TESS_QUAD_STACK},
      {"tri draw take", TESS_TRI_TLS, TESS_QUAD_STACK},
      {"panlib_tess_tri count", TESS_TRI_TLS, TESS_QUAD_STACK},
      {"batch submit", TESS_QUAD_STACK, TESS_QUAD_STACK},
   };

   run_tls("tri then quad in one batch", tri_quad, ARRAY_SIZE(tri_quad),
           (struct tls_want){.old_asserts = true,
                             .creates = 1,
                             .replaces = 1,
                             .final_bytes = 0x13000000u});
   run_tls("quad then tri in one batch", quad_tri, ARRAY_SIZE(quad_tri),
           (struct tls_want){.old_asserts = false,
                             .creates = 1,
                             .replaces = 0,
                             .final_bytes = 0x13000000u});
}

/* 几何链程序的线程栈大于细分链计入的 3600 字节（设想值 9000 字节，上取整为 16 KiB）。
 *   - 驱动的次序：几何链各级程序在细分链派发之前计入 stack_size，块一次建够；
 *   - 只在几何链派发时才计入（改前的计入时机）：细分器内核已按三角形域每线程 4 KiB 建了块，
 *     批提交要 16 KiB，换一块。改前的取法在这里撞断言。 */
static void
test_geometry_chain_bigger_stack(void)
{
   const unsigned gs_stack = 9000;
   const struct tls_step early[] = {
      {"panlib_tess_tri count", TESS_TRI_TLS, gs_stack},
      {"panlib_tess_tri write", TESS_TRI_TLS, gs_stack},
      {"batch submit", gs_stack, gs_stack},
   };
   const struct tls_step late[] = {
      {"panlib_tess_tri count", TESS_TRI_TLS, TESS_TRI_STACK},
      {"panlib_tess_tri write", TESS_TRI_TLS, TESS_TRI_STACK},
      {"batch submit", gs_stack, gs_stack},
   };

   CHECK(stack_total(gs_stack) == 0x26000000u, "16 KiB 0x%" PRIx64,
         stack_total(gs_stack));

   run_tls("geometry chain counted before dispatch", early,
           ARRAY_SIZE(early),
           (struct tls_want){.old_asserts = true,
                             .creates = 1,
                             .replaces = 0,
                             .final_bytes = 0x26000000u});
   run_tls("geometry chain counted at its dispatch", late, ARRAY_SIZE(late),
           (struct tls_want){.old_asserts = true,
                             .creates = 1,
                             .replaces = 1,
                             .final_bytes = 0x26000000u});
}

/* 同批后一笔普通绘制的线程栈更大（设想值 12000 字节）：块已按细分链建好，批提交按
 * 新的 stack_size 取时换一块；细分内核的描述符仍指向旧块，旧块对它够用 */
static void
test_later_draw_grows_stack(void)
{
   const unsigned draw_stack = 12000;
   const struct tls_step steps[] = {
      {"panlib_tess_tri count", TESS_TRI_TLS, TESS_TRI_STACK},
      {"panlib_tess_tri write", TESS_TRI_TLS, TESS_TRI_STACK},
      {"batch submit", draw_stack, draw_stack},
   };

   run_tls("later draw grows the stack", steps, ARRAY_SIZE(steps),
           (struct tls_want){.old_asserts = true,
                             .creates = 1,
                             .replaces = 1,
                             .final_bytes = 0x26000000u});
}

/* 工作组共享内存：同批先派发细分前缀和（1 个工作组），再派发几何前缀和（计数字数个
 * 工作组）。每核实例数按工作组数上取 2 的幂，计数字数为 2 起整块变大 */
static uint64_t
wls_total(const struct pan_kmod_dev_props *props, unsigned groups)
{
   const struct pan_compute_dim local = {PREFIX_SUM_WG, 1, 1};
   const struct pan_compute_dim dim = {groups, 1, 1};
   const unsigned instances = pan_calc_wls_instances(&local, props, &dim);

   return pan_calc_total_wls_size(PREFIX_SUM_WLS, instances,
                                  board_core_id_range);
}

static void
test_shared_memory(void)
{
   const struct pan_kmod_dev_props props = board_props();
   static const struct {
      unsigned words;
      unsigned replaces;
      bool old_asserts;
      uint64_t final_bytes;
   } cases[] = {
      {1, 0, false, 8192},
      {2, 1, true, 12288},
      {3, 1, true, 20480},
      {4, 1, true, 20480},
   };

   CHECK(wls_total(&props, 1) == 4864, "1 group 0x%" PRIx64,
         wls_total(&props, 1));

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct sim_slot s = {0};
      uint64_t old_have = 0;
      const uint64_t tess = wls_total(&props, 1);
      const uint64_t gs = wls_total(&props, cases[i].words);

      bool old_ok = old_get(&old_have, tess);
      old_ok = old_get(&old_have, gs) && old_ok;

      CHECK(sim_get(&s, tess) >= tess, "words %u: tess prefix sum",
            cases[i].words);
      CHECK(sim_get(&s, gs) >= gs, "words %u: gs prefix sum 0x%" PRIx64,
            cases[i].words, gs);
      CHECK(s.creates == 1 && s.replaces == cases[i].replaces,
            "words %u: %u created, %u replaced", cases[i].words, s.creates,
            s.replaces);
      CHECK(s.have == cases[i].final_bytes,
            "words %u: final 0x%" PRIx64 ", expected 0x%" PRIx64,
            cases[i].words, s.have, cases[i].final_bytes);
      CHECK(old_ok == !cases[i].old_asserts, "words %u: old code %s",
            cases[i].words, old_ok ? "passes" : "asserts");

      printf("pan_batch_mem_test: shared memory, tess prefix sum then %u-word"
             " gs prefix sum: 0x%" PRIx64 " then 0x%" PRIx64 " bytes, block"
             " 0x%" PRIx64 ", %u replaced; old code %s\n",
             cases[i].words, tess, gs, s.have, s.replaces,
             old_ok ? "passes" : "asserts");
   }

   /* 反过来先派发 4 个工作组再派发 1 个：大块覆盖小需求，不换 */
   struct sim_slot s = {0};
   sim_get(&s, wls_total(&props, 4));
   sim_get(&s, wls_total(&props, 1));
   CHECK(s.creates == 1 && s.replaces == 0,
         "4 then 1 group: %u created, %u replaced", s.creates, s.replaces);
}

/* 大线程栈块的下限（pan_batch_stack_block_is_large）。开发板实测（投屏）：每批的
 * 线程栈块 0x4c00000 字节，即每线程栈 1025～2048 字节；它与细分三角形域、四边形域
 * 的块都是大块。每线程 64 字节的块 0x260000 字节不是，65 字节（上取到 128）的块
 * 0x4c0000 字节是；下限本身算大块，少一页不算。 */
static void
test_large_stack_block(void)
{
   CHECK(PAN_BATCH_STACK_LARGE_BYTES == 0x400000, "limit 0x%" PRIx64,
         (uint64_t)PAN_BATCH_STACK_LARGE_BYTES);

   CHECK(stack_total(1025) == 0x4c00000u && stack_total(2048) == 0x4c00000u,
         "cast block 0x%" PRIx64 " / 0x%" PRIx64, stack_total(1025),
         stack_total(2048));
   CHECK(pan_batch_stack_block_is_large(stack_total(1025)), "cast block");
   CHECK(pan_batch_stack_block_is_large(stack_total(TESS_TRI_STACK)), "tri");
   CHECK(pan_batch_stack_block_is_large(stack_total(TESS_QUAD_STACK)), "quad");

   CHECK(stack_total(64) == 0x260000u && stack_total(65) == 0x4c0000u,
         "64 / 65 bytes: 0x%" PRIx64 " / 0x%" PRIx64, stack_total(64),
         stack_total(65));
   CHECK(!pan_batch_stack_block_is_large(stack_total(64)), "64 bytes");
   CHECK(pan_batch_stack_block_is_large(stack_total(65)), "65 bytes");

   CHECK(!pan_batch_stack_block_is_large(0), "0");
   CHECK(pan_batch_stack_block_is_large(0x400000), "limit");
   CHECK(!pan_batch_stack_block_is_large(0x400000 - 4096), "limit - 1 page");
}

int
main(void)
{
   const struct pan_kmod_dev_props props = board_props();

   board_tls_alloc = pan_query_thread_tls_alloc(&props);
   pan_query_core_count(&props, &board_core_id_range);

   test_decide_values();
   test_board_sizes();
   test_board_count_pass();
   test_board_geometry_pass();
   test_quad_and_isoline();
   test_tri_then_quad();
   test_geometry_chain_bigger_stack();
   test_later_draw_grows_stack();
   test_shared_memory();
   test_large_stack_block();

   if (failures) {
      printf("pan_batch_mem_test: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_batch_mem_test: all checks passed\n");
   return 0;
}
