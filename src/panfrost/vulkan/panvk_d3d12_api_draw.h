/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"绘制"一节，原样搬出、次序不变，只经伞头包含：本头不含任何头，
 * 用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。这一节的调用规则、
 * 只读约定与所有权写在下面这一节的开头；全局规则与分节总表在 panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-RT-PASS、D12-DRAW-DRAW、D12-DRAW-DYN、D12-RT-RSLV、D12-DRAW-TCOPY、D12-DRAW-TUCLR
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_draw.h"
#endif

#ifndef PANVK_D3D12_API_DRAW_H
#define PANVK_D3D12_API_DRAW_H

/* ==========================================================================
 * 绘制（D12-RT-PASS，文档 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/；
 *       D12-DRAW-DRAW，文档 rk3588gpu-win/docs/d3d12/draw/draws/；
 *       D12-DRAW-DYN，文档 rk3588gpu-win/docs/d3d12/draw/dynamic-state/；
 *       D12-RT-RSLV，文档 rk3588gpu-win/docs/d3d12/render-targets/resolve/；
 *       D12-DRAW-TCOPY，文档 rk3588gpu-win/docs/d3d12/draw/texture-copy/；
 *       D12-DRAW-TUCLR，文档 rk3588gpu-win/docs/d3d12/draw/texture-uav-clear/；
 *       D12-PVK-API，文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）
 *
 * 调用规则：
 *
 * - 命令缓冲来自命令一节：本节入口只往正在录制的命令缓冲里录命令，不取用、
 *   不结束、不提交命令缓冲，也不建池、查询池与缓冲。
 * - 附件图像与视图是纹理一节建出的对象：本节把它们当只读句柄，不读字段。
 * - 图形两段着色器是图形着色器一节的编译入口建出的对象：本节把它们当只读
 *   句柄，不读字段（绑定只把 vk 成员的地址交给命令缓冲）。
 * - 顶点与索引缓冲是内存一节的建缓冲入口建出的对象：本节把它们当只读句柄，
 *   不读字段；顶点与索引缓冲可为 VK_NULL_HANDLE（D3D12 的解除槽位与解除
 *   索引缓冲传空），PanVK 按地址 0、大小 0 处理。
 * - 变换反馈的缓冲与计数缓冲也是内存一节的建缓冲入口建出的对象：本节当只读句柄，
 *   不读字段。绑定时没给的槽由绑定入口换成内部设备的空缓冲（大小 0，Vulkan 要求
 *   每个句柄有效）；计数缓冲没给时按 Vulkan 的约定从 0 开始，结束不写回。
 * - 拷贝的图像与缓冲是纹理一节与内存一节建出的对象：本节把它们当只读句柄，
 *   不读字段。
 * - 解析的两张图像也是纹理一节建出的对象：解析一项读源图像与目的图像的
 *   samples、源图像的 format（struct vk_image 的字段），只用于核对，不改
 *   字段，其余同样当只读句柄。
 * - 渲染通道的起止、加载与存储由调用方推断：D3D12 没有渲染通道，分块渲染走
 *   动态渲染，推断的规则在 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/。开通道
 *   的核对：颜色附件不超过 8 个，个数非 0 时颜色附件数组非空（个数非 0 配空
 *   数组 Vulkan 判无效；个数 0 配空数组与深度、模板的 NULL 都是合法的无
 *   附件），渲染区域非空，层数不小于 1，contents 一类 renderPass 语义的标志
 *   为 0；视图掩码非 0 时多视图特性须已启用，最高位小于物理设备的
 *   maxMultiviewViewCount（视图实例化的多视图通道）。
 * - 图像布局一律 VK_IMAGE_LAYOUT_GENERAL，只读深度模板用对应的只读布局
 *   （PanVK 不按布局做转换）。
 * - 设视口、设裁剪框与绑索引缓冲三个入口：取值的换算与合法化在前端（按
 *   vkd3d-proton 的 RSSetViewports、RSSetScissorRects 与 IASetIndexBuffer），
 *   入口只核对容量与空指针，不再核对取值。
 * - 参数不合法时写原因并返回 VK_ERROR_INITIALIZATION_FAILED；同一原因只写
 *   第一次。本节入口不加锁，同一命令缓冲的调用由调用方串行化（D3D12 录制中
 *   的列表由应用外部同步）。
 * ========================================================================== */

