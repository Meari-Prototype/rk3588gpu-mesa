/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"着色器"、"图形着色器"与"管线"三节，原样搬出、次序不变，
 * 只经伞头包含：本头不含任何头，用到的类型、宏与前面各节的声明都由伞头在包含本
 * 头之前给出。这几节的调用规则、只读约定与所有权写在下面各节的开头；
 * 全局规则与分节总表在 panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-DXIL-HOOK、D12-DXIL-LOWER、D12-GSH-COMP、D12-INTG-TOOL
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_shader.h"
#endif

#ifndef PANVK_D3D12_API_SHADER_H
#define PANVK_D3D12_API_SHADER_H

/* ==========================================================================
 * 着色器（D12-DXIL-HOOK，文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/；
 *       D12-DXIL-LOWER，文档 rk3588gpu-win/docs/d3d12/shaders/resource-lowering/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口（建布局、拆布局、编译、销毁着色器）都在建设备
 *   之后、拆逻辑设备之前调用。布局与着色器对象都要先于逻辑设备收回。
 * - 输入是 SPIR-V：spirv 指向 spirv_size 字节的码流，长度是 4 的倍数，首字是
 *   SPIR-V 的魔数。D3D12 前端的 DXIL 先经翻译库译成 SPIR-V 再进这里。
 * - entry_point 是 SPIR-V 模块里的入口名。翻译库发出的码流一律写成 main
 *   （dxil_converter.cpp 的 emit_entry_point），与 DXIL 的入口名无关：后者经
 *   翻译入口报"编译后的入口名"，用在日志与管线状态里。
 * - 当前只支持计算阶段（VK_SHADER_STAGE_COMPUTE_BIT）。其余阶段返回
 *   VK_ERROR_INITIALIZATION_FAILED 并写一行原因。
 * - 越界行为固定：存储缓冲与统一缓冲按 robustBufferAccess、图像按
 *   robustImageAccess 编译（D3D12 的越界读写不产生设备丢失），调用方不选择。
 * - binding_layouts 是本节的四套描述符集布局，在同一逻辑设备上建出：第 0 套
 *   0 号绑定是 CBV/SRV/UAV 堆（可变类型），第 1 套 0 号绑定是采样器堆，第 2 套
 *   0 号绑定是与堆同下标的辅助数组（一个 SSBO），第 3 套是当前根签名的静态采样
 *   器集合（2032 个绑定，绑定 i 是 1 个采样器，着色器把第 i 个静态采样器映射到
 *   绑定 i）。前两套带 UPDATE_AFTER_BIND、PARTIALLY_BOUND 与
 *   VARIABLE_DESCRIPTOR_COUNT；辅助数组与静态采样器那两套不带标志。
 * - 四套布局由建绑定布局入口建出、由拆绑定布局入口收回；编译入口只读它们。
 *   布局要在拆逻辑设备之前收回。
 * - 推送常量按一条范围交给编译器：阶段即 stage、偏移 0、长度
 *   push_constant_size 字节；为 0 表示没有推送常量。
 * - 只读：调用方不读着色器对象的字段，二进制长度、工作组大小与共享内存
 *   字节数取 out_info；从缓存读回的对象经 panvk_d3d12_internal_shader_summary
 *   取同样的量。
 * ========================================================================== */

/* 四套描述符集布局的句柄。编译入口按这个次序用：第 0 套是 CBV/SRV/UAV 堆，
 * 第 1 套是采样器堆，第 2 套是与堆同下标的辅助数组（一个 SSBO），第 3 套是当前
 * 根签名的静态采样器集合（2032 个绑定，绑定 i 是根签名里第 i 个静态采样器）。
 * 四套在同一逻辑设备上建出。 */
#define PANVK_D3D12_BINDING_LAYOUT_COUNT 4

/* 第 3 套（静态采样器集合）的绑定个数。它必须等于根签名的静态采样器上限
 * （src/panfrost/d3d12/d3d12_root_signature.h 的 D3D12_RSIG_MAX_STATIC_SAMPLERS）：
 * 绑定号就是静态采样器在根签名里的序号。两者相等由 d3d12_shader_panvk.c 的
 * static_assert 在编译期核对；本头不包含前端的头。 */
#define PANVK_D3D12_STATIC_SAMPLER_BINDINGS 2032u

/* 第 0 套（CBV/SRV/UAV 堆）与第 1 套（采样器堆）的描述符个数，即着色器可见堆的
 * 上限：视图 1000000（d3d12.h 的 D3D12_MAX_SHADER_VISIBLE_DESCRIPTOR_HEAP_SIZE_
 * TIER_1），采样器 4080（D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE 的 2048 加
 * 静态采样器上限 2032）。它们必须等于前端建描述符堆与回答能力 1082 用的
 * D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS / _SAMPLERS（src/panfrost/d3d12/
 * d3d12_bind_layout.h）：两者相等由 d3d12_shader_panvk.c 的 static_assert 在编译期
 * 核对；本头不包含前端的头。 */
#define PANVK_D3D12_MAX_SHADER_VISIBLE_VIEWS 1000000u
#define PANVK_D3D12_MAX_SHADER_VISIBLE_SAMPLERS 4080u

struct panvk_d3d12_binding_layouts {
   VkDescriptorSetLayout set_layouts[PANVK_D3D12_BINDING_LAYOUT_COUNT];
};

/* 四个句柄是否都已建出。binding_layouts 为空时回假。计算与图形两个编译入口都
 * 先用它核对：编译时按四套布局算描述符集的信息，缺一套就会读到空指针。 */
bool
panvk_d3d12_binding_layouts_ready(
   const struct panvk_d3d12_binding_layouts *binding_layouts);

/* 建四套描述符集布局。
 *
 * 用途：为 D3D12 的着色器准备资源绑定的四套布局（第 0 套是 CBV/SRV/UAV 堆，
 *       可变类型、个数 1,000,000；第 1 套是采样器堆、个数 4080；第 2 套是与堆
 *       同下标的辅助数组，一个 SSBO；第 3 套是静态采样器集合，2032 个绑定、
 *       每个绑定 1 个采样器）。建之前经设备的
 *       GetDescriptorSetLayoutSupport 核对每一套。
 * 调用条件：逻辑设备已建好；out_layouts 非空。
 * 返回：成功时 VK_SUCCESS 并填好四个句柄；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED；PanVK 不支持其中一套时
 *       VK_ERROR_INITIALIZATION_FAILED，并写一行原因（套号、类型与个数）；
 *       建布局失败时返回它的 VkResult。失败时不留下句柄：已建出的套在这里
 *       按相反次序收回。
 * 所有权：成功之后四套归调用方，用 panvk_d3d12_internal_binding_layouts_destroy
 *       销毁；销毁要在拆逻辑设备之前。 */
VkResult
panvk_d3d12_internal_binding_layouts_create(
   struct panvk_device *device, struct panvk_d3d12_binding_layouts *out_layouts);

/* 销毁四套描述符集布局。
 *
 * 用途：收回建绑定布局入口建出的四个布局。
 * 调用条件：这四套布局不再被任何管线状态或描述符集引用；device 或 layouts
 *       为空时什么也不做。
 * 所有权：销毁之后四个句柄不再可用；本入口把结构里的句柄清成
 *       VK_NULL_HANDLE，重复销毁不会有第二次效果。 */
void
panvk_d3d12_internal_binding_layouts_destroy(
   struct panvk_device *device, struct panvk_d3d12_binding_layouts *layouts);

/* 编译产物里调用方要用的量。二进制字节数码流本身在着色器对象里，这里只给出
 * 长度；workgroup_x/y/z 是 SPIR-V 声明的工作组大小（计算阶段）；shared_size
 * 是共享内存（workgroup 变量）的字节数。空程序（一条指令也没有）的
 * binary_size 是 0：mesa 的 Valhall 打包器让空程序保持零字节，PanVK 这时不上传
 * 代码块。 */
