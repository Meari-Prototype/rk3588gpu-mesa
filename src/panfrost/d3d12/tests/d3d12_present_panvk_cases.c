/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PRES-FLIP、D12-PRES-DXGI
 *
 * 呈现一节在内部逻辑设备上的用例（模块文档 rk3588gpu-win/docs/d3d12/present/
 * flip-present/、present/dxgi-ddi/ 与 docs/d3d12/testing/unit-harness/）。
 * 用例由 d3d12_panvk_device_test 在内部逻辑设备建成之后、拆掉之前调用。
 *
 * 用例分组：
 *   1. 假 kmod 设备上建一条 PanVK 队列，先核按 CSF 队列结构读到的组号等于假
 *      kmod 建组时交出的组号，再取呈现的两个句柄：查询运行完；运行时
 *      上下文为空——假传输既不是回调传输也不是 D3D12 的回调传输，没有"运行时
 *      上下文"这一层；硬件队列没有记录（假设备不开硬件调度），has_hw_queue 为
 *      假、队列句柄为 0。
 *   2. 参数为空：队列为空、三个输出各为空一次，返回假并把输出清零。
 *   3. 前端的只读查询经假后端：队列对象由假后端建出，后端交回的两个句柄原样
 *      转交；has_hw_queue 为假时队列句柄写 0；后端失败时回 E_FAIL 且输出清零；
 *      队列没有建出时不去问后端。
 *   4. 图像的 blit 的 PanVK 一侧：在导入的内存上建四张图像，从命令一节取一张
 *      命令缓冲，依次录 64×64 的 R8G8B8A8_UNORM 到 32×32 的 B8G8R8A8_UNORM
 *      （拉伸加格式转换）、同尺寸的 R8G8B8A8_UNORM 到 B8G8R8A8_UNORM（只换
 *      格式）、同尺寸同格式各一次，再录矩形越界（目的矩形的终点落在起点之前、
 *      源矩形的 z 越过 1）、图像为空、区域个数 0 与表外过滤方式的拒绝，最后
 *      结束命令缓冲：录过的三次都回成功，结束也回成功。同一批图像再经真的
 *      后端表（d3d12_device_backend_panvk）录一次，核换算层换出的入口仍然录进
 *      命令缓冲、设备为空时拒绝。
 *   5. blit 一项经假后端：前端结构逐字段到达，过滤方式与区域个数按原样；注入
 *      一次失败，返回码原样交给调用方。
 *
 * 返回失败数，0 表示全过。
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_device.h"

#include "panvk_d3d12.h"

#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_kmod_queue.h"
#include "d3d12_panvk_backend.h"
#include "d3d12_queue.h"

