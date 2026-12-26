/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"队列"一节，原样搬出、次序不变，只经伞头包含：本头不含任何头，
 * 用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。这一节的调用规则、
 * 只读约定与所有权写在下面这一节的开头；全局规则与分节总表在 panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-QUE-QUEUE、D12-QUE-SUB、D12-QUE-TS、D12-PRES-FLIP
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_queue.h"
#endif

#ifndef PANVK_D3D12_API_QUEUE_H
#define PANVK_D3D12_API_QUEUE_H

/* ==========================================================================
 * 队列（D12-QUE-QUEUE、D12-QUE-SUB、D12-QUE-TS 与 D12-PRES-FLIP，文档
 * rk3588gpu-win/docs/d3d12/queues/command-queues/、rk3588gpu-win/docs/d3d12/queues/submission/、
 * rk3588gpu-win/docs/d3d12/queues/timestamps/ 与 rk3588gpu-win/docs/d3d12/present/flip-present/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口都在建设备之后、拆逻辑设备之前调用。一条 D3D12
 *   命令队列对应内部逻辑设备上的一条 PanVK GPU 队列（一个固件组、一个内核
 *   上下文），另有一条完成时间线。队列由本节的入口建、由本节的入口拆，逻辑
 *   设备的销毁路径看不到它们，因此拆队列必须早于拆逻辑设备。
 * - 优先级取 VkQueueGlobalPriorityKHR 的取值，原样交给 PanVK 的建队列路径。
 *   D3D12 的队列类型不参与这里的建法：三类队列都建在 GPU 族上，类型由前端
 *   的命令列表与队列对象区分。
 * - 只读：调用方把队列当不透明指针，不读也不写它的字段。需要等待时用
 *   panvk_d3d12_internal_queue_wait，不直接读完成时间线的值。取呈现要的两个
 *   句柄用 panvk_d3d12_internal_queue_present_handles，那一项只读。
 * - 所有权：建成的队列归调用方，用 panvk_d3d12_internal_queue_destroy 销毁。
 *   拆队列时按调用方的 skip_wait 与 kmod 设备的移除标志决定要不要 CPU 等到最后
 *   一个提交点，再拆 PanVK 队列与完成时间线；等待的结果交回调用方。
 * - 线程：建队列与拆队列经 panvk_d3d12_queue.c 的一把静态锁串行：建拆经
 *   vk_queue_init 与 vk_queue_finish 增删内部逻辑设备的队列链表
 *   （device->queues），这张链表不加锁，不同的队列之间因此也不能并行建拆。
 *   提交与等待不经这把锁；同一条队列的建、拆、等待与提交由调用方串行化。
 * ========================================================================== */

/* 建一条 PanVK GPU 队列与它的完成时间线。
 *
 * 用途：为一条 D3D12 命令队列建出内部逻辑设备上的一条 PanVK GPU 队列（一个
 *       固件组、一个内核上下文）和一条时间线 VkSemaphore。
 * 调用条件：逻辑设备已建好；priority 是 VkQueueGlobalPriorityKHR 的取值；
 *       out_queue 非空。
 * 返回：成功时 VK_SUCCESS 并经 out_queue 交出队列；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED；结构分配失败时
 *       VK_ERROR_OUT_OF_HOST_MEMORY；PanVK 一侧建队列或建完成时间线失败时返回
 *       它的 VkResult。失败时按相反次序收回已经建好的部分，不留下对象。
 * 所有权：成功之后队列归调用方，用 panvk_d3d12_internal_queue_destroy 销毁。
 */
VkResult
panvk_d3d12_internal_queue_create(struct panvk_device *device,
                                  VkQueueGlobalPriorityKHR priority,
                                  struct panvk_d3d12_queue **out_queue);

