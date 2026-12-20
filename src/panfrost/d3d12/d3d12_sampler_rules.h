/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 采样器描述的换算（模块文档 rk3588gpu-win/docs/d3d12/textures/samplers/）。
 *
 * 采样器入口收两种描述：动态采样器 D3D12DDI_SAMPLER_DESC_0096 与根签名里的
 * 静态采样器 D3D12DDI_STATIC_SAMPLER_0100。两者先由本头文件换成一组采样器
 * 参数：过滤解码出的缩小、放大、mip 三个过滤类型，归约类型、比较、各向异性
 * 与最大各向异性，三种寻址，比较函数，LOD 偏置（钳到
 * [D3D12_MIP_LOD_BIAS_MIN, D3D12_MIP_LOD_BIAS_MAX]）、最小与最大 LOD，浮点与
 * 整数两种边框色，以及非归一化坐标。参数结构
 * struct d3d12_sampler_params 是编码（d3d12_vX_sampler.c 的 pack_sampler，
 * 按架构把参数编成硬件描述）与两个入口（动态采样器写入 24 字节记录、静态
 * 采样器由着色器降低取用）共用的输入。
 *
 * 换算按 vkd3d-proton 的写法只换算、不拒绝
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:8388-8480、8523-8560、
 * 8604-8641]：表外的过滤类型、寻址、比较函数与静态边框色各取缺省值（最近点、
 * 重复、从不、透明黑），Flags 的未知位忽略，最大各向异性小于 1 时关掉各向异
 * 性、打开时钳到 16。这些字段都由运行时先校验，驱动拒绝只会把运行时收下的
 * 描述变成空采样器或使根签名建不成（运行时随之移除设备）。换成缺省值的字段
 * 记在参数的 fixups 里（D3D12_SAMPLER_FIXUP_* 的位），调用方按
 * d3d12_sampler_fixup_field 给出的字段名与原因短语各写一行，同一原因只写第一
 * 次。唯一的失败是描述或输出指针为空：经 struct d3d12_texture_rules_error 交
 * 出字段与原因短语，HRESULT 为 E_INVALIDARG，输出结构不写。
 *
 * 全部是 static inline，不做系统调用、不读模块状态、不分配内存、不写日志。
 *
 * 过滤的位域照 DDI 头：位 0～1 是 mip、位 2～3 是放大、位 4～5 是缩小（都是
 * 0 最近点、1 线性，2 与 3 未用），位 6 是各向异性，位 7～8 是归约类型
 * （0 标准、1 比较、2 最小、3 最大），位 31 是窄用途的单比特过滤
 * （D3D12DDI_TEXT_1BIT_BIT）。只用 DDI 头的解码宏与过滤枚举的 40 个取值，
 * 不引 Vulkan 头：参数里的过滤类型、寻址与比较函数取与 VkFilter、
 * VkSamplerMipmapMode、VkSamplerAddressMode、VkCompareOp 相等的数值，由下面
 * 的 static_assert 核对；归约类型保留 D3D12 的四个取值（比较不是 Vulkan 的
 * 归约模式，编码时按加权平均加比较函数表达）。
 *
 * 只依赖 D3D12 DDI 头（经 d3d12_adapter.h 一并引入 windows.h、NTSTATUS 与
 * 四个 const 守卫）与 d3d12_texture_rules.h 的错误结构；不含 PanVK 与 kmod
 * 的头文件，x64 档在电脑上单测。
 *
 * 文档：D12-TEX-SAMP
 */

#ifndef D3D12_SAMPLER_RULES_H
#define D3D12_SAMPLER_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_texture_rules.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 过滤类型的两个取值：与 D3D12DDI_FILTER_TYPE、VkFilter 和
 * VkSamplerMipmapMode 的数值相等。 */
#define D3D12_SAMPLER_FILTER_POINT 0u
#define D3D12_SAMPLER_FILTER_LINEAR 1u

/* 归约类型的四个取值：D3D12DDI_FILTER_REDUCTION_TYPE 的枚举值。比较
 * （1）在 Vulkan 里不是归约模式，编码时按加权平均加比较函数表达。 */
#define D3D12_SAMPLER_REDUCTION_STANDARD 0u
#define D3D12_SAMPLER_REDUCTION_COMPARISON 1u
#define D3D12_SAMPLER_REDUCTION_MIN 2u
#define D3D12_SAMPLER_REDUCTION_MAX 3u

/* 寻址的五个取值：与 VkSamplerAddressMode 的数值相等（D3D12 的枚举值减 1，
 * 见 d3d12_sampler_address_from_d3d12）。 */
#define D3D12_SAMPLER_ADDRESS_REPEAT 0u
#define D3D12_SAMPLER_ADDRESS_MIRRORED_REPEAT 1u
#define D3D12_SAMPLER_ADDRESS_CLAMP_TO_EDGE 2u
#define D3D12_SAMPLER_ADDRESS_CLAMP_TO_BORDER 3u
#define D3D12_SAMPLER_ADDRESS_MIRROR_CLAMP_TO_EDGE 4u

