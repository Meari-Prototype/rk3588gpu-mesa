/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-DRAW、D12-RT
 *
 * D3D12 渲染通道、图形状态、绘制、纹理清除与纹理拷贝在 PanVK 一侧的录制：
 * 动态渲染的开始与结束、通道内按矩形的附件清除、整张的颜色图像清除、图形各段
 * 状态交给命令缓冲（不建 VkPipeline）、输入
 * 装配与动态状态、改写顶点属性的格式、非索引与带索引绘制、间接绘制、单测读回
 * （panvk_d3d12.h 的"绘制"一节）。D3D12 没有渲染通道：通道的起止、附件与加载存储由 D3D12 前端
 * 推断（模块文档 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/），本文件照收调用方
 * 换算好的 VkRenderingInfo 录进命令缓冲，不建 VkRenderPass 与 VkFramebuffer。
 *
 * 整张清除一项照收调用方换算好的 VkClearColorValue 与子资源范围，经分发表录
 * CmdClearColorImage：清除值的换算在前端（整数格式先把四个 32 位值按视图
 * 格式的通道位宽截断，再按图像格式解码成 VkClearColorValue；D3D12 的 UAV
 * 清除没有格式转换），本文件只核布局是 GENERAL 与每个范围的 aspect 一位。
 * 带矩形的清除照旧走动态渲染的通道，不经这一项。
 *
 * 纹理拷贝三项照收调用方换算好的 VkBufferImageCopy2 与 VkImageCopy2 区域，
 * 经分发表录 CmdCopyImageToBuffer2、CmdCopyBufferToImage2 与 CmdCopyImage2：
 * 区域不合并、不拆分（D3D12 的足迹换算与按行拆段在前端，模块文档
 * rk3588gpu-win/docs/d3d12/draw/texture-copy/），本文件只核对象与区域数组非空、布局是
 * VK_IMAGE_LAYOUT_GENERAL、每个子资源的 aspect 一位且层数非 0。
 *
 * 解析一项照收调用方换算好的 VkImageResolve2 区域与 VkResolveImageModeInfoKHR，
 * 经分发表录 CmdResolveImage2；另核源多采样、目的单采样、方式取值与
 * "整数格式不取平均"（vk_meta 的平均只对浮点，发布构建里不拦）。
 *
 * 设状态的写法照 Vulkan 运行时建图形管线的那条路（vk_pipeline.c 的
 * vk_graphics_pipeline_create）：vk_graphics_pipeline_state_fill 把
 * VkGraphicsPipelineCreateInfo 填进管线状态，挂好顶点输入与采样位置两块
 * 存储后 vk_dynamic_graphics_state_fill 折成动态状态，再经
 * shader_ops->cmd_set_dynamic_graphics_state 交给命令缓冲。绑图形两段的
 * 入口在 panvk_d3d12_draw_shader.c（要读 struct panvk_shader 的布局，本文件
 * 不定义 PAN_ARCH 编不了 panvk_shader.h）。
 *
 * 输入装配与动态状态各入口是换算后的直接录制。分工：取值的换算与合法化在
 * D3D12 前端（按 vkd3d-proton 的写法：视口的 Y 翻转与零宽、裁剪框的负坐标
 * 钳到 0 并缩短宽高、裁剪框个数取视口个数并钳到视口与渲染区域之内、索引
 * 格式只交 16 位与 32 位、0 大小的索引缓冲解除绑定；模块文档
 * rk3588gpu-win/docs/d3d12/draw/draws/ 与 rk3588gpu-win/docs/d3d12/draw/dynamic-state/），换算结果天然
 * 合法。本文件的入口只核会造成主机内存越界的几条：对象与数组的空指针、个数
 * 为 0、运行时动态状态数组（MESA_VK_MAX_VIEWPORTS、MESA_VK_MAX_SCISSORS）与
 * 顶点绑定（maxVertexInputBindings）的容量、拓扑枚举的范围（表外的值按下标
 * 读出无关的状态），其余照收调用方换算好的取值，不另做 Vulkan 取值有效性
 * 的核对。改写属性格式一项是例外：它按位置号改写命令缓冲里现有顶点输入的
 * 属性槽，位置号必须落在当前顶点输入的有效掩码里才不碰无关的槽，因此多核
 * 这一条与格式非空（panvk_d3d12.h 该入口的调用条件）。
 *
 * 声明、调用规则与所有权在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/）。本文件只被 D3D12 驱动编译
 * （src/panfrost/d3d12/meson.build 的一份静态库），Vulkan 驱动那一档的编译
 * 单元与产物不因本文件改变。
 *
 * 变换反馈三项（绑四个缓冲、开始与结束）是 D3D12 流输出在命令缓冲上的录制：绑定
 * 入口把没有绑定的槽换成内部设备的空槽缓冲（Vulkan 要求每个句柄有效，大小 0 表示
 * 这一路不捕获）；开始与结束把四个流的计数缓冲与偏移槽互拷（次数与次序在 PanVK
 * 一侧）。计数偏移的对齐在这里核对，其余取值由调用方保证。
 */

#include <string.h>

#include "util/u_atomic.h"

#include "vk_command_buffer.h"
#include "vk_common_entrypoints.h"
#include "vk_format.h"
#include "vk_image.h"
#include "vk_limits.h"
#include "vk_log.h"
#include "vk_shader.h"
#include "vk_util.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_macros.h"

#ifdef PAN_WDDM

/* 每项是一个只写第一次的原因，之后只计数：同一原因重复出现时日志不被同样的
 * 行占满。计数走原子加：录制中的命令列表可能从多个线程调到这里。 */
enum panvk_d3d12_draw_log_reason {
   PANVK_D3D12_DRAW_LOG_BEGIN_PARAMS = 0,
   PANVK_D3D12_DRAW_LOG_BEGIN_EXTENT,
   PANVK_D3D12_DRAW_LOG_BEGIN_RENDERPASS,
   PANVK_D3D12_DRAW_LOG_BEGIN_VIEWMASK,
   PANVK_D3D12_DRAW_LOG_END_PARAMS,
   PANVK_D3D12_DRAW_LOG_CLEAR_PARAMS,
   PANVK_D3D12_DRAW_LOG_CLEAR_IMAGE_PARAMS,
   PANVK_D3D12_DRAW_LOG_CLEAR_IMAGE_LAYOUT,
   PANVK_D3D12_DRAW_LOG_CLEAR_IMAGE_ASPECT,
   PANVK_D3D12_DRAW_LOG_SET_PARAMS,
   PANVK_D3D12_DRAW_LOG_SET_RENDERPASS,
   PANVK_D3D12_DRAW_LOG_SET_DYNAMIC,
   PANVK_D3D12_DRAW_LOG_SET_STAGES,
   PANVK_D3D12_DRAW_LOG_SET_FILL,
   PANVK_D3D12_DRAW_LOG_STATE_TEST_PARAMS,
   PANVK_D3D12_DRAW_LOG_BIND_VB_PARAMS,
   PANVK_D3D12_DRAW_LOG_BIND_VB_RANGE,
   PANVK_D3D12_DRAW_LOG_VAF_PARAMS,
   PANVK_D3D12_DRAW_LOG_VAF_VALUE,
   PANVK_D3D12_DRAW_LOG_BIND_IB_PARAMS,
   PANVK_D3D12_DRAW_LOG_TOPO_PARAMS,
   PANVK_D3D12_DRAW_LOG_TOPO_VALUE,
   PANVK_D3D12_DRAW_LOG_PATCH_PARAMS,
   PANVK_D3D12_DRAW_LOG_PATCH_VALUE,
   PANVK_D3D12_DRAW_LOG_SET_TESS_STAGES,
   PANVK_D3D12_DRAW_LOG_VP_PARAMS,
   PANVK_D3D12_DRAW_LOG_VP_CAPACITY,
   PANVK_D3D12_DRAW_LOG_SC_PARAMS,
   PANVK_D3D12_DRAW_LOG_SC_CAPACITY,
   PANVK_D3D12_DRAW_LOG_BLEND_PARAMS,
   PANVK_D3D12_DRAW_LOG_DEPTH_BOUNDS_PARAMS,
   PANVK_D3D12_DRAW_LOG_STREF_PARAMS,
   PANVK_D3D12_DRAW_LOG_DSW_PARAMS,
   PANVK_D3D12_DRAW_LOG_DEPTH_BIAS_PARAMS,
   PANVK_D3D12_DRAW_LOG_DEPTH_BIAS_CLAMP,
   PANVK_D3D12_DRAW_LOG_DRAW_PARAMS,
   PANVK_D3D12_DRAW_LOG_DRAWI_PARAMS,
   PANVK_D3D12_DRAW_LOG_INDIRECT_PARAMS,
   PANVK_D3D12_DRAW_LOG_INDIRECT_BUFFER,
   PANVK_D3D12_DRAW_LOG_INDIRECT_MULTI,
   PANVK_D3D12_DRAW_LOG_INDIRECT_COUNT_FEATURE,
   PANVK_D3D12_DRAW_LOG_INDIRECT_OFFSET,
   PANVK_D3D12_DRAW_LOG_INDIRECT_COUNT_OFFSET,
   PANVK_D3D12_DRAW_LOG_INDIRECT_STRIDE_ALIGN,
   PANVK_D3D12_DRAW_LOG_INDIRECT_STRIDE_SIZE,
   PANVK_D3D12_DRAW_LOG_MESH_PARAMS,
   PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_PARAMS,
   PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_BUFFER,
   PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_MULTI,
   PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_COUNT_FEATURE,
   PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_OFFSET,
   PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_COUNT_OFFSET,
   PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_STRIDE_ALIGN,
   PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_STRIDE_SIZE,
   PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_PARAMS,
   PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_HANDLES,
   PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_LAYOUT,
   PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_REGIONS,
   PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_REGION_VALUES,
   PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_PARAMS,
   PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_HANDLES,
   PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_LAYOUT,
   PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_REGIONS,
   PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_REGION_VALUES,
   PANVK_D3D12_DRAW_LOG_COPY_IMAGE_PARAMS,
   PANVK_D3D12_DRAW_LOG_COPY_IMAGE_HANDLES,
   PANVK_D3D12_DRAW_LOG_COPY_IMAGE_LAYOUT,
   PANVK_D3D12_DRAW_LOG_COPY_IMAGE_REGIONS,
   PANVK_D3D12_DRAW_LOG_COPY_IMAGE_REGION_VALUES,
   PANVK_D3D12_DRAW_LOG_RESOLVE_PARAMS,
   PANVK_D3D12_DRAW_LOG_RESOLVE_HANDLES,
   PANVK_D3D12_DRAW_LOG_RESOLVE_LAYOUT,
   PANVK_D3D12_DRAW_LOG_RESOLVE_REGIONS,
   PANVK_D3D12_DRAW_LOG_RESOLVE_VALUES,
   PANVK_D3D12_DRAW_LOG_XFB_BIND_PARAMS,
   PANVK_D3D12_DRAW_LOG_XFB_BIND_FEATURE,
   PANVK_D3D12_DRAW_LOG_XFB_BIND_OBJECTS,
   PANVK_D3D12_DRAW_LOG_XFB_BEGIN_PARAMS,
   PANVK_D3D12_DRAW_LOG_XFB_BEGIN_FEATURE,
   PANVK_D3D12_DRAW_LOG_XFB_BEGIN_OFFSET,
   PANVK_D3D12_DRAW_LOG_XFB_END_PARAMS,
   PANVK_D3D12_DRAW_LOG_XFB_END_FEATURE,
   PANVK_D3D12_DRAW_LOG_XFB_END_OFFSET,
   PANVK_D3D12_DRAW_LOG_COUNT,
};