/* 把一批命令缓冲交给队列，并在完成时间线上信号下一个点。
 *
 * 用途：D3D12 的 ExecuteCommandLists 把一张或多张命令列表对应的 PanVK 命令缓冲
 *       一次交给这条队列。提交是同步的：返回时命令已经交到队列的内核上下文，
 *       运行时随后在同一上下文上发的 GPU 信号排在这批命令之后。
 *
 *       init_query_pools 非空时（init_query_pool_count 个，都是
 *       panvk_d3d12_internal_query_pool_create 交出的池），本入口先录一条队列
 *       自有的命令缓冲：对每个池调 panvk_d3d12_internal_cmd_init_query_pool
 *       （整池复位后按池的类型逐下标写一次：时间戳写时间戳，遮挡与统计空开空关），
 *       放在 cmdbufs 之前，与它们在同一个
 *       VkSubmitInfo2 里交出。做法照 vkd3d-proton 的
 *       d3d12_command_queue_transition_pool_build：队列自有一个命令池与 16 条
 *       轮流使用的命令缓冲，一条命令缓冲重录之前先 CPU 等到它上一次所在提交的
 *       点（vkd3d-proton 另建一条时间线，本入口用队列的完成时间线：初始化命令
 *       缓冲与 cmdbufs 在同一次提交里，完成时间线到达这次的点即表示它已执行
 *       完）。命令池在第一次初始化时建，拆队列时随队列拆。
 * 调用条件：队列已建好；count 为 0 时 cmdbufs 可以为 NULL，否则非空，每个都是
 *       这块内部逻辑设备上录好的 VkCommandBuffer；init_query_pool_count 为 0 时
 *       init_query_pools 可以为 NULL，否则非空、每项非空；out_point 非空。同一
 *       条队列的提交由调用方串行化：本入口不加锁。
 * 返回：成功时 VK_SUCCESS，经 out_point 交出这次提交的信号点（从 1 起每次加 1）；
 *       参数为空时 VK_ERROR_INITIALIZATION_FAILED；命令缓冲数组分配失败时
 *       VK_ERROR_OUT_OF_HOST_MEMORY；建初始化命令池、取用或录制初始化命令缓冲、
 *       等它上一次的提交点失败时返回那一步的 VkResult（等待超时为 VK_TIMEOUT），
 *       写一行步名，整批不交；提交失败时返回它的 VkResult。失败时点不前进，
 *       out_point 不写。
 * 所有权：不改所有权。命令缓冲在这次提交完成之前（完成时间线到达 out_point
 *       交出的点之前）不得复位或释放（Vulkan 的
 *       VUID-vkResetCommandBuffer-commandBuffer-00045 与
 *       VUID-vkFreeCommandBuffers-pCommandBuffers-00047）。查询池在这次提交
 *       完成之前不得销毁。
 */
VkResult
panvk_d3d12_internal_queue_submit(struct panvk_d3d12_queue *queue,
                                  void *const *init_query_pools,
                                  uint32_t init_query_pool_count,
                                  const VkCommandBuffer *cmdbufs,
                                  uint32_t count, uint64_t *out_point);

/* 与 panvk_d3d12_internal_queue_submit 相同，另带这次提交的标记数据 markers。
 *
 * 用途：D3D12 前端把一张或多张带 ENABLE_MARKERS 的命令列表的 API 序号数组与
 *       历史缓冲句柄随提交交给运行时（D3DDDICB_SUBMITCOMMAND 的标记尾部，数据
 *       结构见 lib/kmod/pan_wddm_markers.h）。标记数据挂在这次提交的最后一个提交
 *       包上，PanVK 一侧的分包与"最后一个包"的判定在 panvk_vX_gpu_queue_wddm.c 的
 *       submit_streams 钩子。markers 为空时与原入口逐字节相同。
 *
 *       队列的提交模式不是 VK_QUEUE_SUBMIT_MODE_IMMEDIATE 时丢弃标记、仍然提交，
 *       写一行原因（只写第一次）。标记只在本次提交期间有效：前端在队列的提交锁
 *       内建好数组与结构，本入口返回之前一直有效，本入口与 PanVK 都不保存它们。
 * 调用条件：与原入口相同（队列已建好、out_point 非空、同一条队列的提交由调用方
 *       串行化）。
 * 返回：与原入口相同；标记不影响返回码，丢弃标记不使提交失败。
 * 所有权：不改所有权；markers 及其数组归调用方，本入口返回之后不再读。
 */
