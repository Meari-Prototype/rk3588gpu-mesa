/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备后端表（主表）。是 d3d12_device.h 的分节头：设备头在原位置包含本头，本头
 * 不含任何头，也不单独包含（参数结构与 struct d3d12_device 等前置声明都由设备头
 * 在包含本头之前给出）。各项的总说明在设备头"设备后端"一段与下面结构里各节的
 * 注释；实例是 d3d12_device_panvk.c 的 d3d12_device_backend_panvk，单测的假表在
 * tests/d3d12_fake_backend.c。按域的五个子表（cmd、shader、rt、sparse、present）各有
 * 自己的头 d3d12_<域>_backend.h，本头只前置声明它们；主表里五个子表指针前的说明写
 * 各收哪些项。表项只在结构末尾追加。
 *
 * 文档：D12-PVK-DEV
 */

#ifndef D3D12_DEVICE_H
#error "include d3d12_device.h instead of d3d12_device_backend.h"
#endif

#ifndef D3D12_DEVICE_BACKEND_H
#define D3D12_DEVICE_BACKEND_H

/* PanVK 一侧的每图元像素输入结构（panvk_d3d12.h）：后端表 shader 子表的图形编译
 * （d3d12_shader_backend.h 的 gfx_shader_compile）只按指针使用它，本头不引 PanVK 的头。
 * 声明留在主表头，经设备头带给所有包含方（用例的原型也用它）。 */
struct panvk_d3d12_gfx_primitive_input;

/* 按域拆出的五个子表，各在自己的头里定义（见下面主表里五个指针前的说明）；本头
 * 只前置声明，不含那些头。 */
