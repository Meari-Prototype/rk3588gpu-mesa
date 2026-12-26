/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * GsStreamPolicy_test.cpp --
 *    11.0 建带流输出的几何着色器（CreateGeometryShaderWithStreamOutput11_1）
 *    的多流声明判定 PC 单测（GsStreamPolicy.h）。
 *    七组判据：
 *      1. 条目的流号 0～3 逐值放行；4、5、0xFFFFFFFF 拒绝并带取值与条目号
 *        （4 是越界最小值，0xFFFFFFFF 是全 1 的坏值）。
 *      2. 同一缓冲只收一条流：同一条流的多条声明放行；两条不同的流写同一个
 *         缓冲拒绝并带槽号与两个流号。
 *      3. 空洞条目（RegisterIndex = 0xffffffff）不占输出：带冲突流号的空洞
 *         不参与缓冲归属的判定，与 10.x 填 pipe_stream_output_info 时跳过
 *         空洞一致。
 *      4. RasterizedStream 逐值：0、1、2、3 与 ~0u（D3D11_SO_NO_RASTERIZED_
 *         STREAM）放行；4 与 0xFFFFFFFE 拒绝并带取值。
 *      5. 步长数组：条数 1～4 放行（被写的缓冲槽要有步长）、5 拒绝并带取值；
 *         被写缓冲的槽号 ≥ 条数时拒绝并带槽号与条数（全空洞声明没有被写的
 *         缓冲，条数 0 也放行）；被写缓冲的步长 4、1020、1024 与 2048
 *        （D3D11_SO_BUFFER_MAX_STRIDE_IN_BYTES）放行，0、2052、4096、6（非 4
 *         的倍数）与 0xFFFFFFFC 拒绝并带槽号与取值；没被写到的缓冲的步长不核。
 *      6. 判定次序：条目的流号先于缓冲归属，缓冲归属先于 RasterizedStream，
 *         RasterizedStream 先于步长（同一声明有多个问题时，报的是排在前面的
 *         那个，日志里给出的是最先要改的那条）。
 *      7. 缓冲槽号 4、7、0xFFFFFFFF 拒绝并带条目号与槽号，空洞条目同样核。
 *    输入的依据：声明结构是 SDK 头 d3d10umddi.h 的
 *    D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT（每条的 Stream、每缓冲
 *    的 BufferStridesInBytes、RasterizedStream），上限 4 条流 / 4 个缓冲与
 *    gallium 的 PIPE_MAX_SO_BUFFERS、NIR 的 NIR_MAX_XFB_STREAMS 一致；步长的
 *    2048 字节上限是功能规范 14.1 节的值。尚未在开发板上
 *    运行过（入口在建着色器时收运行时给的声明，单测逐值传入的是 SDK 允许范围
 *    内的边界值与越界值）。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_gs_stream；只
 *    #include 前端目录里的 GsStreamPolicy.h，不链别的库。
 * 文档：D11-PIPE-GSIS
 */

#include "GsStreamPolicy.h"

#include <stdio.h>

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

using namespace d3d10umd_gsstream;

/* 一条非空洞声明：写 reg 的 4 个分量到槽 slot，流号 stream。 */
static DeclEntry
Entry(unsigned stream, unsigned slot, unsigned reg)
{
   DeclEntry e = {};
   e.stream = stream;
   e.output_slot = slot;
   e.register_index = reg;
   return e;
}

static DeclEntry
Hole(unsigned stream, unsigned slot)
{
   DeclEntry e = {};
   e.stream = stream;
   e.output_slot = slot;
   e.register_index = HOLE_REGISTER_INDEX;
   return e;
}

/* 步长数组：4 个缓冲各 stride 字节（0 的缓冲保持 0）。 */
static void
Strides(unsigned bytes, unsigned out[MAX_BUFFERS])
{
   for (unsigned b = 0; b < MAX_BUFFERS; b++)
      out[b] = bytes;
}

