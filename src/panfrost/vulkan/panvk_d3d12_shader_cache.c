/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-CACH
 *
 * D12 着色器缓存与管线库共用的序列化接口（PanVK 一侧）。字节格式只有一个来源：
 * Vulkan 运行时的着色器序列化，
 *
 *   头   vk_shader_bin_header（魔数 MesaVkShaderBin、driverID、
 *         shaderBinaryUUID、版本、长度、SHA1，80 字节）
 *   后   PanVK 的阶段号、编译环境与各变体（panvk_vX_shader.c 的
 *        panvk_shader_serialize）
 *
 * 本文件只把运行时的两个入口包成 D3D12 前端能调用的两个函数，不自己定义字节：
 *
 *   - 序列化经 vk_common_GetShaderBinaryDataEXT，与应用的
 *     vkGetShaderBinaryDataEXT 是同一条路径，运行时的头与 SHA1 随之写出。
 *   - 读回经 vk_common_CreateShadersEXT 的 VK_SHADER_CODE_TYPE_BINARY_EXT 一路，
 *     与应用的 vkCreateShadersEXT 是同一条路径；运行时的头、SHA1、长度与编译
 *     环境都由运行时在往下读之前核对，本侧不再重复。
 *
 * 失败不打印：调用方按未命中处理（缓存查不到、库条目不能用），原因由调用方按
 * 自己的对象与字段写一次。
 *
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的
 * d3d12_panvk_dev_shader 一份静态库，与 panvk_d3d12_shader.c 同取 PAN_ARCH=10：
 * 这里读 struct panvk_shader 的 vk 成员，那个头不定义 PAN_ARCH 即报错）。
 * Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 *
 * 函数声明与每个入口的返回值含义在 panvk_d3d12.h 的着色器缓存一节（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/），字节格式与命中、失败的处理在模块文档
 * rk3588gpu-win/docs/d3d12/cache/shader-cache/。
 */

#include <stddef.h>
#include <stdint.h>

#include "util/blob.h"
#include "util/macros.h"

#include "vk_common_entrypoints.h"
#include "vk_device.h"
#include "vk_shader.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_shader.h"

#ifdef PAN_WDDM

VkResult
panvk_d3d12_shader_serialize(struct panvk_device *device,
                             struct panvk_shader *shader, struct blob *out)
{
   if (device == NULL || shader == NULL || out == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   const VkDevice handle = panvk_device_to_handle(device);
   const VkShaderEXT shader_handle = vk_shader_to_handle(&shader->vk);

   /* 两步取值，与 vkGetShaderBinaryDataEXT 的约定相同：先传空指针取长度，再按
    * 这个长度取值。着色器对象建好之后不再改，正常情况下两次报的长度相同；仍按
    * 第二次报回的实际长度收尾，见下面。 */
   size_t size = 0;
   VkResult result =
      vk_common_GetShaderBinaryDataEXT(handle, shader_handle, &size, NULL);
   if (result != VK_SUCCESS)
      return result;

   /* 运行时的头本身就有 80 字节：长度为 0 不是合法的序列化结果。 */
   if (size == 0)
      return VK_ERROR_INITIALIZATION_FAILED;

   /* 只量长度的定长 blob（blob_init_fixed(buf, NULL, size) 的用法）没有地方可写：
    * 在 reserve 之前拒绝，out 的长度因此不动。可增长的 blob 此时数据指针也是空，
    * 由 reserve 在下面分配，不算这一种。 */
   if (out->fixed_allocation && out->data == NULL)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   /* 定长的 blob 放不下时 reserve 返回 -1 并置 out_of_memory，长度同样不动。 */
   const intptr_t offset = blob_reserve_bytes(out, size);
   if (offset < 0)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   result = vk_common_GetShaderBinaryDataEXT(handle, shader_handle, &size,
                                             out->data + offset);
   if (result != VK_SUCCESS) {
      /* 没有写满：把刚留出的那一段收回，调用方看到的长度与进来时相同。 */
      out->size = (size_t)offset;
      return result;
   }

   /* 第二次调用把 size 改写成实际写入的长度：与上面留出的长度不一致时（例如
    * 两次之间着色器换了二进制）按实际长度收尾。多留的尾巴收回去，blob 的长度与
    * 序列化结果里记的长度一致，不留未初始化的字节。 */
   if (size != (size_t)(out->size - (size_t)offset))
      out->size = (size_t)offset + size;

   return VK_SUCCESS;
}

VkResult
panvk_d3d12_shader_deserialize(struct panvk_device *device, const void *data,
                               size_t size, struct panvk_shader **out_shader)
{
   if (out_shader != NULL)
      *out_shader = NULL;

   if (device == NULL || data == NULL || size == 0 || out_shader == NULL)
      return VK_ERROR_INITIALIZATION_FAILED;

   /* 阶段号与编译环境都在码流里：vk_shader.c 的 vk_shader_deserialize 只按码流
    * 建对象，创建结构里的 stage 与其余字段不参与，因此只填二进制那几项。 */
   const VkShaderCreateInfoEXT info = {
      .sType = VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT,
      .codeType = VK_SHADER_CODE_TYPE_BINARY_EXT,
      .codeSize = size,
      .pCode = data,
   };
   VkShaderEXT shader_handle = VK_NULL_HANDLE;
   VkResult result = vk_common_CreateShadersEXT(
      panvk_device_to_handle(device), 1, &info, NULL, &shader_handle);
   if (result != VK_SUCCESS)
      return result;

   /* 运行时保证每个元素都写成句柄或空；这一路只有一个元素，空即失败。 */
   if (shader_handle == VK_NULL_HANDLE)
      return VK_ERROR_INITIALIZATION_FAILED;

   *out_shader =
      container_of(vk_shader_from_handle(shader_handle), struct panvk_shader,
                   vk);
   return VK_SUCCESS;
}

#endif /* PAN_WDDM */