/* 比较函数的八个取值：与 VkCompareOp 的数值相等（D3D12 的枚举值减 1，
 * 见 d3d12_sampler_compare_from_d3d12）。 */
#define D3D12_SAMPLER_COMPARE_NEVER 0u
#define D3D12_SAMPLER_COMPARE_LESS 1u
#define D3D12_SAMPLER_COMPARE_EQUAL 2u
#define D3D12_SAMPLER_COMPARE_LESS_EQUAL 3u
#define D3D12_SAMPLER_COMPARE_GREATER 4u
#define D3D12_SAMPLER_COMPARE_NOT_EQUAL 5u
#define D3D12_SAMPLER_COMPARE_GREATER_EQUAL 6u
#define D3D12_SAMPLER_COMPARE_ALWAYS 7u

/* 各向异性的最大取样数：D3D12 的取值范围是 D3D12_MIN_MAXANISOTROPY（0）到
 * D3D12_MAX_MAXANISOTROPY（16），硬件描述的字段收 16 以内。打开各向异性时更大
 * 的取值钳到 16（与 vkd3d-proton 相同）。 */
#define D3D12_SAMPLER_MAX_ANISOTROPY 16u

/* LOD 偏置的钳制范围，取 SDK 的 D3D12_MIP_LOD_BIAS_MIN 与 D3D12_MIP_LOD_BIAS_MAX
 * [SDK: um/d3d12.h]。DDI 头没有这两个常量，这里照抄取值。硬件的
 * LOD 偏置字段是 16 位有符号定点（8 位小数），表示得了 -16.0。 */
#define D3D12_SAMPLER_LOD_BIAS_MIN (-16.0f)
#define D3D12_SAMPLER_LOD_BIAS_MAX 15.99f

/* 采样器标志的两个已知位：整数边框色与不归一化坐标。其余位忽略，并记为
 * D3D12_SAMPLER_FIXUP_FLAGS。 */
#define D3D12_SAMPLER_FLAG_UINT_BORDER_COLOR 0x1u
#define D3D12_SAMPLER_FLAG_NON_NORMALIZED_COORDINATES 0x2u
#define D3D12_SAMPLER_FLAGS_KNOWN 0x3u

/* 换算时换成缺省值或被忽略的字段，记在 struct d3d12_sampler_params 的 fixups
 * 里，一个字段一位：
 *   - FILTER：Filter 不是过滤枚举的 40 个取值之一（含窄用途的单比特过滤）。
 *     仍然按位域解码，缩小、放大或 mip 的过滤类型取 2、3 时按最近点；
 *   - ADDRESS_U、ADDRESS_V、ADDRESS_W：寻址不在 1～5，按重复；
 *   - COMPARISON_FUNC：过滤带比较而 ComparisonFunc 不在 1～8（含新版 SDK 头里
 *     表示"无"的 0），按从不。过滤不带比较时不读这个字段；
 *   - FLAGS：Flags 有两个已知位以外的位，忽略这些位；
 *   - BORDER_COLOR：静态边框色不在 0～4，按透明黑。 */
#define D3D12_SAMPLER_FIXUP_FILTER 0x01u
#define D3D12_SAMPLER_FIXUP_ADDRESS_U 0x02u
#define D3D12_SAMPLER_FIXUP_ADDRESS_V 0x04u
#define D3D12_SAMPLER_FIXUP_ADDRESS_W 0x08u
#define D3D12_SAMPLER_FIXUP_COMPARISON_FUNC 0x10u
#define D3D12_SAMPLER_FIXUP_FLAGS 0x20u
#define D3D12_SAMPLER_FIXUP_BORDER_COLOR 0x40u
#define D3D12_SAMPLER_FIXUP_ALL 0x7Fu

/* 静态采样器的边框色取值：D3D12DDI_STATIC_BORDER_COLOR 的五个枚举值。 */
#define D3D12_SAMPLER_STATIC_BORDER_TRANSPARENT_BLACK 0u
#define D3D12_SAMPLER_STATIC_BORDER_OPAQUE_BLACK 1u
#define D3D12_SAMPLER_STATIC_BORDER_OPAQUE_WHITE 2u
#define D3D12_SAMPLER_STATIC_BORDER_OPAQUE_BLACK_UINT 3u
#define D3D12_SAMPLER_STATIC_BORDER_OPAQUE_WHITE_UINT 4u

/* 边框色的四分量：浮点与整数两种表示共用一个联合体，与
 * D3D12DDI_SAMPLER_DESC_0096 的同名字段相同。哪一份有效由
 * uint_border_color 决定（0 是浮点、1 是整数）。 */
union d3d12_sampler_border_color {
   float float_color[4];
   unsigned int_color[4];
};

