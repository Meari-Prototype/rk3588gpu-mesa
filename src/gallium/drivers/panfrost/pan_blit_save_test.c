/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * u_blitter 内部绘制之前保存的着色器阶段（pan_blit_save.h），主机单测。
 *
 * 被测的是 panfrost_blitter_save 调用的同一个内联函数；替身仅有 u_blitter 的三处行为，
 * 逐字取自 u_blitter.c：
 *   - 建上下文时四个保存槽填占位值 INVALID_PTR（util_blitter_create）；
 *   - 恢复之前的检查（blitter_check_saved_vertex_states）：顶点阶段必须保存过；
 *     屏幕有几何阶段时几何阶段必须保存过；屏幕有外壳与域阶段时这两个阶段必须保存过。
 *     "有这个阶段"按 shader_caps[阶段].max_instructions > 0 判（util_blitter_create）；
 *   - 恢复（util_blitter_restore_vertex_states）：屏幕有外壳与域阶段时按保存值恢复，
 *     恢复之后两个保存槽重置为 INVALID_PTR。
 *
 * 真实输入：
 *   - 开发板实测：dwm.exe、d3d11probe（功能等级 10_1）与
 *     fl11probe（功能等级 11_0）第一次内部拷贝都中止在
 *     "!ctx->has_tessellation || ctx->base.saved_tcs != INVALID_PTR"，即屏幕报告了外壳
 *     与域阶段。panfrost 报告时 max_instructions 取 16384，不报告时为 0
 *    （pan_screen.c 的 panfrost_init_shader_caps：v10 且几何着色器开关打开才报告）；
 *     几何阶段同为 16384。
 *   - 功能等级 10_1 的进程从不绑定外壳与域：两个阶段的绑定是 NULL，几何阶段多为 NULL。
 *   - 功能等级 11_0 的进程在补丁绘制之间做清除与读回：外壳与域可以绑着。
 *
 * 断言分两类：屏幕报告外壳与域阶段时，保存之后检查通过、恢复的是原有的绑定；作对照的
 * 仅保存顶点与几何两个阶段的写法在同样的输入上检查不通过（开发板上中止的就是这一处）。
 * 另有交叠的保存 / 恢复对的一条：一次内部绘制的保存窗口里另一次内部绘制做完恢复时，
 * 保存槽被重置成占位值，入口检查断在 u_blitter.c——dxut-Instancing x64 弹窗与
 * Unigine Tropics 的断言同属这条机制（交叠来自两条线程，见该条的说明），见
 * test_nested_save_restore_reaches_board_assert。
 * 文档：D11-TESS-PAN
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_blit_save.h"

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

/* u_blitter.c 的 INVALID_PTR（"没有保存过"的占位值），同一取值 */
#define BLITTER_INVALID_PTR ((void *)~(uintptr_t)0)

/* panfrost 报告一个着色器阶段时 max_instructions 的取值（pan_screen.c），
 * 不报告时为 0 */
#define PAN_STAGE_MAX_INSTRUCTIONS 16384u

/* 着色器 CSO 的替身：仅比较指针，不解引用 */
static int vs_cso, tcs_cso, tes_cso, gs_cso;

/* util_blitter_create 对四个保存槽的初值 */
static void
blitter_reset(struct blitter_context *b)
{
   memset(b, 0, sizeof(*b));
   b->saved_vs = BLITTER_INVALID_PTR;
   b->saved_gs = BLITTER_INVALID_PTR;
   b->saved_tcs = BLITTER_INVALID_PTR;
   b->saved_tes = BLITTER_INVALID_PTR;
}

/* blitter_check_saved_vertex_states 里与着色器阶段有关的四条断言，写成返回真假值的检查 */
static bool
blitter_saved_ok(const struct blitter_context *b, unsigned gs_max_instructions,
                 unsigned tcs_max_instructions)
{
   const bool has_gs = gs_max_instructions > 0;
   const bool has_tess = tcs_max_instructions > 0;

   return b->saved_vs != BLITTER_INVALID_PTR &&
          (!has_gs || b->saved_gs != BLITTER_INVALID_PTR) &&
          (!has_tess || b->saved_tcs != BLITTER_INVALID_PTR) &&
          (!has_tess || b->saved_tes != BLITTER_INVALID_PTR);
}

