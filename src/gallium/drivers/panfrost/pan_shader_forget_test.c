/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 删除着色器 CSO 前"这个阶段是否还绑着它"的判定（pan_shader_bind.h），主机单测。
 *
 * 判定是 pan_shader_bind.h 的纯函数，panfrost_delete_shader_state 用同一份：
 * 命中时把 panfrost_context 的 uncompiled[] / prog[] 清空，避免下一次绘制按
 * 已释放的变体取 info。开发板 Instancing / SkinnedMesh 的 c0000005 落在
 * panfrost_update_shader_state 与 panfrost_emit_texture_descriptors 的 info
 * 读取上（开发板实测：Instancing x64 偏移 0x44c61b 解到
 * panfrost_update_shader_state+0x4b，x86 偏移 0x41a48b 解到
 * panfrost_emit_texture_descriptors+0x25b）。
 *
 * 用例覆盖两种"还绑着"：
 *   1. 阶段记录的就是这个 CSO（uncompiled == cso）；
 *   2. 阶段记录已经换成别的 CSO，但编译好的变体仍指向这个 CSO 的变体数组
 *      （重翻/换绑之间删旧 CSO 的现场）。
 * 以及三种"没绑"：别的 CSO、变体在数组外、没有变体数组。
 * 文档：D3D-GAL-PANF
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "pan_shader_bind.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 假 CSO 与它的变体数组。变体按 8 字节对齐，判定只看地址范围，不看内容。 */
static uint8_t cso_storage[64];
static uint8_t other_cso_storage[64];
static uint8_t variants_storage[4 * 32];

int
main(void)
{
   void *cso = cso_storage;
   void *other = other_cso_storage;
   void *variants = variants_storage;
   const size_t variants_bytes = sizeof(variants_storage);
   void *variant0 = variants;
   void *variant3 = variants + 3 * 32;

   /* 1. 阶段记录就是这个 CSO。 */
   CHECK(panfrost_shader_slot_bound_to(cso, NULL, cso, variants,
                                       variants_bytes),
         "uncompiled == cso 应算绑着");

   /* 2. 记录换成了别的 CSO，但 prog 仍指向被删 CSO 的变体数组。 */
   CHECK(panfrost_shader_slot_bound_to(other, variant3, cso, variants,
                                       variants_bytes),
         "prog 落在被删 CSO 的变体数组里应算绑着");
   CHECK(panfrost_shader_slot_bound_to(other, variant0, cso, variants,
                                       variants_bytes),
         "变体数组首元素应算绑着");

   /* 3. 没绑：别的 CSO、prog 在数组外、没有变体数组。 */
   CHECK(!panfrost_shader_slot_bound_to(other, NULL, cso, variants,
                                        variants_bytes),
         "别的 CSO 且没有 prog 不应算绑着");
   CHECK(!panfrost_shader_slot_bound_to(other, other_cso_storage, cso, variants,
                                        variants_bytes),
         "prog 在变体数组外不应算绑着");
   CHECK(!panfrost_shader_slot_bound_to(other, variant3, cso, NULL, 0),
         "没有变体数组时只看 uncompiled");
   CHECK(!panfrost_shader_slot_bound_to(NULL, NULL, NULL, NULL, 0),
         "全空不应算绑着");

   /* 4. 变体数组末尾之后的地址不算（边界）。 */
   CHECK(!panfrost_shader_slot_bound_to(other, variants + variants_bytes, cso,
                                        variants, variants_bytes),
         "数组末尾之后不应算绑着");

   if (failures) {
      printf("pan_shader_forget: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_shader_forget: OK\n");
   return 0;
}