static uint32_t panvk_d3d12_draw_log_counts[PANVK_D3D12_DRAW_LOG_COUNT];

static uint32_t
panvk_d3d12_draw_log_once(enum panvk_d3d12_draw_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_draw_log_counts[reason]) == 1;
}

/* D3D12 的渲染目标槽位是 8 个（OMSetRenderTargets 的上限）。 */
#define PANVK_D3D12_MAX_COLOR_ATTACHMENTS 8

/* 变换反馈的槽位是 4 个：Vulkan 的 VkPhysicalDeviceTransformFeedbackPropertiesEXT
 * 要求 maxTransformFeedbackBuffers 不小于 4，D3D12 的流输出缓冲槽也是 4 个。 */
#define PANVK_D3D12_XFB_SLOTS 4

VkResult
panvk_d3d12_internal_cmd_begin_rendering(struct panvk_device *device,
                                         void *cmdbuf,
                                         const VkRenderingInfo *info)
{
   if (device == NULL || cmdbuf == NULL || info == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_BEGIN_PARAMS))
         mesa_loge("panvk_d3d12: begin rendering rejected: logical device is "
                   "%s, command buffer is %s, rendering info is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 个数非 0 而颜色附件数组为空的组合 Vulkan 判无效，在这里拦下并写原因，
    * 不交给分发表；个数 0 配空数组是合法的"没有颜色附件"，深度与模板的
    * NULL 同样是合法的无附件，都不核。 */
   if (info->renderArea.extent.width == 0 ||
       info->renderArea.extent.height == 0 || info->layerCount == 0 ||
       info->colorAttachmentCount > PANVK_D3D12_MAX_COLOR_ATTACHMENTS ||
       (info->colorAttachmentCount > 0 &&
        info->pColorAttachments == NULL)) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_BEGIN_EXTENT))
         mesa_loge("panvk_d3d12: begin rendering rejected: render area %ux%u, "
                   "layers %u, color attachments %u, color attachment array "
                   "is %s; the render area has to be non-empty, the layer "
                   "count at least 1, at most 8 color attachments and a "
                   "non-empty color attachment array when the count is "
                   "non-zero",
                   info->renderArea.extent.width,
                   info->renderArea.extent.height, info->layerCount,
                   info->colorAttachmentCount,
                   info->pColorAttachments == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* contents 一类 renderPass 语义的标志不出现：D3D12 没有渲染通道，也不挂起或
    * 恢复通道（Bundle 的录制与执行由调用方自己记账）。 */
   if (info->flags != 0) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_BEGIN_RENDERPASS))
         mesa_loge("panvk_d3d12: begin rendering rejected: flags 0x%x; the "
                   "render-pass contents flags are not used",
                   info->flags);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 视图掩码非 0 是多视图通道（视图实例化）：要求内部逻辑设备启用了
    * multiview，且最高位小于物理设备的 maxMultiviewViewCount
    * （VUID-VkRenderingInfo-viewMask-06128）。掩码为 1 而 max 为 0 时
    * 1 << max 在 32 位里回绕，先按 max 不小于 32 分开判。 */
   if (info->viewMask != 0) {
      const uint32_t max_views =
         device->vk.physical->properties.maxMultiviewViewCount;
      const bool mask_ok =
         device->vk.enabled_features.multiview &&
         (max_views >= 32 || info->viewMask < (1u << max_views));

      if (!mask_ok) {
         if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_BEGIN_VIEWMASK))
            mesa_loge("panvk_d3d12: begin rendering rejected: view mask 0x%x, "
                      "multiview enabled %u, maxMultiviewViewCount %u; a "
                      "non-zero view mask needs the multiview feature and its "
                      "highest bit below the device limit",
                      info->viewMask,
                      (unsigned)device->vk.enabled_features.multiview,
                      max_views);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   device->vk.dispatch_table.CmdBeginRendering((VkCommandBuffer)cmdbuf, info);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_end_rendering(struct panvk_device *device,
                                       void *cmdbuf)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_END_PARAMS))
         mesa_loge("panvk_d3d12: end rendering rejected: logical device is %s, "
                   "command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdEndRendering((VkCommandBuffer)cmdbuf);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_clear_attachments(struct panvk_device *device,
                                           void *cmdbuf, uint32_t count,
                                           const VkClearAttachment *attachments,
                                           uint32_t rect_count,
                                           const VkClearRect *rects)
{
   if (device == NULL || cmdbuf == NULL || count == 0 ||
       attachments == NULL || rect_count == 0 || rects == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_CLEAR_PARAMS))
         mesa_loge("panvk_d3d12: clear attachments rejected: logical device "
                   "is %s, command buffer is %s, %u attachment(s), attachment "
                   "array is %s, %u rect(s), rect array is %s; the call needs "
                   "non-null objects and non-zero counts",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid", count,
                   attachments == NULL ? "NULL" : "valid", rect_count,
                   rects == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdClearAttachments((VkCommandBuffer)cmdbuf,
                                                 count, attachments,
                                                 rect_count, rects);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_clear_color_image(
   struct panvk_device *device, void *cmdbuf, VkImage image,
   VkImageLayout layout, const VkClearColorValue *color, uint32_t range_count,
   const VkImageSubresourceRange *ranges)
{
   if (device == NULL || cmdbuf == NULL || image == VK_NULL_HANDLE ||
       color == NULL || range_count == 0 || ranges == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_CLEAR_IMAGE_PARAMS))
         mesa_loge("panvk_d3d12: clear color image rejected: logical device is "
                   "%s, command buffer is %s, image is %s, clear value is %s, "
                   "%u range(s), range array is %s; the call needs non-null "
                   "objects and a non-zero range count",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   image == VK_NULL_HANDLE ? "VK_NULL_HANDLE" : "valid",
                   color == NULL ? "NULL" : "valid", range_count,
                   ranges == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 本节图像布局只有 GENERAL：D3D12 与 PanVK 都不按布局做转换，别的取值
    * 到 vk_meta 的清除里会按另一种布局开通道。 */
   if (layout != VK_IMAGE_LAYOUT_GENERAL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_CLEAR_IMAGE_LAYOUT))
         mesa_loge("panvk_d3d12: clear color image rejected: image layout %d; "
                   "the front end passes VK_IMAGE_LAYOUT_GENERAL (%d), and the "
                   "clear opens its channel with that layout",
                   (int)layout, (int)VK_IMAGE_LAYOUT_GENERAL);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 颜色图像只清颜色一面：aspect 多于一位或不是颜色一位的范围到分发表就是
    * 无效的范围。 */
   for (uint32_t i = 0; i < range_count; i++) {
      if (ranges[i].aspectMask != VK_IMAGE_ASPECT_COLOR_BIT) {
         if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_CLEAR_IMAGE_ASPECT))
            mesa_loge("panvk_d3d12: clear color image rejected: range %u/%u has "
                      "aspect mask 0x%x; a color image clear takes the color "
                      "aspect only (0x%x)",
                      i, range_count, ranges[i].aspectMask,
                      VK_IMAGE_ASPECT_COLOR_BIT);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   device->vk.dispatch_table.CmdClearColorImage((VkCommandBuffer)cmdbuf, image,
                                                layout, color, range_count,
                                                ranges);
   return VK_SUCCESS;
}

/* 拷贝的图像布局只有一种：D3D12 与 PanVK 都不按布局做转换，布局只供运行时
 * 的有效性核对（panvk_d3d12.h"绘制"一节的调用规则）。 */
#define PANVK_D3D12_COPY_IMAGE_LAYOUT VK_IMAGE_LAYOUT_GENERAL

/* 缓冲与图像之间的拷贝区域核对：aspectMask 只有一位是 Vulkan 对拷贝区域的
 * 取值要求（多平面格式一次拷一个平面），层数为 0 的区域没有意义。返回第一处
 * 不合法的区域下标，全部合法时回 count。 */
static uint32_t
panvk_d3d12_draw_bad_buffer_region(uint32_t count,
                                   const VkBufferImageCopy2 *regions)
{
   for (uint32_t i = 0; i < count; i++) {
      uint32_t aspects = regions[i].imageSubresource.aspectMask;

      if (regions[i].imageSubresource.layerCount == 0 || aspects == 0 ||
          (aspects & (aspects - 1)) != 0)
         return i;
   }
   return count;
}

/* 图像之间的拷贝区域核对：两端的子资源各按上一条核对。 */
static uint32_t
panvk_d3d12_draw_bad_image_region(uint32_t count, const VkImageCopy2 *regions)
{
   for (uint32_t i = 0; i < count; i++) {
      if (!panvk_d3d12_subresource_layers_ok(&regions[i].srcSubresource) ||
          !panvk_d3d12_subresource_layers_ok(&regions[i].dstSubresource))
         return i;
   }
   return count;
}

