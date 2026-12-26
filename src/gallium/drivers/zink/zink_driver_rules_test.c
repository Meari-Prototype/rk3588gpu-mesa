/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * zink_driver_rules.h 的主机单测。
 *
 * 输入：PanVK 与另外几个 Mesa/厂商驱动的 VkDriverId，以及表外取值 0。
 * 期望：只有 PanVK 不用 VK_EXT_multisampled_render_to_single_sampled（它给带
 * 该标志的图像按每种采样数各留一份内存，可渲染纹理膨胀到 29 倍），其余驱动照旧。
 * 文档：GL-ZINK-XLAT
 */

#include <stdio.h>

#include "zink_driver_rules.h"

static int failures;
static unsigned checks;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      checks++;                                                                \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

int
main(void)
{
   CHECK(!zink_driver_uses_msrtss(VK_DRIVER_ID_MESA_PANVK),
         "PanVK must not use MSRTSS (per-sample-count memory in every image)");

   static const VkDriverId others[] = {
      VK_DRIVER_ID_MESA_RADV,
      VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA,
      VK_DRIVER_ID_MESA_TURNIP,
      VK_DRIVER_ID_MESA_LLVMPIPE,
      VK_DRIVER_ID_MESA_NVK,
      VK_DRIVER_ID_ARM_PROPRIETARY,
      VK_DRIVER_ID_QUALCOMM_PROPRIETARY,
      (VkDriverId)0,
   };
   for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++)
      CHECK(zink_driver_uses_msrtss(others[i]),
            "driver id %d must keep using MSRTSS", (int)others[i]);

   /* 交换链 compositeAlpha：WGL 传 has_alpha = true，WSI 报 OPAQUE|PRE|POST
    * （杀戮尖塔那一局 api_dump 的 supportedCompositeAlpha = 7）。 */
   const VkCompositeAlphaFlagsKHR all =
      VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR |
      VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR |
      VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;
   CHECK(zink_kopper_composite_alpha(true, true, false, all) ==
            VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
         "Win32 window must present opaque even when the WSI offers premultiplied");
   CHECK(zink_kopper_composite_alpha(true, false, false, all) ==
            VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
         "Win32 without alpha: opaque");
   /* X11/Wayland 的行为照旧 */
   CHECK(zink_kopper_composite_alpha(false, true, false, all) ==
            VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
         "ARGB visual with premultiplied support: premultiplied");
   CHECK(zink_kopper_composite_alpha(false, true, true, all) ==
            VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
         "present_opaque forces opaque");
   CHECK(zink_kopper_composite_alpha(false, false, false, all) ==
            VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
         "no alpha bits: opaque");
   CHECK(zink_kopper_composite_alpha(false, true, false,
                                     VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ==
            VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
         "surface without premultiplied support: opaque");

   printf("zink_driver_rules_test: %u checks\n", checks);
   printf("RESULT %s (%d failure(s))\n", failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
