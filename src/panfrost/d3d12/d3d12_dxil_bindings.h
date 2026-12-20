/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 翻译库的资源绑定到根签名的纯函数（模块文档 rk3588gpu-win/docs/d3d12/shaders/
 * resource-lowering/ 与 rk3588gpu-win/docs/d3d12/gfx-shaders/gfx-lowering/，映射表
 * 见两个目录 design.md 的"映射表"）。
 *
 * 输入是根签名（经 d3d12_root_signature.h 的查询函数读取）与翻译库交给重映射
 * 回调的一项资源：阶段、种类、类别、空间、寄存器、范围大小、对齐、有无计数器。
 * 输出是翻译库的绑定：类别 CBV 走 dxil_spv_cbv_vulkan_binding，SRV 与 UAV 走
 * 各自的 buffer_binding，采样器走 sampler。头文件内 static inline，不分配内存，
 * 不写日志；拒绝时把原因写进 out->reason，对象是 resource，并写出类别、种类、
 * 空间、寄存器等字段与取值。调用方负责把原因写进日志。
 *
 * 规则（三条来源：任务约定的绑定约定、翻译库的推常量块、D3D12 的根签名）：
 * - 可见性：计算阶段不看根参数的 ShaderVisibility，全部参数与静态采样器按 ALL
 *   参与匹配（D3D12 对计算管线忽略可见性）；图形各阶段只匹配可见性为 ALL 或
 *   与本阶段对应的根参数与静态采样器。翻译库阶段到 DDI 可见性的对照是
 *   d3d12_dxil_bindings_stage_visibility，匹配判定是
 *   d3d12_dxil_bindings_visibility_matches。同一空间与寄存器在两个阶段各有一个
 *   根参数时，各阶段命中自己的那一个；可见性不符导致没有根参数覆盖时，原因
 *   写出阶段与命中参数的可见性。
 * - 根常量：类别 CBV、空间与寄存器同该根常量时，映射到推常量。offset_in_words
 *   是该根常量的第一个字（d3d12_root_signature_root_constant_word 的返回值，
 *   已扣除根描述符段）。
 * - 根描述符：类别与根参数类型相符、空间与寄存器相同时，映射成缓冲设备地址，
 *   root_constant_index 是第几个根描述符（d3d12_root_signature_root_descriptor_index
 *   的返回值）。缓冲类照此映射；纹理不能落在根常量与根描述符上，命中时写原因
 *   拒绝。
 * - 描述符表：某个范围的寄存器区间覆盖该项时，映射到着色器可见堆：
 *   bindless.use_heap 为真，root_constant_index 是表偏移所在的根常量字，
 *   heap_root_offset 是"范围在表内的起点 +（寄存器号 − 范围的起始寄存器）"。
 *   缓冲类在第 0 套 0 号绑定，类别 CBV 用 UBO，原始与结构化缓冲用 SSBO，类型化
 *   缓冲用 texel 缓冲；纹理（含反馈纹理）也在第 0 套 0 号绑定，descriptor_type
 *   留 IDENTITY，不填辅助数组的两个绑定；表内采样器在第 1 套 0 号绑定。
 * - 静态采样器：先于描述符表匹配，映射到第 3 套，绑定号是它在根签名里的序号，
 *   use_heap 为假。
 * - 动态资源（着色器模型 6.6 的 ResourceDescriptorHeap 与 SamplerDescriptorHeap）：
 *   翻译库交来的空间、寄存器与范围大小三项都是 UINT32_MAX。命中时不进入根参数的
 *   匹配，直接映射到堆本身：CBV、SRV 与 UAV 在第 0 套 0 号绑定，采样器在第 1 套
 *   0 号绑定，堆内偏移为 0、root_constant_index 为 UINT32_MAX（堆里的下标由着色器
 *   算出，没有常量偏移可加）。根签名必须带对应的直接索引标志（视图类 0x400、
 *   采样器 0x800），缺标志时拒绝并写出要求的标志名与根签名的 Flags。
 * - 反馈纹理（FEEDBACK_TEXTURE_2D 与 _2D_ARRAY）与其它 UAV 纹理同一套：按类别
 *   UAV 的纹理走描述符表，不能落在根常量与根描述符上，没有表覆盖时同样写原因
 *   拒绝。
 *
 * 描述符表里的 SRV 与 UAV 还给出辅助数组的绑定：offset_binding 一律是第 2 套
 * 0 号绑定，UAV 带计数器时 counter_binding 也是同一处。辅助数组与第 0 套的堆
 * 同下标，每个下标 32 字节：0～7 字节是原始缓冲的偏移与大小（两个 32 位），
 * 8～15 字节是类型化缓冲视图的元素偏移与元素个数（两个 32 位），16～23 字节是
 * UAV 计数器的 64 位地址（加速结构 SRV 的 64 位地址写在同一格：加速结构 SRV
 * 没有计数器，见下面的映射规则），24～31 字节保留。偏移绑定是一个普通 SSBO：
 * bindless.use_heap 为假，堆内偏移与根常量字为 0，翻译库按资源自己的堆下标取
 * 其中一项。计数器绑定在堆里：use_heap 为真，堆内偏移与根常量字与 buffer 绑定
 * 相同，类型留 IDENTITY，翻译库打开 PHYSICAL_STORAGE_BUFFER 时按
 * PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING 从 16～23 字节处取计数器地址。根描述符
 * 没有计数器槽，带计数器的根描述符写原因拒绝。
 *
 * 加速结构（种类 RT_ACCELERATION_STRUCTURE，只有类别 SRV）：表内一项的 buffer
 * 绑定不是第 0 套的堆，而是第 2 套 0 号的辅助数组本身（descriptor_type 为 SSBO、
 * use_heap 为真）：描述符堆里加速结构 SRV 的硬件描述符是空描述符，64 位地址在
 * 辅助数组里，翻译库把这一项建成 RTASHeap 存储缓冲（uvec2 的运行时数组），按
 * PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING 从堆下标的 16～23 字节处读出地址再换
 * 成加速结构 [参考: ext-src\dxil-spirv\dxil_converter.cpp:506-518]、
 * [参考: ext-src\dxil-spirv\opcodes\dxil\dxil_resources.cpp:1330-1370]；
 * 与 vkd3d-proton 写辅助缓冲里裸地址的做法相同 [参考: ext-src\
 * vkd3d-proton\libs\vkd3d\resource.c:6690-6720]。根描述符一项是缓冲设备地址
 * [参考: ext-src\dxil-spirv\dxil_converter.cpp:1443-1470]。
 * 加速结构落在 UAV 或 CBV 上（种类与类别不符）拒绝；动态资源（着色器模型 6.6）
 * 的加速结构不支持，同样按种类拒绝。
 *
 * 局部根签名到着色器记录的计划（文件末一节）：局部根签名的根常量、根描述符与
 * 描述符表不落在推常量上，而是落在着色器记录里，由应用按参数次序录进着色器表。
 * 驱动一侧要做的只是按同一次序把参数交给翻译库，让它生成读记录的 SPIR-V。
 * 翻译库的调用次序照 vkd3d-proton [参考: ext-src\
 * vkd3d-proton\libs\vkd3d-shader\dxil.c:1856-1997]，调用清单见翻译库的 C
 * 接口 [参考: ext-src\dxil-spirv\dxil_spirv_c.h:1052-1077]，
 * 记录的字节布局见 D3D12 规范 [参考: ext-src\DirectX-Specs\
 * d3d\Raytracing.md:1106-1120] 与翻译库的算法 [参考:
 * ext-src\dxil-spirv\dxil_converter.cpp:3052-3125]。
 *
 * 文档：D12-DXIL-LOWER、D12-GSH-LOWER
 */

#ifndef D3D12_DXIL_BINDINGS_H
#define D3D12_DXIL_BINDINGS_H

#include "d3d12_root_signature.h"

#include "dxil_spirv_c.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 原因串上限。调用方读取 out->reason，不另行分配。 */
#define D3D12_DXIL_BINDING_REASON_MAX 512

/* 范围大小与无界标记：翻译库用 UINT32_MAX 表示着色器里的无界数组。根签名里的
 * 无界范围用 D3D12_RSIG_APPEND（同值，见 d3d12_root_signature.h）。 */
#define D3D12_DXIL_BINDING_RANGE_UNBOUNDED 0xFFFFFFFFu

/* 动态资源的堆项标记：翻译库对 ResourceDescriptorHeap 与 SamplerDescriptorHeap
 * 交来的资源把空间、寄存器与范围大小三项都填 UINT32_MAX（与无界范围同值）。 */
#define D3D12_DXIL_BINDING_HEAP_INDEX 0xFFFFFFFFu

/* 辅助数组的字节位置、四套套号、两个堆的上限与硬件描述符字节数在
 * d3d12_bind_layout.h。本文件包含它。 */
#include "d3d12_bind_layout.h"

/* 资源落在根签名的哪一段。测试与日志用；映射失败时为 NONE。 */
enum d3d12_dxil_binding_place {
   D3D12_DXIL_BINDING_PLACE_NONE = 0,
   D3D12_DXIL_BINDING_PLACE_ROOT_CONSTANTS = 1,
   D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR = 2,
   D3D12_DXIL_BINDING_PLACE_TABLE = 3,
   D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER = 4,
   /* 动态资源：不落在任何根参数上，直接取堆本身。 */
   D3D12_DXIL_BINDING_PLACE_GLOBAL_HEAP = 5,
};

/* 翻译库交来的一项资源。字段与 dxil_spv_d3d_binding 同名同义，另加类别与
 * 有无计数器；类别取 dxil_spv_resource_class，种类取 dxil_spv_resource_kind。
 * 计数器只有 UAV 用，其余类别为 0。 */
struct d3d12_dxil_binding_input {
   dxil_spv_shader_stage stage;
   dxil_spv_resource_class resource_class;
   dxil_spv_resource_kind kind;
   unsigned register_space;
   unsigned register_index;
   unsigned range_size;
   unsigned alignment;
   int has_counter;
};

/* 映射结果。三类各有一份，由调用方按类别取用；采样器的绑定单独一份；用不到
 * 的成员为零（set、binding 与 bindless.use_heap 都为零表示"没有绑定"，不是
 * 第 0 套 0 号绑定）。 */