/* 一次换算的结果。字段的取值与含义：
 *
 *   - filter_min、filter_mag、filter_mip：缩小、放大与 mip 三种过滤，0 是
 *     最近点、1 是线性（VkFilter 与 VkSamplerMipmapMode 的取值）。线性缩放
 *     与线性的 mip 之间没有耦合：邻级混合只由 filter_mip 决定；
 *   - reduction：D3D12 的归约类型（0 标准、1 比较、2 最小、3 最大）；
 *   - compare_enable：过滤器带比较（归约类型的比较位）。编码时启用比较函数；
 *   - compare_func：比较函数，取值与 VkCompareOp 相等（0 从不 … 7 总是）。过滤
 *     带比较时 ComparisonFunc 的 1～8 换成 0～7，其余取值按从不；过滤不带比较
 *     时恒为从不，编码不用这一项；
 *   - anisotropic：各向异性生效：过滤器是各向异性（位 6 置位且缩小与放大都是
 *     线性）并且 MaxAnisotropy 不小于 1；
 *   - max_anisotropy：生效的最大各向异性（1～16）：各向异性生效时为
 *     MaxAnisotropy 钳到 16，否则为 1。编码时只在大于 1 且各向异性生效时置各向
 *     异性算法；
 *   - lod_bias：MipLODBias，已钳到 [-16.0, 15.99]（NaN 按 0）；
 *   - min_lod、max_lod：MinLOD 与 MaxLOD 的原值，不钳制；
 *   - address_u、address_v、address_w：三种寻址，取值与 VkSamplerAddressMode
 *     相等（0 重复 … 4 镜像夹到边）；
 *   - border_color：边框色，看 uint_border_color 选 float_color 还是
 *     int_color；
 *   - uint_border_color：1 表示边框色按整数（UINT_BORDER_COLOR 位）；
 *   - non_normalized_coords：1 表示坐标不归一化（位 1）；编码时换成
 *     normalized_coordinates = 0，并照 PanVK 的做法把 W 的寻址按夹到边处理；
 *   - fixups：换成缺省值或被忽略的字段（D3D12_SAMPLER_FIXUP_* 的位），供调用
 *     方写原因行，编码不读。
 *
 * 静态采样器描述里的 ShaderRegister、RegisterSpace 与 ShaderVisibility 属
 * 根签名的登记信息，不在采样器参数里。
 */
struct d3d12_sampler_params {
   unsigned filter_min;
   unsigned filter_mag;
   unsigned filter_mip;
   unsigned reduction;
   unsigned compare_enable;
   unsigned compare_func;
   unsigned anisotropic;
   unsigned max_anisotropy;
   float lod_bias;
   float min_lod;
   float max_lod;
   unsigned address_u;
   unsigned address_v;
   unsigned address_w;
   union d3d12_sampler_border_color border_color;
   unsigned uint_border_color;
   unsigned non_normalized_coords;
   unsigned fixups;
};

_Static_assert(D3D12DDI_FILTER_TYPE_MASK == 0x3,
               "a filter type field is 2 bits");
_Static_assert(D3D12DDI_MIN_FILTER_SHIFT == 4, "the min filter is bits 4-5");
_Static_assert(D3D12DDI_MAG_FILTER_SHIFT == 2, "the mag filter is bits 2-3");
_Static_assert(D3D12DDI_MIP_FILTER_SHIFT == 0, "the mip filter is bits 0-1");
_Static_assert(D3D12DDI_FILTER_REDUCTION_TYPE_MASK == 0x3,
               "a reduction type is 2 bits");
_Static_assert(D3D12DDI_FILTER_REDUCTION_TYPE_SHIFT == 7,
               "the reduction type is bits 7-8");
_Static_assert(D3D12DDI_ANISOTROPIC_FILTERING_BIT == 0x40,
               "the anisotropic bit is bit 6");
_Static_assert(D3D12DDI_TEXT_1BIT_BIT == 0x80000000,
               "the mono filter is bit 31");
_Static_assert((unsigned)D3D12DDI_FILTER_TYPE_POINT == 0, "POINT is 0");
_Static_assert((unsigned)D3D12DDI_FILTER_TYPE_LINEAR == 1, "LINEAR is 1");
_Static_assert((unsigned)D3D12DDI_FILTER_REDUCTION_TYPE_STANDARD == 0,
               "STANDARD is 0");
_Static_assert((unsigned)D3D12DDI_FILTER_REDUCTION_TYPE_COMPARISON == 1,
               "COMPARISON is 1");
_Static_assert((unsigned)D3D12DDI_FILTER_REDUCTION_TYPE_MINIMUM == 2,
               "MINIMUM is 2");
_Static_assert((unsigned)D3D12DDI_FILTER_REDUCTION_TYPE_MAXIMUM == 3,
               "MAXIMUM is 3");