struct panvk_d3d12_shader_info {
   uint32_t binary_size;
   uint32_t workgroup_x;
   uint32_t workgroup_y;
   uint32_t workgroup_z;
   uint32_t shared_size;
};

/* 把 SPIR-V 编译成 PanVK 着色器对象（Mali 二进制已上传到 GPU 内存）。
 *
 * 用途：为 D3D12 前端的计算着色器提供编译入口。
 * 调用条件：逻辑设备已建好；device、spirv、entry_point、binding_layouts、
 *       out_shader 与 out_info 非空，binding_layouts 里的四个句柄都已建出；
 *       stage 为 VK_SHADER_STAGE_COMPUTE_BIT；spirv_size 是不小于 20 的 4 的
 *       倍数且首字为 SPIR-V 魔数。
 * capture_ir 为真时编译带 VK_SHADER_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_MESA
 *       （PanVK 多留一份反汇编，着色器注释经管线一节的
 *       panvk_d3d12_internal_pipeline_describe 取回，序列化时一并写出）；为假时不带，
 *       编出的程序与不留反汇编时相同。取值由调用方给：D3D12 一侧是桥
 *       （d3d12_shader_panvk.c）按前端的反汇编快照（RK_D3D12_SHADER_ASM，
 *       OpenAdapter12 读一次）传，本入口不读前端的任何状态。
 * 返回：成功时 VK_SUCCESS，经 out_shader 交出着色器对象、经 out_info 交出
 *       上面五个量；参数或码流头不合法时 VK_ERROR_INITIALIZATION_FAILED；码流
 *       声明了内部逻辑设备未启用的能力时 VK_ERROR_FEATURE_NOT_PRESENT；SPIR-V 译成
 *       NIR 失败时 VK_ERROR_UNKNOWN；编译失败时返回编译器的 VkResult。
 *       失败时 PanVK 一侧已写一行原因（对象、字段与取值），对象没有交出去。
 * 所有权：成功之后着色器对象归调用方，用 panvk_d3d12_internal_shader_destroy
 *       销毁；spirv 码流与四套布局只读，返回之后调用方即可释放码流。 */
VkResult
panvk_d3d12_internal_shader_compile(
   struct panvk_device *device, VkShaderStageFlagBits stage,
   const void *spirv, size_t spirv_size, const char *entry_point,
   const struct panvk_d3d12_binding_layouts *binding_layouts,
   uint32_t push_constant_size, bool capture_ir,
   struct panvk_shader **out_shader, struct panvk_d3d12_shader_info *out_info);

/* 销毁编译入口建出来的着色器对象。
 *
 * 用途：释放着色器对象连同它占的 GPU 内存。
 * 调用条件：device 或 shader 为空时什么也不做；着色器不再被任何提交引用。
 * 所有权：销毁之后着色器对象不再可用。 */
void
panvk_d3d12_internal_shader_destroy(struct panvk_device *device,
                                    struct panvk_shader *shader);

/* 着色器摘要里 varying 表的项数：等于 panfrost 编译器的 PAN_MAX_VARYINGS（32 个
 * 一般槽加 5 个专用槽），由 panvk_d3d12_shader.c 的 static_assert 核对。 */
#define PANVK_D3D12_SHADER_SUMMARY_VARYINGS 37u

/* 着色器摘要里 varying 表的一项（struct pan_shader_varying 的副本）：location 是
 * gl_varying_slot，format 是 enum pipe_format，PIPE_FORMAT_NONE 的项没有用到。 */
struct panvk_d3d12_shader_varying {
   uint32_t location;
   uint32_t format;
};

/* 一个 PanVK 着色器对象的只读摘要（POD）。D3D12 前端从缓存读回的着色器取编译摘要、
 * 判两段着色器能否配对时要的字段，都由 panvk_d3d12_internal_shader_summary 从
 * struct panvk_shader 逐项复制到这里；前端不包含 panvk_shader.h（那一头不定义
 * PAN_ARCH 就报错），也不按某个架构的布局读着色器对象。
 *
 * - stage：着色器的 mesa_shader_stage（shader->vk.stage 的原值）。
 * - 下面各项都取硬件变体 variants[0]（panvk_shader_hw_variant；计算阶段只有这一个
 *   变体，即 panvk_shader_only_variant）：binary_size 是 bin_size（空程序为 0），
 *   shared_size 是 info.wls_size，writes_global 是 info.writes_global，
 *   used_set_mask 是 desc_info.used_set_mask。
 * - workgroup_x/y/z：计算阶段的 cs.local_size；其余阶段为 0（变体里这一块与片元段
 *   的字段共用）。
 * - vertex_writes_point_size 与 vertex_software_binary_size：仅顶点阶段
 *   （MESA_SHADER_VERTEX）填，分别是 info.vs.writes_point_size 与软件变体
 *   variants[PANVK_VS_VARIANT_SW] 的 bin_size（没有多编软件变体时为 0）；其余阶段
 *   为假与 0。
 * - fragment_*：仅片元阶段填 info.fs 的同名五位；其余阶段为假。
 * - varyings_input、varyings_output、varyings_noperspective：info.varyings 的输入表、
 *   输出表与 noperspective 位（从 VARYING_SLOT_VAR0 起）。两张表按
 *   PAN_MAX_VARYINGS 整表复制，不按 input_count/output_count 截：编译入口先把
 *   pan_shader_info 整份清零，第 9 代起 output_count 另有含义。 */
struct panvk_d3d12_shader_summary {
   uint32_t stage;
   uint32_t binary_size;
   uint32_t shared_size;
   uint32_t used_set_mask;
   uint32_t workgroup_x;
   uint32_t workgroup_y;
   uint32_t workgroup_z;
   uint32_t vertex_software_binary_size;
   uint32_t varyings_noperspective;
   bool writes_global;
   bool vertex_writes_point_size;
   bool fragment_writes_depth;
   bool fragment_writes_stencil;
   bool fragment_writes_coverage;
   bool fragment_sample_shading;
   bool fragment_early_fragment_tests;
   struct panvk_d3d12_shader_varying
      varyings_input[PANVK_D3D12_SHADER_SUMMARY_VARYINGS];
   struct panvk_d3d12_shader_varying
      varyings_output[PANVK_D3D12_SHADER_SUMMARY_VARYINGS];
};

/* 取一个着色器对象的摘要。
 *
 * 用途：D3D12 前端（d3d12_shader_panvk.c）从缓存读回的着色器取编译摘要
 *       （d3d12_panvk_shader_cache_info 与 d3d12_panvk_gfx_shader_cache_info），
 *       以及判两段着色器能否配对（d3d12_panvk_gfx_shader_pair_interface）。刚编出的
 *       对象与反序列化读回的对象取法相同：上面各项在序列化时都随变体写出、读回时
 *       逐项写回（panvk_vX_shader.c 的 panvk_deserialize_shader_variant）。
 * 调用条件：任意线程；shader 是编译入口、图形编译入口或反序列化入口交出、还没有
 *       销毁的着色器对象。只读对象，不加锁。
 * 返回：无返回值。out 为 NULL 时什么也不做；shader 为 NULL 时把 out 整份清零；否则
 *       先清零再按上面结构的说明填。阶段不对时不报错：调用方按 stage 自己判。
 * 所有权：不改所有权；out 是调用方的副本，此后与着色器对象无关。
 *
 * 实现编在 -DPAN_ARCH=10 的那份静态库（d3d12_panvk_dev_shader），按 v10 的布局读。
 * 它读的偏移在 v10、v12、v13 上相同，由 panvk_vX_d3d12_layout_check.c 在每个架构的
 * PanVK 库里断言；软件变体（variants[1]）的偏移例外，见那个文件的说明。 */
