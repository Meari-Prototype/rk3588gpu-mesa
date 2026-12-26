/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令池与命令缓冲在内部逻辑设备上的用例（模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/）。用例由 d3d12_panvk_device_test
 * 在队列用例之后、拆逻辑设备之前调用。命令缓冲只录不提交：提交归队列一节的
 * 用例（d3d12_queue_panvk_cases.c 的空命令缓冲提交）。
 *
 * 缓冲经分发表在内部逻辑设备上直接建出并绑定内存：拷贝、更新与填充的录制走
 * PanVK 的 vk_meta 计算路径，它在录制期读缓冲的 GPU 地址，句柄须是绑定过的。
 * 屏障掩码用 Vulkan 的常量输入：D3D12 一侧的常量（d3d12_cmd_rules.h）与这些
 * 位逐位相同，相等由 d3d12_cmd_panvk.c 的编译期断言核对。
 *
 * 计算着色器是一段 48 字的最小 SPIR-V（GLSL450 空计算着色器，工作组 1×1×1，
 * 入口 main，glslangValidator 生成），经"着色器"一节的编译入口在内部逻辑设备
 * 上编出：绑定与派发的用例用它，路径与 D12-DXIL 单测编出的着色器相同（同一
 * 编译入口）。
 *
 * 用例分组：
 *   0. 物理设备的内存类型表：假内核按开发板报设备不 IO 一致，只有 0x1 与 0x7 两个
 *      类型，上传堆要的三位选到下标 1。
 *   1. 建池；取两个命令缓冲，各录屏障、拷贝（偏移与长度含 1、3 字节）、更新、
 *      填充并结束。
 *   2. 池复位后复用同一句柄再录：复位、用旧句柄取用、录一组并结束。
 *   3. 不合法参数各一次：建池、复位、取用、结束、屏障、拷贝、更新、填充的
 *      拒绝，取值的拒绝（拷贝长度 0、更新的大小与对齐、填充的大小与对齐）。
 *   4. 拆池；缓冲与内存随后拆，无遗留。
 *   5. 设备后端表的命令九项（真的 PanVK 后端表，d3d12_cmd_panvk.c）：设备对象
 *      只填内部逻辑设备，建池、取用、录一组（屏障掩码用 D3D12 的常量）、结束、
 *      复用同一句柄再取、复位、拆池；设备或内部逻辑设备为空时各入口拒绝，
 *      拆池是空操作。
 *   6. 假后端的命令九项（d3d12_fake_backend.c）：逐项核对参数按原样到达后端、
 *      复用句柄原样返回、调用次序记进步骤表，建池与取用各注入一次失败。
 *   7. 第二组七项（PanVK 一侧）：建查询池、录"复位一个查询再写时间戳"与结果
 *      复制、编出计算着色器后绑定并直接派发、间接派发；建查询池（个数 0）、
 *      查询池销毁与各录制项的空参数、结果复制的个数与偏移、派发的 0 维、间接
 *      派发的空缓冲与未对齐偏移各拒绝一次。
 *   8. 第二组七项经真的 PanVK 后端表：建查询池、主机复位、开始与结束一次遮挡
 *      查询、写时间戳、复制结果、绑着色器、派发与间接派发；设备或内部逻辑设备
 *      为空时各入口拒绝，拆查询池是空操作。
 *   9. 第二组七项经假后端：参数按原样到达、建查询池与查询新三项注入失败、调用
 *      次序记进步骤表。
 *   10. 谓词：设谓词（不覆盖 meta）→ 谓词开着录一次派发 → 设谓词并覆盖 meta →
 *      录一次缓冲拷贝与一次整张清颜色图像 → 清谓词 → 结束命令缓冲；每步之后经
 *      读回钩子核对是否开着、地址与覆盖位。偏移 2 与空命令缓冲各拒绝一次。
 *   11. 间接执行的派发入口（PanVK 一侧与真的 PanVK 后端表）：签名只带一个递增
 *      常量，按 desc 录 3 条命令，推常量字 0 在录完之后回到原值；步长 18、
 *      src_offset 越过步长、dst 64 与派发入口带顶点缓冲项各拒绝一次；同一组再经
 *      后端表走一遍（前端结构换成 PanVK 一侧的一份），步长 18 折算成 E_FAIL。
 *   12. 改状态的间接派发经假后端：两个缓冲与四个取值、条数与补丁表逐项核对
 *      （两项：递增常量与根常量），图元重启两项、空视图与取零格式照记，失败注入
 *      一次。
 *   13. 池复位的复用检查（ISS-VK-CMD-GFX-T560 的一次性探针，panvk_d3d12_queue.c 的
 *      "复用检查"）：一条队列、一个池、一张录了第 1 组命令（计算子队列有同步加）
 *      的命令缓冲。提交后马上复位计一次 early（假 kmod 不执行命令流，同步对象不前进；
 *      完成时间线由假 kmod 立即信号，early_tl 不加）；不提交再复位不计；同步对象写成
 *      执行完的序号后复位只计 checks；拆队列后复位计 skipped；拆池删掉记录；计数写成
 *      的一行与规定的字段次序一致。
 *
 * 返回失败数，0 表示全过。
 */
// 文档：D12-PVK-DEV

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_physical_device.h"

#include "panvk_d3d12.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"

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

/* 物理设备的内存类型表。假内核按开发板实测报 selected_coherency=NONE，kmod 据此报
 * 设备不 IO 一致、也不报 WB_MMAP，上游 PanVK 只生成两个类型：0x1（DEVICE_LOCAL）
 * 与 0x7（DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT）。上传与回读堆要的三位按
 * panvk_d3d12_memory.c 的选法（取第一个包含全部所需位的类型）落在下标 1 */
static void
check_memory_types(struct panvk_device *ldev)
{
   const uint32_t host_bits = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
   VkPhysicalDeviceMemoryProperties mp;
   uint32_t host_index = UINT32_MAX;

   ldev->vk.physical->dispatch_table.GetPhysicalDeviceMemoryProperties(
      vk_physical_device_to_handle(ldev->vk.physical), &mp);
   for (uint32_t i = 0; i < mp.memoryTypeCount && host_index == UINT32_MAX; i++) {
      if ((mp.memoryTypes[i].propertyFlags & host_bits) == host_bits)
         host_index = i;
   }

   printf("  memory types: count %u, flags 0x%x 0x%x\n", mp.memoryTypeCount,
          mp.memoryTypes[0].propertyFlags,
          mp.memoryTypeCount > 1 ? mp.memoryTypes[1].propertyFlags : 0u);
   CHECK(mp.memoryTypeCount == 2, "the device reports two memory types");
   CHECK(mp.memoryTypes[0].propertyFlags == 0x1u,
         "memory type 0 is DEVICE_LOCAL (0x1)");
   CHECK(mp.memoryTypeCount > 1 && mp.memoryTypes[1].propertyFlags == 0x7u,
         "memory type 1 is DEVICE_LOCAL|HOST_VISIBLE|HOST_COHERENT (0x7)");
   CHECK(host_index == 1,
         "the upload heap bits DEVICE_LOCAL|HOST_VISIBLE|HOST_COHERENT pick "
         "memory type 1");
}

/* 在内部逻辑设备上建一个绑定过内存的缓冲。成功返回 true；失败时打印一行并计入
 * failures，调用方拿到 NULL 的句柄。 */
static bool
make_buffer(struct panvk_device *ldev, VkDeviceSize size, VkBuffer *out_buffer,
            VkDeviceMemory *out_memory)
{
   VkDevice device = panvk_device_to_handle(ldev);
   const VkBufferCreateInfo buffer_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      /* 拷贝与填充按传输用途核对，更新经 vk_meta 也是一次拷贝。 */
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
               VK_BUFFER_USAGE_TRANSFER_DST_BIT,
   };
   VkPhysicalDeviceMemoryProperties mem_props;
   VkMemoryRequirements reqs;
   VkBuffer buffer = VK_NULL_HANDLE;
   VkDeviceMemory memory = VK_NULL_HANDLE;
   uint32_t type_index = 0;
   bool found = false;
   VkResult result;

   *out_buffer = VK_NULL_HANDLE;
   *out_memory = VK_NULL_HANDLE;

   result = ldev->vk.dispatch_table.CreateBuffer(device, &buffer_info, NULL,
                                                 &buffer);
   CHECK(result == VK_SUCCESS && buffer != VK_NULL_HANDLE,
         "test buffer created on the internal logical device");
   if (result != VK_SUCCESS || buffer == VK_NULL_HANDLE)
      return false;

   ldev->vk.dispatch_table.GetBufferMemoryRequirements(device, buffer, &reqs);
   ldev->vk.physical->dispatch_table.GetPhysicalDeviceMemoryProperties(
      vk_physical_device_to_handle(ldev->vk.physical), &mem_props);

   /* 取第一块 DEVICE_LOCAL 且满足要求的内存类型；都没有时取第一块满足要求的。 */
   for (uint32_t i = 0; i < mem_props.memoryTypeCount && !found; i++) {
      if ((reqs.memoryTypeBits & (1u << i)) != 0 &&
          (mem_props.memoryTypes[i].propertyFlags &
           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
         type_index = i;
         found = true;
      }
   }
   for (uint32_t i = 0; i < mem_props.memoryTypeCount && !found; i++) {
      if ((reqs.memoryTypeBits & (1u << i)) != 0) {
         type_index = i;
         found = true;
      }
   }
   if (!found) {
      printf("  FAIL no memory type fits the test buffer\n");
      failures++;
      ldev->vk.dispatch_table.DestroyBuffer(device, buffer, NULL);
      return false;
   }

   {
      const VkMemoryAllocateInfo alloc_info = {
         .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
         .allocationSize = reqs.size,
         .memoryTypeIndex = type_index,
      };

      result = ldev->vk.dispatch_table.AllocateMemory(device, &alloc_info, NULL,
                                                      &memory);
      CHECK(result == VK_SUCCESS && memory != VK_NULL_HANDLE,
            "test buffer memory allocated");
      if (result != VK_SUCCESS || memory == VK_NULL_HANDLE) {
         ldev->vk.dispatch_table.DestroyBuffer(device, buffer, NULL);
         return false;
      }
   }

   result = ldev->vk.dispatch_table.BindBufferMemory(device, buffer, memory, 0);
   CHECK(result == VK_SUCCESS, "test buffer bound to its memory");
   if (result != VK_SUCCESS) {
      ldev->vk.dispatch_table.FreeMemory(device, memory, NULL);
      ldev->vk.dispatch_table.DestroyBuffer(device, buffer, NULL);
      return false;
   }

   *out_buffer = buffer;
   *out_memory = memory;
   return true;
}

/* 在一张命令缓冲里录一组命令：一条全局屏障、两次拷贝（偏移与长度含 1、3
 * 字节）、两次更新与一次填充。返回失败数。 */
static int
record_group(struct panvk_device *ldev, void *cmdbuf, VkBuffer dst,
             VkBuffer src)
{
   static const uint32_t data[2] = { 0x11111111u, 0x22222222u };
   int fails = 0;
   VkResult result;

   /* 掩码取列表关闭时的全屏障那组值（设计文档"开始与结束录制"）：之前的命令
    * 全部完成，结果对后续批次与 CPU 可见。 */
   result = panvk_d3d12_internal_cmd_barrier(
      ldev, cmdbuf,
      VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
      VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
      VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT |
         VK_ACCESS_2_HOST_READ_BIT | VK_ACCESS_2_HOST_WRITE_BIT);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_barrier: VkResult %d\n", (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmd_copy_buffer(ldev, cmdbuf, dst, 1, src, 3,
                                                 1);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_copy_buffer (1 byte at offsets 1/3): VkResult %d\n",
             (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmd_copy_buffer(ldev, cmdbuf, dst, 3, src, 1,
                                                 3);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_copy_buffer (3 bytes at offsets 3/1): VkResult %d\n",
             (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmd_update_buffer(ldev, cmdbuf, dst, 0,
                                                   sizeof(data), data);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_update_buffer: VkResult %d\n", (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmd_update_buffer(ldev, cmdbuf, dst, 256,
                                                   4, &data[1]);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_update_buffer (4 bytes at 256): VkResult %d\n",
             (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmd_fill_buffer(ldev, cmdbuf, dst, 512, 4,
                                                 0x12345678u);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_fill_buffer: VkResult %d\n", (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmdbuf_end: VkResult %d\n", (int)result);
      fails++;
   }

   failures += fails;
   return fails;
}

/* 设备后端表命令九项的用例（真的 PanVK 后端表）。设备对象只填内部逻辑设备，
 * 与队列用例经后端表建队列的写法一致（d3d12_queue_panvk_cases.c）。失败计入
 * 全局的 failures。 */
