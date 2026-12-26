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

#include "lib/kmod/pan_wddm_kmod.h"
#include "lib/kmod/pan_wddm_kmod_priv.h"

#include "panvk_d3d12.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_draw_types.h"
#include "d3d12_fake_backend.h"
#include "d3d12_fake_kmod.h"
#include "d3d12_fake_kmod_queue.h"
#include "d3d12_panvk_backend.h"
#include "d3d12_present_backend.h"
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
         CHECK(backend->present->cmd_blit_image(&dev, converted,
                                       D3D12_PANVK_FROM_VK(src),
                                       D3D12_PANVK_FROM_VK(dst_small), 1,
                                       &region,
                                       VK_FILTER_LINEAR) == S_OK,
               "the real backend table records the blit it converts");
         CHECK(panvk_d3d12_internal_cmdbuf_end(ldev, converted) == VK_SUCCESS,
               "the converted blit leaves the command buffer ending "
               "successfully");
      }

      CHECK(backend->present->cmd_blit_image(NULL, converted,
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

   CHECK(backend->present->cmd_blit_image(&dev, cmdbuf, src_image, dst_image, 2, regions,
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
   CHECK(backend->present->cmd_blit_image(&dev, cmdbuf, src_image, dst_image, 1,
                                 regions, VK_FILTER_NEAREST) == E_FAIL,
         "the injected failure reaches the caller");
   CHECK(d3d12_fake_backend_blit_call_count() == calls_before + 1,
         "a failed blit is still recorded");
   d3d12_fake_backend_fail_blit_image(S_OK);
}

/* ==========================================================================
 * 6. Blt 呈现所在命令列表的子队列流（D12-PRES-FLIP，问题单
 *    ISS-D12-LAYR-ON12-T525；次序契约见 rk3588gpu-win/docs/d3d12/present/
 *    flip-present/design.md 的"执行次序"）。
 *
 * 真 PanVK 加假 kmod：在后端一层复现 pfnPresent 录进列表的命令序列（拷贝前的
 * 全屏障、拷进线性中转图像、关闭时的全屏障），结束、经真的后端表提交，再从假
 * kmod 记下的 RKG_SUB_PRIV 与映射读回每条子队列的流，按 CS 编码扫出
 * SYNC_WAIT64 等的是哪条子队列的进度号。内核把 Blt 挂在子队列 0（顶点与分块）
 * 的环上，排在这次提交的子队列 0 那条流之后：子队列 0 必须出流，并且等齐计算
 * （中转拷贝）与片元（列表之前的渲染）两条子队列。
 *
 * 四例：(a) 只有一次经中转的 Blt 呈现；(b) 同一张列表里先有图形工作（blit，
 * 走图形管线），再 Blt 呈现；(c) 先提交一张只有图形工作的列表，再提交 (a)
 * 那样的列表；(d) 源可显示、不经中转，列表里只有关闭屏障。
 * ========================================================================== */

#define ORDER_SQ_VT 0u
#define ORDER_SQ_FRAG 1u
#define ORDER_SQ_COMPUTE 2u
#define ORDER_SQ_COUNT 3u
/* SYNC_WAIT64 的地址解不出是哪条子队列的同步对象时记这一位。 */
#define ORDER_SQ_UNKNOWN 0x80000000u
/* struct panvk_cs_sync64 的大小（seqno 8 B、error 4 B、pad 4 B）：子队列 j 的
 * 同步对象在同步对象数组的 16*j 处（csf/panvk_cmd_buffer.h）。 */
#define ORDER_SYNC64_SIZE 16

/* CS 指令的操作码（genxml/v10.xml 的 "CS Opcode"）。 */
#define ORDER_CS_MOVE48 1u
#define ORDER_CS_MOVE32 2u
#define ORDER_CS_ADD_IMM64 17u
#define ORDER_CS_LOAD_MULTIPLE 20u
#define ORDER_CS_JUMP 33u
#define ORDER_CS_SYNC_ADD64 51u
#define ORDER_CS_SYNC_WAIT64 53u

/* 一次提交里各子队列的流与等待。 */
struct order_streams {
   uint32_t submits;               /* 带 RKG_SUB_PRIV 的传输提交次数 */
   uint32_t streams;               /* 出了流的子队列（bit = 子队列号） */
   uint32_t waits[ORDER_SQ_COUNT]; /* 子队列 i 的流里等了哪几条子队列 */
   uint32_t adds[ORDER_SQ_COUNT];  /* 子队列 i 的流里给哪几条子队列加了进度 */
   bool decoded;                   /* 每条流都按地址读回并扫完 */
};

/* 扫一条流：跟着 JUMP 走到后续块，按寄存器跟踪"刚从内存装入的同步对象数组
 * 起点 + 立即数"，SYNC_WAIT64/SYNC_ADD64 的地址寄存器据此换成子队列号。读不回
 * 内存时回假。 */
static bool
order_scan_stream(uint64_t va, uint32_t size, uint32_t *waits, uint32_t *adds)
{
   int64_t add_imm[256];
   bool add_ok[256];
   uint64_t imm[256];
   bool imm_ok[256];
   unsigned hops = 0;

   memset(add_imm, 0, sizeof(add_imm));
   memset(add_ok, 0, sizeof(add_ok));
   memset(imm, 0, sizeof(imm));
   memset(imm_ok, 0, sizeof(imm_ok));

   while (size != 0) {
      uint64_t avail = 0;
      const uint64_t *ins =
         d3d12_fake_kmod_queue_va_to_host(va, &avail);
      uint64_t next_va = 0;
      uint32_t next_size = 0;

      if (ins == NULL || avail < size || (size % 8) != 0 || hops++ > 64)
         return false;

      for (uint32_t i = 0; i < size / 8; i++) {
         const uint64_t w = ins[i];
         const unsigned op = (unsigned)(w >> 56);
         const unsigned dst = (unsigned)((w >> 48) & 0xff);
         const unsigned src = (unsigned)((w >> 40) & 0xff);

         switch (op) {
         case ORDER_CS_MOVE48:
            imm[dst] = w & 0xffffffffffffull;
            imm_ok[dst] = true;
            add_ok[dst] = false;
            break;
         case ORDER_CS_MOVE32:
            imm[dst] = w & 0xffffffffull;
            imm_ok[dst] = true;
            add_ok[dst] = false;
            break;
         case ORDER_CS_ADD_IMM64:
            add_ok[dst] = add_ok[src];
            add_imm[dst] = add_imm[src] + (int32_t)(uint32_t)(w & 0xffffffffu);
            imm_ok[dst] = false;
            break;
         case ORDER_CS_LOAD_MULTIPLE: {
            const unsigned mask = (unsigned)((w >> 16) & 0xffff);

            for (unsigned b = 0; b < 16; b++) {
               if ((mask & (1u << b)) == 0 || dst + b >= 256)
                  continue;
               add_ok[dst + b] = b == 0;
               add_imm[dst + b] = 0;
               imm_ok[dst + b] = false;
            }
            break;
         }
         case ORDER_CS_SYNC_WAIT64:
         case ORDER_CS_SYNC_ADD64: {
            uint32_t bit = ORDER_SQ_UNKNOWN;

            if (add_ok[src] && add_imm[src] >= 0 &&
                add_imm[src] % ORDER_SYNC64_SIZE == 0 &&
                add_imm[src] / ORDER_SYNC64_SIZE < ORDER_SQ_COUNT)
               bit = 1u << (unsigned)(add_imm[src] / ORDER_SYNC64_SIZE);
            if (op == ORDER_CS_SYNC_WAIT64)
               *waits |= bit;
            else
               *adds |= bit;
            break;
         }
         case ORDER_CS_JUMP: {
            const unsigned len_reg = (unsigned)((w >> 32) & 0xff);

            if (!imm_ok[src] || !imm_ok[len_reg])
               return false;
            next_va = imm[src];
            next_size = (uint32_t)imm[len_reg];
            i = size / 8; /* 块尾的 JUMP 之后没有指令 */
            break;
         }
         default:
            break;
         }
      }
      va = next_va;
      size = next_size;
   }
   return true;
}

/* 把 submit_recs_reset 之后记下的全部提交解成各子队列的流与等待。 */
static struct order_streams
order_collect(void)
{
   struct order_streams out;

   memset(&out, 0, sizeof(out));
   out.decoded = true;
   for (int i = 0; i < d3d12_fake_kmod_queue_submit_rec_count(); i++) {
      const struct d3d12_fake_kmod_queue_submit_rec *rec =
         d3d12_fake_kmod_queue_submit_rec(i);

      if (rec == NULL || !rec->has_priv)
         continue;
      out.submits++;
      for (uint32_t q = 0;
           q < rec->queue_count && q < D3D12_FAKE_KMOD_QUEUE_SUB_QUEUES; q++) {
         const struct d3d12_fake_kmod_queue_sub_stream *st = &rec->queues[q];

         if (st->queue_index >= ORDER_SQ_COUNT || st->stream_size == 0)
            continue;
         out.streams |= 1u << st->queue_index;
         if (!order_scan_stream(st->stream_addr, st->stream_size,
                                &out.waits[st->queue_index],
                                &out.adds[st->queue_index]))
            out.decoded = false;
      }
   }
   return out;
}

static void
order_print(const char *label, const struct order_streams *s)
{
   printf("  info %s: submits=%u streams=0x%x vt_waits=0x%x frag_waits=0x%x "
          "cs_waits=0x%x vt_adds=0x%x frag_adds=0x%x cs_adds=0x%x decoded=%u\n",
          label, s->submits, s->streams, s->waits[ORDER_SQ_VT],
          s->waits[ORDER_SQ_FRAG], s->waits[ORDER_SQ_COMPUTE],
          s->adds[ORDER_SQ_VT], s->adds[ORDER_SQ_FRAG],
          s->adds[ORDER_SQ_COMPUTE], s->decoded ? 1u : 0u);
}

/* 建一张两向传输的图像（布局掩码由调用方给），绑在导入的内存上。 */
static VkImage
order_create_image(struct panvk_device *ldev, VkDeviceMemory memory,
                   uint64_t offset, uint32_t layout_mask, const char *what)
{
   const VkImageCreateInfo ci = {
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = VK_FORMAT_R8G8B8A8_UNORM,
      .extent = {64, 64, 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage =
         VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
   };
   VkImage image = VK_NULL_HANDLE;
   uint64_t address = 0;
   VkResult result = panvk_d3d12_internal_image_create(
      ldev, &ci, layout_mask, memory, offset, &image, &address);

   CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && address != 0, what);
   return result == VK_SUCCESS ? image : VK_NULL_HANDLE;
}

struct order_env {
   struct panvk_device *ldev;
   struct d3d12_device dev;
   const struct d3d12_device_backend *backend;
   void *pool;
   void *queue;
   VkImage paint;   /* 图形工作的源（blit 的源） */
   VkImage src;     /* 呈现的源（blit 的目的） */
   VkImage staging; /* 线性中转图像（拷贝的目的） */
   bool order;      /* 呈现序列开头调后端的呈现次序一项 */
};

/* pfnPresent 的 Blt 分支在命令缓冲里录的东西：（呈现次序一项）、拷贝前的全屏障、
 * 一次拷进中转图像。staging 为假时是源可显示的一路：只调呈现次序一项。 */
static bool
order_record_present(struct order_env *e, void *cmdbuf, bool staging)
{
   const struct d3d12_device_backend *be = e->backend;
   struct d3d12_draw_image_copy region;

   if (e->order && be->present->cmd_present_order != NULL &&
       be->present->cmd_present_order(&e->dev, cmdbuf) != S_OK)
      return false;
   if (!staging)
      return true;
   if (be->cmd->cmd_barrier(&e->dev, cmdbuf, D3D12_CMD_STAGE_ALL_COMMANDS,
                       D3D12_CMD_ACCESS_MEMORY_WRITE,
                       D3D12_CMD_STAGE_ALL_COMMANDS,
                       D3D12_CMD_ACCESS_MEMORY_READ |
                          D3D12_CMD_ACCESS_MEMORY_WRITE) != S_OK)
      return false;
   memset(&region, 0, sizeof(region));
   region.src_aspects = D3D12_IMAGE_ASPECT_COLOR;
   region.src_layer_count = 1;
   region.dst_aspects = D3D12_IMAGE_ASPECT_COLOR;
   region.dst_layer_count = 1;
   region.extent[0] = 64;
   region.extent[1] = 64;
   region.extent[2] = 1;
   return be->cmd->cmd_copy_image(&e->dev, cmdbuf, D3D12_PANVK_FROM_VK(e->src),
                             D3D12_PANVK_FROM_VK(e->staging), 1,
                             &region) == S_OK;
}

/* 列表之前的图形工作：一次 blit（PanVK 走图形管线，录在顶点与分块、片元两条
 * 子队列上）。 */
static bool
order_record_gfx(struct order_env *e, void *cmdbuf)
{
   struct d3d12_present_image_blit region;

   blit_region(&region, 64, 64, 64, 64);
   return e->backend->present->cmd_blit_image(&e->dev, cmdbuf,
                                     D3D12_PANVK_FROM_VK(e->paint),
                                     D3D12_PANVK_FROM_VK(e->src), 1, &region,
                                     VK_FILTER_NEAREST) == S_OK;
}

/* 关闭列表：d3d12_cmd_list.c 关闭时的全屏障，再结束命令缓冲，交给队列。 */
static bool
order_close_and_submit(struct order_env *e, void *cmdbuf)
{
   uint64_t point = 0;

   if (e->backend->cmd->cmd_barrier(&e->dev, cmdbuf, D3D12_CMD_STAGE_ALL_COMMANDS,
                               D3D12_CMD_ACCESS_MEMORY_WRITE,
                               D3D12_CMD_STAGE_ALL_COMMANDS |
                                  D3D12_CMD_STAGE_HOST,
                               D3D12_CMD_ACCESS_MEMORY_READ |
                                  D3D12_CMD_ACCESS_MEMORY_WRITE |
                                  D3D12_CMD_ACCESS_HOST_READ) != S_OK)
      return false;
   if (panvk_d3d12_internal_cmdbuf_end(e->ldev, cmdbuf) != VK_SUCCESS)
      return false;
   return e->backend->queue_submit(&e->dev, e->queue, NULL, 0,
                                   (void *const *)&cmdbuf, 1,
                                   &point) == S_OK;
}

static void *
order_cmdbuf(struct order_env *e)
{
   void *cmdbuf = NULL;

   if (panvk_d3d12_internal_cmdbuf_acquire(e->ldev, e->pool, NULL, &cmdbuf) !=
       VK_SUCCESS)
      return NULL;
   return cmdbuf;
}

/* 一例：pre_gfx_list 为真时先单独提交一张只有图形工作的列表（不计入读数），
 * gfx_in_list 为真时呈现之前在同一张列表里录图形工作。回这张呈现列表的提交
 * 读数。 */
static struct order_streams
order_run_case(struct order_env *e, const char *label, bool pre_gfx_list,
               bool gfx_in_list, bool staging)
{
   struct order_streams s;
   void *cmdbuf;
   bool ok = true;

   memset(&s, 0, sizeof(s));
   if (pre_gfx_list) {
      cmdbuf = order_cmdbuf(e);
      ok = cmdbuf != NULL && order_record_gfx(e, cmdbuf) &&
           order_close_and_submit(e, cmdbuf);
   }
   cmdbuf = ok ? order_cmdbuf(e) : NULL;
   ok = cmdbuf != NULL;
   if (ok && gfx_in_list)
      ok = order_record_gfx(e, cmdbuf);
   d3d12_fake_kmod_queue_submit_recs_reset();
   ok = ok && order_record_present(e, cmdbuf, staging) &&
        order_close_and_submit(e, cmdbuf);
   {
      char what[160];

      snprintf(what, sizeof(what),
               "%s: the present list records, ends and is submitted", label);
      CHECK(ok, what);
   }
   if (ok) {
      s = order_collect();
      order_print(label, &s);
   }
   return s;
}

/* 这几例要的设备：一台有自己 kmod 设备的新逻辑设备。内部逻辑设备在队列用例的
 * 最后一支里被标成丢失（提交失败的注入），之后在它上面的提交都回
 * VK_ERROR_DEVICE_LOST，所以不借用它。传输表沿用内部逻辑设备上那张（队列部分的
 * 假实现是进程内一份），只把传输上下文换成本文件的假设备对象（照
 * d3d12_queue_panvk_cases.c 的 queue_cases_device_create）。 */
static struct d3d12_fake_kmod order_fk;

static bool
order_device_create(struct panvk_device *source,
                    struct panvk_instance *instance,
                    struct panvk_physical_device **out_phys,
                    struct panvk_device **out_ldev)
{
   const struct pan_wddm_kmod_dev *src = to_wddm_dev(source->kmod.dev);
   struct pan_kmod_dev *kmod;

   *out_phys = NULL;
   *out_ldev = NULL;
   d3d12_fake_kmod_init(&order_fk);
   order_fk.props = true;
   kmod = d3d12_fake_kmod_build_dev(&order_fk, src->xport);
   if (kmod == NULL)
      return false;
   if (panvk_d3d12_internal_physical_device_create(instance, kmod, out_phys) !=
       VK_SUCCESS) {
      pan_kmod_dev_destroy(kmod);
      return false;
   }
   /* 物理设备建成之后 kmod 设备归它，失败时由它的销毁路径回收。 */
   return panvk_d3d12_internal_logical_device_create(*out_phys, out_ldev) ==
          VK_SUCCESS;
}

static void
present_order_on_fake_kmod(struct panvk_device *source, bool order)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   struct panvk_instance *instance = NULL;
   struct panvk_physical_device *phys = NULL;
   struct panvk_device *ldev = NULL;
   struct order_env e;
   VkDeviceMemory memory = VK_NULL_HANDLE;
   uint64_t memory_address = 0;
   struct order_streams a, b, c, d;

   printf("  -- D12-PRES-FLIP blt present command list streams (%s) --\n",
          order ? "present order on" : "present order off");
   CHECK(panvk_d3d12_internal_instance_create(&instance) == VK_SUCCESS &&
            instance != NULL,
         "an internal instance for the present order cases is built");
   CHECK(instance != NULL &&
            order_device_create(source, instance, &phys, &ldev),
         "a device with its own kmod device is built for the present order "
         "cases");
   if (ldev == NULL) {
      if (phys != NULL)
         panvk_d3d12_internal_physical_device_destroy(phys);
      if (instance != NULL)
         panvk_d3d12_internal_instance_destroy(instance);
      return;
   }
   memset(&e, 0, sizeof(e));
   e.ldev = ldev;
   e.backend = &d3d12_device_backend_panvk;
   e.dev.logical_device = ldev;
   e.dev.backend = e.backend;
   e.order = order;

   CHECK(blit_import_memory(ldev, &memory, &memory_address),
         "the present order memory object is imported");
   if (memory == VK_NULL_HANDLE) {
      panvk_d3d12_internal_logical_device_destroy(ldev);
      panvk_d3d12_internal_physical_device_destroy(phys);
      panvk_d3d12_internal_instance_destroy(instance);
      return;
   }
   e.paint = order_create_image(ldev, memory, 0,
                                PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
                                "the paint image is created");
   e.src = order_create_image(ldev, memory, 4 * BLIT_IMAGE_STRIDE,
                              PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL,
                              "the present source image is created");
   e.staging = order_create_image(ldev, memory, 8 * BLIT_IMAGE_STRIDE,
                                  PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY,
                                  "the linear staging image is created");
   CHECK(panvk_d3d12_internal_cmd_pool_create(ldev, &e.pool) == VK_SUCCESS &&
            e.pool != NULL,
         "the present order command pool is created");
   CHECK(e.backend->queue_create(&e.dev, (void *)(uintptr_t)0x7525,
                                 (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                                 &e.queue) == S_OK &&
            e.queue != NULL,
         "the present order queue is created");

   if (e.paint != VK_NULL_HANDLE && e.src != VK_NULL_HANDLE &&
       e.staging != VK_NULL_HANDLE && e.pool != NULL && e.queue != NULL) {
      const uint32_t all = (1u << ORDER_SQ_COUNT) - 1;
      const uint32_t vt_needs =
         (1u << ORDER_SQ_COMPUTE) | (1u << ORDER_SQ_FRAG);

      a = order_run_case(&e, "(a) staged blt present only", false, false,
                         true);
      b = order_run_case(&e, "(b) graphics then staged blt present", false,
                         true, true);
      c = order_run_case(&e, "(c) graphics list, then staged blt present list",
                         true, false, true);
      d = order_run_case(&e, "(d) displayable blt present only", false, false,
                         false);
      CHECK(a.decoded && b.decoded && c.decoded && d.decoded,
            "every stream of the four present lists is read back and scanned");
      CHECK(((a.waits[0] | b.waits[0] | c.waits[0] | d.waits[0] | a.waits[2] |
              b.waits[2] | c.waits[2] | d.waits[2]) &
             ORDER_SQ_UNKNOWN) == 0,
            "every SYNC_WAIT64 of the four lists names a subqueue sync object");
      /* 有图形工作的列表本来就三条流、VT 等计算与片元（不受呈现次序影响）。 */
      CHECK(b.streams == all && (b.waits[ORDER_SQ_VT] & vt_needs) == vt_needs,
            "(b) graphics in the list: three streams, subqueue 0 waits for "
            "compute and fragment");
      if (order) {
         CHECK(a.streams == all,
               "(a) present order: the compute-only present list has three "
               "streams, subqueue 0 among them");
         CHECK((a.waits[ORDER_SQ_VT] & vt_needs) == vt_needs,
               "(a) present order: subqueue 0 waits for the compute copy and "
               "the fragment subqueue before the kernel blt");
         CHECK(c.streams == all &&
                  (c.waits[ORDER_SQ_VT] & vt_needs) == vt_needs,
               "(c) present order: after a graphics list, subqueue 0 still "
               "waits for compute and fragment");
         CHECK((c.waits[ORDER_SQ_COMPUTE] & (1u << ORDER_SQ_FRAG)) != 0,
               "(c) present order: the copy into the staging waits for the "
               "fragment subqueue (the previous list's rendering)");
         CHECK((d.streams & (1u << ORDER_SQ_VT)) != 0 &&
                  (d.waits[ORDER_SQ_VT] & vt_needs) == vt_needs,
               "(d) present order: a displayable blt present list still "
               "gives subqueue 0 a stream that waits for compute and "
               "fragment");
      } else {
         /* 不调呈现次序一项的列表照旧走单流优化：Vulkan 与其余 D3D12 列表的
          * 录法不变。 */
         CHECK(a.streams == (1u << ORDER_SQ_COMPUTE) &&
                  d.streams == (1u << ORDER_SQ_COMPUTE),
               "without the present order a compute-only list keeps the "
               "single compute stream");
      }
   }

   if (e.queue != NULL)
      e.backend->queue_destroy(&e.dev, e.queue, false);
   if (e.pool != NULL)
      panvk_d3d12_internal_cmd_pool_destroy(ldev, e.pool);
   if (e.staging != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, e.staging);
   if (e.src != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, e.src);
   if (e.paint != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, e.paint);
   panvk_d3d12_internal_memory_free(ldev, memory);
   panvk_d3d12_internal_logical_device_destroy(ldev);
   panvk_d3d12_internal_physical_device_destroy(phys);
   panvk_d3d12_internal_instance_destroy(instance);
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

   printf("D12-PRES-FLIP: blt present command list streams\n");

   present_order_on_fake_kmod(ldev, true);
   present_order_on_fake_kmod(ldev, false);

   return failures;
}
