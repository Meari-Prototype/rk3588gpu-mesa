/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * IndirectDrawPolicy_test.cpp --
 *    绘制入口纯判定（IndirectDrawPolicy.h）的 PC 单测。九组判据：
 *      1. 对齐：0、4、8、12、16 与 2、3、5、6、7、10；0xFFFFFFFF（低两位 3）
 *         与 0xFFFFFFFC（低两位 0，走范围判）。
 *      2. 非索引的范围（要放 16 字节）：恰好放下、差 1 字节、空缓冲、偏移等于
 *         缓冲大小、缓冲中段的最后一个合法偏移。
 *      3. 索引的范围（要放 20 字节）：同上，另核 16 / 20 字节分界。
 *      4. 判定次序：既不对齐又越界时回对齐。
 *      5. 参数结构字数：非索引 4、索引 5，与 SDK 头两个结构的字节数一致。
 *      6. 原因串非空（日志直接引用）。
 *      7. 全零索引缓冲的大小（ZeroIndexBufferBytes）：个数 0、1、3，128 MiB
 *         上限两侧，32 位乘法会回绕的 0x40000001、约 4 GiB 的 0x3FFFFFFF 与
 *         IndexCount 的最大值 0xFFFFFFFF。
 *      8. 带索引的间接绘制取哪一块索引缓冲（ChooseIndirectIndexSource）：
 *         没绑缓冲（含残留偏移）、偏移 0、偏移在缓冲内（含不是索引宽度倍数的
 *         偏移）、偏移等于与超过缓冲字节数、偏移 0xFFFFFFFF。
 *      9. 开发板实测的输入：fl11probe -pipe 的 ind_draw、ind_draw_idx 两组建的
 *         参数缓冲、索引缓冲与 IA 字节偏移，以及顶点着色器带 UAV 一组的 36 字节
 *         参数缓冲。
 *    输入的依据：两个参数结构 16 / 20 字节、偏移 4 字节对齐，取自 SDK 头
 *    d3d11.h 的 D3D11_DRAW_INSTANCED_INDIRECT_ARGS 与
 *    D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS；IndexCount 的最大值与 128 MiB
 *    取自 d3d11.h 的 D3D11_REQ_DRAWINDEXED_INDEX_COUNT_2_TO_EXP 与
 *    D3D11_REQ_RESOURCE_SIZE_IN_MEGABYTES_EXPRESSION_A_TERM。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_indir_draw；只
 *    #include 前端目录里的 IndirectDrawPolicy.h，不链别的库。
 * 文档：D11-PIPE-INDIR
 */

#include "IndirectDrawPolicy.h"

#include <stddef.h>
#include <stdio.h>

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

/* SDK 头 d3d11.h 的两个参数结构（字段名与顺序按原样写）：
 *   typedef struct D3D11_DRAW_INSTANCED_INDIRECT_ARGS {
 *      UINT VertexCountPerInstance; UINT InstanceCount;
 *      UINT StartVertexLocation;    UINT StartInstanceLocation;
 *   } D3D11_DRAW_INSTANCED_INDIRECT_ARGS;
 *   typedef struct D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS {
 *      UINT IndexCountPerInstance;  UINT InstanceCount;
 *      UINT StartIndexLocation;     INT BaseVertexLocation;
 *      UINT StartInstanceLocation;
 *   } D3D11_DRAW_INDEXED_INSTANCED_INDIRECT_ARGS;
 * 第 5 组用它们核参数结构的字节数。 */
struct TestDrawArgsNonindexed {
   unsigned vertex_count_per_instance;
   unsigned instance_count;
   unsigned start_vertex_location;
   unsigned start_instance_location;
};

struct TestDrawArgsIndexed {
   unsigned index_count_per_instance;
   unsigned instance_count;
   unsigned start_index_location;
   int base_vertex_location;   /* INT：运行时写的是有符号数 */
   unsigned start_instance_location;
};

