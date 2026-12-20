/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 子组能力的 PC 单测（meson test，仅 x64 host）。
 *
 * 取值与驱动共用一份：pan_subgroup_caps.h 的 pan_subgroup_caps_for_arch，pan_screen.c
 * 用它填 pipe_compute_caps 的 subgroup_sizes、max_subgroups 与 pipe_caps 的
 * shader_subgroup_supported_stages、shader_subgroup_supported_features。
 *
 * 判据与 PanVK 逐个对照：PanVK 报的子组运算一栏列了 10 位
 *（src/panfrost/vulkan/panvk_vX_physical_device.c 的 get_physical_device_properties），
 * 本头文件报的那一组
 * 必须与它逐位相同，多一位少一位都算不合格。子组宽取开发板 Mali-G610 的 16
 *（rk3588gpu-win/docs/compute/README.md 的"算力与带宽"一表；PanVK 用同一个函数，
 * src/panfrost/compiler/pan_compiler.h 的 pan_subgroup_size）。
 * 文档：CMP-FEAT
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "pan_subgroup_caps.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/*
 * PanVK 报的子组运算，按 Vulkan 头文件里的位值写一份
 *（include/vulkan/vulkan_core.h 的 VkSubgroupFeatureFlagBits）。
 * PARTITIONED（0x100）PanVK 不报，用来核对本驱动也没有多报。
 */
#define VK_SUBGROUP_FEATURE_BASIC_BIT            0x00000001u
#define VK_SUBGROUP_FEATURE_VOTE_BIT             0x00000002u
#define VK_SUBGROUP_FEATURE_ARITHMETIC_BIT       0x00000004u
#define VK_SUBGROUP_FEATURE_BALLOT_BIT           0x00000008u
#define VK_SUBGROUP_FEATURE_SHUFFLE_BIT          0x00000010u
#define VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT 0x00000020u
#define VK_SUBGROUP_FEATURE_CLUSTERED_BIT        0x00000040u
#define VK_SUBGROUP_FEATURE_QUAD_BIT             0x00000080u
#define VK_SUBGROUP_FEATURE_PARTITIONED_BIT      0x00000100u
#define VK_SUBGROUP_FEATURE_ROTATE_BIT           0x00000200u
#define VK_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT 0x00000400u

/* PanVK 那 10 位的并集，写成一个数：0x6FF */
#define VK_SUBGROUP_FEATURE_PANVK_SET                                         \
   (VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT |            \
    VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_BALLOT_BIT |     \
    VK_SUBGROUP_FEATURE_SHUFFLE_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT \
    | VK_SUBGROUP_FEATURE_CLUSTERED_BIT | VK_SUBGROUP_FEATURE_QUAD_BIT |      \
    VK_SUBGROUP_FEATURE_ROTATE_BIT | VK_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT)

/* ---- 1. 支持的运算：与 PanVK 那一组逐位对照 ---- */

static void
test_supported_features(void)
{
   const struct pan_subgroup_caps caps = pan_subgroup_caps_for_arch(10, 16);
   const unsigned f = caps.supported_features;

   /* 逐项对照：PanVK 报的每一位本驱动都有 */
   CHECK(f & VK_SUBGROUP_FEATURE_BASIC_BIT);
   CHECK(f & VK_SUBGROUP_FEATURE_VOTE_BIT);
   CHECK(f & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT);
   CHECK(f & VK_SUBGROUP_FEATURE_BALLOT_BIT);
   CHECK(f & VK_SUBGROUP_FEATURE_SHUFFLE_BIT);
   CHECK(f & VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT);
   CHECK(f & VK_SUBGROUP_FEATURE_CLUSTERED_BIT);
   CHECK(f & VK_SUBGROUP_FEATURE_QUAD_BIT);
   CHECK(f & VK_SUBGROUP_FEATURE_ROTATE_BIT);
   CHECK(f & VK_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT);

   /* 反向：PanVK 不报的位一个都没有（PARTITIONED 以及 PanVK 没列的位） */
   CHECK((f & VK_SUBGROUP_FEATURE_PARTITIONED_BIT) == 0);
   CHECK((f & ~VK_SUBGROUP_FEATURE_PANVK_SET) == 0);

   /* 整组同值，且恰好 10 位 */
   CHECK(f == VK_SUBGROUP_FEATURE_PANVK_SET);
   CHECK(f == 0x6ffu);

   unsigned bits = 0;
   for (unsigned bit = 0; bit < 32; bit++) {
      if (f & (1u << bit))
         bits++;
   }
   CHECK(bits == 10);

   /* rusticl 判子组开关时只查 BASIC 位，这一位必须在
    *（src/gallium/frontends/rusticl/core/device.rs 的 subgroups_supported） */
   CHECK(f & VK_SUBGROUP_FEATURE_BASIC_BIT);

   /* PanVK 报的是片元与计算两个阶段；本驱动只报计算，按 MESA_SHADER_COMPUTE 的
    * 序号 5 摆位，pan_screen.c 有 STATIC_ASSERT 核对这个序号
    *（src/panfrost/vulkan/panvk_vX_physical_device.c 的 get_physical_device_properties） */
   CHECK(caps.supported_stages == (1u << 5));
   CHECK(caps.supported_stages != 0);

   /* Midgard 上没有子组运算，四位全 0 */
   const struct pan_subgroup_caps mg = pan_subgroup_caps_for_arch(5, 1);
   CHECK(mg.supported_features == 0);
   CHECK(mg.supported_stages == 0);
}

