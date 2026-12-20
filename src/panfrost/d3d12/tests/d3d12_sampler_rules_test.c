/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 采样器规则的规则单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_sampler_rules.h（header-only，不建设备、不建采样器）。换算
 * 按 vkd3d-proton 只换算不拒绝（libs/vkd3d/resource.c 的 d3d12_setup_sampler_info
 * 与 d3d12_setup_static_sampler_info）。用例与模块文档
 * docs/d3d12/textures/samplers/design.md 的"规则"逐条对应：
 *   1. 过滤：头文件过滤枚举的 40 个取值各核缩小、放大、mip、归约、比较与各向
 *      异性，fixups 为 0；位域上拼得出但枚举没有的取值、窄用途的单比特过滤与
 *      表外值仍然按位域解码（过滤类型 2、3 按最近点），记 FILTER。
 *   2. 寻址：0～6 逐个输入 U、V、W 三个字段，1～5 换成 0～4，0 与 6 按重复并
 *      记对应的一位。
 *   3. 比较函数：只在过滤带比较时读 ComparisonFunc。不带比较的 30 个过滤取值
 *      带 0～9 与 0xFFFFFFFF 时比较关、函数为从不、不记 fixups；带比较的 10 个
 *      过滤取值 1～8 换成 0～7，0、9 与 0xFFFFFFFF 按从不并记 COMPARISON_FUNC。
 *      动态与静态两种描述各输入一遍。
 *   4. 各向异性：只在过滤是各向异性时读 MaxAnisotropy。不是各向异性的 32 个过滤
 *      取值带 0、1、2、16、17、0xFFFFFFFF 时各向异性关、生效值 1；各向异性的 8
 *      个过滤取值带 0 关掉各向异性，1～16 原样，17 与 0xFFFFFFFF 钳到 16。动态与
 *      静态两种描述各输入一遍。
 *   5. LOD 偏置：0、小数、15.99、-16、±16、NaN、正负无穷，钳到 [-16.0, 15.99]，
 *      NaN 按 0。
 *   6. 最小与最大 LOD：0、小数与大值原样收下，不钳制。
 *   7. 标志：0～3 核对两位的结果；表外位忽略并记 FLAGS，已知两位仍然生效。
 *   8. 边框色：动态采样器的浮点与整数两份各写一组分量；静态采样器的五个枚举
 *      值各核四个分量与整数标志，表外值按透明黑并记 BORDER_COLOR。
 *   9. 非归一化坐标：标志位 0x2 换成参数里的 1，其余为 0。
 *  10. 唯一的失败：描述或输出为空，字段名、原因与 E_INVALIDARG，输出结构不被
 *      写；错误结构为空时也不崩溃。几处表外取值同时出现时 fixups 各位都记上。
 *  11. fixups 的七个位各有字段名与原因短语，其余取值没有。
 *
 * 输入说明：开发板实测的两条描述按原样输入（case_anisotropy 的开头）：-gsh 的表内
 * 点采样采样器，探针源码给 MaxAnisotropy=1，pfnCreateSampler 收到的是 0；-gsh 的
 * 静态点采样器给 MaxAnisotropy=0。两条都来自旧版规则的拒绝日志
 * "MaxAnisotropy=0 is not in 1..16"，其余字段按探针源码（点过滤、三种寻址夹到边、比较函数 NEVER、MinLOD 0、
 * MaxLOD 为 FLT_MAX、标志 0）。-tex 的采样器子测试另有三组（case_comparison_funcs
 * 的开头）：带两个静态采样器的根签名，第一个是各向异性过滤、三种寻址重复、
 * MaxAnisotropy=16、ComparisonFunc=0，日志原文是"static sampler[0] (register 0
 * space 0) rejected: ComparisonFunc=0 is not a comparison function"，第二个是
 * 比较过滤 0x94、三种寻址边框、ComparisonFunc=4、不透明白边框；表内的 12 种过滤，
 * 不带比较的 10 种给 ComparisonFunc=0、带比较的 2 种给 2，各向异性的给
 * MaxAnisotropy=4；寻址、各向异性 16 与浮点边框色的 7 个采样器都给
 * ComparisonFunc=0。其余枚举按头文件的取值边界与"未定/未指定"取值
 * 输入：过滤取头文件过滤枚举的全部 40 个值与位域上能拼出的表外值（0x2、0x3、
 * 0x8、0x40、0x41、0x44、0x50、0x60、0x200、0x400、0x80000000、0xFFFFFFFF 等），
 * 寻址取 0～6，比较函数取 0～9 与 0xFFFFFFFF，各向异性取 0、1、2、16、17、
 * 0xFFFFFFFF，标志取
 * 0～3 与表外位，静态边框色取 0～4 与表外值 5，LOD 偏置另取 NaN 与两个无穷。
 * 文档：D12-TEX-SAMP
 */

#include "d3d12_sampler_rules.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 本头文件的常量与头文件里枚举的取值。数值不对时先在这里失败。 */
_Static_assert(D3D12_SAMPLER_MAX_ANISOTROPY == 16, "the anisotropy tops at 16");
_Static_assert(D3D12_SAMPLER_FLAGS_KNOWN == 0x3, "two flag bits are known");
_Static_assert(D3D12_SAMPLER_FIXUP_ALL == 0x7F, "seven fields can be fixed up");
_Static_assert((unsigned)D3D12DDI_FILTER_MIN_MAG_MIP_POINT == 0x0,
               "MIN_MAG_MIP_POINT is 0");
_Static_assert((unsigned)D3D12DDI_FILTER_MIN_MAG_POINT_MIP_LINEAR == 0x1,
               "MIN_MAG_POINT_MIP_LINEAR is 0x1");
_Static_assert((unsigned)D3D12DDI_FILTER_MIN_MAG_ANISOTROPIC_MIP_POINT == 0x54,
               "MIN_MAG_ANISOTROPIC_MIP_POINT is 0x54");
_Static_assert((unsigned)D3D12DDI_FILTER_ANISOTROPIC == 0x55,
               "ANISOTROPIC is 0x55");
_Static_assert((unsigned)D3D12DDI_FILTER_COMPARISON_MIN_MAG_MIP_POINT == 0x80,
               "COMPARISON_MIN_MAG_MIP_POINT is 0x80");
_Static_assert((unsigned)D3D12DDI_FILTER_COMPARISON_ANISOTROPIC == 0xd5,
               "COMPARISON_ANISOTROPIC is 0xd5");
_Static_assert((unsigned)D3D12DDI_FILTER_MINIMUM_MIN_MAG_MIP_POINT == 0x100,
               "MINIMUM_MIN_MAG_MIP_POINT is 0x100");
_Static_assert((unsigned)D3D12DDI_FILTER_MINIMUM_ANISOTROPIC == 0x155,
               "MINIMUM_ANISOTROPIC is 0x155");