void
panvk_d3d12_internal_shader_summary(const struct panvk_shader *shader,
                                    struct panvk_d3d12_shader_summary *out);

/* 两个编译入口（计算与图形）共用的越界口径：存储缓冲与统一缓冲按
 * robustBufferAccess、图像按 robustImageAccess，顶点属性按关闭，空描述符按
 * well-defined。返回静态对象的指针，调用方只读。 */
struct vk_pipeline_robustness_state;
const struct vk_pipeline_robustness_state *
panvk_d3d12_shader_robustness(void);

/* 两个编译入口共用的前半段：把一段 SPIR-V 译成预处理过的 NIR。
 *
 * 用途：调 panvk_d3d12_shader_spirv_to_nir_raw（码流头检查（长度不小于 20、是 4
 *       的倍数、首字是 SPIR-V 魔数）、码流声明的 OpCapability 逐条与内部逻辑设备
 *       启用的 SPIR-V 能力核对（特性与扩展取 device->vk 的 enabled 两表，属性与
 *       核心版本仍取物理设备；生成函数与 vk_spirv_to_nir 用的相同）、按 stage 取
 *       设备的 NIR 与 SPIR-V 选项（越界口径取 panvk_d3d12_shader_robustness）、
 *       vk_spirv_to_nir（关掉调试版的中断）与降级回调），再对它交出的 NIR 调一次
 *       设备的 preprocess_nir。设备登记了降级回调（下面的
 *       panvk_d3d12_shader_nir_lowering_register）时，能力核对另放行
 *       SparseResidency 与 MinLod，回调在 vk_spirv_to_nir 与 preprocess_nir 之间
 *       调用；没有登记时与没有这一项时逐条相同。
 * 调用条件：device 非空且逻辑设备已建好；spirv 与 entry_point 非空；stage 是
 *       单个阶段位；out_nir 非空。spec_info 是交给 vk_spirv_to_nir 的特化信息，
 *       可以为空（空与没有这个参数时逐条相同；码流里没有对应常量的表项被忽略）。
 * 返回：成功时 VK_SUCCESS，经 out_nir 交出 NIR；码流头不合法时
 *       VK_ERROR_INITIALIZATION_FAILED；码流声明了内部逻辑设备未启用的能力时
 *       VK_ERROR_FEATURE_NOT_PRESENT；译成 NIR 失败（含入口名不在码流里）时
 *       VK_ERROR_UNKNOWN；能力视图分配失败时 VK_ERROR_OUT_OF_HOST_MEMORY。失败时已写一行原因（阶段、长度、首字、能力名或
 *       入口名），*out_nir 为空。
 * 所有权：交出的 NIR 归调用方，交给编译回调（它无论成败都消耗 NIR）或用
 *       ralloc_free 释放。 */
VkResult
panvk_d3d12_shader_spirv_to_nir(struct panvk_device *device,
                                VkShaderStageFlagBits stage,
                                const void *spirv, size_t spirv_size,
                                const char *entry_point,
                                const VkSpecializationInfo *spec_info,
                                struct nir_shader **out_nir);

/* 同一个前半段，到降级回调为止，不做预处理。
 *
 * 用途：给取到 NIR 之后自己预处理的调用方用：光追管线一节
 *       （panvk_d3d12_rt_pipeline.c）把每个光追阶段的 SPIR-V 译成 NIR 之后经
 *       VkPipelineShaderStageNirCreateInfoMESA 交给 PanVK 建光追管线，PanVK 的
 *       光追管线在取到阶段 NIR 之后自己调 preprocess_nir（panvk_vX_shader.c 的
 *       panvk_per_arch(rt_stage_to_nir)）。这里再预处理的会让同一段 NIR 处理两次，
 *       因此这一段只做到降级回调：码流头检查、能力核对、vk_spirv_to_nir 与降级
 *       回调与上面的入口逐条相同（回调在 vk_spirv_to_nir 之后调用，平铺资源层级 2
 *       的降级因此同样生效），之后的 preprocess_nir 不调。
 * 调用条件与返回：与 panvk_d3d12_shader_spirv_to_nir 相同（失败时同样写一行
 *       原因、*out_nir 为空）；stage 可以是六个光追阶段中的任一个。
 * 所有权：交出的 NIR 归调用方，交给预处理的调用方用 ralloc_free 释放。 */
VkResult
panvk_d3d12_shader_spirv_to_nir_raw(struct panvk_device *device,
                                    VkShaderStageFlagBits stage,
                                    const void *spirv, size_t spirv_size,
                                    const char *entry_point,
                                    const VkSpecializationInfo *spec_info,
                                    struct nir_shader **out_nir);

/* 平铺资源层级 2 的着色器降级回调（文档 rk3588gpu-win/docs/d3d12/tiled/tier2/）。
 *
 * 参数：nir 是 vk_spirv_to_nir 刚交出、还没有经过 preprocess_nir 的 NIR，回调就地
 *       改写；ssbo_addr_format 是这次 spirv_to_nir 用的 SSBO 地址格式
 *       （nir_address_format 的取值），回调按它建辅助数组 SSBO 的描述符下标与加载。
 * 返回：改动了 NIR 时回真。回调不得失败：无法确定的访问由它自己按保守的结果改写。
 * 前端的实现是 d3d12_nir_lower_tiled（../d3d12/d3d12_nir_lower_tiled.h）。 */
typedef bool (*panvk_d3d12_nir_lower_fn)(struct nir_shader *nir,
                                         uint32_t ssbo_addr_format);

/* 为一台内部逻辑设备登记降级回调。
 *
 * 用途：前端声明它会把带状态返回的读（SPIR-V 的 SparseResidency）与逐采样钳制
 *       （MinLod）降级掉。登记之后，这台设备上的 panvk_d3d12_shader_spirv_to_nir
 *       （计算与图形两个编译入口共用）在能力核对时放行 SparseResidency（41）与
 *       MinLod（42），并在 vk_spirv_to_nir 之后、preprocess_nir 之前调用回调；没有
 *       登记的设备照旧按内部逻辑设备启用的能力拒绝这两项。Vulkan 驱动那一档不经过
 *       这里，Vulkan 应用的能力集不变。
 * 调用条件：device 与 fn 非空，逻辑设备已建好。同一台设备再登记一次时换成新的回调。
 * 返回：成功 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED，分配登记项失败时
 *       VK_ERROR_OUT_OF_HOST_MEMORY，都已写一行原因（设备、字段与取值）。
 * 生命周期：登记表按设备指针记，用一把进程内的锁保护；拆逻辑设备之前必须调
 *       panvk_d3d12_shader_nir_lowering_unregister，表里不留指向已拆设备的项（之后
 *       在同一地址建出的设备不会继承登记）。 */
VkResult
panvk_d3d12_shader_nir_lowering_register(struct panvk_device *device,
                                         panvk_d3d12_nir_lower_fn fn);

/* 撤销一台设备的降级回调登记。device 为空或没有登记时什么也不做。撤销之后这台设备
 * 的编译照旧拒绝 SparseResidency 与 MinLod。与编译并发时，已在编译中的那一次仍用
 * 它开头取到的回调（回调是前端的函数，不随设备拆除失效）。 */
void
panvk_d3d12_shader_nir_lowering_unregister(struct panvk_device *device);

