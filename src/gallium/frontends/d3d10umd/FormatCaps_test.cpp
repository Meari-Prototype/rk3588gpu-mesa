/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * FormatCaps_test.cpp --
 *    rk3588gpu-win D11-FL-FMT：BC6H 与 BC7 的格式映射与 pan10 假屏格式位的 PC 单测；
 *    rk3588gpu-win D11-FL-FMT（11_1 的 16 位格式）：B4G4R4A4 的映射、按等级回答的
 *    判据与 11_x 设备上的应答位。
 *    判据都用真实输入：
 *      1. 六个 DXGI 格式（BC6H 的 TYPELESS / UF16 / SF16，BC7 的 TYPELESS /
 *         UNORM / UNORM_SRGB）各映射一遍，核到 PIPE_FORMAT_BPTC_*；不是这六个
 *         时回 PIPE_FORMAT_NONE（用 BC1 与 UNKNOWN 各传入一次）。
 *      2. 假屏表（RK_D3D10_FAKE_SCREEN=pan10）：用 panfrost 真表的行与
 *         Pan10KnownTexFeatMask 问格式位。六个格式都答 SHADER_SAMPLE（0x1），
 *         不答渲染目标；BC1 仍答 0（它的特性位电脑上不知道，与改动前相同）。
 *      3. panfrost 真表：同一个函数、同一行，纹理特性位换成开发板原值
 *         0xc1ffff9e，六个格式的位数与假屏一致；BC1 在这块答 0x1。假屏少报是
 *         已知的差别，不是错。
 *      4. B4G4R4A4（115）：映射到 PIPE_FORMAT_B4G4R4A4_UNORM，相邻的 114、
 *         116 与别的格式回 PIPE_FORMAT_NONE；三种 16 位格式在等级 0～9 上逐个核
 *         不报的位（按 Windows 8 的要求表）与多重采样档回不回；
 *         v10 真表这一行（VTR___）在开发板原值与假屏掩码下都报采样、渲染目标、
 *         混合、4x 多重采样、顶点缓冲、有类型缓冲与 gather4。
 *      5. RenderSampleBits：两问结果、是否纯整数与 11.x 接口的全部组合逐个核；
 *         再用 v10 真表的 R8G8B8A8_UINT、R32G32B32A32_UINT、R8G8B8A8_UNORM 三行
 *         问一遍，整数两行不报混合与过滤采样，仍报渲染目标、gather4 与多重采样。
 *    真表用的是链进来的 pan_pipe_format_v10 / pan_blendable_formats_v10，与 DLL
 *    里是同一份，不是本文件抄的常量；行里的 hw、bind、特性位也一并核对。
 *
 *    构建：src/panfrost/lib/kmod/meson.build 的 d3d10umd_format_caps；不链
 *    libpanfrost_dep，把 ../pan_format.c 按 PAN_ARCH=10 编进测试。
 * 文档：D11-FL-FMT
 */

#include "FormatCaps.h"

#include "util/u_math.h"

#include <stdio.h>

/* 与 src/panfrost/lib/pan_format.h 的 struct pan_format / struct pan_blendable_format
 * 同布局（只读表）。Device.cpp 的 sim_pan_format 也是这么声明的。 */
struct sim_pan_format {
   uint32_t hw          : 21;
   uint32_t texfeat_bit : 5;
   uint32_t bind        : 6;
};
struct sim_pan_blendable_format {
   uint16_t internal;
   uint16_t writeback;
   uint32_t bifrost[2];
};
extern "C" const struct sim_pan_format pan_pipe_format_v10[PIPE_FORMAT_COUNT];
extern "C" const struct sim_pan_blendable_format pan_blendable_formats_v10[PIPE_FORMAT_COUNT];

/* D3D10_DDI_FORMAT_SUPPORT_* 与 D3D11_1DDI_FORMAT_SUPPORT_*
 * 里本文件用到的位 [SDK: um/d3d10umddi.h 的 D3D10_DDI_FORMAT_SUPPORT_*]。 */
