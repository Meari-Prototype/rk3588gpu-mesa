/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"光线追踪"与"光追管线"两节，原样搬出、次序不变，只经伞头包含：
 * 本头不含任何头，用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。
 * 这几节的调用规则、只读约定与所有权写在下面各节的开头；全局规则与分节总表在
 * panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-ADV-RT
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_rt.h"
#endif

#ifndef PANVK_D3D12_API_RT_H
#define PANVK_D3D12_API_RT_H

/* ==========================================================================
 * 光线追踪（D12-ADV-RT，模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/ 的"D3D12 一侧
 * 与 PanVK 一侧的分工"；后端表的一节见 d3d12_rt_backend.h）
 *
 * 这一节收五个入口：取一次构建的三项大小、录构建（含内联构建后信息）、录拷贝、
 * 录构建后信息、取驱动匹配标识。它们是 D3D12 前端与 PanVK 一侧的分工里 PanVK 的
 * 一侧：前端把 DDI 的结构核对并换成中立结构（d3d12_rt_rules.h），把目标、源与
 * 草稿的 GPU 地址经地址查找表（d3d12_va_map.h）换成"堆的 VkBuffer + 偏移"，经
 * 后端表交给本节；本节换成 Vulkan 的结构，调公共运行时的构建与三个拷贝入口，以及
 * 工具可视化的解码入口 accel_struct_decode（panvk_vX_acceleration_structure.c，见
 * panvk_acceleration_structure.h）。
 *
 * 调用规则：
 *
 * - 内部逻辑设备必须启用 VK_KHR_acceleration_structure：五个入口都经设备分发
 *   表调 PanVK 的对应入口，分发表按启用名单装（vk_device_dispatch_table_load
 *   经 vkGetDeviceProcAddr 查），扩展没有启用时那些成员是空。建设备的入口按
 *   物理设备的报告启用四个光线追踪扩展；物理设备没有报告（开关 RK_VK_RT 关、
 *   或架构低于 10）时本节的入口写原因拒绝，前端不调用（D3D12 一侧的层级回答
 *   为 0 时不经后端表）。
 * - 目标、源、草稿与构建后信息的目的地都按不透明指针传 VkBuffer（D3D12 的堆
 *   后端缓冲），随调用给出缓冲总大小与缓冲内的偏移；顶点、索引、AABB、实例与
 *   变换数组的地址仍是 GPU 地址原值（公共构建代码按地址读输入数据，不经
 *   VkBuffer）。序列化与反序列化的内存一侧交 GPU 地址原值。
 * - 加速结构对象按地址临时搭出：本节在栈上搭 struct vk_acceleration_structure
 *   （buffer、offset、size = 缓冲余下字节；vk_object_base_init 与
 *   vk_object_base_finish 成对），只在这一次录制里使用。前提是公共构建代码与
 *   PanVK 在录制期间只读对象的 buffer 与 offset、不保存对象指针
 *   （vk_cmd_build_acceleration_structures 的 bvh_states 在函数内分配与释放，
 *   三个拷贝入口都在回调内解引用）。
 * - 构建后信息按头部字段用 GPU 拷贝写（不为它分配查询）：构建与拷贝改命令
 *   缓冲里的计算状态，构建后信息的目的侧是拷贝，两步之间补一条"加速结构写 →
 *   拷贝读"的屏障。TOOLS_VISUALIZATION 拷头部偏移 104 的 8 字节，即构建时算好
 *   的解码大小（工具据此为解码结果分配缓冲），结构本体由拷贝模式的
 *   VISUALIZATION_DECODE_FOR_TOOLS（中立编号 4）解码。
 * - 只读：调用方不改本节结构的字段，结构与结构指向的几何数组只在调用期间读取。
 * - 失败时本节写原因（对象、字段与取值），同一原因只写第一次、之后只计数。
 *   VkResult 折算成 HRESULT 是 D3D12 前端的事。
 * - 所有权：不改所有权，不建对象。命令缓冲来自命令一节且正在录制。
 * - 线程：入口不加锁，同一命令缓冲的调用由调用方串行化（与命令一节同一条）。
 * ========================================================================== */

/* OMM 链接的索引类型（D12-ADV-RT 的 T89）。取值与 bvh/pan_bvh.h 的
 * PAN_OMM_INDEX_* 相同（NONE 0、U8 1、U16 2、U32 3）：NONE 表示这份几何没有
 * 索引缓冲，三角形的序号就是 OMM 数组的项号。两侧各写一份是因为本头不引
 * bvh/pan_bvh.h（前端与内部接口头都不引 PanVK 的 BVH 头），相等由
 * panvk_d3d12_rt.c 的编译期断言对上，前端的 d3d12_rt_rules.h 一侧由
 * d3d12_device_panvk.c 断言对上。 */
#define PANVK_D3D12_RT_OMM_INDEX_NONE 0u
#define PANVK_D3D12_RT_OMM_INDEX_U8 1u
#define PANVK_D3D12_RT_OMM_INDEX_U16 2u
#define PANVK_D3D12_RT_OMM_INDEX_U32 3u