/* 开一次动态渲染的通道。
 *
 * 用途：D3D12 前端推断出这一次绘制开在哪些附件上之后，把通道的开落到
 *       PanVK 命令缓冲上；加载、存储与清除值按调用方换算的取值原样交。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制；info 的
 *       颜色附件不超过 8 个，个数非 0 时颜色附件数组非空，渲染区域宽与高都
 *       非 0，层数不小于 1，contents 一类 renderPass 语义的标志为 0；viewMask
 *       非 0 时内部逻辑设备启用了 multiview 且最高位小于物理设备的
 *       maxMultiviewViewCount。附件视图是纹理一节的建视图入口建出的。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；info 与它指到的附件结构只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_begin_rendering(struct panvk_device *device,
                                         void *cmdbuf,
                                         const VkRenderingInfo *info);

/* 结束一次动态渲染的通道。
 *
 * 用途：D3D12 前端结束推断出的渲染通道。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；这张命令缓冲上
 *       已经开过通道，开与关的配平由调用方记账。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_end_rendering(struct panvk_device *device,
                                       void *cmdbuf);

/* 通道内按矩形清附件。
 *
 * 用途：D3D12 清除中带矩形的部分与并入通道的清除落到这里；整视图无矩形的
 *       清除由调用方按 LOAD_OP_CLEAR 的通道处理，不经本入口。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开；
 *       count 非 0 且 attachments 非空，rect_count 非 0 且 rects 非空。
 * 返回：成功时 VK_SUCCESS；参数为空或个数为 0 时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；两个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_clear_attachments(struct panvk_device *device,
                                           void *cmdbuf, uint32_t count,
                                           const VkClearAttachment *attachments,
                                           uint32_t rect_count,
                                           const VkClearRect *rects);

/* 把图像的区域拷进缓冲。
 *
 * 用途：D3D12 纹理到缓冲的拷贝（CopyTextureRegion 的源为纹理、目的为缓冲）
 *       落到这里。区域由调用方按 D3D12 的足迹换算好（缓冲偏移、行距、图像
 *       高度、子资源、图像偏移与尺寸），本入口不改写、不合并，按原样交给
 *       CmdCopyImageToBuffer2。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制；
 *       info->srcImage 与 info->dstBuffer 非空；regionCount 非 0 且 pRegions
 *       非空；srcImageLayout 是 VK_IMAGE_LAYOUT_GENERAL（本节图像布局只有
 *       这一种）；每个区域的 imageSubresource 的 aspectMask 只有一位（多平面
 *       格式一次拷一个平面）、layerCount 非 0。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；info 与它指到的区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_copy_image_to_buffer(
   struct panvk_device *device, void *cmdbuf,
   const VkCopyImageToBufferInfo2 *info);

/* 把缓冲的区域拷进图像。
 *
 * 用途：D3D12 缓冲到纹理的拷贝落到这里；区域与核对同上一项，目的图像布局
 *       是 VK_IMAGE_LAYOUT_GENERAL。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制；
 *       info->srcBuffer 与 info->dstImage 非空；regionCount 非 0 且 pRegions
 *       非空；dstImageLayout 是 VK_IMAGE_LAYOUT_GENERAL；每个区域的
 *       imageSubresource 的 aspectMask 只有一位、layerCount 非 0。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；info 与它指到的区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_copy_buffer_to_image(
   struct panvk_device *device, void *cmdbuf,
   const VkCopyBufferToImageInfo2 *info);

/* 图像之间的拷贝与 Blt 两类入口共用的子资源核对：aspectMask 只有一位、
 * layerCount 非 0。只看区域本身，不看图像；两个入口各自写拒绝原因。 */
static inline bool
panvk_d3d12_subresource_layers_ok(const VkImageSubresourceLayers *sub)
{
   return sub->layerCount != 0 && sub->aspectMask != 0 &&
          (sub->aspectMask & (sub->aspectMask - 1)) == 0;
}

/* 把一张图像的区域拷进另一张图像。
 *
 * 用途：D3D12 纹理之间的拷贝落到这里；两端的子资源、偏移与尺寸由调用方换算
 *       好，本入口按原样交给 CmdCopyImage2。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制；
 *       info->srcImage 与 info->dstImage 非空；regionCount 非 0 且 pRegions
 *       非空；srcImageLayout 与 dstImageLayout 都是 VK_IMAGE_LAYOUT_GENERAL；
 *       每个区域两端的 aspectMask 各只有一位、layerCount 非 0。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；info 与它指到的区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_copy_image(struct panvk_device *device, void *cmdbuf,
                                    const VkCopyImageInfo2 *info);

/* 把一张多采样图像的区域解析进一张单采样图像。
 *
 * 用途：D3D12 的 ResolveSubresource、ResolveSubresourceRegion 与 Blt 的解析一路
 *       落到这里；区域、方式与两个转换位由调用方换算好，本入口按原样交给
 *       CmdResolveImage2（PanVK 经 vk_meta 的片元着色器逐像素合成样本）。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制且不在渲染通道
 *       里；srcImage 与 dstImage 非空，两端布局都是 VK_IMAGE_LAYOUT_GENERAL；
 *       regionCount 非 0 且 pRegions 非空；每个区域两端的 aspectMask 相同、
 *       只有一位，layerCount 非 0；源图像采样数大于 1，目的图像采样数为 1；
 *       pNext 上可挂 VkResolveImageModeInfoKHR：resolveMode 取 SAMPLE_ZERO、
 *       AVERAGE、MIN、MAX 之一，stencilResolveMode 取 NONE、SAMPLE_ZERO、MIN、
 *       MAX 之一，flags 只可带 SKIP_TRANSFER_FUNCTION；源是整数格式时
 *       resolveMode 不得是 AVERAGE。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED，并写一行原因。
 * 所有权：不改所有权；info 与它指到的区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_resolve_image(struct panvk_device *device,
                                       void *cmdbuf,
                                       const VkResolveImageInfo2 *info);

/* 顶点属性位置号的个数上限：读回结构 vi_formats 的项数。与 Vulkan 运行时的
 * MESA_VK_MAX_VERTEX_ATTRIBUTES 相等（运行时的顶点输入状态数组也是 32 项），
 * 本头不引运行时的头，按同一个数在这里写死。 */
#define PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT 32u