struct d3d12_cmd_backend;
struct d3d12_shader_backend;
struct d3d12_rt_backend;
struct d3d12_sparse_backend;
struct d3d12_present_backend;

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
    * size 之后）。建堆入口只在 memory_import_ex 为空时调本项（单测自带的后端表、
    * 只编前端库的构建与编译设备），视频与呈现暂存的堆也经建堆入口（d3d12_heap.c），
    * 不直接调它。编译设备的表副本清空了 memory_import_ex 与 address_stats，内嵌堆
    * 走它自己的 memory_import（主机内存），不按给定地址建，到不了本项。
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
   /* 下面"绑定一节"的两项录制 cmd_bind_heap_sets、cmd_push_root 在 cmd 子表
    * （d3d12_cmd_backend.h），主表留建、拆集合两项。 */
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
   /* 下面"命令一节"的 cmd_* 与 cmdbuf_* 各项在 cmd 子表（d3d12_cmd_backend.h），
    * 主表只留查询池三项（设备级对象）。 */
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
   HRESULT (*query_pool_create)(struct d3d12_device *dev, uint32_t kind,
                                uint32_t count, uint32_t statistics,
                                void **out_pool);
   void (*query_pool_destroy)(struct d3d12_device *dev, void *pool);
   HRESULT (*query_pool_reset)(struct d3d12_device *dev, void *pool,
                               uint32_t first, uint32_t count);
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
   /* 视频子表（d3d12_video_backend.h）：堆的分配到 32 位视频地址的映射与解映射。
    * 视频单元只认 4 GiB 以下的地址；映射按堆缓存（d3d12_heap.c 的
    * d3d12_heap_video_va32），资源取堆的映射加自己在堆里的偏移
    * （d3d12_video_res.h 的 d3d12_video_res_va32）。两项的调用条件、返回码与
    * 追加约定写在该头；实现是 d3d12_video_res_panvk.c，单测的假子表在
    * tests/d3d12_fake_backend.c。后端没有视频能力（video 为空）时，要 32 位
    * 地址的入口返回 E_FAIL 并写一行原因。 */
   const struct d3d12_video_backend *video;
   /* 按域拆出的五个子表（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/
    * 的"后端表的组织"）：cmd 在 d3d12_cmd_backend.h（命令池与命令缓冲、屏障、
    * 拷贝、查询的录制、派发、谓词、变换反馈、绑定的两项录制与"绘制"一节的全部
    * 录制），shader 在 d3d12_shader_backend.h（着色器的编译与销毁、缓存读回的
    * 摘要、管线描述、两段接口与序列化），rt 在 d3d12_rt_backend.h（光线追踪与
    * 光追管线），sparse 在 d3d12_sparse_backend.h（稀疏一节），present 在
    * d3d12_present_backend.h（呈现要的句柄、Blt 的登记与次序、图像 blit、多平面
    * 叠加的显示适配器）。调用写法 dev->backend->cmd->cmd_draw(…)，调用方只包含
    * 自己用到的子表头。
    *
    * 五个指针在每一份表里都非空，可以缺的是子表里的表项：调用方照旧只对表项判空
    * （dev->backend->cmd->cmd_draw != NULL），不判子表指针。这一点与 video 不同：
    * video 为空表示后端没有视频能力。 */
   const struct d3d12_cmd_backend *cmd;
   const struct d3d12_shader_backend *shader;
   const struct d3d12_rt_backend *rt;
   const struct d3d12_sparse_backend *sparse;
   const struct d3d12_present_backend *present;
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
   /* 设备的内核设备（呈现时长的查询、视频解码结果一类要发渲染类 Escape 的前端入口
    * 用它作 kmod 入口的设备参数）。前端库文件只经这一项取，不直调
    * d3d12_panvk_kmod_device。
    *
    * 返回内核设备；还没建出来、已随设备销毁、或设备对象清零时返回 NULL（不写原因，
    * 调用方按自己的"没有 kmod 设备"分支处理）。实现直接装 d3d12_present_panvk.c 的
    * d3d12_panvk_kmod_device（读物理设备的 kmod.dev）；单测的假后端只回
    * dev->kmod_device（它的物理设备是一个假对象，不能按 PanVK 的结构读）。表项为空
    * 时调用方按"没有 kmod 设备"处理。 */
   struct pan_kmod_dev *(*kmod_device_get)(struct d3d12_device *dev);
   /* 取设备的四套内部绑定布局（模块文档 rk3588gpu-win/docs/d3d12/binding/heap-tables/）：
    * 光追状态对象建管线时取布局句柄。前端按不透明结构收（struct
    * panvk_d3d12_binding_layouts，四个 VkDescriptorSetLayout 句柄），不包含 PanVK
    * 的头。
    *
    * 找到时把四个句柄复制到 out 并返回真；dev 或 out 为空、或这台设备没有登记布局
    * （单测的假后端替换了建设备的第五步）时返回假、不写 out，不写原因。实现直接装
    * d3d12_shader_panvk.c 的 d3d12_panvk_layouts_get（声明在 d3d12_panvk_layouts.h）；
    * 单测的假后端装同一个函数。表项为空时调用方与"取不到"同样处理。 */
   bool (*binding_layouts_get)(struct d3d12_device *dev,
                               struct panvk_d3d12_binding_layouts *out);
   /* 元素表加顶点键翻成 Vulkan 顶点输入（模块文档
    * rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）：建图形管线状态时调用。
    * 纯函数，不带 dev：八个参数、返回值与 d3d12_vertex_input_vk.h 的
    * d3d12_vertex_input_translate 逐字相同（它要 d3d12_panvk_vk_format 换格式，所以
    * 编在 PanVK 一侧的库里）。成功返回 NULL；失败返回 out->reason 并写一行原因。
    * 真后端与单测的假后端都直接装 d3d12_vertex_input_translate；表项为空时调用方
    * 写一行原因并按 E_FAIL 拒绝建管线状态。 */
   const char *(*vertex_input_translate)(
      const D3D12DDIARG_INPUT_ELEMENT_DESC *elements, unsigned element_count,
      const D3D12DDIARG_SIGNATURE_ENTRY_0012 *signature,
      unsigned signature_count, const struct d3d12_gfx_shader_key *vertex_key,
      uint32_t vertex_buffer_ok, const struct d3d12_vertex_input_caps *caps,
      struct d3d12_vk_vertex_input *out);
   /* 导入（模块文档 rk3588gpu-win/docs/d3d12/memory/gpu-va/）：参数同 memory_import，
    * 在 size 之后加 address（0 表示自选，非 0 表示按给定地址），末尾加 app_data
    * 与 out_info。app_data 为真时这块堆是运行时交下的应用堆（建堆入口按
    * create_at == 0 且带运行时堆句柄判定），地址从数据窗取，数据窗不可用或用尽时
    * 退回首窗；为假时（驱动自建的堆）只从首窗取。给定地址时不看 app_data。
    * out_info（可为 NULL）写结果说明：地址来自哪本账，失败时的原因与两个地址堆的
    * 统计（struct d3d12_memory_import_info）。返回码同 memory_import；给定地址取
    * 不到时回 E_INVALIDARG，与 memory_import_at 相同。
    *
    * 实现是 d3d12_memory_panvk.c 的 d3d12_panvk_memory_import_ex，经
    * panvk_d3d12_internal_memory_import_ex。建堆入口在这一项非空时自选地址与给定
    * 地址两种导入都用它；为空时照旧分 memory_import 与 memory_import_at。 */
   HRESULT (*memory_import_ex)(struct d3d12_device *dev, uint32_t h_allocation,
                               void *h_rt_resource, uint64_t size,
                               uint64_t address, uint64_t va_alignment,
                               uint32_t vk_memory_properties,
                               bool runtime_residency, void **out_memory,
                               uint64_t *out_address,
                               bool *out_allocation_owned, bool app_data,
                               struct d3d12_memory_import_info *out_info);
   /* 两个 GPU 地址堆此刻的统计（struct d3d12_address_stats）：建堆前判应用堆放不
    * 放得进一个数据窗，导入失败行与跨档行写水位，建设备的预留与按给定地址建堆
    * 据 data_window_size 选数据窗口径或首窗口径。with_largest_free 为真时另算
    * 两个最大空洞（遍历空洞链表）。返回假（设备为空、out 为空、首窗长度为 0）时
    * out 不动，前端当成"没有这一项"，按首窗口径处理。实现是 d3d12_device_panvk.c
    * 的 d3d12_panvk_address_stats，经 panvk_d3d12_internal_address_stats。表项为空
    * 时同样按首窗口径。 */
   bool (*address_stats)(struct d3d12_device *dev, bool with_largest_free,
                         struct d3d12_address_stats *out);
};

#endif /* D3D12_DEVICE_BACKEND_H */
