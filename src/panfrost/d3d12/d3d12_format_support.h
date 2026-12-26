/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 格式能力的两个设备核心表入口与它们用到的纯函数（模块文档
 * rk3588gpu-win/docs/d3d12/textures/formats/）。
 *
 * pfnCheckFormatSupport 把 PanVK 交回的格式特性换算成 D3D12 的格式支持位；
 * pfnCheckMultisampleQualityLevels 按采样数族内取交集回答质量档。两个入口都没有
 * 返回值：输出指针为空时写一行原因，不写输出。特性由后端表的 format_features
 * 一项取得（d3d12_device_backend.h 的"纹理"一节），本模块不按 DXGI 格式自己编能力位。
 * 两个入口的答复按格式记在设备的答复表里（d3d12_device.h 的 format_answers）：同一
 * 设备上同一格式只在第一次被问时查后端；每次的答复只在详细开关下写一行。
 *
 * 位换算与族内交集是纯函数，不访问设备，单测可直接调用。特性的取值与 Vulkan 的
 * VkFormatFeatureFlags2 相等，本组位不另设编译期断言（布局类别、用途与建立标志的
 * 位在 d3d12_texture_panvk.c 有断言）；本头不引 Vulkan 头。
 *
 * 文件末尾的两个判定回答格式能不能绑成深度模板、是不是只作采样视图的深度格式。
 * 前者决定要不要按深度资源格式再查一次特性，后者让这类格式不报渲染目标与多重
 * 采样位。
 *
 * 文档：D12-TEX-FMT
 */

#ifndef D3D12_FORMAT_SUPPORT_H
#define D3D12_FORMAT_SUPPORT_H

#include "d3d12_adapter.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* struct d3d12_format_features 定义在 d3d12_device.h。本头只用到指向它的指针， */
/* 为避免把设备头带进来，这里前置声明。 */
struct d3d12_format_features;

/* struct d3d12_device 同样只用到指针，前置声明。 */
struct d3d12_device;

/* 三类视频判定定义在 d3d12_video_rules.h；本头只用到指向它的指针。 */
struct d3d12_video_classes;

/* 一组格式特性里的 Vulkan 特性位，取值与 VkFormatFeatureFlags2 相等。 */
#define D3D12_FORMAT_FEATURE_SAMPLED_IMAGE 0x1ull
#define D3D12_FORMAT_FEATURE_STORAGE_IMAGE 0x2ull
#define D3D12_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER 0x8ull
#define D3D12_FORMAT_FEATURE_VERTEX_BUFFER 0x40ull
#define D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT 0x80ull
#define D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND 0x100ull
#define D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT 0x200ull
#define D3D12_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR 0x1000ull

/* pfnCheckFormatSupport：回答 DXGI 格式的支持位。位是 D3D12DDI_FORMAT_SUPPORT_*
 * 的按位或，等于 d3d12_format_support_bits 的普通位与
 * d3d12_format_support_video_bits 的视频位按位或。无类型母格式按族内代表查特性，
 * 只报与类型无关的位（见 d3d12_format_support_bits）；NV12 与 P010 的普通位另
 * 并进各平面视图格式的图像特性；深度 DXGI 格式按深度资源格式回答；没有资源格式
 * 的取值（DXGI_FORMAT_UNKNOWN、表外的数与六个无法创建资源的平面视频格式）回答 0。
 * 只有头文件允许的 DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM 回答 NOT_SUPPORTED，
 * 且只设这一位。 */
void APIENTRY
d3d12_format_check_support(D3D12DDI_HDEVICE hDevice, DXGI_FORMAT Format,
                           UINT *pFormatSupport);

/* pfnCheckMultisampleQualityLevels：回答该格式在 SampleCount 下有几档质量。
 * 1 采样回答 1（与多重采样能力无关）；0、不是 2 的幂或大于 32 回答 0；带
 * TILED_RESOURCE 标志、名单内格式与只作采样视图的深度格式回答 0。其余按族内能
 * 当渲染目标或深度模板的成员取交集，全族这一档都行时回答 1，答案取自设备的答复
 * 表。v10 没有 2 采样，回答 0 并写一次原因。 */
void APIENTRY
d3d12_format_check_multisample_quality_levels(
   D3D12DDI_HDEVICE hDevice, DXGI_FORMAT Format, UINT SampleCount,
   D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS Flags, UINT *pNumQualityLevels);

/* 一个格式在 sample_count 下能不能当渲染目标或深度模板目标：颜色特性组里的
 * COLOR_ATTACHMENT 与采样数位、或深度特性组里的 DEPTH_STENCIL_ATTACHMENT 与
 * 采样数位在时回答 1。color 或 depth 为 NULL 表示没有这一组特性。sample_count
 * 不是 1、2、4、8、16 时回答 0。 */
unsigned
d3d12_format_multisample_level(const struct d3d12_format_features *color,
                               const struct d3d12_format_features *depth,
                               unsigned sample_count);

/* 族内取交集：answers 是每个参与比较的成员的答案，全为 1 时回答 1；count 为 0
 * 或有一项为 0 时回答 0。 */
unsigned
d3d12_format_multisample_levels_intersect(const unsigned *answers,
                                          unsigned count);