struct d3d12_dxil_binding_output {
   dxil_spv_cbv_vulkan_binding cbv;
   dxil_spv_srv_vulkan_binding srv;
   dxil_spv_uav_vulkan_binding uav;
   /* 采样器的绑定：表内采样器在第 1 套 0 号绑定的堆，静态采样器在第 3 套、
    * 绑定号是它在根签名里的序号。翻译库的采样器回调取这一份。 */
   dxil_spv_vulkan_binding sampler;
   /* 原样带回的输入标志，供调用方在后续步骤填 counter_binding。 */
   int has_counter;
   /* 命中的位置：段的种类、第几个根参数、表里的第几个范围（非表时为 0）。 */
   enum d3d12_dxil_binding_place place;
   unsigned root_parameter;
   unsigned range;
   char reason_text[D3D12_DXIL_BINDING_REASON_MAX];
   const char *reason;
};

static inline const char *
d3d12_dxil_bindings_fail(struct d3d12_dxil_binding_output *out,
                         const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason_text, sizeof(out->reason_text), fmt, ap);
   va_end(ap);
   out->reason_text[sizeof(out->reason_text) - 1] = '\0';
   out->reason = out->reason_text;
   return out->reason;
}

/* 类别的日志名，与 dxil_spv_resource_class 的枚举名相同。 */
static inline const char *
d3d12_dxil_bindings_class_name(unsigned resource_class)
{
   switch (resource_class) {
   case DXIL_SPV_RESOURCE_CLASS_SRV:
      return "SRV";
   case DXIL_SPV_RESOURCE_CLASS_UAV:
      return "UAV";
   case DXIL_SPV_RESOURCE_CLASS_CBV:
      return "CBV";
   case DXIL_SPV_RESOURCE_CLASS_SAMPLER:
      return "SAMPLER";
   default:
      return "UNKNOWN";
   }
}

/* 种类的日志名，与 dxil_spv_resource_kind 的枚举名相同。 */
static inline const char *
d3d12_dxil_bindings_kind_name(unsigned kind)
{
   static const char *const names[] = {
      "INVALID",
      "TEXTURE_1D",
      "TEXTURE_2D",
      "TEXTURE_2DMS",
      "TEXTURE_3D",
      "TEXTURE_CUBE",
      "TEXTURE_1D_ARRAY",
      "TEXTURE_2D_ARRAY",
      "TEXTURE_2D_MS_ARRAY",
      "TEXTURE_CUBE_ARRAY",
      "TYPED_BUFFER",
      "RAW_BUFFER",
      "STRUCTURED_BUFFER",
      "CONSTANT_BUFFER",
      "SAMPLER",
      "TBUFFER",
      "RT_ACCELERATION_STRUCTURE",
      "FEEDBACK_TEXTURE_2D",
      "FEEDBACK_TEXTURE_2D_ARRAY",
   };

   if (kind >= sizeof(names) / sizeof(names[0]))
      return "UNKNOWN";
   return names[kind];
}

/* 阶段的日志名，与 dxil_spv_shader_stage 的枚举名相同。 */
static inline const char *
d3d12_dxil_bindings_stage_name(unsigned stage)
{
   static const char *const names[] = {
      "UNKNOWN", "VERTEX", "HULL", "DOMAIN", "GEOMETRY", "PIXEL", "COMPUTE",
      "INTERSECTION", "CLOSEST_HIT", "MISS", "ANY_HIT", "RAY_GENERATION",
      "CALLABLE", "AMPLIFICATION", "MESH",
   };

   if (stage >= sizeof(names) / sizeof(names[0]))
      return "UNKNOWN";
   return names[stage];
}

/* 可见性的日志名，与 D3D12DDI_SHADER_VISIBILITY 的枚举名相同。 */
static inline const char *
d3d12_dxil_bindings_visibility_name(unsigned visibility)
{
   static const char *const names[] = {
      "ALL", "VERTEX", "HULL", "DOMAIN", "GEOMETRY", "PIXEL",
      "AMPLIFICATION", "MESH",
   };

   if (visibility >= sizeof(names) / sizeof(names[0]))
      return "UNKNOWN";
   return names[visibility];
}

/* 翻译库阶段对应的 DDI 可见性（d3d12umddi.h 的 D3D12DDI_SHADER_VISIBILITY）：
 * 顶点 1、外壳 2、域 3、几何 4、像素 5、放大 6、网格 7。计算阶段返回 ALL：
 * D3D12 对计算管线忽略根参数的可见性。UNKNOWN 与射线追踪各阶段没有对应的
 * 可见性，也返回 ALL——它们只匹配可见性为 ALL 的根参数与静态采样器。 */
static inline D3D12DDI_SHADER_VISIBILITY
d3d12_dxil_bindings_stage_visibility(dxil_spv_shader_stage stage)
{
   switch (stage) {
   case DXIL_SPV_STAGE_VERTEX:
      return D3D12DDI_SHADER_VISIBILITY_VERTEX;
   case DXIL_SPV_STAGE_HULL:
      return D3D12DDI_SHADER_VISIBILITY_HULL;
   case DXIL_SPV_STAGE_DOMAIN:
      return D3D12DDI_SHADER_VISIBILITY_DOMAIN;
   case DXIL_SPV_STAGE_GEOMETRY:
      return D3D12DDI_SHADER_VISIBILITY_GEOMETRY;
   case DXIL_SPV_STAGE_PIXEL:
      return D3D12DDI_SHADER_VISIBILITY_PIXEL;
   case DXIL_SPV_STAGE_AMPLIFICATION:
      return D3D12DDI_SHADER_VISIBILITY_AMPLIFICATION;
   case DXIL_SPV_STAGE_MESH:
      return D3D12DDI_SHADER_VISIBILITY_MESH;
   default:
      return D3D12DDI_SHADER_VISIBILITY_ALL;
   }
}

/* 根参数或静态采样器的可见性对本阶段是否可见：ALL 对全部阶段可见；计算阶段
 * 不过滤（D3D12 对计算管线忽略可见性，全部参数与静态采样器参与匹配）；其余
 * 阶段只看得见与本阶段对应的可见性。 */
static inline int
d3d12_dxil_bindings_visibility_matches(dxil_spv_shader_stage stage,
                                       D3D12DDI_SHADER_VISIBILITY visibility)
{
   if (stage == DXIL_SPV_STAGE_COMPUTE)
      return 1;
   if (visibility == D3D12DDI_SHADER_VISIBILITY_ALL)
      return 1;
   return (unsigned)visibility ==
          (unsigned)d3d12_dxil_bindings_stage_visibility(stage);
}

/* 种类是不是纹理（含反馈纹理）。光线追踪加速结构不算纹理，类别 SRV 时由
 * 映射规则单独处理，其余类别按种类与类别不符拒绝。 */
static inline int
d3d12_dxil_bindings_kind_is_texture(unsigned kind)
{
   switch (kind) {
   case DXIL_SPV_RESOURCE_KIND_TEXTURE_1D:
   case DXIL_SPV_RESOURCE_KIND_TEXTURE_2D:
   case DXIL_SPV_RESOURCE_KIND_TEXTURE_2DMS:
   case DXIL_SPV_RESOURCE_KIND_TEXTURE_3D:
   case DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE:
   case DXIL_SPV_RESOURCE_KIND_TEXTURE_1D_ARRAY:
   case DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_ARRAY:
   case DXIL_SPV_RESOURCE_KIND_TEXTURE_2D_MS_ARRAY:
   case DXIL_SPV_RESOURCE_KIND_TEXTURE_CUBE_ARRAY:
   case DXIL_SPV_RESOURCE_KIND_FEEDBACK_TEXTURE_2D:
   case DXIL_SPV_RESOURCE_KIND_FEEDBACK_TEXTURE_2D_ARRAY:
      return 1;
   default:
      return 0;
   }
}

/* 种类是不是本函数映射的缓冲：原始、结构化、类型化（含 TBUFFER）。类别 CBV
 * 只出现在 CONSTANT_BUFFER 上，不在这里判断。 */
static inline int
d3d12_dxil_bindings_kind_is_buffer(unsigned kind)
{
   switch (kind) {
   case DXIL_SPV_RESOURCE_KIND_RAW_BUFFER:
   case DXIL_SPV_RESOURCE_KIND_STRUCTURED_BUFFER:
   case DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER:
   case DXIL_SPV_RESOURCE_KIND_TBUFFER:
      return 1;
   default:
      return 0;
   }
}

/* 堆里一项的描述符类型：CBV 用 UBO，原始与结构化缓冲用 SSBO，类型化缓冲用
 * texel 缓冲。调用前已排除其他种类与类别。 */
static inline dxil_spv_vulkan_descriptor_type
d3d12_dxil_bindings_heap_descriptor_type(unsigned resource_class, unsigned kind)
{
   if (resource_class == DXIL_SPV_RESOURCE_CLASS_CBV)
      return DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_UBO;
   if (kind == DXIL_SPV_RESOURCE_KIND_TYPED_BUFFER ||
       kind == DXIL_SPV_RESOURCE_KIND_TBUFFER)
      return DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_TEXEL_BUFFER;
   return DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
}

/* 动态资源的堆项：翻译库对 ResourceDescriptorHeap 与 SamplerDescriptorHeap 交来的
 * 资源把空间、寄存器与范围大小三项都填 UINT32_MAX。三项同时命中时这项资源取自堆
 * 本身，根签名里没有对应的寄存器可匹配。 */
static inline int
d3d12_dxil_bindings_is_global_heap(const struct d3d12_dxil_binding_input *in)
{
   return in->register_space == D3D12_DXIL_BINDING_HEAP_INDEX &&
          in->register_index == D3D12_DXIL_BINDING_HEAP_INDEX &&
          in->range_size == D3D12_DXIL_BINDING_HEAP_INDEX;
}

/* 类别对应的根描述符类型。非三类资源返回 DESCRIPTOR_TABLE，调用方不会用到。 */
static inline D3D12DDI_ROOT_PARAMETER_TYPE
d3d12_dxil_bindings_root_descriptor_type(unsigned resource_class)
{
   switch (resource_class) {
   case DXIL_SPV_RESOURCE_CLASS_CBV:
      return D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   case DXIL_SPV_RESOURCE_CLASS_SRV:
      return D3D12DDI_ROOT_PARAMETER_TYPE_SRV;
   case DXIL_SPV_RESOURCE_CLASS_UAV:
      return D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   default:
      return D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   }
}

/* 范围类型的日志名，与 D3D12DDI_DESCRIPTOR_RANGE_TYPE 的枚举名相同。 */
static inline const char *
d3d12_dxil_bindings_range_type_name(unsigned range_type)
{
   switch (range_type) {
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV:
      return "SRV";
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV:
      return "UAV";
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV:
      return "CBV";
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER:
      return "SAMPLER";
   default:
      return "UNKNOWN";
   }
}

