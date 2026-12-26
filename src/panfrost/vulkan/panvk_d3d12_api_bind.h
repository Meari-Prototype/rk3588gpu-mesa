/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"绑定"一节，原样搬出、次序不变，只经伞头包含：本头不含任何头，
 * 用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。这一节的调用规则、
 * 只读约定与所有权写在下面这一节的开头；全局规则与分节总表在 panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-BIND-HTAB
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_bind.h"
#endif

#ifndef PANVK_D3D12_API_BIND_H
#define PANVK_D3D12_API_BIND_H

/* ==========================================================================
 * 绑定（D12-BIND-HTAB，文档 rk3588gpu-win/docs/d3d12/binding/heap-tables/；
 *       D12-PVK-API，文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好。建、拆、绑定与推常量都在建设备之后、拆逻辑设备之前调用。
 * - 外部描述符集不从描述符池分配。pool 为空。layout 是同一逻辑设备上的一套
 *   内部绑定布局。descs.dev 是 GPU 地址，descs.host 是 CPU 映射，desc_count
 *   是描述符个数。dirty_min 为 SIZE_MAX、dirty_max 为 0：描述符内存在调用方
 *   手里，没有待刷回设备的范围。
 * - GPU 地址与 CPU 映射都非 0，并且按 32 字节对齐。个数从 1 到该布局的
 *   desc_count。布局的 dyn_buf_count 必须是 0：命令缓冲在着色器使用动态缓冲时
 *   读集合的 dyn_bufs，外部集合不填这个数组。
 * - 绑定经内部逻辑设备分发表的 CmdBindDescriptorSets2KHR。firstSet 为 0，一次
 *   交四套，layout 为 VK_NULL_HANDLE，不传动态偏移。阶段只收
 *   VK_SHADER_STAGE_COMPUTE_BIT，或图形各阶段与任务、网格三位（0xdf；顶点管线
 *   的调用方交 ALL_GRAPHICS，网格管线另含任务与网格两位）。四套里可以有
 *   VK_NULL_HANDLE，表示该套没有设置；第 3 套是根签名的静态采样器集合，接线
 *   之前调用方恒传 VK_NULL_HANDLE。
 * - 推常量经 CmdPushConstants2KHR，偏移 0。字节数不超过 256，并且是 4 的倍数。
 *   字节数为 0 时不调用分发表。计算与图形共用命令缓冲里的同一块推常量区，
 *   PanVK 按阶段位置脏标记。
 * - 只读：调用方不读集合的字段。单测经 panvk_d3d12_internal_heap_set_query 读取
 *   地址、个数、布局、pool 是否为空与脏范围。
 * - 所有权：建成的集合归调用方，用 panvk_d3d12_internal_heap_set_destroy 销毁。
 *   销毁不释放 GPU 地址与映射，这两块归调用方。拆集合要早于拆布局、早于解除
 *   映射、早于拆逻辑设备。
 * - 参数不合法时写原因并返回 VK_ERROR_INITIALIZATION_FAILED。同一原因只写第一次。
 * - 本节入口不加锁。同一个集合的建、用、拆由调用方串行化。
 * - 读回命令缓冲的入口只供单测。运行中的架构不是 v10 时返回假：本文件按 v10 的
 *   命令缓冲布局编译。
 * ========================================================================== */

/* 单测读回的集合字段。地址与个数用来和资源表纯计算对照。 */
struct panvk_d3d12_heap_set_info {
   uint64_t gpu_address;
   void *host_address;
   uint32_t desc_count;
   VkDescriptorSetLayout layout;
   bool pool_is_null;
   size_t dirty_min;
   size_t dirty_max;
};

/* 建一个不经描述符池的描述符集。
 *
 * 用途：让一块着色器可见堆的 GPU 内存成为命令缓冲资源表里的一套。
 * 调用条件：逻辑设备已建好；layout、out 非空；gpu_address 与 host_address 非 0
 *       且按 32 字节对齐；desc_count 从 1 到布局的 desc_count；布局的
 *       dyn_buf_count 为 0。
 * 返回：成功时 VK_SUCCESS，经 out 交出集合；参数不合法时
 *       VK_ERROR_INITIALIZATION_FAILED，不写 out；主机内存不足时
 *       VK_ERROR_OUT_OF_HOST_MEMORY，不写 out。
 * 所有权：成功之后集合归调用方。GPU 地址与映射仍归调用方。 */
VkResult
panvk_d3d12_internal_heap_set_create(struct panvk_device *device,
                                     VkDescriptorSetLayout layout,
                                     uint64_t gpu_address, void *host_address,
                                     uint32_t desc_count, VkDescriptorSet *out);