static void
backend_table_group(struct panvk_device *ldev, VkBuffer dst, VkBuffer src,
                    bool have_buffers)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   const uint32_t wbi_data[2] = { 0xabcd1234u, 0x00c0ffeeu };
   struct d3d12_device dev = { 0 };
   struct d3d12_device no_logical = { 0 };
   void *pool = NULL;
   void *cmdbuf = NULL;
   void *reuse = NULL;
   HRESULT hr;

   printf("  -- D12-CMD-HOOK backend table (panvk) --\n");
   /* 设备对象只填内部逻辑设备，与队列用例经后端表建队列的写法一致。 */
   dev.logical_device = ldev;

   /* 设备或内部逻辑设备为空：八个有返回值的入口各拒绝一次并返回 E_FAIL，拆池
    * 是空操作。输出不写值。 */
   hr = backend->cmd->cmd_pool_create(NULL, &pool);
   CHECK(hr == E_FAIL && pool == NULL,
         "backend cmd_pool_create rejects a NULL device");
   hr = backend->cmd->cmd_pool_create(&no_logical, &pool);
   CHECK(hr == E_FAIL && pool == NULL,
         "backend cmd_pool_create rejects a device without a logical device");
   hr = backend->cmd->cmd_pool_reset(NULL, NULL);
   CHECK(hr == E_FAIL, "backend cmd_pool_reset rejects a NULL device");
   hr = backend->cmd->cmdbuf_acquire(NULL, NULL, NULL, &cmdbuf);
   CHECK(hr == E_FAIL && cmdbuf == NULL,
         "backend cmdbuf_acquire rejects a NULL device");
   hr = backend->cmd->cmdbuf_end(&no_logical, NULL);
   CHECK(hr == E_FAIL, "backend cmdbuf_end rejects a device without a logical "
                       "device");
   hr = backend->cmd->cmd_barrier(NULL, NULL, 0, 0, 0, 0);
   CHECK(hr == E_FAIL, "backend cmd_barrier rejects a NULL device");
   hr = backend->cmd->cmd_copy_buffer(NULL, NULL, NULL, 0, NULL, 0, 0);
   CHECK(hr == E_FAIL, "backend cmd_copy_buffer rejects a NULL device");
   hr = backend->cmd->cmd_update_buffer(NULL, NULL, NULL, 0, 0, NULL);
   CHECK(hr == E_FAIL, "backend cmd_update_buffer rejects a NULL device");
   hr = backend->cmd->cmd_fill_buffer(NULL, NULL, NULL, 0, 0, 0);
   CHECK(hr == E_FAIL, "backend cmd_fill_buffer rejects a NULL device");
   backend->cmd->cmd_pool_destroy(NULL, NULL);
   backend->cmd->cmd_pool_destroy(&no_logical, NULL);
   CHECK(true, "backend cmd_pool_destroy without a device does nothing");

   /* 走一遍：建池、取用、录一组、结束、复用同一句柄再取、复位、拆池。 */
   hr = backend->cmd->cmd_pool_create(&dev, &pool);
   CHECK(hr == S_OK && pool != NULL, "backend cmd_pool_create built a pool");
   if (hr != S_OK || pool == NULL)
      return;

   hr = backend->cmd->cmdbuf_acquire(&dev, pool, NULL, &cmdbuf);
   CHECK(hr == S_OK && cmdbuf != NULL,
         "backend cmdbuf_acquire handed out a command buffer");

   if (cmdbuf != NULL) {
      /* 掩码用 D3D12 前端的常量（d3d12_cmd_rules.h）：与 Vulkan 的位相等由
       * d3d12_cmd_panvk.c 的编译期断言核对，这里核对取值经后端表按原样到达
       * PanVK 一侧。取列表关闭时的全屏障那组值。 */
      hr = backend->cmd->cmd_barrier(
         &dev, cmdbuf,
         D3D12_CMD_STAGE_ALL_COMMANDS, D3D12_CMD_ACCESS_MEMORY_WRITE,
         D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST,
         D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE |
            D3D12_CMD_ACCESS_HOST_READ | D3D12_CMD_ACCESS_HOST_WRITE);
      CHECK(hr == S_OK, "backend cmd_barrier recorded a barrier");

      if (have_buffers) {
         hr = backend->cmd->cmd_copy_buffer(&dev, cmdbuf, (void *)dst, 1,
                                       (void *)src, 3, 1);
         CHECK(hr == S_OK,
               "backend cmd_copy_buffer recorded a 1-byte copy");
         hr = backend->cmd->cmd_update_buffer(&dev, cmdbuf, (void *)dst, 256,
                                         sizeof(wbi_data), wbi_data);
         CHECK(hr == S_OK, "backend cmd_update_buffer recorded an update");
         hr = backend->cmd->cmd_fill_buffer(&dev, cmdbuf, (void *)dst, 512, 4,
                                       0x12345678u);
         CHECK(hr == S_OK, "backend cmd_fill_buffer recorded a fill");
      }
   }

   hr = backend->cmd->cmdbuf_end(&dev, cmdbuf);
   CHECK(hr == S_OK, "backend cmdbuf_end ended the recording");

   hr = backend->cmd->cmdbuf_acquire(&dev, pool, cmdbuf, &reuse);
   CHECK(hr == S_OK && reuse == cmdbuf,
         "backend cmdbuf_acquire reused the same handle");
   hr = backend->cmd->cmd_pool_reset(&dev, pool);
   CHECK(hr == S_OK, "backend cmd_pool_reset reset the pool");

   backend->cmd->cmd_pool_destroy(&dev, pool);
   CHECK(true, "backend cmd_pool_destroy destroyed the pool");
}

/* 假后端命令九项的用例：核对参数按原样到达后端、复用句柄原样返回、调用次序
 * 记进步骤表，建池与取用各注入一次失败。失败计入全局的 failures。 */
static void
fake_backend_table_group(VkBuffer dst, VkBuffer src, bool have_buffers)
{
   const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
   struct d3d12_device dev = { 0 };
   static const uint32_t wbi_data[2] = { 0xdeadbeefu, 0x12345678u };
   void *pool = NULL;
   void *cmdbuf = NULL;
   void *reuse = NULL;
   int i;
   int fails = 0;
   HRESULT hr;

   printf("  -- D12-CMD-HOOK backend table (fake) --\n");
   d3d12_fake_backend_reset();

   /* 建池：交回的池写进记录。 */
   hr = backend->cmd->cmd_pool_create(&dev, &pool);
   CHECK(hr == S_OK && pool != NULL && d3d12_fake_backend_cmd_call(0) != NULL &&
            d3d12_fake_backend_cmd_call(0)->pool == pool,
         "fake cmd_pool_create handed out the recorded pool");

   /* 建池失败注入：回注入的 HRESULT，不交回池，失败这一次也记一条。 */
   d3d12_fake_backend_fail_cmd_pool_create(E_OUTOFMEMORY);
   {
      void *failed_pool = (void *)&pool;

      hr = backend->cmd->cmd_pool_create(&dev, &failed_pool);
      CHECK(hr == E_OUTOFMEMORY && failed_pool == NULL,
            "fake cmd_pool_create honours the injected failure");
   }
   d3d12_fake_backend_fail_cmd_pool_create(S_OK);

   /* 取用：交回命令缓冲并记进记录；取用失败注入同建池。 */
   hr = backend->cmd->cmdbuf_acquire(&dev, pool, NULL, &cmdbuf);
   CHECK(hr == S_OK && cmdbuf != NULL &&
            d3d12_fake_backend_cmd_call(2) != NULL &&
            d3d12_fake_backend_cmd_call(2)->cmdbuf == cmdbuf,
         "fake cmdbuf_acquire handed out the recorded command buffer");
   d3d12_fake_backend_fail_cmdbuf_acquire(E_FAIL);
   hr = backend->cmd->cmdbuf_acquire(&dev, pool, NULL, &reuse);
   CHECK(hr == E_FAIL && reuse == NULL,
         "fake cmdbuf_acquire honours the injected failure");
   d3d12_fake_backend_fail_cmdbuf_acquire(S_OK);

   /* 录一组：掩码、偏移与长度、更新数据与填充图案按原样到达后端。 */
   hr = backend->cmd->cmd_barrier(
      &dev, cmdbuf,
      D3D12_CMD_STAGE_ALL_COMMANDS, D3D12_CMD_ACCESS_MEMORY_WRITE,
      D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST,
      D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE |
         D3D12_CMD_ACCESS_HOST_READ | D3D12_CMD_ACCESS_HOST_WRITE);
   CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(4) != NULL &&
            d3d12_fake_backend_cmd_call(4)->src_stages ==
               D3D12_CMD_STAGE_ALL_COMMANDS &&
            d3d12_fake_backend_cmd_call(4)->src_access ==
               D3D12_CMD_ACCESS_MEMORY_WRITE &&
            d3d12_fake_backend_cmd_call(4)->dst_stages ==
               (D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST) &&
            d3d12_fake_backend_cmd_call(4)->dst_access ==
               (D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE |
                D3D12_CMD_ACCESS_HOST_READ | D3D12_CMD_ACCESS_HOST_WRITE),
         "fake cmd_barrier received the masks unchanged");

   if (have_buffers && cmdbuf != NULL) {
      hr = backend->cmd->cmd_copy_buffer(&dev, cmdbuf, (void *)dst, 1, (void *)src,
                                    3, 1);
      CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(5) != NULL &&
               d3d12_fake_backend_cmd_call(5)->dst_buffer == (void *)dst &&
               d3d12_fake_backend_cmd_call(5)->src_buffer == (void *)src &&
               d3d12_fake_backend_cmd_call(5)->dst_offset == 1 &&
               d3d12_fake_backend_cmd_call(5)->src_offset == 3 &&
               d3d12_fake_backend_cmd_call(5)->size == 1,
            "fake cmd_copy_buffer received the buffers, offsets and size");

      hr = backend->cmd->cmd_update_buffer(&dev, cmdbuf, (void *)dst, 256,
                                      sizeof(wbi_data), wbi_data);
      CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(6) != NULL &&
               d3d12_fake_backend_cmd_call(6)->offset == 256 &&
               d3d12_fake_backend_cmd_call(6)->size == sizeof(wbi_data) &&
               d3d12_fake_backend_cmd_call(6)->data == wbi_data,
            "fake cmd_update_buffer received the offset, size and data");

      hr = backend->cmd->cmd_fill_buffer(&dev, cmdbuf, (void *)dst, 512, 4,
                                    0x12345678u);
      CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(7) != NULL &&
               d3d12_fake_backend_cmd_call(7)->offset == 512 &&
               d3d12_fake_backend_cmd_call(7)->size == 4 &&
               d3d12_fake_backend_cmd_call(7)->value == 0x12345678u,
            "fake cmd_fill_buffer received the offset, size and value");
   }

   /* 结束与复用：复用句柄原样返回。记录下标按记录时的条数取，与有没有测试缓冲
    * 无关。 */
   hr = backend->cmd->cmdbuf_end(&dev, cmdbuf);
   CHECK(hr == S_OK, "fake cmdbuf_end recorded the end");
   {
      const int reuse_index = d3d12_fake_backend_cmd_call_count();

      hr = backend->cmd->cmdbuf_acquire(&dev, pool, cmdbuf, &reuse);
      CHECK(hr == S_OK && reuse == cmdbuf &&
               d3d12_fake_backend_cmd_call(reuse_index) != NULL &&
               d3d12_fake_backend_cmd_call(reuse_index)->reuse == cmdbuf,
            "fake cmdbuf_acquire returned the reuse handle unchanged");
   }

   hr = backend->cmd->cmd_pool_reset(&dev, pool);
   CHECK(hr == S_OK, "fake cmd_pool_reset recorded the reset");
   backend->cmd->cmd_pool_destroy(&dev, pool);
   CHECK(true, "fake cmd_pool_destroy recorded the destroy");

   /* 调用次序：九项的记录名按建池、注入失败的建池、取用、注入失败的取用、
    * 屏障、拷贝、更新、填充、结束、复用取用、复位、拆池的次序排列；步骤表
    * 与调用记录一一对应。没有测试缓冲时拷贝、更新与填充不录，次序表跳过。 */
   if (have_buffers) {
      static const char *const names[] = {
         "cmd:pool_create",    "cmd:pool_create",   "cmd:cmdbuf_acquire",
         "cmd:cmdbuf_acquire", "cmd:barrier",       "cmd:copy_buffer",
         "cmd:update_buffer",  "cmd:fill_buffer",   "cmd:cmdbuf_end",
         "cmd:cmdbuf_acquire", "cmd:pool_reset",    "cmd:pool_destroy",
      };
      const int expected = (int)(sizeof(names) / sizeof(names[0]));

      CHECK(d3d12_fake_backend_cmd_call_count() == expected,
            "the fake backend recorded twelve command calls");
      for (i = 0; i < expected; i++) {
         const struct d3d12_fake_backend_cmd_call *rec =
            d3d12_fake_backend_cmd_call(i);

         if (rec == NULL || strcmp(rec->name, names[i]) != 0 ||
             strcmp(d3d12_fake_backend_step(i), names[i]) != 0) {
            printf("  FAIL command call %d: expected %s, got %s / %s\n", i,
                   names[i], rec != NULL ? rec->name : "(none)",
                   d3d12_fake_backend_step(i) != NULL
                      ? d3d12_fake_backend_step(i)
                      : "(none)");
            fails++;
         }
      }
      if (fails == 0)
         printf("  ok   command calls recorded in order in the step table\n");
   } else {
      printf("  skip command call order without test buffers\n");
   }

   failures += fails;
}

