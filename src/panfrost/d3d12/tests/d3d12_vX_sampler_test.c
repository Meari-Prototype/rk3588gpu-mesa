/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 采样器硬件编码的单测（meson test，套件 d3d12，名称 D12-TEX-SAMP (encode v10)、
 * (encode v12)、(encode v13)）。
 *
 * 本文件按 -DPAN_ARCH=10、12、13 各编一份。每份经 d3d12_arch_get(PAN_ARCH)
 * 取本架构的函数表，先用 d3d12_sampler_rules.h 的换算把 DDI 描述换成采样器
 * 参数，再由 pack_sampler 编出 32 字节的 Sampler，最后用本架构的 genxml 解包
 * 逐字段核对。期望值按 PanVK 的 panvk_sampler_fill_desc 的口径写出（mesa 的
 * src/panfrost/vulkan/panvk_vX_sampler.c）：缩小的最近点写 minify_nearest、
 * 放大的写 magnify_nearest，mip 的线性写 Trilinear，两者都是最近点时关掉
 * round_to_nearest_even；比较函数取 VkCompareOp 的顺序再翻转成硬件的方向，
 * 不带比较时写 Never；归约按 D3D12 的四个取值写，比较写加权平均；各向异性
 * 算法只在过滤是各向异性且最大各向异性大于 1 时置位，其余写 Isotropic 与
 * 最大各向异性 1；边框色的四个分量写 32 位原值。
 *
 * 输入：限制：开发板上采样器入口尚无实收参数，因此按 DDI 头逐个取值：过滤的十个组合 × 四个归约类型共 40 个
 * 取值；寻址的五个取值；比较函数的八个取值；各向异性的 1、2、4、16；LOD
 * 偏置的 0、1.5、-2.25、±15.99、±100、正负无穷与 NaN；最小与最大 LOD 的
 * 0、1.5、15、31.5、100、-1、-0.25、正负无穷与 NaN；边框色的浮点与整数两份，
 * 以及静态采样器的五个枚举。
 * 文档：D12-TEX-SAMP
 */

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"
#include "d3d12_sampler_rules.h"

#include "pan_encoder.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                    \
         fails++;                                                              \
      }                                                                        \
   } while (0)

static const struct d3d12_arch_funcs *
funcs_for_this_arch(void)
{
   return d3d12_arch_get(PAN_ARCH);
}

/* 浮点数的 32 位表示，边框色的浮点那一份要按位核对。 */
static uint32_t
float_bits(float f)
{
   uint32_t bits;

   memcpy(&bits, &f, sizeof(bits));
   return bits;
}

/* 动态采样器描述的缺省值：全部线性、三种寻址夹到边、无比较、无各向异性、
 * 边框色全 0。各用例只改要核的字段。 */
static void
desc_init(D3D12DDI_SAMPLER_DESC_0096 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   desc->AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->MipLODBias = 0.0f;
   desc->MaxAnisotropy = 1;
   desc->ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   desc->MinLOD = 0.0f;
   desc->MaxLOD = 15.0f;
   desc->Flags = D3D12DDI_SAMPLER_FLAG_NONE;
}

/* 静态采样器描述的缺省值，与动态采样器一致。 */
static void
static_desc_init(D3D12DDI_STATIC_SAMPLER_0100 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   desc->AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc->MipLODBias = 0.0f;
   desc->MaxAnisotropy = 1;
   desc->ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   desc->BorderColor = D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
   desc->MinLOD = 0.0f;
   desc->MaxLOD = 15.0f;
   desc->ShaderRegister = 0;
   desc->RegisterSpace = 0;
   desc->ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   desc->Flags = D3D12DDI_SAMPLER_FLAG_NONE;
}

/* 经本架构的表编码一组参数并解包。输出先填 0xa5，确认每个字都由打包写入。 */
static int
pack_params(const struct d3d12_sampler_params *params,
            uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES],
            struct MALI_SAMPLER *out)
{
   const struct d3d12_arch_funcs *funcs = funcs_for_this_arch();

   if (funcs == NULL || funcs->pack_sampler == NULL) {
      CHECK(0);
      return 0;
   }

   memset(raw, 0xa5, D3D12_BIND_HW_DESCRIPTOR_BYTES);
   funcs->pack_sampler(params, raw);
   pan_unpack((const struct mali_sampler_packed *)raw, SAMPLER, desc);
   *out = desc;
   return 1;
}