VkResult
panvk_d3d12_internal_cmd_copy_image_to_buffer(
   struct panvk_device *device, void *cmdbuf,
   const VkCopyImageToBufferInfo2 *info)
{
   if (device == NULL || cmdbuf == NULL || info == NULL) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_PARAMS))
         mesa_loge("panvk_d3d12: copy image to buffer rejected: logical device "
                   "is %s, command buffer is %s, copy info is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->srcImage == VK_NULL_HANDLE || info->dstBuffer == VK_NULL_HANDLE) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_HANDLES))
         mesa_loge("panvk_d3d12: copy image to buffer rejected: source image "
                   "is 0x%" PRIx64 ", destination buffer is 0x%" PRIx64,
                   (uint64_t)info->srcImage, (uint64_t)info->dstBuffer);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->srcImageLayout != PANVK_D3D12_COPY_IMAGE_LAYOUT) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_LAYOUT))
         mesa_loge("panvk_d3d12: copy image to buffer rejected: source image "
                   "layout is %d, the layout has to be %d "
                   "(VK_IMAGE_LAYOUT_GENERAL)",
                   (int)info->srcImageLayout,
                   (int)PANVK_D3D12_COPY_IMAGE_LAYOUT);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->regionCount == 0 || info->pRegions == NULL) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_REGIONS))
         mesa_loge("panvk_d3d12: copy image to buffer rejected: %u region(s), "
                   "region array is %s; the call needs at least one region",
                   info->regionCount,
                   info->pRegions == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   {
      uint32_t bad = panvk_d3d12_draw_bad_buffer_region(info->regionCount,
                                                        info->pRegions);

      if (bad < info->regionCount) {
         if (panvk_d3d12_draw_log_once(
                PANVK_D3D12_DRAW_LOG_COPY_TO_BUFFER_REGION_VALUES))
            mesa_loge("panvk_d3d12: copy image to buffer rejected: region %u "
                      "has aspect mask 0x%x and layer count %u; every region "
                      "needs exactly one aspect bit and a non-zero layer count",
                      bad, info->pRegions[bad].imageSubresource.aspectMask,
                      info->pRegions[bad].imageSubresource.layerCount);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   device->vk.dispatch_table.CmdCopyImageToBuffer2((VkCommandBuffer)cmdbuf,
                                                   info);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_copy_buffer_to_image(
   struct panvk_device *device, void *cmdbuf,
   const VkCopyBufferToImageInfo2 *info)
{
   if (device == NULL || cmdbuf == NULL || info == NULL) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_PARAMS))
         mesa_loge("panvk_d3d12: copy buffer to image rejected: logical device "
                   "is %s, command buffer is %s, copy info is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->srcBuffer == VK_NULL_HANDLE || info->dstImage == VK_NULL_HANDLE) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_HANDLES))
         mesa_loge("panvk_d3d12: copy buffer to image rejected: source buffer "
                   "is 0x%" PRIx64 ", destination image is 0x%" PRIx64,
                   (uint64_t)info->srcBuffer, (uint64_t)info->dstImage);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->dstImageLayout != PANVK_D3D12_COPY_IMAGE_LAYOUT) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_LAYOUT))
         mesa_loge("panvk_d3d12: copy buffer to image rejected: destination "
                   "image layout is %d, the layout has to be %d "
                   "(VK_IMAGE_LAYOUT_GENERAL)",
                   (int)info->dstImageLayout,
                   (int)PANVK_D3D12_COPY_IMAGE_LAYOUT);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->regionCount == 0 || info->pRegions == NULL) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_REGIONS))
         mesa_loge("panvk_d3d12: copy buffer to image rejected: %u region(s), "
                   "region array is %s; the call needs at least one region",
                   info->regionCount,
                   info->pRegions == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   {
      uint32_t bad = panvk_d3d12_draw_bad_buffer_region(info->regionCount,
                                                        info->pRegions);

      if (bad < info->regionCount) {
         if (panvk_d3d12_draw_log_once(
                PANVK_D3D12_DRAW_LOG_COPY_TO_IMAGE_REGION_VALUES))
            mesa_loge("panvk_d3d12: copy buffer to image rejected: region %u "
                      "has aspect mask 0x%x and layer count %u; every region "
                      "needs exactly one aspect bit and a non-zero layer count",
                      bad, info->pRegions[bad].imageSubresource.aspectMask,
                      info->pRegions[bad].imageSubresource.layerCount);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   device->vk.dispatch_table.CmdCopyBufferToImage2((VkCommandBuffer)cmdbuf,
                                                   info);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_copy_image(struct panvk_device *device, void *cmdbuf,
                                    const VkCopyImageInfo2 *info)
{
   if (device == NULL || cmdbuf == NULL || info == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_COPY_IMAGE_PARAMS))
         mesa_loge("panvk_d3d12: copy image rejected: logical device is %s, "
                   "command buffer is %s, copy info is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->srcImage == VK_NULL_HANDLE || info->dstImage == VK_NULL_HANDLE) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_COPY_IMAGE_HANDLES))
         mesa_loge("panvk_d3d12: copy image rejected: source image is "
                   "0x%" PRIx64 ", destination image is 0x%" PRIx64,
                   (uint64_t)info->srcImage, (uint64_t)info->dstImage);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->srcImageLayout != PANVK_D3D12_COPY_IMAGE_LAYOUT ||
       info->dstImageLayout != PANVK_D3D12_COPY_IMAGE_LAYOUT) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_COPY_IMAGE_LAYOUT))
         mesa_loge("panvk_d3d12: copy image rejected: source image layout is "
                   "%d, destination image layout is %d, both layouts have to "
                   "be %d (VK_IMAGE_LAYOUT_GENERAL)",
                   (int)info->srcImageLayout, (int)info->dstImageLayout,
                   (int)PANVK_D3D12_COPY_IMAGE_LAYOUT);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->regionCount == 0 || info->pRegions == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_COPY_IMAGE_REGIONS))
         mesa_loge("panvk_d3d12: copy image rejected: %u region(s), region "
                   "array is %s; the call needs at least one region",
                   info->regionCount,
                   info->pRegions == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   {
      uint32_t bad = panvk_d3d12_draw_bad_image_region(info->regionCount,
                                                       info->pRegions);

      if (bad < info->regionCount) {
         if (panvk_d3d12_draw_log_once(
                PANVK_D3D12_DRAW_LOG_COPY_IMAGE_REGION_VALUES))
            mesa_loge("panvk_d3d12: copy image rejected: region %u has source "
                      "aspect mask 0x%x with layer count %u and destination "
                      "aspect mask 0x%x with layer count %u; every subresource "
                      "needs exactly one aspect bit and a non-zero layer count",
                      bad, info->pRegions[bad].srcSubresource.aspectMask,
                      info->pRegions[bad].srcSubresource.layerCount,
                      info->pRegions[bad].dstSubresource.aspectMask,
                      info->pRegions[bad].dstSubresource.layerCount);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   device->vk.dispatch_table.CmdCopyImage2((VkCommandBuffer)cmdbuf, info);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_resolve_image(struct panvk_device *device,
                                       void *cmdbuf,
                                       const VkResolveImageInfo2 *info)
{
   if (device == NULL || cmdbuf == NULL || info == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_RESOLVE_PARAMS))
         mesa_loge("panvk_d3d12: resolve image rejected: logical device is "
                   "%s, command buffer is %s, resolve info is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->srcImage == VK_NULL_HANDLE || info->dstImage == VK_NULL_HANDLE) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_RESOLVE_HANDLES))
         mesa_loge("panvk_d3d12: resolve image rejected: source image is "
                   "0x%" PRIx64 ", destination image is 0x%" PRIx64,
                   (uint64_t)info->srcImage, (uint64_t)info->dstImage);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->srcImageLayout != PANVK_D3D12_COPY_IMAGE_LAYOUT ||
       info->dstImageLayout != PANVK_D3D12_COPY_IMAGE_LAYOUT) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_RESOLVE_LAYOUT))
         mesa_loge("panvk_d3d12: resolve image rejected: source image layout "
                   "is %d, destination image layout is %d, both layouts have "
                   "to be %d (VK_IMAGE_LAYOUT_GENERAL)",
                   (int)info->srcImageLayout, (int)info->dstImageLayout,
                   (int)PANVK_D3D12_COPY_IMAGE_LAYOUT);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (info->regionCount == 0 || info->pRegions == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_RESOLVE_REGIONS))
         mesa_loge("panvk_d3d12: resolve image rejected: %u region(s), region "
                   "array is %s; the call needs at least one region",
                   info->regionCount,
                   info->pRegions == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   {
      uint32_t bad = info->regionCount;

      for (uint32_t i = 0; i < info->regionCount; i++) {
         if (!panvk_d3d12_subresource_layers_ok(
                &info->pRegions[i].srcSubresource) ||
             !panvk_d3d12_subresource_layers_ok(
                &info->pRegions[i].dstSubresource) ||
             info->pRegions[i].srcSubresource.aspectMask !=
                info->pRegions[i].dstSubresource.aspectMask) {
            bad = i;
            break;
         }
      }

      if (bad < info->regionCount) {
         if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_RESOLVE_REGIONS))
            mesa_loge("panvk_d3d12: resolve image rejected: region %u has "
                      "source aspect mask 0x%x with layer count %u and "
                      "destination aspect mask 0x%x with layer count %u; "
                      "both ends need the same single aspect bit and a "
                      "non-zero layer count",
                      bad, info->pRegions[bad].srcSubresource.aspectMask,
                      info->pRegions[bad].srcSubresource.layerCount,
                      info->pRegions[bad].dstSubresource.aspectMask,
                      info->pRegions[bad].dstSubresource.layerCount);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   {
      VK_FROM_HANDLE(vk_image, src_image, info->srcImage);
      VK_FROM_HANDLE(vk_image, dst_image, info->dstImage);

      if (src_image->samples == VK_SAMPLE_COUNT_1_BIT ||
          dst_image->samples != VK_SAMPLE_COUNT_1_BIT) {
         if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_RESOLVE_VALUES))
            mesa_loge("panvk_d3d12: resolve image rejected: source image has "
                      "%u sample(s) and destination image has %u sample(s); "
                      "the source has to be multisampled and the destination "
                      "single-sampled",
                      (uint32_t)src_image->samples,
                      (uint32_t)dst_image->samples);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      /* 方式结构挂在 pNext 上，没有时 vk_meta 按格式取缺省方式（颜色非整数
       * 格式取平均、其余取样本 0），不用核。整条方式取值在这里核住：vk_meta
       * 的平均着色器只对浮点成立（发布构建里断言不生效），整数格式取平均
       * 会得到错的值。 */
      const VkResolveImageModeInfoKHR *mode =
         vk_find_struct_const(info->pNext, RESOLVE_IMAGE_MODE_INFO_KHR);
      bool mode_ok = mode == NULL ||
                     ((mode->resolveMode == VK_RESOLVE_MODE_SAMPLE_ZERO_BIT ||
                       mode->resolveMode == VK_RESOLVE_MODE_AVERAGE_BIT ||
                       mode->resolveMode == VK_RESOLVE_MODE_MIN_BIT ||
                       mode->resolveMode == VK_RESOLVE_MODE_MAX_BIT) &&
                      (mode->stencilResolveMode == VK_RESOLVE_MODE_NONE ||
                       mode->stencilResolveMode ==
                          VK_RESOLVE_MODE_SAMPLE_ZERO_BIT ||
                       mode->stencilResolveMode == VK_RESOLVE_MODE_MIN_BIT ||
                       mode->stencilResolveMode == VK_RESOLVE_MODE_MAX_BIT) &&
                      (mode->flags &
                       ~VK_RESOLVE_IMAGE_SKIP_TRANSFER_FUNCTION_BIT_KHR) == 0 &&
                      !(mode->resolveMode == VK_RESOLVE_MODE_AVERAGE_BIT &&
                        vk_format_is_int(src_image->format)));

      if (!mode_ok) {
         if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_RESOLVE_VALUES))
            mesa_loge("panvk_d3d12: resolve image rejected: resolve mode "
                      "0x%x, stencil resolve mode 0x%x, flags 0x%x, source "
                      "format %d; the mode has to be SAMPLE_ZERO, AVERAGE, "
                      "MIN or MAX, the stencil mode NONE, SAMPLE_ZERO, MIN "
                      "or MAX, the flags at most SKIP_TRANSFER_FUNCTION, and "
                      "an integer source cannot be averaged",
                      (uint32_t)mode->resolveMode,
                      (uint32_t)mode->stencilResolveMode, mode->flags,
                      (int)src_image->format);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   device->vk.dispatch_table.CmdResolveImage2((VkCommandBuffer)cmdbuf, info);
   return VK_SUCCESS;
}

