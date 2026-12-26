/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Wrap_test.cpp --
 *    D3D9Wrap.h（坐标环绕的纯判定）的主机单测。七组输入：
 *      1. 状态号：WRAP0～7 是 128～135，WRAP8～15 是 198～205
 *         [SDK: shared/d3d9types.h 的 D3DRS_WRAP0～15]，两段两侧紧邻的号
 *         （127、136、197、206）与开发板实测由运行时恢复的保留槽 196、197
 *         都不是 WRAP 状态。
 *      2. 取值：16 个状态各取 0、1、2、4、8、0xF、0x10、0xFFFFFFFF。掩码只取
 *         低 4 位（D3DWRAPCOORD_0～3，[SDK: shared/d3d9types.h 的 D3DWRAPCOORD_*]），其余
 *         位记为 SDK 没定义的位。开发板上还没有收到过非零的 WRAP 取值，按 SDK
 *         逐值输入。
 *      3. 像素着色器的输入到掩码：开发板实测 -states 点精灵相的输入清单
 *         （ps_3_0 以前，颜色掩码 0x01、纹理坐标掩码 0x0001，即 COLOR0 与
 *         TEXCOORD0）按原样输入；另加 ps_3_0 声明 TEXCOORD0 与 TEXCOORD8。
 *      4. 图元：点、线段、三角形要不要经几何着色器。
 *      5. 参考换算，期望值取自电脑上 NVIDIA 原生 D3D9 对探针 -states 环绕相的
 *         读回：4×1 纹理四列依次红、绿、蓝、黄，点采样，ADDRESSU=WRAP，左侧
 *         两个顶点 u=0.8、右侧顶点 u=0.2。WRAP0=D3DWRAPCOORD_0 时实测读回左黄
 *         右红（u 从 0.8 经 1.0 到 1.2），不设时是蓝与绿。
 *      6. 参考换算的边界：差恰为 0.5 与 -0.5 不改；负坐标 -0.9 对 0.9；掩码
 *         0x1、0x2、0x4、0x8、0xF 各只改对应的分量；线段两个顶点。
 *      7. 几何着色器的键：加项与同名项合并、相等、哈希、空槽、命中与轮转。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（只在 x64 主机上编）。
 * 文档：D9-DEV-STATE
 */

#include "D3D9Wrap.h"

#include <math.h>
#include <stdio.h>

using namespace d3d10umd_d9wrap;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

static bool
Near(float a, float b)
{
   return fabsf(a - b) < 1e-5f;
}

/* 探针的 4×1 纹理在坐标 u 处点采样、ADDRESSU=WRAP 取到第几列：0 红、1 绿、
 * 2 蓝、3 黄。 */
static unsigned
ProbeTexelColumn(float u)
{
   const float f = u - floorf(u);
   unsigned column = (unsigned)(f * 4.0f);
   return column > 3u ? 3u : column;
}

/* 探针三角形里一个读点的 u：左侧顶点与右侧顶点之间按 t 线性插值。 */
static float
Lerp(float left, float right, float t)
{
   return left + (right - left) * t;
}