/* 动态采样器描述：换算与校验，之后编码并解包。 */
static int
encode_desc(const D3D12DDI_SAMPLER_DESC_0096 *desc,
            uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES],
            struct MALI_SAMPLER *out)
{
   struct d3d12_sampler_params params;
   struct d3d12_texture_rules_error err;

   if (!d3d12_sampler_params_from_desc(desc, &params, &err)) {
      fprintf(stderr, "FAIL: params_from_desc rejected %s\n",
              err.field ? err.field : "(no field)");
      fails++;
      return 0;
   }
   return pack_params(&params, raw, out);
}

/* 静态采样器描述：换算与校验，之后编码并解包。 */
static int
encode_static_desc(const D3D12DDI_STATIC_SAMPLER_0100 *desc,
                   uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES],
                   struct MALI_SAMPLER *out)
{
   struct d3d12_sampler_params params;
   struct d3d12_texture_rules_error err;

   if (!d3d12_sampler_params_from_static(desc, &params, &err)) {
      fprintf(stderr, "FAIL: params_from_static rejected %s\n",
              err.field ? err.field : "(no field)");
      fails++;
      return 0;
   }
   return pack_params(&params, raw, out);
}

/* 解包会报告保留位被写（stderr 的 XXX 行）。这里按 genxml 的保留位掩码逐字
 * 核对，这几位必须为 0。 */
static void
check_reserved(const uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES])
{
   uint32_t words[8];

   memcpy(words, raw, sizeof(words));
   CHECK((words[0] & 0x001000c0u) == 0); /* 位 6、7、20 */
   CHECK((words[1] & 0xe0000000u) == 0); /* 位 29～31 */
   CHECK((words[2] & 0xfce00000u) == 0); /* 位 21～23、26～31 */
   CHECK(words[3] == 0);                 /* 第三个字整字保留 */
}

static void
case_table(void)
{
   const struct d3d12_arch_funcs *funcs = funcs_for_this_arch();

   CHECK(funcs != NULL);
   if (!funcs)
      return;
   CHECK(funcs->arch == PAN_ARCH);
   CHECK(funcs->pack_sampler != NULL);
}

/* 缺省描述：每一个不随参数变的字段。 */
static void
case_defaults(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;
   uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
   struct MALI_SAMPLER u;

   desc_init(&desc);
   if (!encode_desc(&desc, raw, &u))
      return;

   CHECK(u.type == MALI_DESCRIPTOR_TYPE_SAMPLER);
   CHECK(u.reduction_mode == MALI_REDUCTION_MODE_AVERAGE);
   CHECK(u.wrap_mode_s == MALI_WRAP_MODE_CLAMP_TO_EDGE);
   CHECK(u.wrap_mode_t == MALI_WRAP_MODE_CLAMP_TO_EDGE);
   CHECK(u.wrap_mode_r == MALI_WRAP_MODE_CLAMP_TO_EDGE);
   CHECK(u.round_to_nearest_even == true);
   CHECK(u.srgb_override == false);
   CHECK(u.seamless_cube_map == true);
   CHECK(u.clamp_integer_coordinates == false);
   CHECK(u.normalized_coordinates == true);
   CHECK(u.clamp_integer_array_indices == false);
   CHECK(u.minify_nearest == false);
   CHECK(u.magnify_nearest == false);
   CHECK(u.magnify_cutoff == false);
   CHECK(u.mipmap_mode == MALI_MIPMAP_MODE_TRILINEAR);
   CHECK(u.minimum_lod == 0.0f);
   CHECK(u.compare_function == MALI_FUNC_NEVER);
   CHECK(u.maximum_lod == 15.0f);
   CHECK(u.lod_bias == 0.0f);
   CHECK(u.maximum_anisotropy == 1);
   CHECK(u.lod_algorithm == MALI_LOD_ALGORITHM_ISOTROPIC);
   CHECK(u.border_color_r == 0);
   CHECK(u.border_color_g == 0);
   CHECK(u.border_color_b == 0);
   CHECK(u.border_color_a == 0);
   check_reserved(raw);
}

/* 过滤的 40 个取值：十个组合 × 四个归约类型。最大各向异性一律给 16，核各向
 * 异性算法只在过滤是各向异性时置位。比较函数给 LESS，核带比较时翻转、不带
 * 时写 Never。 */
