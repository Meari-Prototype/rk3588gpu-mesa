/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备创建与销毁的对外接口（模块文档 rk3588gpu-win/docs/d3d12/loading/device/）。
 *
 * 适配器函数 pfnCalcPrivateDeviceSize、pfnCreateDevice、pfnDestroyDevice 的实现
 * 从适配器入口移到这里；适配器入口直接转交，句柄与参数检查在设备模块。设备
 * 对象就地构造在运行时给的私有内存
 * （D3D12DDIARG_CREATEDEVICE_0109 的 hDrvDevice.pDrvPrivate）里，本模块自己不另行
 * 分配设备对象。
 *
 * 建设备时按次序建 PanVK 一侧的五步对象与一步内部绑定布局（模块文档
 * rk3588gpu-win/docs/d3d12/backend/device-mode/）：kmod 设备经运行时回调建（D3D12 回调传输），
 * 内部实例、内部物理设备与内部逻辑设备由 PanVK 建，随后分配设备级的零顶点缓冲，
 * 最后在逻辑设备上建内部着色器的四套绑定布局。零顶点缓冲排在预留地址范围之后，
 * 因此它取到的地址不会落进运行时要求留空的窗口。六步建成之后按内核报的 GPU 号
 * 选架构函数表，再按后端表的 shader_caps 一项取内部设备的着色器能力、判一次着
 * 色器模型存进设备对象（模块文档
 * rk3588gpu-win/docs/d3d12/sm6/sm-caps/），并按 adapter_hw 一项取适配器的硬件事实，与
 * 能力回答的着色器模型核对。销毁时按相反次序拆除：先拆绑定布局，再拆
 * 逻辑设备。
 *
 * 版本：运行时把 64 位版本值拆成 Interface（高 32 位）与 Version（低 32 位）两个
 * UINT 传入（开发板实测 Interface=0xC0050、Version=0x006E0000），建设备时查
 * 版本档表判这一档（模块文档 versions/README.md）：不在表里时拒绝，在表里时把
 * 构建号记进 dev->ddi_build。核心层回调按版本档表里该档的回调版本取：0062、0112、
 * 0116 三版是前缀加尾项的关系，因此一律按联合体里的 p12UMCallbacks_0062 复制
 * 前缀，档不低于 0112 时另记 pfnCreateNativeFenceCb、不低于 0116 时另记
 * pfnOpenNativeFenceCb（只记下，本驱动不调用）。内核回调是
 * D3DDDI_DEVICECALLBACKS，与 D3D10/11 相同。
 *
 * 文档：D12-LOAD-DEV
 */

#ifndef D3D12_DEVICE_H
#define D3D12_DEVICE_H

#include "d3d12_adapter.h"
#include "d3d12_arch.h"
#include "d3d12_asd_ddi.h"
#include "d3d12_background.h"
#include "d3d12_gfx_caps.h"
#include "d3d12_marker.h"
#include "d3d12_rt_rules.h"
#include "d3d12_shader_caps.h"
#include "d3d12_va_map.h"

#include <stdbool.h>
#include <stddef.h>

/* 本前端按 0110～0118 各档的 DDI 定义写（版本档表、各档的换型入口，模块文档
 * rk3588gpu-win/docs/d3d12/loading/versions/）。0111 以后的定义只在不低于
 * WDK 10.0.28000 的 d3d12umddi.h 里有（构建脚本前插的就是那个包）；头文件更旧
 * 时在这里直接失败，否则会报成后面某个成员或类型缺失，看不出根因。 */
#ifndef D3D12DDI_SUPPORTED_0118
#error "D3D12 front end needs d3d12umddi.h from WDK 10.0.28000 or later (D3D12DDI_SUPPORTED_0118 is not defined)"
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* 运行时给的版本（Interface 与 Version）只经版本档表判（d3d12_ddi_version.c、
 * 模块文档 rk3588gpu-win/docs/d3d12/loading/versions/）：在表里时把那一档记进设备对象
 * （dev->ddi_build），不在时拒绝。开发板实测 0xC0050 与 0x006E0000；不再有
 * 本头里的固定版本常量。 */

/* PanVK 一侧的对象。设备对象只存指针，类型在此前置声明，本头不引入 PanVK 与
 * panfrost 的头文件：不含 PanVK 的构建（单测、不带 Vulkan 驱动的档）也能包含它。 */
struct pan_kmod_dev;
struct panvk_instance;
struct panvk_physical_device;
struct panvk_device;

/* 一次提交的标记数据。定义在 lib/kmod/pan_wddm_markers.h，本头只在前置声明它：
 * 队列一节的 queue_submit_markers 用它，本头不引 kmod 的内部头。 */
struct pan_wddm_submit_markers;

/* 设备对象在本头后面定义；这里的声明不能省：函数指针的形参表里首次出现的
 * struct 标记只在那个声明符内有效，省了它就会另起一个同名而不同的类型。 */
struct d3d12_device;

/* 建图像参数。定义在 d3d12_layout_rules.h（描述到参数的换算与布局类别掩码），
 * 本头只在前置声明它：d3d12_device.h 不引布局规则与格式表，只给后端表的函数
 * 指针用。 */
struct d3d12_image_params;

/* 图形管线状态对象的内容摘要。定义在 d3d12_pipeline_gfx.h（图形管线状态的
 * 组装，D12-PSO 的模块），本头只在前置声明它：设图形状态一项收这份摘要的
 * 指针，换算在 d3d12_draw_panvk.c（那里带定义）。 */
struct d3d12_pipeline_gfx_info;

/* 设备后端表的视频子表。定义在 d3d12_video_backend.h，本头只在前置声明它：
 * 后端表存它的一枚指针，本头不引那个文件。 */
struct d3d12_video_backend;

/* 着色器注释的后端 sink。定义在 d3d12_shader_comment.h（管线状态一节的
 * pipeline_describe 收它的指针），本头只前置声明它。 */
struct d3d12_shader_comment_sink;

/* 两段着色器的接口（顶点段写与像素段读的槽、位宽与 noperspective 掩码）。定义在
 * d3d12_cache_rules.h（后端表的 gfx_shader_pair_interface 写它），本头只前置
 * 声明它。 */
struct d3d12_cache_stage_interface;

/* 一份保留资源的状态。定义在 d3d12_reserved.c，本头只前置声明它：设备对象里
 * 待做的整份绑定链表存它的指针。 */
struct d3d12_reserved;

/* 命令队列对象（d3d12_queue.c）：设备对象里的队列链表存它的指针。 */
struct d3d12_queue;

/* 一段 GPU 地址范围 [start, end)，定义在 d3d12_resource_rules.h：设备对象里
 * 合并后的预留范围存它的指针，本头只在前置声明它。 */
struct d3d12_resource_va_range;

/* 内部设备的 GPU 参数：建成之后写一行日志用。GPU 号与变体号取自 kmod 设备的
 * GPU_INFO，核心掩码是物理设备报出的计算核心掩码，L2 切片数取自内存特性，地址
 * 位数取自 MMU 特性。GPU 号与变体号各一项，共五个字段，都由内核报，本模块只把它
 * 读出后写进日志。
 * gpu_id 是内核报的 32 位原值，含 rev 位；型号表用的是掩掉 rev 之后的 16 位产品号
 * （pan_model.c 的 pan_get_model 按 ARCH_MAJOR、ARCH_MINOR 与 PRODUCT_MAJOR
 * 掩码查表），两者不是同一个量，日志按原值写 gpu_id。 */
struct d3d12_device_gpu_info {
   uint32_t gpu_id;
   uint32_t variant;
   uint64_t core_mask;
   uint32_t l2_slices;
   uint32_t address_bits;
};

/* 九类对象：GPU 地址与显存的分配、命令队列的内核上下文、同步对象（命令队列的
 * 完成时间线、栅栏与分页队列的监视对象）、着色器对象、管线状态、混合状态对象、
 * 深度模板状态对象、光栅化状态对象与输入布局对象。销毁设备时写出的未释放条数
 * 只含前五项，五项都应为 0；三种图形状态对象与输入布局的计数只经
 * d3d12_device_live_objects 交出。 */
struct d3d12_device_live_counts {
   uint32_t allocations;
   uint32_t contexts;
   uint32_t sync_objects;
   uint32_t shaders;
   uint32_t pipeline_states;
   uint32_t blend_states;
   uint32_t depth_stencil_states;
   uint32_t rasterizer_states;
   uint32_t element_layouts;
};

/* 九类对象的种类，用作设备对象里未释放计数器的下标。 */
enum d3d12_device_live_kind {
   D3D12_DEVICE_LIVE_ALLOCATION = 0,
   D3D12_DEVICE_LIVE_CONTEXT = 1,
   D3D12_DEVICE_LIVE_SYNC_OBJECT = 2,
   D3D12_DEVICE_LIVE_SHADER = 3,
   D3D12_DEVICE_LIVE_PIPELINE_STATE = 4,
   D3D12_DEVICE_LIVE_BLEND_STATE = 5,
   D3D12_DEVICE_LIVE_DEPTH_STENCIL_STATE = 6,
   D3D12_DEVICE_LIVE_RASTERIZER_STATE = 7,
   D3D12_DEVICE_LIVE_ELEMENT_LAYOUT = 8,
   D3D12_DEVICE_LIVE_KIND_COUNT = 9,
};

/* 一次编译的结果（模块文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/）：二进制字节数、
 * 工作组三维与共享内存（workgroup 变量）的字节数。空程序的二进制是 0 字节：
 * 打包器让空程序保持零字节，PanVK 这时不上传代码块。 */
struct d3d12_device_shader_info {
   uint32_t binary_size;
   uint32_t workgroup_x;
   uint32_t workgroup_y;
   uint32_t workgroup_z;
   uint32_t shared_size;
};

/* 一次图形编译的结果（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/ 与
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）：两段的二进制与共享内存字节数、有没有
 * 片元段、顶点段是否写点大小、两个阶段是否写内存、顶点段是否多编了软件变体、
 * 编译所用设备的写内存特性，以及片元段的五项。顶点段的两项取实际绘制的硬件变体；
 * 没有片元段时片元的两项为 0、has_fragment 为假、片元段的五项与片元段写内存一位
 * 全为假。管线打开了深度范围测试而没有像素着色器时，后端补一份只有序言的空片元
 * 着色器，这时 has_fragment 为真而片元段的五项仍为假。
 * vertex_writes_point_size 为假表示绘制点图元时按 1.0 补缺省点大小，编译不为它补
 * 指令。片元段的五项取编译结果的 pan_shader_info.fs，含义见 PanVK 一侧的
 * struct panvk_d3d12_gfx_shader_info：写深度（含保守方向，只有一位）、写模板、
 * 写覆盖、按采样执行、显式提前深度测试。另有一位记提前深度测试是否被深度范围
 * 测试的变体去掉（fragment_early_fragment_tests_dropped）。
 * 写内存的三项与顶点段的软件变体取编译结果，与启用特性无关；
 * vertex_stores_and_atomics 是编译所用设备的启用特性里
 * vertexPipelineStoresAndAtomics 的取值，随摘要交回供图形管线状态判定（见
 * PanVK 一侧的同名结构）。 */
struct d3d12_device_gfx_shader_info {
   uint32_t vertex_binary_size;
   uint32_t fragment_binary_size;
   uint32_t vertex_shared_size;
   uint32_t fragment_shared_size;
   /* 描述符集与推送常量的阶段掩码：顶点管线是 VK_SHADER_STAGE_ALL_GRAPHICS
    * （0x1f），网格管线另含任务与网格两位（0xdf）。管线状态把它交给绑定入口
    * （cmd_bind_heap_sets 与 cmd_push_root）。 */
   uint32_t stage_mask;
   bool has_fragment;
   bool vertex_writes_point_size;
   bool vertex_writes_memory;
   bool vertex_software_variant;
   bool vertex_stores_and_atomics;
   bool fragment_writes_depth;
   bool fragment_writes_stencil;
   bool fragment_writes_coverage;
   bool fragment_sample_shading;
   bool fragment_early_fragment_tests;
   /* 深度范围测试的变体去掉了片元段的 [earlydepthstencil]：管线打开了深度范围
    * 测试、深度写打开（DepthEnable 与 DepthWriteMask 都为真）而片元段声明了提前
    * 深度测试时为真。建管线状态的一侧按它写一行原因（见
    * d3d12_pipeline_gfx.c）。为假表示没有去掉。 */
   bool fragment_early_fragment_tests_dropped;
   bool fragment_writes_memory;
};

/* 一次图像查询交回的量，与 PanVK 一侧的 struct panvk_d3d12_image_info 同口径
 * （模块文档 rk3588gpu-win/docs/d3d12/textures/image-interop/）：size 是各平面合起来的总字节
 * 数，alignment 是图像对内存对象的对齐要求（PanVK 对非稀疏图像一律 4096），
 * layout 是 PanVK 选出的布局类别（D3D12_IMAGE_LAYOUT_* 的单个类别位），
 * plane_count 是平面数（带模板的深度格式为 2）。
 *
 * modifier 是 PanVK 为这个描述选出的修饰符原值，共享的纹理按它重建
 * （D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER）并记进描述块。
 * shared_layout_match 回答这张图像的布局与两个前端共用的布局函数
 * （pan_wddm_shared_layout）算出的布局是否逐级逐平面相同（偏移、行距、层距与
 * 总大小）；为假时 shared_layout_diff 是第一处不同的字段名（英文静态字符串），
 * 为真时为空。只有相同才置描述块的跨 API 位；打开共享纹理时也要求它为真（打开方
 * 按共用布局函数重算布局与描述块核对，前提是建成的图像就是那份布局）。 */
struct d3d12_texture_info {
   uint64_t size;
   uint64_t alignment;
   uint32_t layout;
   uint32_t plane_count;
   uint64_t modifier;
   bool shared_layout_match;
   const char *shared_layout_diff;
};

/* 一个子资源的布局，与 struct panvk_d3d12_subresource_info 同口径：offset 是子
 * 资源数据在图像里的偏移（相对图像起点，不含图像绑在内存对象里的偏移）；
 * row_pitch 在 AFBC 时按超级块计；afbc_header_offset 与 afbc_header_size 只在
 * PanVK 选出 AFBC 时非 0，区间从子资源起点到载荷起点。 */
struct d3d12_texture_subresource_info {
   uint64_t offset;
   uint64_t size;
   uint64_t row_pitch;
   uint64_t depth_pitch;
   uint64_t array_pitch;
   uint64_t afbc_header_offset;
   uint64_t afbc_header_size;
};

/* 一个格式的能力，与 PanVK 一侧的 struct panvk_d3d12_format_features 同口径：
 * optimal_tiling 与 linear_tiling 是最优与线性 tiling 的特性位，buffer 是缓冲的
 * 特性位，三者取值同 VkFormatFeatureFlags2；sample_counts 是二维最优图像的采样数
 * 掩码，取值同 VkSampleCountFlags。本头不引 Vulkan 头，字段用整数。 */
