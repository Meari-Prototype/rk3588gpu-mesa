/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 输入附件目标判定（panvk_shader.h 的 panvk_input_attachment_static_target）的
 * 单测。判定是纯函数：输入附件映射（vk_input_attachment_location_state）与下标
 * （0 是不带 InputAttachmentIndex 的输入附件，n + 1 是 InputAttachmentIndex 为 n
 * 的输入附件），输出颜色附件号、PANVK_ZS_ATTACHMENT 或 ~0。
 *
 * 用例：
 *   1. 附件数未知（MESA_VK_COLOR_ATTACHMENT_COUNT_UNKNOWN）、恒等映射、深度与模板
 *      都不带下标：下标 0 是深度模板附件，1～8 是颜色附件 0～7，9、10 不是附件。
 *   2. 附件数未知、深度附件的 InputAttachmentIndex 为 0：下标 1 是深度模板附件。
 *   3. 附件数为 2、颜色附件 0 映射到 InputAttachmentIndex 1、颜色附件 1 不映射：
 *      下标 2 是颜色附件 0，下标 1 不是附件。附件数为 8 的恒等映射：下标 8 是颜色
 *      附件 7；附件数为 3 时下标 4 不是附件（附件数以外的映射项不看）。
 *   4. 深度范围测试序言给的映射（panvk_d3d12_gfx_shader.c 编图形段时给的那一份，
 *      开发板 d3d12probe -dbt 的深度范围用例走它）：下标 0 是深度模板附件。
 *   5. 越界保护：映射后面紧跟一段哨兵字节，其中放着会被误判为命中的值（哨兵字节
 *      加 1 等于要找的下标）。附件数未知时判定只看恒等映射的 8 项，下标 9、10 仍
 *      不是附件。判定若按 0xff 个映射项去读，会读到映射以外的字节而误判。
 *      哨兵段长 256 字节，判定即使读满 0xff 项也不出这个对象。
 */
// 文档：VK-CMD-GFX

#include "genxml/gen_macros.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* panvk_shader.h 先包含的 panvk_cmd_push_constant.h 要用 panvk_per_arch，自己
 * 不包含定义它的 panvk_macros.h，这里先包含。 */
#include "panvk_macros.h"
#include "panvk_shader.h"

static int failures;