/* 一份几何的中立描述。编号取值与 Vulkan 的枚举相同：type 是 VkGeometryTypeKHR
 * 的取值（三角形 0、AABB 1），flags 是 VK_GEOMETRY_OPAQUE_BIT_KHR（0x1）与
 * VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR（0x2）两位，vertex_format
 * 是 VkFormat 的取值（AABB 为 VK_FORMAT_UNDEFINED，即 0），index_type 是
 * VkIndexType 的取值（无索引 1000165000、16 位 0、32 位 1）。地址是 GPU 地址
 * 原值。primitive_count 是三角形或 AABB 的个数，max_vertex 是
 * max(1, VertexCount) - 1（AABB 为 0）。与前端 d3d12_rt_rules.h 的
 * struct d3d12_rt_geometry 同形，字段由后端表的转接逐个换算。
 *
 * OMM 链接（D12-ADV-RT 的 T89）：D3D12 的 OMM_TRIANGLES_0110 几何在这里仍是
 * type 0（三角形），多出的六个 omm_* 字段是那份链接。D3D12 一侧按地址交 OMM
 * 数组，不建 VkMicromapEXT 对象（设计第 8 条）：omm_array_address 是 OMM 数组的
 * GPU 地址原值，PanVK 内部不为它建 Vulkan 对象，调用时按地址交给构建（构建只
 * 引用它、不拷内容，遍历时才读）。omm_index_type 取值见下面的
 * PANVK_D3D12_RT_OMM_INDEX_*，omm_index_address 与 omm_index_stride 是索引缓冲的
 * 地址与步长，omm_base_location 是原值；omm_linked 为真才有效。 */
struct panvk_d3d12_rt_geometry {
   unsigned type;
   unsigned flags;
   unsigned vertex_format;
   uint64_t vertex_stride;
   uint32_t vertex_count;
   uint64_t vertex_address;
   unsigned index_type;
   uint64_t index_address;
   uint64_t transform_address;
   uint64_t aabb_stride;
   uint64_t aabb_address;
   uint32_t primitive_count;
   uint32_t max_vertex;
   bool omm_linked;
   uint64_t omm_array_address;
   uint64_t omm_index_address;
   uint64_t omm_index_stride;
   unsigned omm_index_type;
   uint32_t omm_base_location;
};

/* 一次构建的中立描述。type 是 VkAccelerationStructureTypeKHR 的取值（顶层 0、
 * 底层 1）；flags 是已知八位构建标志（前五位与 Vulkan 的同名位相同，0110 档的
 * ALLOW_OMM_UPDATE 0x40 与 ALLOW_DISABLE_OMMS 0x80 也与 Vulkan 的第 6、7 位同值；
 * ALLOW_DATA_ACCESS 0x100 被前端拒绝、不会出现在这里；PERFORM_UPDATE 不含在里面，
 * 单列 update）；顶层的 geometry_count 为 0、
 * geometries 为空，实例个数与实例描述数组的地址取 instance_count 与
 * instance_address（指针数组时 instance_array_of_pointers 为真）；底层的
 * geometry_count 是几何个数，geometries 指向调用方提供的数组。与前端
 * d3d12_rt_rules.h 的 struct d3d12_rt_build_desc 同形。 */
struct panvk_d3d12_rt_build_desc {
   unsigned type;
   unsigned flags;
   bool update;
   uint32_t geometry_count;
   const struct panvk_d3d12_rt_geometry *geometries;
   uint32_t instance_count;
   uint64_t instance_address;
   bool instance_array_of_pointers;
};

/* 一个加速结构在缓冲里的位置：堆的 VkBuffer（不透明指针）、缓冲内的偏移与
 * 缓冲总大小。栈上对象的大小取 size - offset（缓冲余下的字节）。 */
struct panvk_d3d12_rt_as_location {
   VkBuffer buffer;
   uint64_t offset;
   uint64_t size;
};

/* 取构建大小的三项结果：结构本体的大小、构建草稿与更新草稿的大小。 */
struct panvk_d3d12_rt_build_sizes {
   uint64_t result_size;
   uint64_t build_scratch_size;
   uint64_t update_scratch_size;
};

/* 一项构建后信息：类型与目的缓冲里的偏移。info_type 是
 * D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_TYPE 的取值，也是
 * D3D12 前端中立编号的取值（压缩后大小 0、工具可视化 1、序列化 2、当前大小 3）；
 * 目标字节数随类型是 8、8、16、8。 */
struct panvk_d3d12_rt_postbuild_info {
   unsigned info_type;
   VkBuffer dest_buffer;
   uint64_t dest_offset;
};

/* 一次构建的参数。dest 与 scratch 是目标与草稿在堆缓冲里的位置；src 只在
 * update 为真时给（PERFORM_UPDATE 的源，原地更新时与 dest 相同，非更新时
 * buffer 为空）。postbuilds 是随这次构建一起发的内联构建后信息（个数与数组；
 * 都可以为空），在构建之后补屏障再录。desc 指向调用方提供的描述，只在调用
 * 期间读取。 */
struct panvk_d3d12_rt_build_args {
   const struct panvk_d3d12_rt_build_desc *desc;
   struct panvk_d3d12_rt_as_location dest;
   struct panvk_d3d12_rt_as_location scratch;
   struct panvk_d3d12_rt_as_location src;
   uint32_t postbuild_count;
   const struct panvk_d3d12_rt_postbuild_info *postbuilds;
};

/* 一次拷贝的参数。mode 是中立编号：克隆 0、压缩 1、序列化 2、反序列化 3 与
 * VkCopyAccelerationStructureModeKHR 同值；工具可视化 4 是本驱动自己的编号
 * （D3D12 的 VISUALIZATION_DECODE_FOR_TOOLS，与 D3D12 前端 d3d12_rt_rules.h 的
 * D3D12_RT_COPY_MODE_VISUALIZE 同值，不是 Vulkan 的取值）。
 * 源与目的的哪一侧是加速结构、哪一侧是内存地址由模式决定：克隆与压缩两侧都是
 * 加速结构（src_as 与 dst_as）；序列化的源是加速结构、目的是内存地址
 * （dst_address）；反序列化的源是内存地址（src_address）、目的是加速结构；工具
 * 可视化的源是加速结构，目的是内存一侧的地址（dst_address），dst_as 另给出目的
 * 缓冲、偏移与缓冲从偏移起的余下字节数（此时 dst_as.size 就是这个余下字节数，
 * 不是缓冲的总大小——解码大小只有加速结构头部知道，写不写得下要按它判）。另一侧的
 * 字段不读，调用方写 0。 */