static void
case_filters(void)
{
   static const struct {
      unsigned filter;
      unsigned min_point;
      unsigned mag_point;
      unsigned mip_point;
      unsigned anisotropic;
   } bases[] = {
      { D3D12DDI_FILTER_MIN_MAG_MIP_POINT, 1, 1, 1, 0 },
      { D3D12DDI_FILTER_MIN_MAG_POINT_MIP_LINEAR, 1, 1, 0, 0 },
      { D3D12DDI_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT, 1, 0, 1, 0 },
      { D3D12DDI_FILTER_MIN_POINT_MAG_MIP_LINEAR, 1, 0, 0, 0 },
      { D3D12DDI_FILTER_MIN_LINEAR_MAG_MIP_POINT, 0, 1, 1, 0 },
      { D3D12DDI_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR, 0, 1, 0, 0 },
      { D3D12DDI_FILTER_MIN_MAG_LINEAR_MIP_POINT, 0, 0, 1, 0 },
      { D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR, 0, 0, 0, 0 },
      { D3D12DDI_FILTER_MIN_MAG_ANISOTROPIC_MIP_POINT, 0, 0, 1, 1 },
      { D3D12DDI_FILTER_ANISOTROPIC, 0, 0, 0, 1 },
   };
   static const struct {
      unsigned bits;
      enum mali_reduction_mode mali;
      unsigned comparison;
   } reductions[] = {
      { 0x000u, MALI_REDUCTION_MODE_AVERAGE, 0 },
      { 0x080u, MALI_REDUCTION_MODE_AVERAGE, 1 },
      { 0x100u, MALI_REDUCTION_MODE_MINIMUM, 0 },
      { 0x180u, MALI_REDUCTION_MODE_MAXIMUM, 0 },
   };
   unsigned b, r;

   for (b = 0; b < sizeof(bases) / sizeof(bases[0]); b++) {
      for (r = 0; r < sizeof(reductions) / sizeof(reductions[0]); r++) {
         D3D12DDI_SAMPLER_DESC_0096 desc;
         uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
         struct MALI_SAMPLER u;
         unsigned filter = bases[b].filter | reductions[r].bits;

         desc_init(&desc);
         desc.Filter = (D3D12DDI_FILTER)filter;
         desc.MaxAnisotropy = 16;
         desc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_LESS;
         if (!encode_desc(&desc, raw, &u))
            continue;

         CHECK(u.minify_nearest == (bases[b].min_point ? true : false));
         CHECK(u.magnify_nearest == (bases[b].mag_point ? true : false));
         CHECK(u.mipmap_mode ==
               (bases[b].mip_point ? MALI_MIPMAP_MODE_NEAREST
                                   : MALI_MIPMAP_MODE_TRILINEAR));
         CHECK(u.reduction_mode == reductions[r].mali);
         CHECK(u.compare_function ==
               (reductions[r].comparison ? MALI_FUNC_GREATER
                                        : MALI_FUNC_NEVER));
         if (bases[b].anisotropic) {
            CHECK(u.lod_algorithm == MALI_LOD_ALGORITHM_ANISOTROPIC);
            CHECK(u.maximum_anisotropy == 16);
         } else {
            CHECK(u.lod_algorithm == MALI_LOD_ALGORITHM_ISOTROPIC);
            CHECK(u.maximum_anisotropy == 1);
         }
         /* 缩小与放大都是最近点时才关掉就近取偶。 */
         CHECK(u.round_to_nearest_even ==
               (bases[b].min_point && bases[b].mag_point ? false : true));
         check_reserved(raw);
      }
   }
}

/* 三种寻址的五个取值各核一次，另核不归一化坐标对 W 的处理。 */
static void
case_address(void)
{
   static const struct {
      D3D12DDI_TEXTURE_ADDRESS_MODE mode;
      enum mali_wrap_mode mali;
   } modes[] = {
      { D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP, MALI_WRAP_MODE_REPEAT },
      { D3D12DDI_TEXTURE_ADDRESS_MODE_MIRROR, MALI_WRAP_MODE_MIRRORED_REPEAT },
      { D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP, MALI_WRAP_MODE_CLAMP_TO_EDGE },
      { D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER, MALI_WRAP_MODE_CLAMP_TO_BORDER },
      { D3D12DDI_TEXTURE_ADDRESS_MODE_MIRRORONCE,
        MALI_WRAP_MODE_MIRRORED_CLAMP_TO_EDGE },
   };
   unsigned i, field;

   for (field = 0; field < 3; field++) {
      for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
         D3D12DDI_SAMPLER_DESC_0096 desc;
         uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
         struct MALI_SAMPLER u;

         desc_init(&desc);
         switch (field) {
         case 0:
            desc.AddressU = modes[i].mode;
            break;
         case 1:
            desc.AddressV = modes[i].mode;
            break;
         default:
            desc.AddressW = modes[i].mode;
            break;
         }
         if (!encode_desc(&desc, raw, &u))
            continue;

         if (field == 0)
            CHECK(u.wrap_mode_s == modes[i].mali);
         else if (field == 1)
            CHECK(u.wrap_mode_t == modes[i].mali);
         else
            CHECK(u.wrap_mode_r == modes[i].mali);
      }
   }

   /* 不归一化坐标：坐标标志反写，W 的寻址被忽略，写夹到边。 */
   {
      D3D12DDI_SAMPLER_DESC_0096 desc;
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      struct MALI_SAMPLER u;

      desc_init(&desc);
      desc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
      desc.Flags = D3D12DDI_SAMPLER_FLAG_NON_NORMALIZED_COORDINATES;
      if (encode_desc(&desc, raw, &u)) {
         CHECK(u.normalized_coordinates == false);
         CHECK(u.wrap_mode_r == MALI_WRAP_MODE_CLAMP_TO_EDGE);
      }
   }
}