int
main(void)
{
   /* 1. 条目的流号 0～3 逐值放行。 */
   for (unsigned stream = 0; stream < MAX_STREAMS; stream++) {
      const DeclEntry e[1] = {Entry(stream, 0, 0)};
      unsigned strides[MAX_BUFFERS];
      Strides(16, strides);

      const DeclVerdict v = CheckDeclaration(e, 1, strides, 1, 0);
      CHECK(v.verdict == GS_DECL_OK);
   }

   /* 越界的流号：4（越界最小值）、5、0xFFFFFFFF。 */
   {
      static const unsigned bad[] = {4u, 5u, 0xFFFFFFFFu};

      for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
         const DeclEntry e[1] = {Entry(bad[i], 0, 0)};
         unsigned strides[MAX_BUFFERS];
         Strides(16, strides);

         const DeclVerdict v = CheckDeclaration(e, 1, strides, 1, 0);
         CHECK(v.verdict == GS_DECL_REJECT_STREAM);
         CHECK(v.value == bad[i] && v.entry == 0);
      }
   }

   /* 2. 同一缓冲只收一条流：同流多条放行，两流同槽拒绝并带槽号与两个流号。 */
   {
      const DeclEntry same[2] = {Entry(1, 0, 0), Entry(1, 0, 1)};
      unsigned strides[MAX_BUFFERS];
      Strides(16, strides);
      CHECK(CheckDeclaration(same, 2, strides, 1, 0).verdict == GS_DECL_OK);

      const DeclEntry clash[2] = {Entry(0, 2, 0), Entry(1, 2, 0)};
      const DeclVerdict v = CheckDeclaration(clash, 2, strides, 3, 0);
      CHECK(v.verdict == GS_DECL_REJECT_BUFFER_SHARED);
      CHECK(v.slot == 2 && v.stream_a == 0 && v.stream_b == 1 && v.entry == 1);

      /* 两条流各写一个缓冲放行（多流的基本形态）。 */
      const DeclEntry split[2] = {Entry(0, 0, 0), Entry(1, 1, 0)};
      CHECK(CheckDeclaration(split, 2, strides, 2, 0).verdict == GS_DECL_OK);

      /* 四条流四个缓冲（D3D 的上限形态）放行。 */
      const DeclEntry full[4] = {Entry(0, 0, 0), Entry(1, 1, 0), Entry(2, 2, 0),
                                 Entry(3, 3, 0)};
      CHECK(CheckDeclaration(full, 4, strides, 4, 0).verdict == GS_DECL_OK);
   }

   /* 3. 空洞条目不占输出：带冲突流号的空洞不影响缓冲归属（空洞不写缓冲，
    *    与 10.x 填 pipe_stream_output_info 时跳过空洞一致）；空洞的流号仍是
    *    声明的字段，越界照按第一条规则拒。 */
   {
      const DeclEntry hole[2] = {Hole(1, 0), Entry(0, 0, 0)};
      unsigned strides[MAX_BUFFERS];
      Strides(16, strides);
      CHECK(CheckDeclaration(hole, 2, strides, 1, 0).verdict == GS_DECL_OK);

      const DeclEntry bad_hole[1] = {Hole(9, 0)};
      const DeclVerdict v = CheckDeclaration(bad_hole, 1, strides, 1, 0);
      CHECK(v.verdict == GS_DECL_REJECT_STREAM && v.value == 9 && v.entry == 0);
   }

   /* 4. RasterizedStream 逐值：0..3 与 ~0u 放行；4 与 0xFFFFFFFE 拒绝。 */
   {
      static const unsigned ok_rs[] = {0u, 1u, 2u, 3u, NO_RASTERIZED_STREAM};
      static const unsigned bad_rs[] = {4u, 0xFFFFFFFEu};

      const DeclEntry e[1] = {Entry(0, 0, 0)};
      unsigned strides[MAX_BUFFERS];
      Strides(16, strides);

      for (unsigned i = 0; i < sizeof(ok_rs) / sizeof(ok_rs[0]); i++)
         CHECK(CheckDeclaration(e, 1, strides, 1, ok_rs[i]).verdict ==
               GS_DECL_OK);

      for (unsigned i = 0; i < sizeof(bad_rs) / sizeof(bad_rs[0]); i++) {
         const DeclVerdict v = CheckDeclaration(e, 1, strides, 1, bad_rs[i]);
         CHECK(v.verdict == GS_DECL_REJECT_RASTERIZED);
         CHECK(v.value == bad_rs[i]);
      }
   }

   /* 5. 步长数组。 */
   {
      const DeclEntry e[1] = {Entry(0, 0, 0)};

      /* 条数 1～4 放行（被写的缓冲槽 0 有步长）；5 拒绝并带取值。 */
      unsigned strides[MAX_BUFFERS];
      Strides(16, strides);
      for (unsigned n = 1; n <= MAX_BUFFERS; n++)
         CHECK(CheckDeclaration(e, 1, strides, n, 0).verdict == GS_DECL_OK);

      const DeclVerdict vn = CheckDeclaration(e, 1, strides, 5, 0);
      CHECK(vn.verdict == GS_DECL_REJECT_NUM_STRIDES && vn.value == 5);

      /* 被写的缓冲槽必须有步长：槽号 ≥ 条数时拒绝并带槽号与条数。 */
      {
         const DeclEntry slot2[1] = {Entry(0, 2, 0)};
         const DeclVerdict v = CheckDeclaration(slot2, 1, strides, 2, 0);
         CHECK(v.verdict == GS_DECL_REJECT_NO_STRIDE);
         CHECK(v.slot == 2 && v.value == 2);
      }

      /* 条数 0：有被写的缓冲就拒（槽 0 没有步长）；全是空洞声明没有缓冲
       * 被写，放行。 */
      {
         const DeclVerdict v = CheckDeclaration(e, 1, strides, 0, 0);
         CHECK(v.verdict == GS_DECL_REJECT_NO_STRIDE);
         CHECK(v.slot == 0 && v.value == 0);

         const DeclEntry holes[1] = {Hole(0, 0)};
         CHECK(CheckDeclaration(holes, 1, strides, 0, 0).verdict ==
               GS_DECL_OK);
      }

      /* 被写缓冲的步长：4、1020、1024 与 2048 放行（2048 =
       * D3D11_SO_BUFFER_MAX_STRIDE_IN_BYTES，上限恰好放行）。 */
      CHECK(MAX_STRIDE_DWORDS * 4u == 2048u);
      CHECK(CheckDeclaration(e, 1, strides, 1, 0).verdict == GS_DECL_OK);
      static const unsigned ok_stride[] = {4u, 1020u, 1024u, 2048u};
      for (unsigned i = 0; i < sizeof(ok_stride) / sizeof(ok_stride[0]); i++) {
         Strides(ok_stride[i], strides);
         CHECK(CheckDeclaration(e, 1, strides, 4, 0).verdict == GS_DECL_OK);
      }

      /* 0、2052（超上限的最小 4 倍数）、4096、6（非 4 的倍数）、0xFFFFFFFC 拒绝
       * 并带槽号与取值。 */
      static const unsigned bad_stride[] = {0u, 2052u, 4096u, 6u, 0xFFFFFFFCu};
      for (unsigned i = 0; i < sizeof(bad_stride) / sizeof(bad_stride[0]); i++) {
         Strides(bad_stride[i], strides);
         const DeclVerdict v = CheckDeclaration(e, 1, strides, 4, 0);
         CHECK(v.verdict == GS_DECL_REJECT_STRIDE);
         CHECK(v.slot == 0 && v.value == bad_stride[i]);
      }

      /* 没被写到的缓冲的步长不核：缓冲 1 的步长坏，声明只写缓冲 0。 */
      Strides(16, strides);
      strides[1] = 0;
      CHECK(CheckDeclaration(e, 1, strides, 4, 0).verdict == GS_DECL_OK);
   }

   /* 6. 判定次序：条目级（流号、缓冲归属）先于 RasterizedStream，再先于
    *    步长；同一声明有多个问题时报排在前面的那个。 */
   {
      const DeclEntry clash[2] = {Entry(0, 0, 0), Entry(1, 0, 0)};
      unsigned strides[MAX_BUFFERS];
      Strides(0, strides);   /* 步长也坏 */

      DeclVerdict v = CheckDeclaration(clash, 2, strides, 4, 4);
      CHECK(v.verdict == GS_DECL_REJECT_BUFFER_SHARED);

      const DeclEntry ok_e[1] = {Entry(0, 0, 0)};
      v = CheckDeclaration(ok_e, 1, strides, 4, 4);
      CHECK(v.verdict == GS_DECL_REJECT_RASTERIZED && v.value == 4);

      /* 槽号越界的条目排在后面、流号越界的条目排在前面：报流号 */
      const DeclEntry stream_first[2] = {Entry(4, 0, 0), Entry(0, 7, 0)};
      v = CheckDeclaration(stream_first, 2, strides, 4, 0);
      CHECK(v.verdict == GS_DECL_REJECT_STREAM && v.entry == 0);
   }

   /* 7. 缓冲槽号先于作下标核：0～3 放行（第 2 组已覆盖），4（越界最小值）、
    *    7 与 0xFFFFFFFF 拒绝并带条目号与槽号；空洞条目的槽号同样核（调用方按
    *    槽累计空洞的分量）；越界条目之前的合法条目不影响结论。 */
   {
      static const unsigned bad_slot[] = {4u, 7u, 0xFFFFFFFFu};
      unsigned strides[MAX_BUFFERS];
      Strides(16, strides);

      for (unsigned i = 0; i < sizeof(bad_slot) / sizeof(bad_slot[0]); i++) {
         const DeclEntry e[2] = {Entry(0, 0, 0), Entry(0, bad_slot[i], 1)};
         const DeclVerdict v = CheckDeclaration(e, 2, strides, 4, 0);
         CHECK(v.verdict == GS_DECL_REJECT_SLOT);
         CHECK(v.entry == 1 && v.slot == bad_slot[i]);

         const DeclEntry hole[1] = {Hole(0, bad_slot[i])};
         const DeclVerdict vh = CheckDeclaration(hole, 1, strides, 4, 0);
         CHECK(vh.verdict == GS_DECL_REJECT_SLOT);
         CHECK(vh.entry == 0 && vh.slot == bad_slot[i]);
      }
   }

   if (g_failures) {
      fprintf(stderr, "gs stream policy: %d check(s) failed\n", g_failures);
      return 1;
   }
   fprintf(stdout, "gs stream policy: stream numbers 0..3 per value, "
                   "single stream per buffer, holes skipped, rasterized "
                   "stream 0..3 / no-rasterize per value, strides 4..2048 B, "
                   "verdict order, buffer slots 0..3\n");
   return 0;
}