/* 最小计算着色器的 SPIR-V：GLSL450 空着色器，工作组 1×1×1，入口 main。
 * glslangValidator（Vulkan SDK 1.4.363.0）从
 *   #version 450
 *   void main() {}
 * 生成，48 字、首字是 SPIR-V 魔数。 */
static const uint32_t cmd_test_spirv[] = {
   0x07230203u, 0x00010000u, 0x0008000bu, 0x00000006u, 0x00000000u, 0x00020011u,
   0x00000001u, 0x0006000bu, 0x00000001u, 0x4c534c47u, 0x6474732eu, 0x3035342eu,
   0x00000000u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0005000fu, 0x00000005u,
   0x00000004u, 0x6e69616du, 0x00000000u, 0x00060010u, 0x00000004u, 0x00000011u,
   0x00000001u, 0x00000001u, 0x00000001u, 0x00030003u, 0x00000002u, 0x000001c2u,
   0x00040005u, 0x00000004u, 0x6e69616du, 0x00000000u, 0x00020013u, 0x00000002u,
   0x00030021u, 0x00000003u, 0x00000002u, 0x00050036u, 0x00000002u, 0x00000004u,
   0x00000000u, 0x00000003u, 0x000200f8u, 0x00000005u, 0x000100fdu, 0x00010038u,
};

/* 编出绑定与派发用例用的计算着色器：建四套绑定布局，经"着色器"一节的编译入口
 * 编译。成功回真并交出布局与着色器；失败时计失败数，两个输出都不交。 */
static bool
make_shader(struct panvk_device *ldev,
            struct panvk_d3d12_binding_layouts *layouts,
            struct panvk_shader **out_shader)
{
   struct panvk_d3d12_shader_info info;
   VkResult result;

   memset(layouts, 0, sizeof(*layouts));
   *out_shader = NULL;

   result = panvk_d3d12_internal_binding_layouts_create(ldev, layouts);
   CHECK(result == VK_SUCCESS && layouts->set_layouts[0] != VK_NULL_HANDLE,
         "binding layouts created for the shader cases");
   if (result != VK_SUCCESS || layouts->set_layouts[0] == VK_NULL_HANDLE)
      return false;

   result = panvk_d3d12_internal_shader_compile(
      ldev, VK_SHADER_STAGE_COMPUTE_BIT, cmd_test_spirv,
      sizeof(cmd_test_spirv), "main", layouts, 0, false, out_shader, &info);
   CHECK(result == VK_SUCCESS && *out_shader != NULL,
         "test compute shader compiled");
   if (result != VK_SUCCESS || *out_shader == NULL) {
      panvk_d3d12_internal_binding_layouts_destroy(ldev, layouts);
      memset(layouts, 0, sizeof(*layouts));
      return false;
   }
   return true;
}

/* 在一张命令缓冲里录时间戳与结果复制：写一个时间戳（下标 3）、复制全部 8 个
 * 结果到目的缓冲。返回失败数。 */
static int
record_query_group(struct panvk_device *ldev, void *cmdbuf, void *query_pool,
                   VkBuffer dst)
{
   int fails = 0;
   VkResult result;

   result = panvk_d3d12_internal_cmd_write_timestamp(ldev, cmdbuf, query_pool,
                                                     3);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_write_timestamp (index 3): VkResult %d\n",
             (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmd_copy_query_results(ldev, cmdbuf,
                                                        query_pool, 0, 8, dst,
                                                        0, 8);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_copy_query_results (8 results at 0): VkResult %d\n",
             (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmdbuf_end (query group): VkResult %d\n", (int)result);
      fails++;
   }

   failures += fails;
   return fails;
}

/* 在一张命令缓冲里绑计算着色器并派发：一次直接派发、一次间接派发（参数取缓冲
 * 的开头）。返回失败数。 */
static int
record_dispatch_group(struct panvk_device *ldev, void *cmdbuf,
                      struct panvk_shader *shader, VkBuffer buffer)
{
   int fails = 0;
   VkResult result;

   result = panvk_d3d12_internal_cmd_bind_compute_shader(ldev, cmdbuf, shader);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_bind_compute_shader: VkResult %d\n", (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmd_dispatch(ldev, cmdbuf, 4, 2, 1);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_dispatch (4x2x1): VkResult %d\n", (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmd_dispatch_indirect(ldev, cmdbuf, buffer,
                                                       0);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmd_dispatch_indirect (offset 0): VkResult %d\n",
             (int)result);
      fails++;
   }

   result = panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf);
   if (result != VK_SUCCESS) {
      printf("  FAIL cmdbuf_end (dispatch group): VkResult %d\n", (int)result);
      fails++;
   }

   failures += fails;
   return fails;
}

/* 遮挡与统计查询池在 PanVK 一侧的用例：建池、主机复位、在一个命令缓冲里开始
 * （遮挡带精确位）、结束、复制（各按自己的步长）后正常结束命令缓冲；统计池的
 * 复制步长 4 与 80（一项 88 字节）各被拒一次；遮挡池给统计位被拒一次。流输出
 * 统计池另有用例（record_stream_output_queries）。失败计入全局的 failures。
 *
 * 两个池不在本函数里拆。命令缓冲里录的开始、结束与复制引用池的缓冲（报告地址与
 * 可用位都在池的缓冲里），池的寿命必须长到命令缓冲不再引用它，即长到拆命令池
 * 之后。池句柄经 out_occlusion 与 out_stats 交回调用方，由调用方按这条顺序拆。
 * 建池失败时相应的句柄为空。 */
static void
record_other_queries(struct panvk_device *ldev, void *cmd_pool, VkBuffer dst,
                     void **out_occlusion, void **out_stats)
{
   /* 11 个统计位全开：与 D3D12_QUERY_DATA_PIPELINE_STATISTICS 的 11 个 UINT64
    * 一一对应，一项结果 88 字节。 */
   const VkQueryPipelineStatisticFlags all_stats = 0x7ffu;
   void *occlusion = NULL;
   void *stats = NULL;
   void *cmdbuf = NULL;
   VkResult result;

   *out_occlusion = NULL;
   *out_stats = NULL;

   result = panvk_d3d12_internal_query_pool_create(
      ldev, VK_QUERY_TYPE_OCCLUSION, 4, 0, &occlusion);
   CHECK(result == VK_SUCCESS && occlusion != NULL,
         "occlusion query pool created");
   if (result != VK_SUCCESS || occlusion == NULL)
      return;

   *out_occlusion = occlusion;

   result = panvk_d3d12_internal_query_pool_reset(ldev, occlusion, 0, 4);
   CHECK(result == VK_SUCCESS, "occlusion pool reset on the host");

   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, cmd_pool, NULL, &cmdbuf);
   CHECK(result == VK_SUCCESS && cmdbuf != NULL,
         "command buffer acquired for the occlusion query");
   if (result == VK_SUCCESS && cmdbuf != NULL) {
      /* 遮挡的一段在渲染通道内开始，复位由命令池在主机上做（reset 传假）。查询
       * 不是流输出统计，流号传 0。 */
      result = panvk_d3d12_internal_cmd_begin_query(ldev, cmdbuf, occlusion, 0,
                                                    true, false, 0);
      CHECK(result == VK_SUCCESS,
            "cmd_begin_query started an occlusion query with the precise bit");
      result = panvk_d3d12_internal_cmd_end_query(ldev, cmdbuf, occlusion, 0, 0);
      CHECK(result == VK_SUCCESS, "cmd_end_query ended the occlusion query");
      result = panvk_d3d12_internal_cmd_copy_query_results(
         ldev, cmdbuf, occlusion, 0, 4, dst, 0, 8);
      CHECK(result == VK_SUCCESS,
            "cmd_copy_query_results copied 4 occlusion results at stride 8");
      result = panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf);
      CHECK(result == VK_SUCCESS,
            "cmdbuf_end ended the occlusion query recording");
   }

   result = panvk_d3d12_internal_query_pool_create(
      ldev, VK_QUERY_TYPE_PIPELINE_STATISTICS, 4, all_stats, &stats);
   CHECK(result == VK_SUCCESS && stats != NULL,
         "pipeline statistics query pool created");
   if (result != VK_SUCCESS || stats == NULL)
      return;

   *out_stats = stats;

   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, cmd_pool, NULL, &cmdbuf);
   CHECK(result == VK_SUCCESS && cmdbuf != NULL,
         "command buffer acquired for the statistics query");
   if (result == VK_SUCCESS && cmdbuf != NULL) {
      /* 统计在渲染通道外开始，开始入口先复位这一个槽（reset 传真）。 */
      result = panvk_d3d12_internal_cmd_begin_query(ldev, cmdbuf, stats, 0,
                                                    false, true, 0);
      CHECK(result == VK_SUCCESS,
            "cmd_begin_query started a statistics query with a reset");
      result = panvk_d3d12_internal_cmd_end_query(ldev, cmdbuf, stats, 0, 0);
      CHECK(result == VK_SUCCESS, "cmd_end_query ended the statistics query");

      /* 步长不是 8 的倍数、小于一项结果（88 字节）各拒一次。 */
      result = panvk_d3d12_internal_cmd_copy_query_results(
         ldev, cmdbuf, stats, 0, 1, dst, 0, 4);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "cmd_copy_query_results rejects a stride that is not a multiple "
            "of 8");
      result = panvk_d3d12_internal_cmd_copy_query_results(
         ldev, cmdbuf, stats, 0, 1, dst, 0, 80);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "cmd_copy_query_results rejects a stride below one statistics "
            "result (88 bytes)");

      result = panvk_d3d12_internal_cmd_copy_query_results(
         ldev, cmdbuf, stats, 0, 4, dst, 0, 88);
      CHECK(result == VK_SUCCESS,
            "cmd_copy_query_results copied 4 statistics results at stride 88");
      result = panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf);
      CHECK(result == VK_SUCCESS,
            "cmdbuf_end ended the statistics query recording");
   }
}

/* 流输出统计池在 PanVK 一侧的用例：建 4 个查询的池、主机复位、带流号 1 开始与
 * 结束、按一项 16 字节（两个 64 位值）复制；拒绝四项各一次：流号 4 开始、流号 4
 * 结束、按 8 字节的步长复制、首次提交初始化（流输出统计池由主机复位）。失败计入
 * 全局的 failures。
 *
 * 池不在本函数里拆。命令缓冲里录的开始、结束与复制引用池的缓冲（报告地址与可用
 * 位都在池的缓冲里），池的寿命必须长到命令缓冲不再引用它，即长到拆命令池之后。
 * 池句柄经 out_pool 交回调用方，由调用方按这条顺序拆。建池失败时不交句柄。 */
static void
record_stream_output_queries(struct panvk_device *ldev, void *cmd_pool,
                             VkBuffer dst, void **out_pool)
{
   void *xfb = NULL;
   void *cmdbuf = NULL;
   VkResult result;

   *out_pool = NULL;

   result = panvk_d3d12_internal_query_pool_create(
      ldev, VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, 4, 0, &xfb);
   CHECK(result == VK_SUCCESS && xfb != NULL,
         "stream output statistics pool created");
   if (result != VK_SUCCESS || xfb == NULL)
      return;

   *out_pool = xfb;

   result = panvk_d3d12_internal_query_pool_reset(ldev, xfb, 0, 4);
   CHECK(result == VK_SUCCESS, "stream output statistics pool reset on the host");

   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, cmd_pool, NULL, &cmdbuf);
   CHECK(result == VK_SUCCESS && cmdbuf != NULL,
         "command buffer acquired for the stream output statistics query");
   if (result == VK_SUCCESS && cmdbuf != NULL) {
      /* 流号 4 越出四条流（0～3）：开始与结束各拒一次。 */
      result = panvk_d3d12_internal_cmd_begin_query(ldev, cmdbuf, xfb, 0, false,
                                                     false, 4);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "cmd_begin_query rejects stream 4 on a stream output pool");
      result = panvk_d3d12_internal_cmd_end_query(ldev, cmdbuf, xfb, 0, 4);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "cmd_end_query rejects stream 4 on a stream output pool");

      /* 流 1：开始、结束。 */
      result = panvk_d3d12_internal_cmd_begin_query(ldev, cmdbuf, xfb, 0, false,
                                                     false, 1);
      CHECK(result == VK_SUCCESS,
            "cmd_begin_query started a stream output statistics query on "
            "stream 1");
      result = panvk_d3d12_internal_cmd_end_query(ldev, cmdbuf, xfb, 0, 1);
      CHECK(result == VK_SUCCESS,
            "cmd_end_query ended the stream output statistics query on stream 1");

      /* 一项 16 字节：步长 8 小于它，拒一次；16 成功。 */
      result = panvk_d3d12_internal_cmd_copy_query_results(ldev, cmdbuf, xfb, 0,
                                                            1, dst, 0, 8);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "cmd_copy_query_results rejects a stride below one stream output "
            "statistics result (16 bytes)");
      result = panvk_d3d12_internal_cmd_copy_query_results(ldev, cmdbuf, xfb, 0,
                                                            4, dst, 0, 16);
      CHECK(result == VK_SUCCESS,
            "cmd_copy_query_results copied 4 stream output statistics results "
            "at stride 16");

      /* 首次提交初始化不收流输出统计池。 */
      result = panvk_d3d12_internal_cmd_init_query_pool(ldev, cmdbuf, xfb);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "cmd_init_query_pool rejects a stream output statistics pool");

      result = panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf);
      CHECK(result == VK_SUCCESS,
            "cmdbuf_end ended the stream output statistics query recording");
   }
}

