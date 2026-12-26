/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"命令"一节，原样搬出、次序不变，只经伞头包含：本头不含任何头，
 * 用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。这一节的调用规则、
 * 只读约定与所有权写在下面这一节的开头；全局规则与分节总表在 panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-CMD-HOOK
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_cmd.h"
#endif

#ifndef PANVK_D3D12_API_CMD_H
#define PANVK_D3D12_API_CMD_H

/* ==========================================================================
 * 命令（D12-CMD-HOOK，文档 rk3588gpu-win/docs/d3d12/commands/cmdbuf-hook/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口（后端表的命令一节转接其中的大部分，另有只由
 *   队列一节调用的 cmd_init_query_pool）都在建设备之后、拆逻辑设备之前调用。一个
 *   D3D12 命令分配器对应本节的一个 PanVK 命令池，命令缓冲从池里取。命令缓冲
 *   属于池：拆池连带收回池里的全部命令缓冲，拆池前不须逐个交还。
 * - 录制的开始与结束成对：cmdbuf_acquire 已经开始录制，录完调 cmdbuf_end；
 *   两步之间调 cmd_barrier、cmd_copy_buffer、cmd_update_buffer、cmd_fill_buffer、
 *   cmd_write_timestamp、cmd_begin_query、cmd_end_query、cmd_copy_query_results、
 *   cmd_bind_compute_shader、cmd_dispatch、cmd_dispatch_indirect、
 *   cmd_dispatch_indirect_state、cmd_set_predicate、
 *   cmd_set_forced_sample_count 与 cmd_present_order 往里录命令。
 *   开始标志为 0：不设
 *   ONE_TIME_SUBMIT（已关闭的列表可以多次执行），不设 SIMULTANEOUS_USE
 *   （D3D12 不允许同一张列表并发执行）。
 * - 复用句柄（cmdbuf_acquire 的 reuse）须是本池交出的、已经结束录制或者池已
 *   复位（cmd_pool_reset）的句柄；这一记账归调用方。池、命令缓冲、查询池、
 *   缓冲与着色器的句柄按不透明指针传，调用方不读也不写它们的字段。
 * - 查询池是 VK_QUERY_TYPE_TIMESTAMP、VK_QUERY_TYPE_OCCLUSION 或
 *   VK_QUERY_TYPE_PIPELINE_STATISTICS 的池，三种对应 D3D12 的查询堆类型。建池时
 *   不复位；第一次被提交引用时由队列一节在那一批最前面调 cmd_init_query_pool：
 *   时间戳池整池复位后逐下标写一次时间戳，遮挡与统计池整池复位后逐下标空开空关
 *   一次（照 vkd3d-proton 的 d3d12_command_queue_init_query_heap），之后每个下标
 *   都可用。写时间戳的入口先复位这一个查询再写，阶段固定 ALL_COMMANDS（之前的
 *   命令全部完成之后盖时间戳，照 vkd3d-proton 对 D3D12 EndQuery 的做法）；开始与
 *   结束查询的入口对应 vkCmdBeginQuery 与 vkCmdEndQuery，开始查询的 reset 参数
 *   为真时先复位这一个查询再开始；复制结果按调用方给的步长、64 位、等待（WAIT）交。
 * - 绑定计算着色器经设备的 shader_ops（PanVK 的 cmd_bind_shaders）把着色器记
 *   进命令缓冲的计算状态；随后的 cmd_dispatch、cmd_dispatch_indirect 用它执行。
 *   着色器对象来自着色器一节的编译入口，销毁归着色器一节。
 * - 提交归队列一节：本节不提交命令缓冲，也不建队列。
 * - 所有权：池、命令缓冲与查询池由本节建、由本节收回；池的销毁是命令缓冲唯一
 *   的回收点，查询池的销毁入口收回它自己的对象。
 * - 线程：本节的入口不加锁。同一个池的取用、结束与复位由调用方串行化（D3D12
 *   的分配器与录制中的列表由应用外部同步）；不同的池之间没有共享状态。
 * - 阶段与访问掩码是 64 位值，取值等于 VkPipelineStageFlagBits2 与
 *   VkAccessFlagBits2 的对应位（D3D12 前端的常量在 d3d12_cmd_rules.h，两处
 *   的相等由编译期断言核对），按原样交给 Vulkan 的屏障入口。
 * ========================================================================== */

