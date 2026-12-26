/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * AfbcPrimary_test.cpp --
 *    AfbcPrimary.h 纯逻辑的 PC 单测：修饰符常量、七种可 AFBC 的格式、资格判定
 *    （格式 × 绑定 × CPU 访问 × mip、层、采样）与每条拒绝原因；UmdPolicy.h
 *    的开关判定（缺省开，环境变量六种取值，只有恰好 "0" 关闭）、
 *    总答案的合判 AfbcPrimaryWanted（环境变量一半 × 内核报告一半，旧内核
 *    flags=0x00000003 是开发板实测的取值）、应用可显示缓冲一侧的
 *    AfbcDisplayableWanted 与按资源种类挑判定的 AfbcWantedFor（叠加窗口一件）、
 *    资源种类 AfbcResourceKindFor（翻页模型交换链缓冲带主表面描述而共享，归可显示资源）、
 *    SampleCount 的 0 归一、可扫描格式（10 位只在 AFBC 时）、打开
 *    核对（七组算例的行距与总长、长度正好 / 少 1 / 4 KiB 取整、五种坏修饰符）。
 *
 *    "单测要使用真实输入"：AFBC 主表面还没有在开发板上出现过，按 SDK 把四个
 *    DDI 枚举与 DXGI 格式枚举里"未定/未指定"的取值（都是 0）各输入一遍，另外
 *    把每个枚举的全部取值逐个传入；再按开发板实测原样输入 dwm 与应用的可显示
 *    缓冲（MiscFlags 0x20000 / 0x20002 / 0x2 / 0x8，BindFlags 0xa8 / 0xa0，
 *    1920x1080）。这些取值与 UmdPolicy.h 的开发板记录同源。窗口 BitBlt 后备缓冲
 *    一项按开发板实测的建资源标志原样输入：应用窗口 0x8 / 0xa0（有、无主表面
 *    描述）、flip 模型 0x20002 / 0xa8、共享面 0x2 / 0xa8、dwm 的主表面
 *    0x20000 / 0xa8 与交换链缓冲 0x0 / 0xa8、ANGLE 的 R10G10B10A2_UNORM
 *    1152x648。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 FlLimitCheck_test.cpp
 *    与 RotateIdentity_test.cpp，原因见那里的注释）。
 * 文档：D3D-PRES-AFBC
 */

#include "AfbcPrimary.h"
#include "UmdPolicy.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_afbc_primary;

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

/* 开发板实测：应用的可显示缓冲 MiscFlags=0x20002、BindFlags=0xa8、1920x1080；
 * dwm 的主表面 MiscFlags=0x20000、共享面 0x2、BitBlt 模型 0x8 / 0xa0。
 * 这些是运行时原样传给建资源入口的值，资格判定只看其中九个字段。 */
static Desc
base_desc(void)
{
   Desc d = {};
   d.format = FMT_B8G8R8A8_UNORM;
   d.width = 1920;
   d.height = 1080;
   d.mip_levels = 1;
   d.array_size = 1;
   d.samples = 1;
   d.usage = USAGE_DEFAULT;
   d.bind_flags = 0xa8u;      /* PRESENT | RENDER_TARGET | SHADER_RESOURCE */
   d.cpu_access = 0u;
   d.misc_flags = 0x20002u;   /* SHARED | DISPLAYABLE_SURFACE */
   return d;
}

static void
test_modifiers(void)
{
   /* 内核与前端只认 16x16 | YTR | SPARSE 这一种；线性、带 SPLIT、带 TILED、
    * 32x8 与"无效"修饰符都不是它。 */
   CHECK(MODIFIER_LINEAR == 0ull);
   CHECK(MODIFIER_AFBC == 0x0800000000000051ull);
   CHECK(MODIFIER_AFBC != 0x0800000000000071ull); /* SPLIT */
   CHECK(MODIFIER_AFBC != 0x0800000000000151ull); /* TILED */
   CHECK(MODIFIER_AFBC != 0x0800000000000052ull); /* 32x8 */
   CHECK(MODIFIER_AFBC != 0x00FFFFFFFFFFFFFFull); /* DRM_FORMAT_MOD_INVALID */

   /* AFBC 族：本驱动主表面用的值与 panfrost 自选时可能带的 SPLIT、TILED、32x8
    * 都算 AFBC；线性、DRM_FORMAT_MOD_INVALID、ARM 的 16x16 平铺（MISC 类别 1）与
    * AFRC（类别 2）、别的厂商都不算 */
   CHECK(ModifierIsAfbcFamily(MODIFIER_AFBC));
   CHECK(ModifierIsAfbcFamily(0x0800000000000071ull));   /* SPLIT */
   CHECK(ModifierIsAfbcFamily(0x0800000000000151ull));   /* TILED */
   CHECK(ModifierIsAfbcFamily(0x0800000000000052ull));   /* 32x8 */
   CHECK(ModifierIsAfbcFamily(0x0800000000000000ull));   /* 只有族号，块大小未指定 */
   CHECK(!ModifierIsAfbcFamily(MODIFIER_LINEAR));
   CHECK(!ModifierIsAfbcFamily(0x00FFFFFFFFFFFFFFull));  /* DRM_FORMAT_MOD_INVALID */
   CHECK(!ModifierIsAfbcFamily(0x0810000000000001ull));  /* ARM 16x16 平铺（MISC） */
   CHECK(!ModifierIsAfbcFamily(0x0820000000000000ull));  /* AFRC */
   CHECK(!ModifierIsAfbcFamily(0x0100000000000001ull));  /* Intel X 平铺 */
   CHECK(!ModifierIsAfbcFamily(0xFFFFFFFFFFFFFFFFull));
}