/* 类别对应的范围类型。非三类资源返回 SAMPLER，调用方不会用到。 */
static inline D3D12DDI_DESCRIPTOR_RANGE_TYPE
d3d12_dxil_bindings_range_type(unsigned resource_class)
{
   switch (resource_class) {
   case DXIL_SPV_RESOURCE_CLASS_SRV:
      return D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV;
   case DXIL_SPV_RESOURCE_CLASS_UAV:
      return D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV;
   case DXIL_SPV_RESOURCE_CLASS_CBV:
      return D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV;
   default:
      return D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER;
   }
}

/* 按类别取输出的 buffer 绑定（CBV 取 uniform_binding，SRV、UAV 取各自的
 * buffer_binding）。 */
static inline dxil_spv_vulkan_binding *
d3d12_dxil_bindings_buffer(struct d3d12_dxil_binding_output *out,
                           unsigned resource_class)
{
   switch (resource_class) {
   case DXIL_SPV_RESOURCE_CLASS_CBV:
      return &out->cbv.vulkan.uniform_binding;
   case DXIL_SPV_RESOURCE_CLASS_SRV:
      return &out->srv.buffer_binding;
   case DXIL_SPV_RESOURCE_CLASS_UAV:
      return &out->uav.buffer_binding;
   default:
      return NULL;
   }
}

/* 填偏移数组的绑定：第 2 套 0 号的一个普通 SSBO，不是堆里的描述符。翻译库只读
 * 它的 set 与 binding，按资源自己的堆下标（按 buffer 绑定计算）取其中一项；
 * 翻译库交来的对齐不是 SSBO_ALIGNMENT 的倍数时（步长不是 4 的倍数的结构化
 * 缓冲，例如元素为 half 的；原始缓冲的对齐恒为 16），翻译库要求它的
 * bindless.use_heap 为假，否则报 "SSBO offset buffer must be a bindless buffer."
 * （dxil-spirv 的 dxil_converter.cpp，get_ssbo_offset_buffer_id）。因此 use_heap
 * 为假，堆内偏移与根常量字留 0，与 vkd3d-proton 只填 set 与 binding 的做法相同
 * （libs/vkd3d-shader/dxil.c 的 SRV 与 UAV 重映射回调）。 */
static inline void
d3d12_dxil_bindings_fill_offset(dxil_spv_vulkan_binding *aux)
{
   memset(aux, 0, sizeof(*aux));
   aux->set = D3D12_DXIL_BINDING_AUX_SET;
   aux->binding = D3D12_DXIL_BINDING_AUX_BINDING;
   aux->bindless.use_heap = DXIL_SPV_FALSE;
   aux->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
}

/* 填 UAV 计数器的绑定：buffer 绑定在堆里时，翻译库要求计数器绑定也在堆里
 * （use_heap 为真），并用它自己的堆内偏移与根常量字算下标（dxil-spirv 的
 * dxil_converter.cpp，UAV 一支的 "If base UAV uses bindless heap, UAV counter
 * must also do so."）。辅助数组与堆的下标一一对应，两项取 buffer 绑定的同一份。
 * 计数器那一段存的是 64 位 GPU 地址，类型留 IDENTITY，翻译库据此按物理地址读
 * 它；填成 SSBO 会被当成一个只有一个计数器的存储缓冲描述符。 */
static inline void
d3d12_dxil_bindings_fill_counter(dxil_spv_vulkan_binding *aux,
                                 const dxil_spv_vulkan_binding *buffer)
{
   memset(aux, 0, sizeof(*aux));
   aux->set = D3D12_DXIL_BINDING_AUX_SET;
   aux->binding = D3D12_DXIL_BINDING_AUX_BINDING;
   aux->root_constant_index = buffer->root_constant_index;
   aux->bindless.heap_root_offset = buffer->bindless.heap_root_offset;
   aux->bindless.use_heap = DXIL_SPV_TRUE;
   aux->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
}

/* 从 ResourceDescriptorHeap 与 SamplerDescriptorHeap 取的资源：映射到堆本身。
 * 根签名必须带对应的直接索引标志（0x400 视图类、0x800 采样器，取值见 WDK 头的
 * D3D12DDI_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED 与
 * _SAMPLER_HEAP_DIRECTLY_INDEXED）；缺标志时拒绝，原因写出类别、种类、三项取值、
 * 要求的标志名与根签名的 Flags。堆内偏移为 0、root_constant_index 为 UINT32_MAX：
 * 堆里的下标由着色器自己算出，没有常量偏移可加（翻译库对 root_constant_index 为
 * UINT32_MAX 的一项不加推常量）。缓冲的描述符类型与表内一项相同，纹理留 IDENTITY
 * 且不填辅助数组（与表内纹理一致，反馈纹理也在其中）。类别与种类的拒绝沿用映射
 * 函数的原有原因串。 */
static inline const char *
d3d12_dxil_bindings_map_heap(const struct d3d12_root_signature *rs,
                             const struct d3d12_dxil_binding_input *in,
                             struct d3d12_dxil_binding_output *out)
{
   struct d3d12_root_signature_layout layout;
   dxil_spv_vulkan_binding *buffer;
   unsigned resource_class = (unsigned)in->resource_class;
   unsigned kind = (unsigned)in->kind;
   unsigned space = in->register_space;
   unsigned reg = in->register_index;
   unsigned indexed;
   unsigned required;
   const char *flag_name;
   const char *heap_name;
   int is_sampler = resource_class == DXIL_SPV_RESOURCE_CLASS_SAMPLER ||
                    kind == DXIL_SPV_RESOURCE_KIND_SAMPLER;

   if (is_sampler) {
      required = D3D12_RSIG_HEAP_INDEXED_SAMPLERS;
      flag_name = "SAMPLER_HEAP_DIRECTLY_INDEXED";
      heap_name = "SamplerDescriptorHeap";
   } else {
      required = D3D12_RSIG_HEAP_INDEXED_VIEWS;
      flag_name = "CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED";
      heap_name = "ResourceDescriptorHeap";
      if (resource_class == DXIL_SPV_RESOURCE_CLASS_CBV) {
         if (kind != DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER) {
            return d3d12_dxil_bindings_fail(
               out, "resource: class=CBV, kind=%u (%s), space=%u, register=%u; "
                    "a CBV is not a constant buffer",
               kind, d3d12_dxil_bindings_kind_name(kind), space, reg);
         }
      } else if (resource_class != DXIL_SPV_RESOURCE_CLASS_SRV &&
                 resource_class != DXIL_SPV_RESOURCE_CLASS_UAV) {
         return d3d12_dxil_bindings_fail(
            out, "resource: class=%u, kind=%u (%s), space=%u, register=%u; the "
                 "class is not SRV, UAV or CBV",
            resource_class, kind, d3d12_dxil_bindings_kind_name(kind), space,
            reg);
      } else if (!d3d12_dxil_bindings_kind_is_buffer(kind) &&
                 !d3d12_dxil_bindings_kind_is_texture(kind)) {
         return d3d12_dxil_bindings_fail(
            out, "resource: class=%s, kind=%u (%s), space=%u, register=%u; the "
                 "kind is not a buffer",
            d3d12_dxil_bindings_class_name(resource_class), kind,
            d3d12_dxil_bindings_kind_name(kind), space, reg);
      }
   }

   indexed = d3d12_root_signature_heap_indexing(rs);
   if ((indexed & required) == 0) {
      d3d12_root_signature_get_layout(rs, &layout);
      return d3d12_dxil_bindings_fail(
         out, "resource class=%s kind=%u (%s) register_space=0xffffffff "
              "register=0xffffffff range=0xffffffff comes from %s, the root "
              "signature Flags=0x%08x lack %s",
         d3d12_dxil_bindings_class_name(resource_class), kind,
         d3d12_dxil_bindings_kind_name(kind), heap_name, (unsigned)layout.flags,
         flag_name);
   }

   out->place = D3D12_DXIL_BINDING_PLACE_GLOBAL_HEAP;
   if (is_sampler) {
      out->sampler.set = D3D12_BIND_SET_SAMPLER;
      out->sampler.binding = 0;
      out->sampler.bindless.use_heap = DXIL_SPV_TRUE;
      out->sampler.bindless.heap_root_offset = 0;
      out->sampler.root_constant_index = D3D12_DXIL_BINDING_HEAP_INDEX;
      return NULL;
   }

   buffer = d3d12_dxil_bindings_buffer(out, resource_class);
   if (buffer == NULL) {
      return d3d12_dxil_bindings_fail(
         out, "resource: class=%u, kind=%u (%s), space=%u, register=%u; no "
              "output binding for the class",
         resource_class, kind, d3d12_dxil_bindings_kind_name(kind), space, reg);
   }
   buffer->set = D3D12_BIND_SET_CBV_SRV_UAV;
   buffer->binding = 0;
   buffer->bindless.use_heap = DXIL_SPV_TRUE;
   buffer->bindless.heap_root_offset = 0;
   buffer->root_constant_index = D3D12_DXIL_BINDING_HEAP_INDEX;
   if (d3d12_dxil_bindings_kind_is_texture(kind)) {
      buffer->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
      return NULL;
   }
   buffer->descriptor_type =
      d3d12_dxil_bindings_heap_descriptor_type(resource_class, kind);
   /* 辅助数组与堆同下标：SRV 与 UAV 都填偏移绑定，UAV 带计数器时再填计数器
    * 绑定（与表内一项相同）。 */
   if (resource_class == DXIL_SPV_RESOURCE_CLASS_SRV) {
      d3d12_dxil_bindings_fill_offset(&out->srv.offset_binding);
   } else if (resource_class == DXIL_SPV_RESOURCE_CLASS_UAV) {
      d3d12_dxil_bindings_fill_offset(&out->uav.offset_binding);
      if (out->has_counter)
         d3d12_dxil_bindings_fill_counter(&out->uav.counter_binding, buffer);
   }
   return NULL;
}

/* 静态采样器的匹配结果：命中时 index 是它的下标；没有命中但有空间与寄存器
 * 相同、可见性不符的静态采样器时，blocked 记第一个这样的下标，供没有覆盖时
 * 的原因写出。静态采样器最多 2032 个，blocked 取 UINT_MAX 表示没有。 */
struct d3d12_dxil_binding_static_match {
   UINT index;
   UINT blocked;
};