/* 设状态入口要求的十二项动态状态：清单与原因在 panvk_d3d12.h 的
 * PANVK_D3D12_GFX_DYNAMIC_STATES，前端按同一份拼动态状态。 */
static const VkDynamicState panvk_d3d12_gfx_dynamic_states[] = {
   PANVK_D3D12_GFX_DYNAMIC_STATES
};

VkResult
panvk_d3d12_internal_cmd_set_gfx_state(struct panvk_device *device, void *cmdbuf,
                                       const VkGraphicsPipelineCreateInfo *info)
{
   VK_FROM_HANDLE(vk_command_buffer, vk_cmd, (VkCommandBuffer)cmdbuf);

   if (device == NULL || vk_cmd == NULL || info == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_SET_PARAMS))
         mesa_loge("panvk_d3d12: set gfx state rejected: logical device is "
                   "%s, command buffer is %s, pipeline create info is %s",
                   device == NULL ? "NULL" : "valid",
                   vk_cmd == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* renderPass 一类的字段不出现：状态经 VkPipelineRenderingCreateInfo 进
    * 渲染通道状态（D3D12 没有渲染通道，渲染目标格式随 OMSetRenderTargets
    * 任意变化，不为它建 VkRenderPass）。 */
   if (info->renderPass != VK_NULL_HANDLE ||
       vk_find_struct_const(info->pNext,
                            PIPELINE_RENDERING_CREATE_INFO) == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_SET_RENDERPASS))
         mesa_loge("panvk_d3d12: set gfx state rejected: renderPass is %s, "
                   "the pNext chain %s VkPipelineRenderingCreateInfo; a "
                   "graphics state hands its render targets in via "
                   "VkPipelineRenderingCreateInfo and leaves renderPass "
                   "empty",
                   info->renderPass != VK_NULL_HANDLE ? "set" : "NULL",
                   vk_find_struct_const(info->pNext,
                                        PIPELINE_RENDERING_CREATE_INFO) != NULL
                      ? "has"
                      : "is missing");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 基础十二项必须都在。打开 D3D12 深度范围时可以且只能再列 DEPTH_BOUNDS；
    * 十三项由基础十二项加这一项组成，重复或其他额外项都会在这里拒绝。 */
   const uint32_t dynamic_count = info->pDynamicState != NULL
                                     ? info->pDynamicState->dynamicStateCount
                                     : 0;
   bool dynamic_ok = info->pDynamicState != NULL &&
                     (dynamic_count == ARRAY_SIZE(panvk_d3d12_gfx_dynamic_states) ||
                      dynamic_count ==
                         ARRAY_SIZE(panvk_d3d12_gfx_dynamic_states) + 1) &&
                     info->pDynamicState->pDynamicStates != NULL;
   for (uint32_t i = 0; dynamic_ok && i < ARRAY_SIZE(panvk_d3d12_gfx_dynamic_states);
        i++) {
      bool found = false;
      for (uint32_t j = 0; j < dynamic_count; j++) {
         if (info->pDynamicState->pDynamicStates[j] ==
             panvk_d3d12_gfx_dynamic_states[i]) {
            found = true;
            break;
         }
      }
      dynamic_ok = found;
   }
   if (dynamic_ok && dynamic_count ==
                        ARRAY_SIZE(panvk_d3d12_gfx_dynamic_states) + 1) {
      bool found = false;
      for (uint32_t j = 0; j < dynamic_count; j++)
         found |= info->pDynamicState->pDynamicStates[j] ==
                  VK_DYNAMIC_STATE_DEPTH_BOUNDS;
      dynamic_ok = found;
   }
   if (!dynamic_ok) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_SET_DYNAMIC))
         mesa_loge("panvk_d3d12: set gfx state rejected: %u dynamic state(s) "
                   "listed, the dynamic state array is %s, the list has to "
                   "name the twelve base states the draw path sets per draw, "
                   "with depth bounds as the only optional thirteenth state: "
                   "viewport with count, scissor with count, blend "
                   "constants, stencil reference, primitive topology, "
                   "primitive restart enable, vertex input binding stride, "
                   "depth write enable, stencil write mask, patch "
                   "control points, depth bias and depth bias enable",
                   dynamic_count,
                   info->pDynamicState != NULL &&
                           info->pDynamicState->pDynamicStates != NULL
                      ? "valid"
                      : "NULL");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 顶点段与光栅化描述：运行时填状态时从 pStages 取阶段集（缺顶点段在
    * assert 处停下）、从 pRasterizationState 读 rasterizerDiscardEnable 判
    * 这条管线带不带片元与输出状态，两者都必须在。 */
   bool has_vertex = false;
   bool has_hull = false;
   bool has_domain = false;
   for (uint32_t i = 0; info->pStages != NULL && i < info->stageCount; i++) {
      has_vertex |= info->pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT;
      has_hull |=
         info->pStages[i].stage == VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT;
      has_domain |=
         info->pStages[i].stage == VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT;
   }
   if (!has_vertex || info->pRasterizationState == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_SET_STAGES))
         mesa_loge("panvk_d3d12: set gfx state rejected: %u stage(s), a "
                   "vertex stage is %s, rasterization state is %s; a "
                   "graphics state needs at least the vertex stage and a "
                   "rasterization description",
                   info->stageCount, has_vertex ? "present" : "missing",
                   info->pRasterizationState == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 外壳与域两段成对（细分管线）：两段都出现时 pTessellationState 必须非空
    * （patchControlPoints 在补丁控制点数是动态状态时不被读取，但结构本身要
    * 在，取域原点的缺省也经它），只出现一段或缺 pTessellationState 都拒绝。 */
   if (has_hull != has_domain ||
       (has_hull && info->pTessellationState == NULL)) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_SET_TESS_STAGES))
         mesa_loge("panvk_d3d12: set gfx state rejected: %u stage(s), a hull "
                   "stage is %s, a domain stage is %s, tessellation state is "
                   "%s; the hull and domain stages come in pairs, and a "
                   "tessellating pipeline needs VkPipelineTessellationState"
                   "CreateInfo in pTessellationState",
                   info->stageCount, has_hull ? "present" : "missing",
                   has_domain ? "present" : "missing",
                   info->pTessellationState != NULL ? "valid" : "NULL");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 管线状态与动态状态的存储都在栈上：填状态只在本调用里读它们，交出去的
    * 是折成动态状态之后的一份拷贝（vk_cmd_set_dynamic_graphics_state 写进
    * 命令缓冲自己的存储）。全状态结构与 vk_pipeline.c 建管线时的一样放栈
    * 上，合计约 5 KB。 */
   struct vk_graphics_pipeline_all_state all;
   struct vk_graphics_pipeline_state state;
   struct vk_dynamic_graphics_state dynamic;
   struct vk_vertex_input_state dynamic_vi;
   struct vk_sample_locations_state dynamic_sl;
   VkResult result;

   memset(&state, 0, sizeof(state));
   result = vk_graphics_pipeline_state_fill(&device->vk, &state, info, NULL, 0,
                                            &all, NULL,
                                            VK_SYSTEM_ALLOCATION_SCOPE_COMMAND,
                                            NULL);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_SET_FILL))
         mesa_loge("panvk_d3d12: set gfx state rejected: state fill returned "
                   "%d with the backing storage handed in, which is not "
                   "expected to fail",
                   result);
      return result;
   }

   vk_dynamic_graphics_state_init(&dynamic);
   dynamic.vi = &dynamic_vi;
   dynamic.ms.sample_locations = &dynamic_sl;
   vk_dynamic_graphics_state_fill(&dynamic, &state);

   device->vk.shader_ops->cmd_set_dynamic_graphics_state(vk_cmd, &dynamic);
   return VK_SUCCESS;
}

