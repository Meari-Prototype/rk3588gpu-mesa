/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"纹理"一节，原样搬出、次序不变，只经伞头包含：本头不含任何头，
 * 用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。这一节的调用规则、
 * 只读约定与所有权写在下面这一节的开头；全局规则与分节总表在 panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-TEX-INTOP、D12-TEX-TVIEW
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_texture.h"
#endif

#ifndef PANVK_D3D12_API_TEXTURE_H
#define PANVK_D3D12_API_TEXTURE_H

/* ==========================================================================
 * 纹理（D12-TEX-INTOP，文档 rk3588gpu-win/docs/d3d12/textures/image-interop/；
 *       D12-TEX-TVIEW，文档 rk3588gpu-win/docs/d3d12/textures/texture-views/；
 *       D12-PVK-API，文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口都在建设备之后、拆逻辑设备之前调用。图像建在
 *   内存一节（D12-MEM-INTOP）导入的内存对象上，绑定的偏移与大小由调用方按
 *   D3D12 的放置规则保证；一个图像只绑一次，销毁之前不重绑。视图建在图像上，
 *   拆视图先于拆图像。
 * - 布局只有一份：修饰符（线性、u-interleaved、AFBC）、平面、大小与子资源
 *   布局都由 PanVK 的 panvk_image_init 决定，调用方不自己算布局。布局类别
 *   掩码挑选修饰符的路线：三类全允许时按 PanVK 的缺省修饰符路线选（可以选
 *   中 AFBC）；仅线性时按线性 tiling 建；掩码不允许 AFBC 时按修饰符列表
 *   {u-interleaved, 线性} 建；两个可显示掩码由本侧指定修饰符，供显示控制器
 *   扫描（见下面两个掩码的说明）；视频平面格式按唯一的一条视频线性路线建（见
 *   下面该掩码的说明）；显式修饰符路线按修饰符参数指定的一个修饰符建（见下面该
 *   掩码的说明）。掩码只收下面七个标准取值，其余取值按参数不合法拒绝。
 * - create_info 是调用方换算好的 VkImageCreateInfo（D3D12 的纹理描述到建图
 *   像参数的换算在前端，模块文档 rk3588gpu-win/docs/d3d12/textures/layouts/）；本节不改
 *   它的内容，也不在调用返回之后保留指向它的指针。布局类别常量的取值与
 *   前端 d3d12_layout_rules.h 的 D3D12_IMAGE_LAYOUT_* 相等，前端适配文件用
 *   static_assert 核对。
 * - 查询与建立走同一套判定：先经 panvk_GetPhysicalDeviceImageFormatProperties2
 *   判可建（不可建时写原因返回 VK_ERROR_FORMAT_NOT_SUPPORTED），再由
 *   panvk_image_init 建布局（检查它的返回值，不走 PanVK 只有 assert 的路径）。
 *   查询按 panvk_GetDeviceImageSubresourceLayoutKHR 的写法建临时图像，不建
 *   Vulkan 对象。
 * - 只读：调用方把 VkImage 当不透明句柄。子资源的偏移、大小、行距、片距、
 *   层距与 AFBC 头部区间经 image_subresource 取；图像的 GPU 地址取
 *   image_create 回的 out_address（内存对象的地址加偏移）。
 * - 所有权：建成的图像归调用方，用 image_destroy 销毁；图像引用内存对象的
 *   存储，销毁图像不改变内存对象。建立失败不留对象：绑定失败先销毁图像，
 *   偏移加大小超过内存对象时不绑定直接销毁。
 * - 参数不合法时写原因并返回 VK_ERROR_INITIALIZATION_FAILED；同一原因只写
 *   第一次。本节入口不加锁，同一图像的建、查、拆由调用方串行化；同一图像的
 *   视图建、拆也由调用方串行化。
 * - 视图的两项（D12-TEX-TVIEW）经设备分发表 CreateImageView 与
 *   DestroyImageView 建拆，与 PanVK 自己建视图走同一条路；交出的两份 32 字节
 *   硬件描述从视图自己的 descs 复制（SRV 用纹理描述，UAV 用存储描述，前端按
 *   视图类别挑），字节就是 PanVK 为这个视图写下的（描述里的数据地址指向
 *   视图自己的描述表，同一图像上的两个视图只在这一字段上不同）。视图参数
 *   只在调用期间读取。深度模板图像建时没有挂格式列表（D3D12 深度族的视图格式
 *   不能构成合法的 VkImageFormatListCreateInfo），视图格式由调用方按同族
 *   换算，单个平面的视图由 PanVK 的建视图路径改写成单平面格式。
 * ========================================================================== */

