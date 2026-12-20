/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-BIND-HTAB、D12-PVK-API
 *
 * 为着色器可见堆建不经描述符池的描述符集，并把四套集合绑进命令缓冲、把根参数
 * 写进推常量区。集合的 pool 为空；descs.dev 与 descs.host 指向调用方给出的
 * GPU 地址与 CPU 映射；desc_count 是调用方给出的个数。绑定入口按阶段把集合
 * 指针存进计算、图形或光追描述符状态。资源表按 descs.dev 与 desc_count 生成。
 * 本文件不改 PanVK 已有的绑定函数，也不分配描述符内存。
 *
 * 本文件只被 D3D12 驱动编译，编进带 -DPAN_ARCH=10 的那份静态库
 * （src/panfrost/d3d12/meson.build 的 d3d12_panvk_dev_shader）。
 * struct panvk_descriptor_set 的字段不随架构变化。假 kmod 设备与开发板都是
 * v10，因此只编一次。读命令缓冲的入口另核运行中的架构：不是 v10 时返回假，
 * 因为命令缓冲的布局按这份编译结果读取。
 *
 * 函数声明在 panvk_d3d12.h。字段与调用约定见模块文档
 * rk3588gpu-win/docs/d3d12/binding/heap-tables/。
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/log.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_descriptor_set_layout.h"

#include "panvk_d3d12.h"

#include "panvk_descriptor_set.h"
#include "panvk_descriptor_set_layout.h"
#include "panvk_device.h"

#include "model/pan_model.h"

/* 这个头在本编译单元里会报未使用的静态函数，以及不带说明的 static_assert。
 * 诊断在头文件里。包含期间忽略这两类诊断，不改那个头。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wc23-extensions"
#include "csf/panvk_cmd_buffer.h"
#pragma clang diagnostic pop

#ifdef PAN_WDDM

/* 推常量区的字节数，与命令缓冲里的 MAX_PUSH_CONSTANTS_SIZE 相同。 */
#define PANVK_D3D12_PUSH_ROOT_BYTES 256u

static_assert(MAX_PUSH_CONSTANTS_SIZE == PANVK_D3D12_PUSH_ROOT_BYTES,
              "push root limit follows the command buffer");

/* 同一种拒绝只写第一次，之后只计数。 */
enum panvk_d3d12_bind_log {
   PANVK_D3D12_BIND_LOG_CREATE_PARAMS,
   PANVK_D3D12_BIND_LOG_CREATE_GPU,
   PANVK_D3D12_BIND_LOG_CREATE_HOST,
   PANVK_D3D12_BIND_LOG_CREATE_COUNT,
   PANVK_D3D12_BIND_LOG_CREATE_DYN,
   PANVK_D3D12_BIND_LOG_CREATE_ALLOC,
   PANVK_D3D12_BIND_LOG_DESTROY_POOL,
   PANVK_D3D12_BIND_LOG_BIND_PARAMS,
   PANVK_D3D12_BIND_LOG_BIND_STAGE,
   PANVK_D3D12_BIND_LOG_BIND_DYN,
   PANVK_D3D12_BIND_LOG_BIND_DISPATCH,
   PANVK_D3D12_BIND_LOG_PUSH_PARAMS,
   PANVK_D3D12_BIND_LOG_PUSH_STAGE,
   PANVK_D3D12_BIND_LOG_PUSH_SIZE,
   PANVK_D3D12_BIND_LOG_PUSH_DISPATCH,
   PANVK_D3D12_BIND_LOG_QUERY,
   PANVK_D3D12_BIND_LOG_READBACK_PARAMS,
   PANVK_D3D12_BIND_LOG_READBACK_ARCH,
   PANVK_D3D12_BIND_LOG_COUNT,
};

static uint32_t panvk_d3d12_bind_logs[PANVK_D3D12_BIND_LOG_COUNT];

static bool
panvk_d3d12_bind_log_once(enum panvk_d3d12_bind_log reason)
{
   return p_atomic_inc_return(&panvk_d3d12_bind_logs[reason]) == 1;
}

static const char *
panvk_d3d12_bind_ptr(const void *ptr)
{
   return ptr == NULL ? "NULL" : "valid";
}

