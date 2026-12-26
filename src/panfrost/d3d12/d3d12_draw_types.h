/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 后端表交接用的图像视图与绘制 POD 与常量（模块文档 rk3588gpu-win/docs/d3d12/loading/device/）：
 * 纹理视图描述的字节数、视图建立的参数与两份硬件描述、aspect 与分量映射、附件的
 * 加载方式、索引类型、解析方式、渲染参数、视图实例化、清除、视口、裁剪框、拷贝与
 * 解析的结构。原在 d3d12_device.h，设备头包含本头，后端表的各项照旧用它们。
 *
 * 本头只用标准 C 类型，不含 WDK、Vulkan 与设备头：绘制、解析与渲染通道的规则头
 * （d3d12_draw_rules.h、d3d12_resolve_rules.h、d3d12_rpass_rules.h）只包含本头，
 * 不再带进 d3d12_device.h。
 *
 * 文档：D12-LOAD-DEV
 */

#ifndef D3D12_DRAW_TYPES_H
#define D3D12_DRAW_TYPES_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一份纹理视图描述的字节数，与 PanVK 一侧的 PANVK_D3D12_IMAGE_VIEW_DESC_BYTES
 * 相等：Valhall 的纹理描述，32 字节。两个头都不引 genxml 的类型，取值相等由
 * d3d12_texture_panvk.c 的编译期断言核对。 */
#define D3D12_IMAGE_VIEW_DESC_BYTES 32

/* 视图维度、aspect 位与分量映射的取值。本头不引 Vulkan 头，这里按整数给出，
 * 取值与 VkImageViewType、VkImageAspectFlags、VkComponentSwizzle 相等
 * （d3d12_texture_panvk.c 用编译期断言核对）。分量映射的次序是 R、G、B、A：
 * D3D12 的映射值 0～3 分别对应源分量 0～3，前端换算时换成下面的 R～A，强制 0
 * 与强制 1 换成 SWIZZLE_ZERO 与 SWIZZLE_ONE。 */
#define D3D12_IMAGE_VIEW_TYPE_1D 0u
#define D3D12_IMAGE_VIEW_TYPE_2D 1u
#define D3D12_IMAGE_VIEW_TYPE_3D 2u
#define D3D12_IMAGE_VIEW_TYPE_CUBE 3u
#define D3D12_IMAGE_VIEW_TYPE_1D_ARRAY 4u
#define D3D12_IMAGE_VIEW_TYPE_2D_ARRAY 5u
#define D3D12_IMAGE_VIEW_TYPE_CUBE_ARRAY 6u

#define D3D12_IMAGE_ASPECT_COLOR 0x1u
#define D3D12_IMAGE_ASPECT_DEPTH 0x2u
#define D3D12_IMAGE_ASPECT_STENCIL 0x4u

#define D3D12_IMAGE_VIEW_SWIZZLE_IDENTITY 0u
#define D3D12_IMAGE_VIEW_SWIZZLE_ZERO 1u
#define D3D12_IMAGE_VIEW_SWIZZLE_ONE 2u
#define D3D12_IMAGE_VIEW_SWIZZLE_R 3u
#define D3D12_IMAGE_VIEW_SWIZZLE_G 4u
#define D3D12_IMAGE_VIEW_SWIZZLE_B 5u
#define D3D12_IMAGE_VIEW_SWIZZLE_A 6u

/* 一次视图建立的参数，与 PanVK 一侧的 struct panvk_d3d12_image_view_params
 * 同口径（模块文档 rk3588gpu-win/docs/d3d12/textures/texture-views/）：图像句柄、视图格式、
 * 视图维度、aspect 位、mip 与层的范围、分量映射、视图用途、三维存储视图的 z 片
 * 范围与最小 LOD。
 *
 * image 是纹理对象建出的图像（PanVK 的 VkImage），按不透明指针传递；format 是
 * pipe 格式的数值（前端不引格式表）；type、aspects 与 components 取上面三组
 * 常量。level_count 与 layer_count 是明确的个数，不支持"取剩余"的写法；三维
 * 视图的层范围恒为 0 与 1，二维数组视图看三维图像时层是 z 片。
 *
 * usage 是视图的用途，取值同 VkImageUsageFlags（d3d12_layout_rules.h 的
 * D3D12_IMAGE_USAGE_*）：SRV 为采样，UAV 为存储，RTV 为颜色附件，DSV 为深度
 * 模板附件；PanVK 只在带存储用途的视图上写存储描述。z_slice_offset 与
 * z_slice_count 只对三维 UAV 非零：存储描述从第 z_slice_offset 片起，深度为
 * z_slice_count；其余视图两项为 0。min_lod 是 SRV 的最小 LOD，按图像的 mip
 * 号计（绝对值，不减视图的第一级），0 表示不钳制；取值不超过视图的最后一级。
 * 参数只在本项调用期间读取，调用方不得把它存进纹理对象。 */