/* 静态采样器的匹配：空间与寄存器相同的第一个、可见性对本阶段可见（ALL 或本
 * 阶段对应的可见性）。命中返回 1 并填 match->index。静态采样器没有根参数，
 * 着色器按空间与寄存器取；第 3 套的绑定号就是这里的下标。 */
static inline int
d3d12_dxil_bindings_static_sampler(const struct d3d12_root_signature *rs,
                                   dxil_spv_shader_stage stage,
                                   unsigned space, unsigned reg,
                                   struct d3d12_dxil_binding_static_match *match)
{
   struct d3d12_root_signature_layout layout;
   UINT i;

   memset(match, 0, sizeof(*match));
   match->blocked = UINT_MAX;
   d3d12_root_signature_get_layout(rs, &layout);
   for (i = 0; i < layout.num_static_samplers; i++) {
      const D3D12DDI_STATIC_SAMPLER_0100 *sampler =
         d3d12_root_signature_static_sampler(rs, i);

      if (sampler == NULL || sampler->RegisterSpace != space ||
          sampler->ShaderRegister != reg)
         continue;
      if (d3d12_dxil_bindings_visibility_matches(stage,
                                                 sampler->ShaderVisibility)) {
         match->index = i;
         return 1;
      }
      if (match->blocked == UINT_MAX)
         match->blocked = i;
   }
   return 0;
}

/* 描述符表的扫描结果。命中时 hit_* 是覆盖该项的表参数、范围、表偏移所在的
 * 根常量字与堆内偏移；past_* 与 array_* 是可见性相符的表参数里"同类型、同
 * 空间、起点不高于寄存器"但覆盖不到的第一个区间（寄存器越过终点与数组放不
 * 下两种）；word_error_parameter 是表偏移字查询失败的参数。各下标取 UINT_MAX
 * 表示没有。拒绝原因由调用方按记下的候选写。 */
struct d3d12_dxil_binding_table_scan {
   UINT hit_parameter;
   UINT hit_range;
   UINT hit_word;
   UINT hit_heap_root_offset;
   UINT past_parameter;
   UINT past_range;
   const struct d3d12_rsig_range *past_range_ptr;
   UINT array_parameter;
   UINT array_range;
   const struct d3d12_rsig_range *array_range_ptr;
   UINT word_error_parameter;
};

/* 在描述符表里找第一个覆盖该项的范围。按参数与范围的声明次序扫描，只看可见
 * 性对本阶段可见的表参数；命中即停，表偏移字查询失败也停。 */
static inline void
d3d12_dxil_bindings_scan_tables(const struct d3d12_root_signature *rs,
                                dxil_spv_shader_stage stage,
                                D3D12DDI_DESCRIPTOR_RANGE_TYPE range_type,
                                unsigned space, unsigned reg,
                                unsigned range_size,
                                struct d3d12_dxil_binding_table_scan *scan)
{
   struct d3d12_root_signature_layout layout;
   UINT i;

   memset(scan, 0, sizeof(*scan));
   scan->hit_parameter = UINT_MAX;
   scan->past_parameter = UINT_MAX;
   scan->array_parameter = UINT_MAX;
   scan->word_error_parameter = UINT_MAX;

   d3d12_root_signature_get_layout(rs, &layout);
   for (i = 0; i < layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(rs, i);
      UINT word = 0;
      UINT j;

      if (param == NULL ||
          param->type != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
         continue;
      if (!d3d12_dxil_bindings_visibility_matches(stage, param->visibility))
         continue;
      if (!d3d12_root_signature_root_constant_word(rs, i, &word)) {
         scan->word_error_parameter = i;
         return;
      }
      for (j = 0; j < param->u.table.num_ranges; j++) {
         const struct d3d12_rsig_range *range =
            d3d12_root_signature_parameter_range(rs, i, j);
         unsigned offset;

         if (range == NULL || range->type != range_type ||
             range->register_space != space ||
             reg < range->base_shader_register)
            continue;
         offset = reg - range->base_shader_register;
         if (range->num_descriptors != D3D12_RSIG_APPEND) {
            /* 无界数组只看起点；有界数组要放得下整个数组。 */
            if (offset >= range->num_descriptors) {
               if (scan->past_parameter == UINT_MAX) {
                  scan->past_parameter = i;
                  scan->past_range = j;
                  scan->past_range_ptr = range;
               }
               continue;
            }
            if (range_size != D3D12_DXIL_BINDING_RANGE_UNBOUNDED &&
                range_size > range->num_descriptors - offset) {
               if (scan->array_parameter == UINT_MAX) {
                  scan->array_parameter = i;
                  scan->array_range = j;
                  scan->array_range_ptr = range;
               }
               continue;
            }
         }
         scan->hit_parameter = i;
         scan->hit_range = j;
         scan->hit_word = word;
         scan->hit_heap_root_offset = range->table_offset + offset;
         return;
      }
   }
}

/* 表扫描之后没有命中时的拒绝：表偏移字查询失败、寄存器越过终点、着色器里的
 * 数组放不下、没有根参数覆盖。可见性不符导致没有覆盖时，按声明次序找出第一个
 * "会覆盖该项但可见性不符"的根参数（根常量与根描述符按空间与寄存器完全相等，
 * 描述符表按"同类型、同空间、起点不高于寄存器"），原因写出阶段与它的可见性。
 * 返回拒绝原因，不返回 NULL。 */
static inline const char *
d3d12_dxil_bindings_table_reject(
   const struct d3d12_root_signature *rs,
   const struct d3d12_dxil_binding_input *in,
   struct d3d12_dxil_binding_output *out,
   unsigned resource_class, unsigned kind, unsigned space, unsigned reg,
   D3D12DDI_DESCRIPTOR_RANGE_TYPE range_type,
   const struct d3d12_dxil_binding_table_scan *scan)
{
   struct d3d12_root_signature_layout layout;
   unsigned stage = (unsigned)in->stage;
   UINT blocked = UINT_MAX;
   UINT i;

   if (scan->word_error_parameter != UINT_MAX) {
      return d3d12_dxil_bindings_fail(
         out, "root signature: parameter[%u] type=DESCRIPTOR_TABLE; the "
              "table offset word query failed",
         scan->word_error_parameter);
   }
   if (scan->past_parameter != UINT_MAX) {
      return d3d12_dxil_bindings_fail(
         out, "resource: class=%s, kind=%u (%s), space=%u, register=%u; "
              "the register is past the end of the %s range in "
              "parameter[%u] range[%u], base=%u, count=%u, table offset=%u",
         d3d12_dxil_bindings_class_name(resource_class), kind,
         d3d12_dxil_bindings_kind_name(kind), space, reg,
         d3d12_dxil_bindings_range_type_name((unsigned)range_type),
         scan->past_parameter, scan->past_range,
         scan->past_range_ptr->base_shader_register,
         scan->past_range_ptr->num_descriptors,
         scan->past_range_ptr->table_offset);
   }
   if (scan->array_parameter != UINT_MAX) {
      return d3d12_dxil_bindings_fail(
         out, "resource: class=%s, kind=%u (%s), space=%u, register=%u; "
              "range_size=%u does not fit the %s range in parameter[%u] "
              "range[%u], base=%u, count=%u, %u descriptors left",
         d3d12_dxil_bindings_class_name(resource_class), kind,
         d3d12_dxil_bindings_kind_name(kind), space, reg, in->range_size,
         d3d12_dxil_bindings_range_type_name((unsigned)range_type),
         scan->array_parameter, scan->array_range,
         scan->array_range_ptr->base_shader_register,
         scan->array_range_ptr->num_descriptors,
         scan->array_range_ptr->base_shader_register +
            scan->array_range_ptr->num_descriptors - reg);
   }

   d3d12_root_signature_get_layout(rs, &layout);
   for (i = 0; i < layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(rs, i);
      int covers = 0;

      if (param == NULL)
         continue;
      if (param->type == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
         covers = resource_class == DXIL_SPV_RESOURCE_CLASS_CBV &&
                  param->u.constants.register_space == space &&
                  param->u.constants.shader_register == reg;
      } else if (param->type ==
                 D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
         UINT j;

         for (j = 0; j < param->u.table.num_ranges; j++) {
            const struct d3d12_rsig_range *range =
               d3d12_root_signature_parameter_range(rs, i, j);

            if (range != NULL && range->type == range_type &&
                range->register_space == space &&
                reg >= range->base_shader_register) {
               covers = 1;
               break;
            }
         }
      } else if (param->type ==
                 d3d12_dxil_bindings_root_descriptor_type(resource_class)) {
         covers = param->u.descriptor.register_space == space &&
                  param->u.descriptor.shader_register == reg;
      }
      if (!covers ||
          d3d12_dxil_bindings_visibility_matches(in->stage,
                                                 param->visibility))
         continue;
      blocked = i;
      break;
   }
   if (blocked != UINT_MAX) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(rs, blocked);

      if (param != NULL) {
         return d3d12_dxil_bindings_fail(
            out, "resource: class=%s, kind=%u (%s), space=%u, register=%u, "
                 "range_size=%u, alignment=%u, has_counter=%d; no root "
                 "parameter covers it for stage=%u (%s); parameter[%u] "
                 "covers the register with visibility=%u (%s)",
            d3d12_dxil_bindings_class_name(resource_class), kind,
            d3d12_dxil_bindings_kind_name(kind), space, reg, in->range_size,
            in->alignment, out->has_counter, stage,
            d3d12_dxil_bindings_stage_name(stage), blocked,
            (unsigned)param->visibility,
            d3d12_dxil_bindings_visibility_name(
               (unsigned)param->visibility));
      }
   }
   return d3d12_dxil_bindings_fail(
      out, "resource: class=%s, kind=%u (%s), space=%u, register=%u, "
           "range_size=%u, alignment=%u, has_counter=%d; no root parameter "
           "covers it",
      d3d12_dxil_bindings_class_name(resource_class), kind,
      d3d12_dxil_bindings_kind_name(kind), space, reg, in->range_size,
      in->alignment, out->has_counter);
}

/* 映射一项资源。成功返回 NULL 并填好 out；失败返回 out->reason（指向
 * out->reason_text）。out 不可为空。rs 是已建成的根签名。计算阶段不看根参数
 * 的 ShaderVisibility，全部参数与静态采样器按 ALL 参与匹配；图形各阶段只匹配
 * 可见性为 ALL 或与本阶段对应的根参数与静态采样器。
 *
 * static_sampler_base 是这套采样器里第 0 个静态采样器所在的绑定号：找到的静态
 * 采样器落到第 3 套的第 static_sampler_base + 它在 rs 里的序号个绑定。全局根签名
 * 的采样器就在 0 号起（传 0），光线追踪状态对象那一套把各局部根签名的采样器接在
 * 全局之后，它的每个局部根签名传自己的块起点（见 d3d12_rt_state_object.h 的
 * 静态采样器一节）。其余资源的落点与它无关。 */
