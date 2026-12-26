/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备后端表的 cmd 子表（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/ 的
 * "后端表的组织"）：
 * 命令池与命令缓冲的建、复位、拆、取用与结束，全局屏障，缓冲的拷贝、更新与填充，
 * 时间戳与查询的录制、查询结果复制，计算着色器的绑定与直接、间接、改状态的间接
 * 派发，谓词，强制采样数，变换反馈三项，绑定一节的两项录制（cmd_bind_heap_sets、
 * cmd_push_root），以及"绘制"一节的全部录制（渲染通道、清除、图像与缓冲之间的
 * 拷贝、顶点与索引缓冲、各项动态状态、各种绘制、图形各段与图形状态、解析、顶点
 * 属性的格式）。共 54 项。
 *
 * 装在主表（d3d12_device_backend.h 的 struct d3d12_device_backend）的 cmd 一项
 * 里，调用写法 dev->backend->cmd->cmd_draw(…)。cmd 指针在每一份表里都非空，
 * 可以缺的是子表里的表项：调用方照旧只对表项判空，不判子表指针。PanVK 的实例
 * 是 d3d12_device_panvk.c 的 d3d12_panvk_cmd_backend（经主表的
 * d3d12_device_backend_panvk.cmd 取，不另给 extern），单测的假子表是
 * tests/d3d12_fake_backend.c 的 fake_cmd_backend。
 *
 * 表项的名字、签名与注释按在原表里的先后原样搬来；参数结构与 struct d3d12_device
 * 仍在 d3d12_device.h。表项只在结构末尾追加。
 *
 * 文档：D12-CMD-HOOK
 */

#ifndef D3D12_CMD_BACKEND_H
#define D3D12_CMD_BACKEND_H

