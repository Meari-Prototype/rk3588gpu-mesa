/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PRES-FLIP
 *
 * 读一条 PanVK GPU 队列的内核组号：CSF 的 struct panvk_gpu_queue
 * （csf/panvk_queue.h）的 group_handle。呈现要按组号向 kmod 查运行时上下文与
 * 硬件队列（panvk_d3d12_queue.c 的 panvk_d3d12_internal_queue_present_handles）。
 *
 * 本文件只被 D3D12 驱动编译，编进 d3d12/meson.build 带 -DPAN_ARCH=10 的那份
 * 静态库（d3d12_panvk_dev_shader）：csf/panvk_queue.h 要求先定义 PAN_ARCH。
 * v10、v12、v13 共用这一份头，struct panvk_gpu_queue 的 vk 与 group_handle 两个
 * 成员不随 PAN_ARCH 变化，因此与 panvk_d3d12_bind.c 一样只编 v10 一份。按
 * container_of 取字段：结构的布局变了时这里随头文件一起重编，不会按旧偏移读。
 * JM（v6、v7）的同名结构没有 group_handle，在 PAN_WDDM 下也无法创建 GPU 队列；
 * 调用方在调用前核对队列的架构不小于 10。声明在 panvk_d3d12.h 的"队列"一节。
 *
 * 另有命令分配器复位检查（ISS-VK-CMD-GFX-T560 的一次性探针，panvk_d3d12_queue.c 的
 * "复用检查"）要的两项取值与一项单测入口：一个命令缓冲让三条子队列的同步对象各
 * 加几（struct panvk_cmd_buffer 的 state.sync_adds_total）、一条 GPU 队列三条子队列
 * 同步对象的当前序号（struct panvk_gpu_queue 的 syncobjs）。这两个结构里在它们之前
 * 的成员随 PAN_ARCH 变（例如子队列上下文与绘制状态），v12、v13 的偏移与这里编的
 * v10 不一定相同，所以调用方只在队列架构等于 10 时调用，别的架构退而比完成时间线。
 */

#include "panvk_d3d12.h"

#include "csf/panvk_cmd_buffer.h"
#include "csf/panvk_queue.h"

static_assert(PAN_ARCH >= 10,
              "the kernel group handle is a member of the CSF GPU queue");

#ifdef PAN_WDDM

uint32_t
panvk_d3d12_internal_queue_group(const struct vk_queue *vk_queue)
{
   if (vk_queue == NULL)
      return 0;
   return container_of(vk_queue, struct panvk_gpu_queue, vk)->group_handle;
}

bool
panvk_d3d12_internal_cmdbuf_sync_adds(VkCommandBuffer cmdbuf,
                                      uint64_t out_adds[3])
{
   STATIC_ASSERT(PANVK_SUBQUEUE_COUNT == 3);

   if (cmdbuf == VK_NULL_HANDLE || out_adds == NULL)
      return false;

   const struct panvk_cmd_buffer *cb = container_of(
      vk_command_buffer_from_handle(cmdbuf), struct panvk_cmd_buffer, vk);

   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
      out_adds[j] = cb->state.sync_adds_total[j];
   return true;
}

bool
panvk_d3d12_internal_queue_sync_seqnos(const struct vk_queue *vk_queue,
                                       uint64_t out_seqnos[3])
{
   if (vk_queue == NULL || out_seqnos == NULL)
      return false;

   const struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);

   if (panvk_priv_mem_host_addr(queue->syncobjs) == NULL)
      return false;

   /* 同步对象由 GPU 写：读之前按需失效 CPU 缓存（WB 映射时），读到的是 GPU 写过的
    * 值。读到之后 GPU 仍可能继续前进，比较只会偏保守。 */
   panvk_priv_mem_readback_array(queue->syncobjs, 0, struct panvk_cs_sync64,
                                 PANVK_SUBQUEUE_COUNT, syncobjs) {
      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
         out_seqnos[j] = syncobjs[j].seqno;
   }
   return true;
}

void
panvk_d3d12_internal_queue_sync_seqnos_set_for_test(
   const struct vk_queue *vk_queue, const uint64_t seqnos[3])
{
   if (vk_queue == NULL || seqnos == NULL)
      return;

   const struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);

   panvk_priv_mem_rmw_array(queue->syncobjs, 0, struct panvk_cs_sync64,
                            PANVK_SUBQUEUE_COUNT, syncobjs) {
      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
         syncobjs[j].seqno = seqnos[j];
   }
}

#endif /* PAN_WDDM */