static inline const char *
d3d12_dxil_bindings_map_base(const struct d3d12_root_signature *rs,
                             unsigned static_sampler_base,
                             const struct d3d12_dxil_binding_input *in,
                             struct d3d12_dxil_binding_output *out)
{
   struct d3d12_root_signature_layout layout;
   struct d3d12_dxil_binding_table_scan scan;
   struct d3d12_dxil_binding_static_match static_match;
   dxil_spv_vulkan_binding *buffer;
   D3D12DDI_ROOT_PARAMETER_TYPE descriptor_type;
   D3D12DDI_DESCRIPTOR_RANGE_TYPE range_type;
   unsigned resource_class;
   unsigned kind;
   unsigned space;
   unsigned reg;
   unsigned i;

   memset(out, 0, sizeof(*out));
   if (in == NULL)
      return d3d12_dxil_bindings_fail(out, "resource: d3d_binding=NULL");
   out->has_counter = in->has_counter ? 1 : 0;
   resource_class = (unsigned)in->resource_class;
   kind = (unsigned)in->kind;
   space = in->register_space;
   reg = in->register_index;

   if (rs == NULL) {
      return d3d12_dxil_bindings_fail(
         out, "resource: class=%s, kind=%u (%s), space=%u, register=%u; "
              "root signature=NULL",
         d3d12_dxil_bindings_class_name(resource_class), kind,
         d3d12_dxil_bindings_kind_name(kind), space, reg);
   }

   /* 动态资源（着色器模型 6.6）：空间、寄存器与范围大小三项都是 UINT32_MAX 时
    * 先于根参数的匹配，直接映射到堆本身。 */
   if (d3d12_dxil_bindings_is_global_heap(in))
      return d3d12_dxil_bindings_map_heap(rs, in, out);

   d3d12_root_signature_get_layout(rs, &layout);

   /* 采样器：静态采样器先于描述符表匹配，映射到第 3 套，绑定号是它在根签名
    * 里的序号、use_heap 为假；表内采样器映射到第 1 套 0 号绑定的堆，堆内偏移
    * 与表偏移所在的根常量字按同一公式。翻译库对采样器只读 set 与 binding，
    * descriptor_type 保持清零的 IDENTITY。 */
   if (resource_class == DXIL_SPV_RESOURCE_CLASS_SAMPLER ||
       kind == DXIL_SPV_RESOURCE_KIND_SAMPLER) {
      if (d3d12_dxil_bindings_static_sampler(rs, in->stage, space, reg,
                                             &static_match)) {
         out->sampler.set = D3D12_BIND_SET_STATIC_SAMPLERS;
         out->sampler.binding = static_sampler_base + static_match.index;
         out->sampler.bindless.use_heap = DXIL_SPV_FALSE;
         out->place = D3D12_DXIL_BINDING_PLACE_STATIC_SAMPLER;
         return NULL;
      }
      d3d12_dxil_bindings_scan_tables(rs, in->stage,
                                      D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER,
                                      space, reg, in->range_size, &scan);
      if (scan.hit_parameter != UINT_MAX) {
         out->sampler.set = D3D12_BIND_SET_SAMPLER;
         out->sampler.binding = 0;
         out->sampler.bindless.use_heap = DXIL_SPV_TRUE;
         out->sampler.root_constant_index = scan.hit_word;
         out->sampler.bindless.heap_root_offset = scan.hit_heap_root_offset;
         out->place = D3D12_DXIL_BINDING_PLACE_TABLE;
         out->root_parameter = scan.hit_parameter;
         out->range = scan.hit_range;
         return NULL;
      }
      /* 可见性不符的静态采样器先于按声明次序找根参数的拒绝：覆盖该寄存器但
       * 可见性不符的静态采样器存在时写它的原因，不进入
       * d3d12_dxil_bindings_table_reject；该函数"按声明次序找第一个覆盖但
       * 可见性不符的根参数"只在没有任何静态采样器覆盖该寄存器时走到。 */
      if (static_match.blocked != UINT_MAX) {
         const D3D12DDI_STATIC_SAMPLER_0100 *sampler =
            d3d12_root_signature_static_sampler(rs, static_match.blocked);

         if (sampler != NULL) {
            return d3d12_dxil_bindings_fail(
               out, "resource: class=%s, kind=%u (%s), space=%u, register=%u,"
                    " range_size=%u, alignment=%u, has_counter=%d; no root "
                    "parameter covers it for stage=%u (%s); static "
                    "sampler[%u] covers the register with visibility=%u (%s)",
               d3d12_dxil_bindings_class_name(resource_class), kind,
               d3d12_dxil_bindings_kind_name(kind), space, reg,
               in->range_size, in->alignment, out->has_counter,
               (unsigned)in->stage,
               d3d12_dxil_bindings_stage_name((unsigned)in->stage),
               static_match.blocked, (unsigned)sampler->ShaderVisibility,
               d3d12_dxil_bindings_visibility_name(
                  (unsigned)sampler->ShaderVisibility));
         }
      }
      return d3d12_dxil_bindings_table_reject(
         rs, in, out, resource_class, kind, space, reg,
         D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER, &scan);
   }

   if (resource_class == DXIL_SPV_RESOURCE_CLASS_CBV) {
      if (kind != DXIL_SPV_RESOURCE_KIND_CONSTANT_BUFFER) {
         return d3d12_dxil_bindings_fail(
            out, "resource: class=CBV, kind=%u (%s), space=%u, register=%u; "
                 "a CBV is not a constant buffer",
            kind, d3d12_dxil_bindings_kind_name(kind), space, reg);
      }
   } else if (resource_class != DXIL_SPV_RESOURCE_CLASS_SRV &&
              resource_class != DXIL_SPV_RESOURCE_CLASS_UAV) {
      return d3d12_dxil_bindings_fail(
         out, "resource: class=%u, kind=%u (%s), space=%u, register=%u; the "
              "class is not SRV, UAV or CBV",
         resource_class, kind, d3d12_dxil_bindings_kind_name(kind), space, reg);
   } else if (!d3d12_dxil_bindings_kind_is_buffer(kind) &&
              !d3d12_dxil_bindings_kind_is_texture(kind) &&
              !(resource_class == DXIL_SPV_RESOURCE_CLASS_SRV &&
                kind == DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE)) {
      return d3d12_dxil_bindings_fail(
         out, "resource: class=%s, kind=%u (%s), space=%u, register=%u; the "
              "kind is not a buffer",
         d3d12_dxil_bindings_class_name(resource_class), kind,
         d3d12_dxil_bindings_kind_name(kind), space, reg);
   }
   buffer = d3d12_dxil_bindings_buffer(out, resource_class);
   if (buffer == NULL) {
      return d3d12_dxil_bindings_fail(
         out, "resource: class=%u, kind=%u (%s), space=%u, register=%u; no "
              "output binding for the class",
         resource_class, kind, d3d12_dxil_bindings_kind_name(kind), space, reg);
   }

   /* 纹理（含反馈纹理）只经描述符表进堆：第 0 套 0 号绑定，descriptor_type
    * 留 IDENTITY，不填辅助数组的两个绑定（纹理不用偏移与计数器）。 */
   if (d3d12_dxil_bindings_kind_is_texture(kind)) {
      /* 纹理不能落在根常量与根描述符上：根常量只收 CBV 类（CBV 类的纹理已在
       * 种类核对处拒绝），这里命中可见性相符的根描述符即拒绝。 */
      descriptor_type =
         d3d12_dxil_bindings_root_descriptor_type(resource_class);
      for (i = 0; i < layout.num_parameters; i++) {
         const struct d3d12_rsig_parameter *param =
            d3d12_root_signature_parameter(rs, i);

         if (param == NULL || param->type != descriptor_type ||
             param->u.descriptor.register_space != space ||
             param->u.descriptor.shader_register != reg)
            continue;
         if (!d3d12_dxil_bindings_visibility_matches(in->stage,
                                                     param->visibility))
            continue;
         return d3d12_dxil_bindings_fail(
            out, "resource: class=%s, kind=%u (%s), space=%u, register=%u; "
                 "texture hits root descriptor parameter[%u] with "
                 "visibility=%u (%s); textures only come from descriptor "
                 "tables",
            d3d12_dxil_bindings_class_name(resource_class), kind,
            d3d12_dxil_bindings_kind_name(kind), space, reg, i,
            (unsigned)param->visibility,
            d3d12_dxil_bindings_visibility_name(
               (unsigned)param->visibility));
      }
      range_type = d3d12_dxil_bindings_range_type(resource_class);
      d3d12_dxil_bindings_scan_tables(rs, in->stage, range_type, space, reg,
                                      in->range_size, &scan);
      if (scan.hit_parameter != UINT_MAX) {
         buffer->set = D3D12_BIND_SET_CBV_SRV_UAV;
         buffer->binding = 0;
         buffer->bindless.use_heap = DXIL_SPV_TRUE;
         buffer->root_constant_index = scan.hit_word;
         buffer->bindless.heap_root_offset = scan.hit_heap_root_offset;
         buffer->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_IDENTITY;
         out->place = D3D12_DXIL_BINDING_PLACE_TABLE;
         out->root_parameter = scan.hit_parameter;
         out->range = scan.hit_range;
         return NULL;
      }
      return d3d12_dxil_bindings_table_reject(rs, in, out, resource_class,
                                              kind, space, reg, range_type,
                                              &scan);
   }

   /* 根常量：只有 CBV 能落在根常量上。空间与寄存器同该根常量时映射到推常量。
    * 一个根常量占 Num32BitValues 个字，着色器看到的 cbuffer 从它的第一个字起。 */
   if (resource_class == DXIL_SPV_RESOURCE_CLASS_CBV) {
      for (i = 0; i < layout.num_parameters; i++) {
         const struct d3d12_rsig_parameter *param =
            d3d12_root_signature_parameter(rs, i);
         UINT word = 0;

         if (param == NULL ||
             param->type != D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS ||
             param->u.constants.register_space != space ||
             param->u.constants.shader_register != reg)
            continue;
         if (!d3d12_dxil_bindings_visibility_matches(in->stage,
                                                     param->visibility))
            continue;
         if (!d3d12_root_signature_root_constant_word(rs, i, &word)) {
            return d3d12_dxil_bindings_fail(
               out, "root signature: parameter[%u] type=32BIT_CONSTANTS, "
                    "space=%u, register=%u; the root constant word query "
                    "failed",
               i, space, reg);
         }
         out->cbv.push_constant = DXIL_SPV_TRUE;
         out->cbv.vulkan.push_constant.offset_in_words = word;
         out->place = D3D12_DXIL_BINDING_PLACE_ROOT_CONSTANTS;
         out->root_parameter = i;
         return NULL;
      }
   }