/* 一次图形状态读回交出的量（只供单测）。字段取设状态之后命令缓冲里的动态
 * 图形状态：剔除、填充与正面来自光栅化，深度测试与写入来自深度模板，颜色
 * 混合使能取附件 0，采样数取多重采样的光栅化采样数；视口个数与视口 0 的值
 * 来自视口状态，拓扑与图元重启来自输入装配，模板写掩码取正反两面（深度写
 * 入与模板写掩码是绘制路径在绘制前另设的量）。取值是 Vulkan 枚举的原值。
 * 深度写入、视口、拓扑、图元重启、模板写掩码与深度偏移都是设状态入口要求的
 * 十二项动态状态之一或其中一部分，设状态不写它们，读回交出的是命令缓冲的当前值
 * （绘制路径在绘制前按管线状态与只读 DSV 设）。patch_control_points 是第十项
 * （补丁控制点数）的当前值，绘制路径经设补丁控制点数的入口另设。
 * depth_bias_enable、depth_bias_constant_factor、depth_bias_clamp 与
 * depth_bias_slope_factor 是深度偏移的开关与三个值（绘制路径经设深度偏移的
 * 入口另设，动态状态清单把它们列为动态状态）；stencil_reference_front 与
 * stencil_reference_back 是正反两面的模板参考值（经设模板参考值的入口另设）。
 * vi_attributes_valid、vi_formats、vi_offsets 与 vi_binding_strides 取命令缓
 * 冲的动态顶点输入：第一项是属性的有效掩码（每一位一个位置号），第二、三项按位
 * 置号下标交出全部 32 个属性槽的格式与字节偏移（有效掩码之外的槽交出的是槽里残
 * 留的值，不读），第四项按绑定号下标交出全部 32 个顶点输入绑定的步长。单测据此
 * 核对设状态入口带下来的顶点输入、改写属性格式与偏移入口改过的值，以及绑定顶点
 * 缓冲设下的步长。 */
struct panvk_d3d12_gfx_state_info {
   VkCullModeFlags cull_mode;
   VkPolygonMode fill_mode;
   VkFrontFace front_face;
   bool depth_test_enable;
   bool depth_write_enable;
   bool color_blend_enable_0;
   VkSampleCountFlagBits rasterization_samples;
   uint32_t viewport_count;
   VkViewport viewport_0;
   VkPrimitiveTopology topology;
   VkBool32 primitive_restart_enable;
   uint32_t stencil_write_mask_front;
   uint32_t stencil_write_mask_back;
   uint32_t stencil_reference_front;
   uint32_t stencil_reference_back;
   bool depth_bias_enable;
   float depth_bias_constant_factor;
   float depth_bias_clamp;
   float depth_bias_slope_factor;
   uint32_t patch_control_points;
   uint32_t vi_attributes_valid;
   VkFormat vi_formats[PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT];
   uint32_t vi_offsets[PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT];
   uint32_t vi_binding_strides[PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT];
};

/* 绑定图形各段着色器。
 *
 * 用途：D3D12 的图形管线状态在绘制前把图形着色器一节编出的各段交给命令
 *       缓冲；不建 VkPipeline，走 PanVK 自己的着色器对象路径。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；vertex 与 mesh 至少
 *       给一个（两者都给、网格段与顶点/外壳/域/几何段同给、只给任务段而没有
 *       网格段都写一行原因拒绝）；顶点管线的 vertex 非空，task 与 mesh 为空，
 *       hull、domain、geometry 与 fragment 可为空（没有细分、几何或片元着色器
 *       的图形管线）；网格管线的 vertex、hull、domain 与 geometry 为空，mesh
 *       非空，task 可空（没有放大段），fragment 可空（没有像素着色器）；
 *       hull 与 domain 同时给出或同时为空（只给一段写一行原因拒绝）；各段都是
 *       图形着色器一节的编译入口在本设备上编出的。
 * 返回：成功时 VK_SUCCESS；参数为空、段的组合不合上面条件或外壳与域只给一段
 *       时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；各段着色器归编译入口的调用方，本入口只把指针记进
 *       命令缓冲，不增减引用。 */
VkResult
panvk_d3d12_internal_cmd_bind_gfx_shaders(struct panvk_device *device,
                                          void *cmdbuf,
                                          struct panvk_shader *vertex,
                                          struct panvk_shader *task,
                                          struct panvk_shader *mesh,
                                          struct panvk_shader *hull,
                                          struct panvk_shader *domain,
                                          struct panvk_shader *geometry,
                                          struct panvk_shader *fragment);

/* 设状态入口要求的十二项动态状态。D3D12 的视口、裁剪框、混合系数、模板参考值、
 * 拓扑、图元重启、顶点步长与只读 DSV 下的深度模板写入都由绘制路径在绘制前按
 * 命令缓冲的当前值另设，这九项落进静态状态就会盖住这些动态值；补丁控制点数是
 * 第十项，绘制的补丁拓扑由它按"拓扑 − 32"另设（细分管线的所有绘制都经过）。
 * 深度偏移的开关与三个值是第十一、十二项：绘制路径在换管线状态后按管线状态的
 * 光栅化描述补设一次，RSSetDepthBias 另由入口设（与 vkd3d-proton 相同，D3D12
 * 驱动的表现就是"总是动态"，VulkanOn12.md）。
 * 清单只写在这里：前端（d3d12_draw_panvk.c）按它拼 VkPipelineDynamicStateCreate
 * Info，设状态入口（panvk_d3d12_draw.c）按它逐项核对，两侧用同一份。用法：
 * static const VkDynamicState x[] = { PANVK_D3D12_GFX_DYNAMIC_STATES }; */