VkResult
panvk_d3d12_internal_heap_set_create(struct panvk_device *device,
                                     VkDescriptorSetLayout layout_handle,
                                     uint64_t gpu_address, void *host_address,
                                     uint32_t desc_count, VkDescriptorSet *out)
{
   if (device == NULL || layout_handle == VK_NULL_HANDLE || out == NULL) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_CREATE_PARAMS))
         mesa_loge("panvk_d3d12: heap set create rejected: device is %s, "
                   "layout is %s, out is %s; the call needs non-null objects",
                   panvk_d3d12_bind_ptr(device),
                   layout_handle == VK_NULL_HANDLE ? "NULL" : "valid",
                   panvk_d3d12_bind_ptr(out));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 地址是描述符数组的起点。0 没有对应的 GPU 内存或映射；不对齐时资源表的
    * 地址不是描述符大小的倍数。 */
   if (gpu_address == 0 ||
       (gpu_address % PANVK_DESCRIPTOR_SIZE) != 0) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_CREATE_GPU))
         mesa_loge("panvk_d3d12: heap set create rejected: gpu_address "
                   "0x%llx is not a non-zero multiple of %u",
                   (unsigned long long)gpu_address, PANVK_DESCRIPTOR_SIZE);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (host_address == NULL ||
       ((uintptr_t)host_address % PANVK_DESCRIPTOR_SIZE) != 0) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_CREATE_HOST))
         mesa_loge("panvk_d3d12: heap set create rejected: host_address %p "
                   "is not a non-zero multiple of %u",
                   host_address, PANVK_DESCRIPTOR_SIZE);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   VK_FROM_HANDLE(panvk_descriptor_set_layout, layout, layout_handle);

   if (desc_count == 0 || desc_count > layout->desc_count) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_CREATE_COUNT))
         mesa_loge("panvk_d3d12: heap set create rejected: desc_count %u, "
                   "layout desc_count %u; count must be 1..layout desc_count",
                   desc_count, layout->desc_count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 动态缓冲的设备地址放在 dyn_bufs 里，不在 descs 指向的数组里。命令缓冲
    * 在着色器使用动态缓冲时读这个数组。外部集合不填它，因此不接受这种布局。 */
   if (layout->dyn_buf_count != 0) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_CREATE_DYN))
         mesa_loge("panvk_d3d12: heap set create rejected: layout %p "
                   "dyn_buf_count %u; an external set does not fill dyn_bufs",
                   (void *)layout, layout->dyn_buf_count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   struct panvk_descriptor_set *set =
      vk_zalloc(&device->vk.alloc, sizeof(*set), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (set == NULL) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_CREATE_ALLOC))
         mesa_loge("panvk_d3d12: heap set create failed: host allocation of "
                   "%u bytes returned NULL",
                   (unsigned)sizeof(*set));
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   vk_object_base_init(&device->vk, &set->base, VK_OBJECT_TYPE_DESCRIPTOR_SET);
   vk_descriptor_set_layout_ref(&layout->vk);
   set->pool = NULL;
   set->layout = layout;
   set->descs.dev = gpu_address;
   set->descs.host = host_address;
   set->descs.dirty_min = SIZE_MAX;
   set->descs.dirty_max = 0;
   set->desc_count = desc_count;
   *out = panvk_descriptor_set_to_handle(set);
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_heap_set_destroy(struct panvk_device *device,
                                      VkDescriptorSet set_handle)
{
   if (device == NULL || set_handle == VK_NULL_HANDLE)
      return;

   VK_FROM_HANDLE(panvk_descriptor_set, set, set_handle);

   /* 描述符池里的集合嵌在池的数组里，不能按单独分配的对象释放。 */
   if (set->pool != NULL) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_DESTROY_POOL))
         mesa_loge("panvk_d3d12: heap set destroy rejected: set %p pool %p; "
                   "only a set with a null pool is freed here",
                   (void *)set, (void *)set->pool);
      return;
   }

   if (set->layout != NULL) {
      struct panvk_descriptor_set_layout *set_layout =
         (struct panvk_descriptor_set_layout *)set->layout;

      vk_descriptor_set_layout_unref(&device->vk, &set_layout->vk);
   }

   vk_object_base_finish(&set->base);
   vk_free(&device->vk.alloc, set);
}