   /* 根描述符：类型与类别相符、空间与寄存器相同、可见性对本阶段可见。根描述符
    * 是一份 64 位 GPU 地址，映射成缓冲设备地址；root_constant_index 是第几个
    * 根描述符。加速结构 SRV 落在根描述符上也是缓冲设备地址：翻译库对根描述符
    * 的加速结构按同一份 64 位地址处理（根描述符没有辅助数组的那一格，做法与
    * vkd3d-proton 的根 SRV 相同）。 */
   descriptor_type = d3d12_dxil_bindings_root_descriptor_type(resource_class);
   for (i = 0; i < layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(rs, i);
      UINT ordinal = 0;

      if (param == NULL || param->type != descriptor_type ||
          param->u.descriptor.register_space != space ||
          param->u.descriptor.shader_register != reg)
         continue;
      if (!d3d12_dxil_bindings_visibility_matches(in->stage,
                                                  param->visibility))
         continue;
      /* 根描述符只有一份 64 位缓冲地址，没有放计数器地址的地方；描述符表的
       * 辅助数组才有。写清类别、种类、空间、寄存器与标志后拒绝。 */
      if (out->has_counter) {
         return d3d12_dxil_bindings_fail(
            out, "resource: class=%s, kind=%u (%s), space=%u, register=%u; "
                 "has_counter=1 on root descriptor parameter[%u], which has no "
                 "counter slot; a UAV counter needs a descriptor table",
            d3d12_dxil_bindings_class_name(resource_class), kind,
            d3d12_dxil_bindings_kind_name(kind), space, reg, i);
      }
      if (!d3d12_root_signature_root_descriptor_index(rs, i, &ordinal)) {
         return d3d12_dxil_bindings_fail(
            out, "root signature: parameter[%u] type=%s, space=%u, register=%u; "
                 "the root descriptor index query failed",
            i, d3d12_dxil_bindings_class_name(resource_class), space, reg);
      }
      buffer->descriptor_type =
         DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_BUFFER_DEVICE_ADDRESS;
      buffer->root_constant_index = ordinal;
      buffer->bindless.use_heap = DXIL_SPV_FALSE;
      out->place = D3D12_DXIL_BINDING_PLACE_ROOT_DESCRIPTOR;
      out->root_parameter = i;
      return NULL;
   }

   /* 描述符表：按参数的声明次序、表内范围的声明次序找第一个覆盖该项的区间，
    * 只看可见性对本阶段可见的表参数。 */
   range_type = d3d12_dxil_bindings_range_type(resource_class);
   d3d12_dxil_bindings_scan_tables(rs, in->stage, range_type, space, reg,
                                   in->range_size, &scan);
   if (scan.hit_parameter != UINT_MAX) {
      /* 表内加速结构 SRV：描述符堆里的硬件描述符是空描述符，64 位地址在辅助
       * 数组第 16～23 字节（与 UAV 计数器地址同一格），buffer 绑定因此直接指向
       * 第 2 套 0 号的辅助数组，root_constant_index 与 heap_root_offset 照同一
       * 表内范围的算法；翻译库建成 RTASHeap 存储缓冲，按
       * PHYSICAL_ADDRESS_DESCRIPTOR_INDEXING 读地址，不读 offset_binding。 */
      if (kind == DXIL_SPV_RESOURCE_KIND_RT_ACCELERATION_STRUCTURE) {
         buffer->set = D3D12_DXIL_BINDING_AUX_SET;
         buffer->binding = D3D12_DXIL_BINDING_AUX_BINDING;
         buffer->bindless.use_heap = DXIL_SPV_TRUE;
         buffer->root_constant_index = scan.hit_word;
         buffer->bindless.heap_root_offset = scan.hit_heap_root_offset;
         buffer->descriptor_type = DXIL_SPV_VULKAN_DESCRIPTOR_TYPE_SSBO;
         out->place = D3D12_DXIL_BINDING_PLACE_TABLE;
         out->root_parameter = scan.hit_parameter;
         out->range = scan.hit_range;
         return NULL;
      }
      buffer->set = D3D12_BIND_SET_CBV_SRV_UAV;
      buffer->binding = 0;
      buffer->bindless.use_heap = DXIL_SPV_TRUE;
      buffer->root_constant_index = scan.hit_word;
      buffer->bindless.heap_root_offset = scan.hit_heap_root_offset;
      buffer->descriptor_type =
         d3d12_dxil_bindings_heap_descriptor_type(resource_class, kind);
      /* 辅助数组与堆同下标：SRV 与 UAV 都填偏移绑定，UAV 带计数器时
       * 再填计数器绑定。CBV 走 UBO，翻译库不为它读辅助数组。 */
      if (resource_class == DXIL_SPV_RESOURCE_CLASS_SRV) {
         d3d12_dxil_bindings_fill_offset(&out->srv.offset_binding);
      } else if (resource_class == DXIL_SPV_RESOURCE_CLASS_UAV) {
         d3d12_dxil_bindings_fill_offset(&out->uav.offset_binding);
         if (out->has_counter)
            d3d12_dxil_bindings_fill_counter(&out->uav.counter_binding,
                                             buffer);
      }
      out->place = D3D12_DXIL_BINDING_PLACE_TABLE;
      out->root_parameter = scan.hit_parameter;
      out->range = scan.hit_range;
      return NULL;
   }

   return d3d12_dxil_bindings_table_reject(rs, in, out, resource_class, kind,
                                           space, reg, range_type, &scan);
}

/* 静态采样器从 0 号绑定起的映射：全局根签名与不带局部根签名的地方走它，行为与
 * 加偏移之前逐条相同。 */
static inline const char *
d3d12_dxil_bindings_map(const struct d3d12_root_signature *rs,
                        const struct d3d12_dxil_binding_input *in,
                        struct d3d12_dxil_binding_output *out)
{
   return d3d12_dxil_bindings_map_base(rs, 0u, in, out);
}

/* ==== 局部根签名到着色器记录的计划 ======================================== */

/* 局部根签名的参数不落在推常量上，落在着色器记录里：应用按根参数的声明次序把
 * 参数录进记录，驱动按同一次序把每一项交给翻译库，由翻译库生成从记录里读参数的
 * SPIR-V。下面的调用种类与翻译库入口一一对应，次序照 vkd3d-proton 的局部根参数
 * 循环 [参考: ext-src\vkd3d-proton\libs\vkd3d-shader\
 * dxil.c:1859-1997]，入口清单见翻译库的 C 接口 [参考:
 * ext-src\dxil-spirv\dxil_spirv_c.h:1052-1077]。 */
enum d3d12_dxil_local_root_call {
   /* dxil_spv_converter_add_local_root_constants(空间, 寄存器, 个数)。 */
   D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS = 0,
   /* dxil_spv_converter_begin_local_root_descriptor_table()，一张表一次。 */
   D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_BEGIN = 1,
   /* dxil_spv_converter_add_local_root_descriptor_table(类别, 空间, 寄存器,
    * 个数, 表内起点)，表内每个范围一次。 */
   D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_RANGE = 2,
   /* dxil_spv_converter_end_local_root_descriptor_table()，一张表一次。 */
   D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_END = 3,
   /* dxil_spv_converter_add_local_root_descriptor(类别, 空间, 寄存器)。 */
   D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR = 4,
};

/* 计划里的一项。类别在根常量项上是 CBV，在表内范围项与根描述符项上是范围或根
 * 描述符的类别，表的开始与结束两项不读类别。个数在根常量项上是 Num32BitValues，
 * 在表内范围项上是 NumDescriptors（无界范围是 0xFFFFFFFF），其余为 0。表内起点
 * 只有表内范围项有值：OffsetInDescriptorsFromTableStart，APPEND 已由根签名换算成
 * 上一个范围之后的序号（struct d3d12_rsig_range 的 table_offset）；无界范围之后的
 * 范围同样继承 0xFFFFFFFF，翻译库按它表示无界。root_parameter 与 range 记这一项
 * 来自第几个根参数、表内第几个范围，供日志与单测对照。 */
struct d3d12_dxil_local_root_call_item {
   enum d3d12_dxil_local_root_call call;
   dxil_spv_resource_class resource_class;
   unsigned space;
   unsigned register_index;
   unsigned count;
   unsigned table_offset;
   unsigned root_parameter;
   unsigned range;
};

/* 一项计划：调用项按根参数的声明次序排列，数组由调用方给出。项数上限用
 * d3d12_dxil_bindings_local_root_plan_capacity 算（每个根参数 1 项，每张描述符表
 * 再加 2 项与表内范围数）。失败时 reason 指向原因串，计划里没有可用的调用项，
 * 调用方不得据它调用翻译库。 */
struct d3d12_dxil_local_root_plan {
   struct d3d12_dxil_local_root_call_item *items;
   unsigned capacity;
   unsigned count;
   char reason_text[D3D12_DXIL_BINDING_REASON_MAX];
   const char *reason;
};

/* 计划失败：把原因写进 reason_text 并返回它，用法与 d3d12_dxil_bindings_fail
 * 相同。 */
static inline const char *
d3d12_dxil_bindings_local_root_fail(struct d3d12_dxil_local_root_plan *plan,
                                    const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(plan->reason_text, sizeof(plan->reason_text), fmt, ap);
   va_end(ap);
   plan->reason_text[sizeof(plan->reason_text) - 1] = '\0';
   plan->reason = plan->reason_text;
   return plan->reason;
}

/* 着色器记录的固定头部与步长的对齐：标识 32 字节 [参考:
 * ext-src\DirectX-Specs\d3d\Raytracing.md:994]（与 d3d12_device.h 的
 * D3D12_RT_IDENTIFIER_BYTES 同值），记录的步长取 32 的倍数 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:1080-1086]。 */
#define D3D12_DXIL_LOCAL_ROOT_IDENTIFIER_BYTES 32u
#define D3D12_DXIL_LOCAL_ROOT_STRIDE_ALIGNMENT 32u