int
main(void)
{
   /* 1. 状态号。 */
   {
      for (unsigned n = 0; n < WRAP_STATE_COUNT; ++n) {
         const unsigned state = n < 8u ? 128u + n : 198u + (n - 8u);
         unsigned index = 99u;
         CHECK(WrapStateIndex(state, &index) && index == n);
         CHECK(WrapStateForIndex(n) == state);
      }
      unsigned index = 99u;
      const unsigned not_wrap[] = { 0u, 7u, 127u, 136u, 196u, 197u, 206u,
                                    255u, 0xffffffffu };
      for (unsigned i = 0; i < sizeof(not_wrap) / sizeof(not_wrap[0]); ++i)
         CHECK(!WrapStateIndex(not_wrap[i], &index));
      CHECK(index == 99u);
   }

   /* 2. 取值逐个过，16 个状态都是同一口径。 */
   {
      const unsigned values[8] = { 0u, 1u, 2u, 4u, 8u, 0xfu, 0x10u,
                                   0xffffffffu };
      const unsigned masks[8] = { 0u, 1u, 2u, 4u, 8u, 0xfu, 0u, 0xfu };
      const bool undefined[8] = { false, false, false, false, false, false,
                                  true, true };
      for (unsigned n = 0; n < WRAP_STATE_COUNT; ++n) {
         for (unsigned i = 0; i < 8; ++i) {
            unsigned wrap[WRAP_STATE_COUNT] = {};
            wrap[n] = values[i];
            CHECK(WrapValueMask(values[i]) == masks[i]);
            CHECK(WrapValueHasUndefinedBits(values[i]) == undefined[i]);
            CHECK(WrapInputMask(wrap, n) == masks[i]);
            CHECK(WrapAnyStateSet(wrap) == (masks[i] != 0u));
            /* 别的组不受影响。 */
            CHECK(WrapInputMask(wrap, (n + 1u) % WRAP_STATE_COUNT) == 0u);
         }
      }
      /* SDK 的三个别名 D3DWRAP_U、V、W 与 D3DWRAPCOORD_0～2 同值。 */
      CHECK(WrapValueMask(0x1u | 0x2u | 0x4u) == 0x7u);
   }

   /* 3. 像素着色器的输入到掩码。 */
   {
      /* 开发板实测的清单：COLOR0 与 TEXCOORD0。探针环绕相设 WRAP0=1。 */
      unsigned wrap[WRAP_STATE_COUNT] = {};
      wrap[0] = 0x1u;
      CHECK(WrapInputMask(wrap, WRAP_NOT_TEXCOORD) == 0u);   /* COLOR0 */
      CHECK(WrapInputMask(wrap, 0u) == 0x1u);                /* TEXCOORD0 */

      /* ps_3_0 声明 TEXCOORD0 与 TEXCOORD8：各用各的状态。 */
      wrap[0] = 0x3u;
      wrap[8] = 0x8u;
      CHECK(WrapInputMask(wrap, 0u) == 0x3u);
      CHECK(WrapInputMask(wrap, 8u) == 0x8u);
      CHECK(WrapInputMask(wrap, 1u) == 0u);
      CHECK(WrapInputMask(wrap, 15u) == 0u);
      /* 组号 16 以上没有对应的状态。 */
      CHECK(WrapInputMask(wrap, 16u) == 0u);
      CHECK(WrapInputMask(wrap, 255u) == 0u);

      /* 状态设了但像素着色器不读那一组：没有一项掩码非零。 */
      unsigned only7[WRAP_STATE_COUNT] = {};
      only7[7] = 0xfu;
      CHECK(WrapAnyStateSet(only7));
      CHECK(WrapInputMask(only7, 0u) == 0u);
   }

   /* 4. 图元。 */
   {
      CHECK(!WrapNeedsGs(WRAP_PRIM_POINT, true));
      CHECK(WrapNeedsGs(WRAP_PRIM_LINE, true));
      CHECK(WrapNeedsGs(WRAP_PRIM_TRIANGLE, true));
      CHECK(!WrapNeedsGs(WRAP_PRIM_POINT, false));
      CHECK(!WrapNeedsGs(WRAP_PRIM_LINE, false));
      CHECK(!WrapNeedsGs(WRAP_PRIM_TRIANGLE, false));
      CHECK(!WrapNeedsGs(0u, true));
      CHECK(!WrapNeedsGs(4u, true));
   }

   /* 5. 探针的几何，期望值是 NVIDIA 的实测读回。 */
   {
      /* 不设 WRAP0：u 从 0.8 到 0.2，左读点蓝（第 2 列）、右读点绿（第 1 列）。 */
      float plain[3][4] = { { 0.8f, 0.5f, 0.0f, 1.0f },
                            { 0.8f, 0.5f, 0.0f, 1.0f },
                            { 0.2f, 0.5f, 0.0f, 1.0f } };
      WrapReference(plain, 3, 0u);
      CHECK(plain[0][0] == 0.8f && plain[1][0] == 0.8f && plain[2][0] == 0.2f);
      CHECK(ProbeTexelColumn(Lerp(plain[0][0], plain[2][0], 0.25f)) == 2u);
      CHECK(ProbeTexelColumn(Lerp(plain[0][0], plain[2][0], 0.75f)) == 1u);

      /* WRAP0=D3DWRAPCOORD_0：右侧顶点变成 1.2，左读点黄（第 3 列）、右读点
       * 红（第 0 列）。 */
      float wrapped[3][4] = { { 0.8f, 0.5f, 0.0f, 1.0f },
                              { 0.8f, 0.5f, 0.0f, 1.0f },
                              { 0.2f, 0.5f, 0.0f, 1.0f } };
      WrapReference(wrapped, 3, 0x1u);
      CHECK(wrapped[0][0] == 0.8f && wrapped[1][0] == 0.8f);
      CHECK(Near(wrapped[2][0], 1.2f));
      CHECK(wrapped[2][1] == 0.5f && wrapped[2][2] == 0.0f &&
            wrapped[2][3] == 1.0f);
      CHECK(ProbeTexelColumn(Lerp(wrapped[0][0], wrapped[2][0], 0.25f)) == 3u);
      CHECK(ProbeTexelColumn(Lerp(wrapped[0][0], wrapped[2][0], 0.75f)) == 0u);

      /* 同一个三角形换一个起始顶点（右侧顶点排第 0 个）：左侧两个顶点变成
       * -0.2，整个图元平移了 1，ADDRESSU=WRAP 下读到的颜色相同。 */
      float rotated[3][4] = { { 0.2f, 0.5f, 0.0f, 1.0f },
                              { 0.8f, 0.5f, 0.0f, 1.0f },
                              { 0.8f, 0.5f, 0.0f, 1.0f } };
      WrapReference(rotated, 3, 0x1u);
      CHECK(rotated[0][0] == 0.2f);
      CHECK(Near(rotated[1][0], -0.2f) && Near(rotated[2][0], -0.2f));
      CHECK(ProbeTexelColumn(Lerp(rotated[1][0], rotated[0][0], 0.25f)) == 3u);
      CHECK(ProbeTexelColumn(Lerp(rotated[1][0], rotated[0][0], 0.75f)) == 0u);
   }

   /* 6. 边界。 */
   {
      /* 差恰为 0.5 与 -0.5：两段一样长，不改。取值都能精确表示。 */
      float half[3][4] = { { 0.25f, 0.75f, 0.0f, 0.0f },
                           { 0.75f, 0.25f, 0.0f, 0.0f },
                           { 0.25f, 0.75f, 0.0f, 0.0f } };
      WrapReference(half, 3, 0xfu);
      CHECK(half[1][0] == 0.75f && half[1][1] == 0.25f);
      CHECK(half[2][0] == 0.25f && half[2][1] == 0.75f);

      /* 刚过 0.5 就改。 */
      float over[2][4] = { { 0.0f, 0.75f, 0.0f, 0.0f },
                           { 0.625f, 0.125f, 0.0f, 0.0f } };
      WrapReference(over, 2, 0x3u);
      CHECK(over[1][0] == -0.375f && over[1][1] == 1.125f);

      /* 负坐标：-0.9 对 0.9，差 1.8 大于 0.5，减 1 得 -0.1；反过来差 -1.8，
       * 加 1 得 0.1。每个顶点只调整一次。 */
      float neg[2][4] = { { -0.9f, 0.9f, 0.0f, 0.0f },
                          { 0.9f, -0.9f, 0.0f, 0.0f } };
      WrapReference(neg, 2, 0x3u);
      CHECK(neg[0][0] == -0.9f && neg[0][1] == 0.9f);
      CHECK(Near(neg[1][0], -0.1f) && Near(neg[1][1], 0.1f));

      /* 掩码逐位：只有掩码里的分量被改。四个分量的差都是 0.75。 */
      const unsigned masks[5] = { 0x1u, 0x2u, 0x4u, 0x8u, 0xfu };
      for (unsigned m = 0; m < 5; ++m) {
         float tri[3][4] = { { 0.0f, 0.0f, 0.0f, 0.0f },
                             { 0.75f, 0.75f, 0.75f, 0.75f },
                             { 0.25f, 0.25f, 0.25f, 0.25f } };
         WrapReference(tri, 3, masks[m]);
         for (unsigned c = 0; c < 4; ++c) {
            const bool on = (masks[m] & (1u << c)) != 0;
            CHECK(tri[0][c] == 0.0f);
            CHECK(tri[1][c] == (on ? -0.25f : 0.75f));
            CHECK(tri[2][c] == 0.25f);
         }
      }

      /* 线段：只有第 1 个顶点参与。 */
      float line[2][4] = { { 0.875f, 0.0f, 0.0f, 0.0f },
                           { 0.125f, 0.0f, 0.0f, 0.0f } };
      WrapReference(line, 2, 0x1u);
      CHECK(line[0][0] == 0.875f && line[1][0] == 1.125f);

      /* 一个顶点（点）：没有可换算的差。 */
      float point[1][4] = { { 0.875f, 0.0f, 0.0f, 0.0f } };
      WrapReference(point, 1, 0xfu);
      CHECK(point[0][0] == 0.875f);
   }

   /* 7. 几何着色器的键。语义名取 TGSI 的 COLOR(1) 与 GENERIC(5)
    * [参考: src/gallium/include/pipe/p_shader_tokens.h 的 TGSI_SEMANTIC_*]。 */
   {
      const unsigned SEM_COLOR = 1u;
      const unsigned SEM_GENERIC = 5u;

      CHECK(sizeof(WrapGsVarying) == 4u);
      CHECK(sizeof(WrapGsKey) == WRAP_GS_MAX_VARYINGS * 4u + 4u);

      /* 开发板实测的输入清单（COLOR0、TEXCOORD0）加探针的 WRAP0=1。 */
      WrapGsKey a;
      WrapGsKeyInit(&a, WRAP_PRIM_TRIANGLE, 0u);
      CHECK(!WrapGsKeyIsEmpty(&a));
      CHECK(!WrapGsKeyAnyMask(&a));
      CHECK(WrapGsKeyAddVarying(&a, SEM_COLOR, 0u, 0u));
      CHECK(!WrapGsKeyAnyMask(&a));
      CHECK(WrapGsKeyAddVarying(&a, SEM_GENERIC, 0u, 0x1u));
      CHECK(WrapGsKeyAnyMask(&a));
      CHECK(a.num_varyings == 2u);
      CHECK(a.varyings[1].semantic == SEM_GENERIC &&
            a.varyings[1].index == 0u && a.varyings[1].mask == 0x1u);

      /* 同名项只留一份，掩码取并集；掩码的高位不进键。 */
      CHECK(WrapGsKeyAddVarying(&a, SEM_GENERIC, 0u, 0xf2u));
      CHECK(a.num_varyings == 2u && a.varyings[1].mask == 0x3u);

      /* 同样的取值建出的键相等、哈希相等；任一字段不同键不同。 */
      WrapGsKey b;
      WrapGsKeyInit(&b, WRAP_PRIM_TRIANGLE, 0u);
      WrapGsKeyAddVarying(&b, SEM_COLOR, 0u, 0u);
      WrapGsKeyAddVarying(&b, SEM_GENERIC, 0u, 0x3u);
      CHECK(WrapGsKeySame(&a, &b));
      CHECK(WrapGsKeyHash(&a) == WrapGsKeyHash(&b));

      WrapGsKey line = b;
      line.prim_vertices = (uint8_t)WRAP_PRIM_LINE;
      CHECK(!WrapGsKeySame(&a, &line));
      CHECK(WrapGsKeyHash(&a) != WrapGsKeyHash(&line));
      WrapGsKey clip = b;
      clip.clip_plane_mask = 0x1u;
      CHECK(!WrapGsKeySame(&a, &clip));
      WrapGsKey mask = b;
      mask.varyings[1].mask = 0x1u;
      CHECK(!WrapGsKeySame(&a, &mask));
      WrapGsKey sem = b;
      sem.varyings[1].index = 8u;
      CHECK(!WrapGsKeySame(&a, &sem));

      /* 放满 32 项之后再加新项失败，加已有的项仍然成功。 */
      WrapGsKey full;
      WrapGsKeyInit(&full, WRAP_PRIM_LINE, 0xffu);
      for (unsigned i = 0; i < WRAP_GS_MAX_VARYINGS; ++i)
         CHECK(WrapGsKeyAddVarying(&full, SEM_GENERIC, i, 0u));
      CHECK(!WrapGsKeyAddVarying(&full, SEM_GENERIC, 99u, 0x1u));
      CHECK(WrapGsKeyAddVarying(&full, SEM_GENERIC, 31u, 0x8u));
      CHECK(full.num_varyings == WRAP_GS_MAX_VARYINGS);
      CHECK(full.varyings[31].mask == 0x8u);

      /* 选槽：全零的槽是空槽。 */
      WrapGsKey cache[4];
      memset(cache, 0, sizeof(cache));
      for (unsigned i = 0; i < 4; ++i)
         CHECK(WrapGsKeyIsEmpty(&cache[i]));
      unsigned recycle = 0;
      bool hit = true;
      unsigned slot = WrapGsVariantSlot(cache, 4, &a, &recycle, &hit);
      CHECK(!hit && slot == 0u && recycle == 0u);
      cache[slot] = a;
      slot = WrapGsVariantSlot(cache, 4, &b, &recycle, &hit);
      CHECK(hit && slot == 0u);
      slot = WrapGsVariantSlot(cache, 4, &line, &recycle, &hit);
      CHECK(!hit && slot == 1u);
      cache[slot] = line;
      cache[2] = clip;
      cache[3] = mask;
      /* 四个槽占满：未命中按轮转位置覆盖，位置推进并回绕。 */
      slot = WrapGsVariantSlot(cache, 4, &sem, &recycle, &hit);
      CHECK(!hit && slot == 0u && recycle == 1u);
      cache[slot] = sem;
      slot = WrapGsVariantSlot(cache, 4, &a, &recycle, &hit);
      CHECK(!hit && slot == 1u && recycle == 2u);
      recycle = 3;
      slot = WrapGsVariantSlot(cache, 4, &full, &recycle, &hit);
      CHECK(!hit && slot == 3u && recycle == 0u);
      slot = WrapGsVariantSlot(cache, 4, &sem, &recycle, &hit);
      CHECK(hit && slot == 0u && recycle == 0u);
   }

   if (g_failures) {
      fprintf(stderr, "D3D9Wrap_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("D3D9Wrap_test: OK\n");
   return 0;
}