/* ==========================================================================
 * 图形着色器（D12-GSH-COMP，文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/；
 *            D12-GTS-TESS，外壳与域两段的编译；
 *            D12-DXIL-HOOK，文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节两个入口（编译与销毁）都在建设备之后、拆逻辑设备
 *   之前调用。五段着色器对象都要先于逻辑设备收回。
 * - 输入是 SPIR-V：每份码流的长度规则与"着色器"一节相同（4 的倍数、首字是
 *   SPIR-V 的魔数、不小于 20 字节）。顶点段必须有；外壳段与域段由各自的
 *   entry_point 是否为空选择（两段成对：都给或都不给），几何段由
 *   geometry_entry_point 是否为空选择，片元段由 fragment_entry_point 是否为空
 *   选择。为空的一段表示这条管线没有该阶段，此时它的 spirv 必须为空、
 *   spirv_size 必须为 0。外壳与域两段可以为空（细分只在 D3D12 的外壳与域同时
 *   存在时启用），几何段可以为空（Vulkan 允许没有几何着色器的图形管线），片元
 *   段也可以为空（Vulkan 允许只有顶点段的图形管线）；片元段为空而 state 打开了
 *   深度范围测试时（state->depth_bounds 为真），本入口补一份只有序言的空片元
 *   着色器，摘要的 has_fragment 为真。
 * - 只给外壳段或只给域段（另一半为空）时本入口写一行原因（阶段与入口名）回
 *   VK_ERROR_INITIALIZATION_FAILED，不调 PanVK：D3D12 只在外壳与域同时存在时
 *   启用细分，只出现一段的管线不交进来。
 * - 外壳与域两段非空时设备必须启用了 tessellationShader；几何段非空时必须启用
 *   geometryShader（device->vk.enabled_features 的同名项）；没有启用时本入口
 *   写一行原因（阶段、入口名、字段与取值）回 VK_ERROR_FEATURE_NOT_PRESENT，
 *   不调 PanVK。
 * - entry_point 与"着色器"一节相同：SPIR-V 模块里的入口名，翻译库发出的码流
 *   一律是 main。
 * - 给出的各段在同一个编译调用里链接：按 Vulkan 的阶段次序顶点、外壳、域、
 *   几何、片元排列，给出的各段都带 VK_SHADER_CREATE_LINK_STAGE_BIT_EXT。链接
 *   由 PanVK 的编译回调在同一次调用里完成（外壳与域的执行模式在同一次编译里
 *   取并集，片元段的插值方式回填给顶点段），本入口不另做一遍。只有顶点段时
 *   不着链接位，与一段着色器的编译相同。
 * - 外壳与域两段给出时编译状态的拓扑必须是 VK_PRIMITIVE_TOPOLOGY_PATCH_LIST
 *   （D3D12 的补丁拓扑），两段都为空时只在未细分的补丁用法下可以是它；拓扑的接受范围见
 *   panvk_d3d12_gfx_state 的说明。外壳段译成 NIR 之后 tcs_vertices_out 为 0 时
 *   本入口改为 1 并写一行详细档日志（Vulkan 的 OutputVertices 大于 0；外壳输出
 *   0 个控制点时按 1 个编，控制点阶段不写输出）。
 * - 编译所需的状态子集是下面的 struct panvk_d3d12_gfx_state 加调用参数
 *   view_mask。PanVK 编译图形各段时只读渲染通道状态的视图掩码与颜色附件个数、
 *   多重采样状态的 sample_shading_enable 与 rasterization_samples 两项；视图
 *   掩码取参数（0 表示单视图，逐条不变），sample_shading_enable 恒为假
 *   （D3D12 没有 Vulkan 的 sampleShadingEnable 开关），颜色附件个数与
 *   rasterization_samples 由本入口按渲染目标格式与强制采样数填（用途见下面
 *   forced_sample_count 一项）。零值不表示片元段不按采样编：像素着色器读
 *   SV_SampleIndex 或按采样插值时，
 *   spirv_to_nir 自己置 uses_sample_shading，零值状态只是少了 PanVK 的那一次
 *   额外置位。因此本入口按视图掩码、颜色附件个数与强制采样数构造这份状态，
 *   一并交给编译器；结构里的拓扑、渲染目标格式、采样数与 alpha 转覆盖只做
 *   合法性检查，不改变编出的二进制（查询结论见模块文档），唯一的例外是
 *   forced_sample_count 一项的加宽；wireframe 只决定
 *   顶点段多不多编一份软件变体，不改变硬件变体。
 * - 启用特性传设备的启用特性表（&device->vk.enabled_features）：这是建内部
 *   逻辑设备时按物理设备报告取的交集（一百零六项，见
 *   panvk_d3d12_internal_enabled_features），绘制读的 dev->vk.enabled_features
 *   也是这一份，编译与绘制按同一口径；PanVK 按特性编进的降低（片元段的裁剪与
 *   剔除距离检查等）因此生效。几何段非空而设备没有启用 geometryShader、外壳与
 *   域两段非空而设备没有启用 tessellationShader 时按上面的规则拒绝。
 * - 越界行为固定：存储缓冲与统一缓冲按 robustBufferAccess、图像按
 *   robustImageAccess 编译；顶点属性越界不在着色器编译里处理，归输入布局
 *   （D12-GSH-INPUT）。
 * - binding_layouts 与"着色器"一节相同：四套描述符集布局，在同一逻辑设备上
 *   建出，本入口只读。推送常量按一段范围交给各段：偏移 0、长度
 *   push_constant_size，阶段各自不同；为 0 表示没有推送常量。
 * - 流输出表（参数 xfb）由前端按寄存器与源阶段的输出签名换算好交来，本入口只把它
 *   交给 panvk_d3d12_xfb_apply 换成 NIR 的流输出信息，不读表里的各项。表非空而项
 *   全部引用源阶段未写的输出时效果等于没有流输出：摘要的 stream_output_items 为 0。
 *   没有流输出表时本入口的行为与没有这个参数时逐条相同。
 * - 只读：调用方不读五段着色器对象的字段。二进制长度、共享内存字节数、顶点段
 *   是否写点大小、两个阶段是否写内存、顶点段是否多编了软件变体、编译所用的启用
 *   特性里写内存的一项、流输出表项数，以及片元段的五项摘要都取 out_info。外壳、
 *   域与几何段不另给摘要。
 * ========================================================================== */

/* 一次图形编译最多接受的渲染目标个数，与 D3D12 的渲染目标上限相同。 */
#define PANVK_D3D12_GFX_RENDER_TARGET_COUNT 8