bool
panvk_d3d12_internal_heap_set_query(VkDescriptorSet set_handle,
                                    struct panvk_d3d12_heap_set_info *out)
{
   if (set_handle == VK_NULL_HANDLE || out == NULL) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_QUERY))
         mesa_loge("panvk_d3d12: heap set query rejected: set is %s, out is %s",
                   set_handle == VK_NULL_HANDLE ? "NULL" : "valid",
                   panvk_d3d12_bind_ptr(out));
      return false;
   }

   VK_FROM_HANDLE(panvk_descriptor_set, set, set_handle);
   *out = (struct panvk_d3d12_heap_set_info){
      .gpu_address = set->descs.dev,
      .host_address = set->descs.host,
      .desc_count = set->desc_count,
      .layout = panvk_descriptor_set_layout_to_handle(
         (struct panvk_descriptor_set_layout *)set->layout),
      .pool_is_null = set->pool == NULL,
      .dirty_min = set->descs.dirty_min,
      .dirty_max = set->descs.dirty_max,
   };
   return true;
}

static bool
panvk_d3d12_bind_sets_dynamic(const VkDescriptorSet sets[4])
{
   for (uint32_t i = 0; i < 4; i++) {
      if (sets[i] == VK_NULL_HANDLE)
         continue;

      VK_FROM_HANDLE(panvk_descriptor_set, set, sets[i]);
      if (set->layout != NULL && set->layout->dyn_buf_count != 0) {
         if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_BIND_DYN))
            mesa_loge("panvk_d3d12: bind heap sets rejected: set %u %p "
                      "layout dyn_buf_count %u; dynamic offsets are not passed",
                      i, (void *)set, set->layout->dyn_buf_count);
         return true;
      }
   }

   return false;
}