/* util_blitter_restore_vertex_states 恢复外壳与域的那一段：屏幕有这两个阶段时按保存值
 * 恢复并把保存槽重置，返回恢复的值；没有时不改动绑定 */
static void
blitter_restore_tess(struct blitter_context *b, unsigned tcs_max_instructions,
                     void **bound_tcs, void **bound_tes)
{
   if (tcs_max_instructions > 0) {
      *bound_tcs = b->saved_tcs;
      *bound_tes = b->saved_tes;
      b->saved_tcs = BLITTER_INVALID_PTR;
      b->saved_tes = BLITTER_INVALID_PTR;
   }
}

/* 对照写法：仅保存顶点与几何两个阶段（屏幕不报告外壳与域阶段时足够） */
static void
save_vs_gs_only(struct blitter_context *b, void *vs, void *gs)
{
   util_blitter_save_vertex_shader(b, vs);
   util_blitter_save_geometry_shader(b, gs);
}

/* 功能等级 10_1 的进程（dwm、d3d11probe 缺省套与 -gs、-fl101）：屏幕报告外壳与域阶段，
 * 进程从不绑定这两个阶段。保存之后检查通过，恢复的是 NULL；对照写法检查不通过。 */
static void
test_board_fl10_1_process(void)
{
   struct blitter_context b;
   void *bound_tcs = NULL, *bound_tes = NULL;

   blitter_reset(&b);
   pan_blitter_save_shader_stages(&b, &vs_cso, NULL, NULL, NULL);

   CHECK(blitter_saved_ok(&b, PAN_STAGE_MAX_INSTRUCTIONS,
                          PAN_STAGE_MAX_INSTRUCTIONS),
         "FL 10_1 process, screen reports hull and domain: u_blitter's saved "
         "state check fails (saved_tcs %p, saved_tes %p)", b.saved_tcs,
         b.saved_tes);

   CHECK(b.saved_tcs == NULL && b.saved_tes == NULL,
         "FL 10_1 process: saved hull %p and domain %p, want NULL (nothing "
         "bound)", b.saved_tcs, b.saved_tes);

   blitter_restore_tess(&b, PAN_STAGE_MAX_INSTRUCTIONS, &bound_tcs, &bound_tes);
   CHECK(bound_tcs == NULL && bound_tes == NULL,
         "FL 10_1 process: restored hull %p and domain %p, want NULL",
         bound_tcs, bound_tes);

   /* 对照写法：开发板上中止的那一处 */
   blitter_reset(&b);
   save_vs_gs_only(&b, &vs_cso, NULL);
   CHECK(!blitter_saved_ok(&b, PAN_STAGE_MAX_INSTRUCTIONS,
                           PAN_STAGE_MAX_INSTRUCTIONS),
         "vertex and geometry only: expected u_blitter's saved state check to "
         "fail when the screen reports hull and domain");
   CHECK(b.saved_tcs == BLITTER_INVALID_PTR,
         "vertex and geometry only: saved_tcs %p, expected the placeholder "
         "left by util_blitter_create", b.saved_tcs);
}

/* 功能等级 11_0 的进程在补丁绘制之间做清除或读回：外壳与域绑着，几何槽也可以绑着。
 * 保存的是原有的绑定，恢复之后补丁绘制取得的仍是这两份。 */