/* ---- 2. 子组宽与最大子组数 ---- */

/* rusticl 把 pipe_compute_caps::subgroup_sizes 当位掩码，按 SetBitIndices::from_msb
 * 还原成子组宽的列表（src/gallium/frontends/rusticl/core/device.rs 的 subgroup_sizes）。
 * 这里照它的规矩数一遍：列表里必须恰好一项，那一项就是报出去的子组宽。 */
static void
test_subgroup_width(void)
{
   const struct pan_subgroup_caps caps = pan_subgroup_caps_for_arch(10, 16);

   unsigned count = 0;
   unsigned width = 0;
   for (unsigned bit = 0; bit < 32; bit++) {
      if (caps.subgroup_sizes & (1u << bit)) {
         count++;
         width = 1u << bit;
      }
   }

   /* 开发板 Mali-G610 的子组宽 16，PanVK 报的 .subgroupSize 也是这个函数给的 16 */
   CHECK(count == 1);
   CHECK(width == 16);
   CHECK(caps.subgroup_sizes == 16);

   /* 每个工作组的最大子组数 = 每组线程上限 / 子组宽 = 1024 / 16
    *（pan_compute_caps.h 的 pan_compute_limits_for_arch） */
   CHECK(caps.max_subgroups == 64);

   /* 子组数乘子组宽不超过每组线程上限，也不超过每个方向的上限 */
   const struct pan_compute_limits limits = pan_compute_limits_for_arch(10);
   CHECK(caps.max_subgroups * width == limits.max_threads_per_block);
   CHECK(caps.max_subgroups * width <= limits.max_block_size[0]);

   /* 其余架构：子组宽照 pan_subgroup_size 的取值，Midgard 之前没有子组 */
   const struct {
      unsigned arch;
      unsigned subgroup_size;
      unsigned expect_sizes;
      unsigned expect_max_subgroups;
   } cases[] = {
      { 5, 1, 1, 0 },      /* Midgard 之前：没有子组 */
      { 6, 4, 4, 256 },    /* Bifrost G31/G51 */
      { 7, 8, 8, 128 },    /* Bifrost G52/G57/G72/G76 */
      { 8, 8, 8, 128 },
      { 9, 16, 16, 64 },   /* Valhall G57/G68/G78 */
      { 10, 16, 16, 64 },  /* 开发板 Mali-G610 */
      { 13, 16, 16, 64 },  /* 更新的架构 */
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct pan_subgroup_caps c =
         pan_subgroup_caps_for_arch(cases[i].arch, cases[i].subgroup_size);

      if (c.subgroup_sizes != cases[i].expect_sizes ||
          c.max_subgroups != cases[i].expect_max_subgroups) {
         fprintf(stderr,
                 "FAIL %s:%d: arch %u sizes=%u (want %u) max_subgroups=%u (want %u)\n",
                 __FILE__, __LINE__, cases[i].arch, c.subgroup_sizes,
                 cases[i].expect_sizes, c.max_subgroups,
                 cases[i].expect_max_subgroups);
         ++g_failures;
      }
   }
}

/*
 * ---- 3. 子组宽的掩码在 Midgard 上不为 0 ----
 *
 * rusticl 查 CL_DEVICE_PREFERRED_WORK_GROUP_SIZE_MULTIPLE 时无条件取子组宽列表的
 * 第一个元素（src/gallium/frontends/rusticl/api/device.rs 的
 * CL_DEVICE_PREFERRED_WORK_GROUP_SIZE_MULTIPLE 一支），列表空了会中止。Midgard 上
 * pan_subgroup_size 返回 1，这里必须保持不为 0。
 */
static void
test_midgard_not_empty(void)
{
   for (unsigned arch = 1; arch < 6; arch++) {
      const struct pan_subgroup_caps c = pan_subgroup_caps_for_arch(arch, 1);
      CHECK(c.subgroup_sizes != 0);
      CHECK(c.subgroup_sizes == 1);
      /* 子组开关仍为假：rusticl 要求 max_subgroups > 0 */
      CHECK(c.max_subgroups == 0);
   }
}

int
main(void)
{
   test_supported_features();
   test_subgroup_width();
   test_midgard_not_empty();

   if (g_failures) {
      fprintf(stderr, "pan_subgroup_caps_test: %d failure(s)\n", g_failures);
      return 1;
   }

   printf("pan_subgroup_caps_test: all checks passed\n");
   return 0;
}
