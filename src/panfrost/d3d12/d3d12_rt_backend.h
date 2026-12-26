/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备后端表的 rt 子表（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/ 的
 * "后端表的组织"）：
 * 加速结构的构建大小、构建、拷贝、构建后信息与驱动匹配标识，OMM 数组三项，
 * 光追管线的建、取组句柄、取组栈大小与销毁，光追命令（绑管线、设栈大小、
 * TraceRays、间接 TraceRays、改状态的间接 TraceRays）。共 17 项。
 *
 * 装在主表（d3d12_device_backend.h 的 struct d3d12_device_backend）的 rt 一项
 * 里，调用写法 dev->backend->rt->cmd_trace_rays(…)。rt 指针在每一份表里都非空，
 * 可以缺的是子表里的表项：调用方照旧只对表项判空，不判子表指针。PanVK 的实例
 * 是 d3d12_device_panvk.c 的 d3d12_panvk_rt_backend（经主表的
 * d3d12_device_backend_panvk.rt 取，不另给 extern），单测的假子表是
 * tests/d3d12_fake_backend.c 的 fake_rt_backend。
 *
 * 表项的名字、签名与注释按在原表里的先后原样搬来；参数结构与 struct d3d12_device
 * 仍在 d3d12_device.h。表项只在结构末尾追加。
 *
 * 文档：D12-ADV-RT
 */

#ifndef D3D12_RT_BACKEND_H
#define D3D12_RT_BACKEND_H