/* 图形两段的编译状态子集。字段取 D3D12 图形管线状态里翻译成 Vulkan 后与编译
 * 有关的部分：
 *
 * - topology 是具体的 Vulkan 拓扑。点列表、线列表、线带、三角形列表、三角形带
 *   与三角形扇被接受（没有外壳与域两段的编译），补片列表 VK_PRIMITIVE_TOPOLOGY_
 *   PATCH_LIST 在外壳与域两段都给出时接受；没有这两段时只在两种未细分的补丁用法
 *   下接受（D3D11.3 功能规范 11.8.1.1～11.8.1.2）：几何段以补丁为输入
 *   （geometry_input_patch_vertices 非 0），或没有几何段而带流输出表。带邻接的
 *   拓扑不接受。
 * - geometry_input_patch_vertices 是几何段输入补丁的控制点数（1～32），几何段的
 *   输入不是补丁时为 0。SPIR-V 的几何段没有补丁输入的执行模式：翻译库对补丁输入
 *   的几何段不写输入图元的执行模式，spirv_to_nir 之后 info.gs.vertices_in 为 0；
 *   本入口据这一项把它改成 MESA_PRIM_PATCHES 与控制点数，PanVK 的几何模拟按它
 *   每个图元取这么多个顶点。非 0 而没有几何段、几何段带输入图元的执行模式，或为
 *   0 而几何段没有输入图元时按参数不合法拒绝。
 * - render_target_formats 的 0 到 render_target_count-1 项是本次管线绑定的渲染
 *   目标格式；VK_FORMAT_UNDEFINED 表示空附件（D3D12 的 RTVFormats 为 UNKNOWN、
 *   格式不能作颜色附件，或管线没有像素着色器），Vulkan 允许这样的附件
 *   （VkPipelineRenderingCreateInfo），未用到的项不读。
 * - rasterization_samples 只接受 1、2、4、8、16；alpha_to_coverage_enable 取
 *   D3D12 混合描述的 AlphaToCoverageEnable。
 * - wireframe 是光栅化描述的填充模式为线框（FillMode 为 WIREFRAME）。D3D12 的
 *   填充模式在管线状态里是静态的，每个管线状态各编一份顶点段，因此只有线框时
 *   顶点段才为多边形模式多编软件变体（绘制时线框经多边形模式几何着色器画出，
 *   派发链第一步是软件顶点段）；实心时不编，设备打开 fillModeNonSolid 也一样。
 * - layer 是 D3D12 视图实例化逐视图展开的一份要写的渲染目标数组层号：非 0 时最后
 *   一个光栅化前的阶段（有几何段时是几何段，否则有域段时是域段，否则顶点段）把
 *   Layer 输出写成它，见 panvk_d3d12_fixed_layer_apply；0 表示不改，编译与没有这一
 *   项时逐条相同。
 * - forced_sample_count 是 D3D12 图形管线状态的强制采样数（0、1、4、8、16，
 *   前端按 D3D12 的规则校验过）。大于 1 且 render_target_formats 里有一个以上
 *   非空格式时，片元段编译成"写渲染目标用的覆盖掩码非零则全 1"的变体：帧缓冲
 *   描述符这时 sample_count 为 1、sample_pattern 为 N 采样图样，单采样目标只在
 *   覆盖掩码的第 0 号采样位被置上时写入。本入口把这一项与颜色附件个数交给
 *   PanVK 的编译路径（见 panvk_d3d12_gfx_shader.c），由它在片元段的
 *   pan_compile_inputs::widen_fs_coverage 上生效；交出去的状态里附件信息标成
 *   无效（MESA_VK_RP_ATTACHMENT_INFO_INVALID）作为判别位，原生 Vulkan 的管线
 *   不会带上它，多重采样管线因此不加宽。取值 0 与 1 时不加宽，编出的
 *   程序与没有这一项时逐条相同。
 *
 * 光栅化描述只有填充模式一项参与图形两段的编译。深度模板描述参与编译的只有深度
 * 范围测试三项：是否打开且带深度附件、深度写是否打开、DSV 的格式号（序言与提前
 * 深度测试的取舍见下面的字段说明与 panvk_d3d12_depth_bounds_apply）；其余字段不读。 */
struct panvk_d3d12_gfx_state {
   VkPrimitiveTopology topology;
   uint32_t render_target_count;
   VkFormat render_target_formats[PANVK_D3D12_GFX_RENDER_TARGET_COUNT];
   VkSampleCountFlagBits rasterization_samples;
   bool alpha_to_coverage_enable;
   bool wireframe;
   uint32_t layer;
   uint32_t geometry_input_patch_vertices;
   uint32_t forced_sample_count;
   /* rk3588gpu-win：深度范围测试。depth_bounds 为真表示图形管线状态打开了
    * DepthBoundsTestEnable 且有深度附件（depth_format 不是 UNKNOWN）。为真时编译
    * 入口给片元段加序言：经不带 InputAttachmentIndex 的深度输入附件读当前深度，
    * 不在 [min, max] 内的样本丢弃；这条管线没有像素着色器时补一份只有序言的空
    * 片元着色器。depth_write_enable 是管线状态的深度写入（DepthEnable 与
    * DepthWriteMask 的 ALL 位都为真）：为真且片元段声明了提前深度测试时，序言要
    * 读本片元写之前的已存深度，变体因此去掉提前深度测试。depth_format 是 DSV 的
    * D3D12 格式号（DXGI_FORMAT 的原值），只用于核对有没有深度附件。
    * 三个字段为假与 0 时编译路径与没有它们时逐条相同。 */
   bool depth_bounds;
   bool depth_write_enable;
   uint32_t depth_format;
};

/* 让最后一个光栅化前的阶段写定值的层号（D3D12 视图实例化的逐视图展开）。
 *
 * 用途：单视图编译的一份着色器画进视图实例化位置给定的数组层。
 * 调用条件：nir 是 spirv_to_nir 与预处理之后的顶点、域（细分求值）或几何段；
 *       layer 为 0 时什么也不做。
 * 做法：新建一个 Layer 输出变量（位置 VARYING_SLOT_LAYER）；顶点与域段在程序末尾、
 *       几何段在每条 emit_vertex 之前把它写成 layer。着色器自己已写 Layer 时（视图
 *       实例化层级 1 不允许 [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:487]）
 *       不改程序，写一行原因。
 * 返回：阶段是顶点、域或几何段（或 layer 为 0）时为真；阶段不对时写一行原因、回假，
 *       程序不改。 */
bool panvk_d3d12_fixed_layer_apply(struct nir_shader *nir, uint32_t layer);

/* 流输出表的一项的目标。取值与 D3D12 前端规则头的 enum d3d12_so_target 逐项相同：
 * 前端按自己的规则头换算好目标与槽再填表，本头只按这些取值换 NIR 的槽。两侧不共用
 * 头文件：前端不引 PanVK 的内部头（本头开头的全局规则）。 */
enum panvk_d3d12_xfb_target {
   PANVK_D3D12_XFB_TARGET_GENERIC = 0,
   PANVK_D3D12_XFB_TARGET_POSITION,
   PANVK_D3D12_XFB_TARGET_CLIP_DISTANCE,
   PANVK_D3D12_XFB_TARGET_CULL_DISTANCE,
   PANVK_D3D12_XFB_TARGET_LAYER,
   PANVK_D3D12_XFB_TARGET_VIEWPORT,
   PANVK_D3D12_XFB_TARGET_PRIMITIVE_ID,
};

/* 流输出表的流号与缓冲槽个数。nir_xfb_info.h 的 NIR_MAX_XFB_STREAMS 与
 * NIR_MAX_XFB_BUFFERS 都是 4，编译时由实现文件核对。 */
#define PANVK_D3D12_XFB_MAX_STREAMS 4
#define PANVK_D3D12_XFB_MAX_BUFFERS 4

/* 流输出表的最大项数：四条流各 128 个分量，一项至少占一个分量，同一分量在一条流
 * 内不能写两次（D3D12 的 D3D12_SO_STREAM_COUNT 与 D3D12_SO_OUTPUT_COMPONENT_COUNT）。 */
#define PANVK_D3D12_XFB_MAX_ITEMS 512

/* 流输出表的一项，由前端按寄存器与源阶段的输出签名换算好交来：
 *
 * - offset 是写到该缓冲的字节偏移，从缓冲起点算，含间隔条目占的宽度；
 * - index 是普通输出的位置号（几何段的第 1～3 条流已加该流的行偏移），或裁剪与
 *   剔除距离在合并数组里的下标（剔除排在裁剪之后，即裁剪个数加第几个剔除），其余
 *   目标记 0；
 * - buffer 与 stream 是缓冲槽与流号，取值 0～3；
 * - target 是目标，取值见 enum panvk_d3d12_xfb_target；
 * - first_component 与 count 是槽内第一个分量与分量个数（1～4）。位置、层号、
 *   视口号与图元号的项按固定槽，层号等三个标量系统值的分量个数为 1。
 *
 * 字段与前端规则头的 struct d3d12_so_plan_item 逐字段对应，转接在前端做。 */
struct panvk_d3d12_xfb_item {
   uint32_t offset;
   uint16_t index;
   uint8_t buffer;
   uint8_t stream;
   enum panvk_d3d12_xfb_target target;
   uint8_t first_component;
   uint8_t count;
};