static void
test_formats(void)
{
   /* DXGI_FORMAT_UNKNOWN(0) 是格式枚举里"未指定"的取值，按 SDK 输入一遍；
    * 再把 0～130 逐个传入，只有七种格式能按 AFBC 建。 */
   CHECK(FormatOk(FMT_UNKNOWN) == false);
   CHECK(FormatOk(FMT_R10G10B10A2_UNORM));
   CHECK(FormatOk(FMT_R8G8B8A8_UNORM));
   CHECK(FormatOk(FMT_R8G8B8A8_UNORM_SRGB));
   CHECK(FormatOk(FMT_B8G8R8A8_UNORM));
   CHECK(FormatOk(FMT_B8G8R8X8_UNORM));
   CHECK(FormatOk(FMT_B8G8R8A8_UNORM_SRGB));
   CHECK(FormatOk(FMT_B8G8R8X8_UNORM_SRGB));

   static const unsigned good[] = { 24u, 28u, 29u, 87u, 88u, 91u, 93u };
   for (unsigned f = 0; f <= 130u; ++f) {
      bool want = false;
      for (unsigned i = 0; i < sizeof good / sizeof good[0]; ++i)
         want = want || f == good[i];
      CHECK(FormatOk(f) == want);
   }
   /* 开发板常见但不按 AFBC 建的三种：UNKNOWN、R16G16B16A16_FLOAT(10)、NV12(103)。 */
   CHECK(FormatOk(10u) == false);
   CHECK(FormatOk(103u) == false);
   CHECK(FormatOk(0xFFFFFFFFu) == false);
}

static void
test_board_inputs(void)
{
   /* 开发板实测的四组可显示缓冲，逐组原样传入，缺省都合格。 */
   static const unsigned misc[] = { 0x20002u, 0x20000u, 0x2u, 0x8u };
   static const unsigned bind[] = { 0xa8u, 0xa8u, 0xa8u, 0xa0u };
   for (unsigned i = 0; i < sizeof misc / sizeof misc[0]; ++i) {
      Desc d = base_desc();
      d.misc_flags = misc[i];
      d.bind_flags = bind[i];
      CHECK(Eligible(&d));
      CHECK(EligibilityFor(&d) == ELIGIBLE_OK);
   }

   /* 开发板实测的 3840x2160 与 1366x768 同样合格。 */
   Desc d = base_desc();
   d.width = 3840; d.height = 2160;
   CHECK(Eligible(&d));
   d.width = 1366; d.height = 768;
   CHECK(Eligible(&d));

   /* 10 位格式与六个 8 位格式都合格。 */
   static const unsigned formats[] = {
      FMT_R10G10B10A2_UNORM, FMT_R8G8B8A8_UNORM,
      FMT_R8G8B8A8_UNORM_SRGB, FMT_B8G8R8A8_UNORM,
      FMT_B8G8R8X8_UNORM, FMT_B8G8R8A8_UNORM_SRGB,
      FMT_B8G8R8X8_UNORM_SRGB,
   };
   for (unsigned i = 0; i < sizeof formats / sizeof formats[0]; ++i) {
      d = base_desc();
      d.format = formats[i];
      CHECK(Eligible(&d));
   }
}

static void
test_shape(void)
{
   /* mip、层、采样与宽高：0 是"未指定"取值，逐值传入。 */
   static const unsigned mips[] = { 0u, 1u, 2u, 4u, 15u, 0xFFFFFFFFu };
   static const unsigned arrays[] = { 0u, 1u, 2u, 2048u, 0xFFFFFFFFu };
   static const unsigned samples[] = { 0u, 1u, 2u, 4u, 8u, 0xFFFFFFFFu };
   for (unsigned i = 0; i < sizeof mips / sizeof mips[0]; ++i) {
      Desc d = base_desc();
      d.mip_levels = mips[i];
      CHECK(Eligible(&d) == (mips[i] == 1u));
      if (mips[i] != 1u)
         CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_MIP);
   }
   for (unsigned i = 0; i < sizeof arrays / sizeof arrays[0]; ++i) {
      Desc d = base_desc();
      d.array_size = arrays[i];
      CHECK(Eligible(&d) == (arrays[i] == 1u));
      if (arrays[i] != 1u)
         CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_ARRAY);
   }
   for (unsigned i = 0; i < sizeof samples / sizeof samples[0]; ++i) {
      Desc d = base_desc();
      d.samples = samples[i];
      CHECK(Eligible(&d) == (samples[i] <= 1u));
      if (samples[i] > 1u)
         CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_SAMPLES);
   }

   Desc d = base_desc();
   d.width = 0;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_SIZE);
   d = base_desc();
   d.height = 0;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_SIZE);
   d = base_desc();
   d.width = 1; d.height = 1;
   CHECK(Eligible(&d));
}

static void
test_usage_and_cpu_access(void)
{
   /* D3D10_DDI_USAGE 的全部取值与表外取值：0 是枚举起点，也按"未指定"传入一遍。 */
   static const unsigned usages[] = {
      USAGE_DEFAULT, USAGE_IMMUTABLE, USAGE_DYNAMIC, USAGE_STAGING,
      4u, 0xFFFFFFFFu,
   };
   for (unsigned i = 0; i < sizeof usages / sizeof usages[0]; ++i) {
      Desc d = base_desc();
      d.usage = usages[i];
      bool want = usages[i] == USAGE_DEFAULT || usages[i] == USAGE_IMMUTABLE;
      CHECK(Eligible(&d) == want);
      if (!want)
         CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_USAGE);
   }

   /* D3D10_DDI_CPU_ACCESS 的全部取值（0 未指定、1 写、2 读、3 读写）与表外位。 */
   static const unsigned cpu[] = {
      0u, CPU_ACCESS_WRITE, CPU_ACCESS_READ,
      CPU_ACCESS_WRITE | CPU_ACCESS_READ, 0x4u, 0xFFFFFFFFu,
   };
   for (unsigned i = 0; i < sizeof cpu / sizeof cpu[0]; ++i) {
      Desc d = base_desc();
      d.cpu_access = cpu[i];
      CHECK(Eligible(&d) == ((cpu[i] & CPU_ACCESS_MASK) == 0u));
      if ((cpu[i] & CPU_ACCESS_MASK) != 0u)
         CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_CPU_ACCESS);
   }
}