#define PANVK_D3D12_GFX_DYNAMIC_STATES                                         \
   VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,  \
      VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE,    \
      VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,                                     \
      VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,                               \
      VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,                            \
      VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, \
      VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT,                               \
      VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE

/* 把一份 VkGraphicsPipelineCreateInfo 里的图形状态交给命令缓冲（不建
 * VkPipeline）。
 *
 * 用途：D3D12 的图形管线状态在第一次绘制或换状态时，把翻好的 Vulkan 状态
 *       交给 PanVK 的命令缓冲；绘制路径的动态状态（视口、拓扑等）在这份
 *       状态之上另设。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；info 非空，且：
 *       renderPass 为空；pNext 带 VkPipelineRenderingCreateInfo（渲染目标
 *       格式与采样数经它进入渲染通道状态，个数可以为 0）；
 *       pDynamicState 列出 PANVK_D3D12_GFX_DYNAMIC_STATES 的十二项且数组非空；
 *       打开 D3D12 深度范围时另列且只另列 VK_DYNAMIC_STATE_DEPTH_BOUNDS（共十三项）。
 *       缺一项或另列别的项都会让静态状态盖住绘制路径每次设的动态值；
 *       pStages 非空且至少一项顶点段；
 *       pRasterizationState 非空。pStages 里可以有外壳与域两段（成对；细分
 *       管线），出现时 pTessellationState 必须非空（pTessellationState 的
 *       patchControlPoints 在补丁控制点数是动态状态时不被读取），外壳与域只给
 *       一段或缺 pTessellationState 都写原因拒绝。info 只在调用期间读取。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；不建 VkPipeline，也不保留指向 info 的指针。 */
VkResult
panvk_d3d12_internal_cmd_set_gfx_state(struct panvk_device *device, void *cmdbuf,
                                       const VkGraphicsPipelineCreateInfo *info);