struct d3d12_image_view_params {
   void *image;
   uint32_t format;
   uint32_t type;
   uint32_t aspects;
   uint32_t base_mip_level;
   uint32_t level_count;
   uint32_t base_array_layer;
   uint32_t layer_count;
   uint32_t components[4];
   uint32_t usage;
   uint32_t z_slice_offset;
   uint32_t z_slice_count;
   float min_lod;
};

/* 一次视图建立交出的两份硬件描述，与 PanVK 一侧的
 * struct panvk_d3d12_image_view_descs 同口径：texture 是采样视图（SRV）用的
 * 纹理描述，storage 是存储视图（UAV）用的存储描述。字节就是 PanVK 为这个视图
 * 写下的，本模块不重算、不改写；视图用途不带存储时 storage 为全 0。描述里的数据地址指向视图自己的描述表，视图在描述被使用期间必须存活。 */
struct d3d12_image_view_descs {
   uint8_t texture[D3D12_IMAGE_VIEW_DESC_BYTES];
   uint8_t storage[D3D12_IMAGE_VIEW_DESC_BYTES];
};

/* 渲染通道附件的加载方式（后端表"绘制"一节用）。本头不引 Vulkan 头，取值与
 * VkAttachmentLoadOp 相等（d3d12_draw_panvk.c 用编译期断言核对）。存储方式不经
 * 参数交：D3D12 前端推断的通道存储一律 STORE（清除与丢弃并入为 CLEAR 的加载，
 * 存储不变），换算在 d3d12_draw_panvk.c 写定。 */
#define D3D12_DRAW_LOAD_OP_LOAD 0u
#define D3D12_DRAW_LOAD_OP_CLEAR 1u
#define D3D12_DRAW_LOAD_OP_DONT_CARE 2u
#define D3D12_DRAW_LOAD_OP_NONE 1000400000u

/* 索引缓冲的索引大小。D3D12 的索引缓冲只有 16 位与 32 位两种
 * （IASetIndexBuffer 的格式只收 R16_UINT 与 R32_UINT）。取值与 VkIndexType 的
 * VK_INDEX_TYPE_UINT16、VK_INDEX_TYPE_UINT32 相等（同上核对）。 */
#define D3D12_DRAW_INDEX_TYPE_UINT16 0u
#define D3D12_DRAW_INDEX_TYPE_UINT32 1u

/* 解析方式（后端表"绘制"一节的 cmd_resolve_image 用）。取值与 Vulkan 的
 * VkResolveModeFlagBits 相等（d3d12_draw_panvk.c 用编译期断言核对）；NONE 只用于
 * 模板一面"不解析"。 */
#define D3D12_DRAW_RESOLVE_MODE_NONE 0x0u
#define D3D12_DRAW_RESOLVE_MODE_SAMPLE_ZERO 0x1u
#define D3D12_DRAW_RESOLVE_MODE_AVERAGE 0x2u
#define D3D12_DRAW_RESOLVE_MODE_MIN 0x4u
#define D3D12_DRAW_RESOLVE_MODE_MAX 0x8u
/* 解析的转换位：两端按线性格式解析（D3D12 的 Format 不是 sRGB 而资源是 sRGB
 * 时用）。取值与 VK_RESOLVE_IMAGE_SKIP_TRANSFER_FUNCTION_BIT_KHR 相等。 */
#define D3D12_DRAW_RESOLVE_SKIP_TRANSFER_FUNCTION 0x1u

/* 整张清除的图像布局（后端表"绘制"一节的 cmd_clear_color_image 用）。D3D12 与
 * PanVK 都不按布局做转换，本节图像布局只有这一种，与拷贝三项相同；取值与
 * VkImageLayout 的 VK_IMAGE_LAYOUT_GENERAL 相等（换算处用编译期断言核对）。 */
#define D3D12_DRAW_IMAGE_LAYOUT_GENERAL 1u

