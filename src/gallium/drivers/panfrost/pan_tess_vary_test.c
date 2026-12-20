/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 给域硬件变体补输出写时取驱动位置的 PC 单测（meson test，仅 x64 host）。
 *
 * 驱动给域的硬件变体补输出写（补丁号、层号副本等）时，新写的 base 取已有各条写的
 * 末端中最大的一个（src/panfrost/compiler/pan_nir_poly.h 的
 * pan_nir_output_slot_end，同一头文件的 pan_nir_next_output_base 调它，gallium 与
 * PanVK 共用）。pan_nir_collect_varyings 按 base + 偏移作下标，新写不能撞上已有
 * 的项。阶段之间按寄存器号对接的另写份（前端加、驱动按像素
 * 着色器的输入删）在 pan_tess_compile_test 里核。
 * 文档：D11-TESS-PAN
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "panfrost/compiler/pan_nir_poly.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 补输出写时取的驱动位置（pan_nir_output_slot_end，pan_nir_next_output_base 对每条
 * 已有写取它的最大值）：
 *  - SubD11 的域（开发板日志：o0～o4 五个通用项、o5 是 SV_Position）降低后六条写各占
 *    一槽，base 0～5 按声明次序排（[推断] nir_lower_io 按变量次序分配），末端 6；
 *  - 设想值：最后一个输出是 8 个裁剪距离的数组（CLIP_DIST0，num_slots 2，base 3），
 *    改前按 base + 1 取 4，与数组的第二槽同下标；按 num_slots 取 5；
 *  - 常量偏移越过 num_slots（驱动插入的写不带 num_slots，记 0）按偏移算，动态偏移
 *    只计 base 那一个。 */
static void
test_output_slot_end(void)
{
   unsigned end = 0;

   for (unsigned base = 0; base < 6; base++) {
      const unsigned e = pan_nir_output_slot_end(base, 1, 0);
      end = e > end ? e : end;
   }
   CHECK(end == 6);

   CHECK(pan_nir_output_slot_end(3, 2, 0) == 5);
   CHECK(pan_nir_output_slot_end(3, 2, 1) == 5);
   CHECK(pan_nir_output_slot_end(3, 2, -1) == 5);
   CHECK(pan_nir_output_slot_end(2, 0, 0) == 3);
   CHECK(pan_nir_output_slot_end(2, 0, 3) == 6);
   CHECK(pan_nir_output_slot_end(2, 1, -1) == 3);
   CHECK(pan_nir_output_slot_end(0, 0, -1) == 1);
}

int
main(void)
{
   test_output_slot_end();

   if (g_failures) {
      fprintf(stderr, "%d failure(s)\n", g_failures);
      return 1;
   }

   printf("pan_tess_vary: %s\n", "all cases passed");
   return 0;
}