/* 布局类别：PanVK 选出的修饰符按这三类交回。取值与前端
 * d3d12_layout_rules.h 的 D3D12_IMAGE_LAYOUT_* 相等（前端适配文件有编译期
 * 核对），本头不引前端的头。 */
#define PANVK_D3D12_IMAGE_LAYOUT_LINEAR (1u << 0)
#define PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED (1u << 1)
#define PANVK_D3D12_IMAGE_LAYOUT_AFBC (1u << 2)

/* 布局类别掩码的七个标准取值。提交纹理与带 RT、DS 的放置纹理全允许；不带
 * RT、DS 的放置纹理不用 AFBC；CPU 可见堆上的纹理与行主序描述只允许线性。
 * 后四个是整值比较的路线，不是类别集合：两个可显示资源的路线由本侧指定修饰符，
 * 显示控制器才能扫描（D12-PRES-DISP，模块文档 rk3588gpu-win/docs/d3d12/textures/layouts/ 的
 * "可显示路线"）；视频平面格式的路线同样由本侧指定修饰符（两个平面各一项）；
 * 显式修饰符路线按修饰符参数指定的那一个修饰符建。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL                                    \
   (PANVK_D3D12_IMAGE_LAYOUT_LINEAR |                                        \
    PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED |                                 \
    PANVK_D3D12_IMAGE_LAYOUT_AFBC)
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_NO_AFBC                                \
   (PANVK_D3D12_IMAGE_LAYOUT_LINEAR |                                        \
    PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED)
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY                            \
   (PANVK_D3D12_IMAGE_LAYOUT_LINEAR)
/* 可显示 AFBC：修饰符列表只含 AFBC 16×16、SPARSE、YTR
 * （DRM_FORMAT_MOD_ARM_AFBC 的 0x0800000000000051），PanVK 只按这一种修饰符
 * 建；格式与描述不能按它建时写原因返回失败，不进只有 assert 的修饰符选择路。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC (1u << 3)
/* 可显示线性：按显式修饰符（线性）建，行距取 create_info 的 pNext 链上
 * VkImageDrmFormatModifierExplicitCreateInfoEXT 的 pPlaneLayouts[0].rowPitch
 * （前端 d3d12_texture_panvk.c 从建图像参数的 row_pitch 转交）。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR (1u << 4)
/* 视频平面格式（NV12、P010）：按显式修饰符（线性）建一个两平面的图像，两个平面的
 * 偏移、行距与层距取 pNext 链上显式修饰符的 pPlaneLayouts（前端从建图像参数的布局
 * 转交）。视频单元按"每层亮度后接色度"取参考帧，PanVK 的自然布局不满足，因此这一
 * 路线的平面偏移与层距都由前端指定；多层时每个平面都必须给层距（arrayPitch），
 * 与 pan_layout.c 的 wsi_array_stride_B 同一口径。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR (1u << 5)
/* 显式修饰符：按调用方指定的一个修饰符建。跨 API 共享的纹理按描述块记下的修饰符
 * 重建，修饰符是 PanVK 自己在查询时选出的那一个；前端从建图像参数的 modifier 与
 * row_pitch 转交（d3d12_texture_panvk.c）：
 *   - 线性且带行距时按显式修饰符建（pNext 链上的
 *     VkImageDrmFormatModifierExplicitCreateInfoEXT，单 mip 单层）；
 *   - 其余按只含这一个修饰符的列表建（VkImageDrmFormatModifierListCreateInfoEXT）。
 * 只收线性、AFBC 与 16x16 交错三种：描述块（rk3588gpu-win/docs/d3d12/sharing/shared-resources/）
 * 只携带这三种，前端也只交这三种；其余写原因拒绝。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER (1u << 6)

/* 一次图像查询交回的量。size 是各平面合起来的总字节数（与
 * panvk_GetImageMemoryRequirements2 的非稀疏大小同口径）；alignment 是内存
 * 要求的对齐（PanVK 对非稀疏图像一律 4096）；layout 是 PanVK 选出的修饰符
 * 归类后的单个类别位；plane_count 是平面数（带模板的深度格式自 v9 起拆成
 * 两个平面）。
 *
 * modifier 是 PanVK 为这个描述选出的修饰符原值（64 位 DRM 修饰符）。共享的纹理
 * 按它重建（PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER），创建方也把它记进
 * 描述块。
 *
 * shared_layout_match 回答"这个图像的布局与两个前端共用的布局函数
 * （pan_wddm_shared_layout）按同一组属性算出的布局是否逐级逐平面相同"：偏移、
 * 行距、层距与总大小全相同为真。为假时 shared_layout_diff 是第一处不同的字段名
 * （英文，静态字符串，如 "data size"、"level 2 offset"），为真时为空。逐字节相同
 * 才能让另一侧的 API 按同一个布局打开这块分配，因此这个回答只说布局，不涉及
 * 修饰符本身（修饰符在 modifier 里各自核对）。 */
