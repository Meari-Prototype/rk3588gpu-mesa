/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 一个阶段的图像槽掩码与描述符表长度。
 *
 * 槽号就是描述符下标，最多 64 个（与 PIPE_MAX_SHADER_IMAGES 相同）。
 * 掩码必须是 64 位。写成 32 位时，置位用的 64 位值写回后高 32 位被丢掉，
 * 槽 32～63 在掩码里不存在。表长若再用只接受 32 位的 util_last_bit 计算，
 * 先被截成低 32 位，最多 32 项。着色器仍按槽号取第 32 项，表里没有这一项，
 * 写入不到资源。
 *
 * 表长是最高已绑槽号加 1，空掩码为 0。中间的空槽留在表里，下标不前移：
 * 着色器在编译时已经把槽号写成这个下标。
 *
 * Valhall 的资源句柄把槽号放在低 24 位，表号从第 24 位起（pan_res_handle）。
 * 槽 0～63 都落在这 24 位里。驱动与主机单测用同一组函数。
 */
// 文档：D11-F111-UAV64

#ifndef PAN_IMAGE_SLOTS_H
#define PAN_IMAGE_SLOTS_H

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "util/bitscan.h"
#include "util/macros.h"

#define PAN_IMAGE_SLOT_COUNT 64

static inline bool
pan_image_slot_in_range(unsigned slot)
{
   return slot < PAN_IMAGE_SLOT_COUNT;
}

/* 槽 slot 对应的那一位。slot 必须小于 64：64 位左移 64 位是未定义行为。 */
static inline uint64_t
pan_image_slot_bit(unsigned slot)
{
   assert(pan_image_slot_in_range(slot));
   return BITFIELD64_BIT(slot);
}

static inline bool
pan_image_slot_bound(uint64_t mask, unsigned slot)
{
   if (!pan_image_slot_in_range(slot))
      return false;

   return (mask & pan_image_slot_bit(slot)) != 0;
}

/* 描述符表的项数。空掩码返回 0。 */
static inline unsigned
pan_image_desc_count(uint64_t mask)
{
   return util_last_bit64(mask);
}

/* 按 bound 把槽 slot 置位或清位，返回新掩码。 */
static inline uint64_t
pan_image_mask_set(uint64_t mask, unsigned slot, bool bound)
{
   uint64_t bit = pan_image_slot_bit(slot);

   if (bound)
      return mask | bit;

   return mask & ~bit;
}

/*
 * 清掉 [start, start + count) 的位。start + count 不超过 64。
 * count 为 64 时整段清掉，此时 start 为 0。不能写成 MASK(64) << start：
 * 64 位值左移 64 位是未定义行为，BITFIELD64_MASK(64) 本身虽是全 1，
 * 再移位就不成立。
 */
static inline uint64_t
pan_image_mask_clear_range(uint64_t mask, unsigned start, unsigned count)
{
   assert(start <= PAN_IMAGE_SLOT_COUNT);
   assert(count <= PAN_IMAGE_SLOT_COUNT - start);

   if (count == 0)
      return mask;

   if (count == PAN_IMAGE_SLOT_COUNT)
      return 0;

   return mask & ~(BITFIELD64_MASK(count) << start);
}

#endif
