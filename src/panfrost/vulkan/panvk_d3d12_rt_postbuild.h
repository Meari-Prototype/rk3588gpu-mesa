/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

/* 构建后信息的拷贝计划：一项构建后信息换成"源堆缓冲里的偏移 → 目的缓冲里的
 * 偏移"的一到两段拷贝，或一段填 0。只有纯计算，不含 Vulkan 对象，录制处
 * （panvk_d3d12_rt.c）与主机单测共用同一份算式。
 *
 * 四种信息都取自加速结构头部（bvh/pan_bvh.h 的 struct pan_accel_struct_header，
 * 头部在加速结构的起点）：
 *   - 压缩后大小：compacted_size，8 字节；
 *   - 工具可视化：tools_decoded_size（偏移 104），8 字节，工具据此为解码结果分配
 *     缓冲；
 *   - 序列化：serialization_size 8 字节，随后是底层结构指针个数 8 字节
 *     （instance_count，底层结构为 0）；
 *   - 当前大小：d3d12_current_size，4 字节，目的地的高 4 字节填 0。不取 Vulkan
 *     当前大小查询读的 size：DXR 规定没有压缩过的结构报构建时的预建大小、压缩过的
 *     报压缩后大小（"If the acceleration structure hasn't had a compaction operation
 *     performed on it, this size is the same one reported by
 *     GetRaytracingAccelerationStructurePrebuildInfo()" [参考:
 *     ext-src/DirectX-Specs/d3d/Raytracing.md:4797]），而 size 对
 *     带 ALLOW_COMPACTION 的结构在构建后就是压缩后大小。
 *
 * 拷贝的源偏移是"加速结构在堆缓冲里的偏移 + 头部字段偏移"。vkCmdCopyBuffer2 的
 * srcOffset 是缓冲之内的偏移，不是设备地址：把加速结构的设备地址当作源偏移时，
 * 偏移远大于缓冲的大小，读到缓冲之外。
 */

#ifndef PANVK_D3D12_RT_POSTBUILD_H
#define PANVK_D3D12_RT_POSTBUILD_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* 构建后信息的四种类型：取值与 DDI 的
 * D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_TYPE 及前端中立编号
 * 相同（panvk_d3d12.h 的 struct panvk_d3d12_rt_postbuild_info）。 */
#define PANVK_D3D12_RT_POSTBUILD_INFO_COMPACTED_SIZE      0u
#define PANVK_D3D12_RT_POSTBUILD_INFO_TOOLS_VISUALIZATION 1u
#define PANVK_D3D12_RT_POSTBUILD_INFO_SERIALIZATION       2u
#define PANVK_D3D12_RT_POSTBUILD_INFO_CURRENT_SIZE        3u

/* 构建后信息读的五个头部字段的偏移。panvk_d3d12_rt.c 用编译期断言核对它们与
 * struct pan_accel_struct_header 的字段偏移相同。 */
#define PANVK_D3D12_RT_HEADER_COMPACTED_SIZE_OFFSET     32u
#define PANVK_D3D12_RT_HEADER_SERIALIZATION_SIZE_OFFSET 40u
#define PANVK_D3D12_RT_HEADER_INSTANCE_COUNT_OFFSET     88u
#define PANVK_D3D12_RT_HEADER_CURRENT_SIZE_OFFSET       100u
#define PANVK_D3D12_RT_HEADER_TOOLS_DECODED_SIZE_OFFSET 104u

struct panvk_d3d12_rt_postbuild_region {
   /* 源堆缓冲之内的偏移。 */
   uint64_t src_offset;
   /* 目的缓冲之内的偏移。 */
   uint64_t dst_offset;
   uint64_t size;
};

struct panvk_d3d12_rt_postbuild_plan {
   /* 拷贝的段数：1 或 2。 */
   uint32_t region_count;
   struct panvk_d3d12_rt_postbuild_region regions[2];
   /* 拷贝之外在目的缓冲里填 0 的一段（目的缓冲之内的偏移与字节数，字节数为 0 时
    * 不填）：当前大小填高 4 字节。偏移是 4 的倍数，满足 vkCmdFillBuffer 的对齐。 */
   uint64_t fill_offset;
   uint64_t fill_size;
   /* 目的地从 dst_offset 起写的总字节数：8 或 16。 */
   uint64_t dst_offset;
   uint64_t dst_size;
};