static int failures;

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 1. 假 kmod 设备上的队列：取句柄的取值与每个输出为空的拒绝。 */
static void
present_handles_on_fake_kmod(struct panvk_device *ldev)
{
   struct panvk_d3d12_queue *queue = NULL;
   void *rt_context = (void *)(uintptr_t)0x1234;
   uint64_t hw_queue = 0x5678ull;
   bool has_hw_queue = true;
   VkResult result =
      panvk_d3d12_internal_queue_create(ldev, VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                                        &queue);

   CHECK(result == VK_SUCCESS && queue != NULL,
         "queue created on the internal logical device");
   /* 读到的组号就是建组时假 kmod 交出的那一个（按 CSF 队列结构读，不按偏移）。 */
   if (result == VK_SUCCESS && queue != NULL) {
      uint32_t created = d3d12_fake_kmod_queue_stats()->last_context;

      CHECK(created != 0 &&
               panvk_d3d12_internal_queue_group_for_test(queue) == created,
            "the queue group read from the CSF queue is the group the fake "
            "kmod handed out");
   }

   if (result == VK_SUCCESS && queue != NULL) {
      CHECK(panvk_d3d12_internal_queue_present_handles(
               queue, &rt_context, &hw_queue, &has_hw_queue),
            "the present handles query runs on the fake kmod device");
      /* 假 kmod 设备不是经 D3D 运行时回调建的（d3d12_fake_kmod 给它的是自己的
       * 传输表），因此没有运行时上下文。开发板上是 D3D12 的回调传输建的设备，
       * 那时这一项是 pfnCreateContextVirtualCb 交下的 HANDLE。 */
      CHECK(rt_context == NULL,
            "the fake kmod device has no runtime context handle");
      CHECK(!has_hw_queue && hw_queue == 0,
            "the fake kmod device has no hardware queue, the queue handle is 0");

      /* 参数为空：三个输出各为空一次，输出清零。原因只写第一次，取值不影响判据。 */
      rt_context = (void *)(uintptr_t)0x1234;
      hw_queue = 0x5678ull;
      has_hw_queue = true;
      CHECK(!panvk_d3d12_internal_queue_present_handles(
               queue, NULL, &hw_queue, &has_hw_queue),
            "a NULL out_rt_context is rejected");
      CHECK(hw_queue == 0 && !has_hw_queue,
            "a rejected call clears the two other outputs");

      rt_context = (void *)(uintptr_t)0x1234;
      CHECK(!panvk_d3d12_internal_queue_present_handles(
               queue, &rt_context, NULL, &has_hw_queue),
            "a NULL out_hw_queue is rejected");
      CHECK(rt_context == NULL && !has_hw_queue,
            "a rejected call clears the other two outputs");

      rt_context = (void *)(uintptr_t)0x1234;
      hw_queue = 0x5678ull;
      CHECK(!panvk_d3d12_internal_queue_present_handles(
               queue, &rt_context, &hw_queue, NULL),
            "a NULL out_has_hw_queue is rejected");
      CHECK(rt_context == NULL && hw_queue == 0,
            "a rejected call clears the other two outputs");

      CHECK(!panvk_d3d12_internal_queue_present_handles(
               NULL, &rt_context, &hw_queue, &has_hw_queue),
            "a NULL queue is rejected");

      panvk_d3d12_internal_queue_destroy(queue, false);
   }
}

/* 3. 前端的只读查询经假后端：后端交回的值原样转交，失败与未建出的队列各拒绝一次。
 * 队列对象由假后端建出（PC 上没有本驱动的适配器，真的 PanVK 队列无法创建）。 */