bool
panvk_d3d12_internal_cmd_gfx_state_for_test(struct panvk_device *device,
                                            void *cmdbuf,
                                            struct panvk_d3d12_gfx_state_info *out)
{
   VK_FROM_HANDLE(vk_command_buffer, vk_cmd, (VkCommandBuffer)cmdbuf);

   if (device == NULL || vk_cmd == NULL || out == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_STATE_TEST_PARAMS))
         mesa_loge("panvk_d3d12: gfx state read-back rejected: logical device "
                   "is %s, command buffer is %s, output is %s",
                   device == NULL ? "NULL" : "valid",
                   vk_cmd == NULL ? "NULL" : "valid",
                   out == NULL ? "NULL" : "valid");
      return false;
   }

   const struct vk_dynamic_graphics_state *dyn = &vk_cmd->dynamic_graphics_state;
   out->cull_mode = dyn->rs.cull_mode;
   out->fill_mode = dyn->rs.polygon_mode;
   out->front_face = dyn->rs.front_face;
   out->depth_test_enable = dyn->ds.depth.test_enable;
   out->depth_write_enable = dyn->ds.depth.write_enable;
   out->color_blend_enable_0 = dyn->cb.attachments[0].blend_enable;
   out->rasterization_samples = dyn->ms.rasterization_samples;
   out->viewport_count = dyn->vp.viewport_count;
   out->viewport_0 = dyn->vp.viewports[0];
   out->topology = (VkPrimitiveTopology)dyn->ia.primitive_topology;
   out->primitive_restart_enable = dyn->ia.primitive_restart_enable;
   out->stencil_write_mask_front = dyn->ds.stencil.front.write_mask;
   out->stencil_write_mask_back = dyn->ds.stencil.back.write_mask;
   out->stencil_reference_front = dyn->ds.stencil.front.reference;
   out->stencil_reference_back = dyn->ds.stencil.back.reference;
   out->depth_bias_enable = dyn->rs.depth_bias.enable;
   out->depth_bias_constant_factor = dyn->rs.depth_bias.constant_factor;
   out->depth_bias_clamp = dyn->rs.depth_bias.clamp;
   out->depth_bias_slope_factor = dyn->rs.depth_bias.slope_factor;
   out->patch_control_points = dyn->ts.patch_control_points;
   /* 动态顶点输入：属性有效掩码、按位置号下标的全部格式与偏移槽，以及按绑定号
    * 下标的全部步长（panvk_d3d12.h 的 struct panvk_d3d12_gfx_state_info）。命
    * 令缓冲建出来就把 vi 指到自己的存储（panvk_vX_cmd_buffer.c），这里不用判空。 */
   out->vi_attributes_valid = dyn->vi->attributes_valid;
   for (uint32_t i = 0; i < ARRAY_SIZE(out->vi_formats); i++) {
      out->vi_formats[i] = dyn->vi->attributes[i].format;
      out->vi_offsets[i] = dyn->vi->attributes[i].offset;
      out->vi_binding_strides[i] = dyn->vi_binding_strides[i];
   }
   return true;
}

/* 输入装配、动态状态与绘制（panvk_d3d12.h 的调用条件）。取值的换算与合法化
 * 在前端；本文件只核空指针、个数为 0、运行时动态状态数组与顶点绑定的容量
 * （文件头注释的分工）。 */