VkResult
panvk_d3d12_internal_queue_submit_markers(
   struct panvk_d3d12_queue *queue, void *const *init_query_pools,
   uint32_t init_query_pool_count, const VkCommandBuffer *cmdbufs,
   uint32_t count, const struct pan_wddm_submit_markers *markers,
   uint64_t *out_point);

/* 在完成时间线上等一个提交点。
 *
 * 用途：CPU 等待这条队列的完成时间线到达 point，拆队列与调试时用。
 * 调用条件：队列已建好；point 是之前提交得到的点；timeout_ns 是相对超时，
 *       UINT64_MAX 表示一直等。
 * 返回：点已到时 VK_SUCCESS；超时 VK_TIMEOUT；队列为空或完成时间线为空时
 *       VK_ERROR_INITIALIZATION_FAILED；设备丢失时 VK_ERROR_DEVICE_LOST。
 * 所有权：不改所有权。
 */
VkResult
panvk_d3d12_internal_queue_wait(struct panvk_d3d12_queue *queue,
                                uint64_t point, uint64_t timeout_ns);

/* 读内部设备的时间戳频率与当前计数。
 *
 * 用途：为 D3D12 前端的队列建成行提供时间基。频率取 kmod 设备的
 *       props.timestamp_frequency，当前计数取 pan_kmod_query_timestamp；两者与
 *       内核给运行时的时钟校准同源（见文档 rk3588gpu-win/docs/d3d12/queues/timestamps/）。
 * 调用条件：逻辑设备已建好；out_frequency 与 out_counter 非空。
 * 返回：两项都取到时返回真，经两个输出交出频率（Hz）与计数（ticks）；逻辑设备
 *       或 kmod 设备为空、输出为空、kmod 报的频率为 0 时返回假并写一行原因。
 *       返回假只影响建成行的两项，队列仍然可用。
 * 所有权：不改所有权。
 */
bool
panvk_d3d12_internal_timestamp_info(struct panvk_device *device,
                                    uint64_t *out_frequency,
                                    uint64_t *out_counter);

/* 拆一条队列。
 *
 * 用途：先按 skip_wait 与设备状态决定要不要 CPU 等到最后一个提交点，再拆查询池
 *       初始化用的命令池（建过时）、PanVK GPU 队列与完成时间线。
 * 调用条件：这块队列上不再有提交；队列必须在逻辑设备之前拆。queue 可以为
 *       NULL，此时什么也不做。skip_wait 为真表示调用方已经决定不等（设备已移除、
 *       前端正在收尾），此时不等并回 VK_SUCCESS；kmod 设备已标成移除时也不等，
 *       回 VK_ERROR_DEVICE_LOST；其余情形照旧等到最后一个提交点，上限 10 秒，结果
 *       取等待的返回值。跳过等待、超时与失败都仍然拆，各写一行说明。
 * 返回：拆除仍然完成时回等待那一步的结果：VK_SUCCESS、VK_TIMEOUT（点名没在时限
 *       内到）或等待本身的失败码（设备丢失是 VK_ERROR_DEVICE_LOST）。VK_TIMEOUT 与
 *       VK_ERROR_DEVICE_LOST 都表示最后一次提交不再保证完成，前端据此按设备已
 *       移除处理。
 * 所有权：销毁之后队列不再可用。
 */
VkResult
panvk_d3d12_internal_queue_destroy(struct panvk_d3d12_queue *queue,
                                   bool skip_wait);