static void
present_handles_through_fake_backend(void)
{
   const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
   static uint64_t queue_mem[64];
   struct d3d12_device dev = { 0 };
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   D3D12DDI_HCOMMANDQUEUE hQueue;
   D3D12DDI_HRTCOMMANDQUEUE hRTQueue;
   D3D12DDI_HDEVICE hDevice;
   const struct d3d12_queue *queue = (const struct d3d12_queue *)queue_mem;
   void *rt_context = NULL;
   uint64_t hw_queue = 0;
   bool has_hw_queue = false;
   HRESULT hr;

   printf("  -- D12-PRES-FLIP present handles (fake backend) --\n");
   d3d12_fake_backend_reset();

   dev.backend = backend;
   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = &dev;
   memset(&args, 0, sizeof(args));
   args.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   memset(&hQueue, 0, sizeof(hQueue));
   hQueue.pDrvPrivate = queue_mem;
   memset(&hRTQueue, 0, sizeof(hRTQueue));
   hRTQueue.handle = (void *)(uintptr_t)0x9a9b9c9dull;

   hr = d3d12_queue_create(hDevice, &args, hQueue, hRTQueue);
   CHECK(hr == S_OK && d3d12_queue_is_created(queue),
         "the fake backend built a queue object");
   if (FAILED(hr))
      return;

   /* 后端交回的两项原样转交：记录里的队列是后端交回的那一个，不是前端的对象。 */
   hr = d3d12_queue_present_handles(queue, &rt_context, &hw_queue,
                                    &has_hw_queue);
   CHECK(hr == S_OK, "the present handles query succeeds");
   CHECK(rt_context == D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT,
         "the runtime context is the value the backend handed out");
   CHECK(has_hw_queue && hw_queue == D3D12_FAKE_BACKEND_PRESENT_HW_QUEUE,
         "the hardware queue is the value the backend handed out");
   CHECK(d3d12_fake_backend_present_call_count() == 1 &&
            d3d12_fake_backend_present_call(0) != NULL &&
            d3d12_fake_backend_present_call(0)->queue ==
               d3d12_queue_backend_queue(queue),
         "the backend received the queue it handed out");

   /* has_hw_queue 为假：队列句柄写 0，运行时上下文照旧转交。 */
   d3d12_fake_backend_set_present_handles(
      (void *)(uintptr_t)0x7788ull, 0x0000ull, false);
   rt_context = NULL;
   hw_queue = 0xdeadull;
   has_hw_queue = true;
   hr = d3d12_queue_present_handles(queue, &rt_context, &hw_queue,
                                    &has_hw_queue);
   CHECK(hr == S_OK && rt_context == (void *)(uintptr_t)0x7788ull,
         "the runtime context is passed through with no hardware queue");
   CHECK(!has_hw_queue && hw_queue == 0,
         "no hardware queue writes a zero queue handle");

   /* 后端失败：回 E_FAIL，三项保持清零。 */
   d3d12_fake_backend_fail_present_handles(E_FAIL);
   rt_context = (void *)(uintptr_t)0x1ull;
   hw_queue = 0x2ull;
   has_hw_queue = true;
   hr = d3d12_queue_present_handles(queue, &rt_context, &hw_queue,
                                    &has_hw_queue);
   CHECK(hr == E_FAIL, "a backend failure is reported as E_FAIL");
   CHECK(rt_context == NULL && hw_queue == 0 && !has_hw_queue,
         "a failed query clears the three outputs");
   d3d12_fake_backend_fail_present_handles(S_OK);

   /* 参数为空：三个输出各为空一次。 */
   CHECK(FAILED(d3d12_queue_present_handles(queue, NULL, &hw_queue,
                                            &has_hw_queue)),
         "a NULL out_rt_context is rejected");
   CHECK(FAILED(d3d12_queue_present_handles(queue, &rt_context, NULL,
                                            &has_hw_queue)),
         "a NULL out_hw_queue is rejected");
   CHECK(FAILED(d3d12_queue_present_handles(queue, &rt_context, &hw_queue,
                                            NULL)),
         "a NULL out_has_hw_queue is rejected");

   d3d12_queue_destroy(hDevice, hQueue);

   /* 没有建出的队列：不去问后端，回 E_FAIL。 */
   {
      const int calls_before = d3d12_fake_backend_present_call_count();

      CHECK(FAILED(d3d12_queue_present_handles(queue, &rt_context, &hw_queue,
                                               &has_hw_queue)),
            "a queue that was not created is rejected");
      CHECK(FAILED(d3d12_queue_present_handles(NULL, &rt_context, &hw_queue,
                                               &has_hw_queue)),
            "a NULL queue is rejected on the front end");
      CHECK(d3d12_fake_backend_present_call_count() == calls_before,
            "a rejected query does not reach the backend");
   }
}

/* ==========================================================================
 * 以下为图像 blit 的用例（D12-PRES-DXGI）。
 * ========================================================================== */

/* 导入的内存：4 MiB，按 64 KiB 对齐，属性位 DEVICE_LOCAL（假设备的类型 0）。
 * 四张图像各占 64 KiB，偏移从 0 起按 64 KiB 递增。 */
#define BLIT_MEM_SIZE ((uint64_t)4 << 20)
#define BLIT_MEM_ALIGN ((uint64_t)64 * 1024)
#define BLIT_MEM_PROPS 1u /* VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT */
#define BLIT_IMAGE_STRIDE ((uint64_t)64 * 1024)