_Static_assert((unsigned)D3D12DDI_FILTER_MIN_MAG_MIP_POINT == 0x0,
               "MIN_MAG_MIP_POINT is 0");
_Static_assert((unsigned)D3D12DDI_FILTER_ANISOTROPIC == 0x55,
               "ANISOTROPIC is 0x55");
_Static_assert((unsigned)D3D12DDI_FILTER_COMPARISON_ANISOTROPIC == 0xd5,
               "COMPARISON_ANISOTROPIC is 0xd5");
_Static_assert((unsigned)D3D12DDI_FILTER_MINIMUM_ANISOTROPIC == 0x155,
               "MINIMUM_ANISOTROPIC is 0x155");
_Static_assert((unsigned)D3D12DDI_FILTER_MAXIMUM_ANISOTROPIC == 0x1d5,
               "MAXIMUM_ANISOTROPIC is 0x1d5");
_Static_assert((unsigned)D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP == 1,
               "WRAP is 1");
_Static_assert((unsigned)D3D12DDI_TEXTURE_ADDRESS_MODE_MIRROR == 2,
               "MIRROR is 2");
_Static_assert((unsigned)D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP == 3,
               "CLAMP is 3");
_Static_assert((unsigned)D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER == 4,
               "BORDER is 4");
_Static_assert((unsigned)D3D12DDI_TEXTURE_ADDRESS_MODE_MIRRORONCE == 5,
               "MIRRORONCE is 5");
_Static_assert((unsigned)D3D12DDI_COMPARISON_FUNC_NEVER == 1,
               "NEVER is 1");
_Static_assert((unsigned)D3D12DDI_COMPARISON_FUNC_LESS == 2, "LESS is 2");
_Static_assert((unsigned)D3D12DDI_COMPARISON_FUNC_EQUAL == 3, "EQUAL is 3");
_Static_assert((unsigned)D3D12DDI_COMPARISON_FUNC_LESS_EQUAL == 4,
               "LESS_EQUAL is 4");
_Static_assert((unsigned)D3D12DDI_COMPARISON_FUNC_GREATER == 5,
               "GREATER is 5");
_Static_assert((unsigned)D3D12DDI_COMPARISON_FUNC_NOT_EQUAL == 6,
               "NOT_EQUAL is 6");
_Static_assert((unsigned)D3D12DDI_COMPARISON_FUNC_GREATER_EQUAL == 7,
               "GREATER_EQUAL is 7");
_Static_assert((unsigned)D3D12DDI_COMPARISON_FUNC_ALWAYS == 8,
               "ALWAYS is 8");
_Static_assert((unsigned)D3D12DDI_SAMPLER_FLAG_NONE == 0x0, "NONE is 0");
_Static_assert((unsigned)D3D12DDI_SAMPLER_FLAG_UINT_BORDER_COLOR == 0x1,
               "UINT_BORDER_COLOR is 0x1");
_Static_assert((unsigned)D3D12DDI_SAMPLER_FLAG_NON_NORMALIZED_COORDINATES ==
                  0x2,
               "NON_NORMALIZED_COORDINATES is 0x2");
_Static_assert((unsigned)D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK == 0,
               "TRANSPARENT_BLACK is 0");
_Static_assert((unsigned)D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK == 1,
               "OPAQUE_BLACK is 1");
_Static_assert((unsigned)D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE == 2,
               "OPAQUE_WHITE is 2");
_Static_assert((unsigned)D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK_UINT == 3,
               "OPAQUE_BLACK_UINT is 3");
_Static_assert((unsigned)D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE_UINT == 4,
               "OPAQUE_WHITE_UINT is 4");
_Static_assert(sizeof(float) == 4, "a border color component is 4 bytes");
_Static_assert(sizeof(D3D12DDI_SAMPLER_DESC_0096) == 56,
               "the 0096 sampler description is 56 bytes");
_Static_assert(offsetof(D3D12DDI_SAMPLER_DESC_0096, Filter) == 0,
               "Filter is at 0");
_Static_assert(offsetof(D3D12DDI_SAMPLER_DESC_0096, AddressU) == 4,
               "AddressU is at 4");
_Static_assert(offsetof(D3D12DDI_SAMPLER_DESC_0096, MipLODBias) == 16,
               "MipLODBias is at 16");
_Static_assert(offsetof(D3D12DDI_SAMPLER_DESC_0096, MaxAnisotropy) == 20,
               "MaxAnisotropy is at 20");
_Static_assert(offsetof(D3D12DDI_SAMPLER_DESC_0096, ComparisonFunc) == 24,
               "ComparisonFunc is at 24");
_Static_assert(offsetof(D3D12DDI_SAMPLER_DESC_0096, FloatBorderColor) == 28,
               "the border color is at 28");
_Static_assert(offsetof(D3D12DDI_SAMPLER_DESC_0096, MinLOD) == 44,
               "MinLOD is at 44");