static void
test_board_fl11_tess_bound(void)
{
   struct blitter_context b;
   void *bound_tcs = NULL, *bound_tes = NULL;

   blitter_reset(&b);
   pan_blitter_save_shader_stages(&b, &vs_cso, &tcs_cso, &tes_cso, &gs_cso);

   CHECK(blitter_saved_ok(&b, PAN_STAGE_MAX_INSTRUCTIONS,
                          PAN_STAGE_MAX_INSTRUCTIONS),
         "FL 11_0 process with hull and domain bound: u_blitter's saved state "
         "check fails");

   CHECK(b.saved_vs == &vs_cso && b.saved_gs == &gs_cso,
         "saved vertex %p / geometry %p are not the bound ones", b.saved_vs,
         b.saved_gs);

   blitter_restore_tess(&b, PAN_STAGE_MAX_INSTRUCTIONS, &bound_tcs, &bound_tes);
   CHECK(bound_tcs == &tcs_cso && bound_tes == &tes_cso,
         "restored hull %p and domain %p are not the bound ones (%p, %p)",
         bound_tcs, bound_tes, (void *)&tcs_cso, (void *)&tes_cso);

   /* 下一次内部绘制：恢复把保存槽重置成占位值，保存要重新做 */
   CHECK(!blitter_saved_ok(&b, PAN_STAGE_MAX_INSTRUCTIONS,
                           PAN_STAGE_MAX_INSTRUCTIONS),
         "after the restore the hull and domain slots should hold the "
         "placeholder again");
   pan_blitter_save_shader_stages(&b, &vs_cso, &tcs_cso, &tes_cso, &gs_cso);
   CHECK(blitter_saved_ok(&b, PAN_STAGE_MAX_INSTRUCTIONS,
                          PAN_STAGE_MAX_INSTRUCTIONS),
         "second internal draw: u_blitter's saved state check fails");

   /* 对照写法在同样的输入上检查不通过 */
   blitter_reset(&b);
   save_vs_gs_only(&b, &vs_cso, &gs_cso);
   CHECK(!blitter_saved_ok(&b, PAN_STAGE_MAX_INSTRUCTIONS,
                           PAN_STAGE_MAX_INSTRUCTIONS),
         "vertex and geometry only with hull and domain bound: expected the "
         "check to fail");
}

/* 屏幕不报告外壳与域阶段（v10 以下，或几何着色器开关关闭，max_instructions 为 0）：
 * u_blitter 不检查也不恢复这两个阶段，保存与否结论相同；绑定不被改动。 */
static void
test_screen_without_tess(void)
{
   struct blitter_context b;
   void *bound_tcs = &tcs_cso, *bound_tes = &tes_cso;

   blitter_reset(&b);
   pan_blitter_save_shader_stages(&b, &vs_cso, NULL, NULL, NULL);
   CHECK(blitter_saved_ok(&b, 0u, 0u),
         "screen without geometry, hull and domain: check fails");

   blitter_reset(&b);
   save_vs_gs_only(&b, &vs_cso, NULL);
   CHECK(blitter_saved_ok(&b, 0u, 0u),
         "screen without hull and domain, vertex and geometry only: check "
         "fails (u_blitter should not look at the hull and domain slots)");

   blitter_restore_tess(&b, 0u, &bound_tcs, &bound_tes);
   CHECK(bound_tcs == &tcs_cso && bound_tes == &tes_cso,
         "screen without hull and domain: the restore changed their binding");

   /* u_blitter 对几何阶段与外壳、域阶段分开读能力：仅报告几何阶段时，
    * 几何阶段的保存同样不能缺 */
   blitter_reset(&b);
   pan_blitter_save_shader_stages(&b, &vs_cso, NULL, NULL, NULL);
   CHECK(blitter_saved_ok(&b, PAN_STAGE_MAX_INSTRUCTIONS, 0u),
         "screen with geometry only: check fails");
}

/* util_blitter_restore_vertex_states 里顶点着色器那一段（u_blitter.c）：
 * 无条件按保存值恢复，恢复之后保存槽重置成占位值。 */
static void
blitter_restore_vs(struct blitter_context *b, void **bound_vs)
{
   *bound_vs = b->saved_vs;
   b->saved_vs = BLITTER_INVALID_PTR;
}