static bool
blit_import_memory(struct panvk_device *ldev, VkDeviceMemory *out_memory,
                   uint64_t *out_address)
{
   VkResult result = panvk_d3d12_internal_memory_import(
      ldev, 0x10, (void *)(uintptr_t)0x20, BLIT_MEM_SIZE, BLIT_MEM_ALIGN,
      BLIT_MEM_PROPS, false, out_memory, out_address, NULL);

   return result == VK_SUCCESS && *out_memory != VK_NULL_HANDLE &&
          *out_address != 0;
}

/* 建一张两向传输的图像，绑在导入的内存上。掩码取三个布局类别都允许的那一个：
 * blit 不要求某一种修饰符，与纹理拷贝用例的建法相同。 */
static VkImage
blit_create_image(struct panvk_device *ldev, VkDeviceMemory memory,
                  VkFormat format, uint32_t width, uint32_t height,
                  uint64_t offset, const char *what)
{
   const VkImageCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = {width, height, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage =
         VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
   };
   struct panvk_d3d12_image_info info;
   VkImage image = VK_NULL_HANDLE;
   uint64_t address = 0;
   VkResult result;

   result = panvk_d3d12_internal_image_query(ldev, &ci,
                                             PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
                                             &info);
   if (result != VK_SUCCESS) {
      CHECK(false, what);
      return VK_NULL_HANDLE;
   }

   result = panvk_d3d12_internal_image_create(
      ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, memory, offset, &image,
      &address);
   CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && address != 0, what);
   return result == VK_SUCCESS ? image : VK_NULL_HANDLE;
}

/* 一个 blit 区域（前端的结构）：两端的子资源都是颜色、mip 0、一层，矩形取
 * 整张图像（起点 0,0,0，终点取宽高与 z 1）。 */
static void
blit_region(struct d3d12_present_image_blit *region, uint32_t src_width,
            uint32_t src_height, uint32_t dst_width, uint32_t dst_height)
{
   *region = (struct d3d12_present_image_blit){
      .src_aspects = VK_IMAGE_ASPECT_COLOR_BIT,
      .src_layer_count = 1,
      .src_rect = {{0, 0, 0}, {(int32_t)src_width, (int32_t)src_height, 1}},
      .dst_aspects = VK_IMAGE_ASPECT_COLOR_BIT,
      .dst_layer_count = 1,
      .dst_rect = {{0, 0, 0}, {(int32_t)dst_width, (int32_t)dst_height, 1}},
   };
}

/* 同一区域按 PanVK 一侧收的 VkImageBlit2 写：字段与上一条一一对应。 */
static VkImageBlit2
blit_vk_region(uint32_t src_width, uint32_t src_height, uint32_t dst_width,
               uint32_t dst_height)
{
   return (VkImageBlit2){
      .sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2,
      .srcSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                         .layerCount = 1},
      .srcOffsets = {{0, 0, 0}, {(int32_t)src_width, (int32_t)src_height, 1}},
      .dstSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                         .layerCount = 1},
      .dstOffsets = {{0, 0, 0}, {(int32_t)dst_width, (int32_t)dst_height, 1}},
   };
}

/* 一份 blit 信息：两端布局都是 GENERAL（与录进命令缓冲的约定相同）。 */
static VkBlitImageInfo2
blit_vk_info(VkImage src, VkImage dst, const VkImageBlit2 *regions,
             uint32_t region_count, VkFilter filter)
{
   return (VkBlitImageInfo2){
      .sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2,
      .srcImage = src,
      .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .dstImage = dst,
      .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .regionCount = region_count,
      .pRegions = regions,
      .filter = filter,
   };
}