/* 记录里最多几项：一个根参数在记录里占一项，根参数的个数上限即项数上限。 */
#define D3D12_DXIL_LOCAL_ROOT_MAX_ITEMS D3D12_RSIG_MAX_PARAMETERS

/* 局部根参数在着色器记录里的布局：每项在记录里的字节起点（按根参数次序）、参数
 * 字节数、记录大小与步长。算法与翻译库相同 [参考: ext-src\
 * dxil-spirv\dxil_converter.cpp:3052-3125]：根常量按 4 字节紧排、不加对齐，根
 * 描述符与描述符表句柄各 8 字节并对齐到 8。记录是 32 字节标识加参数，步长取 32
 * 的倍数 [参考: ext-src\DirectX-Specs\d3d\Raytracing.md:
 * 1106-1120]。
 *
 * 本函数只给单测对照布局：记录的内容由应用按这个布局填，驱动不按它录记录，偏移
 * 由翻译库自己算。 */
struct d3d12_dxil_local_root_layout {
   unsigned count;
   unsigned offsets[D3D12_DXIL_LOCAL_ROOT_MAX_ITEMS];
   unsigned argument_bytes;
   unsigned record_bytes;
   unsigned stride_bytes;
};

/* 算布局。local 为空时清零。根参数个数超过 D3D12_DXIL_LOCAL_ROOT_MAX_ITEMS 时
 * 只记前 MAX 项的起点，argument_bytes 仍按全部参数累加（根签名建立时已把参数
 * 个数限在 D3D12_RSIG_MAX_PARAMETERS）。 */
static inline void
d3d12_dxil_bindings_local_root_layout(const struct d3d12_root_signature *local,
                                      struct d3d12_dxil_local_root_layout *out)
{
   struct d3d12_root_signature_layout layout;
   unsigned offset = 0;
   UINT i;

   memset(out, 0, sizeof(*out));
   if (local == NULL)
      return;
   d3d12_root_signature_get_layout(local, &layout);
   for (i = 0; i < layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(local, i);

      if (param == NULL)
         continue;
      if (param->type == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
         if (out->count < D3D12_DXIL_LOCAL_ROOT_MAX_ITEMS)
            out->offsets[out->count] = offset;
         out->count++;
         offset += 4 * param->u.constants.num_32bit_values;
      } else {
         offset = (offset + 7) & ~7u;
         if (out->count < D3D12_DXIL_LOCAL_ROOT_MAX_ITEMS)
            out->offsets[out->count] = offset;
         out->count++;
         offset += 8;
      }
   }
   out->argument_bytes = offset;
   out->record_bytes = D3D12_DXIL_LOCAL_ROOT_IDENTIFIER_BYTES + offset;
   out->stride_bytes = (out->record_bytes +
                        D3D12_DXIL_LOCAL_ROOT_STRIDE_ALIGNMENT - 1) &
                       ~(D3D12_DXIL_LOCAL_ROOT_STRIDE_ALIGNMENT - 1);
}

/* 计划需要的项数上限：每个根参数 1 项，每张描述符表另加 2 项与表内范围数。
 * local 为空时返回 0。 */
static inline unsigned
d3d12_dxil_bindings_local_root_plan_capacity(
   const struct d3d12_root_signature *local)
{
   struct d3d12_root_signature_layout layout;
   unsigned capacity = 0;
   UINT i;

   if (local == NULL)
      return 0;
   d3d12_root_signature_get_layout(local, &layout);
   for (i = 0; i < layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(local, i);

      if (param == NULL)
         continue;
      capacity += 1;
      if (param->type == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE)
         capacity += 1 + param->u.table.num_ranges;
   }
   return capacity;
}

/* 寄存器类别：根签名的一项占哪一类着色器寄存器。根常量与根 CBV 占 b，根 SRV 占
 * t，根 UAV 占 u；表内范围按范围类型另算。返回 0 表示类型不在表内。 */
static inline char
d3d12_dxil_bindings_register_class(D3D12DDI_ROOT_PARAMETER_TYPE type)
{
   switch (type) {
   case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
   case D3D12DDI_ROOT_PARAMETER_TYPE_CBV:
      return 'b';
   case D3D12DDI_ROOT_PARAMETER_TYPE_SRV:
      return 't';
   case D3D12DDI_ROOT_PARAMETER_TYPE_UAV:
      return 'u';
   default:
      return 0;
   }
}

/* 表内范围的寄存器类别：CBV 占 b、SRV 占 t、UAV 占 u、采样器占 s。 */
static inline char
d3d12_dxil_bindings_range_register_class(
   D3D12DDI_DESCRIPTOR_RANGE_TYPE range_type)
{
   switch (range_type) {
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV:
      return 'b';
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV:
      return 't';
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV:
      return 'u';
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER:
      return 's';
   default:
      return 0;
   }
}

/* 范围类型对应的翻译库类别。范围内的取值由根签名建立时核对过，表外取值按 SRV
 * 处理，不会出现在计划里。 */
static inline dxil_spv_resource_class
d3d12_dxil_bindings_range_resource_class(
   D3D12DDI_DESCRIPTOR_RANGE_TYPE range_type)
{
   switch (range_type) {
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV:
      return DXIL_SPV_RESOURCE_CLASS_CBV;
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER:
      return DXIL_SPV_RESOURCE_CLASS_SAMPLER;
   case D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV:
      return DXIL_SPV_RESOURCE_CLASS_UAV;
   default:
      return DXIL_SPV_RESOURCE_CLASS_SRV;
   }
}

/* 根描述符的类别：根参数类型换成翻译库的类别。根常量与描述符表不走这里。 */
static inline dxil_spv_resource_class
d3d12_dxil_bindings_descriptor_resource_class(D3D12DDI_ROOT_PARAMETER_TYPE type)
{
   switch (type) {
   case D3D12DDI_ROOT_PARAMETER_TYPE_SRV:
      return DXIL_SPV_RESOURCE_CLASS_SRV;
   case D3D12DDI_ROOT_PARAMETER_TYPE_UAV:
      return DXIL_SPV_RESOURCE_CLASS_UAV;
   default:
      return DXIL_SPV_RESOURCE_CLASS_CBV;
   }
}

/* 根常量占几个 b 寄存器：一个 b 寄存器 16 字节，Num32BitValues 个双字向上取整，
 * 至少 1 个。 */
static inline unsigned
d3d12_dxil_bindings_constant_register_count(unsigned num_32bit_values)
{
   return (num_32bit_values + 3) / 4;
}

/* 两个寄存器区间是否相交：空间相同、寄存器类别相同、区间有交集。个数取
 * D3D12_DXIL_BINDING_RANGE_UNBOUNDED 的区间到 UINT32_MAX，个数为 0 表示没有
 * 占用。类别 0（表外类型）不与任何区间相交。 */
static inline int
d3d12_dxil_bindings_spans_overlap(char reg_class_a, unsigned space_a,
                                  unsigned first_a, unsigned count_a,
                                  char reg_class_b, unsigned space_b,
                                  unsigned first_b, unsigned count_b)
{
   unsigned long long end_a;
   unsigned long long end_b;

   if (reg_class_a == 0 || reg_class_a != reg_class_b || space_a != space_b)
      return 0;
   if (count_a == 0 || count_b == 0)
      return 0;
   end_a = count_a == D3D12_DXIL_BINDING_RANGE_UNBOUNDED
              ? 0x100000000ull
              : (unsigned long long)first_a + count_a;
   end_b = count_b == D3D12_DXIL_BINDING_RANGE_UNBOUNDED
              ? 0x100000000ull
              : (unsigned long long)first_b + count_b;
   return (unsigned long long)first_a < end_b &&
          (unsigned long long)first_b < end_a;
}

/* 一个寄存器区间是否与全局根签名的一个根参数相交：参数是根常量或根描述符时比它
 * 自己，是描述符表时比表内的每个范围。相交时把全局一侧的寄存器号写进
 * hit_register 并返回 1。 */
static inline int
d3d12_dxil_bindings_span_hits_parameter(
   char reg_class, unsigned space, unsigned first, unsigned count,
   const struct d3d12_root_signature *global, unsigned parameter,
   unsigned *hit_register)
{
   const struct d3d12_rsig_parameter *param =
      d3d12_root_signature_parameter(global, parameter);
   char param_class;
   unsigned param_first;
   unsigned param_space;
   unsigned param_count;
   UINT j;

   if (param == NULL)
      return 0;
   if (param->type != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
      param_class = d3d12_dxil_bindings_register_class(param->type);
      if (param->type == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
         param_first = param->u.constants.shader_register;
         param_space = param->u.constants.register_space;
         param_count =
            d3d12_dxil_bindings_constant_register_count(
               param->u.constants.num_32bit_values);
      } else {
         param_first = param->u.descriptor.shader_register;
         param_space = param->u.descriptor.register_space;
         param_count = 1;
      }
      if (!d3d12_dxil_bindings_spans_overlap(reg_class, space, first, count,
                                             param_class, param_space,
                                             param_first, param_count))
         return 0;
      if (hit_register != NULL)
         *hit_register = param_first;
      return 1;
   }
   for (j = 0; j < param->u.table.num_ranges; j++) {
      const struct d3d12_rsig_range *range =
         d3d12_root_signature_parameter_range(global, parameter, j);

      if (range == NULL)
         continue;
      param_class = d3d12_dxil_bindings_range_register_class(range->type);
      if (!d3d12_dxil_bindings_spans_overlap(reg_class, space, first, count,
                                             param_class,
                                             range->register_space,
                                             range->base_shader_register,
                                             range->num_descriptors))
         continue;
      if (hit_register != NULL)
         *hit_register = range->base_shader_register;
      return 1;
   }
   return 0;
}

/* 局部一侧的一段寄存器区间与全局根签名的全部参数逐个比较，相交时写原因并返回
 * 它。local_range 是表内第几个范围，非表的一项取 UINT_MAX。原因写出局部一侧的
 * 参数序号（表内范围另写范围序号）、空间与寄存器，以及与之重叠的全局参数序号与
 * 寄存器。 */
static inline const char *
d3d12_dxil_bindings_local_root_overlap_span(
   char reg_class, unsigned space, unsigned first, unsigned count,
   const struct d3d12_root_signature *global, unsigned global_parameters,
   unsigned local_parameter, unsigned local_range,
   struct d3d12_dxil_local_root_plan *plan)
{
   UINT k;