/* 建一个 PanVK 命令池。
 *
 * 用途：为一个 D3D12 命令分配器建出内部逻辑设备上的一个 VkCommandPool。
 * 调用条件：逻辑设备已建好；out_pool 非空。
 * 返回：成功时 VK_SUCCESS 并经 out_pool 交出池；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED；PanVK 一侧建失败时返回它的 VkResult。
 * 所有权：成功之后池归调用方，用 panvk_d3d12_internal_cmd_pool_destroy 销毁。 */
VkResult
panvk_d3d12_internal_cmd_pool_create(struct panvk_device *device,
                                     void **out_pool);

/* 复位一个 PanVK 命令池。
 *
 * 用途：D3D12 的分配器复位时把整池退回初始状态，池里的全部命令缓冲回到可以
 *       再次取用的状态，CS 流块由池自带的内存池复用。
 * 调用条件：逻辑设备与池已建好。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED；复位
 *       失败时返回它的 VkResult。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_pool_reset(struct panvk_device *device, void *pool);

/* 销毁一个 PanVK 命令池。
 *
 * 用途：销毁 VkCommandPool 与池对象，连带收回池里的全部命令缓冲。
 * 调用条件：池上交出的命令缓冲不再被提交引用；pool 可以为 NULL，此时什么也
 *       不做。
 * 所有权：销毁之后池与它的命令缓冲不再可用。 */
void
panvk_d3d12_internal_cmd_pool_destroy(struct panvk_device *device, void *pool);

/* 从池里取一个命令缓冲并开始录制。
 *
 * 用途：D3D12 的列表复位（或第一次复位）时取用它录制用的命令缓冲。
 * 调用条件：逻辑设备与池已建好；out_cmdbuf 非空。reuse 为 NULL 时分配新的
 *       命令缓冲；非 NULL 时复用该句柄（先复位再开始录制），句柄须是本池交出
 *       的、已经结束录制或者池已复位的。
 * 返回：成功时 VK_SUCCESS 并经 out_cmdbuf 交出已开始录制的命令缓冲；参数为空
 *       时 VK_ERROR_INITIALIZATION_FAILED；复位、分配或开始失败时返回它的
 *       VkResult，失败后命令缓冲不交出。
 * 所有权：命令缓冲属于池，归调用方使用；用本节的 cmdbuf_end 结束录制，由池
 *       的销毁收回。 */
VkResult
panvk_d3d12_internal_cmdbuf_acquire(struct panvk_device *device, void *pool,
                                    void *reuse, void **out_cmdbuf);

/* 结束一张命令缓冲的录制。
 *
 * 用途：D3D12 的列表关闭时结束命令缓冲，之后它可以交给队列（队列一节）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲已经由 cmdbuf_acquire 开始
 *       录制。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED；结束
 *       失败（含录制中记下的错误）时返回它的 VkResult。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmdbuf_end(struct panvk_device *device, void *cmdbuf);

/* 往命令缓冲里录一条全局内存屏障。
 *
 * 用途：D3D12 的资源屏障与列表关闭时的全屏障都落到这里。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。四个掩码的取值等于
 *       VkPipelineStageFlagBits2 与 VkAccessFlagBits2 的对应位。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_barrier(struct panvk_device *device, void *cmdbuf,
                                 uint64_t src_stages, uint64_t src_access,
                                 uint64_t dst_stages, uint64_t dst_access);

/* 往命令缓冲里录一次缓冲拷贝。
 *
 * 用途：D3D12 的 CopyBufferRegion 与 ResourceCopy 的整段拷贝落到这里。
 * 调用条件：device 与 cmdbuf 非空，两个缓冲都已建成（内存一节的建缓冲入口），
 *       size 非 0；偏移与大小不越界由调用方按 64 位核算。
 * 返回：成功时 VK_SUCCESS；参数为空或 size 为 0 时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_copy_buffer(struct panvk_device *device, void *cmdbuf,
                                     VkBuffer dst_buffer, uint64_t dst_offset,
                                     VkBuffer src_buffer, uint64_t src_offset,
                                     uint64_t size);

/* 往命令缓冲里录一次缓冲更新（CPU 数据写进缓冲的一段）。
 *
 * 用途：D3D12 的立即写入（WriteBufferImmediate）落到这里。
 * 调用条件：device 与 cmdbuf 非空，缓冲已建成，data 非空；size 非 0、不大于
 *       65536，offset 与 size 都按 4 字节对齐（Vulkan 更新命令的前置条件）。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：data 只读，返回之后调用方即可释放。 */
