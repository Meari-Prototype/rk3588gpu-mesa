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
 */

#include "panvk_d3d12.h"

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

#endif /* PAN_WDDM */