VkResult
panvk_d3d12_internal_cmd_bind_vertex_buffers(struct panvk_device *device,
                                             void *cmdbuf, uint32_t first,
                                             uint32_t count,
                                             const VkBuffer *buffers,
                                             const VkDeviceSize *offsets,
                                             const VkDeviceSize *sizes,
                                             const VkDeviceSize *strides)
{
   if (device == NULL || cmdbuf == NULL || count == 0 || buffers == NULL ||
       offsets == NULL || sizes == NULL || strides == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_BIND_VB_PARAMS))
         mesa_loge("panvk_d3d12: bind vertex buffers rejected: logical device "
                   "is %s, command buffer is %s, %u buffer(s), buffer array is "
                   "%s, offset array is %s, size array is %s, stride array is "
                   "%s; the call needs non-null objects and arrays and a "
                   "non-zero count",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid", count,
                   buffers == NULL ? "NULL" : "valid",
                   offsets == NULL ? "NULL" : "valid",
                   sizes == NULL ? "NULL" : "valid",
                   strides == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 容量：超过设备上限的绑定 PanVK 自己在绘制路径按 assert 拦（超出就是
    * 越界），在录制前拦下并写原因。上限读物理设备报告的顶点输入绑定数。
    * first 与 count 分开比：32 位相加在 first 接近上限时回绕，会把越界
    * 算成合法。 */
   const uint32_t max_bindings =
      device->vk.physical->properties.maxVertexInputBindings;
   if (count > max_bindings || first > max_bindings - count) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_BIND_VB_RANGE))
         mesa_loge("panvk_d3d12: bind vertex buffers rejected: first binding "
                   "%u plus count %u exceeds the device limit of %u vertex "
                   "input bindings",
                   first, count, max_bindings);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdBindVertexBuffers2((VkCommandBuffer)cmdbuf,
                                                   first, count, buffers,
                                                   offsets, sizes, strides);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
   struct panvk_device *device, void *cmdbuf, uint32_t location_mask,
   const VkFormat *formats, const uint32_t *offsets)
{
   VK_FROM_HANDLE(vk_command_buffer, vk_cmd, (VkCommandBuffer)cmdbuf);
   struct vk_dynamic_graphics_state *dyn;

   if (device == NULL || vk_cmd == NULL || formats == NULL || offsets == NULL ||
       location_mask == 0) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_VAF_PARAMS))
         mesa_loge("panvk_d3d12: set vertex attribute formats rejected: "
                   "logical device is %s, command buffer is %s, format array "
                   "is %s, offset array is %s, location mask 0x%x; the call "
                   "needs non-null objects, non-null format and offset arrays "
                   "and a non-zero location mask",
                   device == NULL ? "NULL" : "valid",
                   vk_cmd == NULL ? "NULL" : "valid",
                   formats == NULL ? "NULL" : "valid",
                   offsets == NULL ? "NULL" : "valid", location_mask);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   dyn = &vk_cmd->dynamic_graphics_state;

   /* 掩码里的每个位置号都必须在当前顶点输入的属性有效掩码里（设状态入口带
    * 下来的），格式不能是 VK_FORMAT_UNDEFINED。任何一项不合法都不改字段：
    * 改一半的顶点输入没有意义。原因行带位置号、格式与有效掩码。 */
   for (uint32_t a = 0; a < PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT; a++) {
      if ((location_mask & (1u << a)) == 0)
         continue;

      if ((dyn->vi->attributes_valid & (1u << a)) == 0 ||
          formats[a] == VK_FORMAT_UNDEFINED) {
         if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_VAF_VALUE))
            mesa_loge("panvk_d3d12: set vertex attribute formats rejected: "
                      "location %u, format %d, attributes valid mask 0x%x; "
                      "every location in the mask has to be a valid attribute "
                      "of the current vertex input and the format cannot be "
                      "VK_FORMAT_UNDEFINED (%d)",
                      a, (int)formats[a], dyn->vi->attributes_valid,
                      (int)VK_FORMAT_UNDEFINED);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   /* 逐个改写格式与字节偏移；绑定号与绑定步长不动。顶点输入是项数最多的一块
    * 动态状态，运行时自己的设顶点输入入口（vk_common_CmdSetVertexInputEXT）
    * 改完也是直接置置位与脏位，不走逐字段的 SET_DYN_VALUE（那个宏不出头文件）：
    * 置位让复制路径把属性当作已显式设置，脏位让 PanVK 在下一次绘制前重建顶点
    * 着色器的驱动集（csf/panvk_vX_cmd_draw.c 的 vs_driver_set_is_dirty 看顶点
    * 输入的脏位）。 */
   for (uint32_t a = 0; a < PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT; a++) {
      if ((location_mask & (1u << a)) != 0) {
         dyn->vi->attributes[a].format = formats[a];
         dyn->vi->attributes[a].offset = offsets[a];
      }
   }
   BITSET_SET(dyn->set, MESA_VK_DYNAMIC_VI);
   BITSET_SET(dyn->dirty, MESA_VK_DYNAMIC_VI);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_bind_index_buffer(struct panvk_device *device,
                                           void *cmdbuf, VkBuffer buffer,
                                           VkDeviceSize offset,
                                           VkDeviceSize size,
                                           VkIndexType index_type)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_BIND_IB_PARAMS))
         mesa_loge("panvk_d3d12: bind index buffer rejected: logical device "
                   "is %s, command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 索引类型与大小由前端换算（只交 16 位与 32 位；0 大小的视图在前端解除
    * 绑定，不交非空缓冲配 0 大小），本入口照收。 */
   device->vk.dispatch_table.CmdBindIndexBuffer2((VkCommandBuffer)cmdbuf,
                                                 buffer, offset, size,
                                                 index_type);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_topology(struct panvk_device *device, void *cmdbuf,
                                      VkPrimitiveTopology topology,
                                      VkBool32 restart_enable)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_TOPO_PARAMS))
         mesa_loge("panvk_d3d12: set topology rejected: logical device is %s, "
                   "command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 拓扑枚举：表外的值写进命令缓冲会按下标读出无关的状态，在这里拦下。
    * PATCH_LIST 是 Vulkan 枚举里的最后一个合法取值。 */
   if (topology < VK_PRIMITIVE_TOPOLOGY_POINT_LIST ||
       topology > VK_PRIMITIVE_TOPOLOGY_PATCH_LIST) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_TOPO_VALUE))
         mesa_loge("panvk_d3d12: set topology rejected: topology %d is "
                   "outside the Vulkan enum range",
                   (int)topology);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdSetPrimitiveTopology((VkCommandBuffer)cmdbuf,
                                                     topology);
   device->vk.dispatch_table.CmdSetPrimitiveRestartEnable(
      (VkCommandBuffer)cmdbuf, restart_enable);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_patch_control_points(struct panvk_device *device,
                                                  void *cmdbuf, uint32_t count)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_PATCH_PARAMS))
         mesa_loge("panvk_d3d12: set patch control points rejected: logical "
                   "device is %s, command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 补丁控制点数的范围：D3D12 的补丁拓扑是每补丁 1～32 个控制点，上限取
    * 物理设备报告的 maxTessellationPatchSize（PanVK 对 v10 报 32；细分的动态
    * 状态要把合法范围内的取值原样交给细分器）。 */
   const uint32_t max_patch_size =
      device->vk.physical->properties.maxTessellationPatchSize;
   if (count < 1 || count > max_patch_size) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_PATCH_VALUE))
         mesa_loge("panvk_d3d12: set patch control points rejected: count %u "
                   "is outside the range 1 to maxTessellationPatchSize (%u)",
                   count, max_patch_size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdSetPatchControlPointsEXT(
      (VkCommandBuffer)cmdbuf, count);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_viewports(struct panvk_device *device,
                                       void *cmdbuf, uint32_t count,
                                       const VkViewport *viewports)
{
   if (device == NULL || cmdbuf == NULL || count == 0 || viewports == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_VP_PARAMS))
         mesa_loge("panvk_d3d12: set viewports rejected: logical device is "
                   "%s, command buffer is %s, %u viewport(s), viewport array "
                   "is %s; the call needs non-null objects, a non-zero count "
                   "and a non-null array",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid", count,
                   viewports == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 容量：超出运行时动态状态数组的容量会写越界，录制前拦下。取值不核：前
    * 端按 vkd3d-proton 翻转 Y、把零宽换成 1×0，y 与 y + height 就是 D3D12
    * 的 TopLeftY 与 TopLeftY + Height，落在 viewportBoundsRange
    * （{INT16_MIN, INT16_MAX}）之内由运行时保证。 */
   if (count > MESA_VK_MAX_VIEWPORTS) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_VP_CAPACITY))
         mesa_loge("panvk_d3d12: set viewports rejected: %u viewport(s) "
                   "exceed the capacity of %u in the dynamic state",
                   count, (unsigned)MESA_VK_MAX_VIEWPORTS);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdSetViewportWithCount((VkCommandBuffer)cmdbuf,
                                                     count, viewports);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_scissors(struct panvk_device *device,
                                      void *cmdbuf, uint32_t count,
                                      const VkRect2D *scissors)
{
   if (device == NULL || cmdbuf == NULL || count == 0 || scissors == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_SC_PARAMS))
         mesa_loge("panvk_d3d12: set scissors rejected: logical device is "
                   "%s, command buffer is %s, %u scissor(s), scissor array is "
                   "%s; the call needs non-null objects, a non-zero count and "
                   "a non-null array",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid", count,
                   scissors == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 容量：超出运行时动态状态数组的容量写越界，在录制前拦下。取值不核：前
    * 端把偏移钳到 0、宽高钳到视口与渲染区域之内，结果满足
    * VUID-vkCmdSetScissorWithCount-x-03399 与 offset-03400。 */
   if (count > MESA_VK_MAX_SCISSORS) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_SC_CAPACITY))
         mesa_loge("panvk_d3d12: set scissors rejected: %u scissor(s) exceed "
                   "the capacity of %u in the dynamic state",
                   count, (unsigned)MESA_VK_MAX_SCISSORS);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdSetScissorWithCount((VkCommandBuffer)cmdbuf,
                                                    count, scissors);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_blend_constants(struct panvk_device *device,
                                             void *cmdbuf,
                                             const float blend_constants[4])
{
   if (device == NULL || cmdbuf == NULL || blend_constants == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_BLEND_PARAMS))
         mesa_loge("panvk_d3d12: set blend constants rejected: logical device "
                   "is %s, command buffer is %s, blend constants array is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   blend_constants == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdSetBlendConstants((VkCommandBuffer)cmdbuf,
                                                  blend_constants);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_depth_bounds(struct panvk_device *device,
                                          void *cmdbuf,
                                          float min_depth_bounds,
                                          float max_depth_bounds)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_DEPTH_BOUNDS_PARAMS))
         mesa_loge("panvk_d3d12: set depth bounds rejected: logical device is "
                   "%s, command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   vk_common_CmdSetDepthBounds((VkCommandBuffer)cmdbuf, min_depth_bounds,
                               max_depth_bounds);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_stencil_reference(struct panvk_device *device,
                                               void *cmdbuf,
                                               uint32_t front,
                                               uint32_t back)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_STREF_PARAMS))
         mesa_loge("panvk_d3d12: set stencil reference rejected: logical "
                   "device is %s, command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 两面相等时录一条 FRONT_AND_BACK（与只有一个参考值时逐条相同）；不等时两面
    * 各录一条。D3D12 的 OMSetStencilRef 在前端把同一个值传给两面。 */
   if (front == back) {
      device->vk.dispatch_table.CmdSetStencilReference(
         (VkCommandBuffer)cmdbuf, VK_STENCIL_FACE_FRONT_AND_BACK, front);
   } else {
      device->vk.dispatch_table.CmdSetStencilReference(
         (VkCommandBuffer)cmdbuf, VK_STENCIL_FACE_FRONT_BIT, front);
      device->vk.dispatch_table.CmdSetStencilReference(
         (VkCommandBuffer)cmdbuf, VK_STENCIL_FACE_BACK_BIT, back);
   }
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_depth_bias(struct panvk_device *device,
                                        void *cmdbuf, VkBool32 enable,
                                        float constant, float clamp,
                                        float slope)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_DEPTH_BIAS_PARAMS))
         mesa_loge("panvk_d3d12: set depth bias rejected: logical device is "
                   "%s, command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 钳位非 0 要求 depthBiasClamp 已启用（VUID-vkCmdSetDepthBias-
    * depthBiasClamp-00790）：没有启用时钳位按 0 设、其余两项照设，只写一次原因。
    * 整次拒绝会丢掉管线状态的深度偏移，而钳位只有 0 与管线状态值两种来源。 */
   if (clamp != 0.0f && !device->vk.enabled_features.depthBiasClamp) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_DEPTH_BIAS_CLAMP))
         mesa_loge("panvk_d3d12: set depth bias: depthBiasClamp %g is not "
                   "applied (device->vk.enabled_features.depthBiasClamp is 0), "
                   "the clamp is set to 0; constant %g, slope %g and enable %u "
                   "are set as given",
                   clamp, constant, slope, (unsigned)enable);
      clamp = 0.0f;
   }

   device->vk.dispatch_table.CmdSetDepthBiasEnable((VkCommandBuffer)cmdbuf,
                                                   enable);
   device->vk.dispatch_table.CmdSetDepthBias((VkCommandBuffer)cmdbuf, constant,
                                             clamp, slope);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_set_depth_stencil_write(struct panvk_device *device,
                                                 void *cmdbuf,
                                                 VkBool32 depth_write_enable,
                                                 uint32_t stencil_write_mask)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_DSW_PARAMS))
         mesa_loge("panvk_d3d12: set depth-stencil write rejected: logical "
                   "device is %s, command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 深度写入与模板写掩码都是设状态入口要求的十二项动态状态之一：静态状态不
    * 写它们，绘制路径按管线状态与只读 DSV 算出的值经本入口设进命令缓冲。
    * D3D12 只有一个模板写掩码，正反两面取同一个值。 */
   device->vk.dispatch_table.CmdSetDepthWriteEnable((VkCommandBuffer)cmdbuf,
                                                    depth_write_enable);
   device->vk.dispatch_table.CmdSetStencilWriteMask(
      (VkCommandBuffer)cmdbuf, VK_STENCIL_FACE_FRONT_AND_BACK,
      stencil_write_mask);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_draw(struct panvk_device *device, void *cmdbuf,
                              uint32_t vertex_count, uint32_t instance_count,
                              uint32_t first_vertex, uint32_t first_instance)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_DRAW_PARAMS))
         mesa_loge("panvk_d3d12: draw rejected: logical device is %s, "
                   "command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdDraw((VkCommandBuffer)cmdbuf, vertex_count,
                                     instance_count, first_vertex,
                                     first_instance);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_draw_indexed(struct panvk_device *device,
                                      void *cmdbuf, uint32_t index_count,
                                      uint32_t instance_count,
                                      uint32_t first_index,
                                      int32_t vertex_offset,
                                      uint32_t first_instance)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_DRAWI_PARAMS))
         mesa_loge("panvk_d3d12: draw indexed rejected: logical device is %s, "
                   "command buffer is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdDrawIndexed((VkCommandBuffer)cmdbuf,
                                            index_count, instance_count,
                                            first_index, vertex_offset,
                                            first_instance);
   return VK_SUCCESS;
}

/* 对象指针的日志用词：空指针与非空指针。 */
static const char *
panvk_d3d12_draw_ptr(const void *ptr)
{
   return ptr == NULL ? "NULL" : "valid";
}

/* 缓冲句柄的日志用词。32 位目标上 VkBuffer 是 uint64_t，与指针不能互相转换，
 * 因此单写一个函数，判断照 VK_NULL_HANDLE。 */
static const char *
panvk_d3d12_draw_buffer(VkBuffer buffer)
{
   return buffer == VK_NULL_HANDLE ? "NULL" : "valid";
}

