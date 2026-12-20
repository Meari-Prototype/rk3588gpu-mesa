/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-CMD-RAYQ、D12-ADV-RT
 */

/* 不透明度微图的按地址构建与拷贝入口（头文件见 panvk_micromap.h）。
 *
 * 本文件不依赖架构：构建与拷贝的着色器经 device->meta 缓存，微贴图内容按
 * bvh/pan_omm.h 的地址访问，写头与清零组计数器走 device->vk 的分发表
 * （write_buffer_cp 与 cmd_fill_buffer_addr 在建设备时由按架构的加速结构一侧接上）。
 * PanVK 的 VkMicromapEXT 入口（panvk_vX_micromap.c）与 D3D12 前端共用这里的实现；
 * 前者在外面保存与恢复计算状态。
 *
 * 与 panvk_vX_acceleration_structure.c 的按地址拷贝不同，这里不另做"按地址拷贝"
 * 的小着色器：微贴图的本体由一份读源头部压缩后大小的着色器搬，源的大小不需要
 * CPU 先知道（反序列化的目标大小录制时只知对象大小）。
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与
 * 本文件无关）；其它包含它的文件同样在包含处关掉这一条。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "util/log.h"
#include "util/macros.h"
#include "util/ralloc.h"
#include "util/u_atomic.h"

#include "vk_acceleration_structure.h"
#include "vk_command_buffer.h"
#include "vk_meta.h"

#include "radix_sort/common/vk/barrier.h"

#include "panvk_device.h"
#include "panvk_macros.h"
#include "panvk_micromap.h"

#include "pan_props.h"

#include "bvh/pan_omm.h"

static const uint32_t omm_build_spv[] = {
#include "bvh/omm_build.spv.h"
};

/* 构建一遍与拷贝一遍在 vk_meta 里的 key。加速结构的 key 用 +0x42～+0x4a，光追的
 * 组与布局用 +0x4a、+0x4b（key 结构与大小不同），这里接在它们之后取 +0x4e～+0x50。 */
#define PANVK_META_KEY_OMM_BUILD \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x4e))
#define PANVK_META_KEY_OMM_COPY_LAYOUT \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x4f))
#define PANVK_META_KEY_OMM_COPY \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x50))

static void
panvk_omm_log_failure(int *count, VkCommandBuffer commandBuffer,
                      const char *field, VkResult result)
{
   if (p_atomic_inc_return(count) != 1)
      return;

   mesa_loge("panvk: the micromap command is not recorded "
             "(object=command buffer %p, field=%s, value=%d)",
             (void *)commandBuffer, field, (int)result);
}

static void
panvk_omm_set_error(VkCommandBuffer commandBuffer, VkResult result)
{
   VK_FROM_HANDLE(vk_command_buffer, cmdbuf, commandBuffer);

   vk_command_buffer_set_error(cmdbuf, result);
}

/* 构建一遍的管线与推常量布局。推常量结构见 pan_omm.h 的 pan_omm_build_args。 */
static VkResult
panvk_omm_get_build_pipeline(struct panvk_device *device, VkPipeline *pipeline)
{
   const struct vk_acceleration_structure_build_args args = {
      .subgroup_size = 16,
   };

   return vk_get_bvh_build_pipeline_spv(
      &device->vk, &device->meta, PANVK_META_KEY_OMM_BUILD, omm_build_spv,
      sizeof(omm_build_spv), sizeof(struct pan_omm_build_args), &args, 0,
      pipeline, false /* unaligned_dispatch */);
}

/* 拷贝一遍的推常量：源与目标的本体地址。 */
struct panvk_omm_copy_args {
   uint64_t src;
   uint64_t dst;
};

/* 拷贝着色器：每个调用者搬一个 32 位字。压缩后大小从源本体的头部读（反序列化时
 * 源本体在序列化头之后，头部同样在它的起点），大小以上的调用者直接返回。派发覆盖
 * 对象大小即可（对象创建时不小于构建/序列化的大小）。 */