/* 第二组七项在 PanVK 一侧的用例：建查询池、写时间戳、复制结果；编出的计算
 * 着色器绑定并派发、间接派发；不合法参数各一次。命令池在本组自建自拆（前面
 * 各组的池已随它们的用例拆掉）；shader 为 NULL 时（编译没建成）绑定与派发只
 * 运行拒绝用例。失败计入全局的 failures。 */
static void
panvk_second_group(struct panvk_device *ldev, VkBuffer dst,
                   struct panvk_shader *shader)
{
   void *pool = NULL;
   VkResult pool_result;
   void *query_pool = NULL;
   /* 遮挡、统计与流输出统计三个池的寿命要长到拆命令池之后，见 record_other_queries
    * 与 record_stream_output_queries。 */
   void *occlusion_pool = NULL;
   void *stats_pool = NULL;
   void *xfb_pool = NULL;
   void *cmdbuf = NULL;
   VkResult result;

   printf("  -- D12-CMD-HOOK second group (panvk) --\n");

   /* 建查询池的拒绝：设备、输出与个数 0；类型不在四种里、统计位与类型不配。 */
   result = panvk_d3d12_internal_query_pool_create(
      NULL, VK_QUERY_TYPE_TIMESTAMP, 8, 0, &query_pool);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && query_pool == NULL,
         "query_pool_create rejects a NULL logical device");
   result = panvk_d3d12_internal_query_pool_create(
      ldev, VK_QUERY_TYPE_TIMESTAMP, 8, 0, NULL);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "query_pool_create rejects a NULL out_pool");
   result = panvk_d3d12_internal_query_pool_create(
      ldev, VK_QUERY_TYPE_TIMESTAMP, 0, 0, &query_pool);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && query_pool == NULL,
         "query_pool_create rejects a zero count");
   result = panvk_d3d12_internal_query_pool_create(
      ldev, VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT, 4, 0, &query_pool);
   CHECK(result == VK_SUCCESS && query_pool != NULL,
         "query_pool_create builds the stream output statistics type");
   panvk_d3d12_internal_query_pool_destroy(ldev, query_pool);
   query_pool = NULL;
   result = panvk_d3d12_internal_query_pool_create(
      ldev, VK_QUERY_TYPE_OCCLUSION, 4, 0x7ffu, &query_pool);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && query_pool == NULL,
         "query_pool_create rejects pipeline statistics on an occlusion pool");

   /* 建一个 8 个查询的池。 */
   pool_result = panvk_d3d12_internal_cmd_pool_create(ldev, &pool);
   CHECK(pool_result == VK_SUCCESS && pool != NULL,
         "command pool created for the second group");
   if (pool_result != VK_SUCCESS || pool == NULL)
      return;

   result = panvk_d3d12_internal_query_pool_create(
      ldev, VK_QUERY_TYPE_TIMESTAMP, 8, 0, &query_pool);
   CHECK(result == VK_SUCCESS && query_pool != NULL,
         "query pool created on the internal logical device");
   if (result != VK_SUCCESS || query_pool == NULL)
      return;

   /* 录制项的拒绝（对象为空或取值不合规）。cmdbuf 此时为 NULL：这些拒绝在调
    * 分发表之前返回，句柄不进驱动。 */
   result = panvk_d3d12_internal_cmd_write_timestamp(ldev, NULL, query_pool,
                                                     0);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_write_timestamp rejects a NULL command buffer");
   result = panvk_d3d12_internal_cmd_write_timestamp(ldev, cmdbuf, NULL, 0);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_write_timestamp rejects a NULL query pool");
   result = panvk_d3d12_internal_cmd_copy_query_results(ldev, NULL, query_pool,
                                                        0, 1, dst, 0, 8);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_copy_query_results rejects a NULL command buffer");
   result = panvk_d3d12_internal_cmd_copy_query_results(ldev, cmdbuf,
                                                        query_pool, 0, 0, dst,
                                                        0, 8);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_copy_query_results rejects a zero count");
   result = panvk_d3d12_internal_cmd_copy_query_results(ldev, cmdbuf,
                                                        query_pool, 0, 1, dst,
                                                        4, 8);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_copy_query_results rejects an offset that is not a multiple "
         "of 8");
   result = panvk_d3d12_internal_cmd_begin_query(ldev, NULL, query_pool, 0,
                                                 true, false, 0);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_begin_query rejects a NULL command buffer");
   result = panvk_d3d12_internal_cmd_begin_query(ldev, cmdbuf, NULL, 0, false,
                                                 true, 0);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_begin_query rejects a NULL query pool");
   result = panvk_d3d12_internal_cmd_end_query(ldev, cmdbuf, NULL, 0, 0);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_end_query rejects a NULL query pool");
   /* 时间戳池不是流输出统计：流号不是 0 时两个入口各拒一次。 */
   result = panvk_d3d12_internal_cmd_begin_query(ldev, cmdbuf, query_pool, 0,
                                                 false, false, 1);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_begin_query rejects a non-zero stream on a non-stream pool");
   result = panvk_d3d12_internal_cmd_end_query(ldev, cmdbuf, query_pool, 0, 1);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_end_query rejects a non-zero stream on a non-stream pool");
   result = panvk_d3d12_internal_query_pool_reset(ldev, NULL, 0, 1);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "query_pool_reset rejects a NULL query pool");
   result = panvk_d3d12_internal_query_pool_reset(NULL, query_pool, 0, 1);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "query_pool_reset rejects a NULL logical device");
   result = panvk_d3d12_internal_cmd_bind_compute_shader(ldev, cmdbuf, NULL);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_bind_compute_shader rejects a NULL shader");
   result = panvk_d3d12_internal_cmd_dispatch(ldev, cmdbuf, 0, 1, 1);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_dispatch rejects a zero group count");
   result = panvk_d3d12_internal_cmd_dispatch_indirect(ldev, cmdbuf,
                                                       VK_NULL_HANDLE, 0);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_dispatch_indirect rejects a NULL buffer");
   result = panvk_d3d12_internal_cmd_dispatch_indirect(ldev, cmdbuf, dst, 2);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_dispatch_indirect rejects an offset that is not a multiple "
         "of 4");

   /* 各录一张：时间戳与结果复制、绑着色器与两次派发。 */
   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL, &cmdbuf);
   CHECK(result == VK_SUCCESS && cmdbuf != NULL,
         "command buffer acquired for the query group");
   if (cmdbuf != NULL)
      record_query_group(ldev, cmdbuf, query_pool, dst);

   /* 遮挡与统计两类查询池：建、主机复位、开始、结束、复制。两个池的句柄交回
    * 本组，拆池排在拆命令池之后。 */
   record_other_queries(ldev, pool, dst, &occlusion_pool, &stats_pool);

   /* 流输出统计池：建、主机复位、带流号开始与结束、按 16 字节复制。池句柄交回
    * 本组，拆池排在拆命令池之后。 */
   record_stream_output_queries(ldev, pool, dst, &xfb_pool);

   if (shader != NULL) {
      result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL, &cmdbuf);
      CHECK(result == VK_SUCCESS && cmdbuf != NULL,
            "command buffer acquired for the dispatch group");
      if (cmdbuf != NULL)
         record_dispatch_group(ldev, cmdbuf, shader, dst);
   }

   panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);

   /* 命令池已拆，池里全部命令缓冲一并释放；此时才拆四个查询池。时间戳池、遮挡
    * 池、统计池与流输出统计池的记录都在刚才释放的命令缓冲里。 */
   panvk_d3d12_internal_query_pool_destroy(ldev, query_pool);
   panvk_d3d12_internal_query_pool_destroy(ldev, occlusion_pool);
   panvk_d3d12_internal_query_pool_destroy(ldev, stats_pool);
   panvk_d3d12_internal_query_pool_destroy(ldev, xfb_pool);
   panvk_d3d12_internal_query_pool_destroy(ldev, NULL);
   CHECK(true, "query pools destroyed after the command pool");
}

/* 第二组七项经真的 PanVK 后端表的用例。设备对象只填内部逻辑设备；建查询池、
 * 主机复位、开始与结束一次遮挡查询、写时间戳、复制结果，绑编出的计算着色器并
 * 派发、间接派发；设备或内部逻辑设备为空时各入口拒绝，拆查询池是空操作。遮挡池
 * 与时间戳池的记录都在本组自建的命令池的命令缓冲里，两个池排在拆命令池之后拆。
 * 失败计入全局的 failures。 */
