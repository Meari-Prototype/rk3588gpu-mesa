/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-VKV-DEC

/*
 * panvk_video_gpu.h --
 *     Vulkan 视频解码队列的工作线程在 Mali 一侧的入口：一条内部 GPU 队列、一张
 *     复用的内部命令缓冲与常驻 CPU 映射的内部块。
 *
 *     内部 GPU 队列是节点 0 上的一条 PanVK GPU 队列（媒介优先级），不放进
 *     dev->queue_families、应用取不到。它只由工作线程使用：
 *
 *       · 录拷贝与内部着色器派发，经设备分派表的 Vulkan 入口（vkCmdCopyBuffer2、
 *         vkCmdDispatch 等），不直接调 CSF 内部函数；
 *       · 关闭之前录一条全局屏障（源 ALL_COMMANDS 与 MEMORY_WRITE，目的
 *         ALL_COMMANDS|HOST 与 MEMORY_READ|MEMORY_WRITE|HOST_READ），使提交末尾清
 *         Mali 的 L2；
 *       · 完成经它自己的时间线信号量由工作线程 CPU 等（上限 10 秒），不与组栅栏
 *         P、X 互等：内部队列上不排任何对 P、X 的等待与信号。
 *
 *     内部队列会经 vk_queue_init 挂进运行时的设备队列链表，而 vkDeviceWaitIdle
 *     在应用线程上会遍历这张表并向它提交空批。建成之后立刻从链表摘下，拆之前挂
 *     （vk_queue_finish 要求它在表上）：应用线程的 vkDeviceWaitIdle 因此碰不到它。
 *     建拆两步在一把静态锁内（与 D3D12 内部队列同一做法，见
 *     panvk_d3d12_queue.c 的 panvk_d3d12_queue_list_lock）；摘与挂的链表改动本身
 *     没有运行时的队列表锁可配合，这一点与 D3D12 内部队列相同。
 *
 *     内部块是 VkDeviceMemory（HOST_VISIBLE|HOST_COHERENT 且非 HOST_CACHED 的类型
 *     优先）加一条覆盖整块的 VkBuffer，CPU 映射常驻到拆块，32 位视频地址经
 *     panvk_video_memory_map32。公共层的码流块就是这种块，因此缓冲带
 *     TRANSFER_DST。
 *
 *     本头只在 Windows 档有意义（视频代码只在这一档编）。结构只给实现文件与主机
 *     单测看（打开 PANVK_VIDEO_DEVICE_IMPL，见 panvk_video_queue.h 的同一做法）。
 */

#ifndef PANVK_VIDEO_GPU_H
#define PANVK_VIDEO_GPU_H

#include <stdbool.h>
#include <stdint.h>

#include "vulkan/vulkan_core.h"