static void
test_bind(void)
{
   /* BIND 枚举的 0（未指定）与九个单独位逐个传入；只有带 PRESENT 且不带缓冲、
    * 深度模板与 UAV 位时才合格。 */
   static const unsigned bits[] = {
      0u,
      BIND_VERTEX_BUFFER, BIND_INDEX_BUFFER, BIND_CONSTANT_BUFFER,
      BIND_SHADER_RESOURCE, BIND_STREAM_OUTPUT, BIND_RENDER_TARGET,
      BIND_DEPTH_STENCIL, BIND_PRESENT, BIND_UNORDERED_ACCESS,
   };
   for (unsigned i = 0; i < sizeof bits / sizeof bits[0]; ++i) {
      Desc d = base_desc();
      d.bind_flags = bits[i];
      bool want = bits[i] == BIND_PRESENT;
      CHECK(Eligible(&d) == want);
      if (!want)
         CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_BIND);
   }

   /* 组合：开发板实测 0xa8、0xa0 合格；带 DEPTH_STENCIL、缓冲位不合格；带 UAV
    * 位的可显示资源（带 DXGI_USAGE_UNORDERED_ACCESS 的交换链后备缓冲，0x1a8）
    * 不合格，按线性建——与 panfrost 自选 AFBC 的 valid_binding 一致。 */
   static const struct { unsigned bind; bool want; } combos[] = {
      { 0xa8u, true }, { 0xa0u, true },
      { BIND_PRESENT | BIND_UNORDERED_ACCESS, false },
      { 0xa8u | BIND_UNORDERED_ACCESS, false },
      { BIND_PRESENT | BIND_DEPTH_STENCIL, false },
      { BIND_PRESENT | BIND_VERTEX_BUFFER, false },
      { BIND_PRESENT | BIND_INDEX_BUFFER, false },
      { BIND_PRESENT | BIND_CONSTANT_BUFFER, false },
      { BIND_PRESENT | BIND_STREAM_OUTPUT, false },
      { 0u, false }, { 0xFFFFFFFFu, false },
   };
   for (unsigned i = 0; i < sizeof combos / sizeof combos[0]; ++i) {
      Desc d = base_desc();
      d.bind_flags = combos[i].bind;
      CHECK(Eligible(&d) == combos[i].want);
   }
}

static void
test_misc(void)
{
   /* MISC 枚举的 0（未指定）与开发板见过的位；只有 GDI 兼容位拦。 */
   static const struct { unsigned misc; bool want; } cases[] = {
      { 0u, true }, { 0x2u, true }, { 0x8u, true }, { 0x20000u, true },
      { 0x20002u, true }, { MISC_GDI_COMPATIBLE, false },
      { 0x2u | MISC_GDI_COMPATIBLE, false },
      { 0x20002u | MISC_GDI_COMPATIBLE, false },
      { 0xFFFFFFFFu, false },
   };
   for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      Desc d = base_desc();
      d.misc_flags = cases[i].misc;
      CHECK(Eligible(&d) == cases[i].want);
      if (!cases[i].want)
         CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_GDI_COMPATIBLE);
   }
}

static void
test_matrix(void)
{
   /* 格式 × 绑定 × CPU 访问 × mip、层、采样：只有当四个维度都满足时才合格。 */
   static const unsigned formats[] = { FMT_B8G8R8A8_UNORM, FMT_UNKNOWN, 103u };
   static const unsigned binds[] = { 0xa8u, 0u, BIND_PRESENT | BIND_DEPTH_STENCIL };
   static const unsigned cpu[] = { 0u, CPU_ACCESS_WRITE, CPU_ACCESS_READ };
   static const unsigned shapes[] = { 0u, 1u, 2u }; /* 0: 单 mip/层/采样，1: 多 mip，2: 多层/采样 */
   for (unsigned f = 0; f < sizeof formats / sizeof formats[0]; ++f) {
      for (unsigned b = 0; b < sizeof binds / sizeof binds[0]; ++b) {
         for (unsigned c = 0; c < sizeof cpu / sizeof cpu[0]; ++c) {
            for (unsigned s = 0; s < sizeof shapes / sizeof shapes[0]; ++s) {
               Desc d = base_desc();
               d.format = formats[f];
               d.bind_flags = binds[b];
               d.cpu_access = cpu[c];
               if (s == 1u) d.mip_levels = 2u;
               if (s == 2u) { d.array_size = 2u; d.samples = 4u; }
               bool want = FormatOk(formats[f]) && binds[b] == 0xa8u &&
                           cpu[c] == 0u && s == 0u;
               CHECK(Eligible(&d) == want);
            }
         }
      }
   }
}

static void
test_switch(void)
{
   using namespace d3d10umd_policy;

   /* 只有环境变量一种关闭写法：恰好 "0" 关，其余（没设、空串、"1"、"00"、
    * " 0"、"0 "）都按缺省开。 */
   CHECK(strcmp(D3D10UMD_AFBC_PRIMARY_SWITCH_ENV, "RK_UMD_AFBC_PRIMARY") == 0);
   CHECK(AfbcPrimarySwitchOn(NULL));
   CHECK(!AfbcPrimarySwitchOn("0"));
   static const char *const on_values[] = { "", "1", "00", " 0", "0 ", "off" };
   for (unsigned e = 0; e < sizeof on_values / sizeof on_values[0]; ++e)
      CHECK(AfbcPrimarySwitchOn(on_values[e]));
}

