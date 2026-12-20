/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 采样器的硬件描述符（模块文档 rk3588gpu-win/docs/d3d12/textures/samplers/ 的"编码"）。
 *
 * 本文件按 -DPAN_ARCH=10、12、13 各编一份，符号由 d3d12_per_arch() 加后缀。
 * pack_sampler 填进 d3d12_vX_arch.c 的函数表，调用方经 d3d12_arch_get() 取表。
 *
 * 输入是 d3d12_sampler_rules.h 的 struct d3d12_sampler_params：过滤、寻址、
 * 比较、归约、各向异性、LOD 与边框色都已换算（表外取值已换成缺省值），本文
 * 件不再读 DDI 描述。
 * 编码照 PanVK 的 panvk_sampler_fill_desc（mesa 的
 * src/panfrost/vulkan/panvk_vX_sampler.c）：缩小的最近点写 minify_nearest、
 * 放大的写 magnify_nearest，mip 的线性写 Trilinear；坐标按归一化标志反写；
 * LOD 偏置、最小与最大 LOD 原样交给定点转换；三种寻址按 Wrap Mode 的枚举值
 * 写，不归一化坐标时 R 的寻址按夹到边；比较函数取 VkCompareOp 的顺序再翻转
 * （硬件的比较方向与枚举相反，PanVK 的 pan_flip_compare_func 做同一件事）；
 * 过滤带比较时写比较函数，不带时写 Never；归约按 Reduction Mode 写，比较按
 * 加权平均加比较函数表达；各向异性算法只在过滤是各向异性且最大各向异性大于
 * 1 时置位，其余保持 Isotropic；边框色的四个分量写 32 位原值。
 *
 * 三个架构的 Sampler 结构在 genxml 的 v10、v12、v13.xml 里逐字段相同（8 字、
 * 32 字节），本文件因此不含按架构的分支。
 *
 * 文档：D12-TEX-SAMP
 */

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"
#include "d3d12_sampler_rules.h"

#include "pan_encoder.h"

#include <stdint.h>
#include <string.h>

static_assert(sizeof(struct mali_sampler_packed) ==
                 D3D12_BIND_HW_DESCRIPTOR_BYTES,
              "sampler descriptor must be 32 bytes");

/* 比较函数的参数取值与 VkCompareOp 相等，pack_sampler 直接转成 enum mali_func
 * 再翻转。genxml 的 Func 枚举须与参数同序，否则比较方向会出错；下面按低四位与
 * 高四位各核一次。 */
static_assert((unsigned)D3D12_SAMPLER_COMPARE_NEVER == (unsigned)MALI_FUNC_NEVER &&
                 (unsigned)D3D12_SAMPLER_COMPARE_LESS == (unsigned)MALI_FUNC_LESS &&
                 (unsigned)D3D12_SAMPLER_COMPARE_EQUAL == (unsigned)MALI_FUNC_EQUAL &&
                 (unsigned)D3D12_SAMPLER_COMPARE_LESS_EQUAL == (unsigned)MALI_FUNC_LEQUAL,
              "compare values 0 to 3 keep VkCompareOp's order");
static_assert((unsigned)D3D12_SAMPLER_COMPARE_GREATER == (unsigned)MALI_FUNC_GREATER &&
                 (unsigned)D3D12_SAMPLER_COMPARE_NOT_EQUAL == (unsigned)MALI_FUNC_NOT_EQUAL &&
                 (unsigned)D3D12_SAMPLER_COMPARE_GREATER_EQUAL == (unsigned)MALI_FUNC_GEQUAL &&
                 (unsigned)D3D12_SAMPLER_COMPARE_ALWAYS == (unsigned)MALI_FUNC_ALWAYS,
              "compare values 4 to 7 keep VkCompareOp's order");

/* 参数里的寻址（与 VkSamplerAddressMode 相等的 0～4）换成本架构的 Wrap Mode
 * 枚举值。规则头只交出 0～4，default 分支只防编码被直接调用时的越界取值。 */
static enum mali_wrap_mode
d3d12_sampler_wrap_mode(unsigned address)
{
   switch (address) {
   case D3D12_SAMPLER_ADDRESS_REPEAT:
      return MALI_WRAP_MODE_REPEAT;
   case D3D12_SAMPLER_ADDRESS_MIRRORED_REPEAT:
      return MALI_WRAP_MODE_MIRRORED_REPEAT;
   case D3D12_SAMPLER_ADDRESS_CLAMP_TO_EDGE:
      return MALI_WRAP_MODE_CLAMP_TO_EDGE;
   case D3D12_SAMPLER_ADDRESS_CLAMP_TO_BORDER:
      return MALI_WRAP_MODE_CLAMP_TO_BORDER;
   case D3D12_SAMPLER_ADDRESS_MIRROR_CLAMP_TO_EDGE:
      return MALI_WRAP_MODE_MIRRORED_CLAMP_TO_EDGE;
   default:
      return MALI_WRAP_MODE_CLAMP_TO_EDGE;
   }
}