#ifdef __cplusplus
extern "C" {
#endif

struct panvk_device;
struct panvk_video_queue;
struct panvk_video_gpu;
struct panvk_video_gpu_block;

/* 内部命令缓冲等完成的上限：大于内核 5 秒的作业超时。超时之后队列按设备丢失处理。 */
#define PANVK_VIDEO_GPU_WAIT_TIMEOUT_NS (10ull * 1000 * 1000 * 1000ull)

/* 内部命令缓冲的状态。同一时刻至多一张打开；上一次取用没有交出（任务中途返回）时
 * 仍是 RECORDING，下一次取用先结束再复位；等完成超时之后是 IN_FLIGHT，此后不再
 * 取用，拆除时不拆命令池（GPU 可能仍在访问它）。 */
enum panvk_video_gpu_cmdbuf_state {
   PANVK_VIDEO_GPU_CMDBUF_UNUSED = 0,
   PANVK_VIDEO_GPU_CMDBUF_RECORDING,
   PANVK_VIDEO_GPU_CMDBUF_IN_FLIGHT,
};

#if defined(PANVK_VIDEO_DEVICE_IMPL) && defined(_WIN32)

#include "util/list.h"

/* 一块内部块：内存对象、覆盖整块的缓冲、常驻 CPU 映射、32 位视频地址与分配到的
 * 字节数（内存需求按对齐放大之后的值，公共层按它判定码流是否装得下）。 */
struct panvk_video_gpu_block {
   VkDeviceMemory memory;
   VkBuffer buffer;
   void *cpu;
   uint64_t size;
   uint64_t va;
   uint32_t alloc;
   bool mapped;
};

/* 一条视频解码队列的内部 GPU 队列。每条视频队列至多一个，登记在
 * panvk_video_gpu.c 的静态表里（不在 panvk_video_queue 的结构上另加字段）。 */
struct panvk_video_gpu {
   struct list_head link;
   struct panvk_device *device;
   struct panvk_video_queue *queue;
   unsigned arch;
   /* 内部 GPU 队列。建后从 device->vk.queues 摘下，拆之前挂回 */
   struct vk_queue *vk_queue;

   struct {
      VkSemaphore semaphore;
      /* 最后提交的完成点。只有工作线程取它 */
      uint64_t point;
      bool created;
   } timeline;

   struct {
      VkCommandPool pool;
      VkCommandBuffer cmdbuf;
      bool pool_created;
      enum panvk_video_gpu_cmdbuf_state state;
   } cmd;
};

#endif /* PANVK_VIDEO_DEVICE_IMPL && _WIN32 */

/* 取这条队列的内部 GPU 队列，第一次需要时建出（内部队列、时间线、命令池与一张
 * 命令缓冲）。只许在工作线程上、一段任务里调；别的线程调用回 NULL 并写一行。设备
 * 已丢失或 kmod 设备已移除时同样拒绝。失败时按相反次序收回已建的部分并写一行
 *（步名与 VkResult）；失败不缓存，下一次取用时重试。 */
struct panvk_video_gpu *
panvk_video_gpu_get(struct panvk_video_queue *queue);

/* 拆这条队列的内部 GPU 队列。在工作线程结束之前调（panvk_video_queue.c 的工作
 * 线程）：先拆命令池（等完成超时过的一律留着并写一行），再把队列挂回设备队列链表
 * 并拆掉，最后拆内部时间线。没有内部队列时什么都不做。 */
void
panvk_video_gpu_destroy(struct panvk_video_queue *queue);

/* 取用内部命令缓冲并开始录制。成功回 VK_SUCCESS 并把命令缓冲句柄写 *out_cmdbuf；
 * 调用方（解码一帧的执行）在这张缓冲上录拷码流与派发。上一次取用没有交出时先替它
 * 结束录制并写一行原因，再复位、开始录制。在途（等完成超时过）或设备丢失时回
 * VK_ERROR_DEVICE_LOST。 */
VkResult
panvk_video_gpu_begin(struct panvk_video_gpu *gpu, VkCommandBuffer *out_cmdbuf);

/* 在已打开的内部命令缓冲上录一次码流拷贝：源是应用 VkBuffer 的
 * [src_offset, src_offset + src_range)，目的偏移 0。src_range 为 0 时不录、成功；
 * 为 VK_WHOLE_SIZE 或大于目的块的字节数时不录、写一行原因、回
 * VK_ERROR_INITIALIZATION_FAILED。 */
VkResult
panvk_video_gpu_record_bitstream_copy(struct panvk_video_gpu *gpu,
                                      VkBuffer src_buffer,
                                      uint64_t src_offset, uint64_t src_range,
                                      struct panvk_video_gpu_block *dst);

/* 结束录制、录关闭前的全局屏障、提交到内部 GPU 队列并 CPU 等到完成（上限
 * PANVK_VIDEO_GPU_WAIT_TIMEOUT_NS）。超时或等待失败按设备丢失处理并记"在途"，此后
 * 取用一律回 VK_ERROR_DEVICE_LOST。 */
VkResult
panvk_video_gpu_end_and_wait(struct panvk_video_gpu *gpu);

/* --- 内部命令缓冲的状态机（纯逻辑，单测直接调） --- */

/* 取用：UNUSED 或 RECORDING -> RECORDING，回 0；IN_FLIGHT 不取用，回 -1。
 * *out_open 为真表示上一次取用没有交出（任务返回时仍打开），调用方先结束再复位。 */
int
panvk_video_gpu_cmdbuf_take(struct panvk_video_gpu *gpu, bool *out_open);

/* 交出：RECORDING -> UNUSED（提交并 CPU 等到完成之后）。IN_FLIGHT 与 UNUSED 不变。 */
void
panvk_video_gpu_cmdbuf_handover(struct panvk_video_gpu *gpu);

/* 记"在途"：RECORDING 或 UNUSED -> IN_FLIGHT，此后不再取用。 */
void
panvk_video_gpu_cmdbuf_in_flight(struct panvk_video_gpu *gpu);

bool
panvk_video_gpu_cmdbuf_is_in_flight(const struct panvk_video_gpu *gpu);

/* --- 码流拷贝的范围判定（纯逻辑，单测直接调） --- */

/* src_range 为 VK_WHOLE_SIZE 或大于 block_size 时不合法，*out_why 写短词
 * "whole-size" 或 "block-size"；其余（含 0 与等于块大小）合法，*out_why 为 NULL。 */
bool
panvk_video_gpu_copy_range_valid(uint64_t src_range, uint64_t block_size,
                                 const char **out_why);

/* --- 内部块 --- */

/* 建一块内部块（bytes 字节）：VkBuffer（TRANSFER_DST）加 VkDeviceMemory（HOST_VISIBLE|
 * HOST_COHERENT，非缓存优先）、常驻 CPU 映射与 32 位视频地址。成功回 0，*out_block、
 * *out_alloc（BO 句柄，公共层的块记录用）、*out_size 与 *out_va 都填好；失败回 -1
 * 并按原因写第一次的一行，不留下对象。 */
int
panvk_video_gpu_block_create(struct panvk_device *device, uint64_t bytes,
                             struct panvk_video_gpu_block **out_block,
                             uint32_t *out_alloc, uint64_t *out_size,
                             uint64_t *out_va);

/* 拆一块。keep_va 为 1 时只摘本文件的记录、整块留着（32 位地址可能还有在途作业
 * 在访问），并写一行原因；否则解 CPU 映射、拆缓冲、放内存（32 位映射在放 BO 之前
 * 解开），最后放块记录。 */
void
panvk_video_gpu_block_destroy(struct panvk_device *device,
                              struct panvk_video_gpu_block **io_block,
                              bool keep_va);

/* 常驻 CPU 映射的指针（块的起点）。 */
void *
panvk_video_gpu_block_cpu(const struct panvk_video_gpu_block *block);

uint64_t
panvk_video_gpu_block_size(const struct panvk_video_gpu_block *block);

#ifdef __cplusplus
}
#endif

#endif /* PANVK_VIDEO_GPU_H */