static nir_shader *
panvk_omm_build_copy_shader(void)
{
   nir_builder b =
      nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL, "panvk-omm-copy");

   b.shader->info.workgroup_size[0] = 64;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_def *gid = nir_load_global_invocation_id(&b, 32);
   nir_def *offset = nir_imul_imm(&b, nir_channel(&b, gid, 0), 4);
   nir_def *offset64 = nir_u2u64(&b, offset);

   nir_def *src = nir_load_push_constant(
      &b, 1, 64, nir_imm_int(&b, offsetof(struct panvk_omm_copy_args, src)));
   nir_def *dst = nir_load_push_constant(
      &b, 1, 64, nir_imm_int(&b, offsetof(struct panvk_omm_copy_args, dst)));
   nir_def *size = nir_load_global(
      &b, 1, 64,
      nir_iadd(&b, src,
               nir_imm_int64(&b, offsetof(struct pan_omm_header, compacted_size))));

   nir_push_if(&b, nir_ult(&b, offset64, size));
   {
      nir_def *word = nir_load_global(&b, 1, 32, nir_iadd(&b, src, offset64));

      nir_store_global(&b, word, nir_iadd(&b, dst, offset64));
   }
   nir_pop_if(&b, NULL);

   return b.shader;
}

/* 拷贝一遍的管线与推常量布局，经 vk_meta 缓存。 */
static VkResult
panvk_omm_get_copy_pipeline(struct panvk_device *device, VkPipelineLayout *layout,
                            VkPipeline *pipeline)
{
   struct {
      enum vk_meta_object_key_type type;
   } layout_key = {.type = PANVK_META_KEY_OMM_COPY_LAYOUT};
   struct {
      enum vk_meta_object_key_type type;
   } pipeline_key = {.type = PANVK_META_KEY_OMM_COPY};
   struct vk_meta_device *meta = &device->meta;
   VkPipelineLayout cached_layout;
   VkPipeline cached_pipeline;
   VkResult result;

   cached_layout =
      vk_meta_lookup_pipeline_layout(meta, &layout_key, sizeof(layout_key));
   if (cached_layout == VK_NULL_HANDLE) {
      const VkPushConstantRange range = {
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
         .offset = 0,
         .size = sizeof(struct panvk_omm_copy_args),
      };

      result = vk_meta_get_pipeline_layout(&device->vk, meta, NULL, &range,
                                           &layout_key, sizeof(layout_key),
                                           &cached_layout);
      if (result != VK_SUCCESS)
         return result;
   }

   cached_pipeline =
      vk_meta_lookup_pipeline(meta, &pipeline_key, sizeof(pipeline_key));
   if (cached_pipeline == VK_NULL_HANDLE) {
      VkPipelineShaderStageNirCreateInfoMESA nir_info = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA,
         .nir = panvk_omm_build_copy_shader(),
      };
      const VkComputePipelineCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
         .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = &nir_info,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .pName = "main",
         },
         .layout = cached_layout,
      };

      result = vk_meta_create_compute_pipeline(&device->vk, meta, &info,
                                               &pipeline_key,
                                               sizeof(pipeline_key),
                                               &cached_pipeline);
      ralloc_free(nir_info.nir);
      if (result != VK_SUCCESS)
         return result;
   }

   *layout = cached_layout;
   *pipeline = cached_pipeline;
   return VK_SUCCESS;
}

/* 按一次计算拷贝搬一段本体：源与目标都是本体起点，着色器从源头部读压缩后大小。 */
static void
panvk_omm_copy_body(struct panvk_device *device, VkCommandBuffer commandBuffer,
                    VkDeviceAddress src, VkDeviceAddress dst,
                    uint64_t dispatch_size)
{
   static int failures;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   result = panvk_omm_get_copy_pipeline(device, &layout, &pipeline);
   if (result != VK_SUCCESS) {
      panvk_omm_log_failure(&failures, commandBuffer, "copy pipeline", result);
      panvk_omm_set_error(commandBuffer, result);
      return;
   }

   const struct panvk_omm_copy_args args = {
      .src = src,
      .dst = dst,
   };

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(args),
      &args);
   device->vk.dispatch_table.CmdDispatch(
      commandBuffer, (uint32_t)DIV_ROUND_UP(dispatch_size, 64ull * 4ull), 1, 1);
}

static void
panvk_omm_serialization_uuids(struct panvk_device *device, uint32_t driver_uuid[4],
                              uint32_t compat_uuid[4])
{
   STATIC_ASSERT(VK_UUID_SIZE == sizeof(uint32_t) * 4);

   memcpy(driver_uuid, device->vk.physical->properties.driverUUID, VK_UUID_SIZE);
   pan_omm_compat_uuid(compat_uuid,
                       pan_arch(device->kmod.dev->props.gpu_id));
}