#include "d3d12_device.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* cmd 子表。装在 struct d3d12_device_backend 的 cmd 一项里。 */
struct d3d12_cmd_backend {
   /* cmd_bind_heap_sets 与 cmd_push_root 的说明（集合下标、阶段位与返回码）在主表
    * "绑定一节"那段（d3d12_device_backend.h 的 heap_set_create 之前）。 */
   HRESULT (*cmd_bind_heap_sets)(struct d3d12_device *dev, void *cmdbuf,
                                 uint32_t stages, void *const sets[4]);
   HRESULT (*cmd_push_root)(struct d3d12_device *dev, void *cmdbuf,
                            uint32_t stages, const uint32_t *push,
                            uint32_t dwords);
   /* "命令一节"的总说明（各项的调用条件、句柄约定与返回码折算，与查询池三项同一
    * 段）在主表（d3d12_device_backend.h 的 query_pool_create 之前）。下文"本节"
    * 指那一节。 */
   HRESULT (*cmd_pool_create)(struct d3d12_device *dev, void **out_pool);
   HRESULT (*cmd_pool_reset)(struct d3d12_device *dev, void *pool);
   void (*cmd_pool_destroy)(struct d3d12_device *dev, void *pool);
   HRESULT (*cmdbuf_acquire)(struct d3d12_device *dev, void *pool, void *reuse,
                             void **out_cmdbuf);
   HRESULT (*cmdbuf_end)(struct d3d12_device *dev, void *cmdbuf);
   HRESULT (*cmd_barrier)(struct d3d12_device *dev, void *cmdbuf,
                          uint64_t src_stages, uint64_t src_access,
                          uint64_t dst_stages, uint64_t dst_access);
   HRESULT (*cmd_copy_buffer)(struct d3d12_device *dev, void *cmdbuf,
                              void *dst_buffer, uint64_t dst_offset,
                              void *src_buffer, uint64_t src_offset,
                              uint64_t size);
   HRESULT (*cmd_update_buffer)(struct d3d12_device *dev, void *cmdbuf,
                                void *buffer, uint64_t offset, uint64_t size,
                                const void *data);
   HRESULT (*cmd_fill_buffer)(struct d3d12_device *dev, void *cmdbuf,
                              void *buffer, uint64_t offset, uint64_t size,
                              uint32_t value);
   HRESULT (*cmd_write_timestamp)(struct d3d12_device *dev, void *cmdbuf,
                                  void *pool, uint32_t index);
   HRESULT (*cmd_begin_query)(struct d3d12_device *dev, void *cmdbuf,
                             void *pool, uint32_t index, bool precise,
                             bool reset, uint32_t stream);
   HRESULT (*cmd_end_query)(struct d3d12_device *dev, void *cmdbuf, void *pool,
                            uint32_t index, uint32_t stream);
   HRESULT (*cmd_copy_query_results)(struct d3d12_device *dev, void *cmdbuf,
                                     void *pool, uint32_t first,
                                     uint32_t count, void *buffer,
                                     uint64_t offset, uint64_t stride);
   HRESULT (*cmd_bind_compute_shader)(struct d3d12_device *dev, void *cmdbuf,
                                      void *shader);
   HRESULT (*cmd_dispatch)(struct d3d12_device *dev, void *cmdbuf, uint32_t x,
                           uint32_t y, uint32_t z);
   HRESULT (*cmd_dispatch_indirect)(struct d3d12_device *dev, void *cmdbuf,
                                    void *buffer, uint64_t offset);
   /* 间接执行改状态的派发一项（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）：把
    * 一次改根参数或递增常量的计算命令签名交给 PanVK 一侧"命令"一节的
    * panvk_d3d12_internal_cmd_dispatch_indirect_state，由它在 CPU 上逐条录一次只含
    * 一条命令的间接派发。args_buffer 与 args_offset、args_stride 是派发参数（三个
    * 32 位组数）的来源与步长，buffer 与 offset、stride 是带状态值的那一条命令参数，
    * 补丁表按它取状态值。desc 与它指向的补丁表只在本次调用期间读取。对齐、步长与
    * 补丁项的取值由 PanVK 一侧核对并写原因，两个缓冲的区间由前端核对。返回码按本
    * 节的规则折算。 */
   HRESULT (*cmd_dispatch_indirect_state)(
      struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
      uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
      uint32_t stride, uint32_t max_count,
      const struct d3d12_istat_desc *desc);
   HRESULT (*cmd_set_predicate)(struct d3d12_device *dev, void *cmdbuf,
                                void *buffer, uint64_t offset,
                                bool cover_meta);
   /* 图形管线状态的强制采样数（d3d12_fsc_rules.h 的计划）：绘制之前把这一次绘制
    * 用的取值记进命令缓冲，PanVK 按它写帧缓冲描述符的 force_samples、采样位置表、
    * 绘制描述符的 multisample_enable 与 sample_mask。count 只收 0、1、4、8、16；
    * 一个渲染通道只有一个取值，取值变化要结束通道并重开（由前端负责，见
    * d3d12_cmd_pass.c）。实现在 d3d12_device_panvk.c 里直接调 PanVK 一侧的
    * panvk_d3d12_internal_cmd_set_forced_sample_count；单测的假后端记下最后一次
    * 的取值。 */
   HRESULT (*cmd_set_forced_sample_count)(struct d3d12_device *dev, void *cmdbuf,
                                          uint32_t count);
   /* 变换反馈三项（d3d12_cmd_panvk.c；入口名与参数见主表 d3d12_device_backend.h 的
    * "命令"一节）：
    * 四个槽一次绑、带四个计数缓冲开始与结束。句柄为空的槽由后端换成内部设备的
    * 16 字节空缓冲、大小 0（PanVK 按"不捕获"处理）。四项偏移是缓冲内的字节偏移。 */
   HRESULT (*cmd_bind_xfb_buffers)(struct d3d12_device *dev, void *cmdbuf,
                                   void *const buffers[4],
                                   const uint64_t offsets[4],
                                   const uint64_t sizes[4]);
   HRESULT (*cmd_begin_xfb)(struct d3d12_device *dev, void *cmdbuf,
                            void *const counters[4],
                            const uint64_t counter_offsets[4]);
   HRESULT (*cmd_end_xfb)(struct d3d12_device *dev, void *cmdbuf,
                          void *const counters[4],
                          const uint64_t counter_offsets[4]);
   /* 绘制一节与解析一项（模块文档 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/、
    * rk3588gpu-win/docs/d3d12/draw/draws/、rk3588gpu-win/docs/d3d12/draw/texture-copy/ 与
    * rk3588gpu-win/docs/d3d12/draw/texture-uav-clear/）：开与结束一次渲染通道、通道内按矩形
    * 清附件、整张清颜色图像、图像与缓冲之间两个方向的拷贝、图像之间的拷贝、绑
    * 顶点与索引缓冲、设拓扑与图元重启、设补丁控制点数、设视口与裁剪框、设混合
    * 系数、设深度范围、设模板参考值（正反两面）、设深度偏移、设只读 DSV 下的
    * 深度模板写入、
    * 非索引与带索引绘制、间接绘制、间接执行改状态的绘制、绑图形各段与设图形
    * 状态、改写顶点属性的格式。实现是 d3d12_draw_panvk.c
    * 里的对应函数，它们把上面的前端结构换成 PanVK 收的 Vulkan 结构（渲染参
    * 数换 VkRenderingInfo、清除的附件与矩形换 VkClearAttachment 与 VkClearRect、
    * 整张清除的取值与范围换
    * VkClearColorValue 与 VkImageSubresourceRange、视口与裁剪框换 VkViewport 与
    * VkRect2D、拷贝区域换 VkBufferImageCopy2 与 VkImageCopy2，图形管线状态摘要换
    * VkGraphicsPipelineCreateInfo），随后调 panvk_d3d12.h"绘制"一节的对应入口。
    *
    * 图像、视图与缓冲句柄按不透明指针传递（视图是 VkImageView，顶点与索引
    * 缓冲是 VkBuffer），与内存一节同一约定：前端只存与传，不解引用；空视图
    * 与空缓冲是合法的无附件与解除（D3D12 的空槽与解除索引缓冲传空）。
    * topology 是 Vulkan 拓扑枚举的原值（D3D12 拓扑的换算、表外取值的拒绝与
    * 条带切断的判定都在前端）；index_type 取上面的
    * D3D12_DRAW_INDEX_TYPE_*；restart_enable、depth_write_enable 非 0 为开。
    *
    * cmd_draw_indirect 把一次间接绘制交给 PanVK 的四个间接绘制入口之一：indexed
    * 为真用带索引的两个，count_buffer 非空用带计数的两个。buffer 是参数缓冲，
    * offset 是参数缓冲里的偏移，count_buffer 与 count_offset 是计数缓冲与偏移，
    * max_count 是条数上限（没有计数缓冲时就是条数），stride 是相邻两条参数之间的
    * 字节数。两个偏移与步长的对齐、步长不小于一条命令、条数大于 1 要启用
    * multiDrawIndirect、带计数要启用 drawIndirectCount 由 PanVK 一侧按 Vulkan 的
    * 合法使用核对并写原因；参数缓冲与计数缓冲的区间由前端核对。
    *
    * 返回码按本表的规则折算：内存不足（VK_ERROR_OUT_OF_HOST_MEMORY、
    * VK_ERROR_OUT_OF_DEVICE_MEMORY）折算成 E_OUTOFMEMORY，其余失败折算成
    * E_FAIL。失败原因由 PanVK 一侧与换算写出（对象、字段与取值；槽位与个数
    * 的上限、拓扑与索引大小的取值核对都在各自一侧），本表只回答返回码。
    *
    * 拷贝三项的区域按前端换算好的取值原样交：行距与图像高度按纹素与行计，
    * 图像布局在换算处统一写 VK_IMAGE_LAYOUT_GENERAL，区域不合并、不拆分（把
    * 一行拆成多段是前端的事），因此一次调用交下来的区域个数就是 PanVK 一侧
    * 收到的个数。
    *
    * 本节各项在建设备之后、拆逻辑设备之前调用；命令缓冲来自命令一节的取用。
    * 本节入口不加锁，同一命令缓冲的调用由调用方串行化（D3D12 录制中的列表
    * 由应用外部同步）。 */
   HRESULT (*cmd_begin_rendering)(struct d3d12_device *dev, void *cmdbuf,
                                  const struct d3d12_draw_render_params *params);
   HRESULT (*cmd_end_rendering)(struct d3d12_device *dev, void *cmdbuf);
   HRESULT (*cmd_clear_attachments)(
      struct d3d12_device *dev, void *cmdbuf, uint32_t count,
      const struct d3d12_draw_clear_attachment *attachments,
      uint32_t rect_count, const struct d3d12_draw_clear_rect *rects);
   HRESULT (*cmd_copy_image_to_buffer)(
      struct d3d12_device *dev, void *cmdbuf, void *image, void *buffer,
      uint32_t region_count,
      const struct d3d12_draw_image_copy_region *regions);
   HRESULT (*cmd_copy_buffer_to_image)(
      struct d3d12_device *dev, void *cmdbuf, void *buffer, void *image,
      uint32_t region_count,
      const struct d3d12_draw_image_copy_region *regions);
   HRESULT (*cmd_copy_image)(struct d3d12_device *dev, void *cmdbuf,
                             void *src_image, void *dst_image,
                             uint32_t region_count,
                             const struct d3d12_draw_image_copy *regions);
   HRESULT (*cmd_bind_vertex_buffers)(struct d3d12_device *dev, void *cmdbuf,
                                      uint32_t first, uint32_t count,
                                      void *const *buffers,
                                      const uint64_t *offsets,
                                      const uint64_t *sizes,
                                      const uint64_t *strides);
   HRESULT (*cmd_bind_index_buffer)(struct d3d12_device *dev, void *cmdbuf,
                                    void *buffer, uint64_t offset,
                                    uint64_t size, uint32_t index_type);
   HRESULT (*cmd_set_topology)(struct d3d12_device *dev, void *cmdbuf,
                               uint32_t topology, bool restart_enable);
   /* 设补丁控制点数（细分管线的绘制每次绘制前另设，panvk_d3d12.h 的第十项动态
    * 状态）：count 是每补丁的控制点个数，1 到物理设备报告的
    * maxTessellationPatchSize（PanVK 报 32）之外由 PanVK 一侧写原因拒绝。拓扑
    * 换算出补丁拓扑与否在前端，细分管线在绘制路径调本项。 */
   HRESULT (*cmd_set_patch_control_points)(struct d3d12_device *dev,
                                           void *cmdbuf, uint32_t count);
   HRESULT (*cmd_set_viewports)(struct d3d12_device *dev, void *cmdbuf,
                                uint32_t count,
                                const struct d3d12_draw_viewport *viewports);
   HRESULT (*cmd_set_scissors)(struct d3d12_device *dev, void *cmdbuf,
                               uint32_t count,
                               const struct d3d12_draw_scissor *scissors);
   HRESULT (*cmd_set_blend_constants)(struct d3d12_device *dev, void *cmdbuf,
                                      const float blend_constants[4]);
   /* 设模板参考值：D3D12 的 OMSetStencilRef 交同样的两个值（正反两面同值），
    * OMSetFrontAndBackStencilRef 交两面的值。两面相等时后端录一条
    * FRONT_AND_BACK，不等时各录一条。 */
   HRESULT (*cmd_set_stencil_reference)(struct d3d12_device *dev, void *cmdbuf,
                                        uint32_t front, uint32_t back);
   /* 设深度偏移的开关与三个值（D3D12 的 RSSetDepthBias 与绘制路径在换管线状态后
    * 按管线状态补设一次）。depth_bias_enable 非 0 为开；三个浮点原值交，不钳位。
    * 钳位非 0 而内部设备没有启用 depthBiasClamp 时后端写一次原因、钳位按 0 设，
    * 其余两项照设。 */
   HRESULT (*cmd_set_depth_bias)(struct d3d12_device *dev, void *cmdbuf,
                                 bool depth_bias_enable,
                                 float depth_bias_constant,
                                 float depth_bias_clamp,
                                 float depth_bias_slope);
   HRESULT (*cmd_set_depth_stencil_write)(struct d3d12_device *dev,
                                          void *cmdbuf, bool depth_write_enable,
                                          uint32_t stencil_write_mask);
   HRESULT (*cmd_draw)(struct d3d12_device *dev, void *cmdbuf,
                       uint32_t vertex_count, uint32_t instance_count,
                       uint32_t first_vertex, uint32_t first_instance);
   HRESULT (*cmd_draw_indexed)(struct d3d12_device *dev, void *cmdbuf,
                               uint32_t index_count, uint32_t instance_count,
                               uint32_t first_index, int32_t vertex_offset,
                               uint32_t first_instance);
   /* 录一次网格绘制（pfnDispatchMesh，命令列表表下标 67）。三个参数是三个方向
    * 的组数；组数的核对（任一维为 0 不发、超过 65535 或之积超过 2^22 拒绝）、
    * 谓词与视图实例化都在前端（d3d12_cmd_draw.c 的
    * d3d12_cmd_list_dispatch_mesh），本项原样交给内部设备的
    * vkCmdDrawMeshTasksEXT。网格管线没有顶点与索引缓冲，不经过输入装配。 */
   HRESULT (*cmd_draw_mesh)(struct d3d12_device *dev, void *cmdbuf,
                            uint32_t group_count_x, uint32_t group_count_y,
                            uint32_t group_count_z);
   /* 间接网格绘制与带计数的间接网格绘制（ExecuteIndirect 的 DISPATCH_MESH 用，
    * 前者没有计数缓冲）。参数与 cmd_draw_indirect 同一套：参数缓冲与偏移、计数
    * 缓冲与偏移、条数上限、步长；一条命令是
    * VkDrawMeshTasksIndirectCommandEXT 的三个组数（12 字节）。偏移与步长的对齐、
    * 条数与特性的条件由 PanVK 一侧按 Vulkan 的合法使用核对并写原因，参数缓冲与
    * 计数缓冲的区间由前端核对。 */
   HRESULT (*cmd_draw_mesh_indirect)(struct d3d12_device *dev, void *cmdbuf,
                                     void *buffer, uint64_t offset,
                                     uint32_t max_count, uint32_t stride);
   HRESULT (*cmd_draw_mesh_indirect_count)(
      struct d3d12_device *dev, void *cmdbuf, void *buffer, uint64_t offset,
      void *count_buffer, uint64_t count_offset, uint32_t max_count,
      uint32_t stride);
   /* 绑图形各段：各段着色器是图形着色器一节（后端表 gfx_shader_compile）编出
    * 的对象，按不透明指针传递（与内存一节同一约定：前端只存与传，不解引用）。
    * 顶点管线的顶点段非空，放大、网格两段为空，外壳、域、几何与片元段可为空
    * （没有细分、几何或像素着色器的图形管线状态，外壳与域成对）；网格管线的
    * 网格段非空，顶点、外壳、域与几何段为空，放大段与片元段可为空（没有放大段
    * 或没有像素着色器）。顶点段与网格段至少给一个；两种管线混给、只给放大段
    * 而没有网格段由 PanVK 一侧写原因拒绝。 */
   HRESULT (*cmd_bind_gfx_shaders)(struct d3d12_device *dev, void *cmdbuf,
                                   void *vertex_shader, void *task_shader,
                                   void *mesh_shader, void *hull_shader,
                                   void *domain_shader, void *geometry_shader,
                                   void *fragment_shader);
   /* 设图形状态：把图形管线状态对象的内容摘要（struct d3d12_pipeline_gfx_info，
    * 图形管线状态一侧翻好的镜像结构与渲染目标、深度、采样的原值）换成
    * VkGraphicsPipelineCreateInfo 交给 PanVK 一侧折成动态状态。镜像枚举与
    * Vulkan 的取值相等由 d3d12_draw_panvk.c 的编译期断言核对；DXGI 格式经
    * 现有格式表换算，换不出 Vulkan 格式时写原因、返回 E_INVALIDARG。摘要只在
    * 本次调用期间读取（调用方不得传空）。view_mask 是这条管线视图实例化的层掩码
    * （struct d3d12_gfx_view_instancing 的 view_mask），写进
    * VkPipelineRenderingCreateInfo.viewMask；0 表示单视图。 */
   HRESULT (*cmd_set_gfx_state)(struct d3d12_device *dev, void *cmdbuf,
                                const struct d3d12_pipeline_gfx_info *info,
                                uint32_t view_mask);
   /* 整张清一张颜色图像（模块文档 rk3588gpu-win/docs/d3d12/draw/texture-uav-clear/）：纹理
    * UAV 清除里不带矩形的那一支。实现是 d3d12_draw_panvk.c 的
    * d3d12_panvk_cmd_clear_color_image：把四个 32 位清除值按位复制进
    * VkClearColorValue 的 uint32 分量（整数的位串由前端按视图格式截断好，浮点
    * 与规格化格式在前端就从这四个字解码成浮点，本项不做格式转换），与子资源
    * 范围一起转给 panvk_d3d12.h"绘制"一节的
    * panvk_d3d12_internal_cmd_clear_color_image，布局统一写
    * D3D12_DRAW_IMAGE_LAYOUT_GENERAL。
    *
    * 图像是纹理一节建出的对象，按不透明指针传递（VkImage），前端只存与传、不
    * 解引用；clear_value 与 range 只在本次调用期间读取。图像为空、清除值数组
    * 为空或范围为空时写一行原因返回 E_INVALIDARG（PanVK 一侧另有取值核对）。
    * 返回码按本节的规则折算。 */
   HRESULT (*cmd_clear_color_image)(struct d3d12_device *dev, void *cmdbuf,
                                    void *image, uint32_t layout,
                                    const uint32_t clear_value[4],
                                    const struct d3d12_draw_image_range *range);
   /* 解析一项（模块文档 rk3588gpu-win/docs/d3d12/render-targets/resolve/）：把一张多采样
    * 图像的一个区域解析进一张单采样图像。实现是 d3d12_draw_panvk.c 的
    * d3d12_panvk_cmd_resolve_image：换成 VkResolveImageInfo2（两端布局
    * GENERAL）并挂 VkResolveImageModeInfoKHR，转给 panvk_d3d12.h"绘制"一节的
    * panvk_d3d12_internal_cmd_resolve_image。方式、子资源与格式的换算与拒绝在
    * 前端（d3d12_resolve_rules.h）。region 只在本次调用期间读取，为空时回
    * E_INVALIDARG。返回码按本节的规则折算。 */
   HRESULT (*cmd_resolve_image)(struct d3d12_device *dev, void *cmdbuf,
                                void *src_image, void *dst_image,
                                const struct d3d12_draw_image_resolve *region);
   /* 间接绘制一项（模块文档 rk3588gpu-win/docs/d3d12/draw/draws/ 与
    * rk3588gpu-win/docs/d3d12/commands/dispatch-indirect/）：把一次间接绘制交给 PanVK 一侧"绘制"
    * 一节的 panvk_d3d12_internal_cmd_draw_indirect，后者按 Vulkan 的合法使用核对
    * 后调四个 Vulkan 间接绘制入口之一。参数见本节第三段的说明。 */
   HRESULT (*cmd_draw_indirect)(struct d3d12_device *dev, void *cmdbuf,
                                bool indexed, void *buffer, uint64_t offset,
                                void *count_buffer, uint64_t count_offset,
                                uint32_t max_count, uint32_t stride);
   /* 间接执行改状态的绘制一项（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）：把一次
    * 改根参数、顶点缓冲、索引缓冲或递增常量的图形命令签名交给 PanVK 一侧"绘制"一节
    * 的 panvk_d3d12_internal_cmd_draw_indirect_state，由它在 CPU 上逐条录一次只含一条
    * 命令的间接绘制。indexed 为真时一条动作参数是带索引绘制的 20 字节，否则 16 字节；
    * action_offset 是动作参数在这一条命令里的字节偏移。desc 与它指向的补丁表只在本次
    * 调用期间读取。对齐、步长、补丁项与空视图的取值由 PanVK 一侧核对并写原因，两个
    * 缓冲的区间由前端核对。返回码按本节的规则折算。 */
   HRESULT (*cmd_draw_indirect_state)(
      struct d3d12_device *dev, void *cmdbuf, bool indexed, void *buffer,
      uint64_t offset, uint32_t stride, uint32_t action_offset,
      uint32_t max_count, void *count_buffer, uint64_t count_offset,
      const struct d3d12_istat_desc *desc);
   /* 间接执行改状态的网格派发一项（动作参数是 DISPATCH_MESH 的图形命令签名）：把
    * 一次改根参数的网格命令签名交给 PanVK 一侧的
    * panvk_d3d12_internal_cmd_draw_mesh_indirect_state，由它在 CPU 上逐条录一次只含
    * 一条命令的间接网格绘制（vkCmdDrawMeshTasksIndirectEXT，条数 1）。参数是一条
    * 12 字节的三个组数，与 cmd_draw_indirect_state 的同一套含义：buffer 与 offset 是
    * 参数缓冲的起点，stride 是签名步长，action_offset 是动作参数在这一条命令里的
    * 字节偏移，max_count 是条数上限，count_buffer 与 count_offset 是计数缓冲
    * （句柄为空表示没有）。补丁表只含根参数项（网格签名不带顶点与索引缓冲项），
    * desc 与它指向的补丁表只在本次调用期间读取。对齐、补丁项与条数的取值由 PanVK
    * 一侧核对并写原因，参数缓冲的区间由前端核对。返回码按本节的规则折算。 */
   HRESULT (*cmd_draw_mesh_indirect_state)(
      struct d3d12_device *dev, void *cmdbuf, void *buffer, uint64_t offset,
      uint32_t stride, uint32_t action_offset, uint32_t max_count,
      void *count_buffer, uint64_t count_offset,
      const struct d3d12_istat_desc *desc);
   /* 改写当前命令缓冲动态顶点输入里若干属性的格式与字节偏移（实现是
    * d3d12_draw_panvk.c 的 d3d12_panvk_cmd_set_vertex_attribute_formats）。
    * location_mask 的每一位是一个属性位置号（位 0 是位置号 0）；formats 与
    * offsets 按位置号下标各给出 32 项，其中 formats 是 VkFormat 的原值（本头
    * 不引 Vulkan 头，按 32 位无符号整数传，转接里换回 VkFormat），offsets 是
    * 属性在绑定缓冲内的字节偏移。用途：D3D12 的未绑定顶点缓冲槽取数全 0、缺
    * 失分量不按属性格式补缺省，且原元素的 AlignedByteOffset 可任意大；前端在
    * 未绑定槽上改绑固定大小的设备级全零缓冲，同时把使用该槽的属性格式换成取
    * 零格式、属性偏移改成 0，槽重新绑定后恢复管线状态的原格式与原偏移；在设
    * 过图形状态（cmd_set_gfx_state 带下顶点输入）之后、绘制之前调用。返回码
    * 按本节的规则折算，原因由 PanVK 一侧写出。 */
   HRESULT (*cmd_set_vertex_attribute_formats)(struct d3d12_device *dev,
                                               void *cmdbuf,
                                               uint32_t location_mask,
                                               const uint32_t *formats,
                                               const uint32_t *offsets);
   /* 设深度范围测试的两个动态界限。浮点原值交，不钳位、不换 NaN；Min > Max
    * 也照交。无 DSV 时前端交 −FLT_MAX 与 +FLT_MAX，让测试恒通过。 */
   HRESULT (*cmd_set_depth_bounds)(struct d3d12_device *dev, void *cmdbuf,
                                   float min_depth_bounds,
                                   float max_depth_bounds);
};

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CMD_BACKEND_H */