/* 流输出表。count 是项数，strides 是四个缓冲的步长（按字节，未用到的槽为 0），
 * clip_count 与 cull_count 是源阶段声明的裁剪与剔除距离个数，供本头核对 NIR 的两个
 * 数组大小。表由调用方提供，本头不分配。 */
struct panvk_d3d12_xfb_plan {
   unsigned count;
   struct panvk_d3d12_xfb_item items[PANVK_D3D12_XFB_MAX_ITEMS];
   uint32_t strides[PANVK_D3D12_XFB_MAX_BUFFERS];
   unsigned clip_count;
   unsigned cull_count;
};

/* 按流输出表在 NIR 上建 nir_xfb_info，挂在 nir->xfb_info 上（ralloc 挂在 nir 上，
 * 与 nir_shader_gather_xfb_info 相同的所有权），并置 info.has_transform_feedback_varyings。
 *
 * 用途：图形编译入口在译成 NIR 之后、编译之前为最后一个光栅化前的阶段建流输出信息。
 * 调用条件：nir 是顶点、几何或域阶段的 NIR；plan 为空或项数为 0 表示没有流输出，
 *       此时什么也不做、回成功；nir->xfb_info 必须为空（翻译库不写流输出装饰）。
 * 判定次序：plan 为空回成功；nir->xfb_info 已非空、裁剪与剔除个数不符、普通输出
 *       的位置号不小于 32、标量系统值的分量个数不是 1、表项的字段超出范围时写原因
 *       回失败；项引用的槽（裁剪与剔除按合并数组的槽）不在 nir->info.outputs_written
 *       里时丢掉这一项（表项与 NIR 不是同一个源阶段时会出现这一种）。
 * 排序与填写：按（缓冲，字节偏移）排序后填每项的 component_mask、
 *       component_offset、buffers_written、buffers[].stride（字节）、varying_count、
 *       buffer_to_stream 与 streams_written。一项跨合并数组的槽边界时拆成两项。
 * 返回：成功时 true，经 out_item_count 交出实际挂上的项数（跨槽拆开的一项算两项；
 *       所有项都引用未写的输出时为 0，此时不挂表）；失败时 false，已写一行原因，
 *       NIR 不变。同一种原因只写第一次，此后仅计数。
 * 线程：只改给出的 NIR，不碰设备，不加锁。 */
bool
panvk_d3d12_xfb_apply(struct nir_shader *nir,
                      const struct panvk_d3d12_xfb_plan *plan,
                      unsigned *out_item_count);

/* 图形两段的编译摘要。顶点段有硬件与软件两个变体，这里取实际绘制的硬件变体
 * （variants[0]）的二进制长度。没有片元段时片元的两项为 0、has_fragment 为假，
 * 片元段的五项摘要与片元段写内存一位也为假。
 * vertex_writes_point_size 是 PanVK 绘制点图元时判"顶点段有没有写点大小"的那一
 * 位（编译结果 info.vs.writes_point_size）：为假时绘制路径按 1.0 补缺省点大小，
 * 编译不为它补指令。
 *
 * 片元段的五项都取编译结果的 pan_shader_info.fs：
 * - fragment_writes_depth 是写深度输出（SV_Depth、SV_DepthGreaterEqual、
 *   SV_DepthLessEqual 三种写法都在内，不区分保守方向：编译结果只有这一位）。
 *   为真时绘制一侧把提前深度更新与提前剔除都推迟到着色器之后。设备打开
 *   multiViewport 时按视口号判深度那一道给程序没写深度的片元着色器补一条深度写
 *   （docs/vulkan/raster/viewports/design.md），此位因此也为真；显式要求提前深度
 *   测试的着色器例外。
 * - fragment_writes_stencil 是写模板参考值（SV_StencilRef），绘制一侧按它设
 *   stencil_from_shader。
 * - fragment_writes_coverage 是写覆盖掩码（SV_Coverage 输出）。
 * - fragment_sample_shading 是按采样执行：像素着色器读 SV_SampleIndex 或按
 *   采样插值时为真。它与编译时的 sample_shading_enable 状态无关（见本节开头）。
 * - fragment_early_fragment_tests 是着色器显式要求提前深度测试
 *   （[earlydepthstencil]），取自 info.fs.early_fragment_tests，不是"不妨碍
 *   提前深度"的那一位；写深度、写内存时绘制一侧的取舍见模块文档
 *   rk3588gpu-win/docs/d3d12/gfx-shaders/ps-sysvals/。深度范围测试的变体去掉这一位时
 *   fragment_early_fragment_tests_dropped 为真。
 * - fragment_early_fragment_tests_dropped 是深度范围测试的序言按深度写打开的
 *   管线状态去掉了片元段的提前深度测试：序言要读本片元写之前的已存深度，提前
 *   测试会让深度写先发生。为假表示没有去掉（没打开深度范围测试、深度写关闭、
 *   或着色器本来没声明提前深度测试）。
 *
 * 深度范围测试而没有像素着色器时，编译入口补一份只有序言的空片元着色器：此时
 * has_fragment 为真、片元的两项字节数与五项摘要仍为假（这份程序不写颜色、深度
 * 与模板，只有丢弃）。
 *
 * 写内存的三项与顶点段的软件变体都取编译结果，与启用特性无关：
 * - vertex_writes_memory 是顶点段写内存（存储缓冲写、原子、图像写），取自
 *   pan_shader_info.writes_global。这一位是绘制选路的依据：启用
 *   vertexPipelineStoresAndAtomics 时，写内存的顶点阶段由软件变体执行，因此
 *   特性没启用时也照实给出。
 * - vertex_software_variant 是顶点段多编了一份软件变体（变体 1 的二进制非空）。
 *   写内存、下一阶段是几何或外壳着色器、带流输出、填充模式是线框（编译状态的
 *   wireframe）时编；写内存一项还要设备启用了 vertexPipelineStoresAndAtomics，
 *   线框一项还要设备启用了 fillModeNonSolid。
 * - fragment_writes_memory 是片元段写内存，同样取自 pan_shader_info.writes_global。
 *
 * vertex_stores_and_atomics 是本次编译所用设备的启用特性里
 * vertexPipelineStoresAndAtomics 的取值，与绘制读的 dev->vk.enabled_features 是
 * 同一份。它不由编译产生，随摘要交回是为了让组装管线状态的一方拿到编译结果之后
 * 判定：顶点段写内存而这一位为假时，绘制不能改走计算路径，副作用会多执行
 * 一次。
 *
 * stream_output_items 是本次编译实际挂上的流输出表项数（流输出表项跨槽拆开时
 * 算两项）：没有流输出表、或表里的项都引用源阶段未写的输出时为 0。前端按它写
 * 管线状态的建成行，并判源阶段有没有流输出。 */
struct panvk_d3d12_gfx_shader_info {
   uint32_t vertex_binary_size;
   uint32_t fragment_binary_size;
   uint32_t vertex_shared_size;
   uint32_t fragment_shared_size;
   uint32_t stream_output_items;
   /* 描述符集与推送常量的阶段掩码：顶点管线是 VK_SHADER_STAGE_ALL_GRAPHICS
    * （0x1f），网格管线另含任务与网格两位（0xdf）。前端把它交给绑定入口
    * （panvk_d3d12_internal_cmd_bind_heap_sets 与 _cmd_push_root）。 */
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
   bool fragment_early_fragment_tests_dropped;
   bool fragment_writes_memory;
};

