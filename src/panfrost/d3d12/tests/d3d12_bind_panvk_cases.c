/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 在内部逻辑设备上核对外部描述符集。由 d3d12_panvk_device_test 在队列用例之后、
 * 拆逻辑设备之前调用。
 *
 * 覆盖：前三套绑定布局（两块堆用的三套）各建一个集合，地址是假的，个数取该
 * 布局的上限；读回的字段与 panvk_resource_table_entry_calc 的表项一致。布局
 * 为空、地址为 0、地址未按 32 字节对齐、个数为 0、个数超过上限、阶段不是计算
 * （0x20）、全部图形（0x1f）与图形五段加任务、网格两位（0xdf）之一、推常量超过
 * 256 字节或不是 4 的倍数，各拒绝一次。命令缓冲按计算阶段绑四套（第 1、3 套
 * 为空）并推 13 个双字，读回的四套指针与推常量逐字相同；再按全部图形阶段绑
 * 四套（第 3 套为空）、推 64 个双字，图形读回入口读到四套与后推的双字，计算
 * 读回入口的集合不变、推常量与图形同块同值。拆完之后建与拆的次数相等。另有
 * 一条经设备后端表建拆前三套并按两个阶段绑定、推 4 个双字。
 *
 * 硬件描述符 32 字节，与命令缓冲生成资源表时使用的描述符大小相同。
 *
 * 返回失败数，0 表示全过。
 */
// 文档：D12-PVK-DEV

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_descriptor_calc.h"
#include "panvk_device.h"

#include "panvk_d3d12.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_device.h"
#include "d3d12_panvk_layouts.h"

/* 前三套布局声明的个数：第 0 套 1,000,000，第 1 套 4080，第 2 套 1。 */
static const uint32_t set_count[3] = { 1000000u, 4080u, 1u };

static const uint64_t set_gpu[3] = {
   0x100000000ull,
   0x100010000ull,
   0x100020000ull,
};

static void *const set_host[3] = {
   (void *)(uintptr_t)0x20000000u,
   (void *)(uintptr_t)0x20001000u,
   (void *)(uintptr_t)0x20002000u,
};

static int failures;
static int created;
static int destroyed;

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static void
expect_create_fail(struct panvk_device *device, VkDescriptorSetLayout layout,
                   uint64_t gpu, void *host, uint32_t count, const char *what)
{
   VkDescriptorSet set = VK_NULL_HANDLE;
   VkResult result = panvk_d3d12_internal_heap_set_create(
      device, layout, gpu, host, count, &set);

   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && set == VK_NULL_HANDLE,
         what);
}

static VkDescriptorSet
make_set(struct panvk_device *device, VkDescriptorSetLayout layout,
         uint64_t gpu, void *host, uint32_t count)
{
   VkDescriptorSet set = VK_NULL_HANDLE;
   VkResult result = panvk_d3d12_internal_heap_set_create(
      device, layout, gpu, host, count, &set);

   if (result == VK_SUCCESS && set != VK_NULL_HANDLE)
      created++;
   else
      set = VK_NULL_HANDLE;

   return set;
}

static void
drop_set(struct panvk_device *device, VkDescriptorSet set)
{
   if (set == VK_NULL_HANDLE)
      return;

   panvk_d3d12_internal_heap_set_destroy(device, set);
   destroyed++;
}

static void
check_set(VkDescriptorSet set, VkDescriptorSetLayout layout, uint64_t gpu,
          void *host, uint32_t count, const char *fields, const char *table)
{
   struct panvk_d3d12_heap_set_info info;
   struct panvk_resource_table_entry entry;
   enum panvk_resource_table_entry_status status;
   bool queried = panvk_d3d12_internal_heap_set_query(set, &info);

   CHECK(queried && info.gpu_address == gpu && info.host_address == host &&
            info.desc_count == count && info.layout == layout &&
            info.pool_is_null && info.dirty_min == SIZE_MAX &&
            info.dirty_max == 0,
         fields);
   if (!queried)
      return;

   status = panvk_resource_table_entry_calc(
      true, true, info.gpu_address, info.desc_count, 32, &entry);
   CHECK(status == PANVK_RESOURCE_TABLE_ENTRY_OK && entry.address == gpu &&
            entry.size == (uint64_t)count * 32u && entry.contains_descriptors,
         table);
}

