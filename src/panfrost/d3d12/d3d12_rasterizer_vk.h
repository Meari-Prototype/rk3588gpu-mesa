/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 光栅化描述翻成 Vulkan 的光栅化状态（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/rasterizer/）。
 *
 * 输入是光栅化状态对象里存的 D3D12DDI_RASTERIZER_DESC_0102 副本
 * （d3d12_rasterizer_state_get_desc 交出），另加深度偏移的单位：调用方按管线
 * 状态的 DSV 格式经 d3d12_format_dsv 换算，没有深度附件时传 0。输出是逐字段对应
 * VkPipelineRasterizationStateCreateInfo、
 * VkPipelineRasterizationDepthClipStateCreateInfoEXT 与
 * VkPipelineRasterizationLineStateCreateInfoEXT 的普通结构，不是 VkPipeline 对象，
 * 也不引用后端对象。
 *
 * 本头不包含 vulkan.h：下面的 D3D12_VK_* 常量镜像 Vulkan 的枚举与位标志取值，
 * 数值与 Vulkan 相同，仅作描述；唯一的例外是保守光栅化的 NONE 哨兵（-1），它
 * 表示不挂 Vulkan 的保守光栅化结构。图形管线状态按这些值填 Vulkan 结构。
 *
 * 翻译入口是纯函数：不写日志、不分配内存、不依赖设备。成功时返回 NULL；失败
 * 时把原因（对象、字段与原值）写进 out->reason 并返回它的指针，调用方据此
 * 拒绝建图形管线状态。
 *
 * 输出各字段的含义：
 *   - polygon_mode、cull_mode、front_face、depth_clamp_enable、
 *     rasterizer_discard_enable、depth_bias_enable、depth_bias_constant_factor、
 *     depth_bias_clamp、depth_bias_slope_factor、line_width：
 *     VkPipelineRasterizationStateCreateInfo 的同名字段；
 *     rasterizer_discard_enable 本函数恒置假，由图形管线状态按流输出的
 *     RasterizedStream 置位（没有流送光栅化时为真）；
 *   - depth_clamp_enable 为真：D3D 的深度总是钳制到视口的深度范围（内部设备
 *     没有启用 depthClamp 时为假，记 note）；
 *   - depth_clip_enable：VkPipelineRasterizationDepthClipStateCreateInfoEXT 的
 *     depthClipEnable，取 DepthClipEnable；depth_clip_state 为真时绘制一侧挂这个
 *     结构：只开钳制而不挂它时 Vulkan 把裁剪关掉（vkd3d-proton 的做法相同）。内部
 *     设备没有启用 VK_EXT_depth_clip_enable 时 depth_clip_state 为假，裁剪改由
 *     depth_clamp_enable 表达（钳制打开即不裁剪），记 note；
 *   - depth_bias_unit 是调用方给出的最小可表示深度差（r），原样记下，只供建成行
 *     与核对，不是 Vulkan 字段；
 *   - line_rasterization_mode：VkPipelineRasterizationLineStateCreateInfoEXT 的
 *     lineRasterizationMode。ALIASED 与 ALPHA_ANTIALIASED（本驱动没有平滑线）用
 *     驱动缺省的线光栅化；line_rasterization_state 本函数恒置假，由图形管线状态按
 *     vkd3d-proton 的条件填（拓扑是线，或拓扑是三角形而填充模式是线框），为真时
 *     绘制一侧挂这个结构；
 *   - note：被退回缺省值的一项（ALPHA_ANTIALIASED 退回缺省线），没有时为空串，
 *     由调用方写日志；
 *   - conservative_rasterization_mode：
 *     VkPipelineRasterizationConservativeStateCreateInfoEXT 的同名字段。
 *     NONE（-1）表示不挂这个结构；本驱动不报保守光栅化，取 ON 时拒绝；
 *   - forced_sample_count：D3D12 的强制采样数（0、1、4、8、16），原样交出；Vulkan
 *     没有对应字段，它与采样描述、深度模板的组合由图形管线状态经
 *     d3d12_fsc_rules.h 判定，有附件的管线绘制前把这个取值经后端表交进 PanVK 的
 *     命令缓冲（写帧缓冲描述符的 force_samples、采样位置表与绘制描述符），取值
 *     不为 0 时生效；
 *   - scissor_enable：D3D12 的 ScissorEnable。Vulkan 的剪刀测试总是开着，
 *     该字段留给绘制段：为假时剪刀框是整张渲染目标；
 *   - summary：D3D12 描述的原值，供图形管线状态的建成行写出；
 *   - unsupported：本次拒绝是内部设备缺少能力（1：线框而没有启用
 *     fillModeNonSolid、保守光栅化）还是组合不合法（0）。图形管线状态按它决定回
 *     E_NOTIMPL 还是 E_INVALIDARG。矩形线、宽线、深度钳制与裁剪缺能力时不拒绝，
 *     退回能表达的写法并记 note。
 *
 * 文档：D12-PSO-RAST
 */

#ifndef D3D12_RASTERIZER_VK_H
#define D3D12_RASTERIZER_VK_H