_Static_assert(offsetof(D3D12DDI_SAMPLER_DESC_0096, MaxLOD) == 48,
               "MaxLOD is at 48");
_Static_assert(offsetof(D3D12DDI_SAMPLER_DESC_0096, Flags) == 52,
               "Flags is at 52");
_Static_assert(sizeof(D3D12DDI_STATIC_SAMPLER_0100) == 56,
               "the 0100 static sampler is 56 bytes");
_Static_assert(offsetof(D3D12DDI_STATIC_SAMPLER_0100, BorderColor) == 28,
               "the static border color is at 28");
_Static_assert(offsetof(D3D12DDI_STATIC_SAMPLER_0100, MinLOD) == 32,
               "the static MinLOD is at 32");
_Static_assert(offsetof(D3D12DDI_STATIC_SAMPLER_0100, MaxLOD) == 36,
               "the static MaxLOD is at 36");
_Static_assert(offsetof(D3D12DDI_STATIC_SAMPLER_0100, ShaderRegister) == 40,
               "ShaderRegister is at 40");
_Static_assert(offsetof(D3D12DDI_STATIC_SAMPLER_0100, RegisterSpace) == 44,
               "RegisterSpace is at 44");
_Static_assert(offsetof(D3D12DDI_STATIC_SAMPLER_0100, ShaderVisibility) == 48,
               "ShaderVisibility is at 48");
_Static_assert(offsetof(D3D12DDI_STATIC_SAMPLER_0100, Flags) == 52,
               "the static Flags is at 52");

/* 过滤器是否各向异性：位 6 置位且缩小与放大都是线性（DDI 头的
 * D3D12DDI_DECODE_IS_ANISOTROPIC_FILTER，vkd3d-proton 用同一判定）。 */
static inline unsigned
d3d12_sampler_filter_is_anisotropic(unsigned filter)
{
   return D3D12DDI_DECODE_IS_ANISOTROPIC_FILTER(filter) ? 1u : 0u;
}

/* 过滤取值是否在头文件过滤枚举的 40 个之内。位域上能拼出但枚举没有的取值
 * （例如只有各向异性位、没有线性的缩小与放大）、窄用途的单比特过滤与表外值
 * 都不在其内；换算仍然按位域解码，只把这一字段记进 fixups。 */
static inline bool
d3d12_sampler_filter_known(unsigned filter)
{
   switch (filter) {
   case D3D12DDI_FILTER_MIN_MAG_MIP_POINT:
   case D3D12DDI_FILTER_MIN_MAG_POINT_MIP_LINEAR:
   case D3D12DDI_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT:
   case D3D12DDI_FILTER_MIN_POINT_MAG_MIP_LINEAR:
   case D3D12DDI_FILTER_MIN_LINEAR_MAG_MIP_POINT:
   case D3D12DDI_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR:
   case D3D12DDI_FILTER_MIN_MAG_LINEAR_MIP_POINT:
   case D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR:
   case D3D12DDI_FILTER_MIN_MAG_ANISOTROPIC_MIP_POINT:
   case D3D12DDI_FILTER_ANISOTROPIC:
   case D3D12DDI_FILTER_COMPARISON_MIN_MAG_MIP_POINT:
   case D3D12DDI_FILTER_COMPARISON_MIN_MAG_POINT_MIP_LINEAR:
   case D3D12DDI_FILTER_COMPARISON_MIN_POINT_MAG_LINEAR_MIP_POINT:
   case D3D12DDI_FILTER_COMPARISON_MIN_POINT_MAG_MIP_LINEAR:
   case D3D12DDI_FILTER_COMPARISON_MIN_LINEAR_MAG_MIP_POINT:
   case D3D12DDI_FILTER_COMPARISON_MIN_LINEAR_MAG_POINT_MIP_LINEAR:
   case D3D12DDI_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT:
   case D3D12DDI_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR:
   case D3D12DDI_FILTER_COMPARISON_MIN_MAG_ANISOTROPIC_MIP_POINT:
   case D3D12DDI_FILTER_COMPARISON_ANISOTROPIC:
   case D3D12DDI_FILTER_MINIMUM_MIN_MAG_MIP_POINT:
   case D3D12DDI_FILTER_MINIMUM_MIN_MAG_POINT_MIP_LINEAR:
   case D3D12DDI_FILTER_MINIMUM_MIN_POINT_MAG_LINEAR_MIP_POINT:
   case D3D12DDI_FILTER_MINIMUM_MIN_POINT_MAG_MIP_LINEAR:
   case D3D12DDI_FILTER_MINIMUM_MIN_LINEAR_MAG_MIP_POINT:
   case D3D12DDI_FILTER_MINIMUM_MIN_LINEAR_MAG_POINT_MIP_LINEAR:
   case D3D12DDI_FILTER_MINIMUM_MIN_MAG_LINEAR_MIP_POINT:
   case D3D12DDI_FILTER_MINIMUM_MIN_MAG_MIP_LINEAR:
   case D3D12DDI_FILTER_MINIMUM_MIN_MAG_ANISOTROPIC_MIP_POINT:
   case D3D12DDI_FILTER_MINIMUM_ANISOTROPIC:
   case D3D12DDI_FILTER_MAXIMUM_MIN_MAG_MIP_POINT:
   case D3D12DDI_FILTER_MAXIMUM_MIN_MAG_POINT_MIP_LINEAR:
   case D3D12DDI_FILTER_MAXIMUM_MIN_POINT_MAG_LINEAR_MIP_POINT:
   case D3D12DDI_FILTER_MAXIMUM_MIN_POINT_MAG_MIP_LINEAR:
   case D3D12DDI_FILTER_MAXIMUM_MIN_LINEAR_MAG_MIP_POINT:
   case D3D12DDI_FILTER_MAXIMUM_MIN_LINEAR_MAG_POINT_MIP_LINEAR:
   case D3D12DDI_FILTER_MAXIMUM_MIN_MAG_LINEAR_MIP_POINT:
   case D3D12DDI_FILTER_MAXIMUM_MIN_MAG_MIP_LINEAR:
   case D3D12DDI_FILTER_MAXIMUM_MIN_MAG_ANISOTROPIC_MIP_POINT:
   case D3D12DDI_FILTER_MAXIMUM_ANISOTROPIC:
      return true;
   default:
      return false;
   }
}