/* 一组特性换算成 D3D12 的格式支持位。color 是颜色资源格式的特性组，depth 是
 * 深度资源格式的特性组（格式不能绑成深度模板时为 NULL），multisample_rendertarget
 * 是该格式在 4 采样下族内交集后的答案，vertex_buffer 是顶点缓冲能力的判定结果
 * （调用方经 d3d12_format_vertex_buffer_supported 取得后传入，本函数按参数置
 * VERTEX_BUFFER 位，规则表里没有这一位），logic_op 是设备的逻辑运算能力（调用方
 * 按内部设备的 gfx_caps.logic_op 传入，本函数不读设备）。换算按规则表
 * （d3d12_format_support.c 的 d3d12_format_support_rules，参考 vkd3d-proton 的
 * 格式支持查询）：
 * - 无类型母格式只报 DISPLAY 与 MULTIPLANE_OVERLAY 这类与类型无关的位；
 * - 深度 DXGI 格式不报着色器用途（SHADER_SAMPLE、SHADER_GATHER、
 *   MULTISAMPLE_LOAD 与 UAV 两位）；
 * - SHADER_SAMPLE 要采样图像位与线性过滤位，整数格式与读模板分量的视图不报；
 * - BLENDABLE 要颜色附件位与混合位，整数格式不报；
 * - OUTPUT_MERGER_LOGIC_OP 要 logic_op 为真、格式类是纯 UINT，且已报
 *   RENDERTARGET（逻辑运算只用在无符号整数渲染目标上）；
 * - 只作采样视图的深度视图不报渲染目标、混合、两个多重采样与缓冲位。
 * DISPLAY 报给翻页模型交换链的六种缓冲格式（同
 * d3d12_displayable_format_ok 的表），不看后端特性；MULTIPLANE_OVERLAY 报给
 * B8G8R8A8、B8G8R8X8 与 R8G8B8A8 三族的九个成员，同样不看后端特性（判法在
 * d3d12_present_rules.h）。TILED 不报（归平铺与保留资源模块）；视频位不在本函数
 * 里，见 d3d12_format_support_video_bits。 */
UINT
d3d12_format_support_bits(DXGI_FORMAT format,
                          const struct d3d12_format_features *color,
                          const struct d3d12_format_features *depth,
                          bool multisample_rendertarget, bool vertex_buffer,
                          bool logic_op);

/* 逻辑运算可用的格式数：11_1 的格式表要求报 OUTPUT_MERGER_LOGIC_OP 位的 11 种
 * 可渲染 UINT 格式（格式号 3、7、12、17、25、30、36、42、50、57、62）里，逻辑
 * 运算可用时回答的个数。适配器上没有设备、查不到后端的颜色附件位，逐项判定在
 * 打开适配器时按格式表判这一项：这 11 种格式都是 UINT 且格式表的渲染目标一列
 * 为必需，logic_op_available 为真时逐个报一位，否则一个都不报。设备上的格式
 * 能力回答见 d3d12_format_support_bits 的同一项。 */
unsigned
d3d12_format_support_logic_op_count(bool logic_op_available);

/* 顶点缓冲能力：格式能不能作顶点缓冲视图的格式，也是 VERTEX_BUFFER 位的唯一
 * 判定。取数格式（d3d12_format_vertex_pipe）为 PIPE_FORMAT_NONE 回答假，不写
 * 日志（能力查询对大量格式本来回答 0，写满原因行没有信息量）；否则问后端表
 * format_features 该取数格式的缓冲特性，含 D3D12_FORMAT_FEATURE_VERTEX_BUFFER
 * 回答真；后端缺 format_features 一项或它失败时回答假，并按格式号、取数格式
 * 与返回值写一次原因。pfnCheckFormatSupport 的 VERTEX_BUFFER 位（经答复表）与建
 * 管线时读取元素的判定用同一实现，两处同源；建管线的判定不经答复表。 */
bool
d3d12_format_vertex_buffer_supported(struct d3d12_device *dev,
                                     DXGI_FORMAT format, const char *entry);

/* 计算一种格式的 D3D12 视频支持位。
 * 调用条件：任意上下文，纯函数。
 * 返回值：D3D12DDI_FORMAT_SUPPORT_* 中四个视频位的按位或；classes 为 NULL 时返回 0。
 * 三类判定取自 d3d12_video_rules.h，与 FEATURE_AREA、VIDEO 扩展特性共用同一份判定：
 * - DECODER_OUTPUT：经公共层 vfmtIsDecoderOutputForDevice 判定，两个实参取三类判定的
 *   decode_reported 与 decode_yuy2_reported：前者是本设备报出了解码 profile，后者是
 *   报出的行里有收 YUY2 的（JPEG 的 4:2:2 两行之一）。NV12、P010 按解码类报出，YUY2
 *   另要这一位；
 * - VIDEO_PROCESSOR_INPUT 与 VIDEO_PROCESSOR_OUTPUT：经公共层视频处理格式表
 *   vcore_c_vp_format_support_bits 判定，在本设备报告视频处理时置位；
 * - VIDEO_ENCODER：在本设备报告视频编码且格式为 NV12 时置位。 */
UINT
d3d12_format_support_video_bits(DXGI_FORMAT format,
                                const struct d3d12_video_classes *classes);

/* 格式能不能绑成深度模板：R32G8X24、R32、R24G8、R16 四族里的八个取值。只作采样
 * 视图的深度视图格式不在内，它们不能当深度模板目标。 */
bool
d3d12_format_support_depth_stencil_bindable(DXGI_FORMAT format);

/* 只作采样视图的深度视图格式：R32G8X24 与 R24G8 两族里只开深度或只开模板的四个
 * 视图格式，即 d3d12_format_view_plane（d3d12_format.h）返回 0 或 1 的取值，名单
 * 只在格式表里。它们不报渲染目标、混合与多重采样位。 */
bool
d3d12_format_support_depth_view_only(DXGI_FORMAT format);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_FORMAT_SUPPORT_H */