/* 后端表"绘制"一节的前端结构，由调用方（渲染通道推断与命令列表的绘制一侧，
 * 模块文档 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/ 与 rk3588gpu-win/docs/d3d12/draw/draws/）
 * 填好交下来；d3d12_draw_panvk.c 把它们换成 PanVK 一侧收的 Vulkan 结构。 */

/* 一个颜色附件：视图（纹理一节建出的视图，按不透明指针传递）、加载方式与
 * 清除值。空槽的视图为空（推断把空槽也占一个附件位），加载方式照交。 */
struct d3d12_draw_color_attachment {
   void *view;
   uint32_t load_op;     /* D3D12_DRAW_LOAD_OP_* */
   float clear_value[4]; /* load_op 为 CLEAR 时的清除颜色，其余取值忽略 */
};

/* 深度或模板一面：挂不挂、只读标志、加载方式与清除值。按深度模板格式的平面
 * 挂（格式没有的面不挂）；只读标志是 DSV 的只读标志，换算按它取只读布局，
 * 绘制路径按它压写入。深度一面用 clear_depth，模板一面用 clear_stencil。 */
struct d3d12_draw_ds_face {
   bool attach;
   bool read_only;
   uint32_t load_op;       /* D3D12_DRAW_LOAD_OP_* */
   float clear_depth;      /* 深度一面：清除值 */
   uint32_t clear_stencil; /* 模板一面：清除值 */
};

/* 一次开通道的渲染参数。颜色附件按 D3D12 的渲染目标槽位排列（个数为交下来的
 * 槽位数，不超过 8）；深度模板视图为空时不挂两面。渲染区域与层数由调用方按
 * 推断的规则取好（全部附件该 mip 尺寸的最小值；没有附件时取设备的帧缓冲
 * 上限；层数取附件层数的最小值）。 */
struct d3d12_draw_render_params {
   struct d3d12_draw_color_attachment color[8];
   uint32_t color_count;
   void *depth_stencil_view;
   struct d3d12_draw_ds_face depth;
   struct d3d12_draw_ds_face stencil;
   uint32_t area_x;     /* 渲染区域：起点与宽高（像素） */
   uint32_t area_y;
   uint32_t area_width;
   uint32_t area_height;
   uint32_t layer_count;
   /* 视图实例化的视图掩码：非 0 时经 VkRenderingInfo.viewMask 交给渲染通道，图层
    * 号就是视图号，层数由掩码的位数决定（Vulkan 的
    * VUID-VkRenderingInfo-viewMask-06128）；0 表示单视图，层数照 layer_count。 */
   uint32_t view_mask;
};

/* 建图形管线状态与图形编译用的视图实例化参数（模块文档
 * rk3588gpu-win/docs/d3d12/cmd-12x/view-instancing/）。前端按 D3D12 的视图实例化描述算出这四项，
 * 后端一侧换成 Vulkan 的渲染通道视图掩码与两个特化常量：
 *   - view_mask 是各视图 RenderTargetArrayIndex 的层位之或，0 表示这条管线不做
 *     视图实例化；
 *   - view_index_to_view_id 是视图号表：第 i 个视图的层号写在 2 × i 起的两位；
 *   - view_id_to_viewport 是视口表：第 i 个视图的视口号写在 8 × i 起的八位，没有
 *     视口表时为 0；
 *   - viewport_output 为真表示要写视口号（着色器由 SV_ViewportArrayIndex 定视口），
 *     视口表非 0 才有意义；
 *   - layer 是逐视图展开的一份要写的层号：view_mask 为 0（单视图编译），最后一个
 *     光栅化前的阶段把 Layer 写成它，0 表示不写；多视图路径恒为 0。
 * 两张表走翻译库的特化常量，编号见下面两个宏；结构非空时两个特化常量照设（逐视图
 * 展开的 view_mask 为 0 也设）。 */
#define D3D12_VINST_SPEC_ID_VIEW_INDEX_TO_VIEW_ID 1u
#define D3D12_VINST_SPEC_ID_VIEW_ID_TO_VIEWPORT 2u

struct d3d12_gfx_view_instancing {
   uint32_t view_mask;
   uint32_t view_index_to_view_id;
   uint32_t view_id_to_viewport;
   bool viewport_output;
   uint32_t layer;
};