struct panvk_d3d12_image_info {
   uint64_t size;
   uint64_t alignment;
   uint32_t layout;
   uint32_t plane_count;
   uint64_t modifier;
   bool shared_layout_match;
   const char *shared_layout_diff;
};

/* 一个子资源的布局。offset、size、row_pitch、depth_pitch 与 array_pitch 的
 * 口径与 panvk_GetImageSubresourceLayout2 相同：offset 是子资源数据在图像里
 * 的偏移（相对图像的起点，不含图像绑在内存对象里的偏移）；AFBC 的 row_pitch
 * 按超级块计。afbc_header_offset 与 afbc_header_size 只在 PanVK 选出 AFBC
 * 时非 0：头部区间从子资源的起点开始（头部先于载荷），字节数到载荷起点为
 * 止（含头部之后为满足载荷对齐的垫）；三维图像的子资源不区分 Z 片，这里给
 * 第一个 Z 片的头部区间，其余 Z 片的头部按 depth_pitch 推进。 */
struct panvk_d3d12_subresource_info {
   uint64_t offset;
   uint64_t size;
   uint64_t row_pitch;
   uint64_t depth_pitch;
   uint64_t array_pitch;
   uint64_t afbc_header_offset;
   uint64_t afbc_header_size;
};

/* 不建图像，回答这一描述在给定布局类别掩码下的大小、对齐、布局类别与平面数。
 *
 * 用途：为 D3D12 前端的分配信息入口提供 PanVK 的回答（分配信息在建资源之前
 *       取，覆盖之后任何放置方式下建立的结果）。
 * 调用条件：逻辑设备已建好；create_info 与 out_info 非空；layout_mask 是
 *       上面七个标准掩码之一。create_info 只在调用期间读取；可显示线性掩码
 *       还要求 pNext 链上有显式线性修饰符（行距非 0），可显示 AFBC 掩码要求
 *       描述能按 AFBC 16×16 扫描，显式修饰符掩码要求 pNext 链上有一个线性显式
 *       修饰符（带行距）或一个只含一个修饰符的列表。
 * 返回：成功时 VK_SUCCESS 并填好 out_info；参数为空或掩码不是标准取值时
 *       VK_ERROR_INITIALIZATION_FAILED；可显示掩码的修饰符不能用于这一描述
 *       （格式、形状或显式修饰符不合要求）时 VK_ERROR_FORMAT_NOT_SUPPORTED
 *       或 VK_ERROR_INITIALIZATION_FAILED，并写一行原因；PanVK 判这一描述
 *       不可建（格式不支持、尺寸、mip、层数或采样数超过 PanVK 的上限）时
 *       VK_ERROR_FORMAT_NOT_SUPPORTED；建布局失败时返回
 *       panvk_image_init 的 VkResult。失败时 out_info 不写。
 * 所有权：不改所有权，不建 Vulkan 对象。 */
VkResult
panvk_d3d12_internal_image_query(struct panvk_device *device,
                                 const VkImageCreateInfo *create_info,
                                 unsigned layout_mask,
                                 struct panvk_d3d12_image_info *out_info);

/* 不建图像，回答这一描述能不能按显式修饰符掩码建（后端表"能否用显式修饰符"
 * 一项的实现）。
 *
 * 用途：D3D12 前端在建共享描述之前问这一形状能不能按显式修饰符建；回答"不能"
 *       时前端按普通布局建、描述块不带资源，因此这一问本身不能写拒绝行。
 * 调用条件：逻辑设备已建好；create_info 与 out_reason 非空；create_info 的 pNext
 *       链上有一个线性显式修饰符（带行距）或一个只含一个修饰符的列表，修饰符是
 *       线性、AFBC 或 16x16 交错之一（与显式修饰符掩码的查询、建立同一要求）。
 *       create_info 只在调用期间读取。
 * 返回：成功时 VK_SUCCESS，*out_reason 为空；形状不能用时
 *       VK_ERROR_FORMAT_NOT_SUPPORTED，*out_reason 指向一句英文原因（静态串，
 *       与查询、建立入口的拒绝原因同一组），不写日志；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED，*out_reason 为空。判定条件与
 *       panvk_d3d12_internal_image_query、_create 的显式修饰符掩码一路相同。
 * 所有权：不建 Vulkan 对象，不改所有权。 */