/* 比较函数的八个取值：带比较时按硬件的方向翻转，不带比较时写 Never。 */
static void
case_compare(void)
{
   static const struct {
      D3D12DDI_COMPARISON_FUNC func;
      enum mali_func mali;
   } funcs[] = {
      { D3D12DDI_COMPARISON_FUNC_NEVER, MALI_FUNC_NEVER },
      { D3D12DDI_COMPARISON_FUNC_LESS, MALI_FUNC_GREATER },
      { D3D12DDI_COMPARISON_FUNC_EQUAL, MALI_FUNC_EQUAL },
      { D3D12DDI_COMPARISON_FUNC_LESS_EQUAL, MALI_FUNC_GEQUAL },
      { D3D12DDI_COMPARISON_FUNC_GREATER, MALI_FUNC_LESS },
      { D3D12DDI_COMPARISON_FUNC_NOT_EQUAL, MALI_FUNC_NOT_EQUAL },
      { D3D12DDI_COMPARISON_FUNC_GREATER_EQUAL, MALI_FUNC_LEQUAL },
      { D3D12DDI_COMPARISON_FUNC_ALWAYS, MALI_FUNC_ALWAYS },
   };
   unsigned i;

   for (i = 0; i < sizeof(funcs) / sizeof(funcs[0]); i++) {
      D3D12DDI_SAMPLER_DESC_0096 desc;
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      struct MALI_SAMPLER u;

      desc_init(&desc);
      desc.Filter = D3D12DDI_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
      desc.ComparisonFunc = funcs[i].func;
      if (encode_desc(&desc, raw, &u))
         CHECK(u.compare_function == funcs[i].mali);

      /* 同样的比较函数放在不带比较的过滤上：写 Never。 */
      desc_init(&desc);
      desc.ComparisonFunc = funcs[i].func;
      if (encode_desc(&desc, raw, &u))
         CHECK(u.compare_function == MALI_FUNC_NEVER);
   }
}

/* 各向异性算法与最大各向异性字段：大于 1 且过滤是各向异性时置位。 */
static void
case_anisotropy(void)
{
   static const unsigned values[] = { 1, 2, 4, 16 };
   unsigned i;

   for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
      D3D12DDI_SAMPLER_DESC_0096 desc;
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      struct MALI_SAMPLER u;

      desc_init(&desc);
      desc.Filter = D3D12DDI_FILTER_ANISOTROPIC;
      desc.MaxAnisotropy = values[i];
      if (encode_desc(&desc, raw, &u)) {
         CHECK(u.lod_algorithm ==
               (values[i] > 1 ? MALI_LOD_ALGORITHM_ANISOTROPIC
                              : MALI_LOD_ALGORITHM_ISOTROPIC));
         CHECK(u.maximum_anisotropy ==
               (values[i] > 1 ? values[i] : 1u));
      }

      /* 非各向异性的过滤：规则层不读最大各向异性，生效值为 1，编码写缺省的 1。 */
      desc_init(&desc);
      desc.MaxAnisotropy = values[i];
      if (encode_desc(&desc, raw, &u)) {
         CHECK(u.lod_algorithm == MALI_LOD_ALGORITHM_ISOTROPIC);
         CHECK(u.maximum_anisotropy == 1);
      }
   }
}