/* 一个要清的附件：aspect 位（D3D12_IMAGE_ASPECT_*）、颜色附件下标与清除值。
 * 深度与模板的清除值按 aspect 位取；aspect 只有色时取 color_attachment 一项。 */
struct d3d12_draw_clear_attachment {
   uint32_t aspects;
   uint32_t color_attachment;
   float color[4];
   float depth;
   uint32_t stencil;
};

/* 一个清除矩形：像素坐标、宽高与层数（通道内按矩形清附件用）。 */
struct d3d12_draw_clear_rect {
   uint32_t x;
   uint32_t y;
   uint32_t width;
   uint32_t height;
   uint32_t base_layer;
   uint32_t layer_count;
};

/* 整张清除的一个子资源范围：aspect 位（D3D12_IMAGE_ASPECT_*，颜色图像只有
 * 颜色一位）、mip 与数组层的起点与个数。字段对应 Vulkan 的
 * VkImageSubresourceRange；三维纹理的清理由调用方按视图的 W 切片换成整层。 */
struct d3d12_draw_image_range {
   uint32_t aspects;
   uint32_t mip_level;
   uint32_t level_count;
   uint32_t base_array_layer;
   uint32_t layer_count;
};

/* 一个视口：D3D12 前端换算好的六个浮点。RSSetViewports 的矩形按 Y 翻转
 * （y 取 TopLeftY 加 Height、高度取负），深度范围钳到 [0, 1] 都在前端完成，
 * 这里原样交。 */
struct d3d12_draw_viewport {
   float x;
   float y;
   float width;
   float height;
   float min_depth;
   float max_depth;
};

/* 一个裁剪框：RSSetScissorRects 的 RECT 换成的偏移与宽高（右小于左或下小于
 * 上时宽高为 0，换算在前端）。 */
struct d3d12_draw_scissor {
   uint32_t x;
   uint32_t y;
   uint32_t width;
   uint32_t height;
};

/* 缓冲与图像之间的一次拷贝区域（后端表"绘制"一节用）。字段对应 Vulkan 的
 * VkBufferImageCopy2：缓冲偏移、行距与图像高度、图像一侧的子资源、偏移与
 * 尺寸。行距按纹素计、图像高度按行计，0 表示按图像的宽高紧凑排布；缓冲不在
 * 这个结构里，一次调用只有一个缓冲。 */
struct d3d12_draw_image_copy_region {
   uint64_t buffer_offset;
   uint32_t buffer_row_length;
   uint32_t buffer_image_height;
   uint32_t aspects;          /* D3D12_IMAGE_ASPECT_*，只有一位 */
   uint32_t mip_level;
   uint32_t base_array_layer;
   uint32_t layer_count;
   int32_t image_offset[3];   /* x、y、z */
   uint32_t image_extent[3];  /* 宽、高、深 */
};

/* 图像之间的一次拷贝区域：两端的子资源与偏移，加共用的尺寸。 */
struct d3d12_draw_image_copy {
   uint32_t src_aspects;      /* D3D12_IMAGE_ASPECT_*，只有一位 */
   uint32_t src_mip_level;
   uint32_t src_base_array_layer;
   uint32_t src_layer_count;
   int32_t src_offset[3];
   uint32_t dst_aspects;
   uint32_t dst_mip_level;
   uint32_t dst_base_array_layer;
   uint32_t dst_layer_count;
   int32_t dst_offset[3];
   uint32_t extent[3];
};

/* 一次解析：两端的子资源与偏移、共用的尺寸，加方式与转换位。mode 用于颜色
 * 与深度一面，stencil_mode 用于模板一面（D3D12_DRAW_RESOLVE_MODE_*）；flags 取
 * D3D12_DRAW_RESOLVE_SKIP_TRANSFER_FUNCTION 或 0。 */
struct d3d12_draw_image_resolve {
   uint32_t src_aspects;      /* D3D12_IMAGE_ASPECT_*，只有一位 */
   uint32_t src_mip_level;
   uint32_t src_base_array_layer;
   uint32_t src_layer_count;
   int32_t src_offset[3];
   uint32_t dst_aspects;      /* 与 src_aspects 相同 */
   uint32_t dst_mip_level;
   uint32_t dst_base_array_layer;
   uint32_t dst_layer_count;
   int32_t dst_offset[3];
   uint32_t extent[3];
   uint32_t mode;
   uint32_t stencil_mode;
   uint32_t flags;
};

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DRAW_TYPES_H */