/* 给片元着色器的 NIR 加深度范围测试的序言。
 *
 * 用途：图形编译入口在片元段的 NIR 译出之后、交给编译器之前调用，让像素着色器
 * 按当前深度丢弃界限外的样本（Vulkan 的 depthBoundsTestEnable 不开，D3D12 的
 * 深度范围测试这样模拟）。
 * 做法：序言加在入口块的第一条指令之前。
 *   1. 两个界限取自图形 sysval 的 depth_bounds（nir_load_push_constant，
 *      base 为 SYSVALS_PUSH_CONST_BASE），由绘制准备填。
 *   2. 当前深度经一个不带 InputAttachmentIndex 的深度输入附件变量读：单采样用
 *      SUBPASS，多重采样用 SUBPASS_MS 并按样本号 0～sample_count-1 各读一次。
 *      PanVK 的输入附件降低把没有下标的输入附件映射到深度附件（下标 0、
 *      FRAG_RESULT_DEPTH 的 LD_TILE）。
 *   3. 单采样：!(d < min || d > max) 为假时 demote。
 *   4. 多重采样：通过的样本位合成一个掩码；着色器本来就写覆盖掩码（SV_Coverage，
 *      FRAG_RESULT_SAMPLE_MASK）时与它相与，否则在程序末尾新写一份；掩码为 0 时
 *      demote。不通过的样本因此不写颜色、深度与模板，也不计入遮挡查询。
 *   5. 深度写打开而片元段声明了提前深度测试（[earlydepthstencil]）时，去掉
 *      nir->info.fs.early_fragment_tests：序言读的是本片元写之前的已存深度，提前
 *      测试会让深度写先发生。经 out_early_fragment_tests_dropped 交回是否去掉。
 * 返回：成功时 true，NIR 已改；要把覆盖掩码写成输出变量时无法创建变量、或覆盖掩码
 *       的写入不是一个字（超出本驱动报的 16 采样）时写一行原因、回 false：这时已经
 *       加的序言语句留在 NIR 里，由编译入口连同各段 NIR 一起释放，不交给编译器。
 *       调用条件：nir 是 MESA_SHADER_FRAGMENT 阶段、已过驱动的预处理
 *       （输出已搬到临时变量）；sample_count 是 1、2、4、8 或 16。
 * 线程：只改给出的 NIR。
 * 无参考：vkd3d-proton 与 DXVK 直接用 Vulkan 的 depthBounds，没有可照的模拟。 */
bool
panvk_d3d12_depth_bounds_apply(struct nir_shader *nir, unsigned sample_count,
                               bool depth_write_enable,
                               bool *out_early_fragment_tests_dropped);

/* 网格管线的像素段按图元取值的输入：位置号与掩码。前端从阶段链接的像素键里取出
 * 标成每图元的项交来（d3d12_shader_link 的结果），本入口在像素段的 NIR 上把这些
 * 输入标成 per_primitive（网格段把每图元输出写成平直的 varying，PanVK 的片元段
 * 按同一位置读普通输入，取值因此与规范的每图元输入相同）。 */
struct panvk_d3d12_gfx_primitive_input {
   uint32_t location;
   uint32_t mask;
};

/* 一次图形编译最多接受的每图元像素输入条数，与一个阶段的输入寄存器上限相同。 */
#define PANVK_D3D12_GFX_PRIMITIVE_INPUT_COUNT 32

/* 把顶点段与可选的任务段、网格段、外壳段、域段、几何段、片元段一起编译成 PanVK
 * 的着色器对象（Mali 二进制已上传到 GPU 内存），给出的各段在同一调用里链接。
 *
 * 用途：为 D3D12 前端的图形管线状态提供编译入口。
 * 两种管线：顶点管线给出顶点段，网格管线给出网格段，二者互斥。网格管线另有可选
 *       的任务段（放大段）与可选的片元段，不得有顶点、外壳、域、几何段，也不得带
 *       流输出（MeshShader.md 的管线状态一节）。任务段只在网格段给出时才接受。
 * 调用条件：逻辑设备已建好；device、binding_layouts、state、out_vertex_shader、
 *       out_hull_shader、out_domain_shader、out_geometry_shader、
 *       out_fragment_shader 与 out_info 非空（out_task_shader 与 out_mesh_shader
 *       可以为空：调用方不在乎这两段的对象时传空，本入口仍然编译），顶点管线另要
 *       vertex_spirv 与 vertex_entry_point 非空，网格管线另要 mesh_spirv 与
 *       mesh_entry_point 非空；binding_layouts 里的四个句柄都已建出；给出的每份
 *       码流都满足长度与魔数规则；state 的字段合法；外壳与域两段同时给出或同时
 *       为空，任务段、网格段、几何段与片元段各自的两项同时给出或同时为空；几何段
 *       给出时设备启用了 geometryShader，外壳与域两段给出时设备启用了
 *       tessellationShader，任务段给出时设备启用了 taskShader，网格段给出时设备
 *       启用了 meshShader；外壳与域两段给出时 state 的拓扑是
 *       VK_PRIMITIVE_TOPOLOGY_PATCH_LIST，两段都为空时不是它；网格管线的拓扑由
 *       网格段的输出决定，state 的拓扑不参与核对。
 * primitive_inputs 与 primitive_input_count 是网格管线的像素段按图元取值的输入
 *       （最多 32 项）：像素段的 NIR 里位置号与掩码都相符的输入标成 per_primitive。
 *       为空或项数为 0 时什么也不做（顶点管线的调用一律传空）。
 * xfb 是流输出表，可以为空：为空的表与项数为 0 的表都表示这条管线没有流输出，
 *       此时本入口的行为与没有这个参数时逐条相同。表非空时本入口在译成 NIR 之后、
 *       编译之前对最后一个光栅化前的阶段（有几何段时是几何段，有域段而没有几何段
 *       时是域段，否则是顶点段）调 panvk_d3d12_xfb_apply；失败时按参数不合法回
 *       VK_ERROR_INITIALIZATION_FAILED 并释放各段 NIR。域段直接带流输出也由本入口
 *       处理：调用方交表，本入口把表加在没有几何段的管线的域段上。
 * view_mask 是编译用的渲染通道视图掩码，0 表示单视图（调用逐条不变）：
 *       非 0 时写进编译状态的渲染通道状态，PanVK 按它做顶点段的按视图循环与视图号
 *       降低（panvk_vX_shader.c）；各段译成 NIR 时交同一份 spec_info（视图号表与
 *       视口表的特化常量由调用方按号填好）。
 * spec_info 是各段共用的特化信息，可以为空（空与没有这个参数时逐条相同）。
 * capture_ir 为真时给出的每一段都带
 *       VK_SHADER_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_MESA（各段多留一份
 *       反汇编，管线一节的 panvk_d3d12_internal_pipeline_describe 取回）；为假时
 *       不带。取值由调用方给，规则同计算入口的 capture_ir：桥按前端的反汇编快照传，
 *       本入口不读前端的任何状态。
 * view_mask 非 0 而内部逻辑设备没有启用 multiview、带几何段而物理设备不报
 *       multiviewGeometryShader、带外壳与域段而不报 multiviewTessellationShader、
 *       或顶点段写内存而设备没有启用 vertexPipelineStoresAndAtomics（PanVK 的
 *       多视图降低对这种着色器没有不断言的路径）时按能力拒绝，回
 *       VK_ERROR_FEATURE_NOT_PRESENT 并写原因（阶段名、字段与取值）。
 * 返回：成功时 VK_SUCCESS，经 out_vertex_shader 交出顶点段的着色器对象（网格管线
 *       为空）、有任务段时经 out_task_shader 交出的、有网格段时经 out_mesh_shader
 *       交出的、有外壳与域两段时经 out_hull_shader 与 out_domain_shader 交出的、
 *       有几何段时经 out_geometry_shader 交出的、有片元段时经
 *       out_fragment_shader 交出的、经 out_info 交出上面的摘要；缺席的
 *       阶段对应的输出交出空指针。任务段给出而设备没有启用 taskShader、网格段
 *       给出而设备没有启用 meshShader 时 VK_ERROR_FEATURE_NOT_PRESENT。只给外壳
 *       或只给域一段，或参数、状态不合法、
 *       流输出表与 NIR 对不上时 VK_ERROR_INITIALIZATION_FAILED；外壳与域两段
 *       给出而设备没有启用
 *       tessellationShader、几何段给出而设备没有启用 geometryShader、任一份码流
 *       声明了内部逻辑设备未启用的能力时 VK_ERROR_FEATURE_NOT_PRESENT；任一份
 *       SPIR-V 译成 NIR 失败时 VK_ERROR_UNKNOWN；编译或链接失败时返回编译器的
 *       VkResult。失败时 PanVK 一侧已写一行原因（对象、字段与取值），五个对象
 *       都没有交出去。
 * 所有权：成功之后给出的各段归调用方，用
 *       panvk_d3d12_internal_gfx_shader_destroy 一起销毁；码流、四套布局与流输出表
 *       只读，返回之后调用方即可释放码流。 */