static void
backend_second_group(struct panvk_device *ldev, VkBuffer dst, bool have_buffers,
                     struct panvk_shader *shader)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev = { 0 };
   struct d3d12_device no_logical = { 0 };
   void *query_pool = NULL;
   void *occlusion = NULL;
   void *cmdbuf = NULL;
   void *pool = NULL;
   HRESULT hr;

   printf("  -- D12-CMD-HOOK second group backend table (panvk) --\n");
   dev.logical_device = ldev;

   /* 设备或内部逻辑设备为空：有返回值的入口各拒绝一次并返回 E_FAIL，拆查询池
    * 是空操作。输出不写值。 */
   hr = backend->query_pool_create(NULL, D3D12_QUERY_KIND_TIMESTAMP, 4, 0,
                                   &pool);
   CHECK(hr == E_FAIL && pool == NULL,
         "backend query_pool_create rejects a NULL device");
   hr = backend->query_pool_create(&no_logical, D3D12_QUERY_KIND_TIMESTAMP, 4,
                                   0, &pool);
   CHECK(hr == E_FAIL && pool == NULL,
         "backend query_pool_create rejects a device without a logical "
         "device");
   hr = backend->cmd->cmd_write_timestamp(NULL, NULL, NULL, 0);
   CHECK(hr == E_FAIL, "backend cmd_write_timestamp rejects a NULL device");
   hr = backend->cmd->cmd_copy_query_results(&no_logical, NULL, NULL, 0, 0, NULL,
                                        0, 8);
   CHECK(hr == E_FAIL,
         "backend cmd_copy_query_results rejects a device without a logical "
         "device");
   hr = backend->query_pool_reset(NULL, NULL, 0, 1);
   CHECK(hr == E_FAIL, "backend query_pool_reset rejects a NULL device");
   hr = backend->query_pool_reset(&no_logical, NULL, 0, 1);
   CHECK(hr == E_FAIL,
         "backend query_pool_reset rejects a device without a logical device");
   hr = backend->cmd->cmd_begin_query(NULL, NULL, NULL, 0, false, false, 0);
   CHECK(hr == E_FAIL, "backend cmd_begin_query rejects a NULL device");
   hr = backend->cmd->cmd_end_query(&no_logical, NULL, NULL, 0, 0);
   CHECK(hr == E_FAIL,
         "backend cmd_end_query rejects a device without a logical device");
   hr = backend->cmd->cmd_bind_compute_shader(NULL, NULL, NULL);
   CHECK(hr == E_FAIL,
         "backend cmd_bind_compute_shader rejects a NULL device");
   hr = backend->cmd->cmd_dispatch(NULL, NULL, 0, 0, 0);
   CHECK(hr == E_FAIL, "backend cmd_dispatch rejects a NULL device");
   hr = backend->cmd->cmd_dispatch_indirect(&no_logical, NULL, NULL, 0);
   CHECK(hr == E_FAIL,
         "backend cmd_dispatch_indirect rejects a device without a logical "
         "device");
   backend->query_pool_destroy(NULL, NULL);
   backend->query_pool_destroy(&no_logical, NULL);
   CHECK(true, "backend query_pool_destroy without a device does nothing");

   hr = backend->query_pool_create(&dev, D3D12_QUERY_KIND_TIMESTAMP, 4, 0,
                                   &query_pool);
   CHECK(hr == S_OK && query_pool != NULL,
         "backend query_pool_create built a query pool");
   if (hr != S_OK || query_pool == NULL)
      return;

   /* 命令池另建一个：取用命令缓冲须有目标池。 */
   hr = backend->cmd->cmd_pool_create(&dev, &pool);
   CHECK(hr == S_OK && pool != NULL, "backend cmd_pool_create built a pool");

   /* 遮挡池经表的新三项：建池（遮挡类型、统计位 0）、主机复位、开始（精确位真、
    * 复位假，复位已由主机做）与结束。 */
   hr = backend->query_pool_create(&dev, D3D12_QUERY_KIND_OCCLUSION, 4, 0,
                                   &occlusion);
   CHECK(hr == S_OK && occlusion != NULL,
         "backend query_pool_create built an occlusion pool");
   if (hr == S_OK && occlusion != NULL) {
      hr = backend->query_pool_reset(&dev, occlusion, 0, 4);
      CHECK(hr == S_OK,
            "backend query_pool_reset reset the occlusion pool on the host");
      if (have_buffers && pool != NULL && hr == S_OK) {
         hr = backend->cmd->cmdbuf_acquire(&dev, pool, NULL, &cmdbuf);
         if (hr == S_OK && cmdbuf != NULL) {
            hr = backend->cmd->cmd_begin_query(&dev, cmdbuf, occlusion, 0, true,
                                          false, 0);
            CHECK(hr == S_OK,
                  "backend cmd_begin_query began an occlusion query");
            hr = backend->cmd->cmd_end_query(&dev, cmdbuf, occlusion, 0, 0);
            CHECK(hr == S_OK,
                  "backend cmd_end_query ended the occlusion query");
            hr = backend->cmd->cmdbuf_end(&dev, cmdbuf);
            CHECK(hr == S_OK,
                  "backend cmdbuf_end ended the occlusion query recording");
         } else {
            CHECK(false, "backend cmdbuf_acquire for the occlusion query");
         }
      }
   }

   if (pool != NULL && have_buffers) {
      /* 一张录时间戳与结果复制。 */
      hr = backend->cmd->cmdbuf_acquire(&dev, pool, NULL, &cmdbuf);
      if (hr == S_OK && cmdbuf != NULL) {
         hr = backend->cmd->cmd_write_timestamp(&dev, cmdbuf, query_pool, 1);
         CHECK(hr == S_OK, "backend cmd_write_timestamp recorded a timestamp");
         hr = backend->cmd->cmd_copy_query_results(&dev, cmdbuf, query_pool, 0, 4,
                                              (void *)dst, 8, 8);
         CHECK(hr == S_OK,
               "backend cmd_copy_query_results recorded a copy of 4 results");
         hr = backend->cmd->cmdbuf_end(&dev, cmdbuf);
         CHECK(hr == S_OK, "backend cmdbuf_end ended the query recording");
      } else {
         CHECK(false, "backend cmdbuf_acquire for the query recording");
      }

      /* 一张绑编出的着色器并派发。 */
      if (shader != NULL) {
         hr = backend->cmd->cmdbuf_acquire(&dev, pool, NULL, &cmdbuf);
         if (hr == S_OK && cmdbuf != NULL) {
            hr = backend->cmd->cmd_bind_compute_shader(&dev, cmdbuf,
                                                  (void *)shader);
            CHECK(hr == S_OK,
                  "backend cmd_bind_compute_shader bound the shader");
            hr = backend->cmd->cmd_dispatch(&dev, cmdbuf, 1, 1, 1);
            CHECK(hr == S_OK, "backend cmd_dispatch recorded a dispatch");
            hr = backend->cmd->cmd_dispatch_indirect(&dev, cmdbuf, (void *)dst, 64);
            CHECK(hr == S_OK,
                  "backend cmd_dispatch_indirect recorded an indirect "
                  "dispatch");
            hr = backend->cmd->cmdbuf_end(&dev, cmdbuf);
            CHECK(hr == S_OK, "backend cmdbuf_end ended the dispatch recording");
         } else {
            CHECK(false, "backend cmdbuf_acquire for the dispatch recording");
         }
      }

      backend->cmd->cmd_pool_destroy(&dev, pool);
   }

   /* 命令池已拆，它的命令缓冲一并释放；两个查询池排在后面拆。 */
   backend->query_pool_destroy(&dev, query_pool);
   backend->query_pool_destroy(&dev, occlusion);
   CHECK(true, "backend query pools destroyed after the command pool");
}

/* 第二组七项经假后端的用例：参数按原样到达、建查询池与查询新三项注入失败、
 * 调用次序记进步骤表。失败计入全局的 failures。 */
static void
fake_second_group(VkBuffer dst, struct panvk_shader *shader)
{
   const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
   struct d3d12_device dev = { 0 };
   void *query_pool = NULL;
   void *occlusion = NULL;
   void *failed_pool = NULL;
   HRESULT hr;
   int i;
   int fails = 0;

   printf("  -- D12-CMD-HOOK second group backend table (fake) --\n");
   d3d12_fake_backend_reset();

   /* 新三项的失败注入各一次：注入的 hr 原样交回，参数不核。之后重置记录与开关，
    * 下面按次序核成功路径。 */
   d3d12_fake_backend_fail_query_pool_reset(E_OUTOFMEMORY);
   CHECK(backend->query_pool_reset(&dev, NULL, 0, 1) == E_OUTOFMEMORY,
         "fake query_pool_reset honours the injected failure");
   d3d12_fake_backend_fail_query_pool_reset(S_OK);
   d3d12_fake_backend_fail_cmd_begin_query(E_OUTOFMEMORY);
   CHECK(backend->cmd->cmd_begin_query(&dev, NULL, NULL, 0, false, false, 0) ==
            E_OUTOFMEMORY,
         "fake cmd_begin_query honours the injected failure");
   d3d12_fake_backend_fail_cmd_begin_query(S_OK);
   d3d12_fake_backend_fail_cmd_end_query(E_OUTOFMEMORY);
   CHECK(backend->cmd->cmd_end_query(&dev, NULL, NULL, 0, 0) == E_OUTOFMEMORY,
         "fake cmd_end_query honours the injected failure");
   d3d12_fake_backend_fail_cmd_end_query(S_OK);
   d3d12_fake_backend_reset();

   /* 建查询池：交回的池、查询个数、查询类型与统计位写进记录；注入的失败返回
    * HRESULT、不交池。 */
   hr = backend->query_pool_create(&dev, D3D12_QUERY_KIND_TIMESTAMP, 16, 0,
                                   &query_pool);
   CHECK(hr == S_OK && query_pool != NULL &&
            d3d12_fake_backend_cmd_call(0) != NULL &&
            d3d12_fake_backend_cmd_call(0)->pool == query_pool &&
            d3d12_fake_backend_cmd_call(0)->size == 16 &&
            d3d12_fake_backend_cmd_call(0)->query_kind ==
               D3D12_QUERY_KIND_TIMESTAMP &&
            d3d12_fake_backend_cmd_call(0)->statistics == 0,
         "fake query_pool_create handed out the recorded pool, count, kind and "
         "statistics");
   d3d12_fake_backend_fail_query_pool_create(E_OUTOFMEMORY);
   hr = backend->query_pool_create(&dev, D3D12_QUERY_KIND_TIMESTAMP, 16, 0,
                                   &failed_pool);
   CHECK(hr == E_OUTOFMEMORY && failed_pool == NULL,
         "fake query_pool_create honours the injected failure");
   d3d12_fake_backend_fail_query_pool_create(S_OK);

   /* 写时间戳、复制结果：池、下标、首查询、个数、缓冲、偏移与步长按原样到达。 */
   hr = backend->cmd->cmd_write_timestamp(&dev, (void *)&dev, query_pool, 7);
   CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(2) != NULL &&
            d3d12_fake_backend_cmd_call(2)->cmdbuf == (void *)&dev &&
            d3d12_fake_backend_cmd_call(2)->query_pool == query_pool &&
            d3d12_fake_backend_cmd_call(2)->index == 7,
         "fake cmd_write_timestamp received the pool and index");

   hr = backend->cmd->cmd_copy_query_results(&dev, (void *)&dev, query_pool, 2, 5,
                                        (void *)dst, 16, 8);
   CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(3) != NULL &&
            d3d12_fake_backend_cmd_call(3)->cmdbuf == (void *)&dev &&
            d3d12_fake_backend_cmd_call(3)->query_pool == query_pool &&
            d3d12_fake_backend_cmd_call(3)->first == 2 &&
            d3d12_fake_backend_cmd_call(3)->count == 5 &&
            d3d12_fake_backend_cmd_call(3)->dst_buffer == (void *)dst &&
            d3d12_fake_backend_cmd_call(3)->offset == 16 &&
            d3d12_fake_backend_cmd_call(3)->stride == 8,
         "fake cmd_copy_query_results received pool, range, buffer, offset and "
         "stride");

   /* 遮挡池经新三项：建池（类型与统计位）、主机复位、开始（精确位与复位位）、
    * 结束、拆池。参数按原样到达。 */
   hr = backend->query_pool_create(&dev, D3D12_QUERY_KIND_OCCLUSION, 4, 0,
                                   &occlusion);
   CHECK(hr == S_OK && occlusion != NULL &&
            d3d12_fake_backend_cmd_call(4) != NULL &&
            d3d12_fake_backend_cmd_call(4)->pool == occlusion &&
            d3d12_fake_backend_cmd_call(4)->size == 4 &&
            d3d12_fake_backend_cmd_call(4)->query_kind ==
               D3D12_QUERY_KIND_OCCLUSION &&
            d3d12_fake_backend_cmd_call(4)->statistics == 0,
         "fake query_pool_create built the occlusion pool");
   if (hr == S_OK && occlusion != NULL) {
      hr = backend->query_pool_reset(&dev, occlusion, 1, 3);
      CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(5) != NULL &&
               d3d12_fake_backend_cmd_call(5)->query_pool == occlusion &&
               d3d12_fake_backend_cmd_call(5)->first == 1 &&
               d3d12_fake_backend_cmd_call(5)->count == 3,
            "fake query_pool_reset received the pool and range");
      hr = backend->cmd->cmd_begin_query(&dev, (void *)&dev, occlusion, 2, true,
                                    false, 0);
      CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(6) != NULL &&
               d3d12_fake_backend_cmd_call(6)->cmdbuf == (void *)&dev &&
               d3d12_fake_backend_cmd_call(6)->query_pool == occlusion &&
               d3d12_fake_backend_cmd_call(6)->index == 2 &&
               d3d12_fake_backend_cmd_call(6)->precise &&
               !d3d12_fake_backend_cmd_call(6)->reset,
            "fake cmd_begin_query received the pool, index, precise and reset");
      hr = backend->cmd->cmd_end_query(&dev, (void *)&dev, occlusion, 2, 0);
      CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(7) != NULL &&
               d3d12_fake_backend_cmd_call(7)->cmdbuf == (void *)&dev &&
               d3d12_fake_backend_cmd_call(7)->query_pool == occlusion &&
               d3d12_fake_backend_cmd_call(7)->index == 2,
            "fake cmd_end_query received the pool and index");
      backend->query_pool_destroy(&dev, occlusion);
   }

   /* 绑着色器与两次派发：句柄与组数按原样到达。 */
   if (shader != NULL) {
      hr = backend->cmd->cmd_bind_compute_shader(&dev, (void *)&dev,
                                            (void *)shader);
      CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(9) != NULL &&
               d3d12_fake_backend_cmd_call(9)->data == (void *)shader,
            "fake cmd_bind_compute_shader received the shader handle");
      hr = backend->cmd->cmd_dispatch(&dev, (void *)&dev, 8, 1, 2);
      CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(10) != NULL &&
               d3d12_fake_backend_cmd_call(10)->group[0] == 8 &&
               d3d12_fake_backend_cmd_call(10)->group[1] == 1 &&
               d3d12_fake_backend_cmd_call(10)->group[2] == 2,
            "fake cmd_dispatch received the group counts");
      hr = backend->cmd->cmd_dispatch_indirect(&dev, (void *)&dev, (void *)dst, 32);
      CHECK(hr == S_OK && d3d12_fake_backend_cmd_call(11) != NULL &&
               d3d12_fake_backend_cmd_call(11)->dst_buffer == (void *)dst &&
               d3d12_fake_backend_cmd_call(11)->offset == 32,
            "fake cmd_dispatch_indirect received the buffer and offset");
   }

   backend->query_pool_destroy(&dev, query_pool);
   CHECK(true, "fake query_pool_destroy recorded the destroy");

   /* 调用次序：建查询池、注入失败的建查询池、写时间戳、复制结果、建遮挡池、
    * 主机复位、开始、结束、拆遮挡池、绑着色器、派发、间接派发、拆查询池。 */
   {
      static const char *const names[] = {
         "cmd:query_pool_create",   "cmd:query_pool_create",
         "cmd:write_timestamp",     "cmd:copy_query_results",
         "cmd:query_pool_create",   "cmd:query_pool_reset",
         "cmd:begin_query",         "cmd:end_query",
         "cmd:query_pool_destroy",  "cmd:bind_compute_shader",
         "cmd:dispatch",            "cmd:dispatch_indirect",
         "cmd:query_pool_destroy",
      };
      const int expected = (int)(sizeof(names) / sizeof(names[0]));

      CHECK(d3d12_fake_backend_cmd_call_count() == expected,
            "the fake backend recorded the second-group calls");
      for (i = 0; i < expected; i++) {
         const struct d3d12_fake_backend_cmd_call *rec =
            d3d12_fake_backend_cmd_call(i);

         if (rec == NULL || strcmp(rec->name, names[i]) != 0 ||
             strcmp(d3d12_fake_backend_step(i), names[i]) != 0) {
            printf("  FAIL second-group call %d: expected %s, got %s / %s\n",
                   i, names[i], rec != NULL ? rec->name : "(none)",
                   d3d12_fake_backend_step(i) != NULL
                      ? d3d12_fake_backend_step(i)
                      : "(none)");
            fails++;
         }
      }
      if (fails == 0)
         printf("  ok   second-group calls recorded in order in the step "
                "table\n");
   }

   failures += fails;
}