#define PANVK_D3D12_RT_COPY_MODE_VISUALIZE 4u

struct panvk_d3d12_rt_copy_args {
   unsigned mode;
   struct panvk_d3d12_rt_as_location src_as;
   struct panvk_d3d12_rt_as_location dst_as;
   uint64_t src_address;
   uint64_t dst_address;
};

/* 一次构建后信息的参数：一份类型与目的地、多个源（DDI 的一次调用一个类型、
 * NumSourceAccelerationStructures 个源）。sources 指向调用方提供的数组，只在
 * 调用期间读取。 */
struct panvk_d3d12_rt_postbuild_args {
   unsigned info_type;
   VkBuffer dest_buffer;
   uint64_t dest_offset;
   uint32_t source_count;
   const struct panvk_d3d12_rt_as_location *sources;
};

/* 一份 OMM 数组构建的中立描述（D12-ADV-RT 的 T88）。counts 是 26 个"细分级 ×
 * 格式"组的项数，组号与 bvh/pan_omm.h 的 pan_omm_group_index 相同；triangle_count
 * 是总和。input_buffer 与 desc_address 是应用的原始数据与逐项描述数组的 GPU
 * 地址，desc_stride 是逐项描述的步长。 */
#define PANVK_D3D12_RT_OMM_GROUP_COUNT 26u

struct panvk_d3d12_rt_omm_build_desc {
   uint32_t triangle_count;
   uint32_t counts[PANVK_D3D12_RT_OMM_GROUP_COUNT];
   uint64_t input_buffer;
   uint64_t desc_address;
   uint64_t desc_stride;
};

/* 一次 OMM 数组构建的参数：中立描述、目标与草稿在堆缓冲里的位置、内联构建后
 * 信息（OMM 数组不更新，没有源）。 */
struct panvk_d3d12_rt_omm_build_args {
   const struct panvk_d3d12_rt_omm_build_desc *desc;
   struct panvk_d3d12_rt_as_location dest;
   struct panvk_d3d12_rt_as_location scratch;
   uint32_t postbuild_count;
   const struct panvk_d3d12_rt_postbuild_info *postbuilds;
};

/* 取一次构建的三项大小。
 *
 * 用途：pfnGetRaytracingAccelerationStructurePrebuildInfo 的大小一半由本入口
 *       回答（另一半是草稿三项的换算）。
 * 调用条件：device 与 desc、out_sizes 非空；desc 是按中立换算写好的构建描述。
 *       底层按每份几何的 primitive_count、顶层按 instance_count 当作构建大小
 *       查询的图元数上限。
 * 返回：取到时为真并填好 out_sizes 的三项；参数为空、内部逻辑设备没有启用
 *       VK_KHR_acceleration_structure、类型不是顶层与底层、基数排序无法创建或
 *       公共查询失败时为假，out_sizes 写三个 0，原因已由本节写出。
 * 所有权：不改所有权，desc 与几何数组只在调用期间读取。 */
bool
panvk_d3d12_internal_rt_build_sizes(
   struct panvk_device *device, const struct panvk_d3d12_rt_build_desc *desc,
   struct panvk_d3d12_rt_build_sizes *out_sizes);

/* 录一次构建（一批一至多个构建，含各自的内联构建后信息）。
 *
 * 用途：pfnBuildRaytracingAccelerationStructure 的录制。
 * 调用条件：device 与 cmdbuf 非空，info_count 非 0，infos 非空；每个构建的
 *       desc 非空、目标与草稿的 buffer 非空且偏移落在缓冲之内；desc->update
 *       为真时 src 的 buffer 非空，为假时为空。内联构建后信息的目的地按类型
 *       是 8 或 16 字节、偏移按 4 字节对齐。
 * 返回：全部录完 VK_SUCCESS；参数不合法 VK_ERROR_INITIALIZATION_FAILED；
 *       公共构建的录制失败时它的 VkResult（记在命令缓冲上）。前两种失败本节
 *       写出原因，不录命令。
 * 所有权：不改所有权；栈上对象在返回前已拆除。
 * 线程：同一命令缓冲的调用由调用方串行化。 */
VkResult
panvk_d3d12_internal_cmd_rt_build(struct panvk_device *device, void *cmdbuf,
                                  uint32_t info_count,
                                  const struct panvk_d3d12_rt_build_args *infos);

/* 录一次拷贝（克隆、压缩、序列化、反序列化或工具可视化）。
 *
 * 用途：pfnCopyRaytracingAccelerationStructure 的录制。
 * 调用条件：device 与 cmdbuf、info 非空；mode 是五种之一；按模式应给的加速
 *       结构一侧 buffer 非空且偏移落在缓冲之内，内存一侧的地址非 0（另一侧
 *       不读）；工具可视化还要求 dst_as 的 buffer 非空、余下字节数非 0。
 * 返回：录完 VK_SUCCESS；参数不合法 VK_ERROR_INITIALIZATION_FAILED；公共拷贝
 *       的录制失败时它的 VkResult（记在命令缓冲上）。
 * 所有权：不改所有权；栈上对象在返回前已拆除。 */
VkResult
panvk_d3d12_internal_cmd_rt_copy(struct panvk_device *device, void *cmdbuf,
                                 const struct panvk_d3d12_rt_copy_args *info);