_Static_assert((unsigned)D3D12DDI_FILTER_MAXIMUM_MIN_MAG_MIP_POINT == 0x180,
               "MAXIMUM_MIN_MAG_MIP_POINT is 0x180");
_Static_assert((unsigned)D3D12DDI_FILTER_MAXIMUM_ANISOTROPIC == 0x1d5,
               "MAXIMUM_ANISOTROPIC is 0x1d5");
_Static_assert(sizeof(struct d3d12_sampler_params) % 4 == 0,
               "the sampler parameters are 4-byte aligned");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 过滤的一个取值与它解码出的六项。 */
struct filter_case {
   unsigned filter;
   unsigned min, mag, mip;
   unsigned reduction;
   unsigned comparison;
   unsigned anisotropic;
};

/* 头文件过滤枚举的全部 40 个取值。 */
static const struct filter_case filters[] = {
   { D3D12DDI_FILTER_MIN_MAG_MIP_POINT, 0, 0, 0, 0, 0, 0 },
   { D3D12DDI_FILTER_MIN_MAG_POINT_MIP_LINEAR, 0, 0, 1, 0, 0, 0 },
   { D3D12DDI_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT, 0, 1, 0, 0, 0, 0 },
   { D3D12DDI_FILTER_MIN_POINT_MAG_MIP_LINEAR, 0, 1, 1, 0, 0, 0 },
   { D3D12DDI_FILTER_MIN_LINEAR_MAG_MIP_POINT, 1, 0, 0, 0, 0, 0 },
   { D3D12DDI_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR, 1, 0, 1, 0, 0, 0 },
   { D3D12DDI_FILTER_MIN_MAG_LINEAR_MIP_POINT, 1, 1, 0, 0, 0, 0 },
   { D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR, 1, 1, 1, 0, 0, 0 },
   { D3D12DDI_FILTER_MIN_MAG_ANISOTROPIC_MIP_POINT, 1, 1, 0, 0, 0, 1 },
   { D3D12DDI_FILTER_ANISOTROPIC, 1, 1, 1, 0, 0, 1 },
   { D3D12DDI_FILTER_COMPARISON_MIN_MAG_MIP_POINT, 0, 0, 0, 1, 1, 0 },
   { D3D12DDI_FILTER_COMPARISON_MIN_MAG_POINT_MIP_LINEAR, 0, 0, 1, 1, 1, 0 },
   { D3D12DDI_FILTER_COMPARISON_MIN_POINT_MAG_LINEAR_MIP_POINT, 0, 1, 0, 1,
     1, 0 },
   { D3D12DDI_FILTER_COMPARISON_MIN_POINT_MAG_MIP_LINEAR, 0, 1, 1, 1, 1, 0 },
   { D3D12DDI_FILTER_COMPARISON_MIN_LINEAR_MAG_MIP_POINT, 1, 0, 0, 1, 1, 0 },
   { D3D12DDI_FILTER_COMPARISON_MIN_LINEAR_MAG_POINT_MIP_LINEAR, 1, 0, 1, 1,
     1, 0 },
   { D3D12DDI_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, 1, 1, 0, 1, 1, 0 },
   { D3D12DDI_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR, 1, 1, 1, 1, 1, 0 },
   { D3D12DDI_FILTER_COMPARISON_MIN_MAG_ANISOTROPIC_MIP_POINT, 1, 1, 0, 1,
     1, 1 },
   { D3D12DDI_FILTER_COMPARISON_ANISOTROPIC, 1, 1, 1, 1, 1, 1 },
   { D3D12DDI_FILTER_MINIMUM_MIN_MAG_MIP_POINT, 0, 0, 0, 2, 0, 0 },
   { D3D12DDI_FILTER_MINIMUM_MIN_MAG_POINT_MIP_LINEAR, 0, 0, 1, 2, 0, 0 },
   { D3D12DDI_FILTER_MINIMUM_MIN_POINT_MAG_LINEAR_MIP_POINT, 0, 1, 0, 2, 0, 0 },
   { D3D12DDI_FILTER_MINIMUM_MIN_POINT_MAG_MIP_LINEAR, 0, 1, 1, 2, 0, 0 },
   { D3D12DDI_FILTER_MINIMUM_MIN_LINEAR_MAG_MIP_POINT, 1, 0, 0, 2, 0, 0 },
   { D3D12DDI_FILTER_MINIMUM_MIN_LINEAR_MAG_POINT_MIP_LINEAR, 1, 0, 1, 2, 0, 0 },
   { D3D12DDI_FILTER_MINIMUM_MIN_MAG_LINEAR_MIP_POINT, 1, 1, 0, 2, 0, 0 },
   { D3D12DDI_FILTER_MINIMUM_MIN_MAG_MIP_LINEAR, 1, 1, 1, 2, 0, 0 },
   { D3D12DDI_FILTER_MINIMUM_MIN_MAG_ANISOTROPIC_MIP_POINT, 1, 1, 0, 2, 0, 1 },
   { D3D12DDI_FILTER_MINIMUM_ANISOTROPIC, 1, 1, 1, 2, 0, 1 },
   { D3D12DDI_FILTER_MAXIMUM_MIN_MAG_MIP_POINT, 0, 0, 0, 3, 0, 0 },
   { D3D12DDI_FILTER_MAXIMUM_MIN_MAG_POINT_MIP_LINEAR, 0, 0, 1, 3, 0, 0 },
   { D3D12DDI_FILTER_MAXIMUM_MIN_POINT_MAG_LINEAR_MIP_POINT, 0, 1, 0, 3, 0, 0 },
   { D3D12DDI_FILTER_MAXIMUM_MIN_POINT_MAG_MIP_LINEAR, 0, 1, 1, 3, 0, 0 },
   { D3D12DDI_FILTER_MAXIMUM_MIN_LINEAR_MAG_MIP_POINT, 1, 0, 0, 3, 0, 0 },
   { D3D12DDI_FILTER_MAXIMUM_MIN_LINEAR_MAG_POINT_MIP_LINEAR, 1, 0, 1, 3, 0, 0 },
   { D3D12DDI_FILTER_MAXIMUM_MIN_MAG_LINEAR_MIP_POINT, 1, 1, 0, 3, 0, 0 },
   { D3D12DDI_FILTER_MAXIMUM_MIN_MAG_MIP_LINEAR, 1, 1, 1, 3, 0, 0 },
   { D3D12DDI_FILTER_MAXIMUM_MIN_MAG_ANISOTROPIC_MIP_POINT, 1, 1, 0, 3, 0, 1 },
   { D3D12DDI_FILTER_MAXIMUM_ANISOTROPIC, 1, 1, 1, 3, 0, 1 },
};