#include "d3d12_device.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* rt 子表。装在 struct d3d12_device_backend 的 rt 一项里。 */
struct d3d12_rt_backend {
   /* 间接执行改状态的光线追踪派发一项（模块文档
    * rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/ 与 rk3588gpu-win/docs/d3d12/advanced/raytracing/）：把一次
    * 改根参数或递增常量的光线追踪派发命令签名交给 PanVK 一侧的
    * panvk_d3d12_internal_cmd_trace_rays_indirect_state，由它在 CPU 上逐条录一次只含
    * 一条命令的间接光追派发（先按补丁表把本条命令的状态值补进刚打包的推常量块，再调
    * vkCmdTraceRaysIndirect2KHR）。参数的形状与 cmd_dispatch_indirect_state 相同：
    * args_buffer 与 args_offset、args_stride 是每条命令的动作参数（一份
    * D3D12_DISPATCH_RAYS_DESC，104 字节）的来源与步长，有计数缓冲时是命令池里改写过的
    * 临时缓冲；buffer 与 offset、stride 是带状态值的那一条命令参数（总是参数缓冲、
    * 命令起点、签名步长）；max_count 是条数上限。补丁表按列表当前的计算根签名换算
    * （D3D12 的光追用计算根签名），落到光追绑定点在用的同一份推常量块上。desc 与它
    * 指向的补丁表只在本次调用期间读取。对齐、步长与补丁项的取值由 PanVK 一侧核对并写
    * 原因，两个缓冲的区间由前端核对。返回码按本节的规则折算。 */
   HRESULT (*cmd_trace_rays_indirect_state)(
      struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
      uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
      uint32_t stride, uint32_t max_count,
      const struct d3d12_istat_desc *desc);
   /* 光线追踪一节（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）：取构建大小、录
    * 构建（含内联构建后信息）、录拷贝、录构建后信息、取驱动匹配标识。实现是
    * d3d12_device_panvk.c 里的对应函数：它们把 T14 的中立结构
    * （d3d12_rt_rules.h）换成 PanVK 一侧的同形结构（panvk_d3d12.h"光线追踪"
    * 一节）再转交，PanVK 一侧的实现在 src/panfrost/vulkan/panvk_d3d12_rt.c，
    * 单测的假后端在 tests/d3d12_fake_backend.c。
    *
    * 中立编号与 Vulkan 枚举的取值相同（结构与几何类型、构建与几何标志、顶点
    * 格式与索引类型、拷贝模式），转接两侧各有编译期断言核对；本头的各项不引
    * Vulkan 头，加速结构的位置（VkBuffer）按不透明指针传 void *，与内存一节
    * 同一约定。
    *
    * 调用条件：内部逻辑设备启用了 VK_KHR_acceleration_structure 与
    * VK_KHR_ray_query（物理设备没有报告四个光线追踪扩展时建设备的入口不启用
    * 它们，各项写原因返回 E_FAIL）。各项在建设备之后、拆逻辑设备之前调用；命令
    * 缓冲来自命令一节且正在录制。
    *
    * 加速结构的目标、源、草稿与构建后信息的源由前端经地址查找表
    * （d3d12_va_map.h）换出"堆的缓冲 + 偏移"传（loc 的 buffer 是那个堆的后端
    * 缓冲句柄，offset 是堆内的偏移，size 是堆的大小）；顶点、索引、AABB、实例
    * 与变换数组的地址仍是 GPU 地址原值。序列化与反序列化的内存一侧交 GPU 地址
    * 原值（loc 不用）；工具可视化的目的地既交 GPU 地址原值，又把它的一侧位置
    * 换成"缓冲 + 偏移 + 余下字节数"（那一侧的 size 是余下字节数，不是缓冲的
    * 总大小）。
    *
    * 返回码按本表的规则折算：成功 S_OK；参数不合法或内部逻辑设备没有启用
    * VK_KHR_acceleration_structure 返回 E_FAIL（原因由 PanVK 一侧写出，本表只回
    * 答返回码）。录制失败时命令缓冲带错误码，提交时应用取得。
    * rt_driver_identifier 返回真假（真表示 32 字节已写出）。 */
   HRESULT (*rt_build_sizes)(struct d3d12_device *dev,
                             const struct d3d12_rt_build_desc *desc,
                             struct d3d12_rt_build_sizes *out_sizes);
   HRESULT (*cmd_rt_build)(struct d3d12_device *dev, void *cmdbuf,
                           uint32_t info_count,
                           const struct d3d12_rt_build_args *infos);
   HRESULT (*cmd_rt_copy)(struct d3d12_device *dev, void *cmdbuf,
                          const struct d3d12_rt_copy_args *info);
   HRESULT (*cmd_rt_postbuild_info)(struct d3d12_device *dev, void *cmdbuf,
                                    const struct d3d12_rt_postbuild_args *info);
   bool (*rt_driver_identifier)(struct d3d12_device *dev,
                                unsigned char out[D3D12_RT_IDENTIFIER_BYTES]);
   /* OMM 数组的三项（D12-ADV-RT 的 T88）：取预建大小（按直方图，PanVK 一侧用
    * bvh/pan_omm.h 的纯函数）、录构建（按地址，PanVK 一侧调 panvk_omm_record_build）
    * 与取 OMM 格式的驱动匹配标识（driverUUID 加 OMM 格式的兼容 UUID，与加速结构
    * 的兼容 UUID 不同）。拷贝、构建后信息与工具可视化复用上面四项：入口只给地址，
    * 源是加速结构还是 OMM 数组由 GPU 上的头部魔数区分（bvh/copy.comp 与
    * bvh/decode.comp），前端不判类型。 */
   HRESULT (*rt_omm_build_sizes)(struct d3d12_device *dev,
                                 const struct d3d12_rt_omm_build_desc *desc,
                                 struct d3d12_rt_build_sizes *out_sizes);
   HRESULT (*cmd_rt_omm_build)(struct d3d12_device *dev, void *cmdbuf,
                               const struct d3d12_rt_omm_build_args *info);
   bool (*rt_omm_driver_identifier)(
      struct d3d12_device *dev, unsigned char out[D3D12_RT_IDENTIFIER_BYTES]);
   /* 光追管线一节（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/ 的"D3D12 一侧与 PanVK
    * 一侧的分工"）：建管线或管线库、取组句柄、取组栈大小、销毁。实现是
    * d3d12_device_panvk.c 里的对应函数：它们把前端的中立结构（本头的
    * struct d3d12_rt_pipeline_desc）换成 PanVK 一侧的同形结构（panvk_d3d12.h"光追
    * 管线"一节）再转交，PanVK 一侧的实现在 src/panfrost/vulkan/panvk_d3d12_rt_pipeline.c，
    * 单测的假后端在 tests/d3d12_fake_backend.c。
    *
    * 阶段与组由前端按状态对象的子对象求出（关联只读运行时的函数摘要），每个导出由
    * 前端经翻译库单独译成一段 SPIR-V；一条状态对象建成一条管线，集合建成管线库并
    * 由引用它的光追管线经 libraries 链接。标识就是组句柄：它的字节数等于 D3D12 的
    * 着色器标识（D3D12_RT_IDENTIFIER_BYTES）。
    *
    * 调用条件：内部逻辑设备启用了 VK_KHR_ray_tracing_pipeline 与
    * VK_KHR_pipeline_library（物理设备没有报告两个扩展时建设备的入口不启用它们，
    * 各项写原因返回 E_FAIL）。建、取两项在建设备之后、拆逻辑设备之前调用；销毁一项
    * 在引用这条管线的最终管线之后。取组句柄一项的 data 是调用方的内存，data_size
    * 不小于 group_count × 32。
    *
    * 返回码按本表的规则折算：成功 S_OK；参数不合法、扩展没有启用或取值不合时 E_FAIL
    * （原因由 PanVK 一侧写出，本表只回答返回码）；建与取两项的分配失败回
    * E_OUTOFMEMORY。取组栈大小一项没有返回码，回答字节数（取不到时为 0）；销毁一项
    * 没有返回值。 */
   HRESULT (*rt_pipeline_create)(struct d3d12_device *dev,
                                 const struct d3d12_rt_pipeline_desc *desc,
                                 void **out_pipeline);
   HRESULT (*rt_pipeline_group_handles)(struct d3d12_device *dev,
                                        void *pipeline, uint32_t first_group,
                                        uint32_t group_count, void *data,
                                        uint32_t data_size);
   uint64_t (*rt_pipeline_group_stack_size)(struct d3d12_device *dev,
                                            void *pipeline, uint32_t group,
                                            unsigned group_shader);
   void (*rt_pipeline_destroy)(struct d3d12_device *dev, void *pipeline);
   /* 光追命令三项（同一节）：绑光追管线、设栈大小、录一次 TraceRays。它们只记录进
    * 命令缓冲，绑定点是 PanVK 的光追绑定点（四套集合与推常量经 cmd_bind_heap_sets
    * 与 cmd_push_root 交下去，阶段位是六个光追阶段之或）。实现是
    * d3d12_device_panvk.c 里的三个函数，PanVK 一侧在 panvk_d3d12_rt_pipeline.c 的
    * 光追管线一节，单测的假后端在 tests/d3d12_fake_backend.c。
    *
    * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；绑管线一项
    * 的 pipeline 是 rt_pipeline_create 建出的最终管线，设栈大小一项的 stack_size 是
    * 状态对象里的当前值（不小于 1），TraceRays 一项的 desc 非空。三项都在设了管线与
    * 栈大小之后、结束命令缓冲之前调用。
    *
    * 返回码按本表的规则折算：成功 S_OK；参数不合法、扩展没有启用或取值不合时 E_FAIL
    * （原因由 PanVK 一侧写出，本表只回答返回码）。三项都不做 D3D12 的规范核对：光线
    * 生成表的 64 字节对齐、步长是 32 的倍数且不超过 4096、三维之积的上限、以及没有设
    * 光追管线时不录，这四项由前端在调本表之前判。 */
   HRESULT (*cmd_bind_rt_pipeline)(struct d3d12_device *dev, void *cmdbuf,
                                   void *pipeline);
   HRESULT (*cmd_set_rt_stack_size)(struct d3d12_device *dev, void *cmdbuf,
                                    uint32_t stack_size);
   HRESULT (*cmd_trace_rays)(struct d3d12_device *dev, void *cmdbuf,
                             const struct d3d12_rt_trace_rays *desc);
   /* 间接光追派发一项（同一节）：在 buffer 里 offset 处放着一份
    * VkTraceRaysIndirectCommand2KHR（四块着色器表的地址、大小、步长与三个维度，
    * 与 D3D12 的 D3D12_DISPATCH_RAYS_DESC 逐字段同位，104 字节），由 PanVK 一侧按
    * 缓冲的设备地址加偏移调 vkCmdTraceRaysIndirect2KHR。实现是 d3d12_device_panvk.c
    * 的 d3d12_panvk_cmd_trace_rays_indirect2，PanVK 一侧是
    * panvk_d3d12_rt_pipeline.c 的 panvk_d3d12_internal_cmd_trace_rays_indirect2，
    * 单测的假后端在 tests/d3d12_fake_backend.c。
    *
    * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；已经绑过
    * 一条最终管线并设过栈大小；buffer 是这块设备上的缓冲，offset 是缓冲内的字节偏移
    * （Vulkan 要求按 4 字节对齐，前端已核过）；buffer 与 offset 之后至少还有 104
    * 字节。返回码按本表的规则折算：成功 S_OK；参数为空、扩展或特性没有启用时
    * E_FAIL（原因由 PanVK 一侧写出）。本表不做 D3D12 的规范核对：三个维度为 0 时
    * 不派发由 PanVK 一侧的换算着色器按"组数为 0"处理，没有绑光追管线由前端判。 */
   HRESULT (*cmd_trace_rays_indirect2)(struct d3d12_device *dev, void *cmdbuf,
                                       void *buffer, uint64_t offset);
};

#ifdef __cplusplus
}
#endif

#endif /* D3D12_RT_BACKEND_H */