VkResult
panvk_d3d12_internal_cmd_update_buffer(struct panvk_device *device,
                                       void *cmdbuf, VkBuffer buffer,
                                       uint64_t offset, uint64_t size,
                                       const void *data);

/* 往命令缓冲里录一次缓冲填充。
 *
 * 用途：D3D12 的 UAV 清除中能按 4 字节重复的图案落到这里。
 * 调用条件：device 与 cmdbuf 非空，缓冲已建成；size 非 0 且按 4 字节对齐，
 *       offset 按 4 字节对齐（Vulkan 填充命令的前置条件）。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_fill_buffer(struct panvk_device *device, void *cmdbuf,
                                     VkBuffer buffer, uint64_t offset,
                                     uint64_t size, uint32_t value);

/* 建一个查询池。
 *
 * 用途：为一个 D3D12 查询堆建出内部逻辑设备上的一个 Vulkan 查询池。时间戳堆
 *       （TIMESTAMP 与 COPY_QUEUE_TIMESTAMP）用 VK_QUERY_TYPE_TIMESTAMP；遮挡堆
 *       （OCCLUSION，同时给 OCCLUSION 与 BINARY_OCCLUSION 两种查询用）用
 *       VK_QUERY_TYPE_OCCLUSION；两类管线统计堆用 VK_QUERY_TYPE_PIPELINE_STATISTICS；
 *       流输出统计堆用 VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT；管线统计 1 的
 *       堆另建的网格图元池用 VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT（网格图元
 *       在 Vulkan 里不是管线统计的一位，一项结果 8 字节）。
 *       流输出统计池每项的结果是两个 64 位值（写进缓冲的图元数与需要的图元数），
 *       池背后是缓冲，不经首次提交初始化：它在主机上复位，结果由复制入口解析。
 * 调用条件：逻辑设备已建好；query_type 是上面五种之一；count 非 0；statistics 在
 *       query_type 为 VK_QUERY_TYPE_PIPELINE_STATISTICS 时非 0（Vulkan 的统计位，
 *       本池要计的分项），其余类型必须为 0。统计池还要求逻辑设备启用了
 *       pipelineStatisticsQuery（PanVK 没有这个特性时不建统计池），请求任务或网格
 *       调用数的两位时还要求 meshShaderQueries；网格图元生成池同样要求
 *       meshShaderQueries；流输出统计池要求逻辑设备启用了 transformFeedback 且
 *       物理设备报告了 transformFeedbackQueries。
 * 返回：成功时 VK_SUCCESS 并经 out_pool 交出池；参数为空、count 为 0、类型不在上面
 *       五种里、统计位与类型不配时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED；
 *       统计查询、网格图元查询或流输出查询的能力没有启用时同样写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED；建池失败时返回它的 VkResult。
 * 所有权：成功之后池归调用方，用 panvk_d3d12_internal_query_pool_destroy
 *       销毁。 */
VkResult
panvk_d3d12_internal_query_pool_create(struct panvk_device *device,
                                       VkQueryType query_type, uint32_t count,
                                       VkQueryPipelineStatisticFlags statistics,
                                       void **out_pool);

/* 销毁一个查询池。
 *
 * 用途：收回建查询池入口交出的查询池与它的报告内存。
 * 调用条件：池上没有等待解析的查询；pool 可以为 NULL，此时什么也不做。
 * 所有权：销毁之后查询池不再可用。 */
void
panvk_d3d12_internal_query_pool_destroy(struct panvk_device *device,
                                        void *pool);