static void
test_wanted(void)
{
   using namespace d3d10umd_policy;
   const char *why = (const char *)0x1;

   /* 两位常量的取值（与内核契约头的对齐由 Adapter.cpp 的 static_assert 核）。 */
   CHECK(PV_QAI_HW_F_AFBC_KNOWN == 0x4u);
   CHECK(PV_QAI_HW_F_AFBC_SCANOUT == 0x8u);

   /* 环境变量关：假，原因写环境变量。 */
   why = NULL;
   CHECK(AfbcPrimaryWanted(false, true, 176u, 0xFu, &why) == false);
   CHECK(why != NULL && strcmp(why, "env RK_UMD_AFBC_PRIMARY=0") == 0);

   /* 旧内核（开发板实测 OpenAdapter: adapter LUID … flags=0x00000003，只有
    * VALID 与 LUID 两位）：内核没有报告时，按缺省开。 */
   why = (const char *)0x1;
   CHECK(AfbcPrimaryWanted(true, true, 176u, 0x3u, &why) == true);
   CHECK(why == NULL);

   /* 有 KNOWN 没有 SCANOUT：假，原因写内核。 */
   why = NULL;
   CHECK(AfbcPrimaryWanted(true, true, 176u, 0x7u, &why) == false);
   CHECK(why != NULL &&
         strcmp(why, "kernel: a port's desktop window is not a cluster window") == 0);

   /* KNOWN 与 SCANOUT 都在：真。 */
   why = (const char *)0x1;
   CHECK(AfbcPrimaryWanted(true, true, 176u, 0xFu, &why) == true);
   CHECK(why == NULL);

   /* 查询失败与载荷不含 hw（152 只到 rkgpu_version 为止）：按内核没有报告处理。 */
   CHECK(AfbcPrimaryWanted(true, false, 0u, 0u, &why) == true);
   CHECK(why == NULL);
   CHECK(AfbcPrimaryWanted(true, true, 152u, 0xFu, &why) == true);
   CHECK(why == NULL);
   CHECK(AfbcPrimaryWanted(true, true, 167u, 0xFu, &why) == true);

   /* flags 的其余组合逐个传入：没有 KNOWN 时 SCANOUT 位不看；高位位不影响判定。 */
   CHECK(AfbcPrimaryWanted(true, true, 176u, 0x0u, &why) == true);
   CHECK(AfbcPrimaryWanted(true, true, 176u, 0x8u, &why) == true);
   CHECK(AfbcPrimaryWanted(true, true, 176u, 0xCu, &why) == true);
   CHECK(AfbcPrimaryWanted(true, true, 176u, 0x80000004u, &why) == false);
   CHECK(why != NULL);

   /* 不要原因串时 why 给 NULL。 */
   CHECK(AfbcPrimaryWanted(true, true, 176u, 0x7u, NULL) == false);
   CHECK(AfbcPrimaryWanted(false, true, 176u, 0xFu, NULL) == false);
}

/* 应用可显示缓冲一侧（AfbcDisplayableWanted）与按资源种类挑判定（AfbcWantedFor）。
 * hw flags 0xF 是开发板实测（DeskCluster 缺省 3，两个口的桌面 CLUSTER2、CLUSTER1，
 * 旧内核没有 OVL 两位）；0x25F 是新内核在同一块开发板的回答：两个口的池按开发板实测
 * （第一个口第一层叠加 CLUSTER3，第二个口 ESMART0），第一个不满足的口 1 进 bit 7..6、
 * 窗口 ESMART0（编号 2）进 bit 11..8，即 0xF | 0x10 | (1 << 6) | (2 << 8)。 */
static void
test_displayable_wanted(void)
{
   using namespace d3d10umd_policy;
   const AfbcResourceKind PRIMARY = AfbcResourceKind::SCANOUT_PRIMARY;
   const AfbcResourceKind DISPLAY = AfbcResourceKind::DISPLAYABLE;
   const char *why = (const char *)0x1;

   CHECK(PV_QAI_HW_F_AFBC_OVL_KNOWN == 0x10u);
   CHECK(PV_QAI_HW_F_AFBC_OVL_SCANOUT == 0x20u);

   /* 旧内核 0xF（开发板实测）：两种资源都按现行一位许可，与改前相同。 */
   CHECK(AfbcWantedFor(PRIMARY, true, true, 176u, 0xFu, &why) == true && why == NULL);
   why = (const char *)0x1;
   CHECK(AfbcWantedFor(DISPLAY, true, true, 176u, 0xFu, &why) == true && why == NULL);
   /* 旧内核桌面不满足（0x7）：应用缓冲与改前一样不许可，原因同 dwm 主表面。 */
   CHECK(AfbcDisplayableWanted(true, true, 176u, 0x7u, &why) == false);
   CHECK(why != NULL &&
         strcmp(why, "kernel: a port's desktop window is not a cluster window") == 0);

   /* 新内核、第二个口的第一层叠加是 ESMART0：应用缓冲不许可，原因写口与窗口；
    * dwm 主表面仍许可。 */
   why = NULL;
   CHECK(AfbcWantedFor(DISPLAY, true, true, 176u, 0x25Fu, &why) == false);
   CHECK(why != NULL &&
         strcmp(why, "kernel: port 1 overlay window ESMART0 is not a cluster window") == 0);
   why = (const char *)0x1;
   CHECK(AfbcWantedFor(PRIMARY, true, true, 176u, 0x25Fu, &why) == true && why == NULL);

   /* dwm 自己的交换链缓冲（开发板实测 MiscFlags 0x0、BindFlags 0xa8、没有主表面
    * 描述，种类 DISPLAYABLE）随新位：与应用缓冲同一答案，直接翻转询问比修饰符时两边才相同。 */
   why = NULL;
   CHECK(AfbcWantedFor(DISPLAY, true, true, 176u, 0x25Fu, &why) ==
         AfbcDisplayableWanted(true, true, 176u, 0x25Fu, NULL));
   CHECK(AfbcWantedFor(DISPLAY, true, true, 176u, 0x3Fu, NULL) == true);

   /* 新"已知"位与新许可位都置：两种都许可。 */
   CHECK(AfbcWantedFor(PRIMARY, true, true, 176u, 0x3Fu, &why) == true);
   CHECK(AfbcWantedFor(DISPLAY, true, true, 176u, 0x3Fu, &why) == true && why == NULL);

   /* 桌面一件不满足时应用缓冲先按它拒绝（这类缓冲也可能在层 0 由桌面窗口扫描）。 */
   why = NULL;
   CHECK(AfbcDisplayableWanted(true, true, 176u, 0x37u, &why) == false);
   CHECK(why != NULL &&
         strcmp(why, "kernel: a port's desktop window is not a cluster window") == 0);

   /* 第一个口、ESMART3（编号 9）：0xF | 0x10 | (0 << 6) | (9 << 8)。 */
   why = NULL;
   CHECK(AfbcDisplayableWanted(true, true, 176u, 0x91Fu, &why) == false);
   CHECK(why != NULL &&
         strcmp(why, "kernel: port 0 overlay window ESMART3 is not a cluster window") == 0);
   /* 表外的窗口编号写 unknown。 */
   CHECK(AfbcDisplayableWanted(true, true, 176u, 0xF5Fu, &why) == false);
   CHECK(why != NULL &&
         strcmp(why, "kernel: port 1 overlay window unknown is not a cluster window") == 0);

   /* 环境变量关、查询失败与载荷不含 hw：与 AfbcPrimaryWanted 相同。 */
   CHECK(AfbcDisplayableWanted(false, true, 176u, 0x3Fu, &why) == false);
   CHECK(why != NULL && strcmp(why, "env RK_UMD_AFBC_PRIMARY=0") == 0);
   CHECK(AfbcDisplayableWanted(true, false, 0u, 0u, &why) == true && why == NULL);
   CHECK(AfbcDisplayableWanted(true, true, 167u, 0x25Fu, &why) == true && why == NULL);
   CHECK(AfbcDisplayableWanted(true, true, 176u, 0x25Fu, NULL) == false);

   /* 日志格：旧内核（开发板实测 0x7、0xF）两种资源共用第 0 格，同一原因只写一行；
    * 新内核（0x25F）按种类分 0、1 两格；应答不可用或载荷不含 hw 时也共用。 */
   CHECK(AfbcLogSlotFor(PRIMARY, true, 176u, 0x7u) == 0u);
   CHECK(AfbcLogSlotFor(DISPLAY, true, 176u, 0x7u) == 0u);
   CHECK(AfbcLogSlotFor(DISPLAY, true, 176u, 0xFu) == 0u);
   CHECK(AfbcLogSlotFor(PRIMARY, true, 176u, 0x25Fu) == 0u);
   CHECK(AfbcLogSlotFor(DISPLAY, true, 176u, 0x25Fu) == 1u);
   CHECK(AfbcLogSlotFor(DISPLAY, false, 0u, 0x25Fu) == 0u);
   CHECK(AfbcLogSlotFor(DISPLAY, true, 167u, 0x25Fu) == 0u);
}