VkResult
panvk_d3d12_internal_image_explicit_usable(
   struct panvk_device *device, const VkImageCreateInfo *create_info,
   const char **out_reason);

/* 查询与建立判可建时两类拒绝（格式查询失败、超出上限）的出现次数。只供单测。
 *
 * 用途：核对仅线性掩码下的失败与其它掩码下的拒绝分开计数。每类第一次出现时
 *       写一行原因，之后只计数；某类计数为 1，说明那一次写出了原因行。
 * 调用条件：out 非空。
 * 所有权：不改所有权。 */
struct panvk_d3d12_image_buildable_log_counts {
   uint32_t format;        /* 全部类别或去 AFBC 掩码下格式查询失败 */
   uint32_t limits;        /* 全部类别或去 AFBC 掩码下超出上限 */
   uint32_t linear_format; /* 仅线性掩码下格式查询失败 */
   uint32_t linear_limits; /* 仅线性掩码下超出上限 */
};

void
panvk_d3d12_image_buildable_log_counts_for_test(
   struct panvk_d3d12_image_buildable_log_counts *out);

/* 图像入口的各类日志计数清零，下一次失败重新写原因行。只供单测，调用时没有
 * 其它线程在调用图像入口。 */
void
panvk_d3d12_image_reset_log_for_test(void);

/* 图像入口的拒绝按原因串登记，回答查询（create 为假）或建立（create 为真）
 * 入口自上次清零以来登记了几种原因：每种原因各写第一次，种数即写出的原因行
 * 数。只供单测。 */
unsigned
panvk_d3d12_image_reason_kinds_for_test(bool create);

/* 在内存对象的偏移上建一个图像并绑定。
 *
 * 用途：为 D3D12 前端的提交与放置纹理提供 PanVK 的 VkImage。
 * 调用条件：逻辑设备与内存对象已建好；create_info、out_image 与 out_address
 *       非空；layout_mask 是上面七个标准掩码之一；offset 加本入口要建出的
 *       大小不超过内存对象的大小。create_info 只在调用期间读取；可显示线性
 *       掩码还要求 pNext 链上有显式线性修饰符（行距非 0），可显示 AFBC 掩码
 *       要求描述能按 AFBC 16×16 扫描，显式修饰符掩码要求 pNext 链上有一个线性
 *       显式修饰符（带行距）或一个只含一个修饰符的列表。建出之后按
 *       pan_wddm_shared_layout 核一次布局（查询入口用的同一组比较），不相同的
 *       第一处字段写一行原因；建立本身不因布局不同而失败（共享的描述块由调用方
 *       按查询入口的回答填）。
 * 返回：成功时 VK_SUCCESS，经 out_image 交出图像、经 out_address 交出图像
 *       的 GPU 地址（内存对象的地址加 offset）；参数为空或掩码不是标准取值
 *       时 VK_ERROR_INITIALIZATION_FAILED；可显示掩码的修饰符不能用于这一
 *       描述时 VK_ERROR_FORMAT_NOT_SUPPORTED 或
 *       VK_ERROR_INITIALIZATION_FAILED，并写一行原因；PanVK 判不可建时
 *       VK_ERROR_FORMAT_NOT_SUPPORTED；偏移加大小超过内存对象时
 *       VK_ERROR_INITIALIZATION_FAILED；建图像或绑定失败时返回它的 VkResult。
 *       绑定失败时 PanVK 一侧先销毁已经建好的图像。
 * 所有权：成功之后图像归调用方，用 panvk_d3d12_internal_image_destroy 销毁；
 *       图像引用内存对象的存储，销毁图像不改变内存对象。 */
VkResult
panvk_d3d12_internal_image_create(struct panvk_device *device,
                                  const VkImageCreateInfo *create_info,
                                  unsigned layout_mask, VkDeviceMemory memory,
                                  uint64_t offset, VkImage *out_image,
                                  uint64_t *out_address);

