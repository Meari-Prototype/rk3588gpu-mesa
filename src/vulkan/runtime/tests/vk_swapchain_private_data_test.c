/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 交换链句柄上的私有数据（VK_EXT_private_data）与表面调试名的主机单测。
 *
 * 交换链与表面的句柄不是 vk_object_base，私有数据放在设备的一张表里，由
 * vk_device.swapchain_private_mtx 保护；表面的调试名同样放在设备的另一张表里，
 * 由 swapchain_name_mtx 保护。两把锁由 vk_device_init 初始化。锁没有初始化时，
 * Windows 上第一次对交换链读写私有数据就访问空指针（mtx_t 是全零的
 * CRITICAL_SECTION），测试进程以 0xC0000005 结束。
 *
 * 调用序列照一致性测试的 dEQP-VK.wsi.win32.swapchain.private_data.*
 * （vktWsiSwapchainTests.cpp 的 createSwapchainPrivateDataTest）：
 * 100 个槽，三轮；每轮先读（应为 0），再写 i*i*i+1，再读回，然后销毁并重建
 * 全部的槽。开发板上这组用例在第一次读时崩溃（退出码 0xC0000005）。
 *
 * 另核一项：交换链销毁后（vk_device_forget_swapchain_private_data），同一个
 * 句柄地址、同一个槽读到 0。句柄地址会被下一条交换链重用。
 *
 * 设备用 vk_device_init 建，不经驱动：物理设备只给一个空的
 * GetPhysicalDeviceFeatures2。
 * 文档：VK-WSI-SESS
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_alloc.h"
#include "vk_common_entrypoints.h"
#include "vk_device.h"
#include "vk_instance.h"
#include "vk_object.h"
#include "vk_physical_device.h"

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

/* 一致性测试用的槽数与轮数 */
#define NUM_SLOTS 100
#define NUM_ROUNDS 3

static VKAPI_ATTR void VKAPI_CALL
stub_get_features2(VkPhysicalDevice physical_device,
                   VkPhysicalDeviceFeatures2 *features)
{
   (void)physical_device;
   (void)features;
}

static void
create_slots(struct vk_device *device, VkPrivateDataSlot *slots)
{
   const VkPrivateDataSlotCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_PRIVATE_DATA_SLOT_CREATE_INFO,
   };

   for (int i = 0; i < NUM_SLOTS; i++) {
      const VkResult result =
         vk_private_data_slot_create(device, &info, NULL, &slots[i]);
      CHECK(result == VK_SUCCESS, "slot %d: create returned %d", i,
            (int)result);
   }
}

static void
destroy_slots(struct vk_device *device, VkPrivateDataSlot *slots)
{
   for (int i = 0; i < NUM_SLOTS; i++)
      vk_private_data_slot_destroy(device, slots[i], NULL);
}

/* 一致性测试对一条交换链做的全部读写 */
static void
run_cts_sequence(struct vk_device *device, VkObjectType type, uint64_t handle)
{
   VkPrivateDataSlot slots[NUM_SLOTS];

   create_slots(device, slots);

   for (int r = 0; r < NUM_ROUNDS; r++) {
      for (int i = 0; i < NUM_SLOTS; i++) {
         uint64_t data = 1234;
         vk_object_base_get_private_data(device, type, handle, slots[i],
                                         &data);
         CHECK(data == 0, "round %d slot %d: initial value %llu, expected 0",
               r, i, (unsigned long long)data);
      }

      for (int i = 0; i < NUM_SLOTS; i++) {
         const VkResult result = vk_object_base_set_private_data(
            device, type, handle, slots[i], (uint64_t)(i * i * i + 1));
         CHECK(result == VK_SUCCESS, "round %d slot %d: set returned %d", r, i,
               (int)result);
      }

      for (int i = 0; i < NUM_SLOTS; i++) {
         uint64_t data = 1234;
         vk_object_base_get_private_data(device, type, handle, slots[i],
                                         &data);
         CHECK(data == (uint64_t)(i * i * i + 1),
               "round %d slot %d: read back %llu, expected %llu", r, i,
               (unsigned long long)data,
               (unsigned long long)(i * i * i + 1));
      }

      destroy_slots(device, slots);
      create_slots(device, slots);
   }

   destroy_slots(device, slots);
}