/* 位域上拼得出、但过滤枚举没有的取值，另加窄用途的单比特过滤与表外值。 */
static const unsigned filters_outside[] = {
   0x2, 0x3, 0x6, 0x8, 0x9, 0x40, 0x41, 0x44, 0x45, 0x50, 0x51, 0x60,
   0x1000, 0x200, 0x400, 0x80000000u, 0x80000040u, 0xFFFFFFFFu,
};

/* 构造一张动态采样器描述。所有字段都给合法值，调用方按需改一项。 */
static D3D12DDI_SAMPLER_DESC_0096
make_desc(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;

   memset(&desc, 0, sizeof(desc));
   desc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   desc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_MIRROR;
   desc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.MipLODBias = 0.0f;
   desc.MaxAnisotropy = 1;
   desc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_LESS_EQUAL;
   desc.MinLOD = 0.0f;
   desc.MaxLOD = 100.0f;
   desc.Flags = D3D12DDI_SAMPLER_FLAG_NONE;
   return desc;
}

/* 构造一张静态采样器描述。 */
static D3D12DDI_STATIC_SAMPLER_0100
make_static(void)
{
   D3D12DDI_STATIC_SAMPLER_0100 desc;

   memset(&desc, 0, sizeof(desc));
   desc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   desc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.MipLODBias = 0.0f;
   desc.MaxAnisotropy = 1;
   desc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_ALWAYS;
   desc.BorderColor = D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
   desc.MinLOD = 0.0f;
   desc.MaxLOD = 100.0f;
   desc.ShaderRegister = 3;
   desc.RegisterSpace = 1;
   desc.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_PIXEL;
   desc.Flags = D3D12DDI_SAMPLER_FLAG_NONE;
   return desc;
}

/* 动态描述的一项表外取值：收下，fixups 恰为 bit，返回换算结果。 */
static struct d3d12_sampler_params
expect_fixup_dynamic(const D3D12DDI_SAMPLER_DESC_0096 *desc, unsigned bit)
{
   struct d3d12_sampler_params out;
   struct d3d12_texture_rules_error err;

   memset(&out, 0xA5, sizeof(out));
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_sampler_params_from_desc(desc, &out, &err) == 1);
   CHECK(err.field == NULL);
   CHECK(out.fixups == bit);
   return out;
}

/* 静态描述的一项表外取值，写法同动态描述。 */
static struct d3d12_sampler_params
expect_fixup_static(const D3D12DDI_STATIC_SAMPLER_0100 *desc, unsigned bit)
{
   struct d3d12_sampler_params out;
   struct d3d12_texture_rules_error err;

   memset(&out, 0xA5, sizeof(out));
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_sampler_params_from_static(desc, &out, &err) == 1);
   CHECK(err.field == NULL);
   CHECK(out.fixups == bit);
   return out;
}

/* 过滤枚举的 40 个取值逐个换算并核对六项解码结果。 */
static void
case_filters(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;
   struct d3d12_sampler_params params;
   unsigned i, known_count = 0, value;

   for (i = 0; i < sizeof(filters) / sizeof(filters[0]); i++) {
      desc = make_desc();
      desc.Filter = (D3D12DDI_FILTER)filters[i].filter;
      CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
      CHECK(params.filter_min == filters[i].min);
      CHECK(params.filter_mag == filters[i].mag);
      CHECK(params.filter_mip == filters[i].mip);
      CHECK(params.reduction == filters[i].reduction);
      CHECK(params.compare_enable == filters[i].comparison);
      CHECK(params.anisotropic == filters[i].anisotropic);
      CHECK(params.fixups == 0);
      CHECK(d3d12_sampler_filter_known(filters[i].filter));
   }

   /* 0x0000～0x01ff 里只有过滤枚举的 40 个取值算已知。 */
   for (value = 0; value <= 0x1ff; value++) {
      if (d3d12_sampler_filter_known(value))
         known_count++;
   }
   CHECK(known_count == 40);

   /* 表外取值仍然按位域解码：缩小、放大、mip 各 2 位，1 是线性，0、2、3 按最
    * 近点；各向异性要位 6 加上线性的缩小与放大。 */
   for (i = 0; i < sizeof(filters_outside) / sizeof(filters_outside[0]); i++) {
      const unsigned f = filters_outside[i];

      desc = make_desc();
      desc.Filter = (D3D12DDI_FILTER)f;
      params = expect_fixup_dynamic(&desc, D3D12_SAMPLER_FIXUP_FILTER);
      CHECK(params.filter_mip == (((f >> 0) & 3u) == 1u ? 1u : 0u));
      CHECK(params.filter_mag == (((f >> 2) & 3u) == 1u ? 1u : 0u));
      CHECK(params.filter_min == (((f >> 4) & 3u) == 1u ? 1u : 0u));
      CHECK(params.reduction == ((f >> 7) & 3u));
      CHECK(params.anisotropic ==
            ((f & 0x40u) != 0 && ((f >> 4) & 3u) == 1u &&
                   ((f >> 2) & 3u) == 1u
                ? 1u
                : 0u));
      CHECK(!d3d12_sampler_filter_known(f));
   }

   /* 0x2：mip 的过滤类型 2 没有定义，按最近点；0x41：只有各向异性位与线性的
    * mip，缩小与放大是最近点，各向异性不生效。 */
   desc = make_desc();
   desc.Filter = (D3D12DDI_FILTER)0x2;
   params = expect_fixup_dynamic(&desc, D3D12_SAMPLER_FIXUP_FILTER);
   CHECK(params.filter_mip == D3D12_SAMPLER_FILTER_POINT);
   desc.Filter = (D3D12DDI_FILTER)0x41;
   params = expect_fixup_dynamic(&desc, D3D12_SAMPLER_FIXUP_FILTER);
   CHECK(params.filter_mip == D3D12_SAMPLER_FILTER_LINEAR);
   CHECK(params.anisotropic == 0 && params.max_anisotropy == 1);
}

/* 寻址 0～6：1～5 换成 0～4，0 与 6 按重复并记对应的一位。三个字段各输入一
 * 遍。 */
static void
case_address_modes(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;
   struct d3d12_sampler_params params;
   unsigned mode;

   for (mode = 0; mode <= 6; mode++) {
      desc = make_desc();
      desc.AddressU = (D3D12DDI_TEXTURE_ADDRESS_MODE)mode;
      if (mode >= 1 && mode <= 5) {
         CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
         CHECK(params.address_u == mode - 1);
      } else {
         params = expect_fixup_dynamic(&desc, D3D12_SAMPLER_FIXUP_ADDRESS_U);
         CHECK(params.address_u == D3D12_SAMPLER_ADDRESS_REPEAT);
      }

      desc = make_desc();
      desc.AddressV = (D3D12DDI_TEXTURE_ADDRESS_MODE)mode;
      if (mode >= 1 && mode <= 5) {
         CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
         CHECK(params.address_v == mode - 1);
      } else {
         params = expect_fixup_dynamic(&desc, D3D12_SAMPLER_FIXUP_ADDRESS_V);
         CHECK(params.address_v == D3D12_SAMPLER_ADDRESS_REPEAT);
      }

      desc = make_desc();
      desc.AddressW = (D3D12DDI_TEXTURE_ADDRESS_MODE)mode;
      if (mode >= 1 && mode <= 5) {
         CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
         CHECK(params.address_w == mode - 1);
      } else {
         params = expect_fixup_dynamic(&desc, D3D12_SAMPLER_FIXUP_ADDRESS_W);
         CHECK(params.address_w == D3D12_SAMPLER_ADDRESS_REPEAT);
      }
   }
}