/* 在主机上复位一个查询池的一段下标。
 *
 * 用途：D3D12 的查询堆在主机上一次复位若干项（照 vkd3d-proton 的
 *       d3d12_device_ResetQueryHeap）。只有启用了 hostQueryReset 的内部逻辑设备
 *       才能调用（Vulkan 的 vkResetQueryPool 要求这个特性）。
 * 调用条件：device 与 pool 非空；first 加 count 不越过池的下标范围（越界由调用方
 *       核对）；这一批里这些下标没有还在执行或等待解析的查询。
 * 返回：成功时 VK_SUCCESS；参数为空时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_query_pool_reset(struct panvk_device *device, void *pool,
                                      uint32_t first, uint32_t count);

/* 往命令缓冲里录一个查询池的初始化：整池复位，再按池的类型逐下标写一次。
 *
 * 用途：队列一节在一批提交的最前面初始化第一次被引用的查询池（做法照
 *       vkd3d-proton 的 d3d12_command_queue_init_query_heap）。之后带等待的结果
 *       复制对从未写过的下标读到的也是可用的结果，满足
 *       VUID-vkCmdCopyQueryPoolResults-None-09402。时间戳池逐下标写一次时间戳，
 *       阶段取 TOP_OF_PIPE：vkd3d-proton 用 VK_PIPELINE_STAGE_2_NONE，PanVK 的
 *       时间戳入口要求阶段恰好一位（NONE 为 0），TOP_OF_PIPE 同样不等之前的命令。
 *       遮挡、统计与网格图元生成池逐下标空开空关一次，控制位为 0。
 *       流输出统计池不经本入口初始化（写一行原因并回失败）：它的两个报告由绘制
 *       路径按流号累加，开始时清零，没有可空开空关的计数器；池由主机复位。
 * 调用条件：device、cmdbuf 与 pool 非空；这张命令缓冲正在录制，不在渲染通道
 *       里；池不是流输出统计池。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_init_query_pool(struct panvk_device *device,
                                         void *cmdbuf, void *pool);

/* 往命令缓冲里录"复位一个查询再写一个时间戳"。
 *
 * 用途：D3D12 的 EndQuery（TIMESTAMP）落到这里。
 * 调用条件：device、cmdbuf 与 pool 非空；池是时间戳池；这张命令缓冲正在录制；
 *       index 是池内的查询下标（越界由调用方核对）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_write_timestamp(struct panvk_device *device,
                                         void *cmdbuf, void *pool,
                                         uint32_t index);

/* 往命令缓冲里录一次查询的开始。
 *
 * 用途：D3D12 的 BeginQuery（遮挡、二值遮挡、管线统计、流输出统计，管线统计 1
 *       另对网格图元生成池再录一次）落到这里。
 *       流输出统计按流号开始：流的报告按流分开累加，一次只开一条流。
 * 调用条件：device、cmdbuf 与 pool 非空；池是遮挡池、统计池、网格图元生成池或
 *       流输出统计池；这张命令缓冲正在录制；index 是池内的查询下标（越界由调用
 *       方核对）。stream 是流号：流输出统计池取 0～3（Vulkan 的
 *       maxTransformFeedbackStreams），其余池
 *       必须为 0。precise 为真时置
 *       VK_QUERY_CONTROL_PRECISE_BIT（PanVK 只在启用了 occlusionQueryPrecise 的
 *       设备上接受它）。reset 为真时先录一次 vkCmdResetQueryPool 复位这一个槽再
 *       开始：统计查询在渲染通道外开始，复位可以录在通道外；遮挡查询的一段可能
 *       在渲染通道内开始，那时命令缓冲里的复位不合法，因此遮挡传假，靠命令池在
 *       主机上复位自己的查询池。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED；池不是流输出
 *       统计池而 stream 不是 0、或流输出统计池的 stream 不小于 4 时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_begin_query(struct panvk_device *device, void *cmdbuf,
                                     void *pool, uint32_t index, bool precise,
                                     bool reset, uint32_t stream);

/* 往命令缓冲里录一次查询的结束。
 *
 * 用途：D3D12 的 EndQuery（遮挡、二值遮挡、管线统计、流输出统计，管线统计 1 另对
 *       网格图元生成池再录一次）落到这里。
 * 调用条件：device、cmdbuf 与 pool 非空；池是遮挡池、统计池、网格图元生成池或
 *       流输出统计池；这张命令缓冲正在录制；index 在同一张命令缓冲里刚刚开始过
 *       （Vulkan 要求开始与结束在同一张命令缓冲、同一段渲染通道里）。stream 与
 *       开始入口的同一参数相同：流输出统计池取开始时的流号，其余池必须为 0。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED；流号不合
 *       上面条件时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_end_query(struct panvk_device *device, void *cmdbuf,
                                   void *pool, uint32_t index, uint32_t stream);

/* 往命令缓冲里录一次查询结果的复制。
 *
 * 用途：D3D12 的 ResolveQueryData（五种查询）落到这里。管线统计 1 的网格图元池
 *       用同一个入口复制，步长按一条结果 8 字节核对。
 * 调用条件：device、cmdbuf、pool 与 buffer 非空；count 非 0；offset 与 stride 都
 *       按 8 字节对齐；stride 不小于该池一项结果的字节数（时间戳、遮挡与网格图元
 *       生成一项 8 字节，流输出统计一项 16 字节，管线统计一项是启用的统计位个数
 *       乘以 8）；
 *       first 加 count 不越过池的
 *       下标范围、offset 加 stride * count 不越过缓冲（越界由调用方按 64 位核算）。
 *       每条结果 64 位、等待。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_copy_query_results(struct panvk_device *device,
                                            void *cmdbuf, void *pool,
                                            uint32_t first, uint32_t count,
                                            VkBuffer buffer, uint64_t offset,
                                            uint64_t stride);

/* 往命令缓冲里绑一个计算着色器。
 *
 * 用途：D3D12 的派发之前把管线状态编出的着色器记进命令缓冲的计算状态。
 * 调用条件：device、cmdbuf 与 shader 非空；shader 是着色器一节的编译入口在
 *       本设备上编出的着色器；这张命令缓冲正在录制。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：着色器归编译入口的调用方，本入口只记下指针，不增减引用。 */