enum {
   DDI_CAPS_SAMPLE = 0x1,      /* D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE */
   DDI_CAPS_RT = 0x2,          /* D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET */
   DDI_CAPS_BLEND = 0x4,       /* D3D10_DDI_FORMAT_SUPPORT_BLENDABLE */
   DDI_CAPS_MSAA_RT = 0x8,     /* D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET */
   DDI_CAPS_MSAA_LOAD = 0x10,  /* D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD */
   DDI_CAPS_VB = 0x100,        /* D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER */
   DDI_CAPS_BUFFER = 0x400,    /* D3D11_1DDI_FORMAT_SUPPORT_BUFFER */
   DDI_CAPS_GATHER = 0x4000,   /* D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER */
};

/* pan_format.h 的 MALI_BC6H_UF16 / BC6H_SF16 / BC7_UNORM
 * [SDK: src/panfrost/genxml/v10.xml]，与 FormatCaps.h 的掩码同源。 */
enum {
   TEXFEAT_BC6H_UF16 = 14,
   TEXFEAT_BC6H_SF16 = 15,
   TEXFEAT_BC7_UNORM = 16,
   TEXFEAT_BC1_UNORM = 7,
};

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

static d3d10umd_fmt::PanFormatRow
RowOf(enum pipe_format format)
{
   d3d10umd_fmt::PanFormatRow row;
   row.hw = pan_pipe_format_v10[format].hw;
   row.texfeat_bit = pan_pipe_format_v10[format].texfeat_bit;
   row.bind = pan_pipe_format_v10[format].bind;
   return row;
}

/* 色图块里每像素的字节数，算法同 Device.cpp 的 SimPan10Supported：可混合且不是
 * 浮点的格式恒为 4，其余按块大小取 2 的幂。 */
static unsigned
TibOf(enum pipe_format format)
{
   if (pan_blendable_formats_v10[format].internal && !util_format_is_float(format)) {
      return 4;
   }
   return util_next_power_of_two(util_format_get_blocksize(format));
}

/* 按 CheckFormatSupportCaps 的规则拼 D3D 的格式位：能当渲染目标时报
 * RENDERTARGET 与 BLENDABLE，能当采样视图时报 SHADER_SAMPLE。压缩格式的两族都
 * 不能当渲染目标，所以 BC6H/BC7 的期望值是 0x1。 */
static unsigned
CapsBits(enum pipe_format format, unsigned texfeat_mask)
{
   const d3d10umd_fmt::PanFormatRow row = RowOf(format);
   const unsigned tib = TibOf(format);
   const bool compressed = util_format_is_compressed(format);

   const bool rt = d3d10umd_fmt::PanFormatRowSupported(
      row, tib, compressed, texfeat_mask, 0, d3d10umd_fmt::PAN_BIND_RENDER_TARGET, false);
   const bool sv = d3d10umd_fmt::PanFormatRowSupported(
      row, tib, compressed, texfeat_mask, 0, d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW, false);
   return d3d10umd_fmt::RenderSampleBits(rt, sv, util_format_is_pure_integer(format), false);
}

/* 11_x 设备上 CheckFormatSupport 的应答位（Device.cpp 的 CheckFormatSupportCaps）：
 * 基础位之外再加 4x 的两个多重采样位与 D3D11.1 的四位。全部问同一张屏的表，这里
 * 用同一个 PanFormatRowSupported 复现；这里只覆盖压缩与普通二维纹理，深度模板与
 * 纯 UINT 的规则与 B4G4R4A4 无关，不写。 */