struct d3d12_format_features {
   uint64_t optimal_tiling;
   uint64_t linear_tiling;
   uint64_t buffer;
   uint32_t sample_counts;
};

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

/* 图像之间的一次 blit 区域（后端表"呈现"一节用）。字段对应 Vulkan 的
 * VkImageBlit2：两端的子资源层与各自的矩形。矩形用两个角点表示，rect[0] 是
 * 起点、rect[1] 是终点（终点不含在矩形内），宽与高就是两个角点的差；二维
 * Blt 的 z 取 0 与 1。两端的宽高可以不同，这就是拉伸与缩小。 */
struct d3d12_present_image_blit {
   uint32_t src_aspects;      /* D3D12_IMAGE_ASPECT_*，只有一位 */
   uint32_t src_mip_level;
   uint32_t src_base_array_layer;
   uint32_t src_layer_count;
   int32_t src_rect[2][3];    /* 源矩形的起点与终点：x、y、z */
   uint32_t dst_aspects;
   uint32_t dst_mip_level;
   uint32_t dst_base_array_layer;
   uint32_t dst_layer_count;
   int32_t dst_rect[2][3];    /* 目的矩形的起点与终点：x、y、z */
};

/* 一次间接执行要改的状态（后端表"绘制"一节的 cmd_draw_indirect_state 与"命令"一节的
 * cmd_dispatch_indirect_state 用；模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）。
 * 前端按命令签名把每一条命令要改的状态解成一项一项，交给后端在 CPU 上逐条展开。
 *
 * 补丁表的一项说从这一条命令的参数里读哪个字、写到哪里。src_offset 是这一项的参数
 * 在一条命令里的字节偏移（D3D12 的参数按存入的次序紧凑排列），dst 按种类解释：
 * PUSH32 与 INCR 是推常量的双字号，VB 是顶点缓冲的槽号，IB 不用（一个签名最多一个
 * 索引缓冲）。reserved 写 0。项按一条命令里的参数次序排列，最多
 * D3D12_ISTAT_MAX_OPS 项；表由调用方在录制期间持有，只在这一次调用期间读取。
 *
 * zero_vb 与 zero_vb_size 是设备级全零顶点缓冲（签名把某个顶点槽的地址写成 0 时的
 * 空视图），zero_formats 按属性位置号给出这些槽上改用的取零格式（VkFormat 的取值；
 * 本头不引 Vulkan 头，按 32 位无符号整数传）。restart16 与 restart32 是签名改索引
 * 缓冲时 16 位与 32 位两遍的图元重启开关。
 *
 * 本头不引 Vulkan 头：PanVK 一侧另有对应的两个结构（panvk_d3d12.h 的
 * struct panvk_d3d12_istat_op 与 struct panvk_d3d12_istat_desc）。补丁项按指针整体
 * 交给 PanVK，两份逐字节相同，由编译期断言核对；补丁描述在转接处逐字段换算
 * （d3d12_panvk_backend.h 的 d3d12_panvk_istat_desc），不要求布局相同：zero_vb 在
 * 这里是不透明指针，PanVK 一侧是 VkBuffer，32 位目标上两者宽度不同。 */
#define D3D12_ISTAT_PUSH32 1u
#define D3D12_ISTAT_INCR 2u
#define D3D12_ISTAT_VB 3u
#define D3D12_ISTAT_IB 4u

/* 补丁表的项数上限：与 PanVK 一侧的 PANVK_D3D12_ISTAT_MAX_OPS 相同。 */
#define D3D12_ISTAT_MAX_OPS 128u

/* zero_formats 的项数：与顶点属性位置号的个数相同（D3D12 与 Vulkan 的顶点输入都是
 * 32 项）。 */
#define D3D12_ISTAT_ZERO_FORMAT_COUNT 32u

struct d3d12_istat_op {
   uint32_t kind;       /* D3D12_ISTAT_* */
   uint32_t src_offset; /* 这一项的参数在一条命令里的字节偏移 */
   uint32_t dst;        /* 推常量的双字号、顶点缓冲的槽号；索引缓冲不用 */
   uint32_t reserved;   /* 写 0 */
};

struct d3d12_istat_desc {
   uint32_t op_count;
   const struct d3d12_istat_op *ops;
   bool restart16;
   bool restart32;
   void *zero_vb; /* 设备级全零顶点缓冲（VkBuffer，按不透明指针传） */
   uint64_t zero_vb_size;
   uint32_t zero_formats[D3D12_ISTAT_ZERO_FORMAT_COUNT];
};

/* 查询类型（后端表 query_pool_create 与查询堆用）。取值与 Vulkan 的 VkQueryType
 * 相同：遮挡 0、管线统计 1、时间戳 2、流输出统计 1000028004。前端不引 Vulkan 头，
 * 四个取值在这里写出；与 Vulkan 枚举相等由 d3d12_cmd_panvk.c 的编译期断言核对。
 * D3D12 的 BINARY_OCCLUSION 查询与 OCCLUSION 查询共用遮挡类型的池，因此这里没有
 * 单独一项。流输出统计的池收四种流的查询类型
 * （D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0～3），流号随开始与结束查询的 stream
 * 参数交给后端。 */
#define D3D12_QUERY_KIND_OCCLUSION 0u
#define D3D12_QUERY_KIND_PIPELINE_STATISTICS 1u
#define D3D12_QUERY_KIND_TIMESTAMP 2u
#define D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM 1000028004u

/* 流输出表（d3d12_so_rules.h 的 struct d3d12_so_plan）。建图形管线状态时按声明与
 * 源阶段的输出签名算出，交编译入口；本头只存与传这个指针，不引规则头，也不解
 * 引用。表为空表示这条管线没有流输出。 */
struct d3d12_so_plan;

/* 设备后端：建设备时依次调的四项与它们的逆操作（模块文档
 * rk3588gpu-win/docs/d3d12/backend/device-mode/）：建 kmod 设备（运行时回调 → 传输 → 内核设备）、
 * 建内部 PanVK 实例、由该 kmod 设备建内部物理设备、建内部逻辑设备。实现是
 * d3d12_device_panvk.c 里的 d3d12_device_backend_panvk。
 *
 * 建成的对象填进设备对象的对应指针；逆操作在该指针为 NULL 时什么也不做，因此
 * 拆除时四项可以无条件按相反次序调用。着色器的拆绑定布局一项同样可以无条件调用：
 * 没建过时什么也不做。
 *
 * address_reserve 在逻辑设备的 GPU 地址分配器里预留一段地址（运行时要求的
 * pReserveRanges）。建设备时它在内部逻辑设备之后、内部绑定布局之前调一次一条，
 * 此后不再调用。返回假表示这一段没有预留成功（主地址堆里已被分出去，或取值不合
 * 法）：调用方使建设备失败并返回 E_INVALIDARG——运行时要求留空的地址必须真的留
 * 空，否则重放类工具按原地址放下的资源会撞上之后分出去的地址。
 *
 * address_range 读出逻辑设备 GPU 地址堆的区间（起点与长度），建堆之前用
 * d3d12_heap_rules.h 的容纳判定拒绝放不下的堆（模块文档 memory/gpu-va/）。返回假
 * 表示逻辑设备不在或地址堆为空，调用方跳过判定，由后端导入拒绝。
 *
 * gpu_info 读出建成设备的 GPU 参数，供建成行使用。内部物理设备或逻辑设备不在时
 * 返回假，调用方写一行原因后仍返回成功：这五个字段只进日志，不参与设备是否可用。
 *
 * 内存一节把 PanVK 一侧的内存入口（模块文档
 * rk3588gpu-win/docs/d3d12/memory/memory-interop/ 与 rk3588gpu-win/docs/d3d12/memory/offer-reclaim/）交给前端：
 * 导入运行时分配、按给定地址导入（重建用）、释放内存对象、映射与解除映射、在内存
 * 对象上建缓冲与拆缓冲、让出与收回时更新 BO 的状态、按借来的分配打开别的进程或
 * 另一种 API 建的分配、改这块分配在分配日志里的属主。
 * 实现是 d3d12_memory_panvk.c 里的对应函数，它们只做
 * 类型转换与返回码折算，随后调 panvk_d3d12_internal_memory_import 等入口。
 *
 * 内存对象与缓冲句柄按不透明指针传递：内存对象是 PanVK 的 VkDeviceMemory，缓冲是
 * VkBuffer。前端只存与传，不解引用；本头不引 Vulkan 头，理由同上面的四个对象。
 *
 * 返回码：成功 S_OK；内存不足（VK_ERROR_OUT_OF_HOST_MEMORY、
 * VK_ERROR_OUT_OF_DEVICE_MEMORY）折算成 E_OUTOFMEMORY，其余失败折算成 E_FAIL。
 * 失败原因由 PanVK 一侧写出，本表只回答返回码。本节各项在建设备之后、拆逻辑设备
 * 之前调用；dev 或 dev->logical_device 为空时返回 E_FAIL 并写一行原因。
 *
 * memory_import 的 runtime_residency 回答这块分配的驻留归谁：为真时归 D3D12
 * 运行时（带运行时堆句柄的堆、着色器可见描述符堆的内嵌堆），kmod 第一次映射
 * 时不驻留；为假时（驱动内部的堆）kmod 在第一次映射时驻留。规则见模块文档
 * rk3588gpu-win/docs/d3d12/memory/residency/ 的"驻留归属"。memory_open 打开的分配一律归运行时。
 *
 * memory_open 导进的是别的进程或另一种 API 建、运行时已经打开的分配：BO 借用
 * （kmod 侧的 owned 为假），不按资源句柄接管，前端不得对这块分配调
 * pfnDeallocateCb；no_mmap 为真时不给它建 CPU 映射（分配不是 CPU 可访问的）。
 * 打开成功的分配归调用方，用 memory_free 释放，与导入的分配同一条路径。
 *
 * memory_set_log_owner 改这块分配在分配日志里的属主：0 表示不再是哪个资源，
 * 非 0 是运行时私有内存里那个对象的地址（D3D12 堆、资源、描述符堆或查询堆的
 * pDrvPrivate）。PanVK 一侧取 BO 调 pan_wddm_kmod_bo_set_owner，有变化时由 kmod
 * 打旧值的解除与新值的映射两条事件（模块文档 rk3588gpu-win/docs/d3d12/integration/etw-markers/
 * 与 rk3588gpu-win/docs/kmd/diagnostics/etw/design.md）。表项为空时前端不动作。
 *
 * memory_offer 的 *out_newly_offered 回答这次是不是刚刚从"没让出"变成"已让出"：
 * 本来就让出的回假。让出与收回的对象级流程在 d3d12_residency.c，后端只转给
 * PanVK 与 kmod。
 *
 * 着色器一节（模块文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/）：建内部绑定布局、拆
 * 内部绑定布局、编译计算着色器、销毁着色器对象。前两项在建设备的第 5 步与拆除的
 * 最前面调用。四套布局由后端保存，前端不持有句柄：编译入口按设备对象取用，因此
 * 编译要在第 5 步之后、拆布局之前调用。编译结果（着色器对象）以不透明指针交回，
 * 销毁时原样传回。spirv 指向 spirv_size 字节的 SPIR-V 码流，entry_point 是码流里
 * 的入口名，push_constant_size 是推常量的字节数（0 表示没有）。失败原因由 PanVK
 * 一侧写出，本节各项只回答返回码；编译成功时 out_shader 与 out_info 交出结果，失败
 * 时两者不动。编译的返回码：成功 S_OK，内存不足 E_OUTOFMEMORY，码流声明了内部设备
 * 不报告的 SPIR-V 能力 E_NOTIMPL，其余 E_FAIL；图形编译相同。实现是
 * d3d12_shader_panvk.c 里的对应函数。
 *
 * 图形着色器两项（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/ 与
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）：各段一起编译与一起销毁。
 * gfx_shader_compile 收七份 SPIR-V 与它们的入口名，两种管线互斥：顶点管线有
 * 顶点段（必须有），外壳段与域段成对（都给或都不给，D3D12 的细分只在两段同时
 * 存在时启用），几何段与片元段各由自己的 entry_point 是否为空选择；网格管线有
 * 网格段（必须有）与可选的任务段、片元段，没有顶点、外壳、域与几何段（网格段
 * 与顶点段互斥，任务段只能在网格段给出时给出）。为空表示这条管线没有该阶段，
 * 此时它的 spirv 为空、spirv_size 为 0。给出的各段在同一次调用里链接。编译
 * 所需的状态子集按 D3D12 的原值传入：topology_type 是
 * D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE 的取值，render_target_formats 的 0 到
 * render_target_count-1 项是 DXGI_FORMAT 的取值，sample_count 是光栅化采样数（没有
 * 附件的管线取 d3d12_fsc_rules.h 定下的无附件采样数，其余取 SampleDesc.Count），
 * forced_sample_count 是图形管线状态的强制采样数（0 表示不强制，只收 0、1、4、8、
 * 16；大于 1 且有非空颜色渲染目标时片元段按加宽的覆盖掩码编，后端的实现即 PanVK 的
 * panvk_d3d12_gfx_state::forced_sample_count），
 * alpha_to_coverage_enable 取自混合描述的 AlphaToCoverageEnable，wireframe 是光栅化
 * 描述的填充模式为线框（只有线框时顶点段才为多边形模式多编软件变体）。
 * geometry_patch_vertices 是几何段以未细分的补丁为输入时的控制点数（1～32，见
 * d3d12_shader_dxil.h 的 geometry_patch_vertices），其余管线为 0；这时
 * topology_type 是补丁（4）而没有外壳与域段。换算成 VkFormat、
 * VkPrimitiveTopology 与 VkSampleCountFlagBits 是后端一侧的事（本头不引 Vulkan
 * 头）。so 是流输出表（d3d12_so_rules.h），为空表示这条管线没有流输出；非空时
 * 后端在最后一个光栅化前的阶段按它建流输出信息，编出的二进制与不带流输出时不同。
 * 表项的目标越出 enum d3d12_so_target 的取值范围（0～6）时本项在前端一侧写一行
 * 原因、返回 E_INVALIDARG，不调后端。vi 是视图实例化参数（本节上面的
 * struct d3d12_gfx_view_instancing），为空表示这条管线不做视图实例化；非空时
 * 后端按 view_mask 选编译的视图掩码（逐视图展开的一份为 0）、把两张表填进特化
 * 常量（viewport_output 为真时才有视口表）、layer 非 0 时让最后一个光栅化前的
 * 阶段写这个层号；view_mask 非 0 而带几何段或外壳与域段、内部设备不报相应的
 * 多视图特性时由后端写原因拒绝。depth_bounds 为真表示图形管线状态打开了
 * DepthBoundsTestEnable 且有深度附件格式（DSVFormat 不是 UNKNOWN），后端给片元
 * 段编一份带序言的变体，没有像素着色器时补一份只有序言的空片元着色器；
 * depth_write_enable 是管线状态的深度写入（DepthEnable 与 DepthWriteMask 都为真），
 * 序言据此去掉片元段的提前深度测试；depth_format 是 DSVFormat 的 DXGI_FORMAT 原值，
 * 为 UNKNOWN 时不加序言。三者为假与 0 时编译路径与没有它们时逐条相同。成功时
 * 交回各段的不透明指针（缺席的阶段对应的
 * 指针为空）与摘要；摘要的 stage_mask 是描述符集与推送常量应使用的阶段掩码：
 * 顶点管线是 VK_SHADER_STAGE_ALL_GRAPHICS（0x1f），网格管线另含任务与网格两位
 * （0xdf）。primitive_inputs 与 primitive_input_count 是网格管线的像素段按图元
 * 取值的输入（阶段链接的像素键里标成每图元的项，最多 32 项；顶点管线传空与 0），
 * 后端在像素段的 NIR 上把这些输入标成 per_primitive。失败原因由 PanVK 一侧写出，
 * 本项只回答返回码。
 * gfx_shader_destroy 按 PanVK 建出各段的
 * 次序收回，任务、网格、外壳、域、几何与片元段可以为空。两项同样在建设备之后、
 * 拆逻辑设备之前调用。实现是 d3d12_shader_panvk.c。
 */

