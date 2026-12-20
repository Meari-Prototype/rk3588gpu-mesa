/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * rk3588gpu-win：描述符池容量与资源表条目的纯计算。
 * 不接触设备、堆或命令缓冲，主机单测可以直接使用开发板参数核对。
 */
// 文档：VK-CMD-GFX

#ifndef PANVK_DESCRIPTOR_CALC_H
#define PANVK_DESCRIPTOR_CALC_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

struct panvk_descriptor_pool_capacity {
   uint64_t desc_count;
   uint64_t size;
};

/* 累加 count * stride，乘法与加法都按 64 位检查；失败时不改原值。 */
static inline bool
panvk_descriptor_pool_add(uint64_t *desc_count, uint64_t count,
                          uint32_t stride)
{
   if (stride && count > (UINT64_MAX - *desc_count) / stride)
      return false;

   *desc_count += count * stride;
   return true;
}

/*
 * 计算描述符池需要的槽数与字节数。动态描述符不占统一描述符堆；组合图像
 * 采样器使用调用方给出的最大 stride，其余类型保持布局中的一个槽。
 * 保留原有 dummy 规则：非动态描述符槽非零时，每个可分配的集另留一个槽；
 * 空 poolSizes 或只有动态类型时不为 dummy 扩大分配。
 */
static inline bool
panvk_descriptor_pool_calc_capacity(
   uint32_t max_sets, const VkDescriptorPoolSize *pool_sizes,
   uint32_t pool_size_count, uint32_t desc_size,
   uint32_t combined_image_sampler_stride,
   struct panvk_descriptor_pool_capacity *capacity)
{
   uint64_t desc_count = 0;

   *capacity = (struct panvk_descriptor_pool_capacity){0};

   for (uint32_t i = 0; i < pool_size_count; i++) {
      const VkDescriptorType type = pool_sizes[i].type;

      if (type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
          type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC)
         continue;

      const uint32_t stride =
         type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
            ? combined_image_sampler_stride
            : 1;

      if (!panvk_descriptor_pool_add(&desc_count,
                                     pool_sizes[i].descriptorCount, stride))
         return false;
   }

   if (desc_count &&
       !panvk_descriptor_pool_add(&desc_count, max_sets, 1))
      return false;

   if (desc_size && desc_count > UINT64_MAX / desc_size)
      return false;

   capacity->desc_count = desc_count;
   capacity->size = desc_count * desc_size;
   return true;
}

struct panvk_resource_table_entry {
   uint64_t address;
   uint64_t size;
   bool contains_descriptors;
};

enum panvk_resource_table_entry_status {
   PANVK_RESOURCE_TABLE_ENTRY_OK = 0,
   PANVK_RESOURCE_TABLE_ENTRY_MISSING_SET,
   PANVK_RESOURCE_TABLE_ENTRY_INVALID_ADDRESS,
   PANVK_RESOURCE_TABLE_ENTRY_INVALID_SIZE,
};

/*
 * 生成一个用户集的资源表条目。未使用项与合法空集都是全零条目；used NULL
 * 不是空集，必须让调用方报错，不能把它编码成 GPU 地址 0 的有效表项。
 */
static inline enum panvk_resource_table_entry_status
panvk_resource_table_entry_calc(
   bool used, bool set_present, uint64_t set_address, uint64_t set_desc_count,
   uint32_t desc_size, struct panvk_resource_table_entry *entry)
{
   *entry = (struct panvk_resource_table_entry){0};

   if (!used)
      return PANVK_RESOURCE_TABLE_ENTRY_OK;

   if (!set_present)
      return PANVK_RESOURCE_TABLE_ENTRY_MISSING_SET;

   if (!set_desc_count)
      return PANVK_RESOURCE_TABLE_ENTRY_OK;

   if (!set_address)
      return PANVK_RESOURCE_TABLE_ENTRY_INVALID_ADDRESS;

   if (!desc_size || set_desc_count > UINT64_MAX / desc_size)
      return PANVK_RESOURCE_TABLE_ENTRY_INVALID_SIZE;

   entry->address = set_address;
   entry->size = set_desc_count * desc_size;
   entry->contains_descriptors = true;
   return PANVK_RESOURCE_TABLE_ENTRY_OK;
}

#endif /* PANVK_DESCRIPTOR_CALC_H */