/* 取呈现要的两项句柄：队列内核上下文的运行时 HANDLE 与组的硬件队列。
 *
 * 用途：D3D12 的翻页呈现（pfnPresent）要把它填进呈现回调的两个出参——运行时的
 *       上下文 HANDLE（pfnPresentCb 的 hContext）与硬件队列（系统打开硬件调度时
 *       才有）。两项都取自队列的内核上下文：组句柄是建队列时 PanVK 建的固件组，
 *       运行时上下文由 kmod 的组句柄查询按组号查表取得。
 * 调用条件：队列已建好；三个输出非空。只读查询，可以在任意时点调用，不加锁：
 *       kmod 的组句柄表与硬件队列记录各自带锁，本入口不持别的锁，也不改队列、
 *       组与硬件队列的状态。
 * 返回：查询运行完时为真，经三个输出交出两个句柄。交回的上下文句柄可以是空的：
 *       设备不是经 D3D 运行时回调建的（例如单测的假 kmod 设备）时没有运行时
 *       上下文这一层。out_has_hw_queue 为假时 out_hw_queue 写 0（系统没有打开
 *       硬件调度，或组没有硬件队列记录）。队列为空、队列没有内核上下文或组号
 *       不合法时返回假，三个输出清零并写一行原因。
 * 所有权：不改所有权；两个句柄归 kmod 设备，本入口只交出取值。
 */
bool
panvk_d3d12_internal_queue_present_handles(struct panvk_d3d12_queue *queue,
                                           void **out_rt_context,
                                           uint64_t *out_hw_queue,
                                           bool *out_has_hw_queue);

/* 读一条 PanVK GPU 队列的内核组号。
 *
 * 用途：呈现按组号向 kmod 查运行时上下文与硬件队列。组号是 CSF 的
 *       struct panvk_gpu_queue 的 group_handle，按 container_of 从 vk 成员取，
 *       实现在带 -DPAN_ARCH=10 的那份库里（panvk_d3d12_queue_group.c）。
 * 调用条件：vk_queue 是 CSF 架构（v10 及以后）的 PanVK GPU 队列的 vk 成员；
 *       调用方先核对队列的架构。
 * 返回：组号；vk_queue 为空时回 0。0 不是有效组号（kmod 的组号从 1 起）。
 * 所有权：不改所有权。 */
uint32_t
panvk_d3d12_internal_queue_group(const struct vk_queue *vk_queue);

/* 取队列的内核上下文（组的身份），供 GPU 等/信号与组查询。架构不小于 10 时按
 * panvk_d3d12_internal_queue_group 读队列的 CSF 组号；架构小于 10 或 queue 为空
 * 时回 0（内核组号从 1 起，0 不是合法句柄）。
 * 所有权：不改所有权，只交出组号的取值。 */
uint32_t
panvk_d3d12_internal_queue_group_handle(struct panvk_d3d12_queue *queue);

/* 单测入口：与 panvk_d3d12_internal_queue_group_handle 同一取值，只供单测核对
 * 读到的组号就是建组时 kmod 交出的那一个；驱动代码不调用。 */
static inline uint32_t
panvk_d3d12_internal_queue_group_for_test(struct panvk_d3d12_queue *queue)
{
   return panvk_d3d12_internal_queue_group_handle(queue);
}

/* 单测入口：这条队列上"这次提交一个包也没有、标记数据交不出去"的次数。原因
 * 日志只在第一次写出，之后只计数；单测用它核对丢弃确实发生且只计一次。队列为空
 * 时回 0。驱动代码不调用。 */
uint32_t
panvk_d3d12_internal_queue_markers_dropped_for_test(
   struct panvk_d3d12_queue *queue);

/* 命令分配器复位的复用检查（ISS-VK-CMD-GFX-T560 的一次性探针，一直开、只计数；做法与
 * 读法见 panvk_d3d12_queue.c 的"复用检查"一节）。
 *
 * D3D12 规定命令分配器 Reset 之前，从它录出的命令列表在 GPU 上都已执行完。本节在
 * 每次提交后给每个命令缓冲记下"最后一次提交"（队列序号、完成时间线的点、三条子
 * 队列同步对象的目标序号），池复位前逐个比较 GPU 当前的进度，数出提前复位的次数，
 * 拆队列时写一行 X-ISS-VK-CMD-GFX-T560 umd reuse。
 *
 * 计数是进程级的，由 panvk_d3d12_queue.c 的一把锁保护；单测经
 * panvk_d3d12_internal_queue_reuse_stats_for_test 读一份拷贝。 */