/* 稀疏一节（模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/ 与
 * rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）的前端结构与块大小。取值与 PanVK 一侧的
 * panvk_d3d12.h 同口径：块是 D3D12 的 64 KiB，缓冲的段与块数按字节数取整；图像
 * 的块形状与 mip 尾由 PanVK 回答（D12-TILE 的规则头按标准块形状算块号空间）。
 * 句柄在这里按 void * 传（VkBuffer、VkImage、VkDeviceMemory），不透明。 */
#define D3D12_SPARSE_TILE_BYTES 65536ull

/* 稀疏缓冲的建立结果：段起点与块数（字节数按 64 KiB 向上取整，最后一块可以只含
 * 部分有效字节）。 */
struct d3d12_sparse_buffer_info {
   uint64_t address;
   uint64_t tile_count;
};

/* 一张稀疏驻留二维图像的布局：块形状（像素）、standard 与否、mip 尾的四项
 * （相对段起点）、SINGLE_MIPTAIL 位与每切片打包块数（mip 尾大小按 64 KiB 取整）。 */
struct d3d12_sparse_image_layout {
   uint32_t granularity_width;
   uint32_t granularity_height;
   uint32_t granularity_depth;
   bool standard;
   bool single_miptail;
   uint32_t mip_tail_first_lod;
   uint64_t mip_tail_size;
   uint64_t mip_tail_offset;
   uint64_t mip_tail_stride;
   uint64_t packed_tiles_per_slice;
};

/* 一个格式与采样数能不能按稀疏驻留二维图像建，供 TILED 格式位与平铺多重采样
 * 质量档。supported 为假时其余字段为 0。 */
struct d3d12_sparse_format_props {
   bool supported;
   bool standard;
   uint32_t granularity_width;
   uint32_t granularity_height;
   uint32_t granularity_depth;
};

/* 物理设备的稀疏特性报告（层级判定用），六项都是报告的原值。 */
struct d3d12_sparse_features {
   bool sparse_binding;
   bool sparse_residency_buffer;
   bool sparse_residency_image_2d;
   bool residency_standard_2d_block_shape;
   bool sparse_residency_4_samples;
   bool filter_minmax_single_component_formats;
};

/* 一项不透明区间的绑定：对象段内的字节偏移与长度、内存对象与偏移。缓冲的块与
 * 图像的 mip 尾都用这一种。memory 为空表示未驻留（PanVK 映到设备的黑洞）。 */
struct d3d12_sparse_opaque_bind {
   uint64_t resource_offset;
   uint64_t size;
   void *memory;
   uint64_t memory_offset;
};

/* 一项图像区域的绑定：子资源、像素偏移与单切片范围、内存对象与偏移。 */
struct d3d12_sparse_image_bind {
   void *memory;
   uint64_t memory_offset;
   uint32_t mip_level;
   uint32_t array_layer;
   uint32_t offset_x;
   uint32_t offset_y;
   uint32_t offset_z;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
};

/* 一个对象的一批绑定。buffer 与 image 恰好一个非空；两个数组按个数给出。what
 * 是发起这批绑定的 DDI 入口名（例如 "pfnExecuteCommandLists"），后端写原因行时
 * 用作前缀；为空时按 "sparse bind" 写。同一批绑定可以出自几个入口（保留资源的
 * 零页绑定在第一个进入的队列入口里执行），前缀因此由调用方给出。 */
struct d3d12_sparse_bind {
   void *buffer;
   void *image;
   const struct d3d12_sparse_opaque_bind *opaque;
   uint32_t opaque_count;
   const struct d3d12_sparse_image_bind *image_binds;
   uint32_t image_bind_count;
   const char *what;
};

/* 光线追踪一节（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）的前端结构。与
 * panvk_d3d12.h"光线追踪"一节的同形结构逐字段换算，字段与取值的约定见那一节
 * 的说明；构建的中立描述是 d3d12_rt_rules.h 的 struct d3d12_rt_build_desc（这里
 * 只按指针使用，不解引用）。加速结构的位置 loc：buffer 是前端经地址查找表换出
 * 的堆后端缓冲句柄（不透明指针），offset 是堆内的偏移，size 是堆的大小。 */
struct d3d12_rt_build_desc;

#define D3D12_RT_IDENTIFIER_BYTES 32

/* 一个加速结构在堆缓冲里的位置。 */
struct d3d12_rt_build_loc {
   void *buffer;
   uint64_t offset;
   uint64_t size;
};

/* 取构建大小的三项结果：结构本体、构建草稿与更新草稿的大小。 */
struct d3d12_rt_build_sizes {
   uint64_t result_size;
   uint64_t build_scratch_size;
   uint64_t update_scratch_size;
};

/* 一项构建后信息：类型与目的缓冲里的偏移。info_type 取
 * d3d12_rt_postbuild_info_type 的取值（DDI 的枚举值），目标字节数随类型是 8、
 * 8、16、8。 */
struct d3d12_rt_postbuild_info {
   unsigned info_type;
   void *dest_buffer;
   uint64_t dest_offset;
};

/* 一次构建的参数：中立描述、目标与草稿的位置、更新的源（update 为假时 buffer
 * 为空）与随构建一起发的内联构建后信息（数组只在调用期间读取）。 */
struct d3d12_rt_build_args {
   const struct d3d12_rt_build_desc *desc;
   struct d3d12_rt_build_loc dest;
   struct d3d12_rt_build_loc scratch;
   struct d3d12_rt_build_loc src;
   uint32_t postbuild_count;
   const struct d3d12_rt_postbuild_info *postbuilds;
};

/* 一次拷贝的参数。mode 取 d3d12_rt_copy_mode 的中立编号：克隆与压缩两侧都是加速
 * 结构，序列化的目的是内存地址（dst_address）、反序列化的源是内存地址
 * （src_address），另一侧的 loc 不读、写 0。工具可视化（中立编号 4）的源是加速
 * 结构，目的是内存一侧的地址（dst_address），dst_as 另给出目的缓冲、偏移与缓冲从
 * 偏移起的余下字节数：此时 dst_as.size 就是这个余下字节数，不是缓冲的总大小（解码
 * 大小只有加速结构头部知道，写不写得下由后端按它判）。 */
struct d3d12_rt_copy_args {
   unsigned mode;
   struct d3d12_rt_build_loc src_as;
   struct d3d12_rt_build_loc dst_as;
   uint64_t src_address;
   uint64_t dst_address;
};

/* 一次构建后信息的参数：一份类型与目的地、多个源（DDI 的一次调用一个类型、
 * NumSourceAccelerationStructures 个源）。 */
struct d3d12_rt_postbuild_args {
   unsigned info_type;
   void *dest_buffer;
   uint64_t dest_offset;
   uint32_t source_count;
   const struct d3d12_rt_build_loc *sources;
};

/* 一份 OMM 数组构建的中立描述用 d3d12_rt_rules.h 的
 * struct d3d12_rt_omm_build_desc（本头在文件开头包含它）：26 个"细分级 × 格式"
 * 组的项数、总项数，以及输入缓冲与逐项描述的 GPU 地址与步长。 */

/* 一次 OMM 数组构建的参数：中立描述、目标与草稿的位置与随构建一起发的内联
 * 构建后信息（OMM 数组不更新，没有源）。 */
struct d3d12_rt_omm_build_args {
   const struct d3d12_rt_omm_build_desc *desc;
   struct d3d12_rt_build_loc dest;
   struct d3d12_rt_build_loc scratch;
   uint32_t postbuild_count;
   const struct d3d12_rt_postbuild_info *postbuilds;
};

/* 光追管线一节（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）的前端结构：与
 * panvk_d3d12.h"光追管线"一节的同形结构逐字段换算，取值与约束见那一节的说明。阶段
 * 按 SPIR-V 交（码流、长度与入口名），组的下标是阶段数组的下标，四套描述符集布局按
 * 不透明指针交（前端按不透明句柄持有，见 d3d12_panvk_layouts.h）。 */

/* 四套描述符集布局的个数（与 PanVK 一侧的 PANVK_D3D12_BINDING_LAYOUT_COUNT 相等，
 * 由 d3d12_device_panvk.c 的编译期断言核对）：第 0 到 2 套是三套堆，第 3 套是当前
 * 状态对象的静态采样器集合。 */
#define D3D12_RT_PIPELINE_SET_COUNT 4

/* 组里没有该阶段时写这个下标（Vulkan 的 VK_SHADER_UNUSED_KHR 同值）。 */
#define D3D12_RT_SHADER_UNUSED 0xFFFFFFFFu

/* 组里取哪一个着色器的栈大小：取值与 VkShaderGroupShaderKHR 相同（通用 0、最近命中
 * 1、任意命中 2、相交 3），由 d3d12_device_panvk.c 的编译期断言核对。 */
enum d3d12_rt_group_shader {
   D3D12_RT_GROUP_SHADER_GENERAL = 0,
   D3D12_RT_GROUP_SHADER_CLOSEST_HIT = 1,
   D3D12_RT_GROUP_SHADER_ANY_HIT = 2,
   D3D12_RT_GROUP_SHADER_INTERSECTION = 3,
};

/* 一个阶段的中立描述。stage 是六个光追阶段之一的阶段位（光线生成 0x100、任意命中
 * 0x200、最近命中 0x400、未命中 0x800、相交 0x1000、可调用 0x2000）；spirv 与
 * spirv_size 是翻译库译出的一段码流；entry_point 是码流里的入口名（恒为 main）。 */
struct d3d12_rt_stage {
   unsigned stage;
   const void *spirv;
   uint64_t spirv_size;
   const char *entry_point;
};

/* 一个着色器组的中立描述。type 是组类型的原值（通用 0、三角形命中组 1、程序化命中组
 * 2）；四个下标是阶段数组的下标，组里没有该阶段时写 D3D12_RT_SHADER_UNUSED。 */
struct d3d12_rt_group {
   unsigned type;
   uint32_t general;
   uint32_t closest_hit;
   uint32_t any_hit;
   uint32_t intersection;
};

/* 建光追管线与管线库时带的三位置：管线配置的三个标志换成的中立编号。
 *
 * 两个跳过图元的标志（DDI 的 D3D12DDI_RAYTRACING_PIPELINE_FLAG_SKIP_TRIANGLES 0x100
 * 与 ..._SKIP_PROCEDURAL_PRIMITIVES 0x200）取值与 Vulkan 的
 * VK_PIPELINE_CREATE_RAY_TRACING_SKIP_TRIANGLES_BIT_KHR（0x1000）和
 * ..._SKIP_AABBS_BIT_KHR（0x2000）相同，同值由 d3d12_device_panvk.c 的编译期断言
 * 核对，PanVK 一侧按原值或进建管线的 flags（panvk_nir_rt_pipeline.c 按这两位去掉
 * 对应的遍历回调）。
 *
 * 不透明度微图一项（DDI 的 ..._ALLOW_OPACITY_MICROMAPS_0110 0x400）取 Vulkan 的
 * VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT，即 bit 24 = 0x1000000
 * [参考: <M>/src/vulkan/registry/vk.xml:26079]。两个取值不同（D3D12 是 0x400、
 * Vulkan 是 bit 24），所以这里存的是换算之后的 Vulkan 位，由状态的建立入口按名字换
 * （d3d12_rt_state_object.c 的 rtso_create_flags），不能按位掩码原样下传。 */
#define D3D12_RT_CREATE_SKIP_TRIANGLES 0x1000u
#define D3D12_RT_CREATE_SKIP_AABBS 0x2000u
#define D3D12_RT_CREATE_OPACITY_MICROMAP 0x1000000u

/* 一条光追管线或一条管线库的中立描述。stages 与 groups 的个数按 stage_count、
 * group_count 给出；is_library 为真时建成管线库，libraries 是链接进来的库（个数按
 * library_count）；push_constant_size 是推常量范围的字节数（0 表示没有推常量）；
 * max_payload_size 与 max_hit_attribute_size 是库接口的两个上限，都为 0 时不给库
 * 接口。create_flags 是建管线时带的三位置（D3D12_RT_CREATE_*：两个跳过图元标志与
 * 不透明度微图），状态对象建的每一条后端管线与管线库都带同样的位。数组与四套布局只在
 * 调用期间读取。 */
struct d3d12_rt_pipeline_desc {
   uint32_t stage_count;
   const struct d3d12_rt_stage *stages;
   uint32_t group_count;
   const struct d3d12_rt_group *groups;
   uint32_t max_recursion_depth;
   bool is_library;
   uint32_t library_count;
   const void *const *libraries;
   const void *set_layouts[D3D12_RT_PIPELINE_SET_COUNT];
   uint32_t push_constant_size;
   uint32_t max_payload_size;
   uint32_t max_hit_attribute_size;
   uint32_t create_flags;
};

/* 一块着色器表的中立描述（与 panvk_d3d12.h 的同形结构逐字段相同）：address 是首条
 * 记录的 GPU 地址，size 是表的字节数，stride 是记录之间的步长（0 表示只有一条记录）。 */
struct d3d12_rt_region {
   uint64_t address;
   uint64_t size;
   uint64_t stride;
};

/* 一次 TraceRays 的中立描述：四块着色器表与三维线程数。光线生成区不给步长，后端录制
 * 时取它的大小；其余三块的步长由前端按状态对象的命中组表算出后原样交下去。 */