/* 录一次构建后信息（一份类型与目的地、多个源）。
 *
 * 用途：pfnEmitRaytracingAccelerationStructurePostbuildInfo 的录制；构建的
 *       内联构建后信息由 cmd_rt_build 用同一组换算录，不经本入口。
 * 调用条件：device 与 cmdbuf、info 非空；info_type 是四种之内、source_count
 *       非 0、sources 非空且每一项的 buffer 非空；dest_buffer 非空，目的地按
 *       类型是 8 或 16 字节、偏移按 4 字节对齐。
 * 返回：录完 VK_SUCCESS；参数不合法 VK_ERROR_INITIALIZATION_FAILED（本节写出
 *       原因，不录命令）。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_rt_postbuild_info(
   struct panvk_device *device, void *cmdbuf,
   const struct panvk_d3d12_rt_postbuild_args *info);

/* 取驱动匹配标识的 32 字节。
 *
 * 用途：序列化头前 32 字节（DDI 的 DriverOpaqueGUID 加 DriverOpaqueVersioningData）
 *       与本驱动的标识比较之前的取值：前 16 字节是本物理设备的 driverUUID，
 *       后 16 字节是本 BVH 格式的兼容 UUID（bvh/pan_bvh.h 的 pan_bvh_compat_uuid，
 *       与 GetDeviceAccelerationStructureCompatibilityKHR 同一取值）。
 * 调用条件：device 与 out 非空，out 至少 32 字节。
 * 返回：取到时为真并写满 32 字节；参数为空或内部逻辑设备没有启用
 *       VK_KHR_acceleration_structure 时为假并写一行原因，out 不改。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_rt_driver_identifier(struct panvk_device *device,
                                          unsigned char out[32]);

/* 取一次 OMM 数组构建的三项大小（按直方图算）。
 *
 * 用途：pfnGetRaytracingAccelerationStructurePrebuildInfo 对结构类型 2 的大小
 *       回答。
 * 调用条件：device 与 desc、out_sizes 非空；desc 的 triangle_count 等于 counts
 *       的总和。
 * 返回：取到时为真并填好三项（结果大小是 OMM 数组的压缩后大小，构建草稿是 26 个
 *       组计数器，更新草稿为 0）；参数为空或内部逻辑设备没有启用
 *       VK_KHR_acceleration_structure 时为假并写一行原因，out_sizes 写三个 0。
 * 所有权：不改所有权，desc 只在调用期间读取。 */
bool
panvk_d3d12_internal_rt_omm_build_sizes(
   struct panvk_device *device, const struct panvk_d3d12_rt_omm_build_desc *desc,
   struct panvk_d3d12_rt_build_sizes *out_sizes);

/* 录一次 OMM 数组构建（含内联构建后信息）。
 *
 * 用途：pfnBuildRaytracingAccelerationStructure 对结构类型 2 的录制。
 * 调用条件：device 与 cmdbuf、info 非空；info->desc 非空、目标与草稿的 buffer
 *       非空且偏移落在缓冲之内；内联构建后信息的目的地按类型是 8 或 16 字节、
 *       偏移按 4 字节对齐。
 * 返回：录完 VK_SUCCESS；参数不合法 VK_ERROR_INITIALIZATION_FAILED；构建的录制
 *       失败时它的 VkResult（记在命令缓冲上）。前一种失败本节写出原因。
 * 所有权：不改所有权；栈上对象与管线在返回前已拆除。
 * 线程：同一命令缓冲的调用由调用方串行化。 */
VkResult
panvk_d3d12_internal_cmd_rt_omm_build(
   struct panvk_device *device, void *cmdbuf,
   const struct panvk_d3d12_rt_omm_build_args *info);

/* 取 OMM 格式的驱动匹配标识 32 字节：前 16 字节是 driverUUID，后 16 字节是 OMM
 * 格式的兼容 UUID（bvh/pan_omm.h 的 pan_omm_compat_uuid，与 Vulkan 的
 * vkGetDeviceMicromapCompatibilityEXT 同一取值）。加速结构的兼容 UUID 与它不同
 * （格式版本与标识字都不一样），D3D12 的序列化数据类型只有 0（加速结构），两种
 * 序列化数据靠这 16 字节区分（d3d12_query_area.c 的注释）。
 * 返回：取到时为真并写满 32 字节；参数为空或内部逻辑设备没有启用
 *       VK_KHR_acceleration_structure 时为假并写一行原因，out 不改。 */
bool
panvk_d3d12_internal_rt_omm_driver_identifier(struct panvk_device *device,
                                              unsigned char out[32]);