#define CHECK_TARGET(ial, index, want, what)                                   \
   do {                                                                        \
      const uint32_t got_ = panvk_input_attachment_static_target((ial), (index)); \
      if (got_ != (uint32_t)(want)) {                                          \
         printf("FAIL %s:%d: %s: index %u -> 0x%x, want 0x%x\n", __FILE__,     \
                __LINE__, (what), (unsigned)(index), got_, (uint32_t)(want));  \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 附件数未知时的映射，与 vk_graphics_state.c 的 vk_input_attachment_location_state_init
 * 在没有 VkRenderingInputAttachmentIndexInfo 时给的初值相同。 */
static const struct vk_input_attachment_location_state unknown_identity = {
   .color_map = {0, 1, 2, 3, 4, 5, 6, 7},
   .color_attachment_count = MESA_VK_COLOR_ATTACHMENT_COUNT_UNKNOWN,
   .depth_att = MESA_VK_ATTACHMENT_NO_INDEX,
   .stencil_att = MESA_VK_ATTACHMENT_NO_INDEX,
};

/* 映射后面紧跟哨兵字节。两个成员都是 uint8_t 组成，中间没有填充（下面的
 * static_assert 核对），判定读过映射的末尾时读到的就是哨兵。 */
struct ial_with_guard {
   struct vk_input_attachment_location_state ial;
   uint8_t guard[256];
};

static_assert(offsetof(struct ial_with_guard, guard) ==
                 sizeof(struct vk_input_attachment_location_state),
              "guard bytes must follow the input attachment map directly");

static void
test_unknown_identity(void)
{
   CHECK_TARGET(&unknown_identity, 0, PANVK_ZS_ATTACHMENT, "unknown identity");
   for (uint32_t i = 0; i < 8; i++)
      CHECK_TARGET(&unknown_identity, i + 1, PANVK_COLOR_ATTACHMENT(i),
                   "unknown identity");

   /* 下标 9、10 放进带哨兵的对象里测：哨兵全是 MESA_VK_ATTACHMENT_UNUSED（判定
    * 跳过的值），判定读满 0xff 项也不出这个对象。 */
   struct ial_with_guard g;
   memset(&g, MESA_VK_ATTACHMENT_UNUSED, sizeof(g));
   g.ial = unknown_identity;
   CHECK_TARGET(&g.ial, 9, ~0u, "unknown identity");
   CHECK_TARGET(&g.ial, 10, ~0u, "unknown identity");
}

static void
test_unknown_depth_index(void)
{
   struct vk_input_attachment_location_state ial = unknown_identity;
   ial.depth_att = 0;

   CHECK_TARGET(&ial, 1, PANVK_ZS_ATTACHMENT, "unknown, depth index 0");
}

static void
test_known_count(void)
{
   struct vk_input_attachment_location_state two = {
      .color_map = {1, MESA_VK_ATTACHMENT_UNUSED, 2, 3, 4, 5, 6, 7},
      .color_attachment_count = 2,
      .depth_att = MESA_VK_ATTACHMENT_NO_INDEX,
      .stencil_att = MESA_VK_ATTACHMENT_NO_INDEX,
   };
   CHECK_TARGET(&two, 2, PANVK_COLOR_ATTACHMENT(0), "count 2");
   CHECK_TARGET(&two, 1, ~0u, "count 2");
   /* color_map[2] 为 2，但附件数是 2，这一项不看。 */
   CHECK_TARGET(&two, 3, ~0u, "count 2");

   struct vk_input_attachment_location_state eight = unknown_identity;
   eight.color_attachment_count = 8;
   CHECK_TARGET(&eight, 8, PANVK_COLOR_ATTACHMENT(7), "count 8");
   CHECK_TARGET(&eight, 9, ~0u, "count 8");

   struct vk_input_attachment_location_state three = unknown_identity;
   three.color_attachment_count = 3;
   CHECK_TARGET(&three, 3, PANVK_COLOR_ATTACHMENT(2), "count 3");
   CHECK_TARGET(&three, 4, ~0u, "count 3");
}

static void
test_depth_bounds_prolog(void)
{
   /* 开发板实测：深度范围测试序言给的映射，取值见 panvk_d3d12_gfx_shader.c 编图形
    * 段时的 ial（附件数未知、恒等映射、深度与模板都不带下标），序言按下标 0 读。 */
   const struct vk_input_attachment_location_state ial = {
      .color_map = {0, 1, 2, 3, 4, 5, 6, 7},
      .color_attachment_count = MESA_VK_COLOR_ATTACHMENT_COUNT_UNKNOWN,
      .depth_att = MESA_VK_ATTACHMENT_NO_INDEX,
      .stencil_att = MESA_VK_ATTACHMENT_NO_INDEX,
   };
   CHECK_TARGET(&ial, 0, PANVK_ZS_ATTACHMENT, "depth bounds prolog");
}

static void
test_guard(void)
{
   struct ial_with_guard g;
   memset(&g, MESA_VK_ATTACHMENT_UNUSED, sizeof(g));
   g.ial = unknown_identity;

   /* 映射结构的 11 个字节是 color_map[0..7]、附件数、深度下标、模板下标；按
    * color_map 的下标续读，第 11 项起是哨兵。哨兵 0 放 8、哨兵 1 放 9：加 1 分别
    * 等于下标 9、10。 */
   g.guard[0] = 8;
   g.guard[1] = 9;

   CHECK_TARGET(&g.ial, 9, ~0u, "guard");
   CHECK_TARGET(&g.ial, 10, ~0u, "guard");
}

int
main(void)
{
   test_unknown_identity();
   test_unknown_depth_index();
   test_known_count();
   test_depth_bounds_prolog();
   test_guard();

   if (failures == 0)
      printf("panvk_ia_target: PASS (0 checks failed)\n");
   else
      printf("panvk_ia_target: FAIL (%d checks failed)\n", failures);
   return failures ? 1 : 0;
}
