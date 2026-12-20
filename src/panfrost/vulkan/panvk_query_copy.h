/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-STATS、VID-VKV-ENC

#ifndef PANVK_QUERY_COPY_H
#define PANVK_QUERY_COPY_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

/* vkCmdCopyQueryPoolResults 用命令流复制遮挡、图元生成、流输出与管线统计查询的
 * 结果（csf/panvk_vX_cmd_query.c 的 panvk_copy_query_results）。这里只算一条结果
 * 在目标缓冲与暂存寄存器里的布局、要写哪些字、一批搬几条，不碰命令缓冲，便于
 * 主机单测按标志位逐个核对。时间戳查询由 libpan 的内核复制，不用这里的布局。
 *
 * 规范对目标缓冲的要求：
 * - 结果值与可用位是同一宽度的字：带 VK_QUERY_RESULT_64_BIT 时每个字 64 位，
 *   否则 32 位。可用位也按这个宽度写；查询池里的可用位是 32 位同步对象，64 位
 *   结果的高 32 位写 0。只写低 32 位时，高 32 位留着目标缓冲原有的内容，应用
 *   会把不可用的查询读成可用。
 * - 不带 VK_QUERY_RESULT_WAIT_BIT 与 VK_QUERY_RESULT_PARTIAL_BIT 时，不可用的
 *   查询不写结果值；带 VK_QUERY_RESULT_WITH_AVAILABILITY_BIT 时仍写可用位（0）。
 * - 带 VK_QUERY_RESULT_PARTIAL_BIT 而查询不可用时，写 0 到最终值之间的中间值。
 * - 带 VK_QUERY_RESULT_WAIT_BIT 时等到查询可用再写，结果值照写。
 * - 带 VK_QUERY_RESULT_WITH_STATUS_BIT_KHR 时结果值之后写结果状态（只有结果状态
 *   另存一条报告的查询这么做，即编码反馈查询；结果状态查询的状态本身就是一个结果
 *   值）。规范要求这类编码反馈查询这时已可用
 *   （VUID-vkCmdCopyQueryPoolResults-None-08752），因此拷贝不读可用位，结果值与状态
 *   一律写（见 panvk_query_copy_layout_get）。结果状态查询（RESULT_STATUS_ONLY）
 *   的状态就是唯一结果值，与 GetQueryPoolResults 对齐：带 WITH_STATUS 时总是写 0
 *   号槽，可用写报告里的状态，不可用写 NOT_READY（0）。
 * - VUID-vkCmdCopyQueryPoolResults-flags-09443 不许 WITH_STATUS 与 WITH_AVAILABILITY
 *   同用。同用时拷贝按可用位处理，状态槽让给可用位；主机读取也是先写状态、再被同
 *   一槽的可用位覆盖，两条路径的最终字节相同。
 */
struct panvk_query_copy_layout {
   /* 每个字占的暂存寄存器数：64 位结果 2 个，32 位结果 1 个。 */
   uint32_t word_regs;

   /* 一条结果里全部结果值占的寄存器数。结果值在前，次序与查询池里的报告相同。 */
   uint32_t value_regs;

   /* 可用位或结果状态字在一条结果里的字节偏移，紧跟最后一个结果值。 */
   uint32_t avail_offset;

   /* 要从查询池读可用位：要写可用位，或者要按可用位决定写不写结果值。 */
   bool load_avail;

   /* 要把可用位写进目标缓冲。 */
   bool store_avail;

   /* rk3588gpu-win：结果状态另存一条报告的查询（编码反馈查询）带
    * VK_QUERY_RESULT_WITH_STATUS_BIT_KHR 时，把结果状态写进结果值之后那个槽。
    * 状态与可用位不同时存在（VUID-vkCmdCopyQueryPoolResults-flags-09443 不许
    * 两者同用），因此共用 avail_offset 这一个槽；与可用位同用时按可用位处理
    * （应用违反 valid usage；主机读取先写状态、再被同一槽的可用位覆盖，两条
    * 路径的最终字节相同）。 */
   bool store_status;

   /* 结果值只在查询可用时写。 */
   bool values_if_available;

   /* rk3588gpu-win：结果状态查询（RESULT_STATUS_ONLY_KHR）带 WITH_STATUS 时，
    * 唯一的结果值就是状态字：可用时写报告里的状态，不可用时写 NOT_READY（0）而非
    * 保留目标缓冲原值（与 GetQueryPoolResults 一致）。与 values_if_available 同真
    * 时，可用才搬报告，不可用写 0。 */
   bool zero_if_unavailable;

   /* 一条结果在暂存寄存器里占的寄存器数：结果值，加上读到的可用位或状态字
    * （一个字）。结果个数为 0、又没有可用位与状态可写时为 0。 */
   uint32_t regs_per_query;
};