/* 过滤枚举里各向异性的 8 个取值：四种归约各有 MIN_MAG_ANISOTROPIC_MIP_POINT 与
 * ANISOTROPIC 两个。 */
static const unsigned aniso_filters[] = {
   D3D12DDI_FILTER_MIN_MAG_ANISOTROPIC_MIP_POINT,
   D3D12DDI_FILTER_ANISOTROPIC,
   D3D12DDI_FILTER_COMPARISON_MIN_MAG_ANISOTROPIC_MIP_POINT,
   D3D12DDI_FILTER_COMPARISON_ANISOTROPIC,
   D3D12DDI_FILTER_MINIMUM_MIN_MAG_ANISOTROPIC_MIP_POINT,
   D3D12DDI_FILTER_MINIMUM_ANISOTROPIC,
   D3D12DDI_FILTER_MAXIMUM_MIN_MAG_ANISOTROPIC_MIP_POINT,
   D3D12DDI_FILTER_MAXIMUM_ANISOTROPIC,
};

/* 开发板实测的表内采样器：-gsh 的点采样采样器。探针源码给 MaxAnisotropy=1，
 * pfnCreateSampler 收到 0（日志原文 "MaxAnisotropy=0 is not in 1..16"）；其余字段
 * 按探针源码。 */
static D3D12DDI_SAMPLER_DESC_0096
board_dynamic_point(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;

   memset(&desc, 0, sizeof(desc));
   desc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   desc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.MipLODBias = 0.0f;
   desc.MaxAnisotropy = 0;
   desc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   desc.MinLOD = 0.0f;
   desc.MaxLOD = 3.402823466e+38f;
   desc.Flags = D3D12DDI_SAMPLER_FLAG_NONE;
   return desc;
}

/* 开发板实测的静态采样器：-gsh 的静态点采样器，MaxAnisotropy=0（日志原文
 * "MaxAnisotropy=0 is not in 1..16"），寄存器 0、空间 0、可见性 ALL。 */
static D3D12DDI_STATIC_SAMPLER_0100
board_static_point(void)
{
   D3D12DDI_STATIC_SAMPLER_0100 desc;

   memset(&desc, 0, sizeof(desc));
   desc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_POINT;
   desc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_CLAMP;
   desc.MipLODBias = 0.0f;
   desc.MaxAnisotropy = 0;
   desc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_NEVER;
   desc.BorderColor = D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
   desc.MinLOD = 0.0f;
   desc.MaxLOD = 3.402823466e+38f;
   desc.ShaderRegister = 0;
   desc.RegisterSpace = 0;
   desc.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   desc.Flags = D3D12DDI_SAMPLER_FLAG_NONE;
   return desc;
}

/* 开发板实测的静态采样器：-tex 的采样器子测试里根签名的第一个静态采样器。各向
 * 异性过滤、三种寻址重复、MaxAnisotropy=16、ComparisonFunc=0（探针源码写
 * D3D12_COMPARISON_FUNC_NONE，日志原文 "ComparisonFunc=0 is not a comparison
 * function"）、透明黑边框、寄存器 0、空间 0、可见性 ALL。 */
static D3D12DDI_STATIC_SAMPLER_0100
board_static_anisotropic(void)
{
   D3D12DDI_STATIC_SAMPLER_0100 desc;

   memset(&desc, 0, sizeof(desc));
   desc.Filter = D3D12DDI_FILTER_ANISOTROPIC;
   desc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc.MaxAnisotropy = 16;
   desc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)0;
   desc.BorderColor = D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK;
   desc.MinLOD = 0.0f;
   desc.MaxLOD = 3.402823466e+38f;
   desc.ShaderRegister = 0;
   desc.RegisterSpace = 0;
   desc.ShaderVisibility = D3D12DDI_SHADER_VISIBILITY_ALL;
   desc.Flags = D3D12DDI_SAMPLER_FLAG_NONE;
   return desc;
}

/* 同一份根签名的第二个静态采样器，按探针源码：比较过滤
 * COMPARISON_MIN_MAG_LINEAR_MIP_POINT（0x94）、三种寻址边框、MaxAnisotropy=1、
 * ComparisonFunc=4（LESS_EQUAL）、不透明白边框、寄存器 1、空间 0。 */
static D3D12DDI_STATIC_SAMPLER_0100
board_static_comparison(void)
{
   D3D12DDI_STATIC_SAMPLER_0100 desc = board_static_anisotropic();

   desc.Filter = D3D12DDI_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
   desc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER;
   desc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER;
   desc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER;
   desc.MaxAnisotropy = 1;
   desc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_LESS_EQUAL;
   desc.BorderColor = D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE;
   desc.ShaderRegister = 1;
   return desc;
}

/* 开发板实测的表内采样器：-tex 的采样器子测试写进堆的 12 种过滤（探针输出的
 * value、aniso 与 compare 三栏），三种寻址都是夹到边。 */
static const struct {
   unsigned filter;
   unsigned max_anisotropy;
   unsigned comparison_func;
} board_table_filters[] = {
   { 0x0, 1, 0 },  { 0x1, 1, 0 },  { 0x4, 1, 0 },  { 0x5, 1, 0 },
   { 0x10, 1, 0 }, { 0x11, 1, 0 }, { 0x14, 1, 0 }, { 0x15, 1, 0 },
   { 0x54, 4, 0 }, { 0x55, 4, 0 }, { 0x95, 1, 2 }, { 0xd5, 4, 2 },
};

