/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * TessShaderPolicy_test.cpp --
 *    D3D11 外壳与域着色器接口的纯逻辑单测（TessShaderPolicy.h）。
 *    九组判据：
 *      1. 三段签名的条数：0、1、32（D3D 每段 32 个寄存器的上限）放行；
 *         33、0xFFFFFFFF 拒绝并写收到的条数与上限。两段以上越界时报的是
 *         排在前面的一段（输入、输出、补丁常量的次序）。
 *      2. 私有区大小：0 条条目时恰是着色器对象本身；条目区的字节按条数乘
 *         条目字节数（次序不影响大小）；x86 档 32 位 size_t 的回绕不发生
 *         （三个 0xFFFFFFFF 的条数折回 size_t 上限，不变成小值）。
 *      3. 程序类型：外壳建入口收 3（hs）、域建入口收 4（ds）；其余程序
 *         类型逐值拒绝并带收到的值——0（像素）、1（顶点）、2（几何）、
 *         5（计算）、0xFFF0（D3D11_SB_RESERVED0 保留值）与表外值 0x1234。
 *      4. 程序类型判定的取值回写：判定不合时带的 type 是收到的值本身，
 *         调用方的日志直接写它。
 *      5. 绑定的槽号范围：四个上限（SRV 128、采样器 16、API 常量缓冲 14、
 *         流输出目标 4）逐上限核界内放行（末槽恰好放行）、部分越界截到剩余
 *         槽位、整段越界一个不绑与 0 个个数的空绑定；越界判定不靠无符号减法
 *         回绕（start 越界时 limit - start 不发生）。流输出的两步（先绑
 *         SOTargets 个、再清紧跟其后 ClearTargets 个）逐值核一遍，
 *         SoSetTargets 与这里共用同一份判定。
 *      6. 绘制前的补丁检查：补丁拓扑段 33～64 逐值
 *         换算成 1～32 个每补丁控制点数，段外（UNDEFINED、普通图元 1～13、
 *         保留段 14～32、越界 65 与 0xFFFFFFFF）落 0；三种拒绝——补丁拓扑
 *         缺外壳或缺域、绑着外壳与域而拓扑不是补丁、外壳声明的输入控制点数
 *        （0、1、32、33 逐个）与拓扑不等——逐值核，取值回写（拓扑值、句柄、
 *         声明的控制点数）一并核。
 *      7. 建流输出对象的程序类型三支：0～5、保留值 0xFFF0 与表外值 0x1234
 *         逐值——1（vs_5_0）与 4（ds_5_0）落 so_only，2（几何）走应用给的几何
 *         着色器，其余落拒绝；空字节码（pShaderCode 为 NULL）落 so_only。
 *      8. 真编的 ds_5_0 字节码落 so_only：取仓库语料（ShaderSM5_corpus.h 的
 *         ds_tri，fxc 产出）首字的高 16 位作程序类型，核它是 ds_5_0、判定落
 *         so_only（来源在绘制时定）。
 *      9. 绘制时 so_only 对象以哪一级为来源：绑着域着色器时以域为来源（几何槽绑
 *         "域 + 流输出"），否则以顶点着色器为来源；没绑 so_only 对象或声明没有条目
 *         时不挂。输入是 fl11probe 的绑定形态与开发板实测的运行时传法（运行时对
 *         vs_5_0 与 ds_5_0 建的只做流输出的对象都传入空字节码）。
 *    输入的依据：签名条数与程序类型是运行时在建外壳 / 域着色器时给的
 *   （D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES 的三段条数；字节码首字的
 *    高 16 位是程序类型）；槽号是运行时调绑定入口时给的（SDK 头 d3d11.h
 *    的 _In_range_ 约定：StartSlot 与 Num 都按每阶段的 COMMONSHADER_*_SLOT_
 *    COUNT 核）；拓扑值是运行时调 IaSetPrimitiveTopology 时给的（SDK 头
 *    d3d10umddi.h 的 D3D11_DDI_PRIMITIVE_TOPOLOGY_1～32_CONTROL_POINT_
 *    PATCHLIST 是 33～64，段外还有 UNDEFINED 0、普通图元 1～13 与保留的
 *    14～32）；声明的输入控制点数取自字节码的 dcl_input_control_point_
 *    count（D3D 的范围 1～32，SDK 头 d3d11.h 的 D3D11_DS_INPUT_CONTROL_POINT_REGISTER_COUNT）。第 1～7 组输入的是 SDK
 *    允许范围内的边界值与越界值（33、0xFFFFFFFF、表外值）。第 8 组用仓库语料
 *    里 fxc 真编出的 ds_5_0 字节码，不只是设想的首字。第 9 组的运行时传法取自
 *    开发板实测（见该组的说明）。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_tess_shader；只
 *    #include 前端目录里的 TessShaderPolicy.h 与语料头（ShaderSM5_corpus.h），
 *    不链别的库。
 * 文档：D11-TESS-DDI
 */