/* LOD 偏置：钳到 [-16.0, 15.99]（SDK 的 D3D12_MIP_LOD_BIAS_MIN 与
 * D3D12_MIP_LOD_BIAS_MAX）后按 8 位小数定点写入（负数为有符号定点）。 */
static void
case_lod_bias(void)
{
   /* 15.99 × 256 取整是 4093，解包读出 4093/256；-16.0 是 -4096/256，16 位有
    * 符号定点放得下。 */
   const struct {
      float bias;
      float expected;
   } cases[] = {
      { 0.0f, 0.0f },
      { 1.5f, 1.5f },
      { -2.25f, -2.25f },
      { 15.99f, 4093.0f / 256.0f },
      { -15.99f, -4093.0f / 256.0f },
      { -16.0f, -16.0f },
      { 100.0f, 4093.0f / 256.0f },
      { -100.0f, -16.0f },
      { INFINITY, 4093.0f / 256.0f },
      { -INFINITY, -16.0f },
      { NAN, 0.0f },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      D3D12DDI_SAMPLER_DESC_0096 desc;
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      struct MALI_SAMPLER u;

      desc_init(&desc);
      desc.MipLODBias = cases[i].bias;
      if (encode_desc(&desc, raw, &u))
         CHECK(u.lod_bias == cases[i].expected);
   }
}

/* 最小与最大 LOD：原值写入 13 位无符号定点（8 位小数）。负数与 NaN 写 0
 * （NaN 按字段的 CLAMP 不能比较，落到下界），两个无穷按上下界写入，超过
 * 字段范围的取值按字段上限写入。 */
static void
case_lod_range(void)
{
   const struct {
      float value;
      float expected;
   } cases[] = {
      { 0.0f, 0.0f },
      { 1.5f, 384.0f / 256.0f },
      { 15.0f, 3840.0f / 256.0f },
      { 31.5f, 8064.0f / 256.0f },
      { 100.0f, 8191.0f / 256.0f },
      { -1.0f, 0.0f },
      { -0.25f, 0.0f },
      { INFINITY, 8191.0f / 256.0f },
      { -INFINITY, 0.0f },
      { NAN, 0.0f },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      D3D12DDI_SAMPLER_DESC_0096 desc;
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      struct MALI_SAMPLER u;

      desc_init(&desc);
      desc.MinLOD = cases[i].value;
      if (encode_desc(&desc, raw, &u))
         CHECK(u.minimum_lod == cases[i].expected);

      desc_init(&desc);
      desc.MaxLOD = cases[i].value;
      if (encode_desc(&desc, raw, &u))
         CHECK(u.maximum_lod == cases[i].expected);
   }
}

/* 边框色：浮点的一份写浮点数的 32 位表示，整数的一份写原值。 */
static void
case_border_color(void)
{
   static const struct {
      float rgba[4];
   } fcases[] = {
      { { 0.0f, 0.0f, 0.0f, 0.0f } },
      { { 1.0f, 1.0f, 1.0f, 1.0f } },
      { { 0.5f, 0.25f, 0.125f, 1.0f } },
      { { -1.0f, 2.0f, 3.0f, -0.5f } },
   };
   static const struct {
      unsigned rgba[4];
   } ucases[] = {
      { { 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u } },
      { { 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu } },
      { { 0x80000000u, 1u, 2u, 0x7f800000u } },
      { { 1u, 0u, 0xffffffffu, 0x3f800000u } },
   };
   unsigned i, c;

   for (i = 0; i < sizeof(fcases) / sizeof(fcases[0]); i++) {
      D3D12DDI_SAMPLER_DESC_0096 desc;
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      struct MALI_SAMPLER u;
      uint32_t expected[4];

      desc_init(&desc);
      for (c = 0; c < 4; c++) {
         desc.FloatBorderColor[c] = fcases[i].rgba[c];
         expected[c] = float_bits(fcases[i].rgba[c]);
      }
      if (encode_desc(&desc, raw, &u)) {
         CHECK(u.border_color_r == expected[0]);
         CHECK(u.border_color_g == expected[1]);
         CHECK(u.border_color_b == expected[2]);
         CHECK(u.border_color_a == expected[3]);
         check_reserved(raw);
      }
   }

   for (i = 0; i < sizeof(ucases) / sizeof(ucases[0]); i++) {
      D3D12DDI_SAMPLER_DESC_0096 desc;
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      struct MALI_SAMPLER u;

      desc_init(&desc);
      desc.Flags = D3D12DDI_SAMPLER_FLAG_UINT_BORDER_COLOR;
      for (c = 0; c < 4; c++)
         desc.UintBorderColor[c] = ucases[i].rgba[c];
      if (encode_desc(&desc, raw, &u)) {
         CHECK(u.border_color_r == ucases[i].rgba[0]);
         CHECK(u.border_color_g == ucases[i].rgba[1]);
         CHECK(u.border_color_b == ucases[i].rgba[2]);
         CHECK(u.border_color_a == ucases[i].rgba[3]);
         check_reserved(raw);
      }
   }
}