static void
test_sample_count(void)
{
   /* 内核要求 SampleCount == 1；DDI 的 0（未指定）按单采样写。 */
   CHECK(SampleCountFor(0u) == 1u);
   CHECK(SampleCountFor(1u) == 1u);
   CHECK(SampleCountFor(2u) == 2u);
   CHECK(SampleCountFor(4u) == 4u);
   CHECK(SampleCountFor(8u) == 8u);
   CHECK(SampleCountFor(0xFFFFFFFFu) == 0xFFFFFFFFu);
}

static void
test_scannable(void)
{
   /* 六个 32 位 RGB 线性即可扫描，R10G10B10A2_UNORM 只在 AFBC 时可扫描；
    * 其余格式（含 UNKNOWN）都不算。 */
   static const unsigned linear[] = {
      FMT_R8G8B8A8_UNORM, FMT_R8G8B8A8_UNORM_SRGB,
      FMT_B8G8R8A8_UNORM, FMT_B8G8R8X8_UNORM,
      FMT_B8G8R8A8_UNORM_SRGB, FMT_B8G8R8X8_UNORM_SRGB,
   };
   for (unsigned i = 0; i < sizeof linear / sizeof linear[0]; ++i) {
      CHECK(ScannableLinearFormat(linear[i]));
      CHECK(ScannableWithAfbcFormat(linear[i], false));
      CHECK(ScannableWithAfbcFormat(linear[i], true));
   }
   CHECK(ScannableLinearFormat(FMT_R10G10B10A2_UNORM) == false);
   CHECK(ScannableWithAfbcFormat(FMT_R10G10B10A2_UNORM, false) == false);
   CHECK(ScannableWithAfbcFormat(FMT_R10G10B10A2_UNORM, true));

   /* 0～130 逐个传入：afbc 为真时只有七种格式可扫描，为假时只有六个。 */
   for (unsigned f = 0; f <= 130u; ++f) {
      bool want_linear = false;
      for (unsigned i = 0; i < sizeof linear / sizeof linear[0]; ++i)
         want_linear = want_linear || f == linear[i];
      CHECK(ScannableWithAfbcFormat(f, false) == want_linear);
      CHECK(ScannableWithAfbcFormat(f, true) ==
            (want_linear || f == FMT_R10G10B10A2_UNORM));
   }
   CHECK(ScannableWithAfbcFormat(0xFFFFFFFFu, true) == false);
}

static void
test_open_check(void)
{
   /* "AFBC 布局"一节的七组算例：行距与总长按原样写内核单测同一组数。长度正好
    * 通过，少 1 拒绝，按 4 KiB 取整后仍通过。 */
   static const struct {
      unsigned width, height;
      uint32_t pitch;
      uint64_t total;
   } cases[] = {
      { 1920, 1080, 7680u, 8486400ull },
      { 3840, 2160, 15360u, 33696000ull },
      { 2560, 1440, 10240u, 14976000ull },
      { 1280, 720, 5120u, 3744000ull },
      { 1366, 768, 5504u, 4293120ull },
      { 17, 17, 128u, 4224ull },
      { 16, 16, 64u, 1152ull },
   };
   for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      const uint32_t pitch = cases[i].pitch;
      const uint64_t total = cases[i].total;
      CHECK(OpenCheckFor(MODIFIER_AFBC, pitch, pitch, total, total) == OPEN_OK);
      CHECK(OpenCheckFor(MODIFIER_AFBC, pitch, pitch, total - 1u, total) ==
            OPEN_REJECT_SIZE);
      /* 分配按 4 KiB 取整：总长不是 4 KiB 的倍数时分配更大 */
      CHECK(OpenCheckFor(MODIFIER_AFBC, pitch, pitch,
                         (total + 4095ull) & ~4095ull, total) == OPEN_OK);
      /* 行距少 64、多 64 都不认 */
      CHECK(OpenCheckFor(MODIFIER_AFBC, pitch - 64u, pitch, total, total) ==
            OPEN_REJECT_PITCH);
      CHECK(OpenCheckFor(MODIFIER_AFBC, pitch + 64u, pitch, total, total) ==
            OPEN_REJECT_PITCH);
   }

   /* 修饰符：线性、带 SPLIT、带 TILED、32x8、无效值都不认。 */
   static const uint64_t bad_mods[] = {
      MODIFIER_LINEAR, 0x0800000000000071ull, 0x0800000000000151ull,
      0x0800000000000052ull, 0x00FFFFFFFFFFFFFFull,
   };
   for (unsigned i = 0; i < sizeof bad_mods / sizeof bad_mods[0]; ++i)
      CHECK(OpenCheckFor(bad_mods[i], 7680u, 7680u, 8486400ull, 8486400ull) ==
            OPEN_REJECT_MODIFIER);

   /* 原因串非空、两两不同。 */
   static const OpenCheck all[] = {
      OPEN_OK, OPEN_REJECT_MODIFIER, OPEN_REJECT_PITCH, OPEN_REJECT_SIZE,
   };
   for (unsigned i = 0; i < sizeof all / sizeof all[0]; ++i) {
      const char *name = OpenCheckName(all[i]);
      CHECK(name != NULL && name[0] != '\0');
      for (unsigned j = 0; j < i; ++j)
         CHECK(strcmp(name, OpenCheckName(all[j])) != 0);
   }
   CHECK(strcmp(OpenCheckName((OpenCheck)99u), "unknown open check") == 0);
}