/* 读回命令缓冲当前的图形状态（只供单测）。
 *
 * 用途：单测核对设状态入口交出的各字段落到了命令缓冲的动态状态上。
 * 调用条件：device 与 cmdbuf 非空；out 非空。
 * 返回：读到时为真并填好 out；参数为空时为假，out 不写。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_gfx_state_for_test(struct panvk_device *device,
                                            void *cmdbuf,
                                            struct panvk_d3d12_gfx_state_info *out);

/* 绑定顶点缓冲。
 *
 * 用途：D3D12 的 IASetVertexBuffers 换算出的绑定落到这里；带大小与步长，步长
 *       写进命令缓冲的动态状态（顶点步长是设状态入口要求的十二项动态状态之
 *       一）。个数上限的完整规则在前端（D3D12 的槽位上限、只刷管线状态引用
 *       到的绑定、查不到的地址解除槽位），本入口只守住内存一节的容量与运行
 *       时动态状态数组的容量。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；count 非 0 且四个
 *       数组非空；first 加 count 不超过设备的顶点输入绑定上限（PanVK 是
 *       16）；缓冲项可以是 VK_NULL_HANDLE（解除该槽位，PanVK 按地址 0、大小
 *       0 处理）；非空缓冲的 offset 与 size 由调用方按缓冲区间换算好，size
 *       可以是 VK_WHOLE_SIZE（按整条缓冲处理）。
 * 返回：成功时 VK_SUCCESS；参数为空、个数为 0 或区间超出上限时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；四个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_bind_vertex_buffers(struct panvk_device *device,
                                             void *cmdbuf, uint32_t first,
                                             uint32_t count,
                                             const VkBuffer *buffers,
                                             const VkDeviceSize *offsets,
                                             const VkDeviceSize *sizes,
                                             const VkDeviceSize *strides);

/* 改写当前命令缓冲动态顶点输入里若干属性的格式与字节偏移。
 *
 * 用途：D3D12 的未绑定顶点缓冲槽取数全为 0、缺失的分量不按属性格式补缺省，且
 *       元素的 AlignedByteOffset 可以任意大；前端在未绑定槽上改绑固定大小的设备
 *       级全零缓冲，同时把使用该槽的属性格式换成取零格式（纯无符号整数取
 *       R32G32B32A32_UINT、纯有符号整数取 _SINT、其余取 _SFLOAT）、属性偏移改成
 *       0，使取数始终落在全零缓冲前 16 字节内；槽重新绑定后恢复管线状态的原格式
 *       与原偏移。绑定号与绑定步长不动。仅供 D3D12 前端在设过图形状态（设状态入
 *       口带下顶点输入）之后调用。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；formats 与 offsets 按
 *       位置号下标各给出 32 项（项数固定，没有个数参数）；location_mask 的每一
 *       位是一个要改写的属性位置号（位 0 是位置号 0），每个位置号都必须在当前
 *       顶点输入的属性有效掩码里（设状态入口带下来的），对应格式不能是
 *       VK_FORMAT_UNDEFINED。
 * 返回：成功时逐个改写 vi->attributes[位置号].format 与 offset，并置顶点输入的
 *       脏位（下一次绘制前 PanVK 按改后的格式与偏移重建顶点着色器的驱动集），
 *       返回 VK_SUCCESS；参数为空或 location_mask 为 0 时
 *       VK_ERROR_INITIALIZATION_FAILED；位置号不在有效掩码里或格式是
 *       VK_FORMAT_UNDEFINED 时写一行原因（位置号、格式与有效掩码）返回同一
 *       错误，不改任何字段。
 * 所有权：不改所有权；formats 与 offsets 只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
   struct panvk_device *device, void *cmdbuf, uint32_t location_mask,
   const VkFormat *formats, const uint32_t *offsets);

/* 绑定索引缓冲。
 *
 * 用途：D3D12 的 IASetIndexBuffer 换算出的绑定落到这里；带大小（维护 5 的
 *       CmdBindIndexBuffer2），大小写进命令缓冲的绘制状态。
 * 调用条件：取值的换算与合法化在前端，入口只核对空指针。device 与 cmdbuf
 *       非空；这张命令缓冲正在录制；index_type 是前端换好的
 *       VK_INDEX_TYPE_UINT16 或 VK_INDEX_TYPE_UINT32（D3D12 只有这两种索引
 *       大小，表外的索引格式由前端按 16 位处理）；buffer 可以是
 *       VK_NULL_HANDLE（解除索引缓冲，PanVK 按地址与大小 0 处理，0 大小的
 *       索引缓冲视图由前端换成解除）；offset 与 size 由调用方按缓冲区间换算
 *       好，size 可以是 VK_WHOLE_SIZE（按整条缓冲处理）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_bind_index_buffer(struct panvk_device *device,
                                           void *cmdbuf, VkBuffer buffer,
                                           VkDeviceSize offset,
                                           VkDeviceSize size,
                                           VkIndexType index_type);

/* 设拓扑与图元重启。
 *
 * 用途：D3D12 的 IaSetTopology 换算出的拓扑与条带切断判定出的图元重启落到
 *       这里（两项都是设状态入口要求的十二项动态状态的一部分，绘制前由本入口
 *       另设）；带邻接的拓扑的拒绝在前端（归几何与流输出接线），本入口收一切
 *       合法的 Vulkan 拓扑枚举（补丁列表 VK_PRIMITIVE_TOPOLOGY_PATCH_LIST 由
 *       细分管线的绘制交来）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；topology 是合法的
 *       Vulkan 拓扑枚举（PATCH_LIST 及以下）；restart_enable 非 0 为开。
 * 返回：成功时 VK_SUCCESS；参数为空或拓扑表外时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_topology(struct panvk_device *device, void *cmdbuf,
                                      VkPrimitiveTopology topology,
                                      VkBool32 restart_enable);

/* 设补丁控制点数。
 *
 * 用途：D3D12 的补丁拓扑（每补丁 1～32 个控制点）换算出的补丁控制点数落到
 *       这里（设状态入口要求的第十项动态状态，绘制的细分管线在绘制前由本
 *       入口另设；细分器按它取输入装配的补丁大小）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；count 在 1 到物理
 *       设备报告的 maxTessellationPatchSize（PanVK 报 32）之间。
 * 返回：成功时 VK_SUCCESS；参数为空或 count 在范围之外时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_patch_control_points(struct panvk_device *device,
                                                  void *cmdbuf, uint32_t count);

/* 设视口（按个数）。
 *
 * 用途：D3D12 的 RSSetViewports 按 Y 翻转换算出的视口（高度取负，y 取
 *       TopLeftY 加 Height）落到这里；视口个数上限的规则在前端（D3D12 允许
 *       16 个）。
 * 调用条件：取值的换算与合法化在前端（Y 翻转与取值处理按 vkd3d-proton 的
 *       RSSetViewports），入口只核对容量与空指针。device 与 cmdbuf 非空；这张
 *       命令缓冲正在录制；count 非 0 且 viewports 非空，count 不超过运行时
 *       动态状态数组的容量（16）。
 * 返回：成功时 VK_SUCCESS；参数为空、个数为 0 或超出容量时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_set_viewports(struct panvk_device *device,
                                       void *cmdbuf, uint32_t count,
                                       const VkViewport *viewports);

/* 设裁剪框（按个数）。
 *
 * 用途：D3D12 的 RSSetScissorRects 换算出的裁剪框（RECT 换成偏移与宽高，右
 *       小于左或下小于上时宽高为 0）落到这里；裁剪框个数上限的规则与视口
 *       相同，在前端。
 * 调用条件：取值的换算与合法化在前端（负的左上角钳到 0 并缩短宽高、倒置
 *       RECT 折成宽高 0，按 vkd3d-proton 的 RSSetScissorRects），入口只核对
 *       容量与空指针。device 与
 *       cmdbuf 非空；这张命令缓冲正在录制；count 非 0 且 scissors 非空，
 *       count 不超过运行时动态状态数组的容量（16）。
 * 返回：成功时 VK_SUCCESS；参数为空、个数为 0 或超出容量时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_set_scissors(struct panvk_device *device,
                                      void *cmdbuf, uint32_t count,
                                      const VkRect2D *scissors);

/* 设混合系数。
 *
 * 用途：D3D12 的 OMSetBlendFactor 落到这里（混合系数是设状态入口要求的十二项
 *       动态状态之一，绘制前由本入口另设）；复位取缺省值 1、1、1、1 在
 *       前端。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；blend_constants
 *       非空（四个浮点）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_set_blend_constants(struct panvk_device *device,
                                             void *cmdbuf,
                                             const float blend_constants[4]);

/* 设深度范围测试的两个动态界限。
 *
 * 用途：D3D12 的 OMSetDepthBounds 落到这里。只在 PSO 打开深度范围且列表界限有脏
 *       时由绘制路径调用；没有 DSV 时前端交 −FLT_MAX 与 +FLT_MAX。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。两个浮点原样交，不钳位、
 *       不换 NaN，Min > Max 也照交。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_depth_bounds(struct panvk_device *device,
                                          void *cmdbuf,
                                          float min_depth_bounds,
                                          float max_depth_bounds);

/* 设模板参考值。
 *
 * 用途：D3D12 的 OMSetStencilRef 与 OMSetFrontAndBackStencilRef 落到这里。模板
 *       参考值是设状态入口要求的十二项动态状态之一，绘制前由本入口另设。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。
 * 写入方式：两面相等时录一条 FRONT_AND_BACK（与只有一个参考值时逐条相同），
 *       不等时 FRONT、BACK 各一条。 */