VkResult
panvk_d3d12_internal_cmd_bind_compute_shader(struct panvk_device *device,
                                             void *cmdbuf,
                                             struct panvk_shader *shader);

/* 往命令缓冲里录一次直接派发。
 *
 * 用途：D3D12 的 Dispatch 落到这里。
 * 调用条件：device 与 cmdbuf 非空；x、y、z 都非 0（D3D12 一侧对 0 维按规则
 *       跳过，不调用本节）；之前已用 cmd_bind_compute_shader 绑好计算着色器。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_dispatch(struct panvk_device *device, void *cmdbuf,
                                  uint32_t x, uint32_t y, uint32_t z);

/* 往命令缓冲里录一次间接派发。
 *
 * 用途：D3D12 的 ExecuteIndirect（只派发的命令签名）落到这里。
 * 调用条件：device、cmdbuf 与 buffer 非空；offset 按 4 字节对齐（Vulkan 间接
 *       派发的前置条件）；参数缓冲的越界由调用方按 64 位核算。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_dispatch_indirect(struct panvk_device *device,
                                           void *cmdbuf, VkBuffer buffer,
                                           uint64_t offset);

/* 间接执行补丁表的结构与宏（PANVK_D3D12_ISTAT_*、struct panvk_d3d12_istat_op、
 * struct panvk_d3d12_istat_desc）在 panvk_d3d12_core.h。 */

/* 录一次改状态的命令签名里的间接派发。
 *
 * 用途：D3D12 的 ExecuteIndirect（计算命令签名，且签名改根参数）落到这里：驱动在
 *       CPU 上对 MaxCommandCount 条命令逐条录一次只含一条命令的间接派发，状态值
 *       由 PanVK 的打包处按 cmdbuf 的间接执行状态从本条命令的参数里补上。
 * 调用条件：device、cmdbuf、args_buffer、buffer 与 desc 非空；这张命令缓冲正在
 *       录制；四个偏移与两个步长按 4 字节对齐；desc 的补丁项不超过
 *       PANVK_D3D12_ISTAT_MAX_OPS 个，每项的 src_offset 对齐、加该项的字节数不超过
 *       stride；推常量与递增常量的 dst 小于 64，顶点槽小于 MAX_VBS，索引缓冲项不
 *       超过一个；本入口不接受顶点缓冲与索引缓冲项。max_count 为 0 时什么也不录。
 *       派发参数从 args_buffer 的 args_offset 加 i × args_stride 读（前端带计数
 *       缓冲时是改写过的临时缓冲），状态值从 buffer 的 offset 加 i × stride 读。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流。 */
VkResult
panvk_d3d12_internal_cmd_dispatch_indirect_state(
   struct panvk_device *device, void *cmdbuf, VkBuffer args_buffer,
   uint64_t args_offset, uint32_t args_stride, VkBuffer buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count,
   const struct panvk_d3d12_istat_desc *desc);