/* ==========================================================================
 * 光追管线（D12-ADV-RT，模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/ 的"D3D12 一侧
 *           与 PanVK 一侧的分工"；后端表的一节见 d3d12_rt_backend.h）
 *
 * 这一节收建管线（或管线库）与配套的三项（取组句柄、取组栈大小、销毁），以及光追
 * 命令的三项（绑光追管线、设栈大小、录一次 TraceRays）。它们是 D3D12 前端与 PanVK
 * 一侧的分工里 PanVK 的一侧：前端把状态对象的子对象整理成中立结构
 * （d3d12_rtso_rules.h 的 d3d12_rtso_desc）、把每个导出经翻译库单独译成 SPIR-V，再
 * 把阶段、组与库经后端表交给本节；本节换成 Vulkan 的结构，经设备分发表调 PanVK 的
 * 光追管线入口（panvk_vX_rt_pipeline.c，见 panvk_rt_pipeline.h）。标识（组句柄）与
 * 栈大小同样经分发表取：D3D12 的着色器标识就是 PanVK 的组句柄，两者都是 32 字节。
 *
 * 光追命令走 Vulkan 的光追绑定点（VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR）：四套集合
 * 与推常量经"绑定"一节的两个入口交下来，阶段位是六个光追阶段之或，PanVK 的分发表
 * 按这些位把集合写进命令缓冲的光追一组（csf/panvk_cmd_buffer.h 的
 * PANVK_RT_SHADER_STAGE_BITS）；绑管线、设栈大小与 TraceRays 是本节的三项。推常量
 * 区计算、图形与光追三组共用一块，光追根参数写进去之后由 TraceRays 录出的调度着色
 * 器读。
 *
 * 调用规则：
 *
 * - 内部逻辑设备必须启用 VK_KHR_ray_tracing_pipeline 与 VK_KHR_pipeline_library：
 *   建立与查询的四项、命令的三项都经设备分发表调 PanVK 的对应入口，分发表按启用
 *   名单装（vk_device_dispatch_table_load 经 vkGetDeviceProcAddr 查），扩展没有启用
 *   时那些成员是空。建设备的入口按物理设备的报告启用这两个扩展；物理设备没有报告
 *   （开关 RK_VK_RT 关、或架构低于 10）时本节的入口写原因拒绝，前端不调用（D3D12
 *   一侧的层级回答为 0 时不经后端表）。
 * - 阶段按 SPIR-V 交下来：每段经"着色器"一节的
 *   panvk_d3d12_shader_spirv_to_nir_raw 转成 NIR（码流头核对、能力核对、
 *   vk_spirv_to_nir 与平铺资源层级 2 的降级回调都在那一段里），再经
 *   VkPipelineShaderStageNirCreateInfoMESA 交给 PanVK 建管线。预处理由 PanVK 的光追
 *   管线在取到 NIR 之后自己做（panvk_vX_shader.c 的
 *   panvk_per_arch(rt_stage_to_nir)），本节不重复。入口名是码流里的那个（翻译库
 *   发出的码流一律是 main），阶段交下去的 NIR 与它的入口名要对得上。
 * - 越界口径经 VkPipelineRobustnessCreateInfoEXT 按 panvk_d3d12_shader_robustness
 *   的同一口径给出，调用方不选择。
 * - 管线布局由本节建：四套描述符集布局加一条推常量范围（阶段为六个光追阶段之或、
 *   偏移 0、长度是给的推常量字节数；为 0 时没有这条范围），建完管线即收回——PanVK
 *   的管线对象在建立时自己持一份布局引用，销毁管线时放回。第 3 套是当前状态对象的
 *   静态采样器集合，前端按状态对象算出后交下来，第 0、1、2 套是三套堆。
 * - 只读：阶段与组的数组、库句柄数组与四套布局句柄只在调用期间读取。
 * - 命令的三项只在已开始记录的命令缓冲上调用：绑光追管线一项把管线交给命令缓冲的
 *   光追绑定点（PanVK 一侧在绑定时记下编出的调度着色器并置脏位），设栈大小一项记入
 *   动态栈大小（管线一律带 VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR，
 *   栈大小因此在派发之前设一次），TraceRays 一项把四块着色器表与三维线程数交给命令
 *   缓冲。三项都不做 D3D12 的规范核对：表起点的 64 字节对齐、步长是 32 的倍数且不
 *   超过 4096、三维之积的上限与"没有设光追管线时不录"由 D3D12 前端在调本节之前
 *   判，本节只核参数非空与扩展已启用。
 * - 失败时本节写原因（阶段号、组号、字段与取值、VkResult），同一原因只写第一次、
 *   之后只计数。VkResult 折算成 HRESULT 是 D3D12 前端的事。
 * - 所有权：建成的管线归调用方，用本节的销毁入口销毁。库管线与引用它的最终管线是两
 *   个对象，先拆最终管线再拆库。命令的三项不改所有权：命令缓冲只写命令行，交下来的
 *   管线与结构只读。
 * - 线程：入口不加锁，同一状态对象的建拆由调用方串行化（D3D12 的对象由应用外部同
 *   步）。
 * ========================================================================== */

/* 一个组句柄（D3D12 的着色器标识）的字节数。与 D3D12 的
 * D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES、Vulkan 的 shaderGroupHandleSize 都是 32，
 * 后两者与本常量的相等在建立入口里核对。 */
#define PANVK_D3D12_RT_GROUP_HANDLE_BYTES 32u

/* 六个光追阶段的阶段位之或：布局的推常量范围与描述符集可见阶段都用它。 */
#define PANVK_D3D12_RT_STAGE_FLAGS                                             \
   (VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |         \
    VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR |       \
    VK_SHADER_STAGE_INTERSECTION_BIT_KHR | VK_SHADER_STAGE_CALLABLE_BIT_KHR)

/* 阶段数组里没有该阶段的下标（Vulkan 的 VK_SHADER_UNUSED_KHR 同值）。 */
#define PANVK_D3D12_RT_SHADER_UNUSED 0xFFFFFFFFu

/* 建管线与管线库时本函数要或进 VkRayTracingPipelineCreateInfoKHR::flags 的位
 * （D3D12 管线配置的三个标志换成的中立编号）。两个跳过图元的标志与前端同值：跳过
 * 三角形或程序化图元时 PanVK 不给对应的遍历回调，叶结点因此被忽略。不透明度微图
 * 一项不同值（D3D12 是 …_ALLOW_OPACITY_MICROMAPS_0110 0x400，Vulkan 是 bit 24），
 * 由前端按名字换成 Vulkan 的位再交来；本函数只透传：软件遍历常开微贴图分类，不按
 * 这一位编出两份。
 */
#define PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_TRIANGLES                          \
   ((uint32_t)VK_PIPELINE_CREATE_RAY_TRACING_SKIP_TRIANGLES_BIT_KHR)
#define PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_AABBS                              \
   ((uint32_t)VK_PIPELINE_CREATE_RAY_TRACING_SKIP_AABBS_BIT_KHR)
#define PANVK_D3D12_RT_PIPELINE_CREATE_OPACITY_MICROMAP                        \
   ((uint32_t)VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT)

/* create_flags 里本函数收的位：上面三位。 */
#define PANVK_D3D12_RT_PIPELINE_CREATE_BITS                                    \
   (PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_TRIANGLES |                            \
    PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_AABBS |                                \
    PANVK_D3D12_RT_PIPELINE_CREATE_OPACITY_MICROMAP)