/* 一个过滤类型字段（2 位）的换算：0 最近点、1 线性，2 与 3 没有定义，按最近
 * 点（vkd3d-proton 的 vk_filter_from_d3d12 与 vk_mipmap_mode_from_d3d12）。 */
static inline unsigned
d3d12_sampler_filter_type(unsigned type)
{
   return type == D3D12_SAMPLER_FILTER_LINEAR ? D3D12_SAMPLER_FILTER_LINEAR
                                               : D3D12_SAMPLER_FILTER_POINT;
}

/* 单种寻址的换算：D3D12 的枚举值 1～5 换成与 VkSamplerAddressMode 相等的
 * 0～4，表外取值按重复（vkd3d-proton 的 vk_address_mode_from_d3d12）。 */
static inline unsigned
d3d12_sampler_address_from_d3d12(unsigned mode)
{
   return mode >= 1 && mode <= 5 ? mode - 1 : D3D12_SAMPLER_ADDRESS_REPEAT;
}

/* 比较函数的换算：D3D12 的枚举值 1～8 换成与 VkCompareOp 相等的 0～7，其余
 * 取值（含新版 SDK 头里表示"无"的 0）按从不（vkd3d-proton 的
 * vk_compare_op_from_d3d12）。 */
static inline unsigned
d3d12_sampler_compare_from_d3d12(unsigned func)
{
   return func >= 1 && func <= 8 ? func - 1 : D3D12_SAMPLER_COMPARE_NEVER;
}

/* LOD 偏置的钳制：超出 [-16.0, 15.99] 的取值钳到边界，两个无穷因此落在边界
 * 上；NaN 不能比较，按 0 处理（模块文档 samplers/design.md 的"规则"）。 */
static inline float
d3d12_sampler_clamp_lod_bias(float bias)
{
   if (bias >= D3D12_SAMPLER_LOD_BIAS_MAX)
      return D3D12_SAMPLER_LOD_BIAS_MAX;
   if (bias <= D3D12_SAMPLER_LOD_BIAS_MIN)
      return D3D12_SAMPLER_LOD_BIAS_MIN;
   if (bias != bias)
      return 0.0f;
   return bias;
}

/* fixups 里一位对应的字段名与原因短语（英文，调用方直接写进日志行）。bit 不是
 * 恰好一位 D3D12_SAMPLER_FIXUP_* 时返回 false，两个输出不写。 */
static inline bool
d3d12_sampler_fixup_field(unsigned bit, const char **field,
                          const char **reason)
{
   switch (bit) {
   case D3D12_SAMPLER_FIXUP_FILTER:
      *field = "Filter";
      *reason = "is not a D3D12 filter value, decoded by its bit fields "
                "with undefined filter types as point";
      return true;
   case D3D12_SAMPLER_FIXUP_ADDRESS_U:
      *field = "AddressU";
      *reason = "is not a texture address mode, WRAP is used";
      return true;
   case D3D12_SAMPLER_FIXUP_ADDRESS_V:
      *field = "AddressV";
      *reason = "is not a texture address mode, WRAP is used";
      return true;
   case D3D12_SAMPLER_FIXUP_ADDRESS_W:
      *field = "AddressW";
      *reason = "is not a texture address mode, WRAP is used";
      return true;
   case D3D12_SAMPLER_FIXUP_COMPARISON_FUNC:
      *field = "ComparisonFunc";
      *reason = "is not in 1..8 with a comparison filter, NEVER is used";
      return true;
   case D3D12_SAMPLER_FIXUP_FLAGS:
      *field = "Flags";
      *reason = "has unknown bits, they are ignored";
      return true;
   case D3D12_SAMPLER_FIXUP_BORDER_COLOR:
      *field = "BorderColor";
      *reason = "is not a static border color, TRANSPARENT_BLACK is used";
      return true;
   default:
      return false;
   }
}