int
main(void)
{
   /* 失败时立刻看到已打印的行：起点上进程在第一次读私有数据时被系统结束 */
   setvbuf(stdout, NULL, _IONBF, 0);

   struct vk_instance instance;
   memset(&instance, 0, sizeof(instance));
   instance.alloc = *vk_default_allocator();

   struct vk_physical_device physical_device;
   memset(&physical_device, 0, sizeof(physical_device));
   vk_object_base_instance_init(&instance, &physical_device.base,
                                VK_OBJECT_TYPE_PHYSICAL_DEVICE);
   physical_device.instance = &instance;
   physical_device.dispatch_table.GetPhysicalDeviceFeatures2 =
      stub_get_features2;

   const VkDeviceCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
   };

   struct vk_device device;
   VkResult result =
      vk_device_init(&device, &physical_device, NULL, &create_info, NULL);
   if (result != VK_SUCCESS) {
      printf("FAIL: vk_device_init returned %d\n", (int)result);
      return 1;
   }

   /* 句柄是指针：交换链与表面各用一块堆内存的地址 */
   void *swapchain_mem = malloc(64);
   void *surface_mem = malloc(64);
   const uint64_t swapchain = (uint64_t)(uintptr_t)swapchain_mem;
   const uint64_t surface = (uint64_t)(uintptr_t)surface_mem;

   printf("swapchain private data: get/set on a fresh device\n");
   run_cts_sequence(&device, VK_OBJECT_TYPE_SWAPCHAIN_KHR, swapchain);

   printf("surface private data\n");
   run_cts_sequence(&device, VK_OBJECT_TYPE_SURFACE_KHR, surface);

   /* 交换链销毁后同一地址、同一个槽读到 0；另一个句柄的值不受影响 */
   printf("swapchain destroy forgets its private data\n");
   {
      const VkPrivateDataSlotCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_PRIVATE_DATA_SLOT_CREATE_INFO,
      };
      VkPrivateDataSlot slot = VK_NULL_HANDLE;
      uint64_t data = 1234;

      result = vk_private_data_slot_create(&device, &info, NULL, &slot);
      CHECK(result == VK_SUCCESS, "slot create returned %d", (int)result);

      vk_object_base_set_private_data(&device, VK_OBJECT_TYPE_SWAPCHAIN_KHR,
                                      swapchain, slot, 0x1122334455667788ull);
      vk_object_base_set_private_data(&device, VK_OBJECT_TYPE_SURFACE_KHR,
                                      surface, slot, 77);

      vk_device_forget_swapchain_private_data(&device, swapchain);
      /* 没有私有数据的句柄：删除是空操作 */
      vk_device_forget_swapchain_private_data(&device, swapchain);

      vk_object_base_get_private_data(&device, VK_OBJECT_TYPE_SWAPCHAIN_KHR,
                                      swapchain, slot, &data);
      CHECK(data == 0, "reused swapchain address reads %llu, expected 0",
            (unsigned long long)data);

      data = 1234;
      vk_object_base_get_private_data(&device, VK_OBJECT_TYPE_SURFACE_KHR,
                                      surface, slot, &data);
      CHECK(data == 77, "surface value %llu, expected 77",
            (unsigned long long)data);

      vk_private_data_slot_destroy(&device, slot, NULL);
   }

   /* 表面的调试名走另一把锁；设两次，第二次替换第一次 */
   printf("surface debug name\n");
   {
      VkDebugUtilsObjectNameInfoEXT name = {
         .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
         .objectType = VK_OBJECT_TYPE_SURFACE_KHR,
         .objectHandle = surface,
         .pObjectName = "surface-a",
      };

      result = vk_common_SetDebugUtilsObjectNameEXT(
         vk_device_to_handle(&device), &name);
      CHECK(result == VK_SUCCESS, "first surface name returned %d",
            (int)result);

      name.pObjectName = "surface-b";
      result = vk_common_SetDebugUtilsObjectNameEXT(
         vk_device_to_handle(&device), &name);
      CHECK(result == VK_SUCCESS, "second surface name returned %d",
            (int)result);
   }

   vk_device_finish(&device);
   vk_object_base_finish(&physical_device.base);
   free(swapchain_mem);
   free(surface_mem);

   if (failures == 0) {
      printf("vk_swapchain_private_data: all checks passed\n");
      return 0;
   }

   printf("vk_swapchain_private_data: %d checks failed\n", failures);
   return 1;
}