#include "d3d12_adapter.h"
#include "d3d12_gfx_caps.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 原因串的上限。最长的一项写出字段名、原值与合法范围。 */
#define D3D12_RASTERIZER_VK_REASON_MAX 256

/* VkPolygonMode 的取值镜像。数值与 Vulkan 相同，仅作描述。D3D12 没有点填充
 * 模式，因此只有两项。 */
enum d3d12_vk_polygon_mode {
   D3D12_VK_POLYGON_MODE_FILL = 0,
   D3D12_VK_POLYGON_MODE_LINE = 1,
};

/* VkCullModeFlagBits 的取值镜像。D3D12 的剔除模式是单选，输出只有一个位或
 * 零。 */
#define D3D12_VK_CULL_MODE_NONE 0x00000000u
#define D3D12_VK_CULL_MODE_FRONT_BIT 0x00000001u
#define D3D12_VK_CULL_MODE_BACK_BIT 0x00000002u

/* VkFrontFace 的取值镜像。 */
enum d3d12_vk_front_face {
   D3D12_VK_FRONT_FACE_COUNTER_CLOCKWISE = 0,
   D3D12_VK_FRONT_FACE_CLOCKWISE = 1,
};

/* VkLineRasterizationModeEXT 的取值镜像。Vulkan 只有三种模式加缺省，没有
 * RECTANGULAR_BRESENHAM 一项；RECTANGULAR_SMOOTH 声明在这里作镜像，本驱动报
 * smoothLines=false，翻译不会输出它。 */
enum d3d12_vk_line_rasterization_mode {
   D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT = 0,
   D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR = 1,
   D3D12_VK_LINE_RASTERIZATION_MODE_BRESENHAM = 2,
   D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH = 3,
};

/* VkConservativeRasterizationModeEXT 的取值镜像，另加 NONE（-1）表示不挂
 * VkPipelineRasterizationConservativeStateCreateInfoEXT；Vulkan 的 DISABLED 是
 * 0，与它不同。 */
enum d3d12_vk_conservative_rasterization_mode {
   D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_NONE = -1,
   D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED = 0,
   D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE = 1,
   D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_UNDERESTIMATE = 2,
};

/* D3D12 描述的原值，供图形管线状态的建成行写出。八项：填充模式、剔除模式、
 * 正面朝向、三个深度偏移项、线光栅化方式与强制采样数。DepthClipEnable、
 * ScissorEnable、ConservativeRasterizationMode 与 LibraryReference 不在其中。 */
struct d3d12_vk_raster_summary {
   uint32_t fill_mode;
   uint32_t cull_mode;
   bool front_counter_clockwise;
   float depth_bias;
   float depth_bias_clamp;
   float slope_scaled_depth_bias;
   uint32_t line_rasterization_mode;
   uint32_t forced_sample_count;
};

/* 一份光栅化描述翻出的 Vulkan 光栅化状态。失败时内容只算到出错的那一项，
 * 调用方不得使用；成功时 reason 为空串，unsupported 为假。 */
struct d3d12_vk_raster_state {
   enum d3d12_vk_polygon_mode polygon_mode;
   uint32_t cull_mode;
   enum d3d12_vk_front_face front_face;
   bool depth_clamp_enable;
   bool depth_clip_enable;
   bool depth_clip_state;
   /* 丢弃光栅化与送光栅化的流号：本函数对前者恒置假、对后者恒写 0，两项都由图形
    * 管线状态按流输出的 RasterizedStream 填。后者不为 0 时绘制一侧挂
    * VkPipelineRasterizationStateStreamCreateInfoEXT。 */
   bool rasterizer_discard_enable;
   uint32_t rasterization_stream;
   bool depth_bias_enable;
   float depth_bias_constant_factor;
   float depth_bias_clamp;
   float depth_bias_slope_factor;
   float depth_bias_unit;
   float line_width;
   enum d3d12_vk_line_rasterization_mode line_rasterization_mode;
   bool line_rasterization_state;
   enum d3d12_vk_conservative_rasterization_mode
      conservative_rasterization_mode;
   uint32_t forced_sample_count;
   bool scissor_enable;
   struct d3d12_vk_raster_summary summary;
   bool unsupported;
   char note[D3D12_RASTERIZER_VK_REASON_MAX];
   char reason[D3D12_RASTERIZER_VK_REASON_MAX];
};

/* 把光栅化描述翻成 Vulkan 光栅化状态。depth_bias_unit 是深度偏移的单位（见文件
 * 头），原样记进输出；caps 是内部设备的图形能力（d3d12_gfx_caps.h），不得为空。
 * 成功返回 NULL；失败写 out->reason 并
 * 返回 out->reason，同时置 unsupported（有能力的拒绝置 1，组合不合法置 0）。
 * out 为空时返回一句固定原因；desc 为空时写原因拒绝。 */
const char *
d3d12_rasterizer_vk_translate(const D3D12DDI_RASTERIZER_DESC_0102 *desc,
                              float depth_bias_unit,
                              const struct d3d12_gfx_caps *caps,
                              struct d3d12_vk_raster_state *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_RASTERIZER_VK_H */