int
main(void)
{
   using namespace d3d10umd_indir;

   /* 1. 对齐。4 的倍数是合法的起点，其余拒绝。两个入口同一规则。 */
   {
      CHECK(CheckArgsRange(64u, 0u, false) == INDIR_OK);
      CHECK(CheckArgsRange(64u, 4u, false) == INDIR_OK);
      CHECK(CheckArgsRange(64u, 8u, false) == INDIR_OK);
      CHECK(CheckArgsRange(64u, 12u, false) == INDIR_OK);
      CHECK(CheckArgsRange(64u, 16u, false) == INDIR_OK);

      CHECK(CheckArgsRange(64u, 2u, false) == INDIR_REJECT_ALIGN);
      CHECK(CheckArgsRange(64u, 3u, false) == INDIR_REJECT_ALIGN);
      CHECK(CheckArgsRange(64u, 5u, false) == INDIR_REJECT_ALIGN);
      CHECK(CheckArgsRange(64u, 6u, false) == INDIR_REJECT_ALIGN);
      CHECK(CheckArgsRange(64u, 7u, false) == INDIR_REJECT_ALIGN);
      CHECK(CheckArgsRange(64u, 10u, false) == INDIR_REJECT_ALIGN);

      CHECK(CheckArgsRange(64u, 0u, true) == INDIR_OK);
      CHECK(CheckArgsRange(64u, 4u, true) == INDIR_OK);
      CHECK(CheckArgsRange(64u, 2u, true) == INDIR_REJECT_ALIGN);

      /* 0xFFFFFFFF 的低两位是 3，先按对齐拒绝；0xFFFFFFFC 对齐，走范围判。 */
      CHECK(CheckArgsRange(64u, 0xFFFFFFFFu, false) == INDIR_REJECT_ALIGN);
      CHECK(CheckArgsRange(64u, 0xFFFFFFFCu, false) == INDIR_REJECT_RANGE);
   }

   /* 2. 非索引的范围。参数结构 16 字节。 */
   {
      /* 缓冲恰好 16 字节：只有一个合法起点。 */
      CHECK(CheckArgsRange(16u, 0u, false) == INDIR_OK);
      CHECK(CheckArgsRange(16u, 4u, false) == INDIR_REJECT_RANGE);
      CHECK(CheckArgsRange(15u, 0u, false) == INDIR_REJECT_RANGE);
      CHECK(CheckArgsRange(0u, 0u, false) == INDIR_REJECT_RANGE);

      /* 缓冲 32 字节：最后一个合法起点是 16。 */
      CHECK(CheckArgsRange(32u, 16u, false) == INDIR_OK);
      CHECK(CheckArgsRange(32u, 20u, false) == INDIR_REJECT_RANGE);
      CHECK(CheckArgsRange(32u, 32u, false) == INDIR_REJECT_RANGE);
   }

   /* 3. 索引的范围。参数结构 20 字节，与非索引差一个 BaseVertexLocation。 */
   {
      CHECK(CheckArgsRange(20u, 0u, true) == INDIR_OK);
      CHECK(CheckArgsRange(19u, 0u, true) == INDIR_REJECT_RANGE);
      CHECK(CheckArgsRange(16u, 0u, true) == INDIR_REJECT_RANGE);

      /* 缓冲 40 字节：最后一个合法起点是 20；非索引在同一个缓冲里还能放在 24。 */
      CHECK(CheckArgsRange(40u, 20u, true) == INDIR_OK);
      CHECK(CheckArgsRange(40u, 24u, true) == INDIR_REJECT_RANGE);
      CHECK(CheckArgsRange(40u, 24u, false) == INDIR_OK);
      CHECK(CheckArgsRange(40u, 28u, false) == INDIR_REJECT_RANGE);
   }

   /* 4. 判定次序：越界且不对齐时回对齐。 */
   {
      CHECK(CheckArgsRange(16u, 9u, false) == INDIR_REJECT_ALIGN);
      CHECK(CheckArgsRange(16u, 0xFFFFFFFEu, true) == INDIR_REJECT_ALIGN);
   }

   /* 5. 参数结构字数。 */
   {
      CHECK(ArgsWordsFor(false) == 4u);
      CHECK(ArgsWordsFor(true) == 5u);
   }

   /* 6. 原因串非空（日志直接引用）。 */
   {
      CHECK(IndirVerdictText(INDIR_OK) != NULL);
      CHECK(IndirVerdictText(INDIR_REJECT_ALIGN)[0] != '\0');
      CHECK(IndirVerdictText(INDIR_REJECT_RANGE)[0] != '\0');
   }

   /* 7. 全零索引缓冲的大小（ZeroIndexBufferBytes）。字节数按 64 位算：
    *    0x40000001 个索引在 32 位乘法里回绕成 4 字节，0x3FFFFFFF 个约 4 GiB，
    *    两者都必须判为超限而不是分配一块小缓冲；0xFFFFFFFF 是 IndexCount 的
    *    最大值（D3D11_REQ_DRAWINDEXED_INDEX_COUNT_2_TO_EXP 为 32）。
    *    0x02000000 个恰好 128 MiB，放行；多 1 个即超限。 */
   {
      {
         const ZeroIbPlan p = ZeroIndexBufferBytes(0u);
         CHECK(p.verdict == ZERO_IB_EMPTY);
         CHECK(p.bytes == 0u);
      }
      {
         const ZeroIbPlan p = ZeroIndexBufferBytes(1u);
         CHECK(p.verdict == ZERO_IB_OK);
         CHECK(p.bytes == 4u);
      }
      {
         const ZeroIbPlan p = ZeroIndexBufferBytes(3u);
         CHECK(p.verdict == ZERO_IB_OK);
         CHECK(p.bytes == 12u);
      }
      {
         const ZeroIbPlan p = ZeroIndexBufferBytes(0x02000000u);
         CHECK(p.verdict == ZERO_IB_OK);
         CHECK(p.bytes == 128ull * 1024ull * 1024ull);
      }
      {
         const ZeroIbPlan p = ZeroIndexBufferBytes(0x02000001u);
         CHECK(p.verdict == ZERO_IB_TOO_LARGE);
         CHECK(p.bytes == 128ull * 1024ull * 1024ull + 4ull);
      }
      {
         const ZeroIbPlan p = ZeroIndexBufferBytes(0x40000001u);
         CHECK(p.verdict == ZERO_IB_TOO_LARGE);
         CHECK(p.bytes == 0x100000004ull);
      }
      {
         const ZeroIbPlan p = ZeroIndexBufferBytes(0x3FFFFFFFu);
         CHECK(p.verdict == ZERO_IB_TOO_LARGE);
         CHECK(p.bytes == 0xFFFFFFFCull);
      }
      {
         const ZeroIbPlan p = ZeroIndexBufferBytes(0xFFFFFFFFu);
         CHECK(p.verdict == ZERO_IB_TOO_LARGE);
         CHECK(p.bytes == 0x3FFFFFFFCull);
      }

      CHECK(ZERO_IB_MAX_BYTES == 128ull * 1024ull * 1024ull);
      CHECK((unsigned)ZERO_IB_INDEX_BYTES == 4u);
      CHECK((unsigned)ZERO_IB_INDIRECT_BYTES == 4096u);
      CHECK(ZeroIbVerdictText(ZERO_IB_EMPTY)[0] != '\0');
      CHECK(ZeroIbVerdictText(ZERO_IB_TOO_LARGE)[0] != '\0');
   }

   /* 8. 带索引的间接绘制取哪一块索引缓冲（ChooseIndirectIndexSource）。 */
   {
      struct SrcCase {
         bool has_ib;
         unsigned ib_bytes, ib_offset;
         IndirectIndexSource want;
         unsigned want_copy;
         const char *what;
      };
      static const SrcCase cases[] = {
         /* 没绑索引缓冲：全零，与设备上残留的偏移无关。 */
         {false, 0u, 0u, INDEX_SRC_ZERO, 0u, "no index buffer"},
         {false, 0u, 12u, INDEX_SRC_ZERO, 0u, "no index buffer, stale offset"},
         /* 偏移为 0：原样交。 */
         {true, 48u, 0u, INDEX_SRC_BOUND, 0u, "offset 0"},
         /* 偏移在缓冲内：拷贝剩下的字节，含不是索引宽度倍数的偏移。 */
         {true, 48u, 4u, INDEX_SRC_TAIL_COPY, 44u, "offset 4"},
         {true, 48u, 12u, INDEX_SRC_TAIL_COPY, 36u, "offset 12"},
         {true, 48u, 2u, INDEX_SRC_TAIL_COPY, 46u, "offset 2 (16-bit indices)"},
         {true, 48u, 47u, INDEX_SRC_TAIL_COPY, 1u, "offset one byte before the end"},
         /* 偏移不小于缓冲字节数：每次读都越界，按 0 处理。 */
         {true, 48u, 48u, INDEX_SRC_ZERO, 0u, "offset at the end"},
         {true, 48u, 64u, INDEX_SRC_ZERO, 0u, "offset past the end"},
         {true, 48u, 0xFFFFFFFFu, INDEX_SRC_ZERO, 0u, "offset 0xFFFFFFFF"},
      };

      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
         const SrcCase &c = cases[i];
         const IndirectIndexPlan p =
            ChooseIndirectIndexSource(c.has_ib, c.ib_bytes, c.ib_offset);
         if (p.source != c.want || p.copy_bytes != c.want_copy) {
            fprintf(stderr, "FAIL index source case %u (%s): got source %u copy "
                    "%u\n", i, c.what, (unsigned)p.source, p.copy_bytes);
            g_failures++;
         }
      }
   }

   /* 9. 开发板实测的输入。fl11probe -pipe 在开发板上建的缓冲与绑定（写法见
    *    rk3588gpu-win/mesa/tests/fl11probe/fl11probe.c 的 work_pipe_ind_draw、
    *    work_pipe_ind_draw_idx）：ind_draw 的参数缓冲 16 字节、偏移 0；
    *    ind_draw_idx 的参数缓冲 20 字节、偏移 0，索引缓冲是 12 个 R32_UINT
    *    （48 字节）、IA 字节偏移 0，参数 {3,2,9,-3,2}。两笔都原样交给驱动，
    *    索引缓冲原样交。顶点着色器带 UAV 的一组把 9 个字写进 36 字节的缓冲，
    *    非索引结构在偏移 0、索引结构在偏移 16。 */
   {
      CHECK(CheckArgsRange(16u, 0u, false) == INDIR_OK);
      CHECK(CheckArgsRange(20u, 0u, true) == INDIR_OK);

      const IndirectIndexPlan p = ChooseIndirectIndexSource(true, 48u, 0u);
      CHECK(p.source == INDEX_SRC_BOUND);
      CHECK(p.copy_bytes == 0u);

      CHECK(CheckArgsRange(36u, 0u, false) == INDIR_OK);
      CHECK(CheckArgsRange(36u, 16u, true) == INDIR_OK);
      CHECK(CheckArgsRange(36u, 20u, true) == INDIR_REJECT_RANGE);
   }

   if (g_failures) {
      fprintf(stderr, "%d check(s) failed\n", g_failures);
      return 1;
   }
   printf("d3d10umd_indir_draw: all checks passed\n");
   return 0;
}
