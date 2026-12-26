/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ScanoutCaps_test.cpp --
 *    ScanoutCaps.h 纯逻辑的 PC 单测：六条判定次序与"前面的条件优先"、AFBC 族与
 *    非 ARM 厂商号的修饰符、可扫描格式（线性 10 位不能扫描、同格式 AFBC 可以）、
 *    子资源的范围（mip × 层）、VidPnSourceId 与 PlaneIdx 不参与判定、输出标志
 *    从不含 TRANSFORMATION_REQUIRED 与 TRANSFORMATION_DESIRED、pFlags 为空。
 *
 *    "单测要使用真实输入"：开发板实测的 dwm 主表面原样输入（`B8G8R8A8_UNORM`
 *    1920x1080、AFBC 修饰符 0x0800000000000051、Subresource 0、VidPnSourceId 0、
 *    PlaneIdx 0，建资源时 MiscFlags 0x20000、BindFlags 0xa8），期望
 *    flags=0x4。线性一侧开发板上没有调到，按 SDK 枚举输入：`DXGI_FORMAT_UNKNOWN`
 *    （0）与 `D3DWDDM2_6DDI_SCANOUT_FLAG_NONE`（0）。应用的可显示缓冲
 *    （MiscFlags 0x20002、BindFlags 0xa8、AFBC）与 dwm 主表面带同一组资源字段，
 *    两者在本判定里结果相同。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 AfbcPrimary_test.cpp，
 *    原因见那里的注释）。
 * 文档：D3D-PRES-SCANX
 */

#include "ScanoutCaps.h"

#include <stdio.h>

using namespace d3d10umd_scanout_caps;

/* SDK 与开发板实测的取值。 */
static const unsigned FMT_UNKNOWN = 0u;
static const unsigned FMT_R10G10B10A2_UNORM = 24u;
static const unsigned FMT_B8G8R8A8_UNORM = 87u;
static const uint64_t MODIFIER_LINEAR = 0ull;
static const uint64_t MODIFIER_AFBC = 0x0800000000000051ull;
static const uint64_t MODIFIER_AFBC_SPLIT = 0x0800000000000071ull;
static const uint64_t MODIFIER_AFBC_TILED = 0x0800000000000151ull;
static const uint64_t MODIFIER_OTHER_VENDOR = 0x0100000000000000ull;
static const uint64_t MODIFIER_DRM_INVALID = 0x00FFFFFFFFFFFFFFull;
static const unsigned VIDPN_UNINITIALIZED = 0xFFFFFFFFu;

static int g_failures;
static unsigned g_checks;