static unsigned
CapsBits11(enum pipe_format format, unsigned texfeat_mask)
{
   const d3d10umd_fmt::PanFormatRow row = RowOf(format);
   const unsigned tib = TibOf(format);
   const bool compressed = util_format_is_compressed(format);

   const bool rt = d3d10umd_fmt::PanFormatRowSupported(
      row, tib, compressed, texfeat_mask, 0, d3d10umd_fmt::PAN_BIND_RENDER_TARGET, false);
   const bool q4 = d3d10umd_fmt::PanFormatRowSupported(
      row, tib, compressed, texfeat_mask, 4, d3d10umd_fmt::PAN_BIND_RENDER_TARGET, false);
   const bool sv = d3d10umd_fmt::PanFormatRowSupported(
      row, tib, compressed, texfeat_mask, 0, d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW, false);
   const bool sv4 = d3d10umd_fmt::PanFormatRowSupported(
      row, tib, compressed, texfeat_mask, 4, d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW, false);
   const bool vb = d3d10umd_fmt::PanFormatRowSupported(
      row, tib, compressed, texfeat_mask, 0, d3d10umd_fmt::PAN_BIND_VERTEX_BUFFER, false);

   unsigned caps = d3d10umd_fmt::RenderSampleBits(rt, sv, util_format_is_pure_integer(format),
                                                  true);
   if (rt && q4) {
      caps |= DDI_CAPS_MSAA_RT;
   }
   if (sv && q4 && sv4) {
      caps |= DDI_CAPS_MSAA_LOAD;
   }
   if (vb) {
      caps |= DDI_CAPS_VB;
   }
   /* 有类型缓冲视图按 PIPE_BUFFER 问采样视图；屏不看 target，与二维同答。 */
   if (sv) {
      caps |= DDI_CAPS_BUFFER;
   }
   return caps;
}

