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
#include "d3d12_draw_types.h"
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

/* 前端库只经表调用的五项（shader 子表末尾的着色器序列化两项，主表末尾的取内核
 * 设备、取四套绑定布局、顶点输入翻译三项）的形参类型，本头只前置声明，不加包含：
 * - struct blob：util/blob.h 的序列化缓冲（shader_serialize 往里追加字节）；
 * - struct d3d12_vk_vertex_input 与 struct d3d12_gfx_shader_key：
 *   d3d12_vertex_input_vk.h 与 d3d12_gfx_shader_key.h（vertex_input_translate 的
 *   输出与顶点变体键）；
 * - struct panvk_d3d12_binding_layouts：panvk_d3d12.h 的四套布局句柄
 *   （binding_layouts_get 按不透明结构写，前端不包含 PanVK 的头）。 */
struct blob;
struct d3d12_vk_vertex_input;
struct d3d12_gfx_shader_key;
struct panvk_d3d12_binding_layouts;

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

/* 图像视图与绘制交接用的 POD 与常量（视图描述字节数、视图参数、aspect、加载方式、
 * 解析方式、渲染参数、视图实例化、清除、视口、裁剪框、拷贝与解析）在 d3d12_draw_types.h。 */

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
 *
 * 表的定义见 d3d12_device_backend.h（主表，本头的分节头，在本头后面包含）；按域拆出
 * 的五个子表（cmd、shader、rt、sparse、present）各在 d3d12_<域>_backend.h，主表里
 * 五个子表指针前的说明写各收哪些项。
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

/* 逻辑设备两个 GPU 地址堆的统计（后端表的 address_stats 一项交回，模块文档
 * rk3588gpu-win/docs/d3d12/memory/gpu-va/）。字段与 PanVK 一侧的
 * struct panvk_d3d12_address_stats 逐项相同，前端不含 PanVK 的头，另写一份：
 * - 首窗（驱动内部对象与驱动自建的堆）：as_start、as_size 是区间，as_used 是已用量
 *   （含挪进预留池的预留范围），as_peak 是峰值，as_largest_free 是最大空洞；
 * - 数据堆（应用堆与 Vulkan 的 vkAllocateMemory）：data_windows 是已开的数据窗数，
 *   data_window_max 是单设备上限，data_size 是灌进数据堆的总字节数，data_used 是
 *   已用量（含按地址开窗后挪进预留池的段），data_peak 是峰值，data_largest_free 是
 *   最大空洞；
 * - data_window_size：还能扩数据窗时是一个数据窗能放下的字节数（约 4 GiB），否则
 *   为 0（退路单窗、没有预留入口）。前端据它判应用堆放不放得下，并决定预留范围与
 *   给定地址按数据窗口径还是首窗口径处理。
 * 两个最大空洞只在调用方要求时算，否则为 0。 */
struct d3d12_address_stats {
   uint64_t as_start;
   uint64_t as_size;
   uint64_t as_used;
   uint64_t as_peak;
   uint64_t as_largest_free;
   uint32_t data_windows;
   uint32_t data_window_max;
   uint64_t data_size;
   uint64_t data_used;
   uint64_t data_peak;
   uint64_t data_largest_free;
   uint64_t data_window_size;
};

/* 导入失败的原因（struct d3d12_memory_import_info 的 fail），与 PanVK 一侧的
 * enum panvk_d3d12_import_fail 逐项对应。 */
enum d3d12_memory_import_fail {
   D3D12_MEMORY_IMPORT_OK = 0,
   D3D12_MEMORY_IMPORT_FAIL_PARAMS,
   D3D12_MEMORY_IMPORT_FAIL_MEMORY_TYPE,
   D3D12_MEMORY_IMPORT_FAIL_HOST_MEMORY,
   D3D12_MEMORY_IMPORT_FAIL_VA_HEAP,
   D3D12_MEMORY_IMPORT_FAIL_VA_AT,
   D3D12_MEMORY_IMPORT_FAIL_BO_IMPORT,
   D3D12_MEMORY_IMPORT_FAIL_BO_SIZE,
   D3D12_MEMORY_IMPORT_FAIL_VM_BIND,
};

/* 地址取自哪本账（struct d3d12_memory_import_info 的 heap），与 PanVK 一侧的
 * enum panvk_d3d12_va_heap 逐项对应。 */
enum d3d12_memory_va_heap {
   D3D12_MEMORY_VA_HEAP_NONE = 0,
   D3D12_MEMORY_VA_HEAP_FIRST,
   D3D12_MEMORY_VA_HEAP_DATA,
   D3D12_MEMORY_VA_HEAP_POOL,
};