VkResult
panvk_d3d12_internal_cmd_draw_indirect(
   struct panvk_device *device, void *cmdbuf, bool indexed, VkBuffer buffer,
   uint64_t offset, VkBuffer count_buffer, uint64_t count_offset,
   uint32_t max_count, uint32_t stride)
{
   const VkCommandBuffer cmdbuf_handle = (VkCommandBuffer)cmdbuf;
   const bool has_count = count_buffer != VK_NULL_HANDLE;
   const uint32_t command_size =
      indexed ? (uint32_t)sizeof(VkDrawIndexedIndirectCommand)
              : (uint32_t)sizeof(VkDrawIndirectCommand);

   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_INDIRECT_PARAMS))
         mesa_loge("panvk_d3d12: indirect draw rejected: logical device is %s, "
                   "command buffer is %s, indexed %d, max count %u, stride %u",
                   panvk_d3d12_draw_ptr(device), panvk_d3d12_draw_ptr(cmdbuf),
                   (unsigned)indexed, max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (buffer == VK_NULL_HANDLE) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_INDIRECT_BUFFER))
         mesa_loge("panvk_d3d12: indirect draw rejected: the argument buffer is "
                   "NULL (offset 0x%016" PRIx64 ", count buffer %s, count offset "
                   "0x%016" PRIx64 ", max count %u, stride %u, indexed %d); the "
                   "draw has no arguments to read",
                   offset, panvk_d3d12_draw_buffer(count_buffer), count_offset,
                   max_count, stride, (unsigned)indexed);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 条数为 0：Vulkan 的绘制条数可以为 0，入口什么也不录。 */
   if (max_count == 0)
      return VK_SUCCESS;

   /* Vulkan 的合法使用（drawing.adoc 的 vkCmdDrawIndirect 等四个入口的 Valid
    * Usage）：条数大于 1 要启用 multiDrawIndirect，带计数要启用
    * drawIndirectCount。条数上限不超过 maxDrawIndirectCount（v10 报
    * UINT32_MAX，uint32_t 的取值不会越过它）。 */
   if (max_count > 1 && !device->vk.enabled_features.multiDrawIndirect) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_INDIRECT_MULTI))
         mesa_loge("panvk_d3d12: indirect draw rejected: max count %u is above "
                   "1 and the internal logical device did not enable "
                   "multiDrawIndirect; indexed %d, stride %u, count buffer %s",
                   max_count, (unsigned)indexed, stride,
                   panvk_d3d12_draw_buffer(count_buffer));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (has_count && !device->vk.enabled_features.drawIndirectCount) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_INDIRECT_COUNT_FEATURE))
         mesa_loge("panvk_d3d12: indirect draw rejected: count buffer is given "
                   "and the internal logical device did not enable "
                   "drawIndirectCount (max count %u, count offset 0x%016" PRIx64
                   ", stride %u, indexed %d)",
                   max_count, count_offset, stride, (unsigned)indexed);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 参数缓冲的偏移按 4 字节对齐。 */
   if ((offset & 3u) != 0) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_INDIRECT_OFFSET))
         mesa_loge("panvk_d3d12: indirect draw rejected: offset 0x%016" PRIx64
                   " is not a multiple of 4; max count %u, stride %u, count "
                   "buffer %s, indexed %d",
                   offset, max_count, stride,
                   panvk_d3d12_draw_buffer(count_buffer), (unsigned)indexed);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 计数缓冲的偏移按 4 字节对齐（GPU 读一个 32 位计数）。 */
   if (has_count && (count_offset & 3u) != 0) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_INDIRECT_COUNT_OFFSET))
         mesa_loge("panvk_d3d12: indirect draw rejected: count offset 0x%016"
                   PRIx64 " is not a multiple of 4 (buffer offset 0x%016" PRIx64
                   ", max count %u, stride %u, indexed %d)",
                   count_offset, offset, max_count, stride, (unsigned)indexed);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 步长：带计数的入口无论条数都核对，不带计数的入口只在条数大于 1 时核对
    * （条数为 1 时 Vulkan 忽略步长）。两处都要求 4 的倍数且不小于一条命令的
    * 结构（VkDrawIndirectCommand 16 字节、VkDrawIndexedIndirectCommand 20 字节）。 */
   if (has_count || max_count > 1) {
      if ((stride & 3u) != 0) {
         if (panvk_d3d12_draw_log_once(
                PANVK_D3D12_DRAW_LOG_INDIRECT_STRIDE_ALIGN))
            mesa_loge("panvk_d3d12: indirect draw rejected: stride %u is not a "
                      "multiple of 4; max count %u, count buffer %s, indexed %d",
                      stride, max_count,
                      panvk_d3d12_draw_buffer(count_buffer), (unsigned)indexed);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      if (stride < command_size) {
         if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_INDIRECT_STRIDE_SIZE))
            mesa_loge("panvk_d3d12: indirect draw rejected: stride %u is smaller "
                      "than one %s command (%u bytes); max count %u, count "
                      "buffer %s, indexed %d",
                      stride, indexed ? "indexed" : "non-indexed", command_size,
                      max_count, panvk_d3d12_draw_buffer(count_buffer),
                      (unsigned)indexed);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   /* 四个入口按带不带索引、有没有计数缓冲选定。参数缓冲与计数缓冲的地址与
    * 绑定、参数缓冲的区间，以及带索引绘制要绑定的索引缓冲由调用方保证：缓冲
    * 都经内存一节建在内存对象上（用途位含 VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT），
    * 区间与索引缓冲由前端在录制之前核对。 */
   if (indexed) {
      if (has_count)
         device->vk.dispatch_table.CmdDrawIndexedIndirectCount(
            cmdbuf_handle, buffer, offset, count_buffer, count_offset, max_count,
            stride);
      else
         device->vk.dispatch_table.CmdDrawIndexedIndirect(cmdbuf_handle, buffer,
                                                          offset, max_count,
                                                          stride);
   } else {
      if (has_count)
         device->vk.dispatch_table.CmdDrawIndirectCount(
            cmdbuf_handle, buffer, offset, count_buffer, count_offset, max_count,
            stride);
      else
         device->vk.dispatch_table.CmdDrawIndirect(cmdbuf_handle, buffer, offset,
                                                   max_count, stride);
   }

   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_draw_mesh(struct panvk_device *device, void *cmdbuf,
                                   uint32_t group_count_x,
                                   uint32_t group_count_y,
                                   uint32_t group_count_z)
{
   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_MESH_PARAMS))
         mesa_loge("panvk_d3d12: mesh draw rejected: logical device is %s, "
                   "command buffer is %s, group counts (%u, %u, %u)",
                   panvk_d3d12_draw_ptr(device), panvk_d3d12_draw_ptr(cmdbuf),
                   group_count_x, group_count_y, group_count_z);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 三个组数的上限由 D3D12 前端按 DispatchMesh 的规范核对（MeshShader.md）
    * 这里原样交给网格绘制命令。 */
   device->vk.dispatch_table.CmdDrawMeshTasksEXT(
      (VkCommandBuffer)cmdbuf, group_count_x, group_count_y, group_count_z);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_draw_mesh_indirect(struct panvk_device *device,
                                            void *cmdbuf, VkBuffer buffer,
                                            uint64_t offset, uint32_t max_count,
                                            uint32_t stride)
{
   const uint32_t command_size =
      (uint32_t)sizeof(VkDrawMeshTasksIndirectCommandEXT);

   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_PARAMS))
         mesa_loge("panvk_d3d12: indirect mesh draw rejected: logical device is "
                   "%s, command buffer is %s, max count %u, stride %u",
                   panvk_d3d12_draw_ptr(device), panvk_d3d12_draw_ptr(cmdbuf),
                   max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (buffer == VK_NULL_HANDLE) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_BUFFER))
         mesa_loge("panvk_d3d12: indirect mesh draw rejected: the argument "
                   "buffer is NULL (offset 0x%016" PRIx64 ", max count %u, "
                   "stride %u); the draw has no arguments to read",
                   offset, max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 条数为 0：Vulkan 的绘制条数可以为 0，入口什么也不录。 */
   if (max_count == 0)
      return VK_SUCCESS;

   /* Vulkan 的合法使用（drawing.adoc 的 vkCmdDrawMeshTasksIndirectEXT）：
    * 条数大于 1 要启用 multiDrawIndirect；条数上限不超过 maxDrawIndirectCount
    * （v10 报 UINT32_MAX，uint32_t 的取值不会越过它）。 */
   if (max_count > 1 && !device->vk.enabled_features.multiDrawIndirect) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_MULTI))
         mesa_loge("panvk_d3d12: indirect mesh draw rejected: max count %u is "
                   "above 1 and the internal logical device did not enable "
                   "multiDrawIndirect; stride %u",
                   max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 参数缓冲的偏移按 4 字节对齐。 */
   if ((offset & 3u) != 0) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_OFFSET))
         mesa_loge("panvk_d3d12: indirect mesh draw rejected: offset 0x%016"
                   PRIx64 " is not a multiple of 4; max count %u, stride %u",
                   offset, max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 步长：条数大于 1 时才核对（条数为 1 时 Vulkan 忽略步长）。要求 4 的倍数
    * 且不小于一条 VkDrawMeshTasksIndirectCommandEXT（12 字节）。 */
   if (max_count > 1) {
      if ((stride & 3u) != 0) {
         if (panvk_d3d12_draw_log_once(
                PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_STRIDE_ALIGN))
            mesa_loge("panvk_d3d12: indirect mesh draw rejected: stride %u is "
                      "not a multiple of 4; max count %u",
                      stride, max_count);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      if (stride < command_size) {
         if (panvk_d3d12_draw_log_once(
                PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_STRIDE_SIZE))
            mesa_loge("panvk_d3d12: indirect mesh draw rejected: stride %u is "
                      "smaller than one mesh tasks command (%u bytes); max "
                      "count %u",
                      stride, command_size, max_count);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   device->vk.dispatch_table.CmdDrawMeshTasksIndirectEXT(
      (VkCommandBuffer)cmdbuf, buffer, offset, max_count, stride);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_draw_mesh_indirect_count(
   struct panvk_device *device, void *cmdbuf, VkBuffer buffer, uint64_t offset,
   VkBuffer count_buffer, uint64_t count_offset, uint32_t max_count,
   uint32_t stride)
{
   const uint32_t command_size =
      (uint32_t)sizeof(VkDrawMeshTasksIndirectCommandEXT);

   if (device == NULL || cmdbuf == NULL) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_PARAMS))
         mesa_loge("panvk_d3d12: indirect mesh draw with count rejected: "
                   "logical device is %s, command buffer is %s, max count %u, "
                   "stride %u",
                   panvk_d3d12_draw_ptr(device), panvk_d3d12_draw_ptr(cmdbuf),
                   max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (buffer == VK_NULL_HANDLE) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_BUFFER))
         mesa_loge("panvk_d3d12: indirect mesh draw with count rejected: the "
                   "argument buffer is NULL (offset 0x%016" PRIx64 ", count "
                   "buffer %s, count offset 0x%016" PRIx64 ", max count %u, "
                   "stride %u); the draw has no arguments to read",
                   offset, panvk_d3d12_draw_buffer(count_buffer), count_offset,
                   max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (count_buffer == VK_NULL_HANDLE) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_BUFFER))
         mesa_loge("panvk_d3d12: indirect mesh draw with count rejected: the "
                   "count buffer is NULL (buffer offset 0x%016" PRIx64 ", count "
                   "offset 0x%016" PRIx64 ", max count %u, stride %u); the draw "
                   "has no count to read",
                   offset, count_offset, max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 条数为 0：什么也不录。 */
   if (max_count == 0)
      return VK_SUCCESS;

   /* 带计数要启用 drawIndirectCount（drawing.adoc 的
    * vkCmdDrawMeshTasksIndirectCountEXT）。 */
   if (!device->vk.enabled_features.drawIndirectCount) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_COUNT_FEATURE))
         mesa_loge("panvk_d3d12: indirect mesh draw with count rejected: count "
                   "buffer is given and the internal logical device did not "
                   "enable drawIndirectCount (max count %u, count offset "
                   "0x%016" PRIx64 ", stride %u)",
                   max_count, count_offset, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 参数缓冲与计数缓冲的偏移都按 4 字节对齐。 */
   if ((offset & 3u) != 0) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_OFFSET))
         mesa_loge("panvk_d3d12: indirect mesh draw with count rejected: offset "
                   "0x%016" PRIx64 " is not a multiple of 4; max count %u, "
                   "stride %u",
                   offset, max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if ((count_offset & 3u) != 0) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_COUNT_OFFSET))
         mesa_loge("panvk_d3d12: indirect mesh draw with count rejected: count "
                   "offset 0x%016" PRIx64 " is not a multiple of 4 (buffer "
                   "offset 0x%016" PRIx64 ", max count %u, stride %u)",
                   count_offset, offset, max_count, stride);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 步长：这个入口无论条数都核对（Vulkan 没有"条数为 1 时忽略步长"的
    * 例外）。要求 4 的倍数且不小于一条命令的结构（12 字节）。 */
   if ((stride & 3u) != 0) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_STRIDE_ALIGN))
         mesa_loge("panvk_d3d12: indirect mesh draw with count rejected: stride "
                   "%u is not a multiple of 4; max count %u",
                   stride, max_count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (stride < command_size) {
      if (panvk_d3d12_draw_log_once(
             PANVK_D3D12_DRAW_LOG_MESH_INDIRECT_STRIDE_SIZE))
         mesa_loge("panvk_d3d12: indirect mesh draw with count rejected: stride "
                   "%u is smaller than one mesh tasks command (%u bytes); max "
                   "count %u",
                   stride, command_size, max_count);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   device->vk.dispatch_table.CmdDrawMeshTasksIndirectCountEXT(
      (VkCommandBuffer)cmdbuf, buffer, offset, count_buffer, count_offset,
      max_count, stride);
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_bind_xfb_buffers(struct panvk_device *device,
                                          void *cmdbuf,
                                          const VkBuffer buffers[4],
                                          const uint64_t offsets[4],
                                          const uint64_t sizes[4])
{
   if (device == NULL || cmdbuf == NULL || buffers == NULL || offsets == NULL ||
       sizes == NULL) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_XFB_BIND_PARAMS))
         mesa_loge("panvk_d3d12: transform feedback bind rejected: logical "
                   "device is %s, command buffer is %s, buffers %s, offsets %s, "
                   "sizes %s",
                   panvk_d3d12_draw_ptr(device), panvk_d3d12_draw_ptr(cmdbuf),
                   panvk_d3d12_draw_ptr(buffers),
                   panvk_d3d12_draw_ptr(offsets),
                   panvk_d3d12_draw_ptr(sizes));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 绑定时 Vulkan 要求 transformFeedback 已启用
    * （VUID-vkCmdBindTransformFeedbackBuffersEXT-transformFeedback-02355）。没有
    * 启用时内部设备也不建空缓冲，这里不能继续。 */
   if (!device->vk.enabled_features.transformFeedback) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_XFB_BIND_FEATURE))
         mesa_loge("panvk_d3d12: transform feedback bind rejected: the internal "
                   "logical device %p did not enable transformFeedback; buffers "
                   "%s %s %s %s",
                   (void *)device, panvk_d3d12_draw_buffer(buffers[0]),
                   panvk_d3d12_draw_buffer(buffers[1]),
                   panvk_d3d12_draw_buffer(buffers[2]),
                   panvk_d3d12_draw_buffer(buffers[3]));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 没有绑定的槽换成内部设备的空槽缓冲、偏移 0、大小 0：Vulkan 要求每个句柄
    * 有效，而 D3D12 的空槽没有缓冲；大小 0 让 PanVK 把这一路当"不捕获"，与
    * D3D11.3 规范"有声明而未绑定的缓冲按已满处理"一致。 */
   const VkBuffer null_buffer = panvk_d3d12_internal_xfb_null_buffer(device);
   VkBuffer vk_buffers[PANVK_D3D12_XFB_SLOTS];
   uint64_t vk_offsets[PANVK_D3D12_XFB_SLOTS];
   uint64_t vk_sizes[PANVK_D3D12_XFB_SLOTS];

   if (null_buffer == VK_NULL_HANDLE) {
      if (panvk_d3d12_draw_log_once(PANVK_D3D12_DRAW_LOG_XFB_BIND_OBJECTS))
         mesa_loge("panvk_d3d12: transform feedback bind rejected: the internal "
                   "logical device %p has no 16-byte null buffer for the unbound "
                   "slots; buffers %s %s %s %s, sizes 0x%" PRIx64 "/0x%" PRIx64
                   "/0x%" PRIx64 "/0x%" PRIx64,
                   (void *)device, panvk_d3d12_draw_buffer(buffers[0]),
                   panvk_d3d12_draw_buffer(buffers[1]),
                   panvk_d3d12_draw_buffer(buffers[2]),
                   panvk_d3d12_draw_buffer(buffers[3]), sizes[0], sizes[1],
                   sizes[2], sizes[3]);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   for (uint32_t i = 0; i < PANVK_D3D12_XFB_SLOTS; i++) {
      if (buffers[i] == VK_NULL_HANDLE) {
         vk_buffers[i] = null_buffer;
         vk_offsets[i] = 0;
         vk_sizes[i] = 0;
      } else {
         vk_buffers[i] = buffers[i];
         vk_offsets[i] = offsets[i];
         vk_sizes[i] = sizes[i];
      }
   }

   device->vk.dispatch_table.CmdBindTransformFeedbackBuffersEXT(
      (VkCommandBuffer)cmdbuf, 0, PANVK_D3D12_XFB_SLOTS, vk_buffers, vk_offsets,
      vk_sizes);
   return VK_SUCCESS;
}

