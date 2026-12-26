/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"着色器缓存"一节，原样搬出、次序不变，只经伞头包含：
 * 本头不含任何头，用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。
 * 这一节的调用规则、只读约定与所有权写在下面这一节的开头；全局规则与分节总表在
 * panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-CACH
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_cache.h"
#endif

#ifndef PANVK_D3D12_API_CACHE_H
#define PANVK_D3D12_API_CACHE_H

/* ==========================================================================
 * 着色器缓存（D12-CACH，文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 与
 * rk3588gpu-win/docs/d3d12/cache/README.md）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；着色器来自着色器一节的两条编译入口（本驱动刚编出的对象），
 *   或本节的读回入口（从缓存值或管线库条目读出的对象）。两个入口在建设备之后、
 *   拆逻辑设备之前调用。
 * - 字节格式由 Vulkan 运行时的着色器序列化定义（vk_shader.c 的
 *   vk_shader_serialize 与 vk_shader_deserialize）：运行时的头（魔数
 *   MesaVkShaderBin、driverID、shaderBinaryUUID、版本、长度、SHA1）在前，PanVK
 *   的阶段号、编译环境与各变体在后。本侧不另立格式，也不改这些字节：同一份字节
 *   既是运行时着色器缓存的值，也是管线库的条目，外面再包一层 D12-CACH 的键与头
 *   （d3d12_cache_rules.h）。
 * - 读回时由运行时逐项核对头与 SHA1：魔数、driverID、UUID、版本、长度或 SHA1
 *   不符，以及码流里的编译环境与这台设备不同，都返回失败
 *   （VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT）。调用方一律按未命中处理，不把
 *   失败报给应用。
 * - 失败不打印：原因由调用方按自己的对象与字段写（缓存查一次、库载入一次）。
 * - 所有权：写出不改着色器；读回建出一个新的着色器对象，交出去之后由接收方用
 *   着色器一节的 panvk_d3d12_internal_shader_destroy 拆。
 * - 线程：两个入口按调用方的线程调用，不加锁；同一设备上的着色器对象由调用方
 *   串行化（D3D12 建着色器、建管线与查缓存都在设备的调用线程上）。
 * ========================================================================== */

/* 把一个已编好的着色器序列化成字节，追加到调用方 blob 的末尾。
 *
 * 用途：着色器缓存的值与管线库的条目都取这一份字节（D12-CACH）。走运行时的
 *       vk_shader_serialize（与应用的 vkGetShaderBinaryDataEXT 同一条路径），
 *       运行时的头与 SHA1 一并写出。
 * 调用条件：device 已建好；shader 是本驱动编出或本节读回入口交出的对象；out 是
 *       已初始化的 blob（blob_init 或 blob_init_fixed），入口把字节追加到它当前
 *       的末尾，进去时已有的内容不动。
 * 返回：成功时 VK_SUCCESS，out 的长度增加序列化字节数；参数为空或运行时的序列化
 *       结果为 0 字节时 VK_ERROR_INITIALIZATION_FAILED；blob 放不下（定长且剩余
 *       空间不足，或数据指针为空只量长度）时 VK_ERROR_OUT_OF_HOST_MEMORY；运行时
 *       的序列化失败时把它的失败码原样返回。失败时 out 的长度与进来时相同。
 * 所有权：不改所有权；out 的缓冲归调用方，由调用方 blob_finish。 */
VkResult
panvk_d3d12_shader_serialize(struct panvk_device *device,
                             struct panvk_shader *shader, struct blob *out);

/* 从一份序列化的字节建出一个着色器对象。
 *
 * 用途：缓存命中与库条目命中时把读回的字节变回 PanVK 的着色器对象。走运行时的
 *       vk_shader_deserialize（与应用的 vkCreateShadersEXT 二进制码流同一条路径），
 *       阶段号、编译环境与各变体从码流里读回，二进制重新上传到 GPU 内存。
 * 调用条件：device 已建好；data 非空、size 非 0，且是同一运行时（同一驱动、同一
 *       shaderBinaryUUID、版本不高于本设备）序列化出的字节。长度与 SHA1 由运行时
 *       核对，截断的或改过的字节在往下读之前就失败。
 * 返回：成功时 VK_SUCCESS 并经 out_shader 交出新的着色器对象；参数为空、size 为
 *       0、运行时的头或 SHA1 不符、编译环境与这台设备不同或上传失败时返回失败码，
 *       不交出对象（out_shader 写空）。
 * 所有权：成功之后对象归调用方，用着色器一节的
 *       panvk_d3d12_internal_shader_destroy 拆。 */
VkResult
panvk_d3d12_shader_deserialize(struct panvk_device *device, const void *data,
                               size_t size, struct panvk_shader **out_shader);

#endif /* PANVK_D3D12_API_CACHE_H */