static void
test_copy_and_flip_rules(void)
{
   /* GPU 交帧的拷贝程序只接线性源。 */
   CHECK(d3d10umd_policy::PresentBltGpuSourceOk(false));
   CHECK(!d3d10umd_policy::PresentBltGpuSourceOk(true));

   /* 直接翻转的规则在 UmdPolicy_test.cpp 第 24 节；这里只核 AFBC 主表面的一对：
    * 开发板实测的 dwm 交换链缓冲与应用可显示缓冲（1920×1080、B8G8R8A8），两份
    * 都按 AFBC 建时 WSI 行距 7680。 */
   d3d10umd_policy::DirectFlipResource app;
   memset(&app, 0, sizeof app);
   app.present = true;
   app.has_allocation = true;
   app.format = 87u;
   app.width = 1920u;
   app.height = 1080u;
   app.pitch = 7680u;
   app.mip_levels = 1u;
   app.array_size = 1u;
   app.samples = 1u;
   app.target = 2u;
   app.modifier = MODIFIER_AFBC;
   d3d10umd_policy::DirectFlipResource dwm = app;
   CHECK(d3d10umd_policy::CheckDirectFlipSupportFor(app, dwm, 0).supported);
   /* 修饰符不同：只比行距分不开 */
   dwm.modifier = MODIFIER_LINEAR;
   CHECK(d3d10umd_policy::CheckDirectFlipSupportFor(app, dwm, 0).reason ==
         d3d10umd_policy::DFLIP_MODIFIER);
   /* 10 位：两份都按 AFBC 建才能扫描 */
   app.format = dwm.format = 24u;
   dwm.modifier = MODIFIER_AFBC;
   CHECK(d3d10umd_policy::CheckDirectFlipSupportFor(app, dwm, 0).supported);
   app.modifier = dwm.modifier = MODIFIER_LINEAR;
   CHECK(d3d10umd_policy::CheckDirectFlipSupportFor(app, dwm, 0).reason ==
         d3d10umd_policy::DFLIP_NOT_SCANNABLE);
}

/* 按建资源入口同一套算法填"窗口 BitBlt 后备缓冲"一项：走到资格判定的资源
 * 一定在共享路径上，dwm 的交换链缓冲是其中 MiscFlags 为 0 的那一类。 */
static Desc
create_desc(unsigned format, unsigned width, unsigned height,
            unsigned misc, unsigned bind, bool has_primary_desc)
{
   Desc d = base_desc();
   d.format = format;
   d.width = width;
   d.height = height;
   d.misc_flags = misc;
   d.bind_flags = bind;
   d.windowed_blt_back_buffer = WindowedBltBackBufferFor(
      d3d10umd_policy::IsBltModelBuffer(misc, bind), has_primary_desc, misc == 0);
   return d;
}

static void
test_windowed_blt(void)
{
   /* 开发板实测的建资源标志按原样输入（MiscFlags / BindFlags / 有无主表面
    * 描述）。只有窗口 BitBlt 交换链的后备缓冲改为线性，其余判定不变。 */
   static const struct {
      unsigned format, width, height, misc, bind;
      bool has_primary_desc;
      bool windowed_blt;
   } cases[] = {
      /* 应用的窗口 BitBlt 后备缓冲：B8G8R8A8_UNORM 1920x1080，没有主表面描述 */
      { FMT_B8G8R8A8_UNORM, 1920u, 1080u, 0x8u, 0xa0u, false, true },
      /* 同一组标志带主表面描述：由系统扫描，不算 */
      { FMT_B8G8R8A8_UNORM, 1920u, 1080u, 0x8u, 0xa0u, true, false },
      /* flip 模型与合成交换链 */
      { FMT_B8G8R8A8_UNORM, 1920u, 1080u, 0x20002u, 0xa8u, false, false },
      { FMT_B8G8R8A8_UNORM, 1920u, 1080u, 0x20002u, 0xa8u, true, false },
      /* dwm 与开始菜单的共享面 */
      { FMT_B8G8R8A8_UNORM, 1920u, 1080u, 0x2u, 0xa8u, false, false },
      /* dwm 的主表面：不共享，带主表面描述 */
      { FMT_B8G8R8A8_UNORM, 1920u, 1080u, 0x20000u, 0xa8u, true, false },
      /* dwm 的交换链缓冲：标志满足 BitBlt 模型、没有主表面描述，但被记成
       * 主表面（直接翻转询问里的主表面一方），不算 */
      { FMT_B8G8R8A8_UNORM, 1920u, 1080u, 0x0u, 0xa8u, false, false },
      /* ANGLE 的窗口交换链：R10G10B10A2_UNORM 1152x648 */
      { FMT_R10G10B10A2_UNORM, 1152u, 648u, 0x8u, 0xa0u, false, true },
   };
   for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      const Desc d = create_desc(cases[i].format, cases[i].width, cases[i].height,
                                 cases[i].misc, cases[i].bind,
                                 cases[i].has_primary_desc);
      CHECK(d.windowed_blt_back_buffer == cases[i].windowed_blt);
      CHECK(Eligible(&d) == !cases[i].windowed_blt);
      CHECK(EligibilityFor(&d) == (cases[i].windowed_blt
                                      ? ELIGIBLE_REJECT_WINDOWED_BLT
                                      : ELIGIBLE_OK));
   }

   /* 三个输入的八种组合：只有"BitBlt 模型、没有主表面描述、没有记成主表面"
    * 为真。 */
   for (unsigned m = 0; m < 8u; ++m) {
      const bool blt = (m & 1u) != 0, primary_desc = (m & 2u) != 0;
      const bool recorded = (m & 4u) != 0;
      CHECK(WindowedBltBackBufferFor(blt, primary_desc, recorded) ==
            (blt && !primary_desc && !recorded));
   }

   /* 新原因排在最后：别的条件也不满足时先报别的条件。 */
   Desc d = create_desc(FMT_B8G8R8A8_UNORM, 1920u, 1080u, 0x8u, 0xa0u, false);
   d.misc_flags |= MISC_GDI_COMPATIBLE;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_GDI_COMPATIBLE);
   d = create_desc(FMT_UNKNOWN, 1920u, 1080u, 0x8u, 0xa0u, false);
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_FORMAT);
   CHECK(strcmp(EligibilityName(ELIGIBLE_REJECT_WINDOWED_BLT),
                "windowed bitblt back buffer: the gpu copy route and gdi "
                "readback read linear memory") == 0);
}