/* 一条结果的布局。result_count 是结果值的个数（编码反馈查询是启用的反馈值
 * 个数，可以为 0：0 个值加一个可选的可用位或状态槽）。store_status 为真表示
 * 结果状态另存一条报告，拷贝时要另外读 status_mem（只有编码反馈查询带
 * WITH_STATUS 时为真；结果状态查询的状态就是一个结果值，走 result_count）。
 *
 * flags 里带 VK_QUERY_RESULT_WITH_STATUS_BIT_KHR 时规范要求查询在拷贝时已经
 * 可用（VUID-vkCmdCopyQueryPoolResults-None-08752），因此不再读可用位（load_avail
 * 为假），也不再按可用位决定写不写结果值：结果值与状态一律写。 */
/* 结果状态另存一条报告（编码反馈查询）的布局；result_status_only 为假。 */
static inline struct panvk_query_copy_layout
panvk_query_copy_layout_get(VkQueryResultFlags flags, uint32_t result_count,
                            bool store_status)
{
   const uint32_t word_regs = (flags & VK_QUERY_RESULT_64_BIT) ? 2 : 1;
   const bool store_avail =
      (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) != 0;

   /* 09443：WITH_STATUS 与 WITH_AVAILABILITY 不许同用。同用时按可用位处理。 */
   store_status = store_status && !store_avail;

   const bool values_if_available =
      (flags & (VK_QUERY_RESULT_WAIT_BIT | VK_QUERY_RESULT_PARTIAL_BIT)) == 0 &&
      !store_status;
   const bool load_avail = store_avail || values_if_available;
   const bool extra_regs = load_avail || store_status;

   return (struct panvk_query_copy_layout){
      .word_regs = word_regs,
      .value_regs = result_count * word_regs,
      .avail_offset = result_count * word_regs * (uint32_t)sizeof(uint32_t),
      .load_avail = load_avail,
      .store_avail = store_avail,
      .store_status = store_status,
      .values_if_available = values_if_available,
      .zero_if_unavailable = false,
      .regs_per_query = (result_count + (extra_regs ? 1 : 0)) * word_regs,
   };
}

/* rk3588gpu-win：结果状态查询（VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR）带
 * VK_QUERY_RESULT_WITH_STATUS_BIT_KHR 时，状态字就是池子里的唯一报告。与
 * GetQueryPoolResults 对齐：总是写 0 号槽，可用写报告里的状态、不可用写
 * NOT_READY（0），因此要读可用位，并由 copy_result_batch 在不可用时写 0。
 * result_status_only 为假时与 panvk_query_copy_layout_get 完全相同。 */
static inline struct panvk_query_copy_layout
panvk_query_copy_layout_get_ex(VkQueryResultFlags flags, uint32_t result_count,
                               bool store_status, bool result_status_only)
{
   struct panvk_query_copy_layout layout =
      panvk_query_copy_layout_get(flags, result_count, store_status);
   const bool status_as_result =
      result_status_only &&
      (flags & VK_QUERY_RESULT_WITH_STATUS_BIT_KHR) != 0;

   if (status_as_result) {
      const bool store_avail =
         (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) != 0;

      layout.values_if_available = true;
      layout.zero_if_unavailable = true;
      layout.load_avail = true;
      /* 09443 同用时按可用位处理：状态槽让给可用位，状态仍写 0 号槽。 */
      layout.store_status = false;
      layout.store_avail = store_avail;
      layout.regs_per_query =
         (result_count + 1u) * layout.word_regs;
   }

   return layout;
}

/* STORE_MULTIPLE 的偏移是 16 位有符号数。 */
#define PANVK_QUERY_COPY_MAX_STORE_OFFSET 32767u

/* 一批（一次装进暂存寄存器）最多搬几条结果。
 *
 * 两个限制：
 * - 暂存寄存器个数：每条结果占 regs_per_query 个。
 * - 写目标缓冲的偏移：一批里第 i 条结果写在批首地址加 i × stride 处；结果值
 *   只在可用时写的布局里，可用位单独写在再加 avail_offset 处。最后一条结果
 *   的最大偏移不能超过 PANVK_QUERY_COPY_MAX_STORE_OFFSET。
 *
 * stride 为 0 时每条结果写同一处，偏移不随条数增长。返回 0 表示一条也放不进，
 * 调用方要改用逐个报告搬的路径。
 */
static inline uint32_t
panvk_query_copy_queries_per_batch(const struct panvk_query_copy_layout *layout,
                                   uint32_t scratch_regs, uint64_t stride)
{
   /* 结果个数为 0、又没有可用位与状态可写：一条也搬不了，调用方要直接跳过
    * （这里的除法也不能除以 0）。 */
   if (layout->regs_per_query == 0)
      return 0;

   uint32_t count = scratch_regs / layout->regs_per_query;

   if (count == 0 || stride == 0)
      return count;

   const uint32_t extra = (layout->values_if_available && layout->store_avail)
                             ? layout->avail_offset
                             : 0;
   const uint64_t max_index =
      (PANVK_QUERY_COPY_MAX_STORE_OFFSET - extra) / stride;

   return max_index + 1 < count ? (uint32_t)(max_index + 1) : count;
}

#endif