VkResult
panvk_d3d12_internal_cmd_set_stencil_reference(struct panvk_device *device,
                                               void *cmdbuf,
                                               uint32_t front,
                                               uint32_t back);

/* 设深度偏移的开关与三个值。
 *
 * 用途：D3D12 的 RSSetDepthBias 与绘制路径在换管线状态后按管线状态补设一次，都
 *       落到这里。深度偏移与开关是动态状态清单里的两项：管线状态的静态深度偏移
 *       因此不必随管线对象交，换状态后由绘制路径取管线状态的值重设。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。四个值不做合法化：
 *       浮点按原值交（NaN 照交，与 vkd3d-proton 相同）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 钳位：clamp 非 0 而内部逻辑设备没有启用 depthBiasClamp 时写一次原因，钳位按 0
 *       设、其余两项照设，返回 VK_SUCCESS——管线状态的 DepthBiasClamp 本可以非 0，
 *       整个拒绝会丢掉这次绘制的深度偏移。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_depth_bias(struct panvk_device *device,
                                        void *cmdbuf, VkBool32 enable,
                                        float constant, float clamp, float slope);

/* 设深度写入与模板写掩码。
 *
 * 用途：D3D12 绘制路径按管线状态的深度模板描述与只读 DSV 算出的写入落到
 *       这里（深度只读时深度写关、模板只读时写掩码为 0，否则取管线状态的
 *       值）；深度写入与模板写掩码都是设状态入口要求的十二项动态状态之一，
 *       静态状态不写它们。模板写掩码正反两面取同一个值（D3D12 只有一个写
 *       掩码）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；depth_write_enable
 *       非 0 为开。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_depth_stencil_write(struct panvk_device *device,
                                                 void *cmdbuf,
                                                 VkBool32 depth_write_enable,
                                                 uint32_t stencil_write_mask);

/* 录一次非索引绘制。
 *
 * 用途：D3D12 的 DrawInstanced 落到这里；个数为 0 的绘制由前端什么也不做，
 *       不经本入口。绘制拒绝（没设管线状态、根签名不符、拓扑不符、没有索
 *       引缓冲这类）也都在前端。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_draw(struct panvk_device *device, void *cmdbuf,
                              uint32_t vertex_count, uint32_t instance_count,
                              uint32_t first_vertex, uint32_t first_instance);

/* 录一次带索引绘制。
 *
 * 用途：D3D12 的 DrawIndexedInstanced 落到这里；个数为 0 的绘制由前端什么
 *       也不做，不经本入口。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_draw_indexed(struct panvk_device *device,
                                      void *cmdbuf, uint32_t index_count,
                                      uint32_t instance_count,
                                      uint32_t first_index,
                                      int32_t vertex_offset,
                                      uint32_t first_instance);

/* 录一次网格绘制。
 *
 * 用途：D3D12 的 DispatchMesh 落到这里，交给内部设备的
 *       vkCmdDrawMeshTasksEXT。三个组数的核对（任一维为 0 不发、任一维超过
 *       65535 或三维之积超过 2^22 拒绝）与谓词、视图实例化都在 D3D12 前端
 *       （d3d12_cmd_draw.c 的 d3d12_cmd_list_dispatch_mesh），本入口只核对象。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开；当前绑定
 *       的图形管线含网格段（前端在建立管线状态与绘制前已经拒绝其余组合）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_draw_mesh(struct panvk_device *device, void *cmdbuf,
                                   uint32_t group_count_x,
                                   uint32_t group_count_y,
                                   uint32_t group_count_z);

/* 录一次间接网格绘制（不带计数缓冲）。
 *
 * 用途：D3D12 的 ExecuteIndirect（DISPATCH_MESH 命令签名）落到这里，交给内部
 *       设备的 vkCmdDrawMeshTasksIndirectEXT；条数与三个组数由 GPU 执行时从参数
 *       缓冲读出，一条命令是 VkDrawMeshTasksIndirectCommandEXT（12 字节）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开；buffer 非空；
 *       offset 按 4 字节对齐；max_count 大于 1 时内部逻辑设备已启用
 *       multiDrawIndirect，且 stride 按 4 字节对齐、不小于一条命令的结构（条数
 *       为 1 时 Vulkan 忽略步长，不核对它）。参数缓冲的区间由调用方核对。
 * 返回：成功时 VK_SUCCESS（max_count 为 0 时什么也不录，同样回 VK_SUCCESS）；
 *       参数不合上面条件时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流，GPU 执行时读参数。 */
VkResult
panvk_d3d12_internal_cmd_draw_mesh_indirect(struct panvk_device *device,
                                            void *cmdbuf, VkBuffer buffer,
                                            uint64_t offset, uint32_t max_count,
                                            uint32_t stride);