/* 比较函数：只在过滤带比较时核对 ComparisonFunc。 */
static void
case_comparison_funcs(void)
{
   static const unsigned values[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
                                      0xFFFFFFFFu };
   D3D12DDI_SAMPLER_DESC_0096 desc;
   D3D12DDI_STATIC_SAMPLER_0100 sdesc;
   struct d3d12_sampler_params params;
   struct d3d12_texture_rules_error err;
   unsigned mode;
   size_t i, v;

   /* 开发板实测的两个静态采样器：各向异性过滤带 ComparisonFunc=0 时比较关、不
    * 读这个字段、各向异性 16；比较过滤带 4 时比较开、函数是小于等于。 */
   sdesc = board_static_anisotropic();
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_sampler_params_from_static(&sdesc, &params, &err) == 1);
   CHECK(err.field == NULL);
   CHECK(params.compare_enable == 0);
   CHECK(params.compare_func == D3D12_SAMPLER_COMPARE_NEVER);
   CHECK(params.anisotropic == 1 && params.max_anisotropy == 16);
   CHECK(params.address_u == D3D12_SAMPLER_ADDRESS_REPEAT);
   CHECK(params.fixups == 0);

   sdesc = board_static_comparison();
   CHECK(d3d12_sampler_params_from_static(&sdesc, &params, NULL) == 1);
   CHECK(params.compare_enable == 1);
   CHECK(params.compare_func == D3D12_SAMPLER_COMPARE_LESS_EQUAL);
   CHECK(params.anisotropic == 0 && params.max_anisotropy == 1);
   CHECK(params.address_u == D3D12_SAMPLER_ADDRESS_CLAMP_TO_BORDER);
   CHECK(params.border_color.float_color[0] == 1.0f &&
         params.border_color.float_color[3] == 1.0f);

   /* 开发板实测的表内 12 种过滤：不带比较的 10 种比较关，带比较的 2 种比较开、
    * 函数是小于（2 换成 1）。都不记 fixups。 */
   for (i = 0; i < sizeof(board_table_filters) / sizeof(board_table_filters[0]);
        i++) {
      const unsigned filter = board_table_filters[i].filter;
      const unsigned has_comparison = (filter & 0x80u) != 0 ? 1u : 0u;

      desc = board_dynamic_point();
      desc.Filter = (D3D12DDI_FILTER)filter;
      desc.MaxAnisotropy = board_table_filters[i].max_anisotropy;
      desc.ComparisonFunc =
         (D3D12DDI_COMPARISON_FUNC)board_table_filters[i].comparison_func;
      CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
      CHECK(params.compare_enable == has_comparison);
      CHECK(params.compare_func == (has_comparison
                                       ? D3D12_SAMPLER_COMPARE_LESS
                                       : D3D12_SAMPLER_COMPARE_NEVER));
      CHECK(params.fixups == 0);
   }

   /* 开发板实测的其余表内采样器都带 ComparisonFunc=0：三线性过滤配五种寻址、
    * 各向异性 16 配重复寻址、三线性过滤配浮点边框色。 */
   for (mode = 1; mode <= 5; mode++) {
      desc = board_dynamic_point();
      desc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
      desc.MaxAnisotropy = 1;
      desc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)0;
      desc.AddressU = (D3D12DDI_TEXTURE_ADDRESS_MODE)mode;
      desc.AddressV = (D3D12DDI_TEXTURE_ADDRESS_MODE)mode;
      desc.AddressW = (D3D12DDI_TEXTURE_ADDRESS_MODE)mode;
      CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
      CHECK(params.compare_enable == 0);
      CHECK(params.address_u == mode - 1);
   }
   desc = board_dynamic_point();
   desc.Filter = D3D12DDI_FILTER_ANISOTROPIC;
   desc.MaxAnisotropy = 16;
   desc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)0;
   desc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   desc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_WRAP;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.compare_enable == 0 && params.max_anisotropy == 16);

   desc = board_dynamic_point();
   desc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   desc.MaxAnisotropy = 1;
   desc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)0;
   desc.AddressU = D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER;
   desc.AddressV = D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER;
   desc.AddressW = D3D12DDI_TEXTURE_ADDRESS_MODE_BORDER;
   desc.FloatBorderColor[0] = 1.0f;
   desc.FloatBorderColor[1] = 0.5f;
   desc.FloatBorderColor[2] = 0.25f;
   desc.FloatBorderColor[3] = 0.0f;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.compare_enable == 0);
   CHECK(params.border_color.float_color[1] == 0.5f);

   /* 过滤枚举的 40 个取值各带每个比较函数取值，动态与静态各一遍。不带比较时
    * 函数恒为从不、不记 fixups；带比较时 1～8 换成 0～7，其余按从不并记
    * COMPARISON_FUNC。 */
   for (i = 0; i < sizeof(filters) / sizeof(filters[0]); i++) {
      for (v = 0; v < sizeof(values) / sizeof(values[0]); v++) {
         const unsigned func = values[v];
         const unsigned in_table = func >= 1 && func <= 8;
         const unsigned expect = filters[i].comparison && in_table
                                    ? func - 1
                                    : D3D12_SAMPLER_COMPARE_NEVER;
         const unsigned bit = filters[i].comparison && !in_table
                                 ? D3D12_SAMPLER_FIXUP_COMPARISON_FUNC
                                 : 0u;

         desc = make_desc();
         desc.Filter = (D3D12DDI_FILTER)filters[i].filter;
         desc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)func;
         params = expect_fixup_dynamic(&desc, bit);
         CHECK(params.compare_enable == filters[i].comparison);
         CHECK(params.compare_func == expect);

         sdesc = make_static();
         sdesc.Filter = (D3D12DDI_FILTER)filters[i].filter;
         sdesc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)func;
         params = expect_fixup_static(&sdesc, bit);
         CHECK(params.compare_enable == filters[i].comparison);
         CHECK(params.compare_func == expect);
      }
   }

   /* 原因短语写出取值范围、"比较过滤"这一条件与所用的缺省值。 */
   {
      const char *field = NULL;
      const char *reason = NULL;

      CHECK(d3d12_sampler_fixup_field(D3D12_SAMPLER_FIXUP_COMPARISON_FUNC,
                                      &field, &reason));
      CHECK(field != NULL && strcmp(field, "ComparisonFunc") == 0);
      CHECK(reason != NULL &&
            strcmp(reason, "is not in 1..8 with a comparison filter, NEVER "
                           "is used") == 0);
   }
   (void)err;
}