/* 静态采样器的五个边框色枚举。 */
static void
case_static_border_color(void)
{
   static const struct {
      D3D12DDI_STATIC_BORDER_COLOR color;
      uint32_t rgba[4];
   } cases[] = {
      { D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK,
        { 0, 0, 0, 0 } },
      { D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK,
        { 0, 0, 0, 0x3f800000u } },
      { D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE,
        { 0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u } },
      { D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK_UINT,
        { 0, 0, 0, 1 } },
      { D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE_UINT,
        { 1, 1, 1, 1 } },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      D3D12DDI_STATIC_SAMPLER_0100 desc;
      uint8_t raw[D3D12_BIND_HW_DESCRIPTOR_BYTES];
      struct MALI_SAMPLER u;

      static_desc_init(&desc);
      desc.BorderColor = cases[i].color;
      if (!encode_static_desc(&desc, raw, &u))
         continue;
      CHECK(u.border_color_r == cases[i].rgba[0]);
      CHECK(u.border_color_g == cases[i].rgba[1]);
      CHECK(u.border_color_b == cases[i].rgba[2]);
      CHECK(u.border_color_a == cases[i].rgba[3]);
      check_reserved(raw);
   }
}

/* 三份表对同一组参数逐字节相同（三个架构的 Sampler 结构逐字段相同）。 */
static void
case_cross_arch(void)
{
   static const unsigned arches[] = { D3D12_ARCH_V10, D3D12_ARCH_V12,
                                      D3D12_ARCH_V13 };
   static const unsigned filters[] = {
      D3D12DDI_FILTER_MIN_MAG_MIP_POINT,
      D3D12DDI_FILTER_ANISOTROPIC,
      D3D12DDI_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT,
      D3D12DDI_FILTER_MAXIMUM_ANISOTROPIC,
   };
   unsigned i, a;

   for (i = 0; i < sizeof(filters) / sizeof(filters[0]); i++) {
      D3D12DDI_SAMPLER_DESC_0096 desc;
      struct d3d12_sampler_params params;
      struct d3d12_texture_rules_error err;
      uint8_t raws[3][D3D12_BIND_HW_DESCRIPTOR_BYTES];
      int ok = 1;

      desc_init(&desc);
      desc.Filter = (D3D12DDI_FILTER)filters[i];
      desc.MaxAnisotropy = 8;
      desc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_GREATER_EQUAL;
      desc.MipLODBias = -1.25f;
      desc.FloatBorderColor[0] = 0.75f;
      desc.FloatBorderColor[1] = 0.5f;
      desc.FloatBorderColor[2] = 0.25f;
      desc.FloatBorderColor[3] = 1.0f;
      if (!d3d12_sampler_params_from_desc(&desc, &params, &err)) {
         fprintf(stderr, "FAIL: params_from_desc rejected %s\n",
                 err.field ? err.field : "(no field)");
         fails++;
         continue;
      }

      for (a = 0; a < 3; a++) {
         const struct d3d12_arch_funcs *funcs = d3d12_arch_get(arches[a]);

         CHECK(funcs != NULL);
         if (!funcs || !funcs->pack_sampler) {
            ok = 0;
            continue;
         }
         memset(raws[a], 0x00, sizeof(raws[a]));
         funcs->pack_sampler(&params, raws[a]);
      }
      if (!ok)
         continue;
      CHECK(memcmp(raws[0], raws[1], D3D12_BIND_HW_DESCRIPTOR_BYTES) == 0);
      CHECK(memcmp(raws[0], raws[2], D3D12_BIND_HW_DESCRIPTOR_BYTES) == 0);
   }
}

int
main(void)
{
   case_table();
   case_defaults();
   case_filters();
   case_address();
   case_compare();
   case_anisotropy();
   case_lod_bias();
   case_lod_range();
   case_border_color();
   case_static_border_color();
   case_cross_arch();

   printf("d3d12_sampler_encode_test_v%u: %s (%d checks failed)\n",
          (unsigned)PAN_ARCH, fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