struct d3d12_rt_trace_rays {
   struct d3d12_rt_region raygen;
   struct d3d12_rt_region miss;
   struct d3d12_rt_region hit;
   struct d3d12_rt_region callable;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
};

/* PanVK 一侧的每图元像素输入结构（panvk_d3d12.h）：后端表的图形编译只按指针
 * 使用它，本头不引 PanVK 的头。 */
struct panvk_d3d12_gfx_primitive_input;

struct d3d12_device_backend {
   HRESULT (*kmod_device_create)(struct d3d12_device *dev);
   void (*kmod_device_destroy)(struct d3d12_device *dev);
   HRESULT (*instance_create)(struct d3d12_device *dev);
   void (*instance_destroy)(struct d3d12_device *dev);
   HRESULT (*physical_device_create)(struct d3d12_device *dev);
   void (*physical_device_destroy)(struct d3d12_device *dev);
   HRESULT (*logical_device_create)(struct d3d12_device *dev);
   void (*logical_device_destroy)(struct d3d12_device *dev);
   /* 设备级全零顶点缓冲：只从逻辑设备的地址分配器取一块 64 字节的缓冲，不碰别的
    * 对象。步表把它排在预留地址范围之后（见 d3d12_device.c 的 steps[]），因此它
    * 取到的地址不会落进运行时要求留空的窗口；建不成时建设备失败。
    *
    * 它的逆操作没有单独一项：零顶点缓冲归逻辑设备所有，
    * logical_device_destroy 按 present kit → 零顶点缓冲 → 逻辑设备的次序一并拆
    * 掉，即"逻辑设备、零顶点缓冲"两步的逆序仍是"零顶点缓冲、逻辑设备"。 */
   HRESULT (*zero_vertex_buffer_create)(struct d3d12_device *dev);
   bool (*address_reserve)(struct d3d12_device *dev, uint64_t address,
                           uint64_t size);
   bool (*address_range)(struct d3d12_device *dev, uint64_t *out_start,
                         uint64_t *out_size);
   bool (*gpu_info)(struct d3d12_device *dev,
                    struct d3d12_device_gpu_info *info);
   HRESULT (*memory_import)(struct d3d12_device *dev, uint32_t h_allocation,
                            void *h_rt_resource, uint64_t size,
                            uint64_t va_alignment, uint32_t vk_memory_properties,
                            bool runtime_residency, void **out_memory,
                            uint64_t *out_address, bool *out_allocation_owned);
   void (*memory_free)(struct d3d12_device *dev, void *memory);
   HRESULT (*memory_map)(struct d3d12_device *dev, void *memory,
                         void **out_ptr);
   HRESULT (*memory_unmap)(struct d3d12_device *dev, void *memory);
   HRESULT (*buffer_create)(struct d3d12_device *dev, void *memory,
                            uint64_t offset, uint64_t size, void **out_buffer,
                            uint64_t *out_address);
   void (*buffer_destroy)(struct d3d12_device *dev, void *buffer);
   HRESULT (*memory_offer)(struct d3d12_device *dev, void *memory,
                           bool *out_newly_offered);
   HRESULT (*memory_reclaim)(struct d3d12_device *dev, void *memory);
   /* 打开一项：把运行时已经打开的一块分配（别的进程、另一种 API 建的）包成
    * VkDeviceMemory。实现是 d3d12_memory_panvk.c 的 d3d12_panvk_memory_open，
    * 参数与返回码同 memory_import，只多一个 no_mmap（为真时不建 CPU 映射），且
    * 不回答分配管理权：打开的分配始终不归本进程。 */
   HRESULT (*memory_open)(struct d3d12_device *dev, uint32_t h_allocation,
                          uint64_t size, uint64_t va_alignment,
                          uint32_t vk_memory_properties, bool no_mmap,
                          void **out_memory, uint64_t *out_address);
   /* 分配日志的属主：把内存对象背后 BO 的属主改成 owner（0 表示不再是哪个资源，
    * 非 0 是运行时私有内存里那个对象的地址）。实现是 d3d12_memory_panvk.c 的
    * d3d12_panvk_memory_set_log_owner；PanVK 一侧调
    * pan_wddm_kmod_bo_set_owner，有变化时由 kmod 打事件 3 与事件 1。 */
   void (*memory_set_log_owner)(struct d3d12_device *dev, void *memory,
                                uint64_t owner);
   /* 按给定地址导入：把这次核心层分配映射到 address（非 0）上，其余参数与返回
    * 码同 memory_import。与 memory_import 的原型差异只在多出的 address（放在
    * size 之后），因此不改 memory_import：它还有编译设备、视频与呈现暂存等调用
    * 方，那些调用不指定地址。
    *
    * 实现是 d3d12_memory_panvk.c 的 d3d12_panvk_memory_import_at；PanVK 一侧按
    * 给定地址取址（panvk_d3d12_internal_memory_import_at 的 fixed_va），取不到
    * 时返回 VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS，前端折算成 E_INVALIDARG（其余
    * 返回码与 memory_import 相同）。地址已被占用与跨预留范围都在这里报出。
    *
    * 建堆入口只在资源描述的 CreateAtVirtualAddress 非 0 时调本项。表项为空（只
    * 编前端库的构建）时写原因返回 E_INVALIDARG，不回退到 memory_import：地址是
    * 抓帧进程里取到的，换一个地址重建出的对象与原对象对不上。 */
   HRESULT (*memory_import_at)(struct d3d12_device *dev, uint32_t h_allocation,
                               void *h_rt_resource, uint64_t size,
                               uint64_t address, uint64_t va_alignment,
                               uint32_t vk_memory_properties,
                               bool runtime_residency, void **out_memory,
                               uint64_t *out_address,
                               bool *out_allocation_owned);
   HRESULT (*binding_layouts_create)(struct d3d12_device *dev);
   void (*binding_layouts_destroy)(struct d3d12_device *dev);
   HRESULT (*shader_compile)(struct d3d12_device *dev, const void *spirv,
                             size_t spirv_size, const char *entry_point,
                             uint32_t push_constant_size, void **out_shader,
                             struct d3d12_device_shader_info *out_info);
   void (*shader_destroy)(struct d3d12_device *dev, void *shader);
   HRESULT (*gfx_shader_compile)(
      struct d3d12_device *dev, const void *vertex_spirv,
      size_t vertex_spirv_size, const char *vertex_entry_point,
      const void *task_spirv, size_t task_spirv_size,
      const char *task_entry_point, const void *mesh_spirv,
      size_t mesh_spirv_size, const char *mesh_entry_point,
      const void *hull_spirv, size_t hull_spirv_size,
      const char *hull_entry_point, const void *domain_spirv,
      size_t domain_spirv_size, const char *domain_entry_point,
      const void *geometry_spirv, size_t geometry_spirv_size,
      const char *geometry_entry_point, const void *fragment_spirv,
      size_t fragment_spirv_size, const char *fragment_entry_point,
      uint32_t push_constant_size, uint32_t topology_type,
      uint32_t geometry_patch_vertices,
      const uint32_t *render_target_formats, uint32_t render_target_count,
      uint32_t sample_count, uint32_t forced_sample_count,
      bool alpha_to_coverage_enable, bool wireframe,
      const struct d3d12_so_plan *so,
      const struct d3d12_gfx_view_instancing *vi,
      bool depth_bounds, bool depth_write_enable, uint32_t depth_format,
      const struct panvk_d3d12_gfx_primitive_input *primitive_inputs,
      uint32_t primitive_input_count,
      void **out_vertex_shader, void **out_task_shader,
      void **out_mesh_shader, void **out_hull_shader,
      void **out_domain_shader, void **out_geometry_shader,
      void **out_fragment_shader,
      struct d3d12_device_gfx_shader_info *out_info);
   void (*gfx_shader_destroy)(struct d3d12_device *dev, void *vertex_shader,
                              void *task_shader, void *mesh_shader,
                              void *hull_shader, void *domain_shader,
                              void *geometry_shader, void *fragment_shader);
   /* 图形能力（d3d12_gfx_caps.h）：内部逻辑设备启用的、图形管线状态翻译与纹理
    * 拷贝用到的特性、细分与顶点输入能力。建图形管线状态时与录纹理之间的拷贝时各调一次，
    * 在建设备之后、拆逻辑设备之前调用。返回假表示逻辑设备不在，out 不动，调用方写原因拒绝。实现是
    * d3d12_device_panvk.c，经 panvk_d3d12.h 的 panvk_d3d12_internal_gfx_caps。 */
   bool (*gfx_caps)(struct d3d12_device *dev, struct d3d12_gfx_caps *out);
   /* 着色器能力（d3d12_shader_caps.h）：内部逻辑设备启用的着色器特性与子组、
    * 反规格化属性（模块文档 rk3588gpu-win/docs/d3d12/sm6/sm-caps/）。建设备时在六步建成之后调
    * 一次，填成判定函数的输入并判一次，结果存进设备对象；之后翻译选项经
    * d3d12_device_shader_caps 读同一份，不再调本项。返回假表示逻辑设备不在或
    * 取不到能力，out 不动，调用方按 6.0 处理并写一行原因。实现是
    * d3d12_device_panvk.c，经 panvk_d3d12.h 的
    * panvk_d3d12_internal_shader_caps。 */
   bool (*shader_caps)(struct d3d12_device *dev,
                       struct d3d12_shader_caps *out);
   /* 适配器的硬件事实（d3d12_caps_rules.h 的 struct d3d12_caps_adapter_hw）：
    * 打开适配器时读到的 GPU 号与核掩码，pfnGetCaps 回答着色器模型用的同一份。
    * 建设备时在 shader_caps 之后调一次，按它算出适配器回答的着色器模型，与设备上
    * 的判定核对。返回 out->valid 是否为真；为假表示适配器没有硬件事实，调用方按
    * 适配器回答 6.0 核对。实现是 d3d12_device_panvk.c，经 d3d12_adapter.h 的
    * d3d12_adapter_hw 读设备上的适配器指针；单测的假后端交回可设置的取值（单测的
    * 适配器句柄是不可解引用的标识值，不能直接读）。 */
   bool (*adapter_hw)(struct d3d12_device *dev,
                      struct d3d12_caps_adapter_hw *out);
   /* 队列一节（模块文档 rk3588gpu-win/docs/d3d12/queues/command-queues/ 与
    * rk3588gpu-win/docs/d3d12/queues/submission/ 与 rk3588gpu-win/docs/d3d12/queues/timestamps/）：建一条
    * PanVK GPU 队列、拆一条、把一批命令缓冲交给它，读内部设备的时间戳频率
    * 与当前计数，以及问 kmod 设备是否已被标成移除。实现是 d3d12_queue_panvk.c
    * 里的对应函数。
    *
    * queue_create 在传输的按队列区段内建队列：先用这条队列的运行时命令队列
    * 句柄调 pan_wddm_xport_d3d12_queue_begin，建完调 _end（模块文档
    * rk3588gpu-win/docs/d3d12/backend/transport/）。priority 取 VkQueueGlobalPriorityKHR 的
    * 取值；建成的队列按不透明指针交回。
    *
    * queue_destroy 拆一条队列；skip_wait 为真时不 CPU 等到最后一个提交点（设备
    * 已移除、前端正在收尾），为假时等，上限 10 秒。queue_submit 把 cmdbufs 一次
    * 交给队列，经 out_point 交出这次提交的信号点。init_query_pools 是本批要初始化
    * 的时间戳查询池（query_pool_create 交出的句柄，init_query_pool_count 个，为 0
    * 时可以为空）：后端在 cmdbufs 之前放一条队列自有的命令缓冲，对每个池整池复位
    * 并逐下标写一次时间戳，与 cmdbufs 在同一次提交里交出（模块文档
    * rk3588gpu-win/docs/d3d12/commands/timestamp-queries/）。初始化录制失败时整批不交，返回码
    * 按下面的规则折算。timestamp_info 读 kmod 设备的频率与当前计数，供队列建成行
    * 使用；取不到时返回假并写原因，前端仍然建队列，建成行的两项写 0。
    *
    * queue_submit 与 queue_destroy 两项的返回码按队列这一节的规则折算：内存不足
    * 折算成 E_OUTOFMEMORY，VK_ERROR_DEVICE_LOST 折算成 DXGI_ERROR_DEVICE_REMOVED，
    * VK_TIMEOUT 折算成 DXGI_ERROR_WAIT_TIMEOUT，其余失败折算成 E_FAIL（原因由
    * PanVK 一侧写出）。只由这两项交回后两个码：提交失败与拆队列时最后一次提交
    * 不再保证完成都说明设备已移除，前端据此置设备的移除标志（模块文档
    * rk3588gpu-win/docs/d3d12/integration/device-removed/）。其余入口仍按原来的折算：queue_create
    * 内存不足折算成 E_OUTOFMEMORY，其余失败折算成 E_FAIL；timestamp_info 返回真假
    * （见下）。init_query_pools 的初始化录制失败由 queue_submit 一并交回，按
    * queue_submit 的规则折算。timestamp_info 返回真假：真表示取到
    * 频率与计数，假表示取不到。device_lost 只读 kmod 设备上的移除标志（不进内核、
    * 不发 Escape），回答设备是否已被标成移除；不调 vk_device_set_lost。
    *
    * 队列建在内部逻辑设备上，而逻辑设备建时不建队列；拆队列必须早于拆逻辑
    * 设备，PanVK 拆设备时看不到这些队列。 */
   HRESULT (*queue_create)(struct d3d12_device *dev,
                           void *h_rt_command_queue, uint32_t priority,
                           void **out_queue);
   HRESULT (*queue_destroy)(struct d3d12_device *dev, void *queue,
                            bool skip_wait);
   HRESULT (*queue_submit)(struct d3d12_device *dev, void *queue,
                           void *const *init_query_pools,
                           uint32_t init_query_pool_count,
                           void *const *cmdbufs, uint32_t count,
                           uint64_t *out_point);
   bool (*timestamp_info)(struct d3d12_device *dev, uint64_t *out_frequency,
                          uint64_t *out_counter);
   bool (*device_lost)(struct d3d12_device *dev);
   /* 带标记的提交（模块文档 rk3588gpu-win/docs/d3d12/integration/etw-markers/）：入参与
    * queue_submit 相同，另带这次提交的标记数据 markers。markers 为空时与
    * queue_submit 逐字节相同；返回码与折算规则同 queue_submit。标记数据挂在这次
    * 提交的最后一个提交包上（PanVK 一侧的分包见提交一节的实现）。 */
   HRESULT (*queue_submit_markers)(struct d3d12_device *dev, void *queue,
                                   void *const *init_query_pools,
                                   uint32_t init_query_pool_count,
                                   void *const *cmdbufs, uint32_t count,
                                   const struct pan_wddm_submit_markers *markers,
                                   uint64_t *out_point);
   /* 绑定一节（模块文档 rk3588gpu-win/docs/d3d12/binding/heap-tables/）：为着色器可见堆建
    * 外部描述符集、拆掉、把四套绑进命令缓冲、写入推常量。实现是
    * d3d12_bind_panvk.c。句柄按不透明指针传递：集合是 VkDescriptorSet，命令
    * 缓冲是 VkCommandBuffer。本头不引 Vulkan 头。
    *
    * set_index 是 0～3。heap_set_create、cmd_bind_heap_sets 与
    * cmd_push_root 的返回码按本表的规则折算：内存不足 E_OUTOFMEMORY，其余失败
    * E_FAIL。失败原因由 PanVK 一侧写出。heap_set_destroy 没有返回值。
    *
    * stages 取 VkShaderStageFlags 的值，传计算阶段、全部图形阶段，或六个光追阶段
    * 之或（0x3f00，光追根签名用计算根参数，集合与推常量落到光追绑定点）。
    * cmd_bind_heap_sets 交四套，第 3 套是根签名的静态采样器集合（模块文档
    * rk3588gpu-win/docs/d3d12/binding/samplers/），根签名没有静态采样器时为空。cmd_push_root 的 push 以双字计，字节数是 dwords 乘 4。 */
   HRESULT (*heap_set_create)(struct d3d12_device *dev, uint32_t set_index,
                              uint64_t gpu_address, void *cpu_address,
                              uint32_t desc_count, void **out);
   void (*heap_set_destroy)(struct d3d12_device *dev, void *set);
   HRESULT (*cmd_bind_heap_sets)(struct d3d12_device *dev, void *cmdbuf,
                                 uint32_t stages, void *const sets[4]);
   HRESULT (*cmd_push_root)(struct d3d12_device *dev, void *cmdbuf,
                            uint32_t stages, const uint32_t *push,
                            uint32_t dwords);
   /* 命令一节（模块文档 rk3588gpu-win/docs/d3d12/commands/cmdbuf-hook/）：建、复位与拆一个
    * PanVK 命令池，从池里取用（含复用句柄）与结束一张命令缓冲，往里录一条全局
    * 内存屏障、一次缓冲拷贝、一次缓冲更新、一次缓冲填充、一次时间戳（先复位
    * 这一个查询再写）、一次查询结果复制（按调用方给的步长），开始与结束一次查询、
    * 绑一个计算着色器，一次直接派发与一次间接派发、一次改状态的间接派发、一次设或
    * 清谓词，绑四个变换反馈缓冲、开始与结束一次变换反馈，另建与拆一个查询池、在
    * 主机上复位查询池的一段。实现是 d3d12_cmd_panvk.c 里的对应函数，
    * 它们只做类型转换与返回码折算，随后调 panvk_d3d12_internal_cmd_pool_create
    * 等入口（panvk_d3d12.h 的"命令"一节；绑定计算着色器的入口在
    * panvk_d3d12_cmd_shader.c，理由见 d3d12/meson.build）。
    *
    * query_pool_create 收查询类型 kind（D3D12_QUERY_KIND_*）与统计位 statistics：
    * 时间戳堆传 D3D12_QUERY_KIND_TIMESTAMP 与 0；遮挡堆传
    * D3D12_QUERY_KIND_OCCLUSION 与 0；两类管线统计堆传
    * D3D12_QUERY_KIND_PIPELINE_STATISTICS 与非 0 的统计位（前 11 位与 Vulkan 的
    * 统计位一一对应）；流输出统计堆传
    * D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM 与 0。cmd_copy_query_results 的
    * stride 是一项结果占的字节数（时间戳与遮挡 8，流输出统计 16，管线统计 88，
    * 管线统计 1 为 112），不是 8 的倍数或小于该查询类型一项结果时后端拒绝并写原因。
    * query_pool_reset 在主机上复位池的一段
    * （vkResetQueryPool，要求内部逻辑设备启用 hostQueryReset）。cmd_begin_query
    * 与 cmd_end_query 录一次查询的开始与结束：precise 置精确位（遮挡查询逐个
    * 样本计数），reset 为真时先复位这一个槽再开始（管线统计在通道外开始，遮挡的
    * 段在通道内开始、复位交给命令池的查询池在主机上做）。stream 是流输出统计的
    * 流号 0～3，其余池必须为 0（不为 0 时后端写原因并拒绝）。
    *
    * cmd_bind_xfb_buffers、cmd_begin_xfb 与 cmd_end_xfb 是变换反馈的三项：四个槽
    * 一次绑（没有绑定的槽传空句柄，后端换成内部设备的 16 字节空缓冲、大小 0）、
    * 带四个计数缓冲开始与结束。句柄与偏移都按不透明指针与 64 位值传。
    *
    * cmd_set_predicate 设上或清掉谓词：buffer 为空即清，否则谓词是 buffer 加
    * offset 处的 32 位值，cover_meta 为真时拷贝、填充、清除与解析经的 meta 作业
    * 同样按谓词跳过（覆盖时图形 meta 的 DONT_CARE 提为 LOAD）。offset 按 4 字节
    * 对齐。谓词值由调用方在设之前解析进这块缓冲，快照因此在 GPU 执行到这条命令
    * 时取得。
    *
    * 池、命令缓冲、查询池、缓冲与着色器句柄按不透明指针传递；命令缓冲就是
    * VkCommandBuffer 本身，前端只存与传，不解引用。阶段与访问掩码是 64 位值，
    * 取值等于 VkPipelineStageFlagBits2 与 VkAccessFlagBits2 的对应位
    * （d3d12_cmd_rules.h 的 D3D12_CMD_STAGE_* 与 D3D12_CMD_ACCESS_*，相等由
    * d3d12_cmd_panvk.c 的编译期断言核对），按原样交。
    *
    * 返回码：成功 S_OK；内存不足（VK_ERROR_OUT_OF_HOST_MEMORY、
    * VK_ERROR_OUT_OF_DEVICE_MEMORY）折算成 E_OUTOFMEMORY，其余失败折算成 E_FAIL。
    * 失败原因由 PanVK 一侧写出，本表只回答返回码。cmd_pool_destroy 与
    * query_pool_destroy 没有返回值。
    * 本节各项在建设备之后、拆内部逻辑设备之前调用；dev 或 dev->logical_device 为
    * 空时返回 E_FAIL 并写一行原因（两个销毁项此时什么也不做）。
    *
    * 命令池与查询池建在内部逻辑设备上：拆池、取用与结束必须早于拆内部逻辑
    * 设备，PanVK 拆设备时看不到这些池。 */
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
   HRESULT (*query_pool_create)(struct d3d12_device *dev, uint32_t kind,
                                uint32_t count, uint32_t statistics,
                                void **out_pool);
   void (*query_pool_destroy)(struct d3d12_device *dev, void *pool);
   HRESULT (*query_pool_reset)(struct d3d12_device *dev, void *pool,
                               uint32_t first, uint32_t count);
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
   /* 变换反馈三项（d3d12_cmd_panvk.c；入口名与参数见 d3d12_device.h 的"命令"一节）：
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
   /* 纹理一节（模块文档 rk3588gpu-win/docs/d3d12/textures/image-interop/、
    * rk3588gpu-win/docs/d3d12/textures/formats/ 与 rk3588gpu-win/docs/d3d12/backend/internal-api/）：不建图像
    * 回答大小、对齐、布局类别与平面数；在内存对象的偏移上建图像并绑定；销毁图像；
    * 读一个子资源的布局；回答一个格式的三组特性位与二维最优图像的采样数掩码。
    * 实现是 d3d12_texture_panvk.c 里的对应函数：它们把建图像参数换成 PanVK 收的
    * VkImageCreateInfo、把 VkResult 折算成 HRESULT，并把 PanVK 交回的信息复制进
    * 上面的三个结构。
    *
    * params 是 struct d3d12_image_params（d3d12_layout_rules.h）：资源类型、pipe
    * 格式、宽高、深或层、mip、采样数、用途位、建立标志位、布局类别掩码与可转换
    * 格式表。只在本项调用期间读取，调用方不得把它存进纹理对象。
    *
    * 图像句柄按不透明指针传递（VkImage），与内存对象、缓冲同一约定：前端只存与
    * 传，不解引用。本节各项在建设备之后、拆逻辑设备之前调用；图像在内存对象之前拆。
    *
    * 返回码按本表的规则折算：内存不足（VK_ERROR_OUT_OF_HOST_MEMORY、
    * VK_ERROR_OUT_OF_DEVICE_MEMORY）折算成 E_OUTOFMEMORY，其余失败折算成
    * E_FAIL。失败原因由 PanVK 一侧写出；各项自己的参数为空（设备、逻辑设备、
    * 输出指针、建图像参数）、格式没有 Vulkan 对应项、资源类型不是纹理、pipe
    * 格式的数值越出 enum pipe_format 时写一行原因。image_destroy 没有返回值。 */
   HRESULT (*image_query)(struct d3d12_device *dev,
                          const struct d3d12_image_params *params,
                          struct d3d12_texture_info *out_info);
   HRESULT (*image_create)(struct d3d12_device *dev,
                           const struct d3d12_image_params *params,
                           void *memory, uint64_t offset, void **out_image,
                           uint64_t *out_address);
   void (*image_destroy)(struct d3d12_device *dev, void *image);
   HRESULT (*image_subresource)(
      struct d3d12_device *dev, void *image, unsigned plane, unsigned mip_level,
      unsigned array_layer, struct d3d12_texture_subresource_info *out_info);
   /* 格式能力一项：经 PanVK 的两个物理设备查询回答一个 pipe 格式的三组特性位与
    * 二维最优图像的采样数掩码，供格式能力的两个入口换算 D3D12 的位。pipe_format
    * 取 enum pipe_format 的数值（本头不引格式表）。格式没有 Vulkan 对应项时四组
    * 量都是 0，不算失败。实现是 d3d12_texture_panvk.c 的
    * d3d12_panvk_format_features。 */
   HRESULT (*format_features)(struct d3d12_device *dev, uint32_t pipe_format,
                              struct d3d12_format_features *out_info);
   /* 视图两项（模块文档 rk3588gpu-win/docs/d3d12/textures/texture-views/）：为纹理视图建
    * PanVK 的视图并交出两份 32 字节硬件描述，销毁视图。实现是
    * d3d12_texture_panvk.c 里的两个函数。
    *
    * params 是 struct d3d12_image_view_params：图像句柄（不透明指针，VkImage）、
    * 视图的 pipe 格式、视图维度、aspect 位、mip 与层的范围、分量映射、视图用途、
    * 三维存储视图的 z 片范围与最小 LOD。只在本项调用期间读取。视图句柄按不透明
    * 指针传递（VkImageView），前端只存与传，不解引用。
    *
    * 返回码按本表的规则折算：内存不足折算成 E_OUTOFMEMORY，其余失败折算成
    * E_FAIL。失败原因由 PanVK 一侧写出；本项自己的参数为空、图像为空、视图
    * 格式的数值越出 enum pipe_format、视图格式没有 Vulkan 对应项、分量映射取值
    * 越出表时写一行原因。销毁项没有返回值。
    *
    * 两项在建设备之后、拆逻辑设备之前调用；视图在图像之前拆。两项不加锁，
    * 同一图像的视图建、拆由调用方串行化（视图缓存在前端，模块文档
    * rk3588gpu-win/docs/d3d12/textures/texture-views/ 的"编码"）。 */
   HRESULT (*image_view_create)(struct d3d12_device *dev,
                                const struct d3d12_image_view_params *params,
                                void **out_view,
                                struct d3d12_image_view_descs *out_descs);
   void (*image_view_destroy)(struct d3d12_device *dev, void *view);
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
   /* 呈现（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）：翻页呈现要的两个句柄，由
    * 队列的内核上下文查出。实现是 d3d12_queue_panvk.c 的
    * d3d12_panvk_queue_present_handles，转给 PanVK 一侧队列一节的
    * panvk_d3d12_internal_queue_present_handles。
    *
    * 只读：不改队列、内核的组与硬件队列状态，不建对象。out_rt_context 是队列内核
    * 上下文的运行时 HANDLE（pfnPresent 的 hContext），out_hw_queue 是组的硬件队列
    * 句柄、out_has_hw_queue 为假时写 0。队列不是经 D3D 运行时回调建的时候
    * out_rt_context 为空（单测的假后端与假 kmod 设备就是这种情形）。
    *
    * 返回码按本表的规则折算：建出的队列返回 S_OK；队列为空、内核上下文取不到或
    * PanVK 一侧判参数不合法返回 E_FAIL（原因由 PanVK 一侧写出，本表只回答返回码）。
    * 三项输出先清零，失败时不写。 */
   HRESULT (*queue_present_handles)(struct d3d12_device *dev, void *queue,
                                    void **out_rt_context,
                                    uint64_t *out_hw_queue,
                                    bool *out_has_hw_queue);
   /* Blt 类呈现的拷贝模板登记（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/ 的
    * "Blt 呈现"）：把拷贝模板登记给队列的内核上下文（Escape 0xC41），每次调用都
    * 发一次；是否已登记由前端按队列记。拷贝程序按设备懒建（第一次调用时建进
    * present_kit，之后复用）。实现是 d3d12_queue_panvk.c 的
    * d3d12_panvk_present_blt_register，转给 PanVK 一侧"Blt 类呈现的拷贝程序"一节；
    * 它自己取 present_kit_lock，调用方不持锁。
    *
    * 返回码：登记成功返回 S_OK；拷贝程序建不成返回 E_FAIL（原因由共用部分写出）或
    * E_OUTOFMEMORY，*out_nt 为 0；内核拒绝登记返回 E_FAIL，设备已移除回
    * DXGI_ERROR_DEVICE_REMOVED，*out_nt 是 NTSTATUS（原因行由前端写）。 */
   HRESULT (*present_blt_register)(struct d3d12_device *dev, void *queue,
                                   uint32_t *out_nt);
   /* 队列的一个提交点（queue_submit 交回的 out_point）是否已经完成，不等待。实现
    * 是 d3d12_queue_panvk.c 的 d3d12_panvk_queue_point_done，按 0 超时查 PanVK
    * 队列的完成时间线。Blt 呈现的中转资源按它判旧资源能不能释放。
    * 返回码：已完成返回 S_OK；还没完成返回 S_FALSE；设备丢失回
    * DXGI_ERROR_DEVICE_REMOVED；其余失败返回 E_FAIL（原因由 PanVK 一侧写出）。 */
   HRESULT (*queue_point_done)(struct d3d12_device *dev, void *queue,
                               uint64_t point);
   /* 本队列在 GPU 上等另一条队列的一个提交点（保留资源的整份零页绑定跨队列的
    * 次序，模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/ 的"其它队列的次序"）。实现是
    * d3d12_device_panvk.c 的 d3d12_panvk_queue_gpu_wait_queue：
    *
    * 1. 在 queue 的内核上下文上发一次 GPU 等待，等 other 的完成时间线到达 point。
    *    此后进入这个上下文的工作（驱动的提交与运行时发的 Signal、Wait）都排在
    *    它之后。CPU 不等。
    * 2. 接着在同一上下文上 GPU 信号 queue 自己的完成时间线到 *inout_point + 1，
    *    并把 PanVK 队列的下一个信号点推进到它，*inout_point 随之加一。原因：
    *    queue 此后的页表更新以 queue 的完成时间线为同步点，由分页上下文执行，
    *    不经过上下文里的 GPU 等待；同步点取信号之后的值，页表更新才排在等待
    *    之后。
    *
    * *inout_point 是 queue 最后一个信号点（前端队列的 last_point）。point 为 0
    * 或 other 的时间线已到 point 时不发等待与信号、返回 S_OK，*inout_point 不变。
    * 返回码：成功 S_OK；参数为空、queue 与 other 相同时 E_INVALIDARG；取不到
    * 完成时间线或内核上下文时 E_FAIL；等待或信号发不出去时设备已移除回
    * DXGI_ERROR_DEVICE_REMOVED、其余 E_FAIL。失败都写一行原因（两条队列、点与
    * 返回码）；信号发不出去时等待已经排进上下文，*inout_point 不变。 */
   HRESULT (*queue_gpu_wait_queue)(struct d3d12_device *dev, void *queue,
                                   void *other, uint64_t point,
                                   uint64_t *inout_point);
   /* 图像的 blit（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/ 的 Blt 一节）：把前端
    * 换算好的区域换成 VkImageBlit2，两端布局统一写 GENERAL，随后转给 PanVK
    * 一侧"呈现"一节的 blit 入口。实现是 d3d12_present_panvk.c 的
    * d3d12_panvk_cmd_blit_image。
    *
    * 尺寸、格式与旋转的换算与拒绝在前端：尺寸或格式不同的 Blt 走这一项，同
    * 尺寸同格式的按纹理拷贝（后端表"绘制"一节的 cmd_copy_image）。区域个数与
    * 次序原样交，不合并、不拆分。filter 是 VkFilter 的原值（0 点采样、1
    * 线性），表外取值由 PanVK 一侧写原因拒绝。
    *
    * 返回码按本表的规则折算：建成与录完返回 S_OK；设备或内部逻辑设备不在、区域
    * 数组分配失败与 PanVK 一侧判参数不合法返回 E_FAIL 或 E_OUTOFMEMORY（原因由
    * 分配处与 PanVK 一侧写出，本表只回答返回码）。 */
   HRESULT (*cmd_blit_image)(struct d3d12_device *dev, void *cmdbuf,
                             void *src_image, void *dst_image,
                             uint32_t region_count,
                             const struct d3d12_present_image_blit *regions,
                             uint32_t filter);
   /* 多平面叠加要问的显示适配器（模块文档 rk3588gpu-win/docs/d3d12/present/direct-flip/ 的
    * "适配器与显示源"）：本驱动的、带显示源的那一台的 LUID 与显示源个数。实现是
    * d3d12_present_panvk.c 的 d3d12_panvk_display_adapter，转给 kmod 的
    * pan_wddm_kmod_find_display_adapter（与 D3D 用户态驱动同一个入口）。
    *
    * 不用设备的内核对象：枚举与识别都按 LUID 另开句柄，返回前全部关闭。返回码：
    * 找到返回 S_OK 并写两项输出；没有这样的适配器或枚举失败返回 E_FAIL（原因由 kmod
    * 写出，本表只回答返回码），两项输出不写。 */
   HRESULT (*display_adapter)(struct d3d12_device *dev, LUID *out_luid,
                              unsigned *out_num_sources);
   /* 读回着色器的摘要两项（，模块文档
    * rk3588gpu-win/docs/d3d12/cache/shader-cache/）：从缓存反序列化交回的 PanVK 着色器对象取回
    * 编译摘要，前端不读 PanVK 的结构。回答与 shader_compile、gfx_shader_compile
    * 交回的摘要同口径：序列化时写进着色器对象的 pan_shader_info 与各变体在反序列
    * 化时都读回，因此命中时能按原值补回管线状态需要的每一项（计算的工作组、共享
    * 内存与二进制字节数；图形的两段二进制与共享内存、有没有片元段、写点大小与写
    * 内存的各位与片元段的五项）。图形一项的 vertex_stores_and_atomics 取内部逻辑
    * 设备当前的启用特性：反序列化已核过编译环境，命中时与编译那一刻相同。
    * 返回码：取到 S_OK；设备或逻辑设备不在、着色器为空、阶段不对、out_info 为空
    * 时 E_FAIL（原因由 PanVK 一侧写出）。实现是 d3d12_shader_panvk.c。 */
   HRESULT (*shader_cache_info)(struct d3d12_device *dev, void *shader,
                                struct d3d12_device_shader_info *out_info);
   /* 图形的读回摘要收七段：顶点与网格恰好给一个，放大只与网格同在，外壳与域同在
    * 或同缺，几何与片元可空。各对象的阶段必须分别是顶点、任务、网格、外壳、域、
    * 几何与片元的那一个，不符时写一行原因（入口、第几个对象、期望与实际的阶段）
    * 并返回 E_FAIL。多段条目命中时七段一次交回；字段的读法与编译入口相同，另补齐
    * stage_mask（顶点管线为 VK_SHADER_STAGE_ALL_GRAPHICS，网格管线为全图形加任务
    * 与网格两位的 0xdf）。 */
   HRESULT (*gfx_shader_cache_info)(
      struct d3d12_device *dev, void *vertex_shader, void *task_shader,
      void *mesh_shader, void *hull_shader, void *domain_shader,
      void *geometry_shader, void *fragment_shader,
      struct d3d12_device_gfx_shader_info *out_info);
   /* 管线一节（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/ 与
    * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）：取一条建成的管线状态各段的可执行
    * 文件属性、统计与反汇编，交给 pfnRetrieveShaderComment。
    *
    * pipeline 指向前端在栈上建的 struct d3d12_shader_comment_pipeline：段名、各段
    * 的散列与 PanVK 着色器对象（不透明指针，前端只存与传）。后端逐段取这个着色器
    * 对象的可执行文件统计与内部表示（VK_PIPELINE_EXECUTABLE_STATISTIC_KHR 与
    * "Assembly" 一项），经 sink 的三个回调把段名、散列、统计项与反汇编文本交回；
    * sink 的缓冲归前端，后端不分配前端的内存。段表与 sink 只在本次调用期间有效。
    *
    * 返回码：全部段都取到 S_OK；设备或内部逻辑设备不在、某一段的着色器对象为空或
    * 取属性失败 E_FAIL（原因由 PanVK 一侧写出）；内存不足 E_OUTOFMEMORY。实现是
    * d3d12_device_panvk.c 的 d3d12_panvk_pipeline_describe，转给 PanVK 一侧管线一节
    * 的 panvk_d3d12_internal_pipeline_describe。 */
   HRESULT (*pipeline_describe)(struct d3d12_device *dev, void *pipeline,
                                struct d3d12_shader_comment_sink *sink);
   /* 视频子表（d3d12_video_backend.h）：堆的分配到 32 位视频地址的映射与解映射。
    * 视频单元只认 4 GiB 以下的地址；映射按堆缓存（d3d12_heap.c 的
    * d3d12_heap_video_va32），资源取堆的映射加自己在堆里的偏移
    * （d3d12_video_res.h 的 d3d12_video_res_va32）。两项的调用条件、返回码与
    * 追加约定写在该头；实现是 d3d12_video_res_panvk.c，单测的假子表在
    * tests/d3d12_fake_backend.c。后端没有视频能力（video 为空）时，要 32 位
    * 地址的入口返回 E_FAIL 并写一行原因。 */
   const struct d3d12_video_backend *video;
   /* 共享描述的一项（模块文档 rk3588gpu-win/docs/d3d12/sharing/shared-resources/）：这个形状
    * 能不能按显式修饰符建。params 的 layout_mask 写
    * D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER、modifier 写计划选出的那一个、
    * row_pitch 写 0。返回真表示能用；返回假时 out_reason 指向一句英文原因（静态
    * 串），本项不写日志。判定全部由 PanVK 一侧回答（panvk_d3d12_image.c 的
    * panvk_d3d12_internal_image_explicit_usable），前端不另写条件表；本项缺席或
    * 返回假时创建方按普通布局建、描述块不带资源。实现是 d3d12_texture_panvk.c
    * 的 d3d12_panvk_image_explicit_usable，单测的假后端在
    * tests/d3d12_fake_backend.c 按 PanVK 的条件回答。 */
   bool (*image_explicit_usable)(struct d3d12_device *dev,
                                 const struct d3d12_image_params *params,
                                 const char **out_reason);
   /* 稀疏一节（模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/ 与
    * rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）：建与拆稀疏缓冲、建与拆稀疏驻留二维图像、
    * 取图像的稀疏布局、回答格式的稀疏支持、取物理设备的稀疏特性，以及把一个对象
    * 的一批块绑定排到给定队列的给定完成点之后（整段重复映射另有入口）。实现是
    * d3d12_tile_panvk.c 里的对应函数，它们把前端结构换成 panvk_d3d12.h"稀疏"一节
    * 的结构（句柄经 uintptr_t 换算），把 VkResult 折算成 HRESULT，并把 PanVK 交回
    * 的量复制进上面的结构。PanVK 一侧的实现在
    * src/panfrost/vulkan/panvk_d3d12_sparse.c，单测的假后端在
    * tests/d3d12_fake_backend.c。
    *
    * usage 是 VkBufferUsageFlags 的位（前端按 D3D12 的缓冲标志换算）；图像建参数
    * 用 struct d3d12_image_params，本项按二维、单采样、最优 tiling 与不带修饰符建，
    * 不合的取值由本项写原因并返回 E_FAIL。sample_count 是 VkSampleCountFlagBits 的
    * 原值。queue 是这条 D3D12 队列的 PanVK 对象，after_value 是它最后一次提交的
    * 完成点，0 合法（队列还没有提交过，页表更新排在"到达 0"之后，即立即执行）。
    * queue 必须非空：本驱动的 kmod 设备建在 D3D12 传输上，页表更新由调用方带
    * 队列同步点排序，没有设备稀疏上下文，queue 为空时写原因并以 E_INVALIDARG
    * 拒绝。绑定完成之后
    * PanVK 把队列的下一个信号点推进到 out_done，下一次提交的信号值从它加一起。
    * 块大小是 D3D12_SPARSE_TILE_BYTES（64 KiB），与 PanVK 一侧的常量相等（由
    * d3d12_tile_panvk.c 的编译期断言核对）。
    *
    * 返回码按本表的规则折算：内存不足折算成 E_OUTOFMEMORY，其余失败折算成 E_FAIL。
    * 失败原因由 PanVK 一侧写出；本项自己的参数为空、图像取值不合、绑定两项的
    * 队列为空、缓冲与图像两个都给或都不给时写一行原因。两个销毁项没有
    * 返回值。各项在建设备之后、拆逻辑设备之前调用；稀疏对象在绑定它的内存对象之前
    * 拆，稀疏对象的销毁之前调用方已等到最后一次绑定的完成点。 */
   HRESULT (*sparse_buffer_create)(struct d3d12_device *dev, uint32_t usage,
                                   uint64_t size, void **out_buffer,
                                   struct d3d12_sparse_buffer_info *out_info);
   void (*sparse_buffer_destroy)(struct d3d12_device *dev, void *buffer);
   HRESULT (*sparse_image_create)(struct d3d12_device *dev,
                                  const struct d3d12_image_params *params,
                                  void **out_image, uint64_t *out_address);
   void (*sparse_image_destroy)(struct d3d12_device *dev, void *image);
   HRESULT (*sparse_image_layout)(struct d3d12_device *dev, void *image,
                                  struct d3d12_sparse_image_layout *out);
   HRESULT (*sparse_format_props)(struct d3d12_device *dev,
                                  uint32_t pipe_format, uint32_t sample_count,
                                  uint32_t usage,
                                  struct d3d12_sparse_format_props *out);
   bool (*sparse_features)(struct d3d12_device *dev,
                           struct d3d12_sparse_features *out);
   HRESULT (*sparse_bind)(struct d3d12_device *dev, void *queue,
                          uint64_t after_value,
                          const struct d3d12_sparse_bind *batch,
                          uint64_t *out_done);
   HRESULT (*sparse_bind_repeat)(struct d3d12_device *dev, void *queue,
                                 uint64_t after_value, void *buffer,
                                 void *image, void *memory,
                                 uint64_t memory_offset, uint64_t range,
                                 uint64_t *out_done);
   /* 两段着色器的接口（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 的"两段的配对"）：
    * 从一对 PanVK 着色器对象（刚编出的或从缓存读回的）取顶点段硬件变体写的一般
    * varying 槽与每槽的分量位宽、片元段读的槽与位宽、片元段的 noperspective
    * 掩码，写进 d3d12_cache_rules.h 的 struct d3d12_cache_stage_interface。建管线
    * 状态存缓存时由它取顶点段的配对记录，两段都命中时由它取接口交给
    * d3d12_cache_pair_check。fragment_shader 可为空（管线状态没有片元段），此时
    * has_pixel 为假、片元一侧全 0。
    *
    * 返回码：取到 S_OK；设备或逻辑设备不在、顶点段为空、阶段不对、out 为空时
    * E_FAIL 并写一行原因（同一原因只写第一次）。实现是 d3d12_shader_panvk.c。 */
   HRESULT (*gfx_shader_pair_interface)(
      struct d3d12_device *dev, void *vertex_shader, void *fragment_shader,
      struct d3d12_cache_stage_interface *out);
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

/* 设备级全零顶点缓冲的字节数（与 PanVK 一侧的 PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE
 * 相等，由 d3d12_device_panvk.c 的编译期断言核对）。未绑定槽与零绑定按偏移 0、
 * 步长 0 从这块缓冲前 16 字节读取全 0 的 4 分量 32 位元素。 */
#define D3D12_ZERO_VERTEX_BUFFER_SIZE 64u

/* 各扩展特性启用的版本数组的长度：下标按 D3D12DDI_FEATURE_0020 的特性号。
 * 0110 版头里最大是 13（D3D12DDI_FEATURE_0084_STATE_OBJECTS_EXPERIMENT）；
 * WDK 10.0.28000 的头删去了特性 3 与 13，最大是 12
 * （D3D12DDI_FEATURE_0076_PIN_RESOURCES），本表仍按 14 格留出运行时可能传来的
 * 旧特性号。pfnEnableExtendedFeature 记入前按它核对特性号。 */
#define D3D12_EXT_FEATURE_VERSION_COUNT 14

/* 格式能力答复表的行数（模块文档 rk3588gpu-win/docs/d3d12/textures/formats/ 的"答复表"）：下标
 * 是 DXGI 格式号，覆盖 dxgiformat.h 的最大取值 DXGI_FORMAT_A4B4G4R4_UNORM（191）。
 * 越出的格式号不进表，每次照逐次计算回答。 */
#define D3D12_FORMAT_ANSWER_COUNT 192

/* 答复表每行记的采样档数：2、4、8、16、32 五档（1 采样与其余采样数在查表之前
 * 判定，不经表）。 */
#define D3D12_FORMAT_ANSWER_SAMPLE_COUNTS 5

/* 一个 DXGI 格式的两项答复：pfnCheckFormatSupport 的支持位（不含视频位，视频位由
 * 入口每次按三类判定并上），与五档采样数（2、4、8、16、32）的族内交集答案（1 或 0）。 */
struct d3d12_format_answer {
   UINT support;
   unsigned char quality[D3D12_FORMAT_ANSWER_SAMPLE_COUNTS];
};

/* 答复表的一行。state 为 0 表示未算，1 表示有一个线程正在写 answer，2 表示
 * answer 已写好；只经 Interlocked 读写（规则在 d3d12_format_support.c 的
 * d3d12_format_answer_get）。answer 只由把 state 从 0 改成 1 的线程写一次，其余
 * 线程在读到 2 之后才读。 */
struct d3d12_format_answer_row {
   volatile LONG state;
   struct d3d12_format_answer answer;
};

/* 保留资源的一条初始化点记录（设备的 reserved_init_records）：后端队列 queue
 * 执行过整份零页绑定，最后一次的完成点是 point；serial 是写这条记录时的
 * reserved_init_serial。别的队列记下自己已处理到的序号，序号不大于它的记录已在
 * 那条队列上 GPU 等过，不再重发。 */
struct d3d12_reserved_init_record {
   void *queue;
   uint64_t point;
   uint64_t serial;
};

/* 设备对象：就地构造在 hDrvDevice.pDrvPrivate 指向的私有内存里，大小由
 * pfnCalcPrivateDeviceSize 返回。两张回调表各存一份副本；保留地址范围复制到
 * 堆上，销毁时释放（私有内存之外的两处分配：原值与合并后的范围各一个数组）。
 * adapter 是打开本设备的适配器对象，设备持有它的一个引用：建设备成功时加一个
 * 引用，销毁设备时放回（d3d12_adapter.h 的引用计数）。运行时可能先调用
 * CloseAdapter 再调用 pfnDestroyDevice，也可能在 CloseAdapter 之后仍在本设备上
 * 建命令列表；设备持有引用，因此在整个生存期内可以读适配器对象（回调表、运行时
 * 句柄与命令列表的函数表）。
 *
 * PanVK 一侧的五个对象由后端表按次序建（模块文档
 * rk3588gpu-win/docs/d3d12/backend/device-mode/）：kmod 设备、内部实例、内部物理设备、内部逻辑
 * 设备与设备级的零顶点缓冲；第六步在后端一侧建内部着色器的四套绑定布局，句柄不
 * 放进本对象。五个指针
 * 都是不透明指针，本模块只判空、不解引用；销毁时按相反次序清。
 * kmod_device 交进物理设备之后置 NULL：那时它归物理设备，由物理设备的销毁路径
 * 删除。xport_ctx 是 kmod 设备的传输上下文，始终归本设备，与 kmod 设备一起释放。 */
struct d3d12_device {
   D3D12DDI_HRTDEVICE hRTDevice;
   UINT interface;
   UINT version;
   /* 运行时选的 DDI 构建号（版本档表的一档，建设备时查表记下）：核心层回调
    * 的版本、填表的期望大小与各档的换型入口都按它取。 */
   UINT ddi_build;
   D3D12DDI_CREATE_DEVICE_FLAGS flags;
   const void *adapter;
   D3DDDI_DEVICECALLBACKS kt_callbacks;
   D3D12DDI_CORELAYER_DEVICECALLBACKS_0062 um_callbacks;
   /* 核心层回调表的两项原生栅栏回调（0112、0116 两版在 _0062 之后的尾项）：
    * 建设备时按版本档表里该档的回调版本取，只记下，本驱动不调用。0110、0111
    * 档的表里没有这两项，取值为 NULL。 */
   PFND3D12DDI_CREATENATIVEFENCE_CB_0112 create_native_fence_cb;
   PFND3D12DDI_OPENNATIVEFENCE_CB_0116 open_native_fence_cb;
   D3D12DDI_GPU_VIRTUAL_ADDRESS_RANGE *reserve_ranges;
   UINT num_reserve_ranges;
   /* 上面两条是运行时交下的原值。下面两条是原值按 64 KiB 向外取整、按设备地址
    * 堆裁剪并合并之后的范围（d3d12_resource_merge_reserved_ranges），建设备时
    * 在内部逻辑设备建成之后、内部绑定布局之前逐条交给后端的 address_reserve。
    * 原值保留下来写日志与回报，运行时给的形状可能不对齐、重叠或落在地址堆外。
    * 两个数组同条数分配，合并后条数只减不增；有一条预留不成时建设备失败（返回
    * E_INVALIDARG），两个数组由建设备的失败路径释放。 */
   struct d3d12_resource_va_range *merged_reserve_ranges;
   UINT num_merged_reserve_ranges;
   /* 应用特定驱动状态的状态（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）：建设备
    * 时按运行时交来的数据块定下（d3d12_app_state.h），此后不变；
    * pfnGetApplicationSpecificDriverBlobStatus 只读它。 */
   D3D12DDI_APPLICATION_SPECIFIC_DRIVER_BLOB_STATUS app_state_status;
   /* 按 GPU 架构选出的函数表（模块文档 rk3588gpu-win/docs/d3d12/backend/static-link/）。
    * 建设备时选好，本步只有架构名一项；选不到时为 NULL。 */
   const struct d3d12_arch_funcs *arch_funcs;
   const struct d3d12_device_backend *backend;
   struct pan_kmod_dev *kmod_device;
   void *xport_ctx;
   struct panvk_instance *instance;
   struct panvk_physical_device *physical_device;
   struct panvk_device *logical_device;
   /* 着色器模型与内部逻辑设备的着色器能力（模块文档 rk3588gpu-win/docs/d3d12/sm6/）：建设备时
    * 由后端表的 shader_caps 一项取一次能力（结构见 d3d12_shader_caps.h），换成
    * 判定函数的输入（d3d12_shader_caps_sm_inputs）判一次，三项都存在这里。
    * shader_model 是报出的最高一档正式版着色器模型，shader_model_capped_by 是
    * 第一个不满足的条件名（Vulkan 字段名，全部满足时为 NULL）；翻译选项读
    * shader_caps（d3d12_device_shader_caps 交出）。能力取不到时 shader_model 按
    * 6.0 回答、三项取值按全假处理，建设备仍然成功。 */
   D3D12DDI_SHADER_MODEL shader_model;
   const char *shader_model_capped_by;
   struct d3d12_shader_caps shader_caps;
   /* 九类对象的未释放计数，按 enum d3d12_device_live_kind 取下标。创建这类对象的
    * 模块增减它，销毁设备时写进日志：前五项的计数非 0 表示有对象没被释放。运行时
    * 可能从多个线程建删这些对象，读写一律走 Interlocked。 */
   volatile LONG live[D3D12_DEVICE_LIVE_KIND_COUNT];
   /* GPU 地址到缓冲的查找表（模块文档 rk3588gpu-win/docs/d3d12/memory/gpu-va/ 的"查找表"）：
    * 缓冲建成时登记、销毁时注销，立即写入（命令列表表下标 56）经它由 GPU 地址
    * 找所在缓冲与偏移。表内嵌在设备对象里，不另行分配。 */
   struct d3d12_va_map va_map;
   /* "每台设备只写第一次"的三行日志的标志：CPU 侧描述符堆的建成行与销毁行（模块
    * 文档 rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/ 的"日志"），让出与收回第一次跳过
    * 描述符堆的一行（rk3588gpu-win/docs/d3d12/memory/residency/）。0 表示这台设备还没写过；
    * 写行的模块用 InterlockedCompareExchange 把它由 0 改成 1，改成功的那次写
    * 关键行，其余只写详细行或只计数。标志随设备对象建立时清零、随设备对象释放，
    * 新设备落在旧设备的地址上也从 0 开始。 */
   volatile LONG log_cpu_dheap_created;
   volatile LONG log_cpu_dheap_destroyed;
   volatile LONG log_dheap_not_offered;
   /* 运行时的着色器缓存（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/）：运行时经扩
    * 展特性表的 pfnEnableExtendedFeature 启用 D3D12DDI_FEATURE_0021_SHADERCACHING
    * （特性号 4）、经 pfnSetExtendedFeatureCallbacks 交来表类型 10 的回调表。这两
    * 项是设备对象里仅有的状态。
    *
    * shader_cache_enabled：已启用时为真；建设备时随对象清零。两项都只由扩展特性
    * 登记表里着色器缓存一行的启用函数与收表函数写（d3d12_ext_features.c），运行
    * 时在建出设备之后立即各调用一次，此后不再调用，因此不加锁。查缓存与存缓存的模块（d3d12_shader_cache.c）只读这两项：已启用为假时
    * 不调回调、按未命中处理。
    *
    * shader_cache_callbacks：回调表按值存一份副本（本驱动不保存运行时给的表的
    * 指针），两个回调逐字段可读，调用与失败处理见查缓存与存缓存的模块。没交来表
    * 时两项为空指针，因此即使启用标志为真也不会调空指针。其余特性号、版本与表
    * 类型都被拒绝，不会写这两项。
    *
    * shader_cache_callbacks_0118 是启用 0118 版（3）时表类型 10 的副本：两个回调
    * 沿用 0021 的名字与更宽的原型（hRTObject 换成句柄加类型），另加未用回调。两张
    * 表按启用的版本各存一份，读的一方按 ext_feature_version[4] 选：1 用上面一张，
    * 3 用这一张。 */
   bool shader_cache_enabled;
   D3D12DDI_SHADERCACHE_CALLBACKS_0021 shader_cache_callbacks;
   D3D12DDI_SHADERCACHE_CALLBACKS_0118 shader_cache_callbacks_0118;
   /* 设备的"已移除"状态（模块文档 rk3588gpu-win/docs/d3d12/integration/device-removed/）：移除码
    * 第一次出现时置位，此后只置不清，记录第一次置位的地方与返回码。置位来源是提交
    * 入口报出的移除码、显存类核心层回调回的移除码、后端 device_lost 查询为真与后端
    * 拆队列交回移除码（后两项由提交与拆队的模块调用）。七个字段随设备对象建立时
    * 清零（pfnCreateDevice 的 memset 覆盖整份对象），因此落在同一块私有内存上的新
    * 设备从 0 开始；"每台设备一次"的行按设备上的标志判定，不用 d3d12_log.h 的按键
    * 计数。
    *
    * removed_reported 记"已经报过一次"，此后认领失败的次数进 removed_suppressed；
    * removed_dropped 记因已移除而丢弃的命令批数；removed_drop_logged 认领"第一次
    * 丢弃"的那一行，只有认领成功的线程写它。removed_where 与 removed_hr 只由第一次
    * 置位的线程写，其余线程置位失败时不写。 */
   volatile LONG removed;            /* 已移除：只置不清 */
   volatile LONG removed_reported;   /* 已经报过一次移除码 */
   volatile LONG removed_dropped;    /* 因已移除丢弃的批数 */
   volatile LONG removed_suppressed; /* 没再报出的移除回报次数 */
   volatile LONG removed_drop_logged; /* 已经写过第一次丢弃的行 */
   const char *removed_where;        /* 第一次置位的地方，静态串 */
   HRESULT removed_hr;               /* 第一次置位的返回码 */
   /* 32 位视频映射用的视频命令缓冲（不透明指针，后端建、后端拆）：映射只要它的
    * 分页队列与同步对象，因此在设备上按需建一块（后端表的 video 子表里
    * map32 的第一次调用），拆物理设备之前由后端释放
    * （d3d12_panvk_video_cmdbuf_destroy）。前端只判空，不解引用。 */
   void *video_cmdbuf;
   /* 设备级全零顶点缓冲（不透明指针，VkBuffer）：在预留地址范围之后由后端单独
    * 一步分配并清零、拆逻辑设备时一并释放；绘制前对未绑定顶点缓冲槽与零绑定按
    * 偏移 0、大小 D3D12_ZERO_VERTEX_BUFFER_SIZE、步长 0 绑定它，避开 Mali 空缓冲
    * 描述符固定返回 (0, 0, 0, 1) 的硬件行为。前端只存与传，不解引用。 */
   void *zero_vertex_buffer;
   /* Blt 类呈现的拷贝程序（不透明指针，后端建、后端拆）：第一次 Blt 呈现时经后端
    * 表的 present_blt_register 建，拆逻辑设备之前由后端释放。present_kit_failed
    * 只在编译一类失败（输入每次相同）之后置位，此后不再重建；内存不足不置位，下
    * 一帧再建。present_kit_lock 保护这两项与各队列的中转资源表
    * （d3d12_present_staging.c），只在读写这几项时持有：建拷贝程序、建与拆中转
    * 资源、发 Escape 与查提交点都在锁外做，这几步要经运行时的回调
    * （pfnAllocateCb、pfnDeallocateCb、pfnEscapeCb），持锁调用会与运行时自己的
    * 锁形成互等。零值即 SRWLOCK_INIT。 */
   void *present_kit;
   bool present_kit_failed;
   SRWLOCK present_kit_lock;
   /* 各扩展特性启用的版本（扩展特性表 pfnEnableExtendedFeature 在启用成功后经
    * d3d12_ext_features.c 记下，下标按 D3D12DDI_FEATURE_0020 的特性号，见
    * D3D12_EXT_FEATURE_VERSION_COUNT）：0 = 没启用。后续包按它判断该特性的表
    * 是否可用。 */
   UINT32 ext_feature_version[D3D12_EXT_FEATURE_VERSION_COUNT];
   /* 格式能力两个入口的答复表（模块文档 rk3588gpu-win/docs/d3d12/textures/formats/ 的"答复
    * 表"）：一行在该格式第一次被任一入口查询时算出，之后两个入口都从表里取。
    * 格式能力在设备存续期间不变。表内嵌在设备对象里：随 pfnCreateDevice 的清零
    * 建立、随设备对象所在的私有内存释放，不另行分配，拆设备时不另行释放。 */
   struct d3d12_format_answer_row format_answers[D3D12_FORMAT_ANSWER_COUNT];
   /* 后台编译模式、动作、开关与工作项计数（模式设置与排队助手共同读写）。 */
   struct d3d12_bgp_state bgp;
   /* 保留资源的设备级状态（模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/）。建保留资源的
    * 入口不带队列，而本设备的页表更新必须带某条 D3D12 队列的同步点，所以建立时
    * 只把资源挂上待做链表，由下一个进入队列入口的那条队列执行整份零页绑定
    * （d3d12_reserved_run_pending）。字段都由 d3d12_reserved.c 读写：
    *
    * - reserved_lock 保护下面全部字段与每份资源记下的（队列，完成点）；执行绑定
    *   的整个过程都持有它：另一条队列在这期间进入入口时等在锁上，绑定排出之后
    *   才看到初始化点的记录，再按记录发 GPU 等待。
    * - reserved_all_head 是全部已建成、尚未销毁的保留资源（struct d3d12_reserved
    *   的 all_next/all_prev），建立成功时挂上、销毁时摘下。需要逐份处理设备上
    *   全部保留资源的路径走这张表，例如拆队列时清掉指向该队列的完成点记录
    *   （d3d12_reserved_forget_queue）。
    * - reserved_init_head 是待做的整份绑定的链表头（struct d3d12_reserved 的
    *   init_next/init_prev）：按资源当前的映射表整份绑定，NULL 块绑零页、其余绑
    *   堆块。新建的资源表全为 NULL，即整份绑零页；堆在映射仍存在时被拆、又借不到
    *   队列时，指向它的资源也挂到这里（映射表里那些块已改成 NULL，堆的内存已在
    *   拆堆入口放掉）。
    * - reserved_init_busy 是链表上的个数加初始化点记录的条数，队列入口先无锁读
    *   它，为 0 时不取锁。
    * - reserved_init_records 是初始化点的记录：执行过整份绑定、点还没确认完成的
    *   每条后端队列一条（struct d3d12_reserved_init_record），共
    *   reserved_init_count 条，数组容量 reserved_init_capacity；确认完成或拆那条
    *   队列时摘掉，拆设备时释放数组。别的队列提交或改页表之前在 GPU 上等每条
    *   记录的点。reserved_init_serial 是记录的序号计数，每写一次记录加一。
    * - reserved_residency_dirty 是驻留表待写的资源个数，reserved_writable 是带
    *   渲染目标、深度模板或无序访问标志的保留资源个数（零页可能被写）；两者在
    *   reserved_lock 内增减，队列入口先无锁读，为 0 时不取锁
    *   （d3d12_reserved_residency_flush、d3d12_reserved_zero_pages_clear）。
    * - reserved_tier_cache 是这台设备的平铺资源层级（层级加 1，0 表示尚未判定），
    *   在第一次调用 d3d12_reserved_tiled_tier 时按与 pfnGetCaps 相同的判定定下
    *   （开关 RK_D3D12_TILED_TIER 只向下截断），此后不再重判；不取锁（原子读写）。
    *   建保留资源、TILED 格式位、平铺多重采样质量档与提交路径的零页清零都取它。
    *
    * 设备对象建立时整份清零，零值即空链表与 SRWLOCK_INIT。 */
   SRWLOCK reserved_lock;
   struct d3d12_reserved *reserved_all_head;
   struct d3d12_reserved *reserved_init_head;
   volatile LONG reserved_init_busy;
   struct d3d12_reserved_init_record *reserved_init_records;
   uint32_t reserved_init_count;
   uint32_t reserved_init_capacity;
   uint64_t reserved_init_serial;
   volatile LONG reserved_residency_dirty;
   volatile LONG reserved_writable;
   volatile LONG reserved_tier_cache;
   /* 已建成的 3D、计算与复制队列（不含视频上下文组的队列）的链表，由
    * d3d12_queue.c 在建成时挂上、拆队列时摘下。拆堆时要借一条队列改页表
    * （d3d12_queue_borrow_any），从这里取。queue_list_lock 保护链表；借用期间持
    * 共享锁，拆队列的摘链因此等到借用结束。锁次序：queue_list_lock → 队列的提交锁
    * → reserved_lock，没有反序的路径。零值即空链表与 SRWLOCK_INIT。 */
   SRWLOCK queue_list_lock;
   struct d3d12_queue *queue_list_head;
   /* 着色器可见描述符堆的 GPU 句柄序号（模块文档
    * rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/ 的"GPU 句柄"）：句柄的高 32 位是这个
    * 序号，低 32 位是下标乘 64。序号从 1 起，0 留给 CPU 侧堆（没有 GPU 句柄）。
    * descriptor_serial_next 是已发出的最大序号；descriptor_serial_free 是已回收、
    * 可以复用的序号（分配时优先取它，数组按需增长）；后两项是它的个数与容量。
    * 四项都由 d3d12_device_descriptor_serial_alloc / _free 读写，
    * descriptor_serial_lock 保护它们，只在增减时持有。设备对象建立时整份清零，
    * 零值即空数组与 SRWLOCK_INIT。数组在拆设备时释放。 */
   SRWLOCK descriptor_serial_lock;
   uint32_t descriptor_serial_next;
   uint32_t *descriptor_serial_free;
   uint32_t descriptor_serial_free_count;
   uint32_t descriptor_serial_free_capacity;
   /* ETW 标记的设备一侧状态（d3d12_marker.h，模块文档
    * rk3588gpu-win/docs/d3d12/integration/etw-markers/）：历史缓冲建失败之后的"不可用"位与重试
    * 时刻，以及驱动自有、用于驻留历史缓冲的分页队列（第一次要驻留时建，拆设备时
    * 销毁）。命令列表的判定与建资源都读它。设备对象建立时整份清零。 */
   struct d3d12_marker_device markers;
};

/* 建设备时经适配器回调 pfnQueryAdapterInfoCb2 取回放工具交来的应用特定驱动状态
 * 数据块，按 d3d12_app_state.h 的判定写进 dev->app_state_status，并写一行回调的返回值、
 * 数据块大小与状态。query 为空时状态为 NOT_SPECIFIED 并写一行原因。真后端在建 kmod
 * 设备那一步调用（那里才持有真的适配器对象）；单测直接以假回调调用。 */
void
d3d12_device_fetch_app_state(struct d3d12_device *dev, HANDLE hRTAdapter,
                             PFND3DDDI_QUERYADAPTERINFOCB2 query);

/* pfnCalcPrivateDeviceSize 的实现：返回 sizeof(struct d3d12_device)。pArgs 为空
 * 时写一行错误行并返回 0；Interface 与 Version 不是本驱动报告的版本时只写一行
 * 取值，不拒绝——返回值装不下错误码，由随后的 pfnCreateDevice 拒绝。 */
SIZE_T
d3d12_device_calc_private_size(
   const D3D12DDIARG_CALCPRIVATEDEVICESIZE *pArgs);

/* pfnCreateDevice 的实现。pArgs 须是协商到 0110 时运行时传入的 0109 版参数
 * （尾部有保留地址范围）。校验失败时写一行写出对象、字段与取值，返回
 * E_INVALIDARG；保留地址范围分配失败返回 E_OUTOFMEMORY。成功时把设备对象就地
 * 构造在 pArgs->hDrvDevice.pDrvPrivate，按次序建 PanVK 一侧的五步对象与第六步的
 * 内部绑定布局，写一行 GPU 参数，按保留地址范围逐条在逻辑设备的地址分配器里
 * 预留，并把进程内的存活设备数加一。
 *
 * 七步（后端六步加预留那一步）中任一步失败时返回该步的 HRESULT，日志写出失败的
 * 步号、步名、返回码与已建成的部分，已建成的部分按相反次序拆除，保留地址范围的
 * 副本一并释放。 */
HRESULT
d3d12_device_create(D3D12DDI_HADAPTER hAdapter,
                    const D3D12DDIARG_CREATEDEVICE_0109 *pArgs);

/* pfnDestroyDevice 的实现：先拆内部绑定布局，再按与建立相反的次序拆 PanVK 一侧的
 * 四个对象，写一行五类对象的未释放计数（都应为 0），释放保留地址范围的副本，存活
 * 设备数减一，写一行关键行。hDevice 为空时写一行错误行，不改变存活设备数。 */
void
d3d12_device_destroy(D3D12DDI_HDEVICE hDevice);

/* 进程内存活的设备数；CloseAdapter 的关闭行用。 */
long
d3d12_device_live_count(void);

/* 九类对象的未释放计数：建出这类对象的模块调 add，释放时调 remove。计数只用于
 * 销毁设备时的日志与 d3d12_device_live_objects 的查询，不参与任何返回值。
 *
 * 分配：经运行时回调建的显存与 GPU 地址（堆与资源，模块文档 memory/）。
 * 上下文：命令队列的内核上下文，每个队列一个（队列与同步，模块文档 queues/）。
 * 同步对象：命令队列的完成时间线与栅栏对象（同上）。
 * 着色器：建出的着色器对象（模块文档 rk3588gpu-win/docs/d3d12/shaders/compute-pso/）。
 * 管线状态：建出的管线状态对象（同上）。
 * 混合、深度模板与光栅化：建出的三种图形状态对象（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/state-objects/）。
 * 输入布局：建出的输入布局对象（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/input-layout/）。
 * 九类都有调用方。
 *
 * dev 为空或 kind 越界时不改计数，写一行原因。remove 减到负数时只写一行原因
 * （同一个原因只写第一次），计数照减：负值是查找多减一次的依据。 */
void
d3d12_device_live_add(struct d3d12_device *dev, enum d3d12_device_live_kind kind,
                      unsigned count);

void
d3d12_device_live_remove(struct d3d12_device *dev,
                         enum d3d12_device_live_kind kind, unsigned count);

/* 读取九类计数。dev 为空时把 out 清零。 */
void
d3d12_device_live_objects(struct d3d12_device *dev,
                          struct d3d12_device_live_counts *out);

/* 取一个着色器可见描述符堆的 GPU 句柄序号（模块文档
 * rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/ 的"GPU 句柄"）：有回收的序号时优先复用，
 * 否则把已发出的最大序号加一。序号从 1 起，0 不发出，因此句柄的高 32 位非 0 即
 * 表示这是着色器可见堆的句柄。成功写出序号并返回 true；序号用尽（32 位全发过）
 * 或参数为空时返回 false，dev 与 out_serial 为空时各写一行原因，序号用尽写一行
 * 原因（对象是设备，字段是已发出的最大序号与回收的个数）。 */
bool
d3d12_device_descriptor_serial_alloc(struct d3d12_device *dev,
                                     uint32_t *out_serial);

/* 归还序号，此后可以复用。序号为 0、dev 为空时写一行原因并返回。回收表的数组
 * 增长失败时丢弃这个序号（分配继续用更大的新序号），写一行原因：序号只是句柄
 * 高位的标识，不回收不影响正确性，只是浪费一个取值。 */
void
d3d12_device_descriptor_serial_free(struct d3d12_device *dev,
                                    uint32_t serial);

/* 建设备时判定的着色器能力（模块文档 rk3588gpu-win/docs/d3d12/sm6/sm-caps/）：翻译选项按它挑
 * 开关，回答 1004 的着色器能力位也用它。返回设备对象里那一份的地址，只读，不改
 * 设备；dev 为空时返回 NULL。判定的最高一档在设备对象的 shader_model 一项，条件
 * 名在 shader_model_capped_by 一项。 */
const struct d3d12_shader_caps *
d3d12_device_shader_caps(struct d3d12_device *dev);

/* 换掉设备后端表，只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）：
 * PC 上没有本驱动的适配器，真的七步无法创建来，用例装一张假表核对建设备的次序与
 * 传进去的保留地址范围。传 NULL 之后建设备返回 E_FAIL 并写一行原因。驱动代码不
 * 调用本函数。 */
void
d3d12_device_set_backend_for_test(const struct d3d12_device_backend *backend);

/* 设备的内核设备：建设备期间挂在上面 struct d3d12_device 的 kmod_device 一项，
 * 交进内部物理设备之后归物理设备，由 d3d12_device_panvk.c 从这里读回（前端不解
 * 引用物理设备，那是 PanVK 一侧的结构）。呈现时长的查询一类要发渲染类 Escape 的
 * 前端入口用它作 kmod 入口的设备参数。还没建出来、已随设备销毁、或单测把设备对象
 * 清零时返回 NULL。 */
struct pan_kmod_dev *
d3d12_panvk_kmod_device(struct d3d12_device *dev);

/* 设备的"已移除"状态（模块文档 rk3588gpu-win/docs/d3d12/integration/device-removed/，字段见上面
 * struct d3d12_device 的末尾）：置位、查询、认领一次报码与两个计数。提交入口、显存
 * 类核心层回调的失败分支、拆设备三处调用；驱动代码不调带 _for_test 的那一条。
 *
 * 置位只做一次：mark_removed 经 d3d12_removed_claim(&dev->removed) 认领，第一次置位
 * 的线程写下 removed_where、removed_hr 并写一行"已移除：第一次见于何处、返回码"，
 * 回真；之后的调用回假、不写行、不改这两项。where 要传静态串（调用点的入口名或
 * 原因种类）：设备对象只存指针，调用方不得交栈上的串。
 *
 * is_removed 先读 removed；为 0 时若后端表有 device_lost 且回真，按
 * "backend device_lost" 与 DXGI_ERROR_DEVICE_REMOVED 置位后回真。它只读 kmod 设备
 * 上的移除标志，不进内核、不发 Escape。
 *
 * claim_removed_report 认领一次"报码"：第一次回真，之后回假并把 removed_suppressed
 * 加一。调用方据此只报一次，其余只计数。
 *
 * note_callback_hr 供显存类核心层回调的失败分支调用：hr 是五个移除码之一时按
 * callback（静态的回调名）置位，其余返回码不置位。返回值与原因行由调用方照旧。
 *
 * note_removed_drop 把因已移除而丢弃的批数加一，由 pfnExecuteCommandLists 的丢弃
 * 路径调用。同一路径紧接其后调 claim_removed_drop_log：认得"第一次丢弃"的线程才写
 * 那一行，其余只计数。
 *
 * clear_removed_for_test 只供单测：七个字段清零，让同一块私有内存上的下一台设备或
 * 下一个用例从 0 开始。驱动代码不调用本函数。 */
bool
d3d12_device_mark_removed(struct d3d12_device *dev, const char *where,
                          HRESULT hr);

bool
d3d12_device_is_removed(struct d3d12_device *dev);

bool
d3d12_device_claim_removed_report(struct d3d12_device *dev);

void
d3d12_device_note_removed_drop(struct d3d12_device *dev);

/* 认领"第一次丢弃"的那一行：第一次回真，之后回假。pfnExecuteCommandLists 的丢弃
 * 路径在 note_removed_drop 之后调用；两个线程同时丢弃时只有一个回真。 */
bool
d3d12_device_claim_removed_drop_log(struct d3d12_device *dev);

void
d3d12_device_note_callback_hr(struct d3d12_device *dev, const char *callback,
                              HRESULT hr);

void
d3d12_device_clear_removed_for_test(struct d3d12_device *dev);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DEVICE_H */