/* 经设备后端表建拆集合并绑定。第 2 套传入的地址按尾部描述符的地址使用，
 * 读回的 GPU 地址必须与传入的相同。绑定按计算与全部图形两个阶段各一遍，
 * 第 3 套恒为空。 */
static void
case_backend_table(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev = { 0 };
   struct panvk_d3d12_binding_layouts layouts;
   void *sets[4] = { NULL, NULL, NULL, NULL };
   int built[3] = { 0, 0, 0 };
   int layouts_live = 0;
   HRESULT hr;
   uint32_t i;

   printf("D12-BIND-HTAB: backend table\n");
   memset(&layouts, 0, sizeof(layouts));
   dev.logical_device = ldev;

   hr = backend->binding_layouts_create(&dev);
   CHECK(hr == S_OK, "backend binding layouts created");
   if (hr != S_OK)
      return;
   layouts_live = 1;
   CHECK(d3d12_panvk_layouts_get(&dev, &layouts),
         "backend layouts are visible for this device");

   {
      void *kept = (void *)(uintptr_t)0x11;

      hr = backend->heap_set_create(&dev, PANVK_D3D12_BINDING_LAYOUT_COUNT,
                                    set_gpu[0], set_host[0], 1, &kept);
      CHECK(hr != S_OK && kept == (void *)(uintptr_t)0x11,
            "backend rejects a set index beyond the four layouts");
   }
   {
      /* 第 3 套（静态采样器）随四套放开：set index 3 现在是合法的套号，入口照
       * 常建出外部集合；真正的第 3 套集合由根签名一侧建，这里只核对入口收下
       * 并交出集合。 */
      void *static_set = NULL;

      hr = backend->heap_set_create(&dev, 3, set_gpu[0], set_host[0], 1,
                                    &static_set);
      CHECK(hr == S_OK && static_set != NULL,
            "backend creates set 3 for the static samplers");
      if (hr == S_OK && static_set != NULL)
         backend->heap_set_destroy(&dev, static_set);
   }
   {
      void *extra = (void *)(uintptr_t)0x22;

      hr = backend->heap_set_create(&dev, 2, set_gpu[2], set_host[2], 2,
                                    &extra);
      CHECK(hr != S_OK && extra == (void *)(uintptr_t)0x22,
            "backend rejects an auxiliary set whose count is 2");
      if (hr == S_OK && extra != NULL && extra != (void *)(uintptr_t)0x22)
         backend->heap_set_destroy(&dev, extra);
   }

   hr = backend->heap_set_create(&dev, 0, set_gpu[0], set_host[0], 4, &sets[0]);
   CHECK(hr == S_OK && sets[0] != NULL, "backend created set 0");
   built[0] = hr == S_OK && sets[0] != NULL;
   hr = backend->heap_set_create(&dev, 1, set_gpu[1], set_host[1], 2, &sets[1]);
   CHECK(hr == S_OK && sets[1] != NULL, "backend created set 1");
   built[1] = hr == S_OK && sets[1] != NULL;
   hr = backend->heap_set_create(&dev, 2, set_gpu[2], set_host[2], 1, &sets[2]);
   CHECK(hr == S_OK && sets[2] != NULL,
         "backend created set 2 at the tail descriptor address");
   built[2] = hr == S_OK && sets[2] != NULL;

   if (built[0] && built[1] && built[2]) {
      static const uint32_t counts[3] = { 4u, 2u, 1u };
      const VkDevice device = panvk_device_to_handle(ldev);
      const VkCommandPoolCreateInfo pool_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
         .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
      };
      const VkCommandBufferBeginInfo begin_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      };
      VkCommandBufferAllocateInfo alloc_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };
      VkCommandPool pool = VK_NULL_HANDLE;
      VkCommandBuffer cmd = VK_NULL_HANDLE;
      uint32_t push[4] = { 0x11u, 0x22u, 0x33u, 0x44u };
      VkResult result;

      for (i = 0; i < 3; i++) {
         struct panvk_d3d12_heap_set_info info;
         bool queried = panvk_d3d12_internal_heap_set_query(
            (VkDescriptorSet)sets[i], &info);

         CHECK(queried && info.gpu_address == set_gpu[i] &&
                  info.host_address == set_host[i] &&
                  info.desc_count == counts[i] &&
                  info.layout == layouts.set_layouts[i] && info.pool_is_null,
               i == 2 ? "set 2 keeps the tail descriptor address"
                      : "backend set fields match the address passed in");
      }

      hr = backend->cmd->cmd_bind_heap_sets(
         &dev, NULL, (uint32_t)VK_SHADER_STAGE_COMPUTE_BIT, sets);
      CHECK(hr != S_OK, "backend bind rejects a null command buffer");

      result = ldev->vk.dispatch_table.CreateCommandPool(device, &pool_info,
                                                         NULL, &pool);
      CHECK(result == VK_SUCCESS && pool != VK_NULL_HANDLE,
            "command pool created for the backend bind");
      if (result == VK_SUCCESS && pool != VK_NULL_HANDLE) {
         alloc_info.commandPool = pool;
         result = ldev->vk.dispatch_table.AllocateCommandBuffers(
            device, &alloc_info, &cmd);
         CHECK(result == VK_SUCCESS && cmd != VK_NULL_HANDLE,
               "command buffer allocated for the backend bind");
         if (result == VK_SUCCESS && cmd != VK_NULL_HANDLE) {
            result = ldev->vk.dispatch_table.BeginCommandBuffer(cmd,
                                                                &begin_info);
            CHECK(result == VK_SUCCESS,
                  "backend bind command buffer recording started");
            if (result == VK_SUCCESS) {
               VkDescriptorSet got[4] = {
                  VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                  VK_NULL_HANDLE,
               };
               VkDescriptorSet got_gfx[4] = {
                  VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                  VK_NULL_HANDLE,
               };
               uint32_t got_push[4];
               bool read;

               hr = backend->cmd->cmd_bind_heap_sets(
                  &dev, cmd, (uint32_t)VK_SHADER_STAGE_COMPUTE_BIT, sets);
               CHECK(hr == S_OK, "backend bound four sets for compute");
               hr = backend->cmd->cmd_push_root(
                  &dev, cmd, (uint32_t)VK_SHADER_STAGE_COMPUTE_BIT, push, 4);
               CHECK(hr == S_OK, "backend pushed 4 dwords");
               read = panvk_d3d12_internal_cmd_compute_bindings_for_test(
                  ldev, cmd, got, got_push, sizeof(got_push));
               CHECK(read, "backend bind is readable on the v10 command buffer");
               if (read) {
                  CHECK(got[0] == (VkDescriptorSet)sets[0] &&
                           got[1] == (VkDescriptorSet)sets[1] &&
                           got[2] == (VkDescriptorSet)sets[2] &&
                           got[3] == VK_NULL_HANDLE,
                        "backend bind stored the four set pointers with the "
                        "third empty");
                  CHECK(memcmp(got_push, push, sizeof(push)) == 0,
                        "backend push stored the 4 dwords");
               }

               hr = backend->cmd->cmd_bind_heap_sets(
                  &dev, cmd, (uint32_t)VK_SHADER_STAGE_ALL_GRAPHICS, sets);
               CHECK(hr == S_OK, "backend bound four sets for all graphics");
               read = panvk_d3d12_internal_cmd_gfx_bindings_for_test(
                  ldev, cmd, got_gfx, NULL, 0);
               CHECK(read, "backend graphics bind is readable");
               if (read) {
                  CHECK(got_gfx[0] == (VkDescriptorSet)sets[0] &&
                           got_gfx[1] == (VkDescriptorSet)sets[1] &&
                           got_gfx[2] == (VkDescriptorSet)sets[2] &&
                           got_gfx[3] == VK_NULL_HANDLE,
                        "backend graphics bind stored the four set pointers");
               }
               CHECK(ldev->vk.dispatch_table.EndCommandBuffer(cmd) ==
                        VK_SUCCESS,
                     "backend bind command buffer recording ended");
            }
         }
         ldev->vk.dispatch_table.DestroyCommandPool(device, pool, NULL);
      }
   }

   if (built[2])
      backend->heap_set_destroy(&dev, sets[2]);
   if (built[1])
      backend->heap_set_destroy(&dev, sets[1]);
   if (built[0])
      backend->heap_set_destroy(&dev, sets[0]);
   if (layouts_live)
      backend->binding_layouts_destroy(&dev);

   {
      void *out = (void *)(uintptr_t)0x33;

      hr = backend->heap_set_create(&dev, 0, set_gpu[0], set_host[0], 1, &out);
      CHECK(hr != S_OK && out == (void *)(uintptr_t)0x33,
            "backend rejects a set when the layouts are gone");
   }
}