/* 一项构建后信息的拷贝计划。src_as_offset 是源加速结构在它的堆缓冲里的偏移，
 * dst_offset 是目的地在目的缓冲里的偏移。类型在四种之外时回假，plan 清零。 */
static inline bool
panvk_d3d12_rt_postbuild_plan(unsigned info_type, uint64_t src_as_offset,
                              uint64_t dst_offset,
                              struct panvk_d3d12_rt_postbuild_plan *plan)
{
   memset(plan, 0, sizeof(*plan));
   plan->dst_offset = dst_offset;

   switch (info_type) {
   case PANVK_D3D12_RT_POSTBUILD_INFO_COMPACTED_SIZE:
      plan->region_count = 1;
      plan->regions[0] = (struct panvk_d3d12_rt_postbuild_region){
         .src_offset = src_as_offset + PANVK_D3D12_RT_HEADER_COMPACTED_SIZE_OFFSET,
         .dst_offset = dst_offset,
         .size = 8,
      };
      plan->dst_size = 8;
      return true;

   case PANVK_D3D12_RT_POSTBUILD_INFO_CURRENT_SIZE:
      /* 头部的 d3d12_current_size 是 32 位，拷到低 4 字节，高 4 字节填 0。 */
      plan->region_count = 1;
      plan->regions[0] = (struct panvk_d3d12_rt_postbuild_region){
         .src_offset = src_as_offset + PANVK_D3D12_RT_HEADER_CURRENT_SIZE_OFFSET,
         .dst_offset = dst_offset,
         .size = 4,
      };
      plan->fill_offset = dst_offset + 4;
      plan->fill_size = 4;
      plan->dst_size = 8;
      return true;

   case PANVK_D3D12_RT_POSTBUILD_INFO_TOOLS_VISUALIZATION:
      /* 工具可视化的解码大小：目的地只要 8 字节，不解码结构本体（解码是拷贝模式的
       * VISUALIZATION_DECODE_FOR_TOOLS 那一项）。 */
      plan->region_count = 1;
      plan->regions[0] = (struct panvk_d3d12_rt_postbuild_region){
         .src_offset = src_as_offset +
                       PANVK_D3D12_RT_HEADER_TOOLS_DECODED_SIZE_OFFSET,
         .dst_offset = dst_offset,
         .size = 8,
      };
      plan->dst_size = 8;
      return true;

   case PANVK_D3D12_RT_POSTBUILD_INFO_SERIALIZATION:
      plan->region_count = 2;
      plan->regions[0] = (struct panvk_d3d12_rt_postbuild_region){
         .src_offset = src_as_offset +
                       PANVK_D3D12_RT_HEADER_SERIALIZATION_SIZE_OFFSET,
         .dst_offset = dst_offset,
         .size = 8,
      };
      plan->regions[1] = (struct panvk_d3d12_rt_postbuild_region){
         .src_offset = src_as_offset +
                       PANVK_D3D12_RT_HEADER_INSTANCE_COUNT_OFFSET,
         .dst_offset = dst_offset + 8,
         .size = 8,
      };
      plan->dst_size = 16;
      return true;

   default:
      return false;
   }
}

/* [offset, offset + size) 是否整段落在 buffer_size 字节的缓冲之内（不回绕）。 */
static inline bool
panvk_d3d12_rt_range_fits(uint64_t offset, uint64_t size, uint64_t buffer_size)
{
   return offset <= buffer_size && size <= buffer_size - offset;
}

/* 计划的每一段源与整段目的地是否都落在各自的缓冲之内。 */
static inline bool
panvk_d3d12_rt_postbuild_plan_fits(
   const struct panvk_d3d12_rt_postbuild_plan *plan, uint64_t src_buffer_size,
   uint64_t dst_buffer_size)
{
   for (uint32_t i = 0; i < plan->region_count; i++) {
      if (!panvk_d3d12_rt_range_fits(plan->regions[i].src_offset,
                                     plan->regions[i].size, src_buffer_size))
         return false;
   }
   return panvk_d3d12_rt_range_fits(plan->dst_offset, plan->dst_size,
                                    dst_buffer_size);
}

#endif /* PANVK_D3D12_RT_POSTBUILD_H */