/* 后端表 memory_import_ex 一项的结果说明：fail 是 enum d3d12_memory_import_fail，
 * heap 是 enum d3d12_memory_va_heap。成功时 heap 是地址的来源；失败时 heap 是本该
 * 取址的那本账（应用堆自选地址失败时为 DATA，表示数据堆与首窗都试过），stats 是
 * 失败时刻两个地址堆的统计（含最大空洞），bo_size 与 va_size 在 BO_SIZE 失败时是
 * BO 的大小与取址长度。 */
struct d3d12_memory_import_info {
   uint32_t fail;
   uint32_t heap;
   uint64_t bo_size;
   uint64_t va_size;
   struct d3d12_address_stats stats;
};

/* 设备后端表 struct d3d12_device_backend（主表）的定义在 d3d12_device_backend.h：它是
 * 本头的分节头，只经本头在这里包含，本头之前的参数结构与前置声明它都用得上。按域的
 * 五个子表另见 d3d12_cmd_backend.h、d3d12_shader_backend.h、d3d12_rt_backend.h、
 * d3d12_sparse_backend.h、d3d12_present_backend.h（各自包含本头，本头不含它们）。 */
#include "d3d12_device_backend.h"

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

/* rk3588gpu-win（UMC-KMOD.T564）：提交点提供者与命令池点表用的稳定队列槽。
 * 键是槽的地址（&dev->retire_slots[i]），随设备存活、不随单条队列销毁而失效：
 * 队列拆除前先把槽标 GONE 并清掉后端队列/完成时间线句柄（此后判点按已完成，
 * 不再解引用已释放的 PanVK 队列与信号量），槽可在下次建队时复用。state 与两个
 * 句柄由 queue_list_lock 保护（判点取共享、建拆队列取独占）；槽数与非视频队列
 * 快照上限一致。 */
#define D3D12_RETIRE_SLOT_COUNT 64u
enum d3d12_retire_slot_state {
   D3D12_RETIRE_SLOT_FREE = 0,
   D3D12_RETIRE_SLOT_ACTIVE = 1,
   D3D12_RETIRE_SLOT_GONE = 2,
};
struct d3d12_retire_slot {
   LONG state;
   void *backend_queue;
   void *completion;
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
   /* 两个 GPU 地址堆的跨档行（模块文档 rk3588gpu-win/docs/d3d12/memory/gpu-va/ 的
    * "跨档行"）已写过哪些档：第 0～3 位是首窗的 50/75/90/95%，第 4～7 位是数据堆
    * 的同四档。建堆导入之后按后端的 address_stats 算出已到的档，新跨过的位用
    * InterlockedOr 占住，占到的那次写一行，每位每台设备只写一行。随设备对象清零。 */
   volatile LONG va_levels_logged;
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
    * （d3d12_queue_borrow_any），从这里取。queue_list_lock 保护链表与提交点槽；
    * 借用改为在锁内给队列记借用计数（queue_list_cv 用于拆队列等借用结束），
    * 借用期间不持链表锁，因此提交内对链表/槽的共享取锁不会再嵌套在借用持有下。
    * 锁次序：队列的提交锁 → queue_list_lock（判点/快照的共享读）；独占者（摘链、
    * 标槽、借用增减）都是叶子。零值即空链表与 SRWLOCK_INIT。 */
   SRWLOCK queue_list_lock;
   CONDITION_VARIABLE queue_list_cv;
   struct d3d12_queue *queue_list_head;
   /* 提交点稳定槽（见上面的 struct d3d12_retire_slot）：键是指向这里某一项的
    * 指针，由 d3d12_queue.c 建队列时占槽，拆队列时标 GONE。 */
   struct d3d12_retire_slot retire_slots[D3D12_RETIRE_SLOT_COUNT];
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

/* 本设备挂的是不是真的 PanVK 设备后端（d3d12_device_backend_panvk）。提交点
 * 判读用它区分生产设备（槽里的完成时间线句柄直读 monitored fence）与单测的假
 * 后端（回退到假后端的 queue_point_done 替身）；也用于只在真后端上注册 PanVK
 * 提交点提供者。 */
bool
d3d12_device_backend_is_panvk(const struct d3d12_device *dev);

/* 设备的内核设备：建设备期间挂在上面 struct d3d12_device 的 kmod_device 一项，
 * 交进内部物理设备之后归物理设备，由本入口从那里读回（实现在
 * d3d12_present_panvk.c；前端不解引用物理设备，那是 PanVK 一侧的结构）。呈现时长的
 * 查询一类要发渲染类 Escape 的前端入口，以及视频的映射、上下文组、编码执行与 IEP2
 * 几份文件，都用它作 kmod 入口的设备参数。还没建出来、已随设备销毁、或单测把设备
 * 对象清零时返回 NULL。前端库（libd3d12umd_fe）的文件经后端表的 kmod_device_get
 * 取，不直调本函数；直调只在同属 PanVK 一侧库的视频文件里。 */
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