/* 两张描述共有字段的换算：过滤、三种寻址、比较函数、最大各向异性、LOD 与
 * Flags。写 params 的全部字段，边框色除外（两张描述的边框色写法不同，由调用方
 * 写）；fixups 从 0 起记下本函数换成缺省值的字段。
 *
 *   - Filter 不在 40 个取值之内时记 FILTER，仍然按位域解码：缩小、放大、mip
 *     三个过滤类型的 2 与 3 按最近点，归约的四个取值都有定义；
 *   - 三种寻址不在 1～5 时各记一位，按重复；
 *   - 过滤带比较时 ComparisonFunc 的 1～8 换成 0～7，其余取值记
 *     COMPARISON_FUNC、按从不；过滤不带比较时不读这个字段，compare_func 为从
 *     不。开发板实测，各向异性过滤的静态采样器带 0 时驱动收到的就是 0；WARP
 *     实测，比较过滤带 0 的表内采样器运行时仍然交给驱动；
 *   - 过滤是各向异性时，MaxAnisotropy 为 0 关掉各向异性（vkd3d-proton 按
 *     maxAnisotropy < 1 关），大于 16 钳到 16。过滤不是各向异性时不读这个字段，
 *     开发板实测，点过滤的采样器写 1 时驱动收到的是 0；
 *   - MipLODBias 钳到 [-16.0, 15.99]；MinLOD 与 MaxLOD 原样交给编码；
 *   - Flags 的未知位记 FLAGS、忽略。 */
static inline void
d3d12_sampler_params_common(unsigned filter, unsigned address_u,
                            unsigned address_v, unsigned address_w,
                            float mip_lod_bias, unsigned max_anisotropy,
                            unsigned comparison_func, float min_lod,
                            float max_lod, unsigned flags,
                            struct d3d12_sampler_params *params)
{
   unsigned fixups = 0;

   if (!d3d12_sampler_filter_known(filter))
      fixups |= D3D12_SAMPLER_FIXUP_FILTER;
   if (address_u < 1 || address_u > 5)
      fixups |= D3D12_SAMPLER_FIXUP_ADDRESS_U;
   if (address_v < 1 || address_v > 5)
      fixups |= D3D12_SAMPLER_FIXUP_ADDRESS_V;
   if (address_w < 1 || address_w > 5)
      fixups |= D3D12_SAMPLER_FIXUP_ADDRESS_W;
   if ((flags & ~D3D12_SAMPLER_FLAGS_KNOWN) != 0)
      fixups |= D3D12_SAMPLER_FIXUP_FLAGS;

   params->filter_min =
      d3d12_sampler_filter_type((unsigned)D3D12DDI_DECODE_MIN_FILTER(filter));
   params->filter_mag =
      d3d12_sampler_filter_type((unsigned)D3D12DDI_DECODE_MAG_FILTER(filter));
   params->filter_mip =
      d3d12_sampler_filter_type((unsigned)D3D12DDI_DECODE_MIP_FILTER(filter));
   params->reduction = (unsigned)D3D12DDI_DECODE_FILTER_REDUCTION(filter);

   params->compare_enable =
      D3D12DDI_DECODE_IS_COMPARISON_FILTER(filter) ? 1u : 0u;
   params->compare_func = D3D12_SAMPLER_COMPARE_NEVER;
   if (params->compare_enable) {
      if (comparison_func < 1 || comparison_func > 8)
         fixups |= D3D12_SAMPLER_FIXUP_COMPARISON_FUNC;
      params->compare_func = d3d12_sampler_compare_from_d3d12(comparison_func);
   }

   params->anisotropic =
      d3d12_sampler_filter_is_anisotropic(filter) && max_anisotropy >= 1 ? 1u
                                                                          : 0u;
   params->max_anisotropy = 1;
   if (params->anisotropic)
      params->max_anisotropy = max_anisotropy < D3D12_SAMPLER_MAX_ANISOTROPY
                                  ? max_anisotropy
                                  : D3D12_SAMPLER_MAX_ANISOTROPY;

   params->lod_bias = d3d12_sampler_clamp_lod_bias(mip_lod_bias);
   params->min_lod = min_lod;
   params->max_lod = max_lod;
   params->address_u = d3d12_sampler_address_from_d3d12(address_u);
   params->address_v = d3d12_sampler_address_from_d3d12(address_v);
   params->address_w = d3d12_sampler_address_from_d3d12(address_w);
   params->non_normalized_coords =
      (flags & D3D12_SAMPLER_FLAG_NON_NORMALIZED_COORDINATES) != 0 ? 1u : 0u;
   params->fixups = fixups;
}