/* 录一次带计数缓冲的间接网格绘制。
 *
 * 用途：与 panvk_d3d12_internal_cmd_draw_mesh_indirect 相同，条数改由 GPU 从
 *       计数缓冲读出（取计数与 max_count 的较小值），交给内部设备的
 *       vkCmdDrawMeshTasksIndirectCountEXT。
 * 调用条件：在上一条的基础上，count_buffer 非空、count_offset 按 4 字节对齐、
 *       内部逻辑设备已启用 drawIndirectCount；stride 无论条数都按 4 字节对齐且
 *       不小于一条命令的结构（Vulkan 对这个入口没有"条数为 1 时忽略步长"的
 *       例外）。计数缓冲的区间由调用方核对。
 * 返回：成功时 VK_SUCCESS（max_count 为 0 时什么也不录，同样回 VK_SUCCESS）；
 *       参数不合上面条件时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；两个缓冲的句柄只在录制期间存进命令流。 */
VkResult
panvk_d3d12_internal_cmd_draw_mesh_indirect_count(
   struct panvk_device *device, void *cmdbuf, VkBuffer buffer, uint64_t offset,
   VkBuffer count_buffer, uint64_t count_offset, uint32_t max_count,
   uint32_t stride);

/* 录一次间接绘制。
 *
 * 用途：D3D12 的 ExecuteIndirect（绘制与带索引绘制两类命令签名）落到这里：一次
 *       调用录进一条 Vulkan 的间接绘制命令，条数与参数由 GPU 执行时从参数缓冲
 *       读出，驱动不逐条展开、不改写参数。indexed 为真用带索引的两个入口，
 *       count_buffer 非空用带计数的两个入口。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开；buffer 与
 *       （带计数时）count_buffer 非空；offset 与 count_offset 按 4 字节对齐；
 *       stride 按 4 字节对齐且不小于一条命令的结构（条数为 1 时 Vulkan 忽略
 *       步长，不核对它）；max_count 大于 1 时内部逻辑设备已启用
 *       multiDrawIndirect，带计数时已启用 drawIndirectCount。参数缓冲的区间与
 *       带索引绘制要绑定的索引缓冲由调用方核对。
 * 返回：成功时 VK_SUCCESS（max_count 为 0 时什么也不录，同样回 VK_SUCCESS）；
 *       参数不合上面条件时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流，GPU 执行时读参数。 */
VkResult
panvk_d3d12_internal_cmd_draw_indirect(
   struct panvk_device *device, void *cmdbuf, bool indexed, VkBuffer buffer,
   uint64_t offset, VkBuffer count_buffer, uint64_t count_offset,
   uint32_t max_count, uint32_t stride);

/* 录一次改状态的命令签名里的间接绘制。
 *
 * 用途：D3D12 的 ExecuteIndirect（图形命令签名，且签名改根参数、顶点缓冲或索引
 *       缓冲）落到这里：驱动在 CPU 上对 MaxCommandCount 条命令逐条录一次只含一条
 *       命令的间接绘制（CmdDrawIndirect 或 CmdDrawIndexedIndirect，条数 1），状态值
 *       由 PanVK 的打包处按 cmdbuf 的间接执行状态从本条命令的参数里补上。
 * 调用条件：device、cmdbuf、buffer 与 desc 非空；这张命令缓冲正在录制且通道已开；
 *       offset、stride、action_offset 按 4 字节对齐；desc 的补丁项不超过
 *       PANVK_D3D12_ISTAT_MAX_OPS 个；action_offset 加一条动作参数的字节数（不带
 *       索引 16、带索引 20）不超过 stride；每项的 src_offset 按 4 字节对齐、加该项
 *       的字节数（根常量 4、顶点与索引缓冲 16）不超过 stride；推常量与递增常量的
 *       dst 小于 64，顶点槽小于 MAX_VBS，索引缓冲项不超过一个；indexed 为假时不
 *       接受索引缓冲项。count_buffer 非空时 count_offset 按 4 字节对齐，第 i 条
 *       命令执行当且仅当计数大于 i。buffer 与索引缓冲的区间由调用方核对；
 *       max_count 为 0 时什么也不录。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流。 */
VkResult
panvk_d3d12_internal_cmd_draw_indirect_state(
   struct panvk_device *device, void *cmdbuf, bool indexed, VkBuffer buffer,
   uint64_t offset, uint32_t stride, uint32_t action_offset, uint32_t max_count,
   VkBuffer count_buffer, uint64_t count_offset,
   const struct panvk_d3d12_istat_desc *desc);

/* 录一次改状态的命令签名里的间接网格绘制。
 *
 * 用途：D3D12 的 ExecuteIndirect（动作参数是 DISPATCH_MESH 的图形命令签名）落到
 *       这里：驱动在 CPU 上对 MaxCommandCount 条命令逐条录一次只含一条命令的间接
 *       网格绘制（CmdDrawMeshTasksIndirectEXT，条数 1），推常量与根视图的状态值由
 *       PanVK 的打包处按 cmdbuf 的间接执行状态从本条命令的参数里补上。三个组数由
 *       GPU 从参数缓冲读，CPU 不读。网格管线没有输入装配，因此不接受顶点与索引
 *       缓冲项，也没有索引格式与图元重启的两遍录制。
 * 调用条件：device、cmdbuf、buffer 与 desc 非空；这张命令缓冲正在录制且通道已开；
 *       offset、stride、action_offset 按 4 字节对齐；desc 的补丁项不超过
 *       PANVK_D3D12_ISTAT_MAX_OPS 个、只含根常量、递增常量与三种根视图（顶点与
 *       索引缓冲项写原因拒绝）；action_offset 加一条动作参数（12 字节，三个组数）
 *       不超过 stride；每项的 src_offset 按 4 字节对齐、加该项的字节数（根常量与
 *       根视图 4）不超过 stride；推常量与递增常量的 dst 小于 64。count_buffer 非空
 *       时 count_offset 按 4 字节对齐，第 i 条命令执行当且仅当计数大于 i。buffer
 *       的区间由调用方核对；max_count 为 0 时什么也不录。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流，GPU 执行时读参数。 */