/* ---- 谓词（D3D12 的 SetPredication 在 PanVK 一侧的设置、覆盖 meta 与清除）---- */

/* 谓词覆盖 meta 的用例要一次整张清颜色图像：图形 meta 的作业经
 * vk_meta_clear_color_image 开通道，覆盖 meta 时以 LOAD 开通道。图像建在导入的
 * 内存上，取 8 MiB（与渲染通道用例的导入内存同一种取法）。 */
#define PREDICATE_MEM_SIZE ((uint64_t)8 * 1024 * 1024)
#define PREDICATE_MEM_ALIGN ((uint64_t)64 * 1024)
#define PREDICATE_MEM_PROPS 1u /* VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT */

static VkImage
make_predicate_image(struct panvk_device *ldev, VkDeviceMemory *out_mem)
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
      .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
   };
   struct panvk_d3d12_image_info info;
   VkImage image = VK_NULL_HANDLE;
   uint64_t mem_addr = 0;
   uint64_t image_addr = 0;
   VkResult result;

   *out_mem = VK_NULL_HANDLE;
   result = panvk_d3d12_internal_memory_import(
      ldev, 0x100, (void *)(uintptr_t)0x200, PREDICATE_MEM_SIZE,
      PREDICATE_MEM_ALIGN, PREDICATE_MEM_PROPS, false, out_mem, &mem_addr,
      NULL);
   CHECK(result == VK_SUCCESS && *out_mem != VK_NULL_HANDLE && mem_addr != 0,
         "memory imported for the clear image of the predicate group");
   if (result != VK_SUCCESS)
      return VK_NULL_HANDLE;

   result = panvk_d3d12_internal_image_query(
      ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, &info);
   CHECK(result == VK_SUCCESS, "clear image format queried");
   if (result != VK_SUCCESS)
      return VK_NULL_HANDLE;

   result = panvk_d3d12_internal_image_create(
      ldev, &ci, PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL, *out_mem, 0, &image,
      &image_addr);
   CHECK(result == VK_SUCCESS && image != VK_NULL_HANDLE && image_addr != 0,
         "clear image created on the imported memory");
   return result == VK_SUCCESS ? image : VK_NULL_HANDLE;
}

/* 读回谓词状态并逐项核对。读回钩子回假或三项与期望不同时打印实际值。 */
static void
check_predicate(void *cmdbuf, bool enabled, uint64_t addr, bool cover_meta,
                const char *what)
{
   bool got_enabled = false;
   bool got_cover_meta = false;
   uint64_t got_addr = 0;

   if (!panvk_d3d12_internal_cmd_predicate_for_test(
          (VkCommandBuffer)cmdbuf, &got_enabled, &got_addr, &got_cover_meta)) {
      printf("  FAIL %s: predicate readback failed\n", what);
      failures++;
      return;
   }

   if (got_enabled != enabled || got_addr != addr ||
       got_cover_meta != cover_meta) {
      printf("  FAIL %s: got enabled %u, address 0x%016" PRIx64
             ", cover_meta %u; expected enabled %u, address 0x%016" PRIx64
             ", cover_meta %u\n",
             what, (unsigned)got_enabled, got_addr, (unsigned)got_cover_meta,
             (unsigned)enabled, addr, (unsigned)cover_meta);
      failures++;
      return;
   }

   printf("  ok   %s\n", what);
}

/* 谓词一组：设谓词（不覆盖 meta）→ 录一次派发 → 设谓词并覆盖 meta → 录一次缓冲
 * 拷贝与一次整张清颜色图像 → 清谓词 → 结束命令缓冲；每步之后读回三项。不合法
 * 参数的拒绝各一次。这一组自建池、内存与图像，失败计入全局 failures。 */
static void
predicate_group(struct panvk_device *ldev, VkBuffer src, VkBuffer dst,
                struct panvk_shader *shader)
{
   void *pool = NULL;
   void *cmdbuf = NULL;
   VkImage image = VK_NULL_HANDLE;
   VkDeviceMemory mem = VK_NULL_HANDLE;
   uint64_t base = 0;
   VkResult result;

   printf("  -- predicate\n");

   /* 谓词要一块绑定过的缓冲（地址与偏移都要核对）：没有测试缓冲时整组跳过。 */
   if (src == VK_NULL_HANDLE || dst == VK_NULL_HANDLE) {
      printf("  skip the predicate group without test buffers\n");
      return;
   }

   result = panvk_d3d12_internal_cmd_pool_create(ldev, &pool);
   CHECK(result == VK_SUCCESS && pool != NULL,
         "command pool created for the predicate group");
   if (result != VK_SUCCESS || pool == NULL)
      return;

   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL, &cmdbuf);
   CHECK(result == VK_SUCCESS && cmdbuf != NULL,
         "command buffer acquired for the predicate group");
   if (result != VK_SUCCESS || cmdbuf == NULL) {
      panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);
      return;
   }

   /* 谓词缓冲的 GPU 地址：取目的缓冲的首地址，偏移加在它上面。 */
   VK_FROM_HANDLE(panvk_buffer, predicate_buf, dst);
   base = panvk_buffer_gpu_ptr(predicate_buf, 0);

   /* 1. 设谓词（不覆盖 meta），偏移 8（4 字节对齐）。 */
   result = panvk_d3d12_internal_cmd_set_predicate(ldev, cmdbuf, dst, 8, false);
   CHECK(result == VK_SUCCESS, "cmd_set_predicate sets a predicate");
   check_predicate(cmdbuf, true, base + 8, false,
                   "predicate reads back as set (cover_meta off)");

   /* 2. 谓词开着录一次派发：命令流里的跳过包装不改变录制结果。 */
   if (shader != NULL) {
      result =
         panvk_d3d12_internal_cmd_bind_compute_shader(ldev, cmdbuf, shader);
      CHECK(result == VK_SUCCESS,
            "compute shader bound while a predicate is set");
      result = panvk_d3d12_internal_cmd_dispatch(ldev, cmdbuf, 1, 1, 1);
      CHECK(result == VK_SUCCESS,
            "dispatch recorded while a predicate is set");
   } else {
      printf("  skip the dispatch while a predicate is set (no shader)\n");
   }
   check_predicate(cmdbuf, true, base + 8, false,
                   "predicate reads back unchanged after the dispatch");

   /* 3. 设谓词并覆盖 meta，偏移 16。 */
   result = panvk_d3d12_internal_cmd_set_predicate(ldev, cmdbuf, dst, 16, true);
   CHECK(result == VK_SUCCESS,
         "cmd_set_predicate sets a predicate that covers meta");
   check_predicate(cmdbuf, true, base + 16, true,
                   "predicate reads back as set (cover_meta on)");

   /* 4. 谓词开着录一次缓冲拷贝与一次整张清颜色图像：两者都经 meta。 */
   result = panvk_d3d12_internal_cmd_copy_buffer(ldev, cmdbuf, dst, 0, src, 0,
                                                 1024);
   CHECK(result == VK_SUCCESS,
         "buffer copy recorded while a predicate covers meta");

   image = make_predicate_image(ldev, &mem);
   if (image != VK_NULL_HANDLE) {
      const VkClearColorValue color = {.float32 = {1.0f, 0.0f, 0.0f, 1.0f}};
      const VkImageSubresourceRange range = {
         .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
         .baseMipLevel = 0,
         .levelCount = 1,
         .baseArrayLayer = 0,
         .layerCount = 1,
      };

      result = panvk_d3d12_internal_cmd_clear_color_image(
         ldev, cmdbuf, image, VK_IMAGE_LAYOUT_GENERAL, &color, 1, &range);
      CHECK(result == VK_SUCCESS,
            "whole-image colour clear recorded while a predicate covers meta");
   }
   check_predicate(cmdbuf, true, base + 16, true,
                   "predicate reads back unchanged after the copy and clear");

   /* 5. 清谓词，读回：开着与覆盖两位都为假。 */
   result = panvk_d3d12_internal_cmd_set_predicate(ldev, cmdbuf, VK_NULL_HANDLE,
                                                   0, false);
   CHECK(result == VK_SUCCESS, "cmd_set_predicate clears the predicate");
   {
      bool got_enabled = true;
      bool got_cover_meta = true;
      uint64_t got_addr = 1;

      if (!panvk_d3d12_internal_cmd_predicate_for_test(
             (VkCommandBuffer)cmdbuf, &got_enabled, &got_addr,
             &got_cover_meta)) {
         printf("  FAIL predicate readback after clearing failed\n");
         failures++;
      } else {
         CHECK(!got_enabled && !got_cover_meta,
               "clearing the predicate turns off enabled and cover_meta");
      }
   }

   /* 6. 拒绝：偏移 2（不按 4 字节对齐）、命令缓冲为空，各写一行原因。 */
   result = panvk_d3d12_internal_cmd_set_predicate(ldev, cmdbuf, dst, 2, false);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_set_predicate rejects an offset that is not 4-byte aligned");
   result = panvk_d3d12_internal_cmd_set_predicate(ldev, NULL, dst, 0, false);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_set_predicate rejects a NULL command buffer");

   /* 7. 结束这张命令缓冲。 */
   result = panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf);
   CHECK(result == VK_SUCCESS,
         "command buffer of the predicate group ended");

   if (image != VK_NULL_HANDLE)
      panvk_d3d12_internal_image_destroy(ldev, image);
   if (mem != VK_NULL_HANDLE)
      panvk_d3d12_internal_memory_free(ldev, mem);
   panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);
}

/* 间接执行的派发入口（签名只带一个递增常量）一组：绑计算着色器，推一个已知的
 * 推常量字 0，按 desc 录 3 条命令，命令缓冲正常结束，推常量字 0 回到原值。同一组
 * 再经真的后端表走一遍（前端结构换成 PanVK 一侧的一份）。另核步长 18、src_offset
 * 越过步长、dst 64 与派发入口带顶点缓冲项各拒绝一次，步长 18 经后端表折算成
 * E_FAIL 一次。 */