/* 拆掉建图像入口建出来的图像。
 *
 * 用途：销毁图像对象，不改变它绑定的内存对象。
 * 调用条件：device 或 image 为空时什么也不做。
 * 所有权：销毁之后图像不再可用。 */
void
panvk_d3d12_internal_image_destroy(struct panvk_device *device, VkImage image);

/* 读图像的一个子资源的布局。
 *
 * 用途：为 D3D12 前端的子资源信息入口与拷贝路线提供 PanVK 的布局。
 * 调用条件：image 是本节建图像入口建出来的；out_info 非空；plane、mip_level
 *       与 array_layer 各在图像的平面数、mip 级数与层数之内。平面的编号：
 *       0 是颜色或深度平面，带模板的深度格式的模板平面在末位（平面 1）。
 *       三维图像只有一层，array_layer 传 0。
 * 返回：成功时 VK_SUCCESS 并填好 out_info；参数为空或下标越界时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_image_subresource(struct panvk_device *device,
                                       VkImage image, unsigned plane,
                                       unsigned mip_level, unsigned array_layer,
                                       struct panvk_d3d12_subresource_info *out_info);

/* 一个格式的能力。三组特性位与采样数掩码都由 PanVK 的物理设备查询回答：最优与
 * 线性 tiling 两组取值同 VkFormatFeatureFlags2（PanVK 对两种 tiling 写同一份
 * 回答，两组总相等），buffer 同样是 VkFormatFeatureFlags2；sample_counts 是二维
 * 最优图像的采样数掩码，取值同 VkSampleCountFlags（1、2、4、8、16 的位组合）。
 * 本结构用整数装这两类位，前端另有一份同口径的结构。 */
struct panvk_d3d12_format_features {
   uint64_t optimal_tiling;
   uint64_t linear_tiling;
   uint64_t buffer;
   uint32_t sample_counts;
};

/* 回答一个 Vulkan 格式的能力。
 *
 * 用途：为 D3D12 前端的格式能力入口与多重采样质量入口提供 PanVK 的回答，前端
 *       不自己算特性位与采样档。
 * 调用条件：逻辑设备已建好；out 非空。format 是 Vulkan 格式；没有对应格式时传
 *       VK_FORMAT_UNDEFINED，四组量都为 0。
 * 返回：成功时 VK_SUCCESS 并填好 out；device 或 out 为空时
 *       VK_ERROR_INITIALIZATION_FAILED 并写一行原因（同一原因只写第一次）。
 *       格式在本机不受支持不是失败：三组特性位为 0，二维最优图像也建不了时
 *       采样数掩码为 0。
 * 所有权：不改所有权，不建 Vulkan 对象，不加锁。 */
VkResult
panvk_d3d12_internal_format_features(struct panvk_device *device,
                                     VkFormat format,
                                     struct panvk_d3d12_format_features *out);

/* 一份硬件纹理描述的字节数。取值是 Valhall 的纹理描述（genxml 的 Texture
 * 结构，8 个 32 位字）；v10、v12、v13 的布局逐字段一致，本头按同一取值交出。 */
#define PANVK_D3D12_IMAGE_VIEW_DESC_BYTES 32

/* 一次视图建立的参数。aspects 是 subresourceRange 的 aspectMask（深度与模板
 * 平面的切片按它分开）；level_count 与 layer_count 是明确的个数，不支持"取
 * 剩余"的写法。format 必须带 aspects 覆盖的 aspect（深度平面的视图可以传图像
 * 自己的深度模板格式，单平面格式由 PanVK 的建视图路径改写）；与图像格式同族的
 * 核对归前端（D3D12 的规则），本节不重做。components 原样交给 Vulkan 的分量
 * 映射，IDENTITY 由 Vulkan 运行时展开。
 *
 * usage 是视图用途（VkImageViewUsageCreateInfo），按视图类别只给一位：SRV 为
 * SAMPLED，UAV 为 STORAGE，RTV 为 COLOR_ATTACHMENT，DSV 为
 * DEPTH_STENCIL_ATTACHMENT；须落在图像在所看 aspect 上的用途之内。0 表示不挂
 * 用途结构，视图取图像在所看 aspect 上的全部用途（PanVK 一侧的单测用）。PanVK
 * 只在带 STORAGE 的视图上写存储描述。
 *
 * z_slice_offset 与 z_slice_count 只用于三维视图的存储描述（D3D12 三维 UAV 的
 * FirstWSlice 与 WSize）：count 非 0 时挂 VkImageViewSlicedCreateInfoEXT，
 * 存储描述的 z=0 落在第 z_slice_offset 片、深度为 z_slice_count；count 为 0
 * 时取这一级的全部 z 片。PanVK 不对应用报 VK_EXT_image_sliced_view_of_3d，这一
 * 结构只经本入口使用。
 *
 * min_lod 是采样视图的最小 LOD（D3D12 SRV 的 ResourceMinLODClamp），按图像的
 * mip 号计（不减视图的第一级）。大于 0 时挂 VkImageViewMinLodCreateInfoEXT，
 * 须不超过视图的最后一级；PanVK 的建视图路径把它换成视图空间写进纹理描述的
 * Minimum LOD（pan_min_lod_view_space）。0 表示不钳制。PanVK 不对应用报
 * VK_EXT_image_view_min_lod，这一结构同样只经本入口使用。 */