/* 4. PanVK 一侧与真的后端表：导入一块内存，建 64×64 的 R8G8B8A8_UNORM 作源、
 * 32×32 与 64×64 的 B8G8R8A8_UNORM 与 64×64 的 R8G8B8A8_UNORM 作目的，取一张
 * 命令缓冲录三处 blit（拉伸加换格式、只换格式、同尺寸同格式），再录矩形越界
 * （终点在起点之前、z 越过 1、越过 mip 级的尺寸、起点为负）、mip 级与数组层越界、
 * 图像为空、层数 0、布局不是 GENERAL、区域个数 0 与表外过滤方式的拒绝，最后
 * 结束命令缓冲。同一批图像再经真的后端表录一次，核换算之后的入口仍然录进
 * 命令缓冲。 */
static void
blit_on_fake_kmod(struct panvk_device *ldev)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   struct d3d12_device dev = {0};
   struct d3d12_present_image_blit region;
   VkImageBlit2 vk_region;
   VkBlitImageInfo2 vk_info;
   VkDeviceMemory memory = VK_NULL_HANDLE;
   uint64_t memory_address = 0;
   VkImage src = VK_NULL_HANDLE;
   VkImage dst_small = VK_NULL_HANDLE;
   VkImage dst_bgra = VK_NULL_HANDLE;
   VkImage dst_same = VK_NULL_HANDLE;
   void *pool = NULL;
   void *cmdbuf = NULL;
   VkResult result;

   printf("  -- D12-PRES-DXGI blit (PanVK side) --\n");

   CHECK(blit_import_memory(ldev, &memory, &memory_address),
         "the blit memory object is imported");
   if (memory == VK_NULL_HANDLE)
      return;

   src = blit_create_image(ldev, memory, VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 0,
                           "the 64x64 R8G8B8A8_UNORM source image is created");
   dst_small = blit_create_image(
      ldev, memory, VK_FORMAT_B8G8R8A8_UNORM, 32, 32, BLIT_IMAGE_STRIDE,
      "the 32x32 B8G8R8A8_UNORM destination image is created");
   dst_bgra = blit_create_image(
      ldev, memory, VK_FORMAT_B8G8R8A8_UNORM, 64, 64, 2 * BLIT_IMAGE_STRIDE,
      "the 64x64 B8G8R8A8_UNORM destination image is created");
   dst_same = blit_create_image(
      ldev, memory, VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 3 * BLIT_IMAGE_STRIDE,
      "the 64x64 R8G8B8A8_UNORM destination image is created");

   result = panvk_d3d12_internal_cmd_pool_create(ldev, &pool);
   CHECK(result == VK_SUCCESS && pool != NULL,
         "the blit command pool is created");
   if (result != VK_SUCCESS)
      pool = NULL;

   if (pool != NULL) {
      result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL, &cmdbuf);
      CHECK(result == VK_SUCCESS && cmdbuf != NULL,
            "a command buffer for the blit recordings is acquired");
      if (result != VK_SUCCESS)
         cmdbuf = NULL;
   }

   if (cmdbuf != NULL) {
      /* 64×64 到 32×32：拉伸与格式转换一起。 */
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_info = blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_SUCCESS,
            "a 64x64 to 32x32 stretch with a format change is recorded");

      /* 64×64 到 64×64：只换格式。 */
      vk_region = blit_vk_region(64, 64, 64, 64);
      vk_info = blit_vk_info(src, dst_bgra, &vk_region, 1, VK_FILTER_NEAREST);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_SUCCESS,
            "a same-size blit with a format change is recorded");

      /* 64×64 到 64×64：同尺寸同格式。 */
      vk_info = blit_vk_info(src, dst_same, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_SUCCESS,
            "a same-size same-format blit is recorded");

      /* 目的矩形的终点落在起点之前：矩形越界，拒绝一次。 */
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_region.dstOffsets[1].y = 0;
      vk_info = blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a destination rect whose second corner is not beyond the first "
            "is rejected");

      /* 源矩形的 z 越过 1：二维 blit 只画一层。 */
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_region.srcOffsets[1].z = 2;
      vk_info = blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a source rect whose z is beyond 1 is rejected");

      /* 目的矩形的终点越过 32×32 图像的宽：尺寸取自 vk_image，拒绝。 */
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_region.dstOffsets[1].x = 33;
      vk_info = blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a destination rect beyond the 32x32 mip level is rejected");

      /* 源矩形的起点为负：落在图像之外，拒绝。 */
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_region.srcOffsets[0].y = -1;
      vk_info = blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a source rect starting at a negative y is rejected");

      /* 源的 mip 级 1 与目的的第 2 层：两张图像都只有一级一层，拒绝。 */
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_region.srcSubresource.mipLevel = 1;
      vk_info = blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a source mip level beyond the image is rejected");
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_region.dstSubresource.baseArrayLayer = 1;
      vk_info = blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a destination layer beyond the image is rejected");

      /* 两个图像为空各拒一次。 */
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_info = blit_vk_info(VK_NULL_HANDLE, dst_small, &vk_region, 1,
                             VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a NULL source image is rejected");
      vk_info =
         blit_vk_info(src, VK_NULL_HANDLE, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a NULL destination image is rejected");

      /* 子资源的层数为 0。 */
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_region.srcSubresource.layerCount = 0;
      vk_info = blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a subresource with a zero layer count is rejected");

      /* 目的布局不是 GENERAL。 */
      vk_region = blit_vk_region(64, 64, 32, 32);
      vk_info = blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_LINEAR);
      vk_info.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a destination layout other than GENERAL is rejected");

      /* 区域个数 0 与表外的过滤方式。 */
      vk_info = blit_vk_info(src, dst_small, &vk_region, 0, VK_FILTER_LINEAR);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a zero region count is rejected");
      vk_info =
         blit_vk_info(src, dst_small, &vk_region, 1, VK_FILTER_CUBIC_EXT);
      CHECK(panvk_d3d12_internal_cmd_blit_image(ldev, cmdbuf, &vk_info) ==
               VK_ERROR_INITIALIZATION_FAILED,
            "a filter other than nearest and linear is rejected");

      /* 拒绝只写原因、不往命令缓冲里写东西：结束回成功。 */
      CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf) == VK_SUCCESS,
            "the command buffer that recorded three blits ends successfully");
   }

   /* 真的后端表：同一批图像与同一条入口，经换算层再录一次。 */
   if (pool != NULL && src != VK_NULL_HANDLE && dst_small != VK_NULL_HANDLE) {
      const struct d3d12_device_backend *backend =
         &d3d12_device_backend_panvk;
      void *converted = NULL;

      dev.logical_device = ldev;
      dev.backend = backend;

      result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL,
                                                   &converted);
      CHECK(result == VK_SUCCESS && converted != NULL,
            "a command buffer for the backend conversion is acquired");
      if (result == VK_SUCCESS) {
         blit_region(&region, 64, 64, 32, 32);
         CHECK(backend->cmd_blit_image(&dev, converted,
                                       D3D12_PANVK_FROM_VK(src),
                                       D3D12_PANVK_FROM_VK(dst_small), 1,
                                       &region,
                                       VK_FILTER_LINEAR) == S_OK,
               "the real backend table records the blit it converts");
         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, converted) == VK_SUCCESS,
               "the converted blit leaves the command buffer ending "
               "successfully");
      }

      CHECK(backend->cmd_blit_image(NULL, converted,
                                    D3D12_PANVK_FROM_VK(src),
                                    D3D12_PANVK_FROM_VK(dst_small), 1, &region,
                                    VK_FILTER_LINEAR) == E_FAIL,
            "the backend conversion rejects a NULL device");
   }

   if (pool != NULL)
      panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);
   if (dst_same != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, dst_same);
   if (dst_bgra != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, dst_bgra);
   if (dst_small != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, dst_small);
   if (src != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, src);
   panvk_d3d12_internal_memory_free(ldev, memory);
}