/* 各向异性：只在过滤是各向异性时读 MaxAnisotropy。 */
static void
case_anisotropy(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;
   D3D12DDI_STATIC_SAMPLER_0100 sdesc;
   struct d3d12_sampler_params params;
   static const unsigned values[] = { 0, 1, 2, 16, 17, 0xFFFFFFFFu };
   unsigned i, v;

   /* 开发板实测的两条输入：点过滤带 MaxAnisotropy=0 收下，各向异性关；同一条
    * 换成线性过滤同样收下。 */
   desc = board_dynamic_point();
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.anisotropic == 0);
   CHECK(params.max_anisotropy == 1);
   desc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.anisotropic == 0);
   CHECK(params.max_anisotropy == 1);

   sdesc = board_static_point();
   CHECK(d3d12_sampler_params_from_static(&sdesc, &params, NULL) == 1);
   CHECK(params.anisotropic == 0);
   CHECK(params.max_anisotropy == 1);
   sdesc.Filter = D3D12DDI_FILTER_MIN_MAG_MIP_LINEAR;
   CHECK(d3d12_sampler_params_from_static(&sdesc, &params, NULL) == 1);
   CHECK(params.anisotropic == 0);
   CHECK(params.max_anisotropy == 1);

   /* 不是各向异性的 32 个过滤取值：MaxAnisotropy 不读，任何取值都收下，各向异性
    * 关、生效值 1。 */
   for (i = 0; i < sizeof(filters) / sizeof(filters[0]); i++) {
      if (filters[i].anisotropic)
         continue;
      for (v = 0; v < sizeof(values) / sizeof(values[0]); v++) {
         desc = make_desc();
         desc.Filter = (D3D12DDI_FILTER)filters[i].filter;
         desc.MaxAnisotropy = values[v];
         CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
         CHECK(params.anisotropic == 0);
         CHECK(params.max_anisotropy == 1);

         sdesc = make_static();
         sdesc.Filter = (D3D12DDI_FILTER)filters[i].filter;
         sdesc.MaxAnisotropy = values[v];
         CHECK(d3d12_sampler_params_from_static(&sdesc, &params, NULL) == 1);
         CHECK(params.anisotropic == 0);
         CHECK(params.max_anisotropy == 1);
      }
   }

   /* 各向异性的 8 个过滤取值：0 关掉各向异性（vkd3d-proton 按 maxAnisotropy
    * < 1 关），1～16 原样，大于 16 钳到 16。都不记 fixups。 */
   for (i = 0; i < sizeof(aniso_filters) / sizeof(aniso_filters[0]); i++) {
      for (v = 0; v < sizeof(values) / sizeof(values[0]); v++) {
         const unsigned on = values[v] >= 1 ? 1u : 0u;
         const unsigned want =
            values[v] == 0 ? 1u
                           : (values[v] > D3D12_SAMPLER_MAX_ANISOTROPY
                                 ? D3D12_SAMPLER_MAX_ANISOTROPY
                                 : values[v]);

         desc = make_desc();
         desc.Filter = (D3D12DDI_FILTER)aniso_filters[i];
         desc.MaxAnisotropy = values[v];
         sdesc = make_static();
         sdesc.Filter = (D3D12DDI_FILTER)aniso_filters[i];
         sdesc.MaxAnisotropy = values[v];
         CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
         CHECK(params.anisotropic == on);
         CHECK(params.max_anisotropy == want);
         CHECK(params.fixups == 0);
         CHECK(d3d12_sampler_params_from_static(&sdesc, &params, NULL) == 1);
         CHECK(params.anisotropic == on);
         CHECK(params.max_anisotropy == want);
      }
   }

   /* 判据的两个取值：MaxAnisotropy=0 关掉各向异性，=20 钳到 16。 */
   desc = make_desc();
   desc.Filter = D3D12DDI_FILTER_ANISOTROPIC;
   desc.MaxAnisotropy = 0;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.anisotropic == 0 && params.max_anisotropy == 1);
   desc.MaxAnisotropy = 20;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.anisotropic == 1 && params.max_anisotropy == 16);
}

/* LOD 偏置的钳制：NaN 按 0，钳到 [-16.0, 15.99]（SDK 的 D3D12_MIP_LOD_BIAS_MIN
 * 与 D3D12_MIP_LOD_BIAS_MAX），范围内原样。 */
static void
case_lod_bias(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;
   struct d3d12_sampler_params params;

   CHECK(d3d12_sampler_clamp_lod_bias(0.0f) == 0.0f);
   CHECK(d3d12_sampler_clamp_lod_bias(1.5f) == 1.5f);
   CHECK(d3d12_sampler_clamp_lod_bias(-1.5f) == -1.5f);
   CHECK(D3D12_SAMPLER_LOD_BIAS_MIN == -16.0f);
   CHECK(D3D12_SAMPLER_LOD_BIAS_MAX == 15.99f);
   CHECK(d3d12_sampler_clamp_lod_bias(15.99f) == 15.99f);
   CHECK(d3d12_sampler_clamp_lod_bias(-15.99f) == -15.99f);
   CHECK(d3d12_sampler_clamp_lod_bias(-16.0f) == -16.0f);
   CHECK(d3d12_sampler_clamp_lod_bias(16.0f) == 15.99f);
   CHECK(d3d12_sampler_clamp_lod_bias(-16.5f) == -16.0f);
   CHECK(d3d12_sampler_clamp_lod_bias(INFINITY) == 15.99f);
   CHECK(d3d12_sampler_clamp_lod_bias(-INFINITY) == -16.0f);
   CHECK(d3d12_sampler_clamp_lod_bias(NAN) == 0.0f);

   desc = make_desc();
   desc.MipLODBias = INFINITY;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.lod_bias == D3D12_SAMPLER_LOD_BIAS_MAX);

   desc = make_desc();
   desc.MipLODBias = -INFINITY;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.lod_bias == D3D12_SAMPLER_LOD_BIAS_MIN);

   desc = make_desc();
   desc.MipLODBias = NAN;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.lod_bias == 0.0f);
}

/* 最小与最大 LOD 原样收下；标志 0～3 与表外位。 */
static void
case_lods_and_flags(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;
   struct d3d12_sampler_params params;
   unsigned flags;
   static const unsigned flags_outside[] = { 4, 0x10, 0x80000000u,
                                             0xFFFFFFFFu };
   unsigned i;

   desc = make_desc();
   desc.MinLOD = 0.0f;
   desc.MaxLOD = 100.0f;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.min_lod == 0.0f);
   CHECK(params.max_lod == 100.0f);

   desc = make_desc();
   desc.MinLOD = 1.5f;
   desc.MaxLOD = 3.25f;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.min_lod == 1.5f);
   CHECK(params.max_lod == 3.25f);

   for (flags = 0; flags <= 3; flags++) {
      desc = make_desc();
      desc.Flags = (D3D12DDI_SAMPLER_FLAGS_0096)flags;
      CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
      CHECK(params.uint_border_color ==
            ((flags & D3D12_SAMPLER_FLAG_UINT_BORDER_COLOR) != 0 ? 1u : 0u));
      CHECK(params.non_normalized_coords ==
            ((flags & D3D12_SAMPLER_FLAG_NON_NORMALIZED_COORDINATES) != 0 ? 1u
                                                                       : 0u));
   }

   /* 表外位忽略并记 FLAGS，已知两位仍然生效。 */
   for (i = 0; i < sizeof(flags_outside) / sizeof(flags_outside[0]); i++) {
      desc = make_desc();
      desc.Flags = (D3D12DDI_SAMPLER_FLAGS_0096)flags_outside[i];
      params = expect_fixup_dynamic(&desc, D3D12_SAMPLER_FIXUP_FLAGS);
      CHECK(params.uint_border_color ==
            ((flags_outside[i] & D3D12_SAMPLER_FLAG_UINT_BORDER_COLOR) != 0
                ? 1u
                : 0u));
      CHECK(params.non_normalized_coords ==
            ((flags_outside[i] &
              D3D12_SAMPLER_FLAG_NON_NORMALIZED_COORDINATES) != 0
                ? 1u
                : 0u));
   }
}