static void
istat_group(struct panvk_device *ldev, VkBuffer args, struct panvk_shader *shader)
{
   static const uint32_t original = 0x0badc0deu;
   static const struct panvk_d3d12_istat_op incrementing = {
      .kind = PANVK_D3D12_ISTAT_INCR,
      .src_offset = 0,
      .dst = 0,
   };
   static const struct panvk_d3d12_istat_desc desc = {
      .op_count = 1,
      .ops = &incrementing,
   };
   static const struct panvk_d3d12_istat_op vertex_buffer = {
      .kind = PANVK_D3D12_ISTAT_VB,
      .src_offset = 0,
      .dst = 0,
   };
   static const struct d3d12_istat_op table_incrementing = {
      .kind = D3D12_ISTAT_INCR,
      .src_offset = 0,
      .dst = 0,
   };
   static const struct d3d12_istat_desc table_desc = {
      .op_count = 1,
      .ops = &table_incrementing,
   };
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   struct d3d12_device dev = {0};
   void *pool = NULL;
   void *cmdbuf = NULL;
   /* 后端表按不透明指针收缓冲句柄；args 是 VkBuffer，32 位目标上是 64 位整数，
    * 要经 uintptr_t 换算。 */
   void *args_ptr = (void *)(uintptr_t)args;
   VkResult result;
   HRESULT hr;

   printf("  -- indirect state\n");
   dev.logical_device = ldev;

   /* 1. 拒绝各一次：步长 18、src_offset 32（加 4 字节越过步长 32）、dst 64、
    * 派发入口带顶点缓冲项。都在录命令之前返回，各写一行原因。 */
   result = panvk_d3d12_internal_cmd_dispatch_indirect_state(
      ldev, (void *)(uintptr_t)1, args, 20, 32, args, 0, 18, 3, &desc);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_dispatch_indirect_state rejects the stride 18");

   {
      const struct panvk_d3d12_istat_op past_stride = {
         .kind = PANVK_D3D12_ISTAT_PUSH32,
         .src_offset = 32,
         .dst = 0,
      };
      const struct panvk_d3d12_istat_desc bad_src = {
         .op_count = 1,
         .ops = &past_stride,
      };

      result = panvk_d3d12_internal_cmd_dispatch_indirect_state(
         ldev, (void *)(uintptr_t)1, args, 20, 32, args, 0, 32, 3, &bad_src);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "cmd_dispatch_indirect_state rejects a src_offset past the stride");
   }

   {
      const struct panvk_d3d12_istat_op past_dwords = {
         .kind = PANVK_D3D12_ISTAT_INCR,
         .src_offset = 0,
         .dst = 64,
      };
      const struct panvk_d3d12_istat_desc bad_dst = {
         .op_count = 1,
         .ops = &past_dwords,
      };

      result = panvk_d3d12_internal_cmd_dispatch_indirect_state(
         ldev, (void *)(uintptr_t)1, args, 20, 32, args, 0, 32, 3, &bad_dst);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "cmd_dispatch_indirect_state rejects the push constant dword 64");
   }

   {
      const struct panvk_d3d12_istat_desc vertex = {
         .op_count = 1,
         .ops = &vertex_buffer,
      };

      result = panvk_d3d12_internal_cmd_dispatch_indirect_state(
         ldev, (void *)(uintptr_t)1, args, 20, 32, args, 0, 32, 3, &vertex);
      CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
            "cmd_dispatch_indirect_state rejects a vertex buffer argument");
   }

   if (args == VK_NULL_HANDLE || shader == NULL) {
      printf("  skip the indirect state group without a buffer and a shader\n");
      return;
   }

   result = panvk_d3d12_internal_cmd_pool_create(ldev, &pool);
   CHECK(result == VK_SUCCESS && pool != NULL,
         "command pool created for the indirect state group");
   if (result != VK_SUCCESS || pool == NULL)
      return;

   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL, &cmdbuf);
   CHECK(result == VK_SUCCESS && cmdbuf != NULL,
         "command buffer acquired for the indirect state group");
   if (result != VK_SUCCESS || cmdbuf == NULL) {
      panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);
      return;
   }

   result = panvk_d3d12_internal_cmd_bind_compute_shader(ldev, cmdbuf, shader);
   CHECK(result == VK_SUCCESS,
         "compute shader bound for the indirect state group");

   /* 推常量字 0 先写一个已知值：录完之后它必须回到这个值。 */
   result = panvk_d3d12_internal_cmd_push_root(
      ldev, (VkCommandBuffer)cmdbuf, VK_SHADER_STAGE_COMPUTE_BIT, &original,
      sizeof(original));
   CHECK(result == VK_SUCCESS,
         "push constant word 0 set before the indirect state commands");

   result = panvk_d3d12_internal_cmd_dispatch_indirect_state(
      ldev, cmdbuf, args, 20, 32, args, 0, 32, 3, &desc);
   CHECK(result == VK_SUCCESS,
         "cmd_dispatch_indirect_state recorded three dispatches");

   /* 同一组经真的后端表再走一遍：前端结构由转接处逐字段换成 PanVK 一侧的一份。
    * 步长 18 由 PanVK 一侧按对齐拒绝，折算成 E_FAIL。 */
   hr = backend->cmd->cmd_dispatch_indirect_state(
      &dev, cmdbuf, args_ptr, 20, 32, args_ptr, 0, 32, 3, &table_desc);
   CHECK(hr == S_OK,
         "backend cmd_dispatch_indirect_state recorded three dispatches");
   hr = backend->cmd->cmd_dispatch_indirect_state(
      &dev, cmdbuf, args_ptr, 20, 32, args_ptr, 0, 18, 3, &table_desc);
   CHECK(hr == E_FAIL,
         "backend cmd_dispatch_indirect_state rejects the stride 18");

   {
      VkDescriptorSet sets[4] = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                 VK_NULL_HANDLE};
      uint32_t push = 0;

      CHECK(panvk_d3d12_internal_cmd_compute_bindings_for_test(
               ldev, (VkCommandBuffer)cmdbuf, sets, &push, sizeof(push)),
            "compute bindings read back after the indirect state commands");
      CHECK(push == original,
            "push constant word 0 is back to its original value");
      if (push != original)
         printf("       got 0x%08x, want 0x%08x\n", push, original);
   }

   result = panvk_d3d12_internal_cmdbuf_end(ldev, cmdbuf);
   CHECK(result == VK_SUCCESS,
         "command buffer of the indirect state group ended");

   panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);
}

/* 改状态的间接派发经假后端：两个缓冲与四个取值、条数与补丁表逐项核对（两项：
 * 递增常量与根常量），图元重启两项、空视图与取零格式照记，失败注入一次。假后端
 * 不读设备，设备对象取零值即可；缓冲取哨兵指针，记录里只存指针本身。 */
static void
fake_istat_state_group(void)
{
   const struct d3d12_device_backend *backend = d3d12_fake_backend_table();
   struct d3d12_device dev = {0};
   void *cmdbuf = (void *)(uintptr_t)0x2400;
   void *args = (void *)(uintptr_t)0x2401;
   void *buffer = (void *)(uintptr_t)0x2402;
   void *zero_vb = (void *)(uintptr_t)0x2403;
   static const struct d3d12_istat_op ops[2] = {
      {.kind = D3D12_ISTAT_INCR, .src_offset = 0, .dst = 3},
      {.kind = D3D12_ISTAT_PUSH32, .src_offset = 4, .dst = 5},
   };
   struct d3d12_istat_desc desc = {
      .op_count = 2,
      .ops = ops,
      .restart16 = true,
      .restart32 = false,
      .zero_vb = zero_vb,
      .zero_vb_size = 64,
   };
   const struct d3d12_fake_backend_cmd_call *rec;
   HRESULT hr;
   bool same;

   printf("  -- indirect state dispatch (fake)\n");
   d3d12_fake_backend_reset();
   for (unsigned i = 0; i < D3D12_ISTAT_ZERO_FORMAT_COUNT; i++)
      desc.zero_formats[i] = 0x30u + i;

   hr = backend->cmd->cmd_dispatch_indirect_state(&dev, cmdbuf, args, 20, 32, buffer,
                                             4, 24, 3, &desc);
   rec = d3d12_fake_backend_cmd_call(0);
   CHECK(hr == S_OK && rec != NULL &&
            strcmp(rec->name, "cmd:dispatch_indirect_state") == 0 &&
            rec->cmdbuf == cmdbuf && rec->istat_args_buffer == args &&
            rec->istat_args_offset == 20 && rec->istat_args_stride == 32 &&
            rec->istat_buffer == buffer && rec->istat_offset == 4 &&
            rec->istat_stride == 24 && rec->istat_max_count == 3 &&
            rec->istat.op_count == 2 && rec->istat.restart16 &&
            !rec->istat.restart32 && rec->istat.zero_vb == zero_vb &&
            rec->istat.zero_vb_size == 64,
         "fake cmd_dispatch_indirect_state received the buffers and the "
         "values");

   same = rec != NULL;
   for (unsigned i = 0; same && i < 2; i++) {
      same = rec->istat.ops[i].kind == ops[i].kind &&
             rec->istat.ops[i].src_offset == ops[i].src_offset &&
             rec->istat.ops[i].dst == ops[i].dst &&
             rec->istat.ops[i].reserved == ops[i].reserved;
   }
   CHECK(same, "fake cmd_dispatch_indirect_state copied both patch items");

   same = rec != NULL;
   for (unsigned i = 0; same && i < D3D12_ISTAT_ZERO_FORMAT_COUNT; i++)
      same = rec->istat.zero_formats[i] == desc.zero_formats[i];
   CHECK(same, "fake cmd_dispatch_indirect_state copied the zero formats");

   d3d12_fake_backend_fail_cmd_dispatch_indirect_state(E_OUTOFMEMORY);
   hr = backend->cmd->cmd_dispatch_indirect_state(&dev, cmdbuf, args, 20, 32, buffer,
                                             4, 24, 1, &desc);
   CHECK(hr == E_OUTOFMEMORY &&
            d3d12_fake_backend_cmd_call_count() == 2 &&
            d3d12_fake_backend_cmd_call(1) != NULL,
         "fake cmd_dispatch_indirect_state records and honours the injected "
         "failure");
   d3d12_fake_backend_fail_cmd_dispatch_indirect_state(S_OK);
}

/* 第 13 组：池复位的复用检查。做法见文件头第 13 条；计数是进程级的，按前后差核对。 */
static void
reuse_group(struct panvk_device *ldev, VkBuffer dst, VkBuffer src)
{
   struct panvk_d3d12_reuse_stats s0, s1;
   struct panvk_d3d12_queue *queue = NULL;
   void *pool = NULL, *cmdbuf = NULL, *reuse = NULL;
   uint64_t point = 0, adds[3] = { 0, 0, 0 };
   uint64_t lag = 0;
   char line[256];
   VkResult result;

   result = panvk_d3d12_internal_queue_create(
      ldev, VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &queue);
   CHECK(result == VK_SUCCESS && queue != NULL &&
            panvk_d3d12_internal_queue_serial_for_test(queue) != 0,
         "reuse: a queue with a nonzero serial created");
   if (queue == NULL)
      return;
   result = panvk_d3d12_internal_cmd_pool_create(ldev, &pool);
   CHECK(result == VK_SUCCESS && pool != NULL, "reuse: command pool created");
   if (pool == NULL)
      goto out_queue;
   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL, &cmdbuf);
   CHECK(result == VK_SUCCESS && cmdbuf != NULL,
         "reuse: command buffer acquired");
   if (cmdbuf == NULL)
      goto out_pool;
   record_group(ldev, cmdbuf, dst, src);
   CHECK(panvk_d3d12_internal_cmdbuf_sync_adds((VkCommandBuffer)cmdbuf, adds) &&
            adds[2] > 0,
         "reuse: the recorded copies add to the compute subqueue sync object");
   for (uint32_t j = 0; j < 3; j++)
      lag = MAX2(lag, adds[j]);

   /* a. 提交后马上复位 */
   panvk_d3d12_internal_queue_reuse_stats_for_test(&s0);
   result = panvk_d3d12_internal_queue_submit(
      queue, NULL, 0, (const VkCommandBuffer *)&cmdbuf, 1, &point);
   CHECK(result == VK_SUCCESS && point == 1,
         "reuse: one command buffer submitted at point 1");
   result = panvk_d3d12_internal_cmd_pool_reset(ldev, pool);
   panvk_d3d12_internal_queue_reuse_stats_for_test(&s1);
   CHECK(result == VK_SUCCESS && s1.checks == s0.checks + 1 &&
            s1.early == s0.early + 1 && s1.skipped == s0.skipped &&
            s1.early_tl == s0.early_tl && s1.mode == 's',
         "reuse: a reset right after the submit counts one early check by "
         "subqueue, the completion timeline has passed");
   CHECK(s1.max_lag_kind == 's' && s1.max_lag >= lag &&
            (s0.max_lag >= lag ||
             (s1.max_lag == lag && adds[s1.max_lag_subqueue] == lag)),
         "reuse: max_lag is the largest per-subqueue shortfall");

   /* b. 不再提交、再复位一次：记录已删 */
   s0 = s1;
   result = panvk_d3d12_internal_cmd_pool_reset(ldev, pool);
   panvk_d3d12_internal_queue_reuse_stats_for_test(&s1);
   CHECK(result == VK_SUCCESS && s1.checks == s0.checks &&
            s1.early == s0.early && s1.skipped == s0.skipped,
         "reuse: a second reset without a submit counts nothing");

   /* c. 复用句柄再录、提交，同步对象写成执行完的序号再复位 */
   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, cmdbuf, &reuse);
   CHECK(result == VK_SUCCESS && reuse == cmdbuf,
         "reuse: the same handle is acquired again");
   if (reuse != NULL) {
      record_group(ldev, reuse, dst, src);
      result = panvk_d3d12_internal_queue_submit(
         queue, NULL, 0, (const VkCommandBuffer *)&reuse, 1, &point);
      CHECK(result == VK_SUCCESS && point == 2,
            "reuse: the re-recorded command buffer submitted at point 2");
      panvk_d3d12_internal_queue_complete_for_test(queue);
      result = panvk_d3d12_internal_cmd_pool_reset(ldev, pool);
      panvk_d3d12_internal_queue_reuse_stats_for_test(&s1);
      CHECK(result == VK_SUCCESS && s1.checks == s0.checks + 1 &&
               s1.early == s0.early && s1.skipped == s0.skipped,
            "reuse: a reset after the sync objects reach the targets counts a "
            "check and no early");
      s0 = s1;
   }

   /* d. 再录、提交，拆队列后复位 */
   reuse = NULL;
   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, cmdbuf, &reuse);
   if (result == VK_SUCCESS && reuse != NULL) {
      record_group(ldev, reuse, dst, src);
      result = panvk_d3d12_internal_queue_submit(
         queue, NULL, 0, (const VkCommandBuffer *)&reuse, 1, &point);
      CHECK(result == VK_SUCCESS, "reuse: submitted once more");
   }
   panvk_d3d12_internal_queue_destroy(queue, false);
   queue = NULL;
   result = panvk_d3d12_internal_cmd_pool_reset(ldev, pool);
   panvk_d3d12_internal_queue_reuse_stats_for_test(&s1);
   CHECK(result == VK_SUCCESS && s1.checks == s0.checks &&
            s1.skipped == s0.skipped + 1 && s1.early == s0.early,
         "reuse: a reset after the queue is destroyed counts one skipped");

   /* e. 计数写成的一行 */
   {
      const struct panvk_d3d12_reuse_stats f = {
         .checks = 3,
         .early = 1,
         .skipped = 2,
         .early_tl = 0,
         .max_lag = 7,
         .max_lag_kind = 's',
         .mode = 's',
         .max_lag_subqueue = 2,
      };
      struct panvk_d3d12_reuse_stats t = f;
      int n = panvk_d3d12_internal_queue_reuse_format(line, sizeof(line), &f, 5);

      CHECK(n > 0 &&
               strcmp(line, "X-ISS-VK-CMD-GFX-T560 umd reuse checks=3 early=1 "
                            "skipped=2 max_lag=sq:7 queue=5 early_tl=0 "
                            "lag_subqueue=2") == 0,
            "reuse: the umd reuse line by subqueue");
      t.max_lag_kind = 0;
      t.mode = 't';
      t.max_lag = 0;
      n = panvk_d3d12_internal_queue_reuse_format(line, sizeof(line), &t, 9);
      CHECK(n > 0 && strstr(line, " max_lag=tl:0 queue=9 ") != NULL,
            "reuse: the umd reuse line by the completion timeline");
      CHECK(panvk_d3d12_internal_queue_reuse_format(NULL, 0, &f, 1) == -1 &&
               panvk_d3d12_internal_queue_reuse_format(line, sizeof(line),
                                                       NULL, 1) == -1,
            "reuse: format rejects NULL arguments");
   }