/* 5. blit 一项经假后端：前端结构逐字段到达（两个图像、区域个数、过滤方式与前
 * 几项区域），注入一次失败时返回码原样交给调用方。图像句柄按不透明哨兵传，
 * 假后端不解引用它们。 */
static void
blit_through_fake_backend(void)
{
   const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
   struct d3d12_device dev = {0};
   struct d3d12_present_image_blit regions[2];
   const struct d3d12_fake_backend_blit_call *call = NULL;
   void *src_image = (void *)(uintptr_t)0x5151ull;
   void *dst_image = (void *)(uintptr_t)0x5252ull;
   void *cmdbuf = (void *)(uintptr_t)0x5353ull;
   int calls_before;

   printf("  -- D12-PRES-DXGI blit (fake backend) --\n");
   d3d12_fake_backend_reset();
   /* 假后端不解引用内部逻辑设备，给一个非空哨兵即可。 */
   dev.logical_device = (struct panvk_device *)(uintptr_t)0x6464ull;
   dev.backend = backend;

   blit_region(&regions[0], 64, 64, 32, 32);
   blit_region(&regions[1], 32, 32, 16, 8);
   regions[1].src_mip_level = 1;
   regions[1].dst_mip_level = 2;

   CHECK(backend->cmd_blit_image(&dev, cmdbuf, src_image, dst_image, 2, regions,
                                 VK_FILTER_LINEAR) == S_OK,
         "the fake backend records the blit");
   CHECK(d3d12_fake_backend_blit_call_count() == 1 &&
            (call = d3d12_fake_backend_blit_call(0)) != NULL &&
            strcmp(call->name, "present:blit_image") == 0,
         "one blit call is recorded under its own name");
   if (call != NULL) {
      CHECK(call->cmdbuf == cmdbuf && call->src_image == src_image &&
               call->dst_image == dst_image,
            "the two images and the command buffer reach the backend");
      CHECK(call->region_count == 2 && call->filter == VK_FILTER_LINEAR,
            "the region count and the filter reach the backend");
      CHECK(call->regions[0].src_aspects == VK_IMAGE_ASPECT_COLOR_BIT &&
               call->regions[0].src_rect[1][0] == 64 &&
               call->regions[0].src_rect[1][1] == 64 &&
               call->regions[0].dst_rect[1][0] == 32 &&
               call->regions[0].dst_rect[1][1] == 32,
            "the first region reaches the backend field by field");
      CHECK(call->regions[1].src_mip_level == 1 &&
               call->regions[1].dst_mip_level == 2 &&
               call->regions[1].src_rect[0][0] == 0 &&
               call->regions[1].dst_rect[1][0] == 16 &&
               call->regions[1].dst_rect[1][1] == 8,
            "the second region reaches the backend field by field");
   }

   calls_before = d3d12_fake_backend_blit_call_count();
   d3d12_fake_backend_fail_blit_image(E_FAIL);
   CHECK(backend->cmd_blit_image(&dev, cmdbuf, src_image, dst_image, 1,
                                 regions, VK_FILTER_NEAREST) == E_FAIL,
         "the injected failure reaches the caller");
   CHECK(d3d12_fake_backend_blit_call_count() == calls_before + 1,
         "a failed blit is still recorded");
   d3d12_fake_backend_fail_blit_image(S_OK);
}

int
d3d12_present_panvk_cases(struct panvk_device *ldev)
{
   printf("D12-PRES-FLIP: present handles\n");

   present_handles_on_fake_kmod(ldev);
   present_handles_through_fake_backend();

   printf("D12-PRES-DXGI: blit of two images\n");

   blit_on_fake_kmod(ldev);
   blit_through_fake_backend();

   return failures;
}