void
panvk_omm_record_build(struct panvk_device *device, VkCommandBuffer commandBuffer,
                       VkDeviceAddress dst, VkDeviceAddress triangle_array,
                       uint32_t triangle_stride, VkDeviceAddress data,
                       VkDeviceAddress scratch, uint32_t triangle_count,
                       const uint32_t counts[PAN_OMM_GROUP_COUNT])
{
   static int failures;
   struct pan_omm_layout layout;
   VkPipeline pipeline;
   VkPipelineLayout pipeline_layout;
   VkResult result;

   pan_omm_layout(triangle_count, counts, &layout);

   struct pan_omm_header header = {
      .magic = PAN_OMM_MAGIC,
      .triangle_count = triangle_count,
      .desc_offset = layout.desc_offset,
      .desc_size = layout.desc_size,
      .data_offset = layout.data_offset,
      .data_size = layout.data_size,
      .compacted_size = layout.compacted_size,
      .serialization_size = layout.serialization_size,
   };

   device->vk.write_buffer_cp(commandBuffer, dst, &header, sizeof(header));

   /* 组计数器清零。按地址填充自带一条计算之间的屏障，随后构建一遍的原子加与
    * 上面的头部写都排在这条屏障之前。 */
   device->vk.cmd_fill_buffer_addr(commandBuffer, scratch, layout.scratch_size, 0);

   if (triangle_count == 0)
      return;

   result = vk_get_bvh_build_pipeline_layout(
      &device->vk, &device->meta, sizeof(struct pan_omm_build_args),
      &pipeline_layout);
   if (result != VK_SUCCESS) {
      panvk_omm_log_failure(&failures, commandBuffer, "omm pipeline layout",
                            result);
      panvk_omm_set_error(commandBuffer, result);
      return;
   }

   result = panvk_omm_get_build_pipeline(device, &pipeline);
   if (result != VK_SUCCESS) {
      panvk_omm_log_failure(&failures, commandBuffer, "omm build pipeline",
                            result);
      panvk_omm_set_error(commandBuffer, result);
      return;
   }

   struct pan_omm_build_args args = {
      .triangle_array = triangle_array,
      .data_in = data,
      .dst_desc = dst + layout.desc_offset,
      .dst_data = dst + layout.data_offset,
      .counters = scratch,
      .triangle_count = triangle_count,
      .triangle_stride = triangle_stride,
   };
   uint64_t data_size;

   pan_omm_group_bases(args.group_base, counts, &data_size);
   (void)data_size;

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
      sizeof(args), &args);
   device->vk.dispatch_table.CmdDispatch(
      commandBuffer, DIV_ROUND_UP(triangle_count, 64), 1, 1);
}

void
panvk_omm_record_copy(struct panvk_device *device, VkCommandBuffer commandBuffer,
                      VkDeviceAddress src, VkDeviceAddress dst,
                      VkDeviceSize dispatch_size)
{
   /* 构建与拷贝都在计算子队列上；等源结构的写完成再读。 */
   vk_barrier_compute_w_to_compute_r(commandBuffer);
   panvk_omm_copy_body(device, commandBuffer, src, dst, dispatch_size);
}

void
panvk_omm_record_serialize(struct panvk_device *device,
                           VkCommandBuffer commandBuffer, VkDeviceAddress src,
                           VkDeviceAddress dst, VkDeviceSize dispatch_size)
{
   struct pan_omm_serialization_header header;
   uint32_t driver_uuid[4], compat_uuid[4];

   vk_barrier_compute_w_to_compute_r(commandBuffer);

   /* 序列化头：两段 UUID，按主机数据写进目的地址，之后接本体。 */
   panvk_omm_serialization_uuids(device, driver_uuid, compat_uuid);
   memcpy(header.driver_uuid, driver_uuid, VK_UUID_SIZE);
   memcpy(header.compat_uuid, compat_uuid, VK_UUID_SIZE);

   device->vk.write_buffer_cp(commandBuffer, dst, &header, sizeof(header));

   panvk_omm_copy_body(device, commandBuffer, src,
                       dst + PAN_OMM_SERIALIZATION_HEADER_SIZE, dispatch_size);
}

void
panvk_omm_record_deserialize(struct panvk_device *device,
                             VkCommandBuffer commandBuffer,
                             VkDeviceAddress src, VkDeviceAddress dst,
                             VkDeviceSize dispatch_size)
{
   /* 源是应用给的序列化缓冲；本体从序列化头之后开始。 */
   vk_barrier_compute_w_to_compute_r(commandBuffer);
   panvk_omm_copy_body(device, commandBuffer,
                       src + PAN_OMM_SERIALIZATION_HEADER_SIZE, dst,
                       dispatch_size);
}