#define CHECK(cond) \
   do { \
      ++g_checks; \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 一份能扫描的线性资源：单 mip、单层、有 KMT 分配。 */
static Input
linear_input(void)
{
   Input in = {};
   in.resource_handle = true;
   in.subresource = 0;
   in.mip_levels = 1;
   in.array_size = 1;
   in.has_allocation = true;
   in.format = FMT_B8G8R8A8_UNORM;
   in.modifier = MODIFIER_LINEAR;
   in.vidpn_source = 0;
   in.plane = 0;
   return in;
}

/* 开发板实测的 dwm 主表面：AFBC 的 B8G8R8A8_UNORM，Subresource 0、源 0、平面 0。 */
static Input
dwm_primary_input(void)
{
   Input in = linear_input();
   in.format = FMT_B8G8R8A8_UNORM;
   in.modifier = MODIFIER_AFBC;
   in.vidpn_source = 0;
   in.plane = 0;
   return in;
}

static Answer
run(const Input &in)
{
   Answer answer = {};
   Answer logged = ScanoutCapsFor(in, &answer);

   /* 返回值与写进 pFlags 的回答必须是同一份 */
   CHECK(logged.flags == answer.flags);
   CHECK(logged.reason == answer.reason);
   return answer;
}

/* 判定次序的六条各一组，并核"前面的条件优先"。 */
static void
test_order(void)
{
   Input in;
   Answer a;

   /* 1. 资源句柄为空 */
   in = dwm_primary_input();
   in.resource_handle = false;
   a = run(in);
   CHECK(a.flags == FLAG_NONE);
   CHECK(a.reason == REASON_NO_RESOURCE);

   /* 2. 子资源号越出 mip × 层 */
   in = dwm_primary_input();
   in.subresource = 1;
   a = run(in);
   CHECK(a.flags == FLAG_NONE);
   CHECK(a.reason == REASON_SUBRESOURCE_OUT_OF_RANGE);

   /* 3. 没有 KMT 分配的资源不会被翻页 */
   in = dwm_primary_input();
   in.has_allocation = false;
   a = run(in);
   CHECK(a.flags == FLAG_NONE);
   CHECK(a.reason == REASON_NO_ALLOCATION);

   /* 4. 格式在这种布局下不能扫描：10 位线性 */
   in = linear_input();
   in.format = FMT_R10G10B10A2_UNORM;
   a = run(in);
   CHECK(a.flags == FLAG_NONE);
   CHECK(a.reason == REASON_NOT_SCANNABLE);

   /* 5. AFBC：时序不可预测 */
   a = run(dwm_primary_input());
   CHECK(a.flags == FLAG_UNPREDICTABLE_TIMING);
   CHECK(a.reason == REASON_AFBC_UNPREDICTABLE);

   /* 6. 线性：时序可预测，标志 0 */
   a = run(linear_input());
   CHECK(a.flags == FLAG_NONE);
   CHECK(a.reason == REASON_LINEAR_PREDICTABLE);

   /* 前面的条件优先：没有 KMT 分配的 AFBC 资源按第 3 条 */
   in = dwm_primary_input();
   in.has_allocation = false;
   a = run(in);
   CHECK(a.reason == REASON_NO_ALLOCATION);
   CHECK(a.flags == FLAG_NONE);

   /* 子资源越界的 AFBC 资源按第 2 条 */
   in = dwm_primary_input();
   in.subresource = 1;
   a = run(in);
   CHECK(a.reason == REASON_SUBRESOURCE_OUT_OF_RANGE);

   /* 子资源越界又没分配：第 2 条先命中 */
   in = dwm_primary_input();
   in.subresource = 4;
   in.has_allocation = false;
   a = run(in);
   CHECK(a.reason == REASON_SUBRESOURCE_OUT_OF_RANGE);

   /* 没有分配又不可扫描：第 3 条先命中 */
   in = linear_input();
   in.has_allocation = false;
   in.format = FMT_UNKNOWN;
   a = run(in);
   CHECK(a.reason == REASON_NO_ALLOCATION);

   /* 资源为空时其余条件一律不看 */
   in = linear_input();
   in.resource_handle = false;
   in.subresource = 9;
   in.has_allocation = false;
   in.format = FMT_UNKNOWN;
   a = run(in);
   CHECK(a.reason == REASON_NO_RESOURCE);
}

/* 开发板实测的资源与 SDK 里"未指定"的取值。 */
static void
test_board_inputs(void)
{
   Input in;
   Answer a;

   /* 开发板实测：dwm 对主表面每帧查询，格式 87、AFBC、子资源 0、源 0、平面 0 */
   a = run(dwm_primary_input());
   CHECK(a.flags == 4u);
   CHECK(a.flags == FLAG_UNPREDICTABLE_TIMING);
   CHECK(a.reason == REASON_AFBC_UNPREDICTABLE);

   /* 同一份资源的线性布局：时序可预测 */
   in = dwm_primary_input();
   in.modifier = MODIFIER_LINEAR;
   a = run(in);
   CHECK(a.flags == 0u);
   CHECK(a.reason == REASON_LINEAR_PREDICTABLE);

   /* 应用的可显示缓冲与 dwm 主表面带同一组资源字段（MiscFlags 0x20002 /
    * 0x20000、BindFlags 0xa8、AFBC、1920x1080），判定结果相同 */
   in = dwm_primary_input();
   a = run(in);
   CHECK(a.flags == 4u);

   /* 10 位线性不能扫描；同格式 AFBC 可以 */
   in = linear_input();
   in.format = FMT_R10G10B10A2_UNORM;
   a = run(in);
   CHECK(a.flags == 0u);
   CHECK(a.reason == REASON_NOT_SCANNABLE);

   in.modifier = MODIFIER_AFBC;
   a = run(in);
   CHECK(a.flags == 4u);
   CHECK(a.reason == REASON_AFBC_UNPREDICTABLE);
}

/* AFBC 族的其它修饰符都是 AFBC；非 ARM 厂商号与无效值按线性。 */
static void
test_modifiers(void)
{
   Input in;
   Answer a;

   in = dwm_primary_input();
   in.modifier = MODIFIER_AFBC_SPLIT;
   a = run(in);
   CHECK(a.flags == 4u);
   CHECK(a.reason == REASON_AFBC_UNPREDICTABLE);

   in.modifier = MODIFIER_AFBC_TILED;
   a = run(in);
   CHECK(a.flags == 4u);

   /* 非 ARM 厂商号：按线性。32 位 RGB 线性可扫描 */
   in = dwm_primary_input();
   in.modifier = MODIFIER_OTHER_VENDOR;
   a = run(in);
   CHECK(a.flags == 0u);
   CHECK(a.reason == REASON_LINEAR_PREDICTABLE);

   /* 非 ARM 厂商号加 10 位：按线性，不可扫描 */
   in.format = FMT_R10G10B10A2_UNORM;
   a = run(in);
   CHECK(a.flags == 0u);
   CHECK(a.reason == REASON_NOT_SCANNABLE);

   /* DRM_FORMAT_MOD_INVALID 不是 AFBC 族 */
   in = dwm_primary_input();
   in.modifier = MODIFIER_DRM_INVALID;
   a = run(in);
   CHECK(a.flags == 0u);
   CHECK(a.reason == REASON_LINEAR_PREDICTABLE);
}

/* VidPnSourceId 与 PlaneIdx 只写日志，不参与判定。 */
static void
test_source_and_plane(void)
{
   static const unsigned sources[] = { 0u, 1u, VIDPN_UNINITIALIZED };
   static const unsigned planes[] = { 0u, 1u, 2u, VIDPN_UNINITIALIZED };
   Input in;
   Answer a;

   for (unsigned i = 0; i < sizeof sources / sizeof sources[0]; ++i) {
      for (unsigned j = 0; j < sizeof planes / sizeof planes[0]; ++j) {
         in = dwm_primary_input();
         in.vidpn_source = sources[i];
         in.plane = planes[j];
         a = run(in);
         CHECK(a.flags == 4u);
         CHECK(a.reason == REASON_AFBC_UNPREDICTABLE);

         in = linear_input();
         in.format = FMT_R10G10B10A2_UNORM;
         in.vidpn_source = sources[i];
         in.plane = planes[j];
         a = run(in);
         CHECK(a.flags == 0u);
         CHECK(a.reason == REASON_NOT_SCANNABLE);
      }
   }
}

/* 格式未指定（0）按。 */
static void
test_unknown_format(void)
{
   Input in = dwm_primary_input();
   in.format = FMT_UNKNOWN;
   Answer a = run(in);
   CHECK(a.flags == 0u);
   CHECK(a.reason == REASON_NOT_SCANNABLE);

   in.modifier = MODIFIER_LINEAR;
   a = run(in);
   CHECK(a.flags == 0u);
   CHECK(a.reason == REASON_NOT_SCANNABLE);
}

/* 子资源的范围 = mip 数 × 层数。 */
static void
test_subresource_range(void)
{
   Input in = dwm_primary_input();
   in.mip_levels = 2;
   in.array_size = 3;

   /* 0～5 在范围内 */
   for (unsigned sub = 0; sub < 6; ++sub) {
      in.subresource = sub;
      Answer a = run(in);
      CHECK(a.flags == 4u);
   }

   in.subresource = 6;
   Answer a = run(in);
   CHECK(a.reason == REASON_SUBRESOURCE_OUT_OF_RANGE);

   /* 层数为 0（DDI 的 ArraySize 未指定）按单层算 */
   in = dwm_primary_input();
   in.array_size = 0;
   in.subresource = 0;
   a = run(in);
   CHECK(a.flags == 4u);

   in.subresource = 1;
   a = run(in);
   CHECK(a.reason == REASON_SUBRESOURCE_OUT_OF_RANGE);

   /* mip 数为 0 的资源不存在这样的子资源 */
   in = dwm_primary_input();
   in.mip_levels = 0;
   a = run(in);
   CHECK(a.reason == REASON_SUBRESOURCE_OUT_OF_RANGE);
}

/* 输出标志从不含 1 与 2：DDI 要求两位不得同时置，本驱动一位都不置。 */
static void
test_flags_never_request_transformation(void)
{
   static const uint64_t modifiers[] = {
      MODIFIER_LINEAR, MODIFIER_AFBC, MODIFIER_AFBC_SPLIT, MODIFIER_AFBC_TILED,
      MODIFIER_OTHER_VENDOR, MODIFIER_DRM_INVALID,
   };
   static const unsigned formats[] = {
      FMT_UNKNOWN, FMT_R10G10B10A2_UNORM, 28u, 29u, 88u, 91u, 93u, 103u,
   };
   Input in;
   unsigned afbc_answers = 0;
   unsigned zero_answers = 0;

   for (unsigned m = 0; m < sizeof modifiers / sizeof modifiers[0]; ++m) {
      for (unsigned f = 0; f < sizeof formats / sizeof formats[0]; ++f) {
         in = linear_input();
         in.format = formats[f];
         in.modifier = modifiers[m];
         Answer a = run(in);
         CHECK(FlagsRequestNoTransformation(a.flags));
         CHECK((a.flags & ~FLAG_UNPREDICTABLE_TIMING) == 0u);
         if (a.flags == FLAG_UNPREDICTABLE_TIMING)
            ++afbc_answers;
         else
            ++zero_answers;
      }
   }

   /* 两种回答都出现过：这一轮遍历确实走到了两个分支 */
   CHECK(afbc_answers > 0u);
   CHECK(zero_answers > 0u);
}

/* pFlags 为空：不写任何标志，只回原因。 */
static void
test_null_flags(void)
{
   const Input in = dwm_primary_input();
   const Answer a = ScanoutCapsFor(in, NULL);

   CHECK(a.flags == FLAG_NONE);
   CHECK(a.reason == REASON_NO_FLAGS);
   CHECK(a.reason != REASON_AFBC_UNPREDICTABLE);
}

int
main(void)
{
   test_order();
   test_board_inputs();
   test_modifiers();
   test_source_and_plane();
   test_unknown_format();
   test_subresource_range();
   test_flags_never_request_transformation();
   test_null_flags();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_scanout_caps: %d failure(s) in %u checks\n",
              g_failures, g_checks);
      return 1;
   }
   printf("d3d10umd_scanout_caps: all passed (%u checks)\n", g_checks);
   return 0;
}