/* 动态采样器的边框色：浮点与整数两份各写一组分量，按标志位取用。 */
static void
case_dynamic_border_colors(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;
   struct d3d12_sampler_params params;
   unsigned i;

   desc = make_desc();
   desc.FloatBorderColor[0] = 0.25f;
   desc.FloatBorderColor[1] = 0.5f;
   desc.FloatBorderColor[2] = 0.75f;
   desc.FloatBorderColor[3] = 1.0f;
   desc.Flags = D3D12DDI_SAMPLER_FLAG_NONE;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.uint_border_color == 0);
   CHECK(params.border_color.float_color[0] == 0.25f);
   CHECK(params.border_color.float_color[1] == 0.5f);
   CHECK(params.border_color.float_color[2] == 0.75f);
   CHECK(params.border_color.float_color[3] == 1.0f);

   desc = make_desc();
   desc.UintBorderColor[0] = 1;
   desc.UintBorderColor[1] = 2;
   desc.UintBorderColor[2] = 3;
   desc.UintBorderColor[3] = 0xFFFFFFFEu;
   desc.Flags = D3D12DDI_SAMPLER_FLAG_UINT_BORDER_COLOR;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.uint_border_color == 1);
   for (i = 0; i < 4; i++)
      CHECK(params.border_color.int_color[i] == desc.UintBorderColor[i]);

   /* 浮点边框色的四个分量原样收下，不做 0～1 的钳制。 */
   desc = make_desc();
   desc.FloatBorderColor[0] = -2.0f;
   desc.FloatBorderColor[1] = 3.5f;
   desc.FloatBorderColor[2] = NAN;
   desc.FloatBorderColor[3] = INFINITY;
   CHECK(d3d12_sampler_params_from_desc(&desc, &params, NULL) == 1);
   CHECK(params.border_color.float_color[0] == -2.0f);
   CHECK(params.border_color.float_color[1] == 3.5f);
   CHECK(isnan(params.border_color.float_color[2]));
   CHECK(isinf(params.border_color.float_color[3]));
}

/* 静态采样器的五个边框色取值与表外值；其余字段照样换算。 */
static void
case_static(void)
{
   D3D12DDI_STATIC_SAMPLER_0100 desc;
   struct d3d12_sampler_params params;
   unsigned color, i;

   for (color = 0; color <= 4; color++) {
      desc = make_static();
      desc.BorderColor = (D3D12DDI_STATIC_BORDER_COLOR)color;
      CHECK(d3d12_sampler_params_from_static(&desc, &params, NULL) == 1);
      CHECK(params.filter_min == 0 && params.filter_mag == 0 &&
            params.filter_mip == 0);
      CHECK(params.reduction == D3D12_SAMPLER_REDUCTION_STANDARD);
      CHECK(params.compare_enable == 0);
      CHECK(params.anisotropic == 0);
      /* 过滤不带比较，ComparisonFunc（ALWAYS）不读，函数为从不。 */
      CHECK(params.compare_func == D3D12_SAMPLER_COMPARE_NEVER);
      CHECK(params.max_anisotropy == 1);
      CHECK(params.fixups == 0);
      CHECK(params.address_u == D3D12_SAMPLER_ADDRESS_CLAMP_TO_EDGE);
      CHECK(params.address_v == D3D12_SAMPLER_ADDRESS_CLAMP_TO_EDGE);
      CHECK(params.address_w == D3D12_SAMPLER_ADDRESS_CLAMP_TO_EDGE);
      CHECK(params.min_lod == 0.0f);
      CHECK(params.max_lod == 100.0f);
      CHECK(params.non_normalized_coords == 0);

      switch (color) {
      case D3D12DDI_STATIC_BORDER_COLOR_TRANSPARENT_BLACK:
         CHECK(params.uint_border_color == 0);
         for (i = 0; i < 4; i++)
            CHECK(params.border_color.float_color[i] == 0.0f);
         break;
      case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK:
         CHECK(params.uint_border_color == 0);
         CHECK(params.border_color.float_color[0] == 0.0f);
         CHECK(params.border_color.float_color[1] == 0.0f);
         CHECK(params.border_color.float_color[2] == 0.0f);
         CHECK(params.border_color.float_color[3] == 1.0f);
         break;
      case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE:
         CHECK(params.uint_border_color == 0);
         for (i = 0; i < 4; i++)
            CHECK(params.border_color.float_color[i] == 1.0f);
         break;
      case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_BLACK_UINT:
         CHECK(params.uint_border_color == 1);
         CHECK(params.border_color.int_color[0] == 0);
         CHECK(params.border_color.int_color[1] == 0);
         CHECK(params.border_color.int_color[2] == 0);
         CHECK(params.border_color.int_color[3] == 1);
         break;
      case D3D12DDI_STATIC_BORDER_COLOR_OPAQUE_WHITE_UINT:
         CHECK(params.uint_border_color == 1);
         for (i = 0; i < 4; i++)
            CHECK(params.border_color.int_color[i] == 1);
         break;
      default:
         break;
      }
   }

   /* 表外的静态边框色按透明黑。 */
   desc = make_static();
   desc.BorderColor = (D3D12DDI_STATIC_BORDER_COLOR)5;
   params = expect_fixup_static(&desc, D3D12_SAMPLER_FIXUP_BORDER_COLOR);
   CHECK(params.uint_border_color == 0);
   for (i = 0; i < 4; i++)
      CHECK(params.border_color.float_color[i] == 0.0f);

   /* 静态采样器的标志同样核：不归一化坐标位换成参数里的 1。 */
   desc = make_static();
   desc.Flags = D3D12DDI_SAMPLER_FLAG_NON_NORMALIZED_COORDINATES;
   CHECK(d3d12_sampler_params_from_static(&desc, &params, NULL) == 1);
   CHECK(params.non_normalized_coords == 1);
   CHECK(params.uint_border_color == 0);

   /* 比较过滤的静态采样器：归约是比较、比较函数照换算、各向异性标出。 */
   desc = make_static();
   desc.Filter = D3D12DDI_FILTER_COMPARISON_ANISOTROPIC;
   desc.MaxAnisotropy = 16;
   desc.ComparisonFunc = D3D12DDI_COMPARISON_FUNC_GREATER_EQUAL;
   CHECK(d3d12_sampler_params_from_static(&desc, &params, NULL) == 1);
   CHECK(params.reduction == D3D12_SAMPLER_REDUCTION_COMPARISON);
   CHECK(params.compare_enable == 1);
   CHECK(params.compare_func == D3D12_SAMPLER_COMPARE_GREATER_EQUAL);
   CHECK(params.anisotropic == 1);
   CHECK(params.max_anisotropy == 16);
}