#include "TessShaderPolicy.h"
#include "ShaderSM5_corpus.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

using namespace d3d10umd_tessshader;

int
main(void)
{
   /* 1. 三段签名的条数：0、1、32 逐段放行。 */
   {
      static const unsigned counts[] = {0u, 1u, MAX_SIG_ENTRIES};

      for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
         const unsigned n = counts[i];

         const SigVerdict in = CheckSignatureCounts(n, 0, 0);
         CHECK(in.verdict == TESS_SIG_OK);
         const SigVerdict out = CheckSignatureCounts(0, n, 0);
         CHECK(out.verdict == TESS_SIG_OK);
         const SigVerdict patch = CheckSignatureCounts(0, 0, n);
         CHECK(patch.verdict == TESS_SIG_OK);

         /* 三段同时给同一个条数（0、1、32 都是 D3D 允许的组合）。 */
         const SigVerdict all = CheckSignatureCounts(n, n, n);
         CHECK(all.verdict == TESS_SIG_OK);
      }
   }

   /* 越界的条数：33（越界最小值）与 0xFFFFFFFF，逐段报对位置与取值。 */
   {
      static const unsigned bad[] = {MAX_SIG_ENTRIES + 1u, 0xFFFFFFFFu};

      for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
         const unsigned n = bad[i];

         const SigVerdict in = CheckSignatureCounts(n, 0, 0);
         CHECK(in.verdict == TESS_SIG_REJECT_INPUT);
         CHECK(in.num == n && in.limit == MAX_SIG_ENTRIES);

         const SigVerdict out = CheckSignatureCounts(0, n, 0);
         CHECK(out.verdict == TESS_SIG_REJECT_OUTPUT);
         CHECK(out.num == n && out.limit == MAX_SIG_ENTRIES);

         const SigVerdict patch = CheckSignatureCounts(0, 0, n);
         CHECK(patch.verdict == TESS_SIG_REJECT_PATCH);
         CHECK(patch.num == n && patch.limit == MAX_SIG_ENTRIES);
      }
   }

   /* 两段以上越界时报排在前面的那段。 */
   {
      const SigVerdict v = CheckSignatureCounts(40, 50, 60);
      CHECK(v.verdict == TESS_SIG_REJECT_INPUT && v.num == 40);
      const SigVerdict w = CheckSignatureCounts(0, 50, 60);
      CHECK(w.verdict == TESS_SIG_REJECT_OUTPUT && w.num == 50);
   }

   /* 2. 私有区大小：0 条条目时恰是着色器对象；条目区按条数与条目字节数。 */
   {
      CHECK(PrivateSize(4096, 16, 0, 0, 0) == 4096u);
      CHECK(PrivateSize(4096, 16, 1, 2, 3) == 4096u + 6u * 16u);
      /* 32 条条目 × 三段是 D3D 允许的最大私有区（条目 16 字节时 1536 B）。 */
      CHECK(PrivateSize(4096, 16, MAX_SIG_ENTRIES, MAX_SIG_ENTRIES,
                        MAX_SIG_ENTRIES) == 4096u + 96u * 16u);
      /* 条目字节数与次序无关，大小只由条数决定。 */
      CHECK(PrivateSize(0, 8, 3, 2, 1) == 6u * 8u);
   }

   /* 32 位 size_t（x86 档）不回绕：坏大条数折回 size_t 上限。 */
   {
      if (sizeof(size_t) == 4) {
         const size_t huge = PrivateSize(4096, 16, 0xFFFFFFFFu, 0xFFFFFFFFu,
                                         0xFFFFFFFFu);
         CHECK(huge == UINT_MAX);
      } else {
         /* 64 位档：同一条数的大小是精确值，分配不出来时创建入口拒绝。 */
         const unsigned long long entries = 3ull * 0xFFFFFFFFull;
         CHECK(PrivateSize(4096, 16, 0xFFFFFFFFu, 0xFFFFFFFFu,
                           0xFFFFFFFFu) == 4096u + (size_t)(entries * 16u));
      }
   }

   /* 3. 程序类型：外壳收 3、域收 4；其余程序类型逐值拒绝。 */
   {
      const ProgramVerdict hs = CheckProgramType(PROGRAM_HULL, PROGRAM_HULL);
      CHECK(hs.ok);
      const ProgramVerdict ds = CheckProgramType(PROGRAM_DOMAIN, PROGRAM_DOMAIN);
      CHECK(ds.ok);

      /* 0～5 逐值：本阶段之外的五个类型（含保留值 0xFFF0 与表外的 0x1234）
       * 每个值都拒绝。0xFFF0 是 SDK 头的 D3D11_SB_RESERVED0（"未定义"一类
       * 的取值），0x1234 是运行时坏字节码可能出现的表外值。 */
      static const unsigned others[] = {
         PROGRAM_PIXEL, PROGRAM_VERTEX, PROGRAM_GEOMETRY,
         PROGRAM_COMPUTE, PROGRAM_RESERVED, 0x1234u,
      };
      for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
         const ProgramVerdict a = CheckProgramType(others[i], PROGRAM_HULL);
         CHECK(!a.ok && a.type == others[i]);
         const ProgramVerdict b = CheckProgramType(others[i], PROGRAM_DOMAIN);
         CHECK(!b.ok && b.type == others[i]);
      }
   }

   /* 4. 判定不合时带的 type 是收到的值本身（外壳与域的程序类型互换也算
    *    拒绝：hs 的字节码送进域建入口同样是走错阶段）。 */
   {
      const ProgramVerdict a = CheckProgramType(PROGRAM_DOMAIN, PROGRAM_HULL);
      CHECK(!a.ok && a.type == PROGRAM_DOMAIN);
      const ProgramVerdict b = CheckProgramType(PROGRAM_HULL, PROGRAM_DOMAIN);
      CHECK(!b.ok && b.type == PROGRAM_HULL);
   }

   /* 5. 绑定的槽号范围：四个上限逐上限核（资源视图 128、采样器 16、API
    *    常量缓冲 14，SDK 头 d3d11.h 的三个 COMMONSHADER_*_SLOT_COUNT；流输出
    *    目标的 4，同头的 D3D11_SO_BUFFER_SLOT_COUNT）。 */
   {
      static const unsigned limits[] = {MAX_SRV_SLOTS, MAX_SAMPLER_SLOTS,
                                        MAX_CB_SLOTS, MAX_SO_SLOTS};

      for (unsigned i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
         const unsigned limit = limits[i];

         /* 0 个与 1 个从槽 0 起都放行；末槽恰好一个也放行（界内边界值）。 */
         const SlotVerdict none = CheckSlotRange(0, 0, limit);
         CHECK(none.ok && none.bind_num == 0);
         const SlotVerdict first = CheckSlotRange(0, 1, limit);
         CHECK(first.ok && first.bind_num == 1);
         const SlotVerdict last = CheckSlotRange(limit - 1u, 1u, limit);
         CHECK(last.ok && last.bind_num == 1);

         /* 一次给满到末槽（D3D 允许的最大绑定）。 */
         const SlotVerdict full = CheckSlotRange(0, limit, limit);
         CHECK(full.ok && full.bind_num == limit);

         /* 部分越界：从槽 1 给满 + 1 个，截到上限 - 1 个；起槽在界内时
          * 放行的个数 = 上限 - 起槽。 */
         const SlotVerdict part = CheckSlotRange(1u, limit, limit);
         CHECK(!part.ok && part.bind_num == limit - 1u);

         /* 起槽越界：一个都不绑；个数取 0xFFFFFFFF 不回绕（先判起槽再
          * 相减，不发生 limit - start）。 */
         const SlotVerdict at = CheckSlotRange(limit, 1u, limit);
         CHECK(!at.ok && at.bind_num == 0);
         const SlotVerdict beyond = CheckSlotRange(limit + 1u, 0xFFFFFFFFu,
                                                   limit);
         CHECK(!beyond.ok && beyond.bind_num == 0);
         const SlotVerdict huge = CheckSlotRange(0, 0xFFFFFFFFu, limit);
         CHECK(!huge.ok && huge.bind_num == limit);
      }
   }

   /* 流输出目标的个数（上限 4）逐值核：起槽与个数取运行时的合法形态（一格到
    * 满槽）与越界形态（多给一个、起槽在末槽之后、全 1 的坏值）。 */
   {
      static const struct {
         unsigned start;
         unsigned num;
         bool ok;
         unsigned bind_num;
      } cases[] = {
         {0u, 4u, true, 4u},
         {3u, 1u, true, 1u},
         {3u, 2u, false, 1u},
         {0u, 5u, false, 4u},
         {4u, 1u, false, 0u},
         {4u, 0u, true, 0u},
         {0u, 0u, true, 0u},
         {0xFFFFFFFFu, 1u, false, 0u},
         {1u, 0xFFFFFFFFu, false, 3u},
      };

      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         const SlotVerdict v =
            CheckSlotRange(cases[i].start, cases[i].num, MAX_SO_SLOTS);
         CHECK(v.ok == cases[i].ok);
         CHECK(v.bind_num == cases[i].bind_num);
      }
   }

   /* 流输出目标的两步（`SoSetTargets` 先绑 `SOTargets` 个、再清紧跟其后的
    * `ClearTargets` 个）：两步都按上限 4 截，第二步的起槽是第一步放行的个数，
    * 清的范围因此紧接在绑的范围之后。`SoSetTargets` 与本组共用
    * `CheckSoTargets`。 */
   {
      static const struct {
         unsigned so_targets;
         unsigned clear_targets;
         unsigned buffers;   /* 要绑的个数 */
         unsigned clears;    /* 要清的个数 */
      } cases[] = {
         {4u, 0u, 4u, 0u},
         {2u, 2u, 2u, 2u},
         {4u, 1u, 4u, 0u},
         {5u, 0u, 4u, 0u},
         {0u, 4u, 0u, 4u},
         {3u, 3u, 3u, 1u},
         {0xFFFFFFFFu, 0u, 4u, 0u},
      };

      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         const SoTargetVerdict v = CheckSoTargets(cases[i].so_targets,
                                                  cases[i].clear_targets,
                                                  MAX_SO_SLOTS);
         CHECK(v.buffers == cases[i].buffers);
         CHECK(v.clears == cases[i].clears);
         /* 两个个数都被截过时 ok 为假（调用方据此写原因行）。 */
         CHECK(v.ok == (cases[i].buffers == cases[i].so_targets &&
                        cases[i].clears == cases[i].clear_targets));
      }
   }

   /* 6. 绘制前的补丁检查：拓扑值的换算与三种拒绝。 */
   {
      /* 补丁拓扑段 33～64 逐值：1～32 个控制点，第 33 号拓扑（1 个控制点，
       * 段首）与第 64 号（32 个，段尾）都在内。 */
      for (unsigned topo = PATCH_TOPOLOGY_FIRST; topo <= PATCH_TOPOLOGY_LAST;
           topo++) {
         CHECK(PatchVerticesFromTopology(topo) == topo - 32u);
      }

      /* 段外的值落 0：UNDEFINED、普通图元 1～13、保留段 14～32（SDK 头
       * d3d10umddi.h 的拓扑枚举里"未定义 / 保留"一类的取值逐个输入）、段后
       * 的越界 65 与全 1 的坏值。 */
      for (unsigned topo = 0; topo < PATCH_TOPOLOGY_FIRST; topo++) {
         CHECK(PatchVerticesFromTopology(topo) == 0);
      }
      CHECK(PatchVerticesFromTopology(PATCH_TOPOLOGY_LAST + 1u) == 0);
      CHECK(PatchVerticesFromTopology(0xFFFFFFFFu) == 0);

      /* 判定用的形状：句柄取两个不同的非 0 值，控制点数按用例给。 */
      const uintptr_t hs = 0x1000, ds = 0x2000;

      /* 补丁拓扑 + 外壳与域都绑着 + 声明与拓扑一致 → 放行（1 个与 32 个
       * 控制点的两端各一次）。 */
      {
         const DrawVerdict a = CheckDraw(33u, true, hs, 1u, true, ds, 1u);
         CHECK(a.verdict == TESS_DRAW_OK && a.patch_vertices == 1u);
         CHECK(a.hs_handle == hs && a.ds_handle == ds);
         const DrawVerdict b = CheckDraw(64u, true, hs, 32u, true, ds, 3u);
         CHECK(b.verdict == TESS_DRAW_OK && b.patch_vertices == 32u);
         /* 域声明的控制点数不进判定（D3D 里它是外壳的复核）。 */
         CHECK(b.ds_cp == 3u);
      }

      /* 补丁拓扑缺外壳：缺域的先不判（外壳在前）。 */
      {
         const DrawVerdict v = CheckDraw(36u, false, 0, 0u, true, ds, 3u);
         CHECK(v.verdict == TESS_DRAW_PATCH_NO_HS && v.patch_vertices == 4u);
         CHECK(v.hs_handle == 0 && v.ds_handle == ds);
      }

      /* 补丁拓扑缺域。 */
      {
         const DrawVerdict v = CheckDraw(36u, true, hs, 4u, false, 0, 0u);
         CHECK(v.verdict == TESS_DRAW_PATCH_NO_DS && v.patch_vertices == 4u);
         CHECK(v.hs_handle == hs && v.ds_handle == 0);
      }

      /* 绑着外壳与域而拓扑不是补丁：UNDEFINED、普通图元（1～13）、保留段
        *（14～32）逐值拒绝，越界（65、0xFFFFFFFF）同样拒绝；每补丁控制点数
        * 为 0，带的拓扑值是收到的值本身。 */
      for (unsigned topo = 0; topo < PATCH_TOPOLOGY_FIRST; topo++) {
         const DrawVerdict v = CheckDraw(topo, true, hs, 4u, true, ds, 3u);
         CHECK(v.verdict == TESS_DRAW_NOT_PATCH && v.patch_vertices == 0);
         CHECK(v.topology == topo);
      }
      {
         const DrawVerdict a =
            CheckDraw(PATCH_TOPOLOGY_LAST + 1u, true, hs, 4u, true, ds, 3u);
         CHECK(a.verdict == TESS_DRAW_NOT_PATCH && a.patch_vertices == 0);
         const DrawVerdict b =
            CheckDraw(0xFFFFFFFFu, true, hs, 4u, true, ds, 3u);
         CHECK(b.verdict == TESS_DRAW_NOT_PATCH && b.patch_vertices == 0);
      }

      /* 非补丁拓扑且没有外壳或域：正常放行（10.x 与普通管线的行为不变）。
       * 没绑任何着色器（句柄都是 0）与只绑一个阶段都放行。 */
      {
         const DrawVerdict a = CheckDraw(4u, false, 0, 0u, false, 0, 0u);
         CHECK(a.verdict == TESS_DRAW_OK);
         const DrawVerdict b = CheckDraw(0u, true, hs, 0u, false, 0, 0u);
         CHECK(b.verdict == TESS_DRAW_OK);
         const DrawVerdict c = CheckDraw(5u, false, 0, 0u, true, ds, 0u);
         CHECK(c.verdict == TESS_DRAW_OK);
      }

      /* 外壳声明的输入控制点数与拓扑不等 → 拒绝：声明取 0（字节码没有
       * dcl_input_control_point_count）、1、32、33（D3D 上限 + 1，声明段
       * 出不来，判定照样拒）各对一个补丁拓扑。 */
      for (unsigned cp = 0; cp <= 33u; cp++) {
         const unsigned topo = PATCH_TOPOLOGY_FIRST + 3u;   /* 4 个控制点 */
         const DrawVerdict v = CheckDraw(topo, true, hs, cp, true, ds, cp);
         if (cp == 4u) {
            CHECK(v.verdict == TESS_DRAW_OK);
         } else {
            CHECK(v.verdict == TESS_DRAW_CP_MISMATCH);
            CHECK(v.hs_cp == cp && v.patch_vertices == 4u);
         }
      }
      /* 段尾的补丁拓扑（32 个控制点）与声明 32 一致放行、差 1 拒绝。 */
      {
         const DrawVerdict a = CheckDraw(64u, true, hs, 32u, true, ds, 32u);
         CHECK(a.verdict == TESS_DRAW_OK);
         const DrawVerdict b = CheckDraw(64u, true, hs, 31u, true, ds, 31u);
         CHECK(b.verdict == TESS_DRAW_CP_MISMATCH && b.hs_cp == 31u);
      }
   }

   /* 7. 建流输出对象的程序类型三支：两个建入口
    *    （CreateGeometryShaderWithStreamOutput 与 11_1）共用这一处判定。 */
   {
      /* 程序类型的取值（SDK 头 d3d11TokenizedProgramFormat.hpp 的
       * D3D10_SB_TOKENIZED_PROGRAM_TYPE）：0～5 与保留值 0xFFF0。 */
      CHECK(PROGRAM_PIXEL == 0u && PROGRAM_VERTEX == 1u &&
            PROGRAM_GEOMETRY == 2u && PROGRAM_HULL == 3u &&
            PROGRAM_DOMAIN == 4u && PROGRAM_COMPUTE == 5u &&
            PROGRAM_RESERVED == 0xFFF0u);

      /* 逐值：1（vs_5_0）与 4（ds_5_0）落不带几何着色器的那一支（so_only），2
       * （几何）走应用给的几何着色器，其余（像素 0、外壳 3、计算 5、保留值 0xFFF0）
       * 是这个入口不收的程序类型，落拒绝那一支。 */
      static const struct {
         unsigned type;
         SoProgramKind kind;
      } cases[] = {
         { PROGRAM_PIXEL, SO_PROGRAM_REJECT },
         { PROGRAM_VERTEX, SO_PROGRAM_PASSTHROUGH },
         { PROGRAM_GEOMETRY, SO_PROGRAM_GEOMETRY },
         { PROGRAM_HULL, SO_PROGRAM_REJECT },
         { PROGRAM_DOMAIN, SO_PROGRAM_PASSTHROUGH },
         { PROGRAM_COMPUTE, SO_PROGRAM_REJECT },
         { PROGRAM_RESERVED, SO_PROGRAM_REJECT },
         { 0x1234u, SO_PROGRAM_REJECT },
      };

      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         const SoProgramVerdict v = CheckSoProgramType(true, cases[i].type);

         CHECK(v.kind == cases[i].kind);
         CHECK(v.type == cases[i].type);
         CHECK(v.so_only == (cases[i].kind == SO_PROGRAM_PASSTHROUGH));
      }

      /* 空字节码（pShaderCode 为 NULL）：落 so_only，流输出声明在绘制时挂到来源
       * 阶段。调用方这时传的程序类型是 0（首字解不出），判定不看它——带着保留值
       * 也仍落 so_only。 */
      const SoProgramVerdict none = CheckSoProgramType(false, 0u);
      CHECK(none.kind == SO_PROGRAM_PASSTHROUGH && none.so_only);
      CHECK(none.type == 0u);
      const SoProgramVerdict none_reserved =
         CheckSoProgramType(false, PROGRAM_RESERVED);
      CHECK(none_reserved.kind == SO_PROGRAM_PASSTHROUGH &&
            none_reserved.so_only);
   }

   /* 8. 真编的 ds_5_0 字节码落 so_only：语料 ds_tri 是 fxc 按 /T ds_5_0 编出的
    *    字节码（ShaderSM5_corpus.h）。程序类型取首字的高 16 位——与 Shader.cpp
    *    两个入口用的 D3D10_SB_TOKENIZED_PROGRAM_TYPE 同一个位域。带域字节码的对象
    *    与空字节码的对象同一支：来源阶段都在绘制时定，不按字节码另建程序。 */
   {
      const struct sm5_corpus_shader *ds = NULL;

      for (unsigned i = 0; i < SM5_CORPUS_COUNT; i++) {
         if (!strcmp(sm5_corpus[i].name, "ds_tri")) {
            ds = &sm5_corpus[i];
            break;
         }
      }

      CHECK(ds != NULL);
      if (ds) {
         CHECK(!strcmp(ds->model, "ds_5_0"));
         CHECK(ds->ndw > 1u);

         const unsigned type = ds->code[0] >> 16;
         CHECK(type == PROGRAM_DOMAIN);

         const SoProgramVerdict v = CheckSoProgramType(true, type);
         CHECK(v.kind == SO_PROGRAM_PASSTHROUGH && v.so_only);
      }
   }
   /* 9. 绘制时 so_only 对象以哪一级为来源（SoPassthroughFeed），按探针的绑定形态逐个核对。
    *    开发板实测（fl11probe -tess）：ds_5_0 建的只做流输出的对象创建成功，
    *    panfrost 却一次也没有收到域建的几何状态（没有 "stream output object #N
    *    built from domain shader bytecode" 一行），补丁绘制全部以 "stream output targets
    *    are bound but no geometry shader with a stream output declaration is" 被拒绝，即
    *    几何槽为空；vs_5_0 建的同类对象的日志是 "shader code: none"。运行时对这两种都传入
    *    空字节码，两种都归入 so_only（第 7 组空字节码那一支），仅能在绘制时按绑定区分。 */
   {
      /* 探针 tess_domain_so、tess_cull、tess_cp、tess_so 一类的声明：4 条都落 0 号缓冲
       * （fl11probe.c 的 g_tess_so_decl） */
      const unsigned probe_decl = 4u;
      const SoProgramVerdict made = CheckSoProgramType(false, 0u);

      CHECK(made.so_only);

      /* ds_5_0 建的对象绑在几何槽、绑着外壳与域：以域为来源，几何槽绑"域 + 流输出" */
      CHECK(SoPassthroughFeed(made.so_only, probe_decl, true) == SO_FEED_DS);

      /* 对照写法：不看域槽，绑着含条目的 so_only 对象一律挂到顶点着色器。在上面的
       * 形态上它把声明挂到 VS、几何槽留空——开发板上驱动拒绝的就是这一形态 */
      {
         const bool old_feeds_vs = made.so_only && probe_decl != 0u;
         CHECK(old_feeds_vs);
         CHECK(SoPassthroughFeed(made.so_only, probe_decl, true) != SO_FEED_VS);
      }

      /* -pipe 的 ind_so 与 ANGLE 的变换反馈：vs_5_0 建的对象、不绑外壳与域，以顶点
       * 着色器为来源，与对照写法相同 */
      CHECK(SoPassthroughFeed(made.so_only, probe_decl, false) == SO_FEED_VS);
      CHECK(SoPassthroughFeed(true, 1u, false) == SO_FEED_VS);

      /* 声明条目数取前端收下的上限 128（11.x 建入口按 PIPE_MAX_SO_OUTPUTS 拒更多的）：
       * 分支不看条数大小 */
      CHECK(SoPassthroughFeed(true, 128u, true) == SO_FEED_DS);
      CHECK(SoPassthroughFeed(true, 128u, false) == SO_FEED_VS);

      /* 没绑 so_only 对象：应用的几何着色器（含 tess_gs 用 gs_5_0 字节码建的含声明
       * 对象，由几何着色器自己写流输出）、或几何槽为空，都不挂 */
      CHECK(SoPassthroughFeed(false, probe_decl, true) == SO_FEED_NONE);
      CHECK(SoPassthroughFeed(false, probe_decl, false) == SO_FEED_NONE);
      CHECK(SoPassthroughFeed(false, 0u, false) == SO_FEED_NONE);

      /* 声明没有条目的 so_only 对象没有东西可写，两种绑定都不挂 */
      CHECK(SoPassthroughFeed(true, 0u, true) == SO_FEED_NONE);
      CHECK(SoPassthroughFeed(true, 0u, false) == SO_FEED_NONE);

      /* 运行时传入含 ds_5_0 或 vs_5_0 字节码的对象同样是 so_only，来源只由绘制时的
       * 绑定决定：绑着域时以域为来源，没绑域时以顶点着色器为来源 */
      const SoProgramVerdict ds_code = CheckSoProgramType(true, PROGRAM_DOMAIN);
      CHECK(SoPassthroughFeed(ds_code.so_only, probe_decl, true) == SO_FEED_DS);
      CHECK(SoPassthroughFeed(ds_code.so_only, probe_decl, false) == SO_FEED_VS);
      const SoProgramVerdict vs_code = CheckSoProgramType(true, PROGRAM_VERTEX);
      CHECK(SoPassthroughFeed(vs_code.so_only, probe_decl, true) == SO_FEED_DS);

      /* 几何着色器字节码建的对象不是 so_only：几何着色器自己写流输出，不挂 */
      const SoProgramVerdict gs_code = CheckSoProgramType(true, PROGRAM_GEOMETRY);
      CHECK(SoPassthroughFeed(gs_code.so_only, probe_decl, true) == SO_FEED_NONE);
      CHECK(SoPassthroughFeed(gs_code.so_only, probe_decl, false) == SO_FEED_NONE);
   }

   if (g_failures) {
      fprintf(stderr, "tess shader policy: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("tess shader policy: all checks passed\n");
   return 0;
}