VkResult
panvk_d3d12_internal_cmd_draw_mesh_indirect_state(
   struct panvk_device *device, void *cmdbuf, VkBuffer buffer, uint64_t offset,
   uint32_t stride, uint32_t action_offset, uint32_t max_count,
   VkBuffer count_buffer, uint64_t count_offset,
   const struct panvk_d3d12_istat_desc *desc);

/* 整张清除一张颜色图像。
 *
 * 用途：D3D12 纹理 UAV 清除里不带矩形的那一支落到这里：清除值由前端按视图
 *       格式换成 VkClearColorValue（整数格式放整数分量，浮点与规格化格式放
 *       浮点分量），本入口原样交给 CmdClearColorImage。带矩形的清除走通道内
 *       清附件，不经本入口。
 * 调用条件：device、cmdbuf、image 与 color 非空；这张命令缓冲正在录制；
 *       range_count 非 0 且 ranges 非空；layout 是 VK_IMAGE_LAYOUT_GENERAL
 *       （本节图像布局只有这一种）；每个范围的 aspectMask 只有颜色一位（多
 *       平面格式一次清一个平面）。
 * 返回：成功时 VK_SUCCESS；参数为空、取值为 0、layout 不是 GENERAL 或某个
 *       范围的 aspectMask 不是颜色一位时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；color 与 ranges 只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_clear_color_image(
   struct panvk_device *device, void *cmdbuf, VkImage image,
   VkImageLayout layout, const VkClearColorValue *color, uint32_t range_count,
   const VkImageSubresourceRange *ranges);

/* 绑四个变换反馈缓冲。
 *
 * 用途：D3D12 的 SOSetTargets 落到这里：四个槽一次绑。没有绑定的槽传
 *       VK_NULL_HANDLE，本入口换成内部设备的一块 16 字节缓冲、偏移 0、大小 0：
 *       Vulkan 要求每个句柄有效，大小 0 让 PanVK 把这一路当"不捕获"。
 * 调用条件：device、cmdbuf、buffers、offsets 与 sizes 非空；这张命令缓冲正在
 *       录制；内部逻辑设备启用了 transformFeedback；变换反馈在这张命令缓冲上
 *       没有活动（Vulkan 的规定，由调用方记账，本入口不核对）。
 * 返回：成功时 VK_SUCCESS；参数为空或能力没有启用时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；三个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_bind_xfb_buffers(struct panvk_device *device,
                                          void *cmdbuf,
                                          const VkBuffer buffers[4],
                                          const uint64_t offsets[4],
                                          const uint64_t sizes[4]);

/* 开始一次变换反馈。
 *
 * 用途：绘制准备在绑好流输出缓冲之后调到这里。四个计数缓冲一次给全，没给的槽传
 *       VK_NULL_HANDLE：这一路从 0 字节开始计数（Vulkan 的约定，计数由 GPU 在
 *       偏移槽上推进）。
 * 调用条件：device、cmdbuf 与 counters 非空；这张命令缓冲正在录制；内部逻辑设备
 *       启用了 transformFeedback；counter_offsets 非空时每项是 4 的倍数，为空时
 *       每项按 0 算。
 * 返回：成功时 VK_SUCCESS；参数为空、能力没有启用或某个非空偏移不是 4 的倍数时
 *       写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；两个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_begin_xfb(struct panvk_device *device, void *cmdbuf,
                                   const VkBuffer counters[4],
                                   const uint64_t counter_offsets[4]);

/* 结束一次变换反馈。
 *
 * 用途：换管线状态之前、`SOSetTargets` 时与渲染通道将关时调到这里，把四个流的
 *       偏移槽写回给了的计数缓冲（没给的槽不写回）。
 * 调用条件：与开始入口相同。
 * 返回：成功时 VK_SUCCESS；参数为空、能力没有启用或某个非空偏移不是 4 的倍数时
 *       写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；两个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_end_xfb(struct panvk_device *device, void *cmdbuf,
                                 const VkBuffer counters[4],
                                 const uint64_t counter_offsets[4]);

/* 取内部设备的 16 字节空缓冲：变换反馈的绑定入口把没有绑定的槽换成它。
 *
 * 用途：vkCmdBindTransformFeedbackBuffersEXT 要求每个句柄有效，而 D3D12 的空槽
 *       没有缓冲。这块缓冲随内部逻辑设备建拆（建设备时建、拆设备时拆）；绑定
 *       入口按偏移 0、大小 0 绑它，PanVK 一侧按"不捕获"处理。
 * 调用条件：逻辑设备已建好。
 * 返回：建好的那块缓冲；设备为空或建设备时没有建出这块缓冲时为 VK_NULL_HANDLE。
 * 所有权：不改所有权；句柄随设备销毁失效。 */
VkBuffer
panvk_d3d12_internal_xfb_null_buffer(struct panvk_device *device);

#endif /* PANVK_D3D12_API_DRAW_H */