/* 一个光追阶段的中立描述。stage 是 VkShaderStageFlagBits 的取值，取六个光追阶段之一
 * （光线生成 0x100、任意命中 0x200、最近命中 0x400、未命中 0x800、相交 0x1000、可
 * 调用 0x2000）；spirv 与 spirv_size 是一段 SPIR-V 码流，长度规则与"着色器"一节
 * 相同（不小于 20 字节、4 的倍数、首字是魔数）；entry_point 是码流里的入口名。 */
struct panvk_d3d12_rt_stage {
   unsigned stage;
   const void *spirv;
   size_t spirv_size;
   const char *entry_point;
};

/* 一个着色器组的中立描述。type 是 VkRayTracingShaderGroupTypeKHR 的取值（通用 0、
 * 三角形命中组 1、程序化命中组 2）；四个下标是阶段数组的下标，组里没有该阶段时写
 * PANVK_D3D12_RT_SHADER_UNUSED。 */
struct panvk_d3d12_rt_group {
   unsigned type;
   uint32_t general;
   uint32_t closest_hit;
   uint32_t any_hit;
   uint32_t intersection;
};

/* 一条光追管线或一条管线库的中立描述。
 *
 * stages 与 groups 的个数按 stage_count、group_count 给出，只在调用期间读取。
 * is_library 为真时建成管线库（VK_PIPELINE_CREATE_LIBRARY_BIT_KHR）。阶段数可以为 0：
 * 库里可以只有组，最终管线也可以只链接库。libraries 是链接进来的库句柄，个数按
 * library_count（为 0 时可以不链接任何库；非库管线在 group_count 也为 0 时必须有库，
 * 两者都为 0 是空管线）。set_layouts 是四套描述符集布局，次序与
 * PANVK_D3D12_BINDING_LAYOUT_COUNT 相同。push_constant_size 是推常量范围的字节数
 * （0 表示没有推常量）。max_payload_size 与 max_hit_attribute_size 是
 * VkRayTracingPipelineInterfaceCreateInfoKHR 的两个上限；都为 0 时不带库接口，两个
 * 上限不核。create_flags 是 VkRayTracingPipelineCreateInfoKHR::flags 里本函数要或进
 * 去的位：D3D12 管线配置的两个跳过图元标志换成
 * VK_PIPELINE_CREATE_RAY_TRACING_SKIP_TRIANGLES_BIT_KHR（0x1000）与
 * VK_PIPELINE_CREATE_RAY_TRACING_SKIP_AABBS_BIT_KHR（0x2000），不透明度微图一项
 * （D3D12 的 0x400）换成 VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT
 * （bit 24；两个取值不同，由前端按名字换），本函数另加
 * VK_PIPELINE_CREATE_LIBRARY_BIT_KHR（is_library 为真时）；其它位拒绝。 */
struct panvk_d3d12_rt_pipeline_desc {
   uint32_t stage_count;
   const struct panvk_d3d12_rt_stage *stages;
   uint32_t group_count;
   const struct panvk_d3d12_rt_group *groups;
   uint32_t max_recursion_depth;
   bool is_library;
   uint32_t library_count;
   const VkPipeline *libraries;
   VkDescriptorSetLayout set_layouts[PANVK_D3D12_BINDING_LAYOUT_COUNT];
   uint32_t push_constant_size;
   uint32_t max_payload_size;
   uint32_t max_hit_attribute_size;
   uint32_t create_flags;
};

/* 建一条光追管线或一条管线库。
 *
 * 用途：pfnCreateStateObject 对光追管线（类型 3）与集合（类型 0）的建立。每个导出由
 *       前端经翻译库单独译成 SPIR-V，全部阶段与命中组在这里建成一条 PanVK 的光追
 *       管线；集合按 desc->is_library 建为管线库，由引用它的光追管线经
 *       desc->libraries 链接（库与最终管线的递归深度必须相同，由 PanVK 一侧核对）。
 * 调用条件：device、desc 与 out_pipeline 非空；阶段数可以为 0（库里只有组、或最终管线
 *       只链接库）；非库管线要么自己带组（group_count 大于 0），要么链接了库
 *       （library_count 大于 0），两者都为 0 是空管线，拒绝；每个阶段的取值与码流合上面
 *       struct 的规则；每个组的三个下标指向阶段数组之内或为
 *       PANVK_D3D12_RT_SHADER_UNUSED；库句柄数组的每一项与四套布局的每一项非空（都在
 *       调用期间读取）；create_flags 只带两位跳过图元标志与不透明度微图那一位置，
 *       其它位拒绝。
 * 返回：成功时 VK_SUCCESS 并经 out_pipeline 交出管线；内部逻辑设备没有启用两个扩展、
 *       参数或取值不合法时 VK_ERROR_INITIALIZATION_FAILED；阶段数组、组数组与布局的
 *       分配失败时 VK_ERROR_OUT_OF_HOST_MEMORY；某一段 SPIR-V 转不出 NIR 时"着色器"
 *       一节那个入口的 VkResult；建管线失败时 PanVK 一侧的 VkResult。失败时本节已写
 *       一行原因，*out_pipeline 为空。
 * 所有权：成功之后管线归调用方，用 panvk_d3d12_internal_rt_pipeline_destroy 销毁；
 *       desc 与它指向的数组只读。管线布局由本节建、建完即收回，调用方看不到它。
 */
VkResult
panvk_d3d12_internal_rt_pipeline_create(
   struct panvk_device *device,
   const struct panvk_d3d12_rt_pipeline_desc *desc, VkPipeline *out_pipeline);