/* 设置或清除命令缓冲的谓词。
 *
 * 用途：D3D12 的 SetPredication 落到这里。谓词由 PanVK 的条件渲染状态表示：值非零
 *       时之后的绘制、派发与 meta 作业执行，为零时跳过。不调 Vulkan 的
 *       CmdBeginConditionalRenderingEXT 与 CmdEndConditionalRenderingEXT：D3D12 的
 *       谓词区间可以跨渲染通道的开与关，而 Vulkan 要求区间完整地在同一个子通道里
 *       或者完整地在通道外。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；buffer 非空时内部逻辑
 *       设备已启用 conditionalRendering，offset 按 4 字节对齐（GPU 读的是 32 位
 *       值）。buffer 为空表示清掉谓词，此时 offset 与 cover_meta 不参与判定。
 *       cover_meta 为真时 meta 的作业同样按谓词跳过，图形 meta 开通道时把
 *       DONT_CARE 提为 LOAD（整视图清除、拷贝与解析因此受谓词控制）。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；buffer 只在调用期间读取，GPU 执行到这里的命令时才读它的值。
 *       D3D12 要求的快照由调用方取得：先用一个计算着色器把 64 位谓词解析成这块
 *       缓冲里的 32 位值，再调本入口，此后本入口不再读源缓冲。 */
VkResult
panvk_d3d12_internal_cmd_set_predicate(struct panvk_device *device, void *cmdbuf,
                                       VkBuffer buffer, uint64_t offset,
                                       bool cover_meta);

/* 读回命令缓冲的谓词状态。
 *
 * 用途：单测核对上面入口设下的三项（是否开着、谓词缓冲的 GPU 地址、是否覆盖
 *       meta），不参与录制。
 * 调用条件：cmdbuf 非空且由内部逻辑设备取出；三个输出非空。
 * 返回：取到时返回真；参数为空、命令缓冲为空或运行中的架构不是 v10（本入口按
 *       v10 的命令缓冲布局读）时写一行原因并返回假，输出不改。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_predicate_for_test(VkCommandBuffer cmdbuf,
                                            bool *out_enabled,
                                            uint64_t *out_addr,
                                            bool *out_cover_meta);

/* 往命令缓冲里记强制采样数（D3D12 图形管线状态的 ForcedSampleCount）。
 *
 * 用途：D3D12 的图形管线状态建立之后、绘制之前把 ForcedSampleCount 记进命令
 *       缓冲。这一段的帧缓冲信息按它写 force_samples，帧缓冲描述符的
 *       sample_count 与 sample_pattern（pan_desc.c 的三档）、采样位置表、绘制
 *       描述符的 multisample_enable 与 sample_mask 都按它取。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。count 只收 0、1、4、
 *       8、16（功能规范 3.5.6.1 节的合法值），其余取值按 0 记并写一行原因。
 *       一个渲染通道只有一个强制采样数：通道开始之后收到与通道里已用的取值
 *       不同的值时写一行原因（对象、旧值、新值）并保留通道里的取值，改变取值
 *       要结束通道并以新的取值重开（由前端负责）。同一个值可以重复设。
 * 返回：成功时 VK_SUCCESS；device 或 cmdbuf 为空、或运行中的架构不是 v10（本
 *       入口按 v10 的命令缓冲布局写）时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_forced_sample_count(struct panvk_device *device,
                                                 void *cmdbuf, uint32_t count);

/* 强制采样数的纯函数（panvk_d3d12_forced_samples_*）在 panvk_d3d12_core.h。 */

/* 把命令缓冲切到三流模式（D3D12 Blt 呈现的次序）。
 *
 * 用途：pfnPresent 的 Blt 分支一进来就调。此后这张命令缓冲每次都出三条子队列流：
 *       屏障的源侧不收窄、对空的顶点与分块（VT）/片元子队列的等待不推迟也不丢、
 *       结尾三条流都发结束指令。关闭时的全屏障因此一定写进 VT 流，让 VT 等齐计算
 *       （中转拷贝）与片元（之前的渲染）两条子队列；内核把 Blt 挂在 VT 的环上，
 *       排在这条流之后（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/
 *       design.md 的"执行次序"）。置上的那一刻 VT、片元上已推迟的等待与缓存刷新
 *       当场写进各自的流，一条不丢。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制、是主命令缓冲。重复调
 *       只在第一次生效，之后什么也不写。
 * 返回：成功时 VK_SUCCESS；device 或 cmdbuf 为空、或运行中的架构不是 v10（本
 *       入口按 v10 的命令缓冲布局写）时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_present_order(struct panvk_device *device,
                                       void *cmdbuf);

#endif /* PANVK_D3D12_API_CMD_H */