/* 拆掉建集合入口建出来的集合。
 *
 * 用途：释放集合对象，并放下它对布局的引用。
 * 调用条件：device 或 set 为空时什么也不做。set 必须是本入口建出来的，pool
 *       为空；pool 非空时写原因并且不释放。
 * 所有权：销毁之后集合不再可用。不释放 GPU 地址与映射。 */
void
panvk_d3d12_internal_heap_set_destroy(struct panvk_device *device,
                                      VkDescriptorSet set);

/* 读回集合的地址、个数、布局、pool 与脏范围。只供单测。
 *
 * 用途：单测核对外部集合的字段，不在前端读 PanVK 的内部结构。
 * 调用条件：set 与 out 非空。
 * 返回：读到时为真。set 或 out 为空时为假，并写一行原因。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_heap_set_query(VkDescriptorSet set,
                                    struct panvk_d3d12_heap_set_info *out);

/* 把四套外部集合绑进命令缓冲的计算阶段、全部图形阶段或光追阶段。
 *
 * 用途：一次绑定第 0、1、2、3 套。没有设置的那一套传 VK_NULL_HANDLE；第 3 套
 *       是根签名的静态采样器集合，接线之前调用方恒传 VK_NULL_HANDLE。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；sets
 *       非空；stages 为 VK_SHADER_STAGE_COMPUTE_BIT、图形各阶段与任务、网格
 *       三位（0xdf），或六个光追阶段之或（0x3f00，光追根签名用计算根参数，
 *       集合落在光追绑定点）。非空集合的布局 dyn_buf_count 为 0。
 * 返回：调用了分发表时 VK_SUCCESS。参数不合法、阶段不是这三者之一、集合带
 *       动态缓冲，或分发表里的 CmdBindDescriptorSets2KHR 为空时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。命令缓冲按阶段把集合指针存进计算、图形或光追描述符状态。 */
VkResult
panvk_d3d12_internal_cmd_bind_heap_sets(struct panvk_device *device,
                                        VkCommandBuffer cmdbuf,
                                        VkShaderStageFlags stages,
                                        const VkDescriptorSet sets[4]);

/* 把根参数写进命令缓冲的推常量区，从偏移 0 开始。
 *
 * 用途：计算、图形或光追根参数上传时写入推常量。推常量区三组共用一块，光追根参数
 *       写进去之后由光追派发读。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；stages
 *       为 VK_SHADER_STAGE_COMPUTE_BIT、图形各阶段与任务、网格三位（0xdf），或
 *       六个光追阶段之或（0x3f00）；size 不超过 256 且是 4 的倍数；size 非 0 时
 *       data 非空。
 * 返回：size 为 0 或已经调用分发表时 VK_SUCCESS。参数不合法、阶段不是这三者
 *       之一、size 不合规，或分发表里的 CmdPushConstants2KHR 为空时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。data 只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_push_root(struct panvk_device *device,
                                   VkCommandBuffer cmdbuf,
                                   VkShaderStageFlags stages, const void *data,
                                   uint32_t size);

/* 读回计算描述符状态里的四套集合与推常量区的前 push_bytes 字节。只供单测。
 *
 * 用途：核对绑定与推常量写进了命令缓冲，前端不读命令缓冲的字段。
 * 调用条件：逻辑设备已建好；cmdbuf 非空；out_sets 非空；push_bytes 不超过
 *       256，非 0 时 out_push 非空。
 * 返回：架构是 v10 并且参数齐全时为真，写出四套句柄（空槽是 VK_NULL_HANDLE）
 *       并复制推常量。架构不是 v10 或参数不合法时为假，并写一行原因。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_compute_bindings_for_test(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   VkDescriptorSet out_sets[4], void *out_push, uint32_t push_bytes);

/* 读回图形描述符状态里的四套集合与推常量区的前 push_bytes 字节。只供单测。
 *
 * 用途：核对按图形阶段的绑定与推常量写进了命令缓冲，前端不读命令缓冲的字段。
 *       推常量区与计算读回入口读到的是同一块。
 * 调用条件：与计算读回入口相同。
 * 返回：与计算读回入口相同。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_gfx_bindings_for_test(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   VkDescriptorSet out_sets[4], void *out_push, uint32_t push_bytes);

/* 读回光追描述符状态里的四套集合与推常量区的前 push_bytes 字节。只供单测。
 *
 * 用途：核对按六个光追阶段之或的绑定落到了光追一组，前端不读命令缓冲的字段。
 *       推常量区与计算、图形两个读回入口读到的是同一块。
 * 调用条件：与计算读回入口相同。
 * 返回：与计算读回入口相同。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_rt_bindings_for_test(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   VkDescriptorSet out_sets[4], void *out_push, uint32_t push_bytes);

#endif /* PANVK_D3D12_API_BIND_H */