/* 唯一的失败是空指针：描述为空、输出为空。几处表外取值同时出现时 fixups
 * 各位都记上，换算仍然完成。 */
static void
case_null_and_combined(void)
{
   D3D12DDI_SAMPLER_DESC_0096 desc;
   D3D12DDI_STATIC_SAMPLER_0100 sdesc;
   struct d3d12_sampler_params params, before;
   struct d3d12_texture_rules_error err;

   memset(&params, 0xA5, sizeof(params));
   memcpy(&before, &params, sizeof(before));
   memset(&err, 0, sizeof(err));
   CHECK(d3d12_sampler_params_from_desc(NULL, &params, &err) == 0);
   CHECK(strcmp(err.field, "desc") == 0);
   CHECK(err.value == 0);
   CHECK(err.hr == E_INVALIDARG);
   CHECK(memcmp(&params, &before, sizeof(params)) == 0);

   desc = make_desc();
   CHECK(d3d12_sampler_params_from_desc(&desc, NULL, &err) == 0);
   CHECK(strcmp(err.field, "out") == 0);
   CHECK(err.hr == E_INVALIDARG);

   memset(&err, 0, sizeof(err));
   CHECK(d3d12_sampler_params_from_static(NULL, &params, &err) == 0);
   CHECK(strcmp(err.field, "desc") == 0);
   CHECK(memcmp(&params, &before, sizeof(params)) == 0);

   /* 错误结构为空时不崩溃。 */
   CHECK(d3d12_sampler_params_from_desc(NULL, &params, NULL) == 0);
   CHECK(d3d12_sampler_params_from_static(NULL, &params, NULL) == 0);
   sdesc = make_static();
   CHECK(d3d12_sampler_params_from_static(&sdesc, NULL, NULL) == 0);

   /* 表外过滤与寻址 U 同时出现。 */
   desc = make_desc();
   desc.Filter = (D3D12DDI_FILTER)0x2;
   desc.AddressU = (D3D12DDI_TEXTURE_ADDRESS_MODE)0;
   params = expect_fixup_dynamic(
      &desc, D3D12_SAMPLER_FIXUP_FILTER | D3D12_SAMPLER_FIXUP_ADDRESS_U);
   CHECK(params.address_u == D3D12_SAMPLER_ADDRESS_REPEAT);
   CHECK(params.address_v == D3D12_SAMPLER_ADDRESS_MIRRORED_REPEAT);

   /* V 与 W 同时表外。 */
   desc = make_desc();
   desc.AddressV = (D3D12DDI_TEXTURE_ADDRESS_MODE)6;
   desc.AddressW = (D3D12DDI_TEXTURE_ADDRESS_MODE)0;
   params = expect_fixup_dynamic(&desc, D3D12_SAMPLER_FIXUP_ADDRESS_V |
                                           D3D12_SAMPLER_FIXUP_ADDRESS_W);
   CHECK(params.address_v == D3D12_SAMPLER_ADDRESS_REPEAT);
   CHECK(params.address_w == D3D12_SAMPLER_ADDRESS_REPEAT);

   /* 比较的各向异性过滤带表外标志、比较函数 9 与 17：两位都记上，比较函数按
    * 从不，各向异性钳到 16（钳制不记 fixups）。 */
   desc = make_desc();
   desc.Filter = D3D12DDI_FILTER_COMPARISON_ANISOTROPIC;
   desc.MaxAnisotropy = 17;
   desc.ComparisonFunc = (D3D12DDI_COMPARISON_FUNC)9;
   desc.Flags = (D3D12DDI_SAMPLER_FLAGS_0096)4;
   params = expect_fixup_dynamic(&desc, D3D12_SAMPLER_FIXUP_FLAGS |
                                           D3D12_SAMPLER_FIXUP_COMPARISON_FUNC);
   CHECK(params.compare_enable == 1);
   CHECK(params.compare_func == D3D12_SAMPLER_COMPARE_NEVER);
   CHECK(params.anisotropic == 1 && params.max_anisotropy == 16);

   /* 静态采样器：表外标志与边框色。 */
   sdesc = make_static();
   sdesc.Flags = (D3D12DDI_SAMPLER_FLAGS_0096)4;
   sdesc.BorderColor = (D3D12DDI_STATIC_BORDER_COLOR)5;
   expect_fixup_static(&sdesc, D3D12_SAMPLER_FIXUP_FLAGS |
                                  D3D12_SAMPLER_FIXUP_BORDER_COLOR);
}

/* fixups 的七个位各有字段名与原因短语；0、两位同时置上与表外位没有。 */
static void
case_fixup_fields(void)
{
   static const struct {
      unsigned bit;
      const char *field;
   } bits[] = {
      { D3D12_SAMPLER_FIXUP_FILTER, "Filter" },
      { D3D12_SAMPLER_FIXUP_ADDRESS_U, "AddressU" },
      { D3D12_SAMPLER_FIXUP_ADDRESS_V, "AddressV" },
      { D3D12_SAMPLER_FIXUP_ADDRESS_W, "AddressW" },
      { D3D12_SAMPLER_FIXUP_COMPARISON_FUNC, "ComparisonFunc" },
      { D3D12_SAMPLER_FIXUP_FLAGS, "Flags" },
      { D3D12_SAMPLER_FIXUP_BORDER_COLOR, "BorderColor" },
   };
   static const unsigned not_bits[] = { 0u, 0x3u, 0x80u, 0xFFFFFFFFu };
   const char *field;
   const char *reason;
   unsigned i, all = 0;

   for (i = 0; i < sizeof(bits) / sizeof(bits[0]); i++) {
      field = NULL;
      reason = NULL;
      CHECK(d3d12_sampler_fixup_field(bits[i].bit, &field, &reason));
      CHECK(field != NULL && strcmp(field, bits[i].field) == 0);
      CHECK(reason != NULL && reason[0] != '\0');
      all |= bits[i].bit;
   }
   CHECK(all == D3D12_SAMPLER_FIXUP_ALL);
   for (i = 0; i < sizeof(not_bits) / sizeof(not_bits[0]); i++) {
      field = "unchanged";
      reason = "unchanged";
      CHECK(!d3d12_sampler_fixup_field(not_bits[i], &field, &reason));
      CHECK(strcmp(field, "unchanged") == 0 && strcmp(reason, "unchanged") == 0);
   }
}

int
main(void)
{
   case_filters();
   case_address_modes();
   case_comparison_funcs();
   case_anisotropy();
   case_lod_bias();
   case_lods_and_flags();
   case_dynamic_border_colors();
   case_static();
   case_null_and_combined();
   case_fixup_fields();

   printf("d3d12_sampler_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
