/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"稀疏"一节，原样搬出、次序不变，只经伞头包含：本头不含任何头，
 * 用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。这一节的调用规则、
 * 只读约定与所有权写在下面这一节的开头；全局规则与分节总表在 panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-TILE-RSVD、D12-TILE-MAP
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_sparse.h"
#endif

#ifndef PANVK_D3D12_API_SPARSE_H
#define PANVK_D3D12_API_SPARSE_H

/* ==========================================================================
 * 稀疏（D12-TILE-RSVD 与 D12-TILE-MAP，文档 rk3588gpu-win/docs/d3d12/tiled/reserved/ 与
 * rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）
 *
 * 调用规则：
 *
 * - 这一节供 D3D12 的保留资源与块映射使用。保留资源在 PanVK 一侧是带
 *   VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT
 *   的缓冲，或带 VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
 *   VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT 的二维最优 tiling 图像；块映射是它们
 *   的稀疏绑定，绑定的内存是 D3D12 堆的 PanVK 内存对象与 64 KiB 偏移。PanVK 的
 *   稀疏对象各占一段自己的 VidMm 预留（panvk_sparse.h），地址由本节入口交回。
 * - 块的大小按 D3D12 的 64 KiB 约定（PANVK_D3D12_SPARSE_TILE_BYTES）：缓冲的段
 *   大小取"字节数按 64 KiB 向上取整"，图像的一个块是 panvk_sparse.h 的块形状。
 *   缓冲入口按 64 KiB 取整后建对象，因此最后一块不满时也能整块绑定。
 * - 绑定入口一次只收一个对象（缓冲或图像之一）的一批操作，这与
 *   panvk_sparse_bind_after 的约束相同（页表更新一次只落在一个预留段里）。操作
 *   个数不设上限；分块由 panvk_sparse.h 的传输按 128 项做。
 * - 绑定排在给定的 D3D12 队列的给定完成点之后：queue 非空时一律取队列的完成
 *   时间线的监视栅栏与点作为同步点，after_value 为 0 时同样如此。队列尚未提交过
 *   时完成时间线停在 0，页表更新排在"到达 0"之后，即立即执行。
 * - 给了队列的绑定只排队、不在 CPU 上等完成点（panvk_sparse.h 的
 *   PANVK_SPARSE_BIND_QUEUED）：页表更新排出之后，在队列的内核上下文上 GPU 等
 *   完成时间线到达完成点，此后交到这个上下文的工作都排在页表更新之后。队列上
 *   排着应用的 GPU 等待时入口因此不阻塞。随后把队列的下一个信号点推进到完成点
 *   （panvk_d3d12_internal_queue_note_sparse_done），下一次提交的信号值从完成点
 *   加一。
 * - 当 D3D12 传输上的 kmod 设备没有设备稀疏上下文时，不带同步点的页表更新会落到
 *   设备稀疏上下文，被 panvk_sparse_update 拒绝。因此，queue 非空时点为 0 也给
 *   同步点。
 * - queue 为空且 after_value 为 0 时用设备稀疏上下文（仅在有它的设备上可用）；
 *   queue 为空而 after_value 非 0 时写原因并拒绝。queue 为空时，绑定完成点只在
 *   调用期间有意义。
 * - 只读：调用方把缓冲、图像、内存对象与队列当不透明指针，不读也不写它们的
 *   字段。需要偏移、块数或布局时用本节与图像一节的入口取。
 * - 失败时 PanVK 一侧写原因（对象、操作下标、字段与取值）；调用方不重复写原因。
 * - 所有权：建与拆成对，谁建谁拆。稀疏对象的销毁之前，调用方必须已经等到它的
 *   最后一次绑定的完成点（panvk_sparse_bind_after 的说明）。
 * - 逻辑设备已建好；除两个销毁入口外都在建设备之后、拆逻辑设备之前调用。稀疏
 *   图像的销毁早于绑定它的内存对象；销毁逻辑设备之前先拆全部稀疏对象。
 * ========================================================================== */

/* D3D12 的块大小（字节）。缓冲的一个块与图像的一个标准块都按它算：缓冲的段长
 * 与块数是字节数按它向上取整；图像的逐块绑定目标由 D3D12 前端按标准的块形状换算
 * 到像素区域后交下来。 */
#define PANVK_D3D12_SPARSE_TILE_BYTES 65536ull

/* 稀疏缓冲的建立结果。tile_count 是字节数按 64 KiB 向上取整后的块数（最后一块
 * 可以只含部分有效字节）；address 是段起点（64 KiB 对齐）。 */
struct panvk_d3d12_sparse_buffer_info {
   uint64_t address;
   uint64_t tile_count;
};