struct panvk_d3d12_image_view_params {
   VkImage image;
   VkFormat format;
   VkImageViewType type;
   VkImageAspectFlags aspects;
   uint32_t base_mip_level;
   uint32_t level_count;
   uint32_t base_array_layer;
   uint32_t layer_count;
   VkComponentMapping components;
   VkImageUsageFlags usage;
   uint32_t z_slice_offset;
   uint32_t z_slice_count;
   float min_lod;
};

/* 一次视图建立交出的两份硬件描述。texture 是采样视图（SRV）用的纹理描述，
 * storage 是存储视图（UAV）用的存储描述；字节布局是 Valhall 的纹理描述，
 * 本头不引 genxml 的头，用字节装。视图用途不带 STORAGE 时 PanVK 不写存储
 * 描述，storage 交全 0。 */
struct panvk_d3d12_image_view_descs {
   uint8_t texture[PANVK_D3D12_IMAGE_VIEW_DESC_BYTES];
   uint8_t storage[PANVK_D3D12_IMAGE_VIEW_DESC_BYTES];
};

/* 为一个纹理视图建 PanVK 的 VkImageView，交出视图句柄与两份 32 字节描述。
 *
 * 用途：为 D3D12 前端的 SRV 与 UAV 记录载荷提供 PanVK 的视图与硬件描述，
 *       描述就是 PanVK 为这个视图写下的字节（不重算、不改写）。
 * 调用条件：逻辑设备与图像已建好；params、out_view 与 out_descs 非空；
 *       image 非空；type 与图像的类型相容（一维看一维，二维看二维，三维看
 *       三维，二维看三维图像要有 2D_ARRAY_COMPATIBLE 位，立方要有
 *       CUBE_COMPATIBLE 位）；aspects 非 0 且都落在图像的 aspect 里；format
 *       非 VK_FORMAT_UNDEFINED 且带 aspects 覆盖的 aspect；level_count 与
 *       layer_count 非 0，mip 与层的范围不超出图像；三维视图的层范围是 0 与
 *       1，z 片范围不超出这一级的深度；二维视图看三维图像时只有一级 mip，层按
 *       这一级的 z 片数核对；usage 落在图像在所看 aspect 上的用途之内；
 *       min_lod 不是 NaN、不小于 0、不超过视图的最后一级。
 *       纹理描述总能写出（PanVK 对采样、附件与存储用途的视图都写纹理描述，
 *       附件视图的那一份供预载逻辑用）；存储描述只在 usage 带 STORAGE 时写。
 *       params 只在调用期间读取。
 * 返回：成功时 VK_SUCCESS，经 out_view 交出视图、经 out_descs 交出两份描述；
 *       参数不合法 VK_ERROR_INITIALIZATION_FAILED；建视图失败返回它的
 *       VkResult。
 * 所有权：成功之后视图归调用方，用 panvk_d3d12_internal_image_view_destroy
 *       销毁；视图引用图像的存储，销毁视图不改变图像。 */
VkResult
panvk_d3d12_internal_image_view_create(
   struct panvk_device *device,
   const struct panvk_d3d12_image_view_params *params, VkImageView *out_view,
   struct panvk_d3d12_image_view_descs *out_descs);

/* 拆掉建视图入口建出来的视图。
 *
 * 用途：销毁视图对象。
 * 调用条件：device 或 view 为空时什么也不做；拆视图先于拆它引用的图像。
 * 所有权：销毁之后视图不再可用。 */
void
panvk_d3d12_internal_image_view_destroy(struct panvk_device *device,
                                        VkImageView view);

#endif /* PANVK_D3D12_API_TEXTURE_H */