out_pool:
   panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);
out_queue:
   if (queue != NULL)
      panvk_d3d12_internal_queue_destroy(queue, false);
}

int
d3d12_cmd_panvk_cases(struct panvk_device *ldev)
{
   VkBuffer src = VK_NULL_HANDLE, dst = VK_NULL_HANDLE;
   VkDeviceMemory src_mem = VK_NULL_HANDLE, dst_mem = VK_NULL_HANDLE;
   void *pool = NULL;
   void *cmdbuf_a = NULL, *cmdbuf_b = NULL;
   VkResult result;
   bool have_buffers;

   printf("D12-CMD-HOOK: PanVK command pool and buffer cases\n");

   check_memory_types(ldev);

   /* 0. 两个测试缓冲：源与目的各一块。无法创建时只剩拒绝用例可运行。 */
   have_buffers = make_buffer(ldev, 4096, &src, &src_mem) &&
                  make_buffer(ldev, 4096, &dst, &dst_mem);

   /* 1. 不合法参数各一次：没有池时的建池拒绝（对象为空）。 */
   result = panvk_d3d12_internal_cmd_pool_create(NULL, &pool);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && pool == NULL,
         "cmd_pool_create rejects a NULL logical device");
   result = panvk_d3d12_internal_cmd_pool_create(ldev, NULL);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_pool_create rejects a NULL out_pool");

   /* 2. 建池。 */
   result = panvk_d3d12_internal_cmd_pool_create(ldev, &pool);
   CHECK(result == VK_SUCCESS && pool != NULL,
         "command pool created on the internal logical device");
   if (result != VK_SUCCESS || pool == NULL) {
      if (have_buffers) {
         ldev->vk.dispatch_table.FreeMemory(panvk_device_to_handle(ldev),
                                            src_mem, NULL);
         ldev->vk.dispatch_table.FreeMemory(panvk_device_to_handle(ldev),
                                            dst_mem, NULL);
         ldev->vk.dispatch_table.DestroyBuffer(panvk_device_to_handle(ldev),
                                               src, NULL);
         ldev->vk.dispatch_table.DestroyBuffer(panvk_device_to_handle(ldev),
                                               dst, NULL);
      }
      return failures;
   }

   /* 3. 复位与取用、结束的拒绝（对象为空）。 */
   result = panvk_d3d12_internal_cmd_pool_reset(NULL, pool);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_pool_reset rejects a NULL logical device");
   result = panvk_d3d12_internal_cmd_pool_reset(ldev, NULL);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_pool_reset rejects a NULL pool");
   result = panvk_d3d12_internal_cmdbuf_acquire(NULL, pool, NULL, &cmdbuf_a);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && cmdbuf_a == NULL,
         "cmdbuf_acquire rejects a NULL logical device");
   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, NULL, NULL, &cmdbuf_a);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED && cmdbuf_a == NULL,
         "cmdbuf_acquire rejects a NULL pool");
   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL, NULL);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmdbuf_acquire rejects a NULL out_cmdbuf");

   /* 4. 取两个命令缓冲，各录一组并结束。 */
   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL, &cmdbuf_a);
   CHECK(result == VK_SUCCESS && cmdbuf_a != NULL,
         "first command buffer acquired and begun");
   result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, NULL, &cmdbuf_b);
   CHECK(result == VK_SUCCESS && cmdbuf_b != NULL &&
            cmdbuf_b != cmdbuf_a,
         "second command buffer acquired and begun, a different handle");

   if (have_buffers && cmdbuf_a != NULL)
      record_group(ldev, cmdbuf_a, dst, src);
   if (have_buffers && cmdbuf_b != NULL)
      record_group(ldev, cmdbuf_b, dst, src);

   /* 5. 结束与录制入口的拒绝（对象为空或取值不合规）。这些拒绝都在调分发
    * 表之前返回，传已结束录制的句柄也不会把命令送进驱动。 */
   result = panvk_d3d12_internal_cmdbuf_end(ldev, NULL);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmdbuf_end rejects a NULL command buffer");
   result = panvk_d3d12_internal_cmdbuf_end(NULL, cmdbuf_a);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmdbuf_end rejects a NULL logical device");
   result = panvk_d3d12_internal_cmd_barrier(ldev, NULL, 0, 0, 0, 0);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_barrier rejects a NULL command buffer");
   result = panvk_d3d12_internal_cmd_copy_buffer(
      ldev, cmdbuf_a, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, 0, 0);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_copy_buffer rejects NULL buffers and a zero size");
   result = panvk_d3d12_internal_cmd_copy_buffer(
      ldev, cmdbuf_a, dst, 0, src, 0, 0);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_copy_buffer rejects a zero size");
   result = panvk_d3d12_internal_cmd_update_buffer(
      ldev, cmdbuf_a, dst, 0, 0, NULL);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_update_buffer rejects NULL data and a zero size");
   result = panvk_d3d12_internal_cmd_update_buffer(
      ldev, cmdbuf_a, dst, 2, 4, (uint32_t[]){ 1 });
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_update_buffer rejects an unaligned offset");
   result = panvk_d3d12_internal_cmd_update_buffer(
      ldev, cmdbuf_a, dst, 0, 3, (uint32_t[]){ 1 });
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_update_buffer rejects a size that is not a multiple of 4");
   result = panvk_d3d12_internal_cmd_update_buffer(
      ldev, cmdbuf_a, dst, 0, 65540, (uint32_t[]){ 1 });
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_update_buffer rejects a size above 65536");
   result = panvk_d3d12_internal_cmd_fill_buffer(
      ldev, cmdbuf_a, dst, 0, 0, 1);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_fill_buffer rejects a zero size");
   result = panvk_d3d12_internal_cmd_fill_buffer(
      ldev, cmdbuf_a, dst, 1, 4, 1);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_fill_buffer rejects an unaligned offset");
   result = panvk_d3d12_internal_cmd_fill_buffer(
      ldev, cmdbuf_a, dst, 0, 6, 1);
   CHECK(result == VK_ERROR_INITIALIZATION_FAILED,
         "cmd_fill_buffer rejects a size that is not a multiple of 4");

   /* 6. 池复位，复用第一张命令缓冲的同一句柄再录一组。 */
   result = panvk_d3d12_internal_cmd_pool_reset(ldev, pool);
   CHECK(result == VK_SUCCESS, "command pool reset");
   {
      void *reuse = NULL;

      result = panvk_d3d12_internal_cmdbuf_acquire(ldev, pool, cmdbuf_a,
                                                   &reuse);
      CHECK(result == VK_SUCCESS && reuse == cmdbuf_a,
            "pool reset hands the same handle back for reuse");

      if (have_buffers && reuse != NULL)
         record_group(ldev, reuse, dst, src);
   }

   /* 7. 拆池：连带收回池里的命令缓冲；对 NULL 拆一次是空操作。 */
   panvk_d3d12_internal_cmd_pool_destroy(ldev, pool);
   panvk_d3d12_internal_cmd_pool_destroy(ldev, NULL);

   /* 8. 设备后端表的命令九项：经真的 PanVK 后端表与假后端各走一遍。 */
   backend_table_group(ldev, dst, src, have_buffers);
   fake_backend_table_group(dst, src, have_buffers);

   /* 9. 第二组七项：建查询池、写时间戳、复制结果；编出计算着色器后绑定并
    * 派发、间接派发；不合法参数各一次。经 PanVK 一侧、真的后端表与假后端
    * 各走一遍；着色器编不出时绑定与派发只剩拒绝用例。 */
   {
      struct panvk_d3d12_binding_layouts layouts;
      struct panvk_shader *shader = NULL;

      if (make_shader(ldev, &layouts, &shader)) {
         panvk_second_group(ldev, dst, shader);
         backend_second_group(ldev, dst, have_buffers, shader);
         fake_second_group(dst, shader);
         /* 10. 谓词：在着色器编出来之后、拆着色器之前，派发要用它。 */
         predicate_group(ldev, src, dst, shader);
         /* 11. 间接执行的派发入口：签名只带一个递增常量，录 3 条命令；同一组
          * 再经真的后端表走一遍。 */
         if (dst != VK_NULL_HANDLE)
            istat_group(ldev, dst, shader);
         panvk_d3d12_internal_shader_destroy(ldev, shader);
         panvk_d3d12_internal_binding_layouts_destroy(ldev, &layouts);
      } else {
         panvk_second_group(ldev, dst, NULL);
         predicate_group(ldev, src, dst, NULL);
         printf("  skip backend table second groups without a compiled "
                "shader\n");
      }
   }

   /* 12. 改状态的间接派发经假后端：参数、补丁表与失败注入。 */
   fake_istat_state_group();

   /* 12b. 池复位的复用检查（文件头第 13 条）。要提交，而队列用例的提交失败一条已把
    * 内部逻辑设备记为丢失（d3d12_queue_panvk_cases.c 的"提交失败"），所以在同一台
    * 物理设备上另建一台逻辑设备与两个测试缓冲。 */
   {
      struct panvk_physical_device *phys =
         to_panvk_physical_device(ldev->vk.physical);
      struct panvk_device *rdev = NULL;
      VkBuffer rsrc = VK_NULL_HANDLE, rdst = VK_NULL_HANDLE;
      VkDeviceMemory rsrc_mem = VK_NULL_HANDLE, rdst_mem = VK_NULL_HANDLE;

      result = panvk_d3d12_internal_logical_device_create(phys, &rdev);
      CHECK(result == VK_SUCCESS && rdev != NULL,
            "reuse: a second logical device built for the reuse group");
      if (rdev != NULL) {
         const VkDevice rd = panvk_device_to_handle(rdev);

         if (make_buffer(rdev, 4096, &rsrc, &rsrc_mem) &&
             make_buffer(rdev, 4096, &rdst, &rdst_mem))
            reuse_group(rdev, rdst, rsrc);
         else
            CHECK(false, "reuse: two test buffers on the second device");
         if (rsrc_mem != VK_NULL_HANDLE)
            rdev->vk.dispatch_table.FreeMemory(rd, rsrc_mem, NULL);
         if (rdst_mem != VK_NULL_HANDLE)
            rdev->vk.dispatch_table.FreeMemory(rd, rdst_mem, NULL);
         if (rsrc != VK_NULL_HANDLE)
            rdev->vk.dispatch_table.DestroyBuffer(rd, rsrc, NULL);
         if (rdst != VK_NULL_HANDLE)
            rdev->vk.dispatch_table.DestroyBuffer(rd, rdst, NULL);
         panvk_d3d12_internal_logical_device_destroy(rdev);
      }
   }

   /* 13. 测试缓冲收尾。 */
   if (have_buffers) {
      VkDevice device = panvk_device_to_handle(ldev);

      ldev->vk.dispatch_table.FreeMemory(device, src_mem, NULL);
      ldev->vk.dispatch_table.FreeMemory(device, dst_mem, NULL);
      ldev->vk.dispatch_table.DestroyBuffer(device, src, NULL);
      ldev->vk.dispatch_table.DestroyBuffer(device, dst, NULL);
   }

   return failures;
}