   for (k = 0; k < global_parameters; k++) {
      unsigned hit_register = 0;

      if (!d3d12_dxil_bindings_span_hits_parameter(reg_class, space, first,
                                                   count, global, k,
                                                   &hit_register))
         continue;
      if (local_range == UINT_MAX)
         return d3d12_dxil_bindings_local_root_fail(
            plan, "local root signature: parameter[%u] space=%u, register=%c%u; "
                  "overlaps global root signature parameter[%u] (space=%u, "
                  "register=%c%u); the register bindings of a local root "
                  "signature cannot overlap the global root signature of the "
                  "same shader",
            local_parameter, space, reg_class, first, k, space, reg_class,
            hit_register);
      return d3d12_dxil_bindings_local_root_fail(
         plan, "local root signature: parameter[%u] range[%u] space=%u, "
               "register=%c%u; overlaps global root signature parameter[%u] "
               "(space=%u, register=%c%u); the register bindings of a local "
               "root signature cannot overlap the global root signature of the "
               "same shader",
         local_parameter, local_range, space, reg_class, first, k, space,
         reg_class, hit_register);
   }
   return NULL;
}

/* 局部根签名与全局根签名的寄存器重叠：D3D12 规定一个着色器的局部根签名与全局根
 * 签名不能占用同一空间里的同一个寄存器 [参考: ext-src\
 * DirectX-Specs\d3d\Raytracing.md:970-972]。根常量占 ceil(Num32BitValues / 4) 个
 * b 寄存器（一个 b 寄存器 16 字节），根描述符占 1 个寄存器，表内范围占
 * NumDescriptors 个寄存器（无界范围到 UINT32_MAX）。类别（b、t、u、s）或空间
 * 不同不算重叠。可见性不参与：一个导出的局部根参数对哪些阶段可见由应用负责，
 * 寄存器本身重叠就违反规范。任一指针为空时不做任何事并返回 NULL。 */
static inline const char *
d3d12_dxil_bindings_local_root_overlap(
   const struct d3d12_root_signature *local,
   const struct d3d12_root_signature *global,
   struct d3d12_dxil_local_root_plan *plan)
{
   struct d3d12_root_signature_layout local_layout;
   struct d3d12_root_signature_layout global_layout;
   UINT i;

   if (local == NULL || global == NULL)
      return NULL;
   d3d12_root_signature_get_layout(local, &local_layout);
   d3d12_root_signature_get_layout(global, &global_layout);
   for (i = 0; i < local_layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(local, i);
      const char *reason;
      UINT j;

      if (param == NULL)
         continue;
      if (param->type != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
         char reg_class = d3d12_dxil_bindings_register_class(param->type);
         unsigned space;
         unsigned first;
         unsigned count;

         if (param->type == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
            space = param->u.constants.register_space;
            first = param->u.constants.shader_register;
            count = d3d12_dxil_bindings_constant_register_count(
               param->u.constants.num_32bit_values);
         } else {
            space = param->u.descriptor.register_space;
            first = param->u.descriptor.shader_register;
            count = 1;
         }
         reason = d3d12_dxil_bindings_local_root_overlap_span(
            reg_class, space, first, count, global, global_layout.num_parameters,
            i, UINT_MAX, plan);
         if (reason != NULL)
            return reason;
         continue;
      }
      for (j = 0; j < param->u.table.num_ranges; j++) {
         const struct d3d12_rsig_range *range =
            d3d12_root_signature_parameter_range(local, i, j);

         if (range == NULL)
            continue;
         reason = d3d12_dxil_bindings_local_root_overlap_span(
            d3d12_dxil_bindings_range_register_class(range->type),
            range->register_space, range->base_shader_register,
            range->num_descriptors, global, global_layout.num_parameters, i, j,
            plan);
         if (reason != NULL)
            return reason;
      }
   }
   return NULL;
}

/* 把一个局部根签名换成翻译库的调用序列。按根参数的声明次序：
 * - 根常量一项（种类、类别 CBV、空间、寄存器、Num32BitValues）；
 * - 描述符表：开始一项、表内每个范围一项（类别、空间、起始寄存器、
 *   NumDescriptors、表内起点）、结束一项；
 * - 根 CBV、SRV、UAV 各一项（类别、空间、寄存器）。
 *
 * 拒绝三种情形，原因写出对象、字段与取值，失败时计划不含可用的调用项：
 * - 表内混有采样器与视图：一张表只有一个 64 位句柄，采样器与资源两类描述符在两个
 *   不同的堆里，D3D12 也不接受混表的根签名；
 * - 表内没有范围：翻译库的 end_local_root_descriptor_table 见不到任何表内项即回
 *   DXIL_SPV_ERROR_INVALID_ARGUMENT [参考: ext-src\
 *   dxil-spirv\dxil_spirv_c.cpp:1632-1636]；
 * - 与全局根签名的寄存器重叠（见 d3d12_dxil_bindings_local_root_overlap）。
 *
 * 与 vkd3d-proton 不同之处：不做堆降级（它的 table_heap_lowering 与
 * root_desc_heap_lowering 两支）。本驱动的描述符表一律映射到着色器可见堆、根描述
 * 符一律映射成缓冲设备地址，翻译库不需要为它们换一类，因此表内范围与根描述符都按
 * 真实的类别、空间与寄存器交给翻译库。 */
static inline const char *
d3d12_dxil_bindings_local_root_plan(const struct d3d12_root_signature *local,
                                    const struct d3d12_root_signature *global,
                                    struct d3d12_dxil_local_root_plan *plan)
{
   struct d3d12_root_signature_layout layout;
   const char *reason;
   unsigned needed;
   unsigned count = 0;
   UINT i;

   if (plan == NULL)
      return "local root signature plan: plan=NULL, there is no place for the "
             "plan or its reason";
   plan->reason = NULL;
   plan->reason_text[0] = '\0';
   plan->count = 0;
   if (local == NULL)
      return d3d12_dxil_bindings_local_root_fail(
         plan, "local root signature: local=NULL, the plan is built from a local "
               "root signature");
   if (global == NULL)
      return d3d12_dxil_bindings_local_root_fail(
         plan, "local root signature: global=NULL, the register overlap check "
               "needs the global root signature the export is associated with");
   needed = d3d12_dxil_bindings_local_root_plan_capacity(local);
   if (needed > plan->capacity)
      return d3d12_dxil_bindings_local_root_fail(
         plan, "local root signature: %u calls needed, capacity=%u; the plan "
               "array comes from the caller and is too small",
         needed, plan->capacity);
   if (plan->items == NULL && needed > 0)
      return d3d12_dxil_bindings_local_root_fail(
         plan, "local root signature: items=NULL with capacity=%u, the plan "
               "needs an array for %u calls",
         plan->capacity, needed);

   reason = d3d12_dxil_bindings_local_root_overlap(local, global, plan);
   if (reason != NULL)
      return reason;

   d3d12_root_signature_get_layout(local, &layout);
   for (i = 0; i < layout.num_parameters; i++) {
      const struct d3d12_rsig_parameter *param =
         d3d12_root_signature_parameter(local, i);
      struct d3d12_dxil_local_root_call_item *item;

      if (param == NULL)
         continue;
      switch (param->type) {
      case D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
         item = &plan->items[count++];
         memset(item, 0, sizeof(*item));
         item->call = D3D12_DXIL_LOCAL_ROOT_CALL_CONSTANTS;
         item->resource_class = DXIL_SPV_RESOURCE_CLASS_CBV;
         item->space = param->u.constants.register_space;
         item->register_index = param->u.constants.shader_register;
         item->count = param->u.constants.num_32bit_values;
         item->root_parameter = i;
         break;
      case D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: {
         UINT sampler_range = UINT_MAX;
         UINT view_range = UINT_MAX;
         UINT j;

         if (param->u.table.num_ranges == 0)
            return d3d12_dxil_bindings_local_root_fail(
               plan, "local root signature: parameter[%u] "
                     "NumDescriptorRanges=0; the translation library takes no "
                     "empty descriptor table (its "
                     "end_local_root_descriptor_table returns "
                     "DXIL_SPV_ERROR_INVALID_ARGUMENT when no range was added)",
               i);
         for (j = 0; j < param->u.table.num_ranges; j++) {
            const struct d3d12_rsig_range *range =
               d3d12_root_signature_parameter_range(local, i, j);

            if (range == NULL)
               return d3d12_dxil_bindings_local_root_fail(
                  plan, "local root signature: parameter[%u] range[%u] is NULL, "
                        "the root signature object is inconsistent",
                  i, j);
            if (range->type == D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER) {
               if (sampler_range == UINT_MAX)
                  sampler_range = j;
            } else if (view_range == UINT_MAX) {
               view_range = j;
            }
         }
         if (sampler_range != UINT_MAX && view_range != UINT_MAX) {
            const struct d3d12_rsig_range *view =
               d3d12_root_signature_parameter_range(local, i, view_range);

            return d3d12_dxil_bindings_local_root_fail(
               plan, "local root signature: parameter[%u] mixes range[%u] "
                     "RangeType=SAMPLER with range[%u] RangeType=%s in one "
                     "descriptor table; a table holds either samplers or views",
               i, sampler_range, view_range,
               view == NULL ? "UNKNOWN"
                            : d3d12_dxil_bindings_range_type_name(view->type));
         }
         item = &plan->items[count++];
         memset(item, 0, sizeof(*item));
         item->call = D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_BEGIN;
         item->root_parameter = i;
         for (j = 0; j < param->u.table.num_ranges; j++) {
            const struct d3d12_rsig_range *range =
               d3d12_root_signature_parameter_range(local, i, j);

            item = &plan->items[count++];
            memset(item, 0, sizeof(*item));
            item->call = D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_RANGE;
            item->resource_class =
               d3d12_dxil_bindings_range_resource_class(range->type);
            item->space = range->register_space;
            item->register_index = range->base_shader_register;
            item->count = range->num_descriptors;
            item->table_offset = range->table_offset;
            item->root_parameter = i;
            item->range = j;
         }
         item = &plan->items[count++];
         memset(item, 0, sizeof(*item));
         item->call = D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR_TABLE_END;
         item->root_parameter = i;
         break;
      }
      default:
         item = &plan->items[count++];
         memset(item, 0, sizeof(*item));
         item->call = D3D12_DXIL_LOCAL_ROOT_CALL_DESCRIPTOR;
         item->resource_class =
            d3d12_dxil_bindings_descriptor_resource_class(param->type);
         item->space = param->u.descriptor.register_space;
         item->register_index = param->u.descriptor.shader_register;
         item->root_parameter = i;
         break;
      }
   }

   plan->count = count;
   return NULL;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DXIL_BINDINGS_H */