/* 一张稀疏驻留二维图像的布局。granularity 是图像格式报告的块形状（像素），
 * standard 回答块形状是否标准（带 NONSTANDARD_BLOCK_SIZE_BIT 时为假）；mip 尾的
 * 四项与 VkSparseImageMemoryRequirements 同口径（offset 与 size 相对图像的段起点，
 * stride 是切片之间的层距）；single_miptail 回答所有切片共用一份 mip 尾。打包
 * 部分每切片一份，块数就是 size 按 64 KiB 向上取整。 */
struct panvk_d3d12_sparse_image_layout {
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

/* 一张二维图像能不能按稀疏驻留建：supported 为假时其余字段为 0。granularity 是
 * 块形状（像素），standard 回答块形状是否标准。采样数不为 1、格式没有 Vulkan
 * 对应项或格式与用途不被 PanVK 的稀疏查询接受时为假。采样数不为 1 时一律为假：
 * panvk_GetPhysicalDeviceSparseImageFormatProperties2（panvk_physical_device.c）
 * 不为多重采样的稀疏驻留图像回答属性。因此 D3D12 前端的 TILED 位只按单采样查本
 * 结构；平铺资源的 4 采样质量档另看 panvk_d3d12_sparse_features 的
 * sparse_residency_4_samples。 */
struct panvk_d3d12_sparse_format_props {
   bool supported;
   bool standard;
   uint32_t granularity_width;
   uint32_t granularity_height;
   uint32_t granularity_depth;
};

/* 物理设备的稀疏特性报告（建保留资源与判层级用）。六项取 VkPhysicalDeviceFeatures
 * 的同名稀疏项与 VkPhysicalDeviceVulkan12Properties / VkPhysicalDeviceSparseProperties
 * 的两项；都是物理设备报告的原值，不是启用表里的值。 */
struct panvk_d3d12_sparse_features {
   bool sparse_binding;
   bool sparse_residency_buffer;
   bool sparse_residency_image_2d;
   bool residency_standard_2d_block_shape;
   bool sparse_residency_4_samples;
   bool filter_minmax_single_component_formats;
};

/* 一项不透明区间的绑定目标：对象段内的字节偏移与长度，加绑定到的内存对象与偏移。
 * 缓冲的块、图像的 mip 尾（含全部切片的一份）都用这一种。memory 为空时映到设备的
 * 黑洞（PanVK 为未驻留部分准备的分配），不是每资源零页：零页由 D3D12 前端按设计
 * 第 5 条建一块普通内存并绑到整份资源上。 */
struct panvk_d3d12_sparse_opaque_bind {
   uint64_t resource_offset;
   uint64_t size;
   VkDeviceMemory memory;
   uint64_t memory_offset;
};

/* 一项图像区域的绑定目标：子资源、像素偏移与范围（单切片）、内存对象与偏移。
 * 区域按块形状切块，右下缘由 PanVK 按 mip 尺寸裁。 */
struct panvk_d3d12_sparse_image_bind {
   VkDeviceMemory memory;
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

/* 一个对象的一批绑定。buffer 与 image 恰好一个非空。 */
struct panvk_d3d12_sparse_bind {
   VkBuffer buffer;
   VkImage image;
   const struct panvk_d3d12_sparse_opaque_bind *opaque;
   uint32_t opaque_count;
   const struct panvk_d3d12_sparse_image_bind *image_binds;
   uint32_t image_bind_count;
};

/* 建一个稀疏驻留缓冲。
 *
 * 用途：为 D3D12 的保留缓冲提供 PanVK 的 VkBuffer，并交出段起点与块数。
 * 调用条件：逻辑设备已建好；size 非 0；out_buffer 与 out_info 非空。usage 取
 *       VkBufferUsageFlags 的位（前端按 D3D12 的缓冲标志换算）。对象大小取 size
 *       按 64 KiB 向上取整，段的大小由 PanVK 的预留再按 64 KiB 取整。size 超过
 *       PanVK 的缓冲上限时无法创建。
 * 返回：成功时 VK_SUCCESS，经 out_buffer 交出缓冲、经 out_info 交出段起点与块数
 *       （字节数按 64 KiB 向上取整，最后一块可以不满）；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED 并写一行原因；建缓冲失败时返回它的
 *       VkResult。
 * 所有权：成功之后缓冲归调用方，用 panvk_d3d12_internal_sparse_buffer_destroy
 *       销毁；销毁之前须等到最后一次绑定的完成点。 */
VkResult
panvk_d3d12_internal_sparse_buffer_create(
   struct panvk_device *device, uint32_t usage, uint64_t size,
   VkBuffer *out_buffer, struct panvk_d3d12_sparse_buffer_info *out_info);

/* 拆掉稀疏缓冲入口建出来的缓冲。
 *
 * 调用条件：最后一次绑定的完成点已到。段里仍有的映射无需先绑回黑洞或零页：
 *       Windows 上销毁先放身份 BO，再按预留起点整段释放预留，段里的映射随之放掉
 *       （panvk_buffer.c 的 panvk_DestroyBuffer）。 */
void
panvk_d3d12_internal_sparse_buffer_destroy(struct panvk_device *device,
                                           VkBuffer buffer);

/* 建一张稀疏驻留二维图像。
 *
 * 用途：为 D3D12 的保留纹理提供 PanVK 的 VkImage，并交出段起点。
 * 调用条件：逻辑设备已建好；create_info 与两个输出非空；imageType 是二维、
 *       samples 是 1、tiling 是 VK_IMAGE_TILING_OPTIMAL、pNext 为空（不用 AFBC、
 *       修饰符列表与显式修饰符）、mipLevels 非 0、extent 非 0；格式只有一个
 *       aspect（单平面），格式与用途被 PanVK 的稀疏图像查询接受。这里不检查
 *       D3D12 的建立标志：调用方交来的 create_info 由本入口再加两个稀疏位。
 * 返回：成功时 VK_SUCCESS，经 out_image 交出图像、经 out_address 交出段起点；
 *       参数为空或取值不合上面条件时 VK_ERROR_INITIALIZATION_FAILED 并写一行
 *       原因；建图像失败时返回它的 VkResult（格式不支持时是
 *       VK_ERROR_FORMAT_NOT_SUPPORTED）。
 * 所有权：成功之后图像归调用方，用 panvk_d3d12_internal_sparse_image_destroy
 *       销毁；销毁之前须等到最后一次绑定的完成点。 */
VkResult
panvk_d3d12_internal_sparse_image_create(
   struct panvk_device *device, const VkImageCreateInfo *create_info,
   VkImage *out_image, uint64_t *out_address);

/* 拆掉稀疏图像入口建出来的图像。
 *
 * 调用条件：最后一次绑定的完成点已到。段里仍有的映射无需先绑回黑洞或零页：
 *       Windows 上销毁先放身份 BO，再按预留起点整段释放预留，段里的映射随之放掉
 *       （panvk_image.c 的 panvk_DestroyImage）。 */
void
panvk_d3d12_internal_sparse_image_destroy(struct panvk_device *device,
                                          VkImage image);

/* 取一张稀疏驻留二维图像的布局（块形状、标准与否、mip 尾的四项与 SINGLE_MIPTAIL
 * 位）。
 *
 * 用途：D3D12 前端按它算打包部分的级数与块数，并与自己按标准块形状算出的标准级
 *       块号空间核对。
 * 调用条件：image 是 sparse_image_create 建出来的、带驻留位；out 非空。
 * 返回：成功时 VK_SUCCESS 并填好 out；参数为空或图像不带驻留位时
 *       VK_ERROR_INITIALIZATION_FAILED 并写一行原因；PanVK 的
 *       GetImageSparseMemoryRequirements2 不回任何一项时同样拒绝并写原因。
 * 所有权：不改所有权，不建对象。 */
VkResult
panvk_d3d12_internal_sparse_image_layout(
   struct panvk_device *device, VkImage image,
   struct panvk_d3d12_sparse_image_layout *out);

/* 回答一个格式与采样数能不能按稀疏驻留二维图像建（格式、采样数 → 支持与否与块
 * 形状），供 D3D12 的 TILED 格式位与平铺多重采样质量档。
 *
 * 用途：前端在回答格式支持与质量档时取 PanVK 的稀疏查询，不自己写条件表。
 * 调用条件：逻辑设备已建好；out 非空；samples 取 VkSampleCountFlagBits 的原值；
 *       usage 取 VkImageUsageFlags 的位。查询按二维、最优 tiling、带驻留位的
 *       图像做（与 sparse_image_create 同一组条件）。
 * 返回：查询运行完时 VK_SUCCESS，out->supported 回答支持与否，支持时填好块形状；
 *       格式没有 Vulkan 对应项、采样数不为 1、用途不被接受或块形状不合法时
 *       supported 为假，其余字段为 0，不算失败；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED 并写一行原因。
 * 所有权：不改所有权，不建对象。 */
VkResult
panvk_d3d12_internal_sparse_format_props(
   struct panvk_device *device, VkFormat format, uint32_t samples,
   uint32_t usage, struct panvk_d3d12_sparse_format_props *out);

/* 取物理设备的稀疏特性报告（六项）。
 *
 * 用途：供前端判保留资源与块映射的层级（d3d12_reserved.c 的
 *       d3d12_reserved_tiled_tier），前端因此不读 PanVK 的特性表。六项都是物理设备报告的原值（supported_features 与 properties），
 *       不是内部逻辑设备的启用表。
 * 调用条件：物理设备已建好；out 非空。只读，不加锁。
 * 返回：取到时为真；device、out 或物理设备为空时返回假并写一行原因。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_sparse_features(
   struct panvk_device *device, struct panvk_d3d12_sparse_features *out);

/* 把一个稀疏对象的一批绑定排到页表更新上，排在给定队列的给定完成点之后。
 *
 * 用途：D3D12 的 UpdateTileMappings 与 CopyTileMappings 的页表更新落到这里。一次
 *       调用一个对象的一批操作：缓冲只用 opaque，图像的不透明区间（mip 尾）用
 *       opaque、图像区域用 image_binds。
 * 调用条件：逻辑设备已建好；batch 非空，buffer 与 image 恰好一个非空；
 *       after_value 非 0 时 queue 是这条 D3D12 队列（它的完成时间线已信号到
 *       after_value）；out_done 非空。opaque 的偏移与长度落在对象段内、内存加
 *       偏移落在内存对象内；图像区域的子资源与范围落在图像内。
 * 返回：成功时 VK_SUCCESS，经 out_done 交出完成点（没有操作时等于调用方给的
 *       点）；queue 非空时入口不在 CPU 上等完成点，完成点由队列上下文里的 GPU
 *       等待接住，队列的下一个信号点推进到 out_done。queue 为空（设备稀疏上下文）
 *       时返回前 CPU 已看到完成点。参数不合、队列的完成时间线取不到监视栅栏或
 *       页表更新失败时，PanVK 一侧写原因（对象、操作下标、字段与取值），返回
 *       VK_ERROR_UNKNOWN、VK_ERROR_DEVICE_LOST 或 VK_ERROR_OUT_OF_DEVICE_MEMORY；
 *       同一次调用里已完成的块不回滚，调用方按失败处理整个对象。queue 非空时，
 *       失败而 out_done 不为 0 表示至少一块页表更新已排出（全部排出而 GPU 等待
 *       发不出去，或中途一块回错而前面的块已排出并已对其完成点发过 GPU 等待）：
 *       out_done 是已排出部分的完成点，队列的下一个信号点照样推进到它，调用方的
 *       同步点也要从它算起；out_done 为 0 时一块都没排出，队列的点不动。
 * 所有权：不改所有权；两个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_sparse_bind(struct panvk_device *device,
                                 struct panvk_d3d12_queue *queue,
                                 uint64_t after_value,
                                 const struct panvk_d3d12_sparse_bind *batch,
                                 uint64_t *out_done);

/* 把一个对象的整段重复映射到一块内存的 [memory_offset, memory_offset + range)：
 * range 是 64 KiB 的整数倍且整除段长。D3D12 前端用它在建立保留资源时把整份资源
 * 绑到零页，之后每次把块映回零页也用它（一次一块）。
 *
 * 调用条件与返回同 panvk_d3d12_internal_sparse_bind；buffer 与 image 恰好一个
 * 非空，memory 是 PanVK 内存对象（不能为空）。 */
VkResult
panvk_d3d12_internal_sparse_bind_repeat(
   struct panvk_device *device, struct panvk_d3d12_queue *queue,
   uint64_t after_value, VkBuffer buffer, VkImage image, VkDeviceMemory memory,
   uint64_t memory_offset, uint64_t range, uint64_t *out_done);

/* 一条 D3D12 队列的完成时间线的句柄；queue 为空时回 VK_NULL_HANDLE。绑定的
 * 排序点由稀疏一节从它取（队列一节建的监视栅栏时间线）。 */
VkSemaphore
panvk_d3d12_internal_queue_completion(struct panvk_d3d12_queue *queue);

/* 把队列的下一个提交信号点推进到 done（只增不减）。稀疏绑定排出之后由稀疏一节
 * 调用：页表更新完成时分页上下文把完成时间线信号到完成点；CPU 没有等到完成点，
 * 次序由稀疏一节在队列上下文里发的 GPU 等待保证。下一次提交必须信号完成点加一，
 * 否则前后两次提交的信号值会重复或倒序。queue 为空时什么也不做。 */
void
panvk_d3d12_internal_queue_note_sparse_done(struct panvk_d3d12_queue *queue,
                                            uint64_t done);

#endif /* PANVK_D3D12_API_SPARSE_H */