/* 嵌套的保存 / 恢复对把毒值写回绑定——开发板上断言的机制。
 *
 * 一次 blit 的保存窗口（panfrost_blitter_save 与 util_blitter 内部恢复之间）
 * 若再进一次完整的内部绘制（保存 + 恢复，例如格式合法化或暂存拷贝触发的嵌套
 * blit），则：内层保存覆盖外层的保存值；内层恢复把保存槽重置成占位值；外层
 * 恢复按 u_blitter.c 把占位值当作着色器写回驱动绑定；下一次内部绘制保存
 * 到的就是这个占位值，入口检查 blitter_check_saved_vertex_states 断在
 * u_blitter.c（"ctx->base.saved_vs != INVALID_PTR"）。
 *
 * 真实输入（开发板实测）：断言弹窗文本与行号来自维护者拍下的 dxut-Instancing
 * x64 弹窗（u_blitter.c）；dwm.exe 在 rk3588gpu_umd_arm64.dll 崩 0xc0000409
 * 偏移 0x7adc8、dxut-ParallaxOcclusionMapping.exe x64 崩偏移 0x99be2（WER 事件
 * BEX64），两处的崩溃 PC 都落在本 DLL SIGABRT 钩子收尾的 __fastfail
 *（x1abort_sigabrt），即 assert 已经运行过、
 * 只是文本被无点击的弹窗或重定向收走；同一机制下 dxut-SkinnedMesh x64 与
 * dxut-CustomUI x86 被判成挂住（CPU 时间被弹窗冻结）。
 *
 * 交叠的来源：不是同一线程里的嵌套（panfrost 的四个 util_blitter 入口都先做
 * panfrost_blitter_save，D3D 前端资源一律 LINEAR，pan_legalize_format 不走换格式
 * 拷贝），而是两条线程各进一次内部绘制。D3D9 前端的 Clear、ColorFill、Blt 等入口
 * 不进设备的 pipe_lock 时：一条线程刚保存完，另一条线程的内部绘制做完恢复、把
 * 保存槽重置成占位值，前者的入口检查当场失败（开发板实测 Tropics 的调用栈：
 * D3D9Clear → panfrost_clear_render_target → util_blitter_clear_render_target →
 * blitter_check_saved_vertex_states）。前端凡调用 pipe 的入口都进锁，两条
 * 线程交叠的回归测试在 frontends/d3d10umd/d3d9/D3D9PipeLock_test.cpp。本条按 u_blitter
 * 自身的行为断言交叠的后果，不随前端的修改而改。 */
static void
test_nested_save_restore_reaches_board_assert(void)
{
   struct blitter_context b;
   void *bound_vs = NULL;

   /* 外层 blit：panfrost_blitter_save 存下当前绑定，入口检查通过 */
   blitter_reset(&b);
   pan_blitter_save_shader_stages(&b, &vs_cso, NULL, NULL, NULL);
   CHECK(blitter_saved_ok(&b, PAN_STAGE_MAX_INSTRUCTIONS,
                          PAN_STAGE_MAX_INSTRUCTIONS),
         "outer blit after save: u_blitter's check fails");

   /* 内层内部绘制在窗口里开始：再存一遍，外层的保存值被覆盖 */
   pan_blitter_save_shader_stages(&b, &tcs_cso, NULL, NULL, NULL);
   CHECK(b.saved_vs == &tcs_cso,
         "inner blit save: saved_vs %p, want the inner bound shader (the "
         "outer save value is lost)", b.saved_vs);

   /* 内层恢复：按保存值恢复并把保存槽重置成占位值 */
   blitter_restore_vs(&b, &bound_vs);
   CHECK(b.saved_vs == BLITTER_INVALID_PTR,
         "inner blit restore: saved_vs %p, want the placeholder",
         b.saved_vs);

   /* 外层恢复：占位值被当作着色器写回驱动绑定 */
   blitter_restore_vs(&b, &bound_vs);
   CHECK(bound_vs == BLITTER_INVALID_PTR,
         "outer blit restore: bound_vs %p, want the placeholder written back "
         "to the binding (u_blitter.c:604 restores unconditionally)",
         bound_vs);

   /* 下一次内部绘制：保存存到毒值，入口检查失败——开发板断言所在行 */
   pan_blitter_save_shader_stages(&b, bound_vs, NULL, NULL, NULL);
   CHECK(!blitter_saved_ok(&b, PAN_STAGE_MAX_INSTRUCTIONS,
                           PAN_STAGE_MAX_INSTRUCTIONS),
         "next blit entry: expected the check to fail on saved_vs == "
         "INVALID_PTR (u_blitter.c:574, the board assertion)");
}

int
main(void)
{
   test_board_fl10_1_process();
   test_board_fl11_tess_bound();
   test_screen_without_tess();
   test_nested_save_restore_reaches_board_assert();

   if (failures) {
      printf("pan_blit_save: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_blit_save: all passed\n");
   return 0;
}