VkResult
panvk_d3d12_internal_gfx_shader_compile(
   struct panvk_device *device,
   const void *vertex_spirv, size_t vertex_spirv_size,
   const char *vertex_entry_point,
   const void *task_spirv, size_t task_spirv_size,
   const char *task_entry_point,
   const void *mesh_spirv, size_t mesh_spirv_size,
   const char *mesh_entry_point,
   const void *hull_spirv, size_t hull_spirv_size,
   const char *hull_entry_point,
   const void *domain_spirv, size_t domain_spirv_size,
   const char *domain_entry_point,
   const void *geometry_spirv, size_t geometry_spirv_size,
   const char *geometry_entry_point,
   const void *fragment_spirv, size_t fragment_spirv_size,
   const char *fragment_entry_point,
   const struct panvk_d3d12_binding_layouts *binding_layouts,
   uint32_t push_constant_size, const struct panvk_d3d12_gfx_state *state,
   const struct panvk_d3d12_xfb_plan *xfb, uint32_t view_mask,
   const struct panvk_d3d12_gfx_primitive_input *primitive_inputs,
   uint32_t primitive_input_count,
   const VkSpecializationInfo *spec_info, bool capture_ir,
   struct panvk_shader **out_vertex_shader,
   struct panvk_shader **out_task_shader,
   struct panvk_shader **out_mesh_shader,
   struct panvk_shader **out_hull_shader,
   struct panvk_shader **out_domain_shader,
   struct panvk_shader **out_geometry_shader,
   struct panvk_shader **out_fragment_shader,
   struct panvk_d3d12_gfx_shader_info *out_info);

/* 销毁图形编译入口建出来的各段着色器对象。
 *
 * 用途：释放各段着色器对象连同它们占的 GPU 内存。
 * 调用条件：device 为空时什么也不做；各段着色器不再被任何提交引用。任务、网格、
 *       外壳、域、几何与片元段可以为空（没有该阶段时传空指针），顶点与网格两段
 *       同时为空时也仍然处理。各段必须在拆逻辑设备之前收回。
 * 所有权：销毁之后各段着色器对象不再可用；本入口按片元、几何、域、外壳、网格、
 *       任务、顶点的次序收回。各段互不引用，次序不影响结果。 */
void
panvk_d3d12_internal_gfx_shader_destroy(struct panvk_device *device,
                                        struct panvk_shader *vertex_shader,
                                        struct panvk_shader *task_shader,
                                        struct panvk_shader *mesh_shader,
                                        struct panvk_shader *hull_shader,
                                        struct panvk_shader *domain_shader,
                                        struct panvk_shader *geometry_shader,
                                        struct panvk_shader *fragment_shader);

/* ==========================================================================
 * 管线一节（管线状态的着色器注释；文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）
 *
 * 下面三个结构是 PanVK 一侧自有的段表与 sink，与 D3D12 前端
 * d3d12_shader_comment.h 的 struct d3d12_shader_comment_stage / _pipeline / _sink
 * 逐项同名同型（sink 三个回调的签名一字不差）。两侧不共用头文件：前端看不到本头，
 * 本头也不包含前端的头。桥（d3d12_device_panvk.c 的 d3d12_panvk_pipeline_describe）
 * 把前端的段表逐字段换算成这里的结构，sink 的 context 与三个回调直接赋值，类型
 * 不符时编译失败，起核对作用。只用标准 C 类型：本头也进 PanVK 核心与 Linux 来宾档。
 * ========================================================================== */

/* 一段：段名（vertex、hull、domain、geometry、fragment 或 compute）、这一段的散列
 * 与 PanVK 着色器对象（不透明指针，按 struct panvk_shader 读）。 */
struct panvk_d3d12_comment_stage {
   const char *name;
   uint64_t hash;
   void *shader;
};

/* 一条管线状态的段表：stage_count 不小于 1，stages 非空。 */
struct panvk_d3d12_comment_pipeline {
   unsigned stage_count;
   const struct panvk_d3d12_comment_stage *stages;
};

/* 交回文本的三个回调，context 是调用方的缓冲。stage 写一段的开头（段名与散列），
 * stat 写一项统计（名与值），assembly 写一段的反汇编：text 为 NULL 表示这一段
 * 没留反汇编，非空时以 '\n' 分行。每个 stage 之后调用一次 assembly。 */
struct panvk_d3d12_comment_sink {
   void *context;
   void (*stage)(void *context, const char *name, uint64_t hash);
   void (*stat)(void *context, const char *name, const char *value);
   void (*assembly)(void *context, const char *text);
};

/* 取一条管线状态各段的统计与反汇编，交给前端的着色器注释。
 *
 * 用途：pfnRetrieveShaderComment 的文本里每段的统计与反汇编由这里回答。
 * 调用条件：逻辑设备已建好；device、pipeline 与 sink 非空，pipeline 指向调用方在
 *       栈上建的段表（上面的 struct panvk_d3d12_comment_pipeline：段名、各段散列与
 *       PanVK 着色器对象，由桥从前端 d3d12_shader_comment.h 的同形结构换算而来），
 *       段数不小于 1，sink 的三个回调非空。各段的
 *       shader 是 panvk_d3d12_internal_shader_compile 或
 *       panvk_d3d12_internal_gfx_shader_compile 交出的对象。
 * 做法：逐段经着色器对象的 vk_shader_ops 取可执行文件统计（第 0 个可执行文件）
 *       与内部表示里的 "Assembly" 一项，按 sink 的接口交回；反汇编只在编译时
 *       capture_ir 为真（带了 VK_SHADER_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_MESA）
 *       时才有（那时 panvk_vX_shader.c 生成 asm_str），没有时 assembly 传 NULL。
 *       统计值按 VkPipelineExecutableStatisticKHR 的格式换成文本（布尔写 0/1，
 *       整数原值，浮点按 %g）。
 * 返回：全部段都取到 VK_SUCCESS；参数为空、某一段的着色器对象为空、取可执行文件
 *       统计或内部表示失败 VK_ERROR_INITIALIZATION_FAILED 并写一行原因（对象、
 *       段名与取值）；分配数组失败 VK_ERROR_OUT_OF_HOST_MEMORY。
 * 所有权：pipeline 与它指向的段表、sink 只在本次调用期间读取；本入口不分配前端
 *       的内存，只临时分配统计与内部表示的数组，返回前释放。
 * 实现：panvk_d3d12_shader.c。 */
VkResult
panvk_d3d12_internal_pipeline_describe(
   struct panvk_device *device,
   const struct panvk_d3d12_comment_pipeline *pipeline,
   struct panvk_d3d12_comment_sink *sink);

#endif /* PANVK_D3D12_API_SHADER_H */