VkResult
panvk_d3d12_internal_cmd_bind_heap_sets(struct panvk_device *device,
                                        VkCommandBuffer cmdbuf,
                                        VkShaderStageFlags stages,
                                        const VkDescriptorSet sets[4])
{
   if (device == NULL || cmdbuf == VK_NULL_HANDLE || sets == NULL) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_BIND_PARAMS))
         mesa_loge("panvk_d3d12: bind heap sets rejected: device is %s, "
                   "command buffer is %s, sets is %s",
                   panvk_d3d12_bind_ptr(device),
                   cmdbuf == VK_NULL_HANDLE ? "NULL" : "valid",
                   panvk_d3d12_bind_ptr(sets));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 计算、图形与光追三个绑定点共用这一个入口：PanVK 的分发表按 stageFlags 把
    * 集合分别写进计算、图形或光追描述符状态，其余取值（含两类同时置位）没有对应
    * 的绑定点，拒绝。图形一侧接受两个取值：五个图形阶段的 0x1f（顶点管线的前端
    * 一直传这个值），以及再加任务与网格两位的 0xdf（网格管线，描述符集对这两
    * 段也要可见）。五段加任务一位的 0x5f 与只含任务或网格一位的 0x40、0x80
    * 都没有对应的绑定点，同样拒绝。光追一侧接受六个光追阶段之或的 0x3f00
    * （D3D12 的光追用计算根参数，集合落到 VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR
    * 一组，见 panvk_d3d12.h 的光追管线一节）：PanVK 的绑定入口按这些位写进
    * state.rt，只含其中几个阶段的取值同样没有对应的绑定点，拒绝。 */
   const VkShaderStageFlags graphics_mesh_stages =
      VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_TASK_BIT_EXT |
      VK_SHADER_STAGE_MESH_BIT_EXT;

   if (stages != VK_SHADER_STAGE_COMPUTE_BIT &&
       stages != VK_SHADER_STAGE_ALL_GRAPHICS &&
       stages != graphics_mesh_stages && stages != PANVK_D3D12_RT_STAGE_FLAGS) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_BIND_STAGE))
         mesa_loge("panvk_d3d12: bind heap sets rejected: stage flags 0x%x; "
                   "only VK_SHADER_STAGE_COMPUTE_BIT (0x%x), "
                   "VK_SHADER_STAGE_ALL_GRAPHICS (0x%x), the graphics stages "
                   "with task and mesh (0x%x) or the six ray tracing stages "
                   "(0x%x) is accepted",
                   (unsigned)stages, (unsigned)VK_SHADER_STAGE_COMPUTE_BIT,
                   (unsigned)VK_SHADER_STAGE_ALL_GRAPHICS,
                   (unsigned)graphics_mesh_stages,
                   (unsigned)PANVK_D3D12_RT_STAGE_FLAGS);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (panvk_d3d12_bind_sets_dynamic(sets))
      return VK_ERROR_INITIALIZATION_FAILED;

   if (device->vk.dispatch_table.CmdBindDescriptorSets2KHR == NULL) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_BIND_DISPATCH))
         mesa_loge("panvk_d3d12: bind heap sets rejected: "
                   "CmdBindDescriptorSets2KHR on device %p is NULL",
                   (void *)device);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkBindDescriptorSetsInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO_KHR,
      .stageFlags = stages,
      .layout = VK_NULL_HANDLE,
      .firstSet = 0,
      .descriptorSetCount = 4,
      .pDescriptorSets = sets,
      .dynamicOffsetCount = 0,
      .pDynamicOffsets = NULL,
   };

   device->vk.dispatch_table.CmdBindDescriptorSets2KHR(cmdbuf, &info);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_push_root(struct panvk_device *device,
                                   VkCommandBuffer cmdbuf,
                                   VkShaderStageFlags stages, const void *data,
                                   uint32_t size)
{
   if (device == NULL || cmdbuf == VK_NULL_HANDLE ||
       (size > 0 && data == NULL)) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_PUSH_PARAMS))
         mesa_loge("panvk_d3d12: push root rejected: device is %s, "
                   "command buffer is %s, data is %s, size %u",
                   panvk_d3d12_bind_ptr(device),
                   cmdbuf == VK_NULL_HANDLE ? "NULL" : "valid",
                   panvk_d3d12_bind_ptr(data), size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 推常量区计算、图形与光追三组共用，三个绑定点都从这里写；其余取值拒绝。图形
    * 一侧接受两个取值：五个图形阶段的 0x1f（顶点管线的前端一直传这个值），以及
    * 再加任务与网格两位的 0xdf（网格管线，推送常量对这两段也要可见）。五段加任
    * 务一位的 0x5f 与只含任务或网格一位的 0x40、0x80 都没有对应的绑定点，同样
    * 拒绝。光追一侧接受六个光追阶段之或的 0x3f00（光追根签名同样是计算根参数）。 */
   const VkShaderStageFlags graphics_mesh_stages =
      VK_SHADER_STAGE_ALL_GRAPHICS | VK_SHADER_STAGE_TASK_BIT_EXT |
      VK_SHADER_STAGE_MESH_BIT_EXT;

   if (stages != VK_SHADER_STAGE_COMPUTE_BIT &&
       stages != VK_SHADER_STAGE_ALL_GRAPHICS &&
       stages != graphics_mesh_stages && stages != PANVK_D3D12_RT_STAGE_FLAGS) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_PUSH_STAGE))
         mesa_loge("panvk_d3d12: push root rejected: stage flags 0x%x; "
                   "only VK_SHADER_STAGE_COMPUTE_BIT (0x%x), "
                   "VK_SHADER_STAGE_ALL_GRAPHICS (0x%x), the graphics stages "
                   "with task and mesh (0x%x) or the six ray tracing stages "
                   "(0x%x) is accepted",
                   (unsigned)stages, (unsigned)VK_SHADER_STAGE_COMPUTE_BIT,
                   (unsigned)VK_SHADER_STAGE_ALL_GRAPHICS,
                   (unsigned)graphics_mesh_stages,
                   (unsigned)PANVK_D3D12_RT_STAGE_FLAGS);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (size > PANVK_D3D12_PUSH_ROOT_BYTES || (size % 4u) != 0) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_PUSH_SIZE))
         mesa_loge("panvk_d3d12: push root rejected: size %u; size must be a "
                   "multiple of 4 and at most %u",
                   size, PANVK_D3D12_PUSH_ROOT_BYTES);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (size == 0)
      return VK_SUCCESS;

   if (device->vk.dispatch_table.CmdPushConstants2KHR == NULL) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_PUSH_DISPATCH))
         mesa_loge("panvk_d3d12: push root rejected: "
                   "CmdPushConstants2KHR on device %p is NULL",
                   (void *)device);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkPushConstantsInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO_KHR,
      .layout = VK_NULL_HANDLE,
      .stageFlags = stages,
      .offset = 0,
      .size = size,
      .pValues = data,
   };

   device->vk.dispatch_table.CmdPushConstants2KHR(cmdbuf, &info);
   return VK_SUCCESS;
}