/* 开始与结束变换反馈共用的部分：参数核对、能力核对与计数偏移的对齐。两个入口的
 * 参数与判定次序相同，只差分发表里调哪一个命令。 */
static VkResult
panvk_d3d12_cmd_xfb_counters(struct panvk_device *device, void *cmdbuf,
                             const VkBuffer counters[4],
                             const uint64_t counter_offsets[4], bool begin)
{
   const char *what = begin ? "begin" : "end";

   if (device == NULL || cmdbuf == NULL || counters == NULL) {
      if (panvk_d3d12_draw_log_once(begin ? PANVK_D3D12_DRAW_LOG_XFB_BEGIN_PARAMS
                                          : PANVK_D3D12_DRAW_LOG_XFB_END_PARAMS))
         mesa_loge("panvk_d3d12: transform feedback %s rejected: logical device "
                   "is %s, command buffer is %s, counter buffers %s",
                   what, panvk_d3d12_draw_ptr(device),
                   panvk_d3d12_draw_ptr(cmdbuf),
                   panvk_d3d12_draw_ptr(counters));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!device->vk.enabled_features.transformFeedback) {
      if (panvk_d3d12_draw_log_once(begin
                                       ? PANVK_D3D12_DRAW_LOG_XFB_BEGIN_FEATURE
                                       : PANVK_D3D12_DRAW_LOG_XFB_END_FEATURE))
         mesa_loge("panvk_d3d12: transform feedback %s rejected: the internal "
                   "logical device %p did not enable transformFeedback; counter "
                   "buffers %s %s %s %s",
                   what, (void *)device, panvk_d3d12_draw_buffer(counters[0]),
                   panvk_d3d12_draw_buffer(counters[1]),
                   panvk_d3d12_draw_buffer(counters[2]),
                   panvk_d3d12_draw_buffer(counters[3]));
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 计数缓冲的偏移按 4 字节对齐（Vulkan 的 VUID-vkCmdBeginTransformFeedbackEXT-
    * pCounterBufferOffsets-02371 与结束入口的同一项）。没给计数缓冲的槽不核对。 */
   if (counter_offsets != NULL) {
      for (uint32_t i = 0; i < PANVK_D3D12_XFB_SLOTS; i++) {
         if (counters[i] != VK_NULL_HANDLE && (counter_offsets[i] & 3u) != 0) {
            if (panvk_d3d12_draw_log_once(
                   begin ? PANVK_D3D12_DRAW_LOG_XFB_BEGIN_OFFSET
                         : PANVK_D3D12_DRAW_LOG_XFB_END_OFFSET))
               mesa_loge("panvk_d3d12: transform feedback %s rejected: counter "
                         "buffer %u is valid and its offset 0x%" PRIx64 " is not "
                         "a multiple of 4; command buffer %s",
                         what, i, counter_offsets[i],
                         panvk_d3d12_draw_ptr(cmdbuf));
            return VK_ERROR_INITIALIZATION_FAILED;
         }
      }
   }

   if (begin) {
      device->vk.dispatch_table.CmdBeginTransformFeedbackEXT(
         (VkCommandBuffer)cmdbuf, 0, PANVK_D3D12_XFB_SLOTS, counters,
         counter_offsets);
   } else {
      device->vk.dispatch_table.CmdEndTransformFeedbackEXT(
         (VkCommandBuffer)cmdbuf, 0, PANVK_D3D12_XFB_SLOTS, counters,
         counter_offsets);
   }
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_begin_xfb(struct panvk_device *device, void *cmdbuf,
                                   const VkBuffer counters[4],
                                   const uint64_t counter_offsets[4])
{
   return panvk_d3d12_cmd_xfb_counters(device, cmdbuf, counters,
                                       counter_offsets, true);
}

VkResult
panvk_d3d12_internal_cmd_end_xfb(struct panvk_device *device, void *cmdbuf,
                                 const VkBuffer counters[4],
                                 const uint64_t counter_offsets[4])
{
   return panvk_d3d12_cmd_xfb_counters(device, cmdbuf, counters,
                                       counter_offsets, false);
}

#endif /* PAN_WDDM */