/* 资源种类（AfbcResourceKindFor）与建资源入口的整条判定：种类 → 总答案（AfbcWantedFor）→ 资格（EligibilityFor），
 * 输入是开发板实测的建资源请求与内核回答，期望应用的可显示缓冲与 dwm 的交换链缓冲为线性、dwm 主表面为 AFBC。
 *
 * 开发板实测（两个口扩展，主屏源 0 在第二个口、第一层叠加窗口 ESMART0）：
 *   - 内核回答 hw.flags 0x25F（0xF | OVL_KNOWN | 口 1 进 bit 7..6 | ESMART0 即编号 2 进 bit 11..8），内核日志
 *     qai: afbc overlay scanout 0: port 1 overlay window ESMART0 (2) is not a cluster window。另一组 0x250 是只有
 *     OVL_KNOWN、口 1、ESMART0 的写法（没有桌面窗口那两位），三种资源的答案与 0x25F 相同。
 *   - d3d11probe -mpo 的叠加交换链缓冲 B8G8R8A8_UNORM 960x540，-dflip 的全屏交换链缓冲 1920x1080：都是翻页模型交换
 *     链（FLIP_DISCARD），建资源请求 MiscFlags 0x20002、BindFlags 0xa8、带主表面描述 Flags 0x1（OPTIONAL）、源号 0。
 *     改前这块 960x540 缓冲按 AFBC 建：内核分配记录 asked 0x205f80（AFBC 总长，线性只要 0x1fa400）、私有标志 0x21、
 *     有 DescribeAllocation（带 Primary 位），叠加核对以 "an afbc plane needs a cluster window" 拒绝层 1。
 *   - dwm 的交换链缓冲 MiscFlags 0x0、BindFlags 0xa8、没有主表面描述；dwm 的主表面 MiscFlags 0x20000、BindFlags 0xa8、
 *     带主表面描述。dwm 主表面描述的 Flags 开发板上没有记下，表里取应用缓冲实测的 0x1；未指定的 0 与 NONPREROTATED
 *     （0x2）在表后另核，种类相同。
 * 改前建资源入口按"有没有主表面描述"挑判定，翻页模型交换链缓冲因此按 dwm 主表面的判定建成 AFBC：本组用例在改前的
 * 分法下失败（种类是 SCANOUT_PRIMARY、总答案为真）。 */