/* 三个读回入口共用的参数与架构核对。通过时交出命令缓冲，否则写原因交回空。 */
static struct panvk_cmd_buffer *
panvk_d3d12_bind_readback_prepare(struct panvk_device *device,
                                  VkCommandBuffer cmdbuf,
                                  const VkDescriptorSet *out_sets,
                                  const void *out_push, uint32_t push_bytes)
{
   if (device == NULL || device->vk.physical == NULL ||
       cmdbuf == VK_NULL_HANDLE || out_sets == NULL ||
       (push_bytes > 0 && out_push == NULL) ||
       push_bytes > PANVK_D3D12_PUSH_ROOT_BYTES) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_READBACK_PARAMS))
         mesa_loge("panvk_d3d12: command buffer binding readback rejected: "
                   "device is %s, physical device is %s, command buffer is %s, "
                   "out_sets is %s, out_push is %s, push_bytes %u",
                   panvk_d3d12_bind_ptr(device),
                   device == NULL ? "NULL"
                                  : panvk_d3d12_bind_ptr(device->vk.physical),
                   cmdbuf == VK_NULL_HANDLE ? "NULL" : "valid",
                   panvk_d3d12_bind_ptr(out_sets),
                   panvk_d3d12_bind_ptr(out_push), push_bytes);
      return NULL;
   }

   struct panvk_physical_device *pdev =
      to_panvk_physical_device(device->vk.physical);
   unsigned arch = 0;

   if (pdev->kmod.dev != NULL)
      arch = pan_arch(pdev->kmod.dev->props.gpu_id);

   /* 命令缓冲的字段布局随架构的编译结果变化。这份文件按 v10 编译。 */
   if (arch != 10) {
      if (panvk_d3d12_bind_log_once(PANVK_D3D12_BIND_LOG_READBACK_ARCH))
         mesa_loge("panvk_d3d12: command buffer binding readback rejected: "
                   "gpu_id 0x%x is arch %u; this file reads the v10 command "
                   "buffer",
                   pdev->kmod.dev == NULL ? 0 : pdev->kmod.dev->props.gpu_id,
                   arch);
      return NULL;
   }

   VK_FROM_HANDLE(panvk_cmd_buffer, cmd, cmdbuf);
   return cmd;
}

/* 按一份描述符状态读四套集合，再抄推常量区的前 push_bytes 字节。推常量区
 * 计算、图形与光追三组共用，三个读回入口读到的是同一块。 */
static void
panvk_d3d12_bind_readback_state(struct panvk_cmd_buffer *cmd,
                                struct panvk_descriptor_state *desc_state,
                                VkDescriptorSet out_sets[4], void *out_push,
                                uint32_t push_bytes)
{
   for (uint32_t i = 0; i < 4; i++) {
      struct panvk_descriptor_set *set =
         (struct panvk_descriptor_set *)desc_state->sets[i];

      out_sets[i] = panvk_descriptor_set_to_handle(set);
   }

   if (push_bytes > 0)
      memcpy(out_push, cmd->state.push_constants.data, push_bytes);
}

bool
panvk_d3d12_internal_cmd_compute_bindings_for_test(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   VkDescriptorSet out_sets[4], void *out_push, uint32_t push_bytes)
{
   struct panvk_cmd_buffer *cmd = panvk_d3d12_bind_readback_prepare(
      device, cmdbuf, out_sets, out_push, push_bytes);

   if (cmd == NULL)
      return false;

   panvk_d3d12_bind_readback_state(cmd, &cmd->state.compute.desc_state,
                                   out_sets, out_push, push_bytes);
   return true;
}

bool
panvk_d3d12_internal_cmd_gfx_bindings_for_test(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   VkDescriptorSet out_sets[4], void *out_push, uint32_t push_bytes)
{
   struct panvk_cmd_buffer *cmd = panvk_d3d12_bind_readback_prepare(
      device, cmdbuf, out_sets, out_push, push_bytes);

   if (cmd == NULL)
      return false;

   panvk_d3d12_bind_readback_state(cmd, &cmd->state.gfx.desc_state, out_sets,
                                   out_push, push_bytes);
   return true;
}

bool
panvk_d3d12_internal_cmd_rt_bindings_for_test(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   VkDescriptorSet out_sets[4], void *out_push, uint32_t push_bytes)
{
   struct panvk_cmd_buffer *cmd = panvk_d3d12_bind_readback_prepare(
      device, cmdbuf, out_sets, out_push, push_bytes);

   if (cmd == NULL)
      return false;

   panvk_d3d12_bind_readback_state(cmd, &cmd->state.rt.desc_state, out_sets,
                                   out_push, push_bytes);
   return true;
}

#endif /* PAN_WDDM */