int
d3d12_bind_panvk_cases(struct panvk_device *ldev)
{
   struct panvk_d3d12_binding_layouts layouts;
   const uint64_t gpu_ok = set_gpu[0];
   void *const host_ok = set_host[0];
   VkDescriptorSet sets[4] = {
      VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
   };
   VkResult result;
   bool layouts_ok;

   failures = 0;
   created = 0;
   destroyed = 0;
   memset(&layouts, 0, sizeof(layouts));

   printf("D12-BIND-HTAB: external descriptor sets\n");

   result = panvk_d3d12_internal_binding_layouts_create(ldev, &layouts);
   layouts_ok = result == VK_SUCCESS &&
                layouts.set_layouts[0] != VK_NULL_HANDLE &&
                layouts.set_layouts[1] != VK_NULL_HANDLE &&
                layouts.set_layouts[2] != VK_NULL_HANDLE &&
                layouts.set_layouts[3] != VK_NULL_HANDLE;
   CHECK(layouts_ok, "four binding layouts created");
   if (!layouts_ok)
      return failures;

   expect_create_fail(NULL, layouts.set_layouts[0], gpu_ok, host_ok, 1,
                      "heap set create rejects a null device");
   expect_create_fail(ldev, VK_NULL_HANDLE, gpu_ok, host_ok, 1,
                      "heap set create rejects a null layout");
   {
      VkResult rejected = panvk_d3d12_internal_heap_set_create(
         ldev, layouts.set_layouts[0], gpu_ok, host_ok, 1, NULL);

      CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
            "heap set create rejects a null output");
   }
   expect_create_fail(ldev, layouts.set_layouts[0], 0, host_ok, 1,
                      "heap set create rejects gpu address 0");
   expect_create_fail(ldev, layouts.set_layouts[0], gpu_ok + 16, host_ok, 1,
                      "heap set create rejects a gpu address not aligned to 32");
   expect_create_fail(ldev, layouts.set_layouts[0], gpu_ok, NULL, 1,
                      "heap set create rejects a null host address");
   expect_create_fail(ldev, layouts.set_layouts[0], gpu_ok,
                      (void *)(uintptr_t)((uintptr_t)host_ok + 16u), 1,
                      "heap set create rejects a host address not aligned to 32");
   expect_create_fail(ldev, layouts.set_layouts[0], gpu_ok, host_ok, 0,
                      "heap set create rejects descriptor count 0");
   expect_create_fail(ldev, layouts.set_layouts[0], gpu_ok, host_ok,
                      set_count[0] + 1,
                      "heap set create rejects a count above the heap layout");
   expect_create_fail(ldev, layouts.set_layouts[1], set_gpu[1], set_host[1],
                      set_count[1] + 1,
                      "heap set create rejects a count above the sampler layout");
   expect_create_fail(ldev, layouts.set_layouts[2], set_gpu[2], set_host[2],
                      set_count[2] + 1,
                      "heap set create rejects a count above the aux layout");

   for (uint32_t i = 0; i < 3; i++)
      sets[i] = make_set(ldev, layouts.set_layouts[i], set_gpu[i], set_host[i],
                         set_count[i]);

   CHECK(sets[0] != VK_NULL_HANDLE, "set 0 created at the layout maximum");
   CHECK(sets[1] != VK_NULL_HANDLE, "set 1 created at the layout maximum");
   CHECK(sets[2] != VK_NULL_HANDLE, "set 2 created at the layout maximum");
   check_set(sets[0], layouts.set_layouts[0], set_gpu[0], set_host[0],
             set_count[0], "set 0 fields match the fake address and layout",
             "set 0 resource table entry matches address and 32-byte size");
   check_set(sets[1], layouts.set_layouts[1], set_gpu[1], set_host[1],
             set_count[1], "set 1 fields match the fake address and layout",
             "set 1 resource table entry matches address and 32-byte size");
   check_set(sets[2], layouts.set_layouts[2], set_gpu[2], set_host[2],
             set_count[2], "set 2 fields match the fake address and layout",
             "set 2 resource table entry matches address and 32-byte size");
   {
      struct panvk_resource_table_entry missing;

      CHECK(panvk_resource_table_entry_calc(true, false, 0, 0, 32, &missing) ==
               PANVK_RESOURCE_TABLE_ENTRY_MISSING_SET &&
               missing.address == 0 && missing.size == 0 &&
               !missing.contains_descriptors,
            "a missing set is not encoded as a resource table entry");
   }

   {
      const VkDevice device = panvk_device_to_handle(ldev);
      const VkCommandPoolCreateInfo pool_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
         .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
      };
      const VkCommandBufferBeginInfo begin_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      };
      VkCommandBufferAllocateInfo alloc_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };
      VkCommandPool pool = VK_NULL_HANDLE;
      VkCommandBuffer cmd = VK_NULL_HANDLE;
      VkDescriptorSet bound[4];
      uint32_t push[13] = { 0 };
      uint32_t push64[64] = { 0 };
      VkResult rejected;

      rejected = panvk_d3d12_internal_cmd_bind_heap_sets(
         NULL, (VkCommandBuffer)(uintptr_t)0x8, VK_SHADER_STAGE_COMPUTE_BIT,
         sets);
      CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
            "bind rejects a null device");
      rejected = panvk_d3d12_internal_cmd_bind_heap_sets(
         ldev, VK_NULL_HANDLE, VK_SHADER_STAGE_COMPUTE_BIT, sets);
      CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
            "bind rejects a null command buffer");
      rejected = panvk_d3d12_internal_cmd_push_root(
         ldev, VK_NULL_HANDLE, VK_SHADER_STAGE_COMPUTE_BIT, push, sizeof(push));
      CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
            "push rejects a null command buffer");

      result = ldev->vk.dispatch_table.CreateCommandPool(
         device, &pool_info, NULL, &pool);
      CHECK(result == VK_SUCCESS && pool != VK_NULL_HANDLE,
            "command pool created for the bind cases");
      if (result == VK_SUCCESS && pool != VK_NULL_HANDLE) {
         alloc_info.commandPool = pool;
         result = ldev->vk.dispatch_table.AllocateCommandBuffers(
            device, &alloc_info, &cmd);
         CHECK(result == VK_SUCCESS && cmd != VK_NULL_HANDLE,
               "command buffer allocated for the bind cases");
         if (result == VK_SUCCESS && cmd != VK_NULL_HANDLE) {
            result = ldev->vk.dispatch_table.BeginCommandBuffer(cmd, &begin_info);
            CHECK(result == VK_SUCCESS, "command buffer recording started");
            if (result == VK_SUCCESS) {
               /* 阶段只收三个取值：计算（0x20）、全部图形（0x1f）与图形五段
                * 加任务、网格两位（0xdf），其余组合都拒绝。下面逐个试单个图形
                * 阶段（0x1）、部分图形阶段（0x11 是顶点加片元）与两类同时置位
                * （0x3F），绑定与推常量两个入口各一遍。 */
               rejected = panvk_d3d12_internal_cmd_bind_heap_sets(
                  ldev, cmd, VK_SHADER_STAGE_VERTEX_BIT, sets);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "bind rejects a stage other than compute or all graphics");
               rejected = panvk_d3d12_internal_cmd_bind_heap_sets(
                  ldev, cmd, (VkShaderStageFlags)0x11, sets);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "bind rejects a partial graphics stage mask 0x11");
               rejected = panvk_d3d12_internal_cmd_bind_heap_sets(
                  ldev, cmd, (VkShaderStageFlags)0x3F, sets);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "bind rejects compute and all graphics together 0x3F");
               rejected = panvk_d3d12_internal_cmd_bind_heap_sets(
                  ldev, cmd, VK_SHADER_STAGE_COMPUTE_BIT, NULL);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "bind rejects a null set array");
               rejected = panvk_d3d12_internal_cmd_push_root(
                  ldev, cmd, VK_SHADER_STAGE_VERTEX_BIT, push, 4);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "push rejects a stage other than compute or all graphics");
               rejected = panvk_d3d12_internal_cmd_push_root(
                  ldev, cmd, (VkShaderStageFlags)0x11, push, 4);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "push rejects a partial graphics stage mask 0x11");
               rejected = panvk_d3d12_internal_cmd_push_root(
                  ldev, cmd, (VkShaderStageFlags)0x3F, push, 4);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "push rejects compute and all graphics together 0x3F");
               rejected = panvk_d3d12_internal_cmd_push_root(
                  ldev, cmd, VK_SHADER_STAGE_COMPUTE_BIT, push, 260);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "push rejects 260 bytes");
               rejected = panvk_d3d12_internal_cmd_push_root(
                  ldev, cmd, VK_SHADER_STAGE_COMPUTE_BIT, push, 6);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "push rejects a size that is not a multiple of 4");
               rejected = panvk_d3d12_internal_cmd_push_root(
                  ldev, cmd, VK_SHADER_STAGE_COMPUTE_BIT, NULL, 4);
               CHECK(rejected == VK_ERROR_INITIALIZATION_FAILED,
                     "push rejects a null payload");

               /* 计算阶段：第 1、3 套为空，先推 13 个双字。 */
               bound[0] = sets[0];
               bound[1] = VK_NULL_HANDLE;
               bound[2] = sets[2];
               bound[3] = VK_NULL_HANDLE;
               for (uint32_t i = 0; i < 13; i++)
                  push[i] = 0xA0000000u + i;

               result = panvk_d3d12_internal_cmd_bind_heap_sets(
                  ldev, cmd, VK_SHADER_STAGE_COMPUTE_BIT, bound);
               CHECK(result == VK_SUCCESS,
                     "bind four sets for compute with sets 1 and 3 empty");
               result = panvk_d3d12_internal_cmd_push_root(
                  ldev, cmd, VK_SHADER_STAGE_COMPUTE_BIT, push, sizeof(push));
               CHECK(result == VK_SUCCESS, "push 13 dwords for compute");
               if (result == VK_SUCCESS) {
                  VkDescriptorSet got[4] = {
                     VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                     VK_NULL_HANDLE,
                  };
                  uint32_t got_push[13];
                  bool read =
                     panvk_d3d12_internal_cmd_compute_bindings_for_test(
                        ldev, cmd, got, got_push, sizeof(got_push));

                  CHECK(read, "v10 command buffer bindings are readable");
                  if (read) {
                     CHECK(got[0] == sets[0] && got[1] == VK_NULL_HANDLE &&
                              got[2] == sets[2] && got[3] == VK_NULL_HANDLE,
                           "compute descriptor state holds the four set "
                           "pointers with the third empty");
                     CHECK(memcmp(got_push, push, sizeof(push)) == 0,
                           "compute push constant words match");
                  }
               }

               /* 图形阶段：四套齐全、第 3 套为空，再推 64 个双字。图形绑定不
                * 进计算描述符状态；推常量区两阶段共用，两个读回入口读到的都
                * 是后推的一份。 */
               bound[1] = sets[1];
               for (uint32_t i = 0; i < 64; i++)
                  push64[i] = 0xB0000000u + i;

               result = panvk_d3d12_internal_cmd_bind_heap_sets(
                  ldev, cmd, VK_SHADER_STAGE_ALL_GRAPHICS, bound);
               CHECK(result == VK_SUCCESS,
                     "bind four sets for all graphics with set 3 empty");
               result = panvk_d3d12_internal_cmd_push_root(
                  ldev, cmd, VK_SHADER_STAGE_ALL_GRAPHICS, push64,
                  sizeof(push64));
               CHECK(result == VK_SUCCESS, "push 64 dwords for all graphics");
               if (result == VK_SUCCESS) {
                  VkDescriptorSet got_gfx[4] = {
                     VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                     VK_NULL_HANDLE,
                  };
                  VkDescriptorSet got_compute[4] = {
                     VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                     VK_NULL_HANDLE,
                  };
                  uint32_t got_push64[64];
                  bool read =
                     panvk_d3d12_internal_cmd_gfx_bindings_for_test(
                        ldev, cmd, got_gfx, got_push64, sizeof(got_push64));

                  CHECK(read, "v10 command buffer graphics bindings are readable");
                  if (read) {
                     CHECK(got_gfx[0] == sets[0] && got_gfx[1] == sets[1] &&
                              got_gfx[2] == sets[2] &&
                              got_gfx[3] == VK_NULL_HANDLE,
                           "graphics descriptor state holds the four set "
                           "pointers with the third empty");
                     CHECK(memcmp(got_push64, push64, sizeof(push64)) == 0,
                           "graphics push constant words match");
                  }

                  read = panvk_d3d12_internal_cmd_compute_bindings_for_test(
                     ldev, cmd, got_compute, got_push64, sizeof(got_push64));
                  CHECK(read, "compute readback after the graphics push works");
                  if (read) {
                     CHECK(got_compute[0] == sets[0] &&
                              got_compute[1] == VK_NULL_HANDLE &&
                              got_compute[2] == sets[2] &&
                              got_compute[3] == VK_NULL_HANDLE,
                           "graphics bind did not enter the compute state");
                     CHECK(memcmp(got_push64, push64, sizeof(push64)) == 0,
                           "the later push wins for both stages");
                  }
               }

               CHECK(ldev->vk.dispatch_table.EndCommandBuffer(cmd) == VK_SUCCESS,
                     "command buffer recording ended");
            }
         }

         ldev->vk.dispatch_table.DestroyCommandPool(device, pool, NULL);
      }
   }

   for (uint32_t i = 0; i < 3; i++)
      drop_set(ldev, sets[i]);

   panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
   CHECK(created == destroyed && created == 3,
         "heap set create count equals destroy count");
   case_backend_table(ldev);
   return failures;
}