/* 取一组着色器组的组句柄。
 *
 * 用途：pfnGetShaderIdentifier 的取值。一个组 32 字节（PANVK_D3D12_RT_GROUP_HANDLE_BYTES
 *       与物理设备报告的 shaderGroupHandleSize 相等，不等时本节拒绝并写原因），就是
 *       PanVK 给这个组的句柄；D3D12 把它原样写进着色器表，着色器在 GPU 上按它找
 *       组。库管线也可以取（库的组在建立时就分配了句柄）。
 * 调用条件：device 非空、pipeline 是本节建出的管线；group_count 不为 0 时 data 非空、
 *       data_size 不小于 group_count × 32；first_group 加 group_count 不超过管线的
 *       组数。
 * 返回：取到 VK_SUCCESS 并把 group_count × 32 字节写进 data；扩展没启用、参数为空、
 *       data_size 不够或组号越界时 VK_ERROR_INITIALIZATION_FAILED；PanVK 的查询失败
 *       时它的 VkResult。失败时本节已写一行原因，data 的内容不确定。
 * 所有权：不改所有权，管线只读；data 是调用方的内存。
 */
VkResult
panvk_d3d12_internal_rt_pipeline_group_handles(
   struct panvk_device *device, VkPipeline pipeline, uint32_t first_group,
   uint32_t group_count, size_t data_size, void *data);

/* 取组里一个着色器要的栈大小。
 *
 * 用途：pfnGetShaderStackSize 与 pfnGetPipelineStackSize 的取值。group_shader 是
 *       VkShaderGroupShaderKHR 的取值（通用 0、最近命中 1、任意命中 2、相交 3），
 *       决定量组里的哪一个着色器：通用组量 generalShader，命中组按这一项量最近命中、
 *       任意命中或相交。组里没有这一类的着色器、或组号越界时不回答（回 0），因此
 *       前端只对组里确实有的着色器问。
 * 调用条件：device 非空、pipeline 是本节建出的管线；group 小于管线的组数。
 * 返回：字节数；扩展没启用或 pipeline 为空时 0，本节写一行原因；组号越界与组里没有
 *       这一类着色器时也回 0（组号越界的原因由 PanVK 一侧写）。查询本身没有失败码。
 * 所有权：不改所有权，管线只读。
 */
VkDeviceSize
panvk_d3d12_internal_rt_pipeline_group_stack_size(
   struct panvk_device *device, VkPipeline pipeline, uint32_t group,
   VkShaderGroupShaderKHR group_shader);

/* 销毁建管线入口建出的管线。
 *
 * 用途：pfnDestroyStateObject 的销毁。
 * 调用条件：引用这条管线的最终管线已经先拆掉（Vulkan 要求库比引用它的管线活得久）；
 *       device 或 pipeline 为空时什么也不做。
 * 所有权：销毁之后句柄不再可用。库管线被最终管线链接过时，它存下的阶段 NIR 由两条
 *       管线共用，先拆最终管线时库的阶段表还在。
 */
void
panvk_d3d12_internal_rt_pipeline_destroy(struct panvk_device *device,
                                         VkPipeline pipeline);

/* 一块着色器表（VkStridedDeviceAddressRegionKHR 的三项）。address 是首条记录在 GPU
 * 地址空间里的地址，size 是这块表的字节数，stride 是记录之间的步长（0 表示只有一条
 * 记录，规范允许）。三项都是 D3D12 的 D3D12_GPU_VIRTUAL_ADDRESS_RANGE（光线生成区，
 * 只有起点与大小）与 D3D12_GPU_VIRTUAL_ADDRESS_RANGE_AND_STRIDE（其余三块）原样交
 * 下来的值。 */
struct panvk_d3d12_rt_region {
   uint64_t address;
   uint64_t size;
   uint64_t stride;
};

/* 一次 TraceRays 的中立描述：四块着色器表与三维线程数。光线生成区不给步长——一块表
 * 里只有一条光线生成记录，录制时取它的大小作步长（与 vkd3d-proton 的 command.c 中
 * DispatchRays 一项相同）。命中组区的步长由前端按子对象的命中组表算出，本节的录制
 * 原样交下去。 */
struct panvk_d3d12_rt_trace_rays {
   struct panvk_d3d12_rt_region raygen;
   struct panvk_d3d12_rt_region miss;
   struct panvk_d3d12_rt_region hit;
   struct panvk_d3d12_rt_region callable;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
};

/* 把一条光追管线绑进命令缓冲的光追绑定点。
 *
 * 用途：pfnSetPipelineState1 与 pfnSetPipelineState（两者共用"当前管线状态"）录下的
 *       那一步。管线是建立入口建出的最终管线；库管线不能直接绑（规范规定库只供链接），
 *       绑库管线时 PanVK 一侧记下空着色器，随后 TraceRays 一项写原因并不录派发。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；pipeline 是本节
 *       建出的最终管线（非 VK_NULL_HANDLE）。
 * 返回：已经调用分发表时 VK_SUCCESS；device、cmdbuf 或 pipeline 为空、扩展没有启用
 *       时 VK_ERROR_INITIALIZATION_FAILED，本节写一行原因。
 * 所有权：不改所有权。管线只读，绑定之后仍归调用方。
 */
VkResult
panvk_d3d12_internal_cmd_bind_rt_pipeline(struct panvk_device *device,
                                          VkCommandBuffer cmdbuf,
                                          VkPipeline pipeline);

/* 把栈大小记进命令缓冲的动态栈大小。
 *
 * 用途：pfnSetPipelineStackSize（状态对象上的当前值）与 TraceRays 之前那一次下发。
 *       D3D12 的栈大小是状态对象的一项，不是命令缓冲的状态；Vulkan 的光追管线一律
 *       带 VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR，因此每次派发之前
 *       按状态对象里的当前值设一次（缺省值由前端按各组的栈大小算出）。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲。
 * 返回：已经调用分发表时 VK_SUCCESS；参数为空、扩展没有启用，或分发表里的
 *       CmdSetRayTracingPipelineStackSizeKHR 为空时 VK_ERROR_INITIALIZATION_FAILED，
 *       本节写一行原因。字节数原样交下去：本节不做取值范围核对，D3D12 一侧的取值
 *       规则由前端判（运行时已丢弃大于等于 0xffffffff 的设定值，驱动收不到）。
 * 所有权：不改所有权。
 */