/* mip 过滤换成本架构的 Mipmap Mode。0 是最近点，1 是线性（相邻两级混合，
 * PanVK 的写法是 Trilinear）。 */
static enum mali_mipmap_mode
d3d12_sampler_mipmap_mode(unsigned filter_mip)
{
   return filter_mip == D3D12_SAMPLER_FILTER_LINEAR
             ? MALI_MIPMAP_MODE_TRILINEAR
             : MALI_MIPMAP_MODE_NEAREST;
}

/* 归约类型换成本架构的 Reduction Mode。比较不是 Vulkan 的归约模式，写加权
 * 平均，比较由比较函数表达。 */
static enum mali_reduction_mode
d3d12_sampler_reduction_mode(unsigned reduction)
{
   switch (reduction) {
   case D3D12_SAMPLER_REDUCTION_MIN:
      return MALI_REDUCTION_MODE_MINIMUM;
   case D3D12_SAMPLER_REDUCTION_MAX:
      return MALI_REDUCTION_MODE_MAXIMUM;
   default:
      return MALI_REDUCTION_MODE_AVERAGE;
   }
}

/* 边框色的一个分量。整数边框色直接取整数；浮点边框色取该浮点数的 32 位
 * 表示（描述符的字段是 uint/float 两用）。 */
static uint32_t
d3d12_sampler_border_color(const struct d3d12_sampler_params *params,
                           unsigned component)
{
   float f;
   uint32_t bits;

   if (params->uint_border_color)
      return params->border_color.int_color[component];

   f = params->border_color.float_color[component];
   memcpy(&bits, &f, sizeof(bits));
   return bits;
}

void
d3d12_per_arch(pack_sampler)(const struct d3d12_sampler_params *params,
                             void *out)
{
   struct mali_sampler_packed *packed = out;

   pan_pack(packed, SAMPLER, cfg) {
      cfg.magnify_nearest = params->filter_mag == D3D12_SAMPLER_FILTER_POINT;
      cfg.minify_nearest = params->filter_min == D3D12_SAMPLER_FILTER_POINT;
      cfg.mipmap_mode = d3d12_sampler_mipmap_mode(params->filter_mip);
      cfg.normalized_coordinates = params->non_normalized_coords == 0;

      /* PanVK 对整数数组下标不写夹到范围（缺省是写），越界下标因此按硬件
       * 的缺省行为取 0，与 D3D12 的越界取样一致。 */
      cfg.clamp_integer_array_indices = false;

      /* 缩小与放大都是最近点时关掉就近取偶：归一化坐标先换成定点，取偶会
       * 把每个纹素上边界 2^-9 范围内的坐标舍入到下一个纹素。PanVK 只为这一
       * 组合关掉它，其余保持缺省的取偶。 */
      if (params->filter_min == D3D12_SAMPLER_FILTER_POINT &&
          params->filter_mag == D3D12_SAMPLER_FILTER_POINT)
         cfg.round_to_nearest_even = false;

      cfg.lod_bias = params->lod_bias;
      cfg.minimum_lod = params->min_lod;
      cfg.maximum_lod = params->max_lod;
      cfg.wrap_mode_s = d3d12_sampler_wrap_mode(params->address_u);
      cfg.wrap_mode_t = d3d12_sampler_wrap_mode(params->address_v);

      /* 不归一化坐标只许一维与二维视图，W 的寻址被忽略。PanVK 在这一位置
       * 写夹到边，本项相同。 */
      cfg.wrap_mode_r = params->non_normalized_coords
                           ? MALI_WRAP_MODE_CLAMP_TO_EDGE
                           : d3d12_sampler_wrap_mode(params->address_w);

      /* D3D12 的采样器没有关闭无缝立方的开关，与 PanVK 的缺省相同。 */
      cfg.seamless_cube_map = true;

      /* 描述里没有比较时写 Never；带比较时按 VkCompareOp 的顺序取，再翻转
       * 成硬件的方向（PanVK 的 pan_flip_compare_func）。 */
      cfg.compare_function =
         params->compare_enable
            ? pan_flip_compare_func((enum mali_func)params->compare_func)
            : MALI_FUNC_NEVER;

      cfg.border_color_r = d3d12_sampler_border_color(params, 0);
      cfg.border_color_g = d3d12_sampler_border_color(params, 1);
      cfg.border_color_b = d3d12_sampler_border_color(params, 2);
      cfg.border_color_a = d3d12_sampler_border_color(params, 3);

      cfg.reduction_mode = d3d12_sampler_reduction_mode(params->reduction);

      /* 各向异性算法只在过滤是各向异性且最大各向异性大于 1 时置位。最大
       * 各向异性的字段存取值减 1，其余情况保持缺省的 1（编码为 0）。 */
      if (params->anisotropic && params->max_anisotropy > 1) {
         cfg.maximum_anisotropy = params->max_anisotropy;
         cfg.lod_algorithm = MALI_LOD_ALGORITHM_ANISOTROPIC;
      }
   }
}