static void
test_resource_kind(void)
{
   using namespace d3d10umd_policy;
   const unsigned OPTIONAL = 0x1u;   /* DXGI_DDI_PRIMARY_OPTIONAL */
   static const struct {
      const char *what;
      unsigned width, height, misc, bind;
      bool has_desc;
      unsigned desc_flags;
      AfbcResourceKind kind;
      bool afbc;   /* 内核回答 0x25F、0x250 时是否按 AFBC 建 */
   } cases[] = {
      { "-mpo overlay swap chain", 960u, 540u, 0x20002u, 0xa8u, true, OPTIONAL,
        AfbcResourceKind::DISPLAYABLE, false },
      { "-dflip full screen swap chain", 1920u, 1080u, 0x20002u, 0xa8u, true, OPTIONAL,
        AfbcResourceKind::DISPLAYABLE, false },
      { "dwm swap chain buffer", 1920u, 1080u, 0x0u, 0xa8u, false, 0u,
        AfbcResourceKind::DISPLAYABLE, false },
      { "dwm primary surface", 1920u, 1080u, 0x20000u, 0xa8u, true, OPTIONAL,
        AfbcResourceKind::SCANOUT_PRIMARY, true },
   };
   static const unsigned board_flags[] = { 0x25Fu, 0x250u };

   for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      const AfbcResourceKind kind =
         AfbcResourceKindFor(cases[i].misc, cases[i].has_desc, cases[i].desc_flags);
      if (kind != cases[i].kind)
         fprintf(stderr, "  kind of %s: %u\n", cases[i].what, (unsigned)kind);
      CHECK(kind == cases[i].kind);
      /* 资格成立：线性与否只由总答案决定 */
      const Desc d = create_desc(FMT_B8G8R8A8_UNORM, cases[i].width, cases[i].height,
                                 cases[i].misc, cases[i].bind, cases[i].has_desc);
      CHECK(EligibilityFor(&d) == ELIGIBLE_OK);
      for (unsigned f = 0; f < sizeof board_flags / sizeof board_flags[0]; ++f) {
         const char *why = (const char *)0x1;
         const bool wanted = AfbcWantedFor(kind, true, true, 176u, board_flags[f], &why);
         if (wanted != cases[i].afbc)
            fprintf(stderr, "  %s with hw flags 0x%x: AFBC %d\n", cases[i].what,
                    board_flags[f], wanted ? 1 : 0);
         CHECK(wanted == cases[i].afbc);
         if (cases[i].afbc) {
            CHECK(why == NULL);
         } else {
            CHECK(why != NULL &&
                  strcmp(why, "kernel: port 1 overlay window ESMART0 is not a cluster window") == 0);
         }
         /* 新内核按种类分格：可显示资源写 afbc displayable 一行，主表面类写 afbc primary 一行 */
         CHECK(AfbcLogSlotFor(kind, true, 176u, board_flags[f]) == (cases[i].afbc ? 0u : 1u));
      }
      /* 种类与分配私有标志的分类同源：主表面类就是 F_SCANOUT，翻页模型交换链缓冲是 0x21（内核记成可显示分配） */
      SharedAllocInput in = { cases[i].has_desc, cases[i].desc_flags, 0u, cases[i].misc,
                              DXGI_FMT_B8G8R8A8_UNORM, false };
      const SharedAllocPlan p = SharedAllocPlanFor(in);
      CHECK((p.cls == SHARED_ALLOC_PRIMARY) == (kind == AfbcResourceKind::SCANOUT_PRIMARY));
      if (cases[i].misc == 0x20002u)
         CHECK(p.cls == SHARED_ALLOC_DISPLAYABLE && p.priv_flags == 0x21u && p.primary);
   }

   /* SDK 里未定的取值：描述 Flags 0（未指定）与 NONPREROTATED（0x2）不改变种类；带 INDIRECT（0x8，含全 1）时不经扫描，
    * 不算主表面类；MiscFlags 全 1（含 SHARED）不算主表面类；没有描述时一律是可显示资源。 */
   CHECK(AfbcResourceKindFor(0x20000u, true, 0u) == AfbcResourceKind::SCANOUT_PRIMARY);
   CHECK(AfbcResourceKindFor(0x20000u, true, 0x2u) == AfbcResourceKind::SCANOUT_PRIMARY);
   CHECK(AfbcResourceKindFor(0x0u, true, OPTIONAL) == AfbcResourceKind::SCANOUT_PRIMARY);
   CHECK(AfbcResourceKindFor(0x20000u, true, DDI_PRIMARY_INDIRECT) == AfbcResourceKind::DISPLAYABLE);
   CHECK(AfbcResourceKindFor(0x20000u, true, 0xffffffffu) == AfbcResourceKind::DISPLAYABLE);
   CHECK(AfbcResourceKindFor(0xffffffffu, true, OPTIONAL) == AfbcResourceKind::DISPLAYABLE);
   CHECK(AfbcResourceKindFor(0x2u, true, OPTIONAL) == AfbcResourceKind::DISPLAYABLE);
   CHECK(AfbcResourceKindFor(0x20000u, false, 0u) == AfbcResourceKind::DISPLAYABLE);
   CHECK(AfbcResourceKindFor(0x8u, false, 0u) == AfbcResourceKind::DISPLAYABLE);

   /* 两处分法逐格一致：MiscFlags × 有无描述 × 描述 Flags 的组合里，分配分类的主表面类与 AFBC 的主表面类相同 */
   static const unsigned miscs[] = { 0x0u, 0x2u, 0x8u, 0x20000u, 0x20002u, 0xffffffffu };
   static const unsigned descs[] = { 0x0u, 0x1u, 0x2u, 0x8u, 0xffffffffu };
   for (unsigned m = 0; m < sizeof miscs / sizeof miscs[0]; ++m) {
      for (unsigned h = 0; h < 2u; ++h) {
         for (unsigned f = 0; f < sizeof descs / sizeof descs[0]; ++f) {
            const unsigned flags = h ? descs[f] : 0u;
            SharedAllocInput in = { h != 0u, flags, 0u, miscs[m], DXGI_FMT_B8G8R8A8_UNORM, false };
            CHECK((SharedAllocPlanFor(in).cls == SHARED_ALLOC_PRIMARY) ==
                  (AfbcResourceKindFor(miscs[m], h != 0u, flags) == AfbcResourceKind::SCANOUT_PRIMARY));
         }
      }
   }
}

static void
test_reasons(void)
{
   /* 每条拒绝原因都有对应的输入；原因串非空、两两不同、英文。 */
   Desc d = base_desc();
   CHECK(EligibilityFor(NULL) == ELIGIBLE_REJECT_NULL);
   d.width = 0;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_SIZE);
   d = base_desc(); d.mip_levels = 2;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_MIP);
   d = base_desc(); d.array_size = 2;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_ARRAY);
   d = base_desc(); d.samples = 4;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_SAMPLES);
   d = base_desc(); d.format = FMT_UNKNOWN;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_FORMAT);
   d = base_desc(); d.bind_flags = 0u;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_BIND);
   d = base_desc(); d.usage = USAGE_STAGING;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_USAGE);
   d = base_desc(); d.cpu_access = CPU_ACCESS_WRITE;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_CPU_ACCESS);
   d = base_desc(); d.misc_flags = MISC_GDI_COMPATIBLE;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_GDI_COMPATIBLE);
   d = base_desc(); d.windowed_blt_back_buffer = true;
   CHECK(EligibilityFor(&d) == ELIGIBLE_REJECT_WINDOWED_BLT);

   static const Eligibility all[] = {
      ELIGIBLE_OK, ELIGIBLE_REJECT_NULL, ELIGIBLE_REJECT_SIZE,
      ELIGIBLE_REJECT_MIP, ELIGIBLE_REJECT_ARRAY, ELIGIBLE_REJECT_SAMPLES,
      ELIGIBLE_REJECT_FORMAT, ELIGIBLE_REJECT_BIND, ELIGIBLE_REJECT_USAGE,
      ELIGIBLE_REJECT_CPU_ACCESS, ELIGIBLE_REJECT_GDI_COMPATIBLE,
      ELIGIBLE_REJECT_WINDOWED_BLT,
   };
   for (unsigned i = 0; i < sizeof all / sizeof all[0]; ++i) {
      const char *name = EligibilityName(all[i]);
      CHECK(name != NULL && name[0] != '\0');
      for (unsigned j = 0; j < i; ++j)
         CHECK(strcmp(name, EligibilityName(all[j])) != 0);
   }
   CHECK(strcmp(EligibilityName((Eligibility)99u), "unknown eligibility") == 0);
}

int
main(void)
{
   test_modifiers();
   test_formats();
   test_board_inputs();
   test_shape();
   test_usage_and_cpu_access();
   test_bind();
   test_misc();
   test_matrix();
   test_switch();
   test_wanted();
   test_displayable_wanted();
   test_sample_count();
   test_scannable();
   test_open_check();
   test_copy_and_flip_rules();
   test_windowed_blt();
   test_resource_kind();
   test_reasons();

   if (g_failures) {
      fprintf(stderr, "AfbcPrimary_test: %d failure(s) in %u checks\n",
              g_failures, g_checks);
      return 1;
   }
   printf("AfbcPrimary_test: all passed (%u checks)\n", g_checks);
   return 0;
}