VkResult
panvk_d3d12_internal_cmd_set_rt_stack_size(struct panvk_device *device,
                                           VkCommandBuffer cmdbuf,
                                           uint32_t stack_size);

/* 录一次光追派发（vkCmdTraceRaysKHR）。
 *
 * 用途：pfnDispatchRays 录下的那一步。四块表原样交给 Vulkan，光线生成区的步长取它的
 *       大小（见上面 struct 的说明），三维线程数同样原样交下去。绑定点、管线与栈大小
 *       是前面三项的事，本节不核对"当前设了哪条管线"：那是 D3D12 前端在调本节之前
 *       判的（没有设光追管线时写原因、不录）。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；desc 非空；已经
 *       绑过一条最终管线并设过栈大小。
 * 返回：已经调用分发表时 VK_SUCCESS；device、cmdbuf 或 desc 为空、扩展没有启用，或
 *       分发表里的 CmdTraceRaysKHR 为空时 VK_ERROR_INITIALIZATION_FAILED，本节写一行
 *       原因（写出字段与取值）。
 * 所有权：不改所有权，desc 只在调用期间读取。
 */
VkResult
panvk_d3d12_internal_cmd_trace_rays(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   const struct panvk_d3d12_rt_trace_rays *desc);

/* 录一次间接光追派发（vkCmdTraceRaysIndirect2KHR）。
 *
 * 用途：pfnExecuteIndirect 的光线追踪派发一支录下的那一步。buffer 与 offset 指出应用
 *       的内存里一份 VkTraceRaysIndirectCommand2KHR（四块着色器表的地址、大小、步长与
 *       三个维度，与 D3D12 的 D3D12_DISPATCH_RAYS_DESC 逐字段同位，104 字节），这一份
 *       只在 GPU 上读：本节取缓冲的设备地址加偏移交给 Vulkan，驱动既不另写一份也不回写。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；buffer 是这块
 *       设备上建出的缓冲，offset 按 4 字节对齐（规范只要求 4 字节，见
 *       chapters/commonvalidity/trace_rays_indirect_common.adoc 的 VUID-...-03634），
 *       已经绑过一条最终管线并设过栈大小。
 * 返回：已经调用分发表时 VK_SUCCESS；device、cmdbuf 或 buffer 为空，物理设备没有报告
 *       VK_KHR_ray_tracing_maintenance1 或它没有启用、它的
 *       rayTracingPipelineTraceRaysIndirect2 特性没有启用，offset 不是 4 的倍数，缓冲
 *       的设备地址取不到，或分发表里的 CmdTraceRaysIndirect2KHR 为空时
 *       VK_ERROR_INITIALIZATION_FAILED，本节写一行原因（写出字段与取值）。
 * 所有权：不改所有权。
 */
VkResult
panvk_d3d12_internal_cmd_trace_rays_indirect2(struct panvk_device *device,
                                             VkCommandBuffer cmdbuf,
                                             VkBuffer buffer, uint64_t offset);

/* 录一次改状态命令签名里的间接光追派发。
 *
 * 用途：D3D12 的 ExecuteIndirect（动作参数是 DISPATCH_RAYS、且签名改根参数或递增常量）
 *       落到这里：驱动在 CPU 上对 MaxCommandCount 条命令逐条录一次只含一条命令的间接
 *       光追派发。每条命令先按 cmdbuf 的间接执行状态把本条命令的状态值补进这一条命令
 *       刚打包的推常量块（光追绑定点与计算绑定点共用同一份推常量，补丁落在光追管线
 *       自己的着色器上），再调 vkCmdTraceRaysIndirect2KHR。补丁只落到光追管线的着色器
 *       上：这一条命令里换算三个维度的内部计算着色器也读推常量，它那几块不补。
 * 调用条件：device、cmdbuf、args_buffer、buffer 与 desc 非空；这张命令缓冲正在录制；
 *       已经绑过一条最终管线并设过栈大小（前端的光追准备）；四个偏移与两个步长按
 *       4 字节对齐；desc 的补丁项不超过 PANVK_D3D12_ISTAT_MAX_OPS 个，每项的
 *       src_offset 对齐、加该项的字节数不超过 stride；推常量与递增常量的 dst 小于
 *       64；本入口不接受顶点缓冲与索引缓冲项（光线追踪派发的签名没有它们）。
 *       max_count 为 0 时什么也不录。动作参数从 args_buffer 的 args_offset 加
 *       i × args_stride 读（一份 VkTraceRaysIndirectCommand2KHR，104 字节；前端带
 *       计数缓冲时是改写过的临时缓冲），状态值从 buffer 的 offset 加 i × stride 读。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件、物理设备没有报告或没有启用
 *       VK_KHR_ray_tracing_maintenance1 与它的 rayTracingPipelineTraceRaysIndirect2
 *       特性、分发表里的 CmdTraceRaysIndirect2KHR 为空、或缓冲的设备地址取不到时写
 *       一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流。
 */
VkResult
panvk_d3d12_internal_cmd_trace_rays_indirect_state(
   struct panvk_device *device, VkCommandBuffer cmdbuf, VkBuffer args_buffer,
   uint64_t args_offset, uint32_t args_stride, VkBuffer buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count,
   const struct panvk_d3d12_istat_desc *desc);

#endif /* PANVK_D3D12_API_RT_H */