/* 静态采样器的边框色换进参数：五个枚举值各写四个分量与整数标志，表外取值
 * 写透明黑（vkd3d-proton 的 vk_static_border_color_from_d3d12）并记
 * BORDER_COLOR。 */
static inline void
d3d12_sampler_static_border_color(unsigned color,
                                  struct d3d12_sampler_params *params)
{
   unsigned i;

   params->uint_border_color = 0;
   for (i = 0; i < 4; i++)
      params->border_color.float_color[i] = 0.0f;

   switch (color) {
   case D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK:
      break;
   case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK:
      params->border_color.float_color[3] = 1.0f;
      break;
   case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE:
      for (i = 0; i < 4; i++)
         params->border_color.float_color[i] = 1.0f;
      break;
   case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK_UINT:
      params->uint_border_color = 1;
      params->border_color.int_color[0] = 0;
      params->border_color.int_color[1] = 0;
      params->border_color.int_color[2] = 0;
      params->border_color.int_color[3] = 1;
      break;
   case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE_UINT:
      params->uint_border_color = 1;
      for (i = 0; i < 4; i++)
         params->border_color.int_color[i] = 1;
      break;
   default:
      params->fixups |= D3D12_SAMPLER_FIXUP_BORDER_COLOR;
      break;
   }
}

/* 动态采样器描述的换算（D3D12DDI_SAMPLER_DESC_0096，pfnCreateSampler 的参
 * 数）。desc 与 out 都非空时返回 1，*out 写全（含 fixups）；任一为空时返回 0，
 * *out 不写，err 非空时写出字段、原因与 E_INVALIDARG。
 *
 * 共有字段按 d3d12_sampler_params_common；边框色按 UINT_BORDER_COLOR 位取整数
 * 或浮点那一份，四个分量原样收下。 */
static inline int
d3d12_sampler_params_from_desc(const D3D12DDI_SAMPLER_DESC_0096 *desc,
                               struct d3d12_sampler_params *out,
                               struct d3d12_texture_rules_error *err)
{
   struct d3d12_sampler_params params;
   unsigned i;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (out == NULL) {
      d3d12_texture_rules_reject(err, "out", 0, "is NULL", E_INVALIDARG);
      return 0;
   }

   d3d12_sampler_params_common(
      (unsigned)desc->Filter, (unsigned)desc->AddressU,
      (unsigned)desc->AddressV, (unsigned)desc->AddressW, desc->MipLODBias,
      desc->MaxAnisotropy, (unsigned)desc->ComparisonFunc, desc->MinLOD,
      desc->MaxLOD, (unsigned)desc->Flags, &params);
   params.uint_border_color =
      ((unsigned)desc->Flags & D3D12_SAMPLER_FLAG_UINT_BORDER_COLOR) != 0 ? 1u
                                                                          : 0u;
   if (params.uint_border_color) {
      for (i = 0; i < 4; i++)
         params.border_color.int_color[i] = desc->UintBorderColor[i];
   } else {
      for (i = 0; i < 4; i++)
         params.border_color.float_color[i] = desc->FloatBorderColor[i];
   }

   *out = params;
   return 1;
}

/* 静态采样器描述的换算（D3D12DDI_STATIC_SAMPLER_0100，根签名里的副本）。
 * 返回值与输出的规则同 d3d12_sampler_params_from_desc。
 *
 * 与动态采样器的差别只有边框色：静态采样器给的是
 * D3D12DDI_STATIC_BORDER_COLOR 的五个枚举值，换成四个分量与整数标志，表外
 * 取值按透明黑。ShaderRegister、RegisterSpace 与 ShaderVisibility 不参与换算。 */
static inline int
d3d12_sampler_params_from_static(const D3D12DDI_STATIC_SAMPLER_0100 *desc,
                                 struct d3d12_sampler_params *out,
                                 struct d3d12_texture_rules_error *err)
{
   struct d3d12_sampler_params params;

   if (desc == NULL) {
      d3d12_texture_rules_reject(err, "desc", 0, "is NULL", E_INVALIDARG);
      return 0;
   }
   if (out == NULL) {
      d3d12_texture_rules_reject(err, "out", 0, "is NULL", E_INVALIDARG);
      return 0;
   }

   d3d12_sampler_params_common(
      (unsigned)desc->Filter, (unsigned)desc->AddressU,
      (unsigned)desc->AddressV, (unsigned)desc->AddressW, desc->MipLODBias,
      desc->MaxAnisotropy, (unsigned)desc->ComparisonFunc, desc->MinLOD,
      desc->MaxLOD, (unsigned)desc->Flags, &params);
   d3d12_sampler_static_border_color((unsigned)desc->BorderColor, &params);

   *out = params;
   return 1;
}

#endif /* D3D12_SAMPLER_RULES_H */