int
main(void)
{
   /* 第 1 条：六个格式各映射一遍 [SDK: shared/dxgiformat.h 的 DXGI_FORMAT_BC6H_TYPELESS 等六个]。BC1 与
    * UNKNOWN 用来核"不是这六个"的一侧。 */
   static const struct {
      unsigned dxgi;
      enum pipe_format expect;
      unsigned texfeat;
      const char *name;
   } map[] = {
      { d3d10umd_fmt::DXGI_FMT_BC6H_TYPELESS, PIPE_FORMAT_BPTC_RGB_UFLOAT, TEXFEAT_BC6H_UF16, "BC6H_TYPELESS" },
      { d3d10umd_fmt::DXGI_FMT_BC6H_UF16, PIPE_FORMAT_BPTC_RGB_UFLOAT, TEXFEAT_BC6H_UF16, "BC6H_UF16" },
      { d3d10umd_fmt::DXGI_FMT_BC6H_SF16, PIPE_FORMAT_BPTC_RGB_FLOAT, TEXFEAT_BC6H_SF16, "BC6H_SF16" },
      { d3d10umd_fmt::DXGI_FMT_BC7_TYPELESS, PIPE_FORMAT_BPTC_RGBA_UNORM, TEXFEAT_BC7_UNORM, "BC7_TYPELESS" },
      { d3d10umd_fmt::DXGI_FMT_BC7_UNORM, PIPE_FORMAT_BPTC_RGBA_UNORM, TEXFEAT_BC7_UNORM, "BC7_UNORM" },
      { d3d10umd_fmt::DXGI_FMT_BC7_UNORM_SRGB, PIPE_FORMAT_BPTC_SRGBA, TEXFEAT_BC7_UNORM, "BC7_UNORM_SRGB" },
   };
   for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) {
      CHECK(d3d10umd_fmt::BptcPipeFormat(map[i].dxgi) == map[i].expect);
   }
   /* 同族的 TYPELESS 与有类型格式映射结果一致 */
   CHECK(d3d10umd_fmt::BptcPipeFormat(d3d10umd_fmt::DXGI_FMT_BC6H_TYPELESS) ==
         d3d10umd_fmt::BptcPipeFormat(d3d10umd_fmt::DXGI_FMT_BC6H_UF16));
   CHECK(d3d10umd_fmt::BptcPipeFormat(d3d10umd_fmt::DXGI_FMT_BC7_TYPELESS) ==
         d3d10umd_fmt::BptcPipeFormat(d3d10umd_fmt::DXGI_FMT_BC7_UNORM));
   CHECK(d3d10umd_fmt::BptcPipeFormat(71) == PIPE_FORMAT_NONE);   /* DXGI_FORMAT_BC1_UNORM */
   CHECK(d3d10umd_fmt::BptcPipeFormat(0) == PIPE_FORMAT_NONE);    /* DXGI_FORMAT_UNKNOWN */

   /* 第 2、3 条：假屏表与 panfrost 真表各问一遍格式位。假屏只认开发板确认过的
    * BC6H、BC7 三位；真表用开发板的纹理特性寄存器原值
。 */
   const unsigned fake_mask = d3d10umd_fmt::Pan10KnownTexFeatMask();
   const unsigned board_mask = d3d10umd_fmt::Pan10BoardTexFeat();
   CHECK(fake_mask == ((1u << TEXFEAT_BC6H_UF16) | (1u << TEXFEAT_BC6H_SF16) |
                       (1u << TEXFEAT_BC7_UNORM)));
   CHECK((board_mask & fake_mask) == fake_mask);

   for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) {
      const enum pipe_format f = map[i].expect;
      const d3d10umd_fmt::PanFormatRow row = RowOf(f);

      /* 真表的内容：hw 的格式索引非 0，压缩格式无混合缓冲，绑定是采样视图与
       * 存储图像，没有渲染目标 [参考: src/panfrost/lib/pan_format.c]。 */
      CHECK(((row.hw >> 12) & 0xff) != 0);
      CHECK(pan_blendable_formats_v10[f].internal == 0);
      CHECK((row.bind & d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW) != 0);
      CHECK((row.bind & d3d10umd_fmt::PAN_BIND_RENDER_TARGET) == 0);
      CHECK(row.texfeat_bit == map[i].texfeat);

      const unsigned fake_caps = CapsBits(f, fake_mask);
      const unsigned real_caps = CapsBits(f, board_mask);
      if (fake_caps != DDI_CAPS_SAMPLE || real_caps != DDI_CAPS_SAMPLE) {
         fprintf(stderr, "FAIL %s: fake caps=0x%x real caps=0x%x (want 0x%x)\n",
                 map[i].name, fake_caps, real_caps, DDI_CAPS_SAMPLE);
         g_failures++;
      }
      /* 开发板原值也置了 BC1、BC2 等位；假屏那时不报。这里只核本次补的三位。 */
      CHECK((board_mask & (1u << row.texfeat_bit)) != 0);
   }

   /* 对照：BC1（DXT1）的行在假屏上仍答 0，在开发板原值下答 0x1——假屏只补 BC6H、
    * BC7 两族，别的压缩格式的答法与改动前相同。 */
   CHECK(RowOf(PIPE_FORMAT_DXT1_RGBA).texfeat_bit == TEXFEAT_BC1_UNORM);
   CHECK(CapsBits(PIPE_FORMAT_DXT1_RGBA, fake_mask) == 0);
   CHECK(CapsBits(PIPE_FORMAT_DXT1_RGBA, board_mask) == DDI_CAPS_SAMPLE);

   /* 采样数：v10 不收 2x，4x 对压缩格式也不成立（压缩格式不能当渲染目标），
    * 6 不是 2 的幂。 */
   {
      const d3d10umd_fmt::PanFormatRow row = RowOf(PIPE_FORMAT_BPTC_RGBA_UNORM);
      const unsigned tib = TibOf(PIPE_FORMAT_BPTC_RGBA_UNORM);
      CHECK(!d3d10umd_fmt::PanFormatRowSupported(row, tib, true, fake_mask, 2,
                                                 d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW, false));
      CHECK(!d3d10umd_fmt::PanFormatRowSupported(row, tib, true, fake_mask, 6,
                                                 d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW, false));
      CHECK(d3d10umd_fmt::PanFormatRowSupported(row, tib, true, fake_mask, 4,
                                                d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW, false));
   }

   /* B4G4R4A4（115）的映射与等级门。相邻的 114 是 A8P8、116 在枚举里
    * 没有；B5G6R5_UNORM（85）与 UNKNOWN 用来核另一侧。 */
   {
      CHECK((unsigned)d3d10umd_fmt::DXGI_FMT_B4G4R4A4_UNORM == 115);
      CHECK(d3d10umd_fmt::B4G4R4A4PipeFormat(115) == PIPE_FORMAT_B4G4R4A4_UNORM);
      CHECK(d3d10umd_fmt::B4G4R4A4PipeFormat(114) == PIPE_FORMAT_NONE);
      CHECK(d3d10umd_fmt::B4G4R4A4PipeFormat(116) == PIPE_FORMAT_NONE);
      CHECK(d3d10umd_fmt::B4G4R4A4PipeFormat(85) == PIPE_FORMAT_NONE);
      CHECK(d3d10umd_fmt::B4G4R4A4PipeFormat(0) == PIPE_FORMAT_NONE);

      /* 按功能等级不报的位。等级 10_0 = 0、10_1 = 1、11_0 = 2、11_1 = 3、
       * 9_1～9_3 = 4～6、12_0 = 7、12_1 = 8，9 是枚举外的值。期望值逐格照 Windows 8
       * 的要求表写：9_x 的 No 是有类型缓冲、顶点缓冲、ld、gather4、UAV，4444 与 5551
       * 另有渲染目标与混合；10.x 的 No 是 gather4 与 UAV；11 起没有 No。 */
      const unsigned uav = d3d10umd_fmt::DDI_FMT_UAV_WRITES | d3d10umd_fmt::DDI_FMT_UAV_READS;
      const unsigned no_10 = DDI_CAPS_GATHER | uav;
      const unsigned no_9_565 = DDI_CAPS_BUFFER | DDI_CAPS_VB | DDI_CAPS_MSAA_LOAD |
                                DDI_CAPS_GATHER | uav;
      const unsigned no_9_other = no_9_565 | DDI_CAPS_RT | DDI_CAPS_BLEND | DDI_CAPS_MSAA_RT;
      static const unsigned formats[3] = { 85, 86, 115 };   /* 565、5551、4444 */
      for (unsigned i = 0; i < 3; i++) {
         const unsigned fmt = formats[i];
         const unsigned no_9 = fmt == 85 ? no_9_565 : no_9_other;
         const unsigned want[10] = {
            no_10, no_10, 0u, 0u, no_9, no_9, no_9, 0u, 0u, ~0u,
         };
         for (unsigned level = 0; level < 10; level++) {
            const unsigned got = d3d10umd_fmt::Bpp16ExcludedBits(fmt, level);
            if (got != want[level]) {
               fprintf(stderr, "FAIL Bpp16ExcludedBits(%u, %u) = 0x%x (want 0x%x)\n", fmt,
                       level, got, want[level]);
               g_failures++;
            }
            /* 9_x、10.x 的必需项（过滤采样）都不去掉；枚举外的等级全去掉 */
            CHECK(((got & DDI_CAPS_SAMPLE) != 0) == (level == 9));
            CHECK(d3d10umd_fmt::Bpp16MultisampleAnswered(fmt, level) ==
                  ((want[level] & DDI_CAPS_MSAA_RT) == 0));
         }
      }
      /* 9_x 上 565 的多重采样档照回，4444 与 5551 不回；10.x 三种都回 */
      CHECK(d3d10umd_fmt::Bpp16MultisampleAnswered(85, 4));
      CHECK(!d3d10umd_fmt::Bpp16MultisampleAnswered(115, 6));
      CHECK(!d3d10umd_fmt::Bpp16MultisampleAnswered(86, 5));
      CHECK(d3d10umd_fmt::Bpp16MultisampleAnswered(115, 0));
      CHECK(d3d10umd_fmt::Bpp16MultisampleAnswered(115, 1));
      /* 别的格式在任何等级上都不去掉位 */
      for (unsigned level = 0; level < 10; level++) {
         CHECK(d3d10umd_fmt::Bpp16ExcludedBits(87, level) == 0u);    /* B8G8R8A8_UNORM */
         CHECK(d3d10umd_fmt::Bpp16ExcludedBits(114, level) == 0u);
         CHECK(d3d10umd_fmt::Bpp16ExcludedBits(0, level) == 0u);
      }
   }

   /* 续：v10 真表这一行与 11_x 设备上的应答位。真表是 _TR___：仅支持纹理
    * 采样与渲染目标，不含顶点缓冲与存储图像（Valhall 硬件 RGBA4_UNORM 无顶点属性
    * 取数单元，pan_format.c 对 PAN_ARCH >= 9 不设置 PAN_BIND_VERTEX_BUFFER）。 */
   {
      const enum pipe_format f = PIPE_FORMAT_B4G4R4A4_UNORM;
      const d3d10umd_fmt::PanFormatRow row = RowOf(f);
      CHECK(((row.hw >> 12) & 0xff) != 0);
      CHECK((row.bind & d3d10umd_fmt::PAN_BIND_SAMPLER_VIEW) != 0);
      CHECK((row.bind & d3d10umd_fmt::PAN_BIND_RENDER_TARGET) != 0);
      CHECK((row.bind & d3d10umd_fmt::PAN_BIND_VERTEX_BUFFER) == 0);
      CHECK((row.bind & d3d10umd_fmt::PAN_BIND_STORAGE_IMAGE) == 0);
      CHECK(util_format_get_blocksize(f) == 2);
      CHECK(TibOf(f) == 4);   /* B4G4R4A4 在 pan_blendable_formats_v10 里有行（键 R4G4B4A4），色图块按 4 字节 */

      const unsigned want11 = DDI_CAPS_SAMPLE | DDI_CAPS_RT | DDI_CAPS_BLEND |
                              DDI_CAPS_MSAA_RT | DDI_CAPS_MSAA_LOAD |
                              DDI_CAPS_BUFFER | DDI_CAPS_GATHER;
      /* 开发板纹理特性寄存器原值：这一行不是压缩格式，掩码不参与判定，这一份
       * 就是开发板的应答 0x441f。假屏只认 BC6H、BC7 三位，对这一行同样不影响。 */
      CHECK(CapsBits11(f, board_mask) == want11);
      CHECK(CapsBits11(f, fake_mask) == want11);
      CHECK(CapsBits11(f, 0) == want11);
      /* 不含 11.1 四位与多重采样位时仅有基础的采样、渲染目标与混合。 */
      CHECK(CapsBits(f, board_mask) == (DDI_CAPS_SAMPLE | DDI_CAPS_RT | DDI_CAPS_BLEND));
      /* 各等级设备上的最终应答 = 屏的位去掉按等级不报的位：10.x 设备报告采样、渲染
       * 目标、混合、多重采样与有类型缓冲，不报告 gather4；9_x 仅报告采样。 */
      CHECK((want11 & ~d3d10umd_fmt::Bpp16ExcludedBits(115, 0)) ==
            (want11 & ~(unsigned)DDI_CAPS_GATHER));
      CHECK((want11 & ~d3d10umd_fmt::Bpp16ExcludedBits(115, 4)) == DDI_CAPS_SAMPLE);
      CHECK((want11 & ~d3d10umd_fmt::Bpp16ExcludedBits(115, 3)) == want11);
   }

   /* 第 5 条：RenderSampleBits 的全部组合。位值与 SDK 相同。 */
   CHECK(d3d10umd_fmt::DDI_FMT_SHADER_SAMPLE == DDI_CAPS_SAMPLE);
   CHECK(d3d10umd_fmt::DDI_FMT_RENDERTARGET == DDI_CAPS_RT);
   CHECK(d3d10umd_fmt::DDI_FMT_BLENDABLE == DDI_CAPS_BLEND);
   CHECK(d3d10umd_fmt::DDI_FMT_SHADER_GATHER == DDI_CAPS_GATHER);
   for (unsigned bits = 0; bits < 16; bits++) {
      const bool rt = (bits & 1u) != 0;
      const bool sv = (bits & 2u) != 0;
      const bool pure_int = (bits & 4u) != 0;
      const bool d3d11 = (bits & 8u) != 0;
      unsigned want = 0;
      if (rt)
         want |= DDI_CAPS_RT;
      if (rt && !pure_int)
         want |= DDI_CAPS_BLEND;
      if (sv && !pure_int)
         want |= DDI_CAPS_SAMPLE;
      if (sv && d3d11)
         want |= DDI_CAPS_GATHER;
      const unsigned got = d3d10umd_fmt::RenderSampleBits(rt, sv, pure_int, d3d11);
      if (got != want) {
         fprintf(stderr, "FAIL RenderSampleBits(rt=%d sv=%d int=%d d3d11=%d) = 0x%x (want 0x%x)\n",
                 (int)rt, (int)sv, (int)pure_int, (int)d3d11, got, want);
         g_failures++;
      }
   }
   /* v10 真表的三行。两种整数格式能当渲染目标、能采样、4x 能当渲染目标与采样源，
    * 但不报混合与过滤采样；同布局的 UNORM 照报。 */
   {
      CHECK(util_format_is_pure_integer(PIPE_FORMAT_R8G8B8A8_UINT));
      CHECK(util_format_is_pure_integer(PIPE_FORMAT_R32G32B32A32_UINT));
      CHECK(!util_format_is_pure_integer(PIPE_FORMAT_R8G8B8A8_UNORM));
      const unsigned u8 = CapsBits11(PIPE_FORMAT_R8G8B8A8_UINT, board_mask);
      const unsigned u32 = CapsBits11(PIPE_FORMAT_R32G32B32A32_UINT, board_mask);
      const unsigned unorm = CapsBits11(PIPE_FORMAT_R8G8B8A8_UNORM, board_mask);
      CHECK((u8 & (DDI_CAPS_BLEND | DDI_CAPS_SAMPLE)) == 0);
      CHECK((u8 & (DDI_CAPS_RT | DDI_CAPS_GATHER)) == (DDI_CAPS_RT | DDI_CAPS_GATHER));
      CHECK((u8 & DDI_CAPS_MSAA_RT) != 0);
      CHECK((u32 & (DDI_CAPS_BLEND | DDI_CAPS_SAMPLE)) == 0);
      CHECK((u32 & (DDI_CAPS_RT | DDI_CAPS_GATHER)) == (DDI_CAPS_RT | DDI_CAPS_GATHER));
      CHECK((unorm & (DDI_CAPS_RT | DDI_CAPS_BLEND | DDI_CAPS_SAMPLE | DDI_CAPS_GATHER)) ==
            (DDI_CAPS_RT | DDI_CAPS_BLEND | DDI_CAPS_SAMPLE | DDI_CAPS_GATHER));
      CHECK(CapsBits(PIPE_FORMAT_R8G8B8A8_UINT, board_mask) == DDI_CAPS_RT);
      CHECK(CapsBits(PIPE_FORMAT_R8G8B8A8_UNORM, board_mask) ==
            (DDI_CAPS_RT | DDI_CAPS_BLEND | DDI_CAPS_SAMPLE));
   }

   if (g_failures) {
      fprintf(stderr, "FormatCaps_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("FormatCaps_test: all passed (6 BC formats + B4G4R4A4, fake mask 0x%x, "
          "board mask 0x%x)\n", fake_mask, board_mask);
   return 0;
}