struct panvk_d3d12_reuse_stats {
   /* 比较过的命令缓冲记录数 */
   uint64_t checks;
   /* 其中至少一条子队列（或完成时间线）还没到目标的 */
   uint64_t early;
   /* 没有比较的记录：队列已拆，或 kmod 设备已移除 */
   uint64_t skipped;
   /* 比较过的记录里完成时间线还没到记下的点的（与 early 对照：时间线在整批的
    * 全部工作之后才信号） */
   uint64_t early_tl;
   /* early 里差得最多的一次：差值、出处（'s' 逐子队列、't' 完成时间线，0 表示
    * 还没有 early）与子队列号（出处为 's' 时有效） */
   uint64_t max_lag;
   char max_lag_kind;
   /* 最近一次比较用的办法（'s' 或 't'），还没有 early 时 max_lag 按它写 */
   char mode;
   uint32_t max_lag_subqueue;
};

/* 读一个命令缓冲让三条子队列的同步对象各加几（CSF 的 struct panvk_cmd_buffer 的
 * state.sync_adds_total）。实现在带 -DPAN_ARCH=10 的那份库里
 * （panvk_d3d12_queue_group.c）；调用方只在队列架构等于 10 时调用。cmdbuf 为空或
 * out_adds 为空时回假。 */
bool
panvk_d3d12_internal_cmdbuf_sync_adds(VkCommandBuffer cmdbuf,
                                      uint64_t out_adds[3]);

/* 读一条 PanVK GPU 队列三条子队列同步对象的当前序号（CSF 的 struct
 * panvk_gpu_queue 的 syncobjs，建队列时各置 1，之后只由 GPU 加）。实现与调用条件
 * 同上一项。参数为空或同步对象没有 CPU 映射时回假。 */
bool
panvk_d3d12_internal_queue_sync_seqnos(const struct vk_queue *vk_queue,
                                       uint64_t out_seqnos[3]);

/* 单测入口：把三条子队列同步对象的序号直接写成 seqnos（假 kmod 不执行命令流，同步
 * 对象不会自己前进）。驱动代码不调用。 */
void
panvk_d3d12_internal_queue_sync_seqnos_set_for_test(
   const struct vk_queue *vk_queue, const uint64_t seqnos[3]);

/* 池复位之前调用：对池里有记录的每个命令缓冲比较一次，计数，删掉这些记录。
 * device 或 pool 为空时不做。 */
void
panvk_d3d12_internal_queue_reuse_check(struct panvk_device *device,
                                       VkCommandPool pool);

/* 拆池之前调用：删掉池里命令缓冲的记录，不比较、不计数。 */
void
panvk_d3d12_internal_queue_reuse_forget(VkCommandPool pool);

/* 把计数写成一行 "X-ISS-VK-CMD-GFX-T560 umd reuse checks=<n> early=<n> skipped=<n>
 * max_lag=<sq|tl>:<n> queue=<序号> early_tl=<n> lag_subqueue=<n>"（不带换行）。
 * 返回 snprintf 的返回值；参数为空时回 -1。 */
int
panvk_d3d12_internal_queue_reuse_format(char *buf, size_t size,
                                        const struct panvk_d3d12_reuse_stats *stats,
                                        uint32_t queue_serial);

/* 单测入口：计数的一份拷贝；队列的序号；把队列三条子队列的同步对象写成它已提交
 * 的全部命令缓冲都执行完时的序号。驱动代码不调用。 */
void
panvk_d3d12_internal_queue_reuse_stats_for_test(
   struct panvk_d3d12_reuse_stats *out);
uint32_t
panvk_d3d12_internal_queue_serial_for_test(struct panvk_d3d12_queue *queue);
void
panvk_d3d12_internal_queue_complete_for_test(struct panvk_d3d12_queue *queue);

#endif /* PANVK_D3D12_API_QUEUE_H */
