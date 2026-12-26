/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavClearPolicy_test.cpp --
 *    rk3588gpu-win D11-UAV-CLEAR：可读写资源清除的格式换算单测。判据：
 *      1. 11_0 硬件格式表里"有类型 UAV 写"的 40 个格式逐个核 Uint 换算：
 *         每个通道取对应分量的低位，位宽与位移按 DXGI 格式的语义写在本文的
 *         通道表里（不取 util_format_description 的答案），逐字节比模式。
 *      2. Float 换算只对这 40 个格式里的浮点 / UNORM / SNORM 21 个成立，
 *         整数 19 个拒绝。8 位 UNORM 的 0x40 / 0xBF 与探针 uav_clear 的期望
 *         值一致；UNORM / SNORM 的缩放与夹范围按各通道位宽逐格式核（容差 1
 *         LSB），浮点通道按 IEEE 位型逐格式核。
 *      3. 原始与结构化缓冲（PIPE_FORMAT_NONE）的 Uint 换算是 4 字节的
 *         Values[0]（探针 exp_raw 的取值），Float 清除拒绝。
 *      4. 通道表与 util_format_description 的真表逐格式一致：通道数、每位宽、
 *         哪个分量进哪个通道、块字节数。两边任一处变了都能抓到。
 *      5. ClearView：整数格式的浮点颜色向零取整并夹紧（探针的 235.7、-1、
 *         NaN、1e10）；视图类型按头文件每个取值与表外值；矩形空、倒置、
 *         越界；NumRects 为 0 而指针非空。viewType 12 是开发板实测的 UAV。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_clear（链
 *    idep_mesautil，用真的 util_format_description 与 pack_rgba_float）。
 * 文档：D11-UAV-CLEAR
 */

#include "UavClearPolicy.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/half_float.h"

static int g_failures;

/* 单精度浮点的位型（期望值用）。 */
static uint32_t
F32Bits(float f)
{
   uint32_t bits;
   memcpy(&bits, &f, sizeof bits);
   return bits;
}

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

#define CHECK_MSG(cond, ...)                                                   \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                  \
         fprintf(stderr, __VA_ARGS__);                                         \
         fprintf(stderr, "\n");                                                \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

/* 通道类型。DXGI 的有类型 UAV 写格式只有这五类通道。 */
enum ChanType {
   CH_FLOAT = 0,
   CH_UINT,
   CH_SINT,
   CH_UNORM,
   CH_SNORM,
};

/* 11_0 硬件格式表的有类型 UAV 写格式（40 个），通道按元素里的低位到高位
 * 排列。bits 是通道位宽，src 是该通道取 Values 的哪个分量（D3D 的通道顺序
 * 是 R、G、B、A；A8_UNORM 只有 A 通道，取 Values[3]）。格式号与名字与
 * Format.cpp 的映射与格式表一致。 */
struct FmtCase {
   unsigned dxgi;
   enum pipe_format pipe;
   const char *name;
   unsigned nchan;
   enum ChanType type;
   unsigned bits[4];
   unsigned src[4];
};

static const struct FmtCase formats[] = {
   { 2, PIPE_FORMAT_R32G32B32A32_FLOAT, "R32G32B32A32_FLOAT", 4, CH_FLOAT, {32, 32, 32, 32}, {0, 1, 2, 3} },
   { 3, PIPE_FORMAT_R32G32B32A32_UINT, "R32G32B32A32_UINT", 4, CH_UINT, {32, 32, 32, 32}, {0, 1, 2, 3} },
   { 4, PIPE_FORMAT_R32G32B32A32_SINT, "R32G32B32A32_SINT", 4, CH_SINT, {32, 32, 32, 32}, {0, 1, 2, 3} },
   { 10, PIPE_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT", 4, CH_FLOAT, {16, 16, 16, 16}, {0, 1, 2, 3} },
   { 11, PIPE_FORMAT_R16G16B16A16_UNORM, "R16G16B16A16_UNORM", 4, CH_UNORM, {16, 16, 16, 16}, {0, 1, 2, 3} },
   { 12, PIPE_FORMAT_R16G16B16A16_UINT, "R16G16B16A16_UINT", 4, CH_UINT, {16, 16, 16, 16}, {0, 1, 2, 3} },
   { 13, PIPE_FORMAT_R16G16B16A16_SNORM, "R16G16B16A16_SNORM", 4, CH_SNORM, {16, 16, 16, 16}, {0, 1, 2, 3} },
   { 14, PIPE_FORMAT_R16G16B16A16_SINT, "R16G16B16A16_SINT", 4, CH_SINT, {16, 16, 16, 16}, {0, 1, 2, 3} },
   { 16, PIPE_FORMAT_R32G32_FLOAT, "R32G32_FLOAT", 2, CH_FLOAT, {32, 32}, {0, 1} },
   { 17, PIPE_FORMAT_R32G32_UINT, "R32G32_UINT", 2, CH_UINT, {32, 32}, {0, 1} },
   { 18, PIPE_FORMAT_R32G32_SINT, "R32G32_SINT", 2, CH_SINT, {32, 32}, {0, 1} },
   { 24, PIPE_FORMAT_R10G10B10A2_UNORM, "R10G10B10A2_UNORM", 4, CH_UNORM, {10, 10, 10, 2}, {0, 1, 2, 3} },
   { 25, PIPE_FORMAT_R10G10B10A2_UINT, "R10G10B10A2_UINT", 4, CH_UINT, {10, 10, 10, 2}, {0, 1, 2, 3} },
   { 26, PIPE_FORMAT_R11G11B10_FLOAT, "R11G11B10_FLOAT", 3, CH_FLOAT, {11, 11, 10}, {0, 1, 2} },
   { 28, PIPE_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", 4, CH_UNORM, {8, 8, 8, 8}, {0, 1, 2, 3} },
   { 30, PIPE_FORMAT_R8G8B8A8_UINT, "R8G8B8A8_UINT", 4, CH_UINT, {8, 8, 8, 8}, {0, 1, 2, 3} },
   { 31, PIPE_FORMAT_R8G8B8A8_SNORM, "R8G8B8A8_SNORM", 4, CH_SNORM, {8, 8, 8, 8}, {0, 1, 2, 3} },
   { 32, PIPE_FORMAT_R8G8B8A8_SINT, "R8G8B8A8_SINT", 4, CH_SINT, {8, 8, 8, 8}, {0, 1, 2, 3} },
   { 34, PIPE_FORMAT_R16G16_FLOAT, "R16G16_FLOAT", 2, CH_FLOAT, {16, 16}, {0, 1} },
   { 35, PIPE_FORMAT_R16G16_UNORM, "R16G16_UNORM", 2, CH_UNORM, {16, 16}, {0, 1} },
   { 36, PIPE_FORMAT_R16G16_UINT, "R16G16_UINT", 2, CH_UINT, {16, 16}, {0, 1} },
   { 37, PIPE_FORMAT_R16G16_SNORM, "R16G16_SNORM", 2, CH_SNORM, {16, 16}, {0, 1} },
   { 38, PIPE_FORMAT_R16G16_SINT, "R16G16_SINT", 2, CH_SINT, {16, 16}, {0, 1} },
   { 41, PIPE_FORMAT_R32_FLOAT, "R32_FLOAT", 1, CH_FLOAT, {32}, {0} },
   { 42, PIPE_FORMAT_R32_UINT, "R32_UINT", 1, CH_UINT, {32}, {0} },
   { 43, PIPE_FORMAT_R32_SINT, "R32_SINT", 1, CH_SINT, {32}, {0} },
   { 49, PIPE_FORMAT_R8G8_UNORM, "R8G8_UNORM", 2, CH_UNORM, {8, 8}, {0, 1} },
   { 50, PIPE_FORMAT_R8G8_UINT, "R8G8_UINT", 2, CH_UINT, {8, 8}, {0, 1} },
   { 51, PIPE_FORMAT_R8G8_SNORM, "R8G8_SNORM", 2, CH_SNORM, {8, 8}, {0, 1} },
   { 52, PIPE_FORMAT_R8G8_SINT, "R8G8_SINT", 2, CH_SINT, {8, 8}, {0, 1} },
   { 54, PIPE_FORMAT_R16_FLOAT, "R16_FLOAT", 1, CH_FLOAT, {16}, {0} },
   { 56, PIPE_FORMAT_R16_UNORM, "R16_UNORM", 1, CH_UNORM, {16}, {0} },
   { 57, PIPE_FORMAT_R16_UINT, "R16_UINT", 1, CH_UINT, {16}, {0} },
   { 58, PIPE_FORMAT_R16_SNORM, "R16_SNORM", 1, CH_SNORM, {16}, {0} },
   { 59, PIPE_FORMAT_R16_SINT, "R16_SINT", 1, CH_SINT, {16}, {0} },
   { 61, PIPE_FORMAT_R8_UNORM, "R8_UNORM", 1, CH_UNORM, {8}, {0} },
   { 62, PIPE_FORMAT_R8_UINT, "R8_UINT", 1, CH_UINT, {8}, {0} },
   { 63, PIPE_FORMAT_R8_SNORM, "R8_SNORM", 1, CH_SNORM, {8}, {0} },
   { 64, PIPE_FORMAT_R8_SINT, "R8_SINT", 1, CH_SINT, {8}, {0} },
   { 65, PIPE_FORMAT_A8_UNORM, "A8_UNORM", 1, CH_UNORM, {8}, {3} },
};

static const unsigned num_formats = sizeof formats / sizeof formats[0];

static bool
IsIntegerType(enum ChanType t)
{
   return t == CH_UINT || t == CH_SINT;
}

/* 通道表的总位数换算成块字节数（四舍五入到整字节，再向上取到 4 的倍数由
 * 驱动侧负责；40 个格式的块字节数都是 1、2、4、8、16）。 */
static unsigned
TableBlockBytes(const struct FmtCase *f)
{
   unsigned total_bits = 0;
   for (unsigned c = 0; c < f->nchan; c++)
      total_bits += f->bits[c];
   return (total_bits + 7u) / 8u;
}

/* 按通道表算 Uint 换算的期望模式。 */
static void
ExpectedUintPattern(const struct FmtCase *f, const uint32_t values[4],
                    uint8_t out[16])
{
   memset(out, 0, 16);
   unsigned shift = 0;
   for (unsigned c = 0; c < f->nchan; c++) {
      const unsigned bits = f->bits[c];
      const uint32_t mask = bits == 32 ? 0xffffffffu : ((1u << bits) - 1u);
      const uint32_t v = values[f->src[c]] & mask;
      for (unsigned b = 0; b < bits; b++) {
         if (v & (1u << b)) {
            const unsigned bit = shift + b;
            out[bit / 8] |= (uint8_t)(1u << (bit % 8));
         }
      }
      shift += bits;
   }
}

/* 取模式里第 c 个通道的原始位（未做符号扩展），按通道表累加位移。 */
static uint32_t
PatternChannel(const uint8_t pattern[16], const struct FmtCase *f, unsigned c)
{
   unsigned shift = 0;
   for (unsigned i = 0; i < c; i++)
      shift += f->bits[i];

   uint32_t v = 0;
   for (unsigned b = 0; b < f->bits[c]; b++) {
      const unsigned bit = shift + b;
      if (pattern[bit / 8] & (1u << (bit % 8)))
         v |= 1u << b;
   }
   return v;
}

/* 通道表与 util_format_description 的真表核一遍。 */
static void
TestChannelTableMatchesDescription(void)
{
   CHECK(num_formats == 40);

   for (unsigned i = 0; i < num_formats; i++) {
      const struct FmtCase *f = &formats[i];
      const struct util_format_description *desc =
         util_format_description(f->pipe);

      CHECK_MSG(desc != NULL, "%s: no util_format_description", f->name);
      if (!desc)
         continue;

      CHECK_MSG(desc->nr_channels == f->nchan, "%s: nr_channels %u want %u",
                f->name, desc->nr_channels, f->nchan);

      for (unsigned c = 0; c < f->nchan && c < desc->nr_channels; c++) {
         CHECK_MSG(desc->channel[c].size == f->bits[c],
                   "%s: channel %u size %u want %u", f->name, c,
                   desc->channel[c].size, f->bits[c]);

         /* 哪个分量进这个通道：swizzle[src] == Channel。 */
         CHECK_MSG(desc->swizzle[f->src[c]] == c,
                   "%s: swizzle[%u]=%u want channel %u", f->name, f->src[c],
                   desc->swizzle[f->src[c]], c);
      }

      CHECK_MSG(util_format_get_blocksize(f->pipe) == TableBlockBytes(f),
                "%s: blocksize %u want %u", f->name,
                util_format_get_blocksize(f->pipe), TableBlockBytes(f));

      /* 通道类型与 util 的判定一致（UINT / SINT / 纯浮点）；UNORM 与 SNORM
       * 都属 normalized 的无符号 / 有符号。 */
      if (f->type == CH_UINT)
         CHECK_MSG(util_format_is_pure_uint(f->pipe), "%s: not pure uint",
                   f->name);
      if (f->type == CH_SINT)
         CHECK_MSG(util_format_is_pure_sint(f->pipe), "%s: not pure sint",
                   f->name);
      if (f->type == CH_UNORM || f->type == CH_SNORM) {
         for (unsigned c = 0; c < f->nchan; c++) {
            const struct util_format_channel_description *ch =
               &desc->channel[c];
            CHECK_MSG(ch->normalized, "%s: channel %u not normalized", f->name,
                      c);
            CHECK_MSG((f->type == CH_UNORM) ==
                         (ch->type == UTIL_FORMAT_TYPE_UNSIGNED),
                      "%s: channel %u signedness", f->name, c);
         }
      }
   }
}

/* 判据 1：40 个格式各核一遍 Uint 换算。 */
static void
TestUintPatterns(void)
{
   using namespace d3d10umd_uavclear;

   /* 分量取互不相同的位型，能看出"第几个分量进第几个通道"与掩码。 */
   const uint32_t values[4] = { 0xFFFFFFFFu, 0x12345678u, 0xABCDEF01u,
                                0x0F0F0F0Fu };

   for (unsigned i = 0; i < num_formats; i++) {
      const struct FmtCase *f = &formats[i];

      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      memset(pattern, 0xCC, sizeof pattern);

      const ClearVerdict v = PackClearUint(f->pipe, values, pattern, &size);
      CHECK_MSG(v == CLEAR_OK, "%s: PackClearUint verdict %u", f->name,
                (unsigned)v);
      CHECK_MSG(size == TableBlockBytes(f), "%s: pattern size %u want %u",
                f->name, size, TableBlockBytes(f));

      uint8_t expect[16];
      ExpectedUintPattern(f, values, expect);
      CHECK_MSG(memcmp(pattern, expect, size) == 0,
                "%s: uint pattern differs (got %02x%02x%02x%02x want "
                "%02x%02x%02x%02x)",
                f->name, pattern[0], pattern[1], pattern[2], pattern[3],
                expect[0], expect[1], expect[2], expect[3]);
   }

   /* 逐值掩码：R10G10B10A2_UINT 的 2 位 A 通道只留低 2 位。 */
   {
      const uint32_t v[4] = { 0xFFFFFFFFu, 0, 0, 0xFFFFFFFFu };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      CHECK(PackClearUint(PIPE_FORMAT_R10G10B10A2_UINT, v, pattern, &size) ==
            CLEAR_OK);
      uint32_t word = 0;
      memcpy(&word, pattern, 4);
      CHECK_MSG(word == 0xC00003FFu, "R10G10B10A2_UINT mask: 0x%08x", word);
   }

   /* 探针 uav_clear 给 R32_UINT 纹理的取值 {7,8,9,10}：整个字写 7。 */
   {
      const uint32_t v[4] = { 7u, 8u, 9u, 10u };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      CHECK(PackClearUint(PIPE_FORMAT_R32_UINT, v, pattern, &size) == CLEAR_OK);
      uint32_t word = 0;
      memcpy(&word, pattern, 4);
      CHECK_MSG(size == 4 && word == 7u, "R32_UINT probe value: %u", word);
   }

   /* A8_UNORM：分量取 Values[3]。 */
   {
      const uint32_t v[4] = { 0x11u, 0x22u, 0x33u, 0x44u };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      CHECK(PackClearUint(PIPE_FORMAT_A8_UNORM, v, pattern, &size) == CLEAR_OK);
      CHECK_MSG(size == 1 && pattern[0] == 0x44u, "A8_UNORM: 0x%02x",
                pattern[0]);
   }
}

/* 判据 2：Float 换算的格式门与逐格式换算。 */
static void
TestFloatPatterns(void)
{
   using namespace d3d10umd_uavclear;

   /* 0.25 / 0.75 / 0 / 1 与探针 uav_clear 的取值同类；另加负值与越界值。 */
   const float values[4] = { 0.25f, 0.75f, 0.0f, 1.0f };

   unsigned allowed = 0, rejected = 0;

   for (unsigned i = 0; i < num_formats; i++) {
      const struct FmtCase *f = &formats[i];
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;

      if (IsIntegerType(f->type)) {
         memset(pattern, 0xCC, sizeof pattern);
         const ClearVerdict v =
            PackClearFloat(f->pipe, values, pattern, &size);
         CHECK_MSG(v == CLEAR_REJECT_FORMAT,
                   "%s: float clear must be rejected, verdict %u", f->name,
                   (unsigned)v);
         CHECK_MSG(!FloatClearFormat(f->pipe), "%s: FloatClearFormat says yes",
                   f->name);
         rejected++;
         continue;
      }

      const ClearVerdict v = PackClearFloat(f->pipe, values, pattern, &size);
      CHECK_MSG(v == CLEAR_OK, "%s: PackClearFloat verdict %u", f->name,
                (unsigned)v);
      CHECK_MSG(size == TableBlockBytes(f), "%s: float pattern size %u want %u",
                f->name, size, TableBlockBytes(f));
      CHECK_MSG(FloatClearFormat(f->pipe), "%s: FloatClearFormat says no",
                f->name);
      allowed++;

      /* R11G11B10_FLOAT 的 11 / 10 位浮点位型：0.25 / 0.75 / 0 分别是
       * 0x340 / 0x3A0 / 0，整个字 0x1D0340。 */
      if (f->pipe == PIPE_FORMAT_R11G11B10_FLOAT) {
         uint32_t word = 0;
         memcpy(&word, pattern, 4);
         CHECK_MSG(word == 0x1D0340u, "R11G11B10_FLOAT: 0x%08x", word);
         continue;
      }

      for (unsigned c = 0; c < f->nchan; c++) {
         const unsigned bits = f->bits[c];
         const float want = values[f->src[c]];
         const uint32_t raw = PatternChannel(pattern, f, c);

         if (f->type == CH_FLOAT) {
            if (bits == 32) {
               CHECK_MSG(raw == F32Bits(want), "%s: channel %u bits",
                         f->name, c);
            } else if (bits == 16) {
               CHECK_MSG(raw == (uint32_t)_mesa_float_to_half(want),
                         "%s: channel %u half", f->name, c);
            }
         } else if (f->type == CH_UNORM) {
            const float clamped = want < 0.0f ? 0.0f : (want > 1.0f ? 1.0f : want);
            const double maxv = (double)((1u << bits) - 1u);
            const long expect = lround((double)clamped * maxv);
            CHECK_MSG(labs((long)raw - expect) <= 1,
                      "%s: channel %u unorm %u want %ld", f->name, c, raw,
                      expect);
         } else {
            const float clamped = want < -1.0f ? -1.0f : (want > 1.0f ? 1.0f : want);
            const long maxv = (long)((1u << (bits - 1u)) - 1u);
            const long expect = lround((double)clamped * (double)maxv);
            /* 符号扩展后比。 */
            long got = (long)raw;
            if (bits < 32 && (raw & (1u << (bits - 1u))))
               got -= (1L << bits);
            CHECK_MSG(labs(got - expect) <= 1,
                      "%s: channel %u snorm %ld want %ld", f->name, c, got,
                      expect);
         }
      }
   }

   CHECK_MSG(allowed == 21, "float-clear formats %u want 21", allowed);
   CHECK_MSG(rejected == 19, "integer formats %u want 19", rejected);

   /* 探针 uav_clear 的两个浮点清除取值：R8G8B8A8_UNORM 的 0x40 / 0xBF /
    * 0x00 / 0xFF，R32_FLOAT 的 0.25f。 */
   {
      const float fv[4] = { 0.25f, 0.75f, 0.0f, 1.0f };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      CHECK(PackClearFloat(PIPE_FORMAT_R8G8B8A8_UNORM, fv, pattern, &size) ==
            CLEAR_OK);
      CHECK_MSG(size == 4 && pattern[0] == 0x40 && pattern[1] == 0xBF &&
                   pattern[2] == 0x00 && pattern[3] == 0xFF,
                "R8G8B8A8_UNORM: %02x %02x %02x %02x", pattern[0], pattern[1],
                pattern[2], pattern[3]);

      const float fv2[4] = { 0.25f, -0.5f, 2.0f, 1.0f };
      CHECK(PackClearFloat(PIPE_FORMAT_R32_FLOAT, fv2, pattern, &size) ==
            CLEAR_OK);
      uint32_t word = 0;
      memcpy(&word, pattern, 4);
      CHECK_MSG(word == F32Bits(0.25f), "R32_FLOAT: 0x%08x", word);
   }

   /* 越界值夹到格式范围：UNORM 的 2.0 与 -1.0，SNORM 的 2.0 与 -2.0。 */
   {
      const float fv[4] = { 2.0f, -1.0f, 0.5f, 1.0f };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      CHECK(PackClearFloat(PIPE_FORMAT_R8G8B8A8_UNORM, fv, pattern, &size) ==
            CLEAR_OK);
      CHECK_MSG(pattern[0] == 0xFF && pattern[1] == 0x00,
                "R8G8B8A8_UNORM clamp: %02x %02x", pattern[0], pattern[1]);

      const float sv[4] = { 2.0f, -2.0f, 0.0f, 1.0f };
      CHECK(PackClearFloat(PIPE_FORMAT_R8G8B8A8_SNORM, sv, pattern, &size) ==
            CLEAR_OK);
      CHECK_MSG(pattern[0] == 0x7F && pattern[1] == 0x81,
                "R8G8B8A8_SNORM clamp: %02x %02x", pattern[0], pattern[1]);
   }

   /* 空格式：没有有类型格式的视图（原始 / 结构化缓冲）不能浮点清除。 */
   {
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      const ClearVerdict v = PackClearFloat(PIPE_FORMAT_NONE, values, pattern,
                                            &size);
      CHECK_MSG(v == CLEAR_REJECT_FORMAT, "NONE float verdict %u",
                (unsigned)v);
   }
}

/* 判据 3：原始与结构化缓冲的 Uint 换算。 */
static void
TestRawAndStructured(void)
{
   using namespace d3d10umd_uavclear;

   /* 探针 uav_clear 的原始缓冲取值 {1,2,3,4}：每个 32 位字写 1。 */
   const uint32_t v[4] = { 1u, 2u, 3u, 4u };
   uint8_t pattern[CLEAR_PATTERN_MAX];
   unsigned size = 0;
   CHECK(PackClearUint(PIPE_FORMAT_NONE, v, pattern, &size) == CLEAR_OK);
   uint32_t word = 0;
   memcpy(&word, pattern, 4);
   CHECK_MSG(size == 4, "raw pattern size %u", size);
   CHECK_MSG(word == 1u, "raw pattern word %u want 1", word);

   const uint32_t v2[4] = { 0xA5A5A5A5u, 0, 0, 0 };
   CHECK(PackClearUint(PIPE_FORMAT_NONE, v2, pattern, &size) == CLEAR_OK);
   memcpy(&word, pattern, 4);
   CHECK_MSG(word == 0xA5A5A5A5u, "raw pattern word 0x%08x", word);
}

/* 判据 5：ClearView 的整数换算、视图类型、矩形。 */
static float
BitsToFloat(uint32_t bits)
{
   float value;
   memcpy(&value, &bits, sizeof value);
   return value;
}

static void
TestClearView(void)
{
   using namespace d3d10umd_uavclear;

   const float nan_value = BitsToFloat(0x7FC00000u);
   const float pos_inf = BitsToFloat(0x7F800000u);
   const float neg_inf = BitsToFloat(0xFF800000u);

   /* 探针 clearview 的 R32_UINT 颜色：235.7 向零落到 235，不是 236。
    * 开发板与电脑软件屏都按这个颜色清 UAV。 */
   {
      const float color[4] = { 235.7f, -1.0f, nan_value, 1e10f };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      CHECK(PackClearViewColor(PIPE_FORMAT_R32_UINT, color, pattern, &size) ==
            CLEAR_OK);
      uint32_t word = 0;
      memcpy(&word, pattern, 4);
      CHECK_MSG(size == 4 && word == 235u, "R32_UINT 235.7 -> %u", word);

      /* 微软文档的例子：235.0f 映射到 235。 */
      const float exact[4] = { 235.0f, 0.0f, 0.0f, 0.0f };
      CHECK(PackClearViewColor(PIPE_FORMAT_R32_UINT, exact, pattern, &size) ==
            CLEAR_OK);
      memcpy(&word, pattern, 4);
      CHECK(word == 235u);
   }

   /* 同一组颜色在 8 位整数上按通道夹紧：-1 与 NaN 为 0，1e10 夹到 255。 */
   {
      const float color[4] = { 235.7f, -1.0f, nan_value, 1e10f };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      CHECK(PackClearViewColor(PIPE_FORMAT_R8G8B8A8_UINT, color, pattern,
                               &size) == CLEAR_OK);
      CHECK_MSG(size == 4 && pattern[0] == 235 && pattern[1] == 0 &&
                   pattern[2] == 0 && pattern[3] == 255,
                "R8G8B8A8_UINT %02x %02x %02x %02x", pattern[0], pattern[1],
                pattern[2], pattern[3]);
   }

   /* 有符号 8 位：-1.7 向零为 -1（0xFF），200.9 夹到 127，-200 夹到 -128。 */
   {
      const float color[4] = { -1.7f, 200.9f, -200.0f, nan_value };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      CHECK(PackClearViewColor(PIPE_FORMAT_R8G8B8A8_SINT, color, pattern,
                               &size) == CLEAR_OK);
      CHECK_MSG(pattern[0] == 0xFF && pattern[1] == 0x7F &&
                   pattern[2] == 0x80 && pattern[3] == 0x00,
                "R8G8B8A8_SINT %02x %02x %02x %02x", pattern[0], pattern[1],
                pattern[2], pattern[3]);
   }

   /* ±INF：无符号夹到两端，有符号 32 位同样。 */
   {
      const float hi[4] = { pos_inf, 0.0f, 0.0f, 0.0f };
      const float lo[4] = { neg_inf, 0.0f, 0.0f, 0.0f };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      uint32_t word = 0;
      CHECK(PackClearViewColor(PIPE_FORMAT_R32_UINT, hi, pattern, &size) ==
            CLEAR_OK);
      memcpy(&word, pattern, 4);
      CHECK(word == 0xffffffffu);
      CHECK(PackClearViewColor(PIPE_FORMAT_R32_UINT, lo, pattern, &size) ==
            CLEAR_OK);
      memcpy(&word, pattern, 4);
      CHECK(word == 0u);
      CHECK(PackClearViewColor(PIPE_FORMAT_R32_SINT, hi, pattern, &size) ==
            CLEAR_OK);
      memcpy(&word, pattern, 4);
      CHECK(word == 0x7fffffffu);
      CHECK(PackClearViewColor(PIPE_FORMAT_R32_SINT, lo, pattern, &size) ==
            CLEAR_OK);
      memcpy(&word, pattern, 4);
      CHECK(word == 0x80000000u);
      const float nan_color[4] = { nan_value, 0.0f, 0.0f, 0.0f };
      CHECK(PackClearViewColor(PIPE_FORMAT_R32_SINT, nan_color, pattern,
                               &size) == CLEAR_OK);
      memcpy(&word, pattern, 4);
      CHECK(word == 0u);
   }

   /* 探针的 UNORM 数组色与缓冲色。浮点格式仍走既有打包。 */
   {
      const float arr[4] = { 0.25f, 0.4f, 0.6f, 1.0f };
      const float buf[4] = { 7.0f, 0.0f, 0.0f, 0.0f };
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      uint32_t word = 0;
      CHECK(PackClearViewColor(PIPE_FORMAT_R8G8B8A8_UNORM, arr, pattern,
                               &size) == CLEAR_OK);
      CHECK_MSG(pattern[0] == 0x40 && pattern[1] == 0x66 &&
                   pattern[2] == 0x99 && pattern[3] == 0xFF,
                "UNORM array %02x %02x %02x %02x", pattern[0], pattern[1],
                pattern[2], pattern[3]);
      CHECK(PackClearViewColor(PIPE_FORMAT_R32_UINT, buf, pattern, &size) ==
            CLEAR_OK);
      memcpy(&word, pattern, 4);
      CHECK(word == 7u);
      const float half[4] = { 0.5f, 0.0f, 0.0f, 0.0f };
      CHECK(PackClearViewColor(PIPE_FORMAT_R32_FLOAT, half, pattern, &size) ==
            CLEAR_OK);
      memcpy(&word, pattern, 4);
      CHECK(word == F32Bits(0.5f));
   }

   /* 原始缓冲：Color[0] 按 32 位无符号收。 */
   {
      uint8_t pattern[CLEAR_PATTERN_MAX];
      unsigned size = 0;
      uint32_t word = 0;
      const float raw[4] = { 7.9f, 3.0f, 0.0f, 0.0f };
      CHECK(PackClearViewColor(PIPE_FORMAT_NONE, raw, pattern, &size) ==
            CLEAR_OK);
      memcpy(&word, pattern, 4);
      CHECK(size == 4 && word == 7u);
   }

   /* 头文件 D3D11DDI_HANDLETYPE 的每个取值。12 是开发板实测的 UAV。 */
   static const ClearViewKind kinds[CV_HT_COUNT] = {
      CLEARVIEW_UNSUPPORTED, /* 0 资源 */
      CLEARVIEW_UNSUPPORTED, /* 1 着色器资源视图 */
      CLEARVIEW_RTV,
      CLEARVIEW_DSV,
      CLEARVIEW_UNSUPPORTED, /* 4 着色器 */
      CLEARVIEW_UNSUPPORTED, /* 5 元素布局 */
      CLEARVIEW_UNSUPPORTED, /* 6 混合状态 */
      CLEARVIEW_UNSUPPORTED, /* 7 深度模板状态 */
      CLEARVIEW_UNSUPPORTED, /* 8 光栅状态 */
      CLEARVIEW_UNSUPPORTED, /* 9 采样状态 */
      CLEARVIEW_UNSUPPORTED, /* 10 查询 */
      CLEARVIEW_UNSUPPORTED, /* 11 命令列表 */
      CLEARVIEW_UAV,         /* 12 开发板实测 */
      CLEARVIEW_UNSUPPORTED, /* 13 解码器 */
      CLEARVIEW_UNSUPPORTED, /* 14 视频处理器枚举 */
      CLEARVIEW_UNSUPPORTED, /* 15 视频处理器 */
      CLEARVIEW_VIDEO,       /* 16 解码器输出视图 */
      CLEARVIEW_VIDEO,       /* 17 视频处理器输入视图 */
      CLEARVIEW_VIDEO,       /* 18 视频处理器输出视图 */
      CLEARVIEW_UNSUPPORTED  /* 19 缓存会话 */
   };
   CHECK(CV_HT_UNORDEREDACCESSVIEW == 12u);
   CHECK(ClearViewKindFor(12u) == CLEARVIEW_UAV);
   for (unsigned t = 0; t < CV_HT_COUNT; t++) {
      const ClearViewKind kind = ClearViewKindFor(t);
      CHECK_MSG(kind == kinds[t], "viewType %u kind %u want %u", t,
                (unsigned)kind, (unsigned)kinds[t]);
      const char *reason = ClearViewKindReason(kind);
      if (kind == CLEARVIEW_VIDEO || kind == CLEARVIEW_UNSUPPORTED)
         CHECK(reason != NULL && reason[0] != '\0');
      else
         CHECK(reason == NULL);
   }
   /* 表外值。 */
   const unsigned outside[] = { CV_HT_COUNT, 21u, 100u, 0xffffffffu };
   for (unsigned i = 0; i < 4; i++) {
      CHECK(ClearViewKindFor(outside[i]) == CLEARVIEW_UNSUPPORTED);
      CHECK(ClearViewKindReason(CLEARVIEW_UNSUPPORTED) != NULL);
   }

   /* 深度：D32 收下，带模板的拒绝，没有深度的拒绝。0.5 原样，NaN 为 0。 */
   CHECK(DepthViewClearVerdict(PIPE_FORMAT_Z32_FLOAT) == DEPTH_VIEW_OK);
   CHECK(DepthViewClearVerdict(PIPE_FORMAT_Z16_UNORM) == DEPTH_VIEW_OK);
   CHECK(DepthViewClearVerdict(PIPE_FORMAT_Z24_UNORM_S8_UINT) ==
         DEPTH_VIEW_HAS_STENCIL);
   CHECK(DepthViewClearVerdict(PIPE_FORMAT_S8_UINT) == DEPTH_VIEW_NO_DEPTH);
   CHECK(DepthViewClearReason(DEPTH_VIEW_HAS_STENCIL) != NULL);
   CHECK(DepthViewClearReason(DEPTH_VIEW_NO_DEPTH) != NULL);
   CHECK(ClearViewDepthValue(0.5f) == 0.5f);
   CHECK(ClearViewDepthValue(nan_value) == 0.0f);
   CHECK(ClearViewDepthValue(pos_inf) == 1.0f);
   CHECK(ClearViewDepthValue(-1.0f) == 0.0f);
   CHECK(ClearViewDepthValue(2.0f) == 1.0f);

   /* 矩形。NumRects 为 0 时指针非空也清整张，函数不读指针。 */
   int dummy_rect = 1;
   CHECK(ClearViewClearsWhole(NULL, 0));
   CHECK(ClearViewClearsWhole(NULL, 4));
   CHECK(ClearViewClearsWhole(&dummy_rect, 0));
   CHECK(!ClearViewClearsWhole(&dummy_rect, 2));

   ClearRectSpan span;
   /* 探针的两个纹理矩形，表面 64×64。 */
   CHECK(ClipClearPixelRect(1, 1, 4, 4, 64, 64, &span));
   CHECK(span.x == 1 && span.y == 1 && span.width == 3 && span.height == 3);
   CHECK(ClipClearPixelRect(5, 2, 8, 7, 64, 64, &span));
   CHECK(span.x == 5 && span.y == 2 && span.width == 3 && span.height == 5);
   CHECK(ClipClearPixelRect(2, 2, 6, 6, 64, 64, &span));
   CHECK(span.x == 2 && span.y == 2 && span.width == 4 && span.height == 4);
   /* 空、倒置、越界。 */
   CHECK(!ClipClearPixelRect(3, 1, 3, 5, 64, 64, &span));
   CHECK(!ClipClearPixelRect(1, 5, 4, 5, 64, 64, &span));
   CHECK(!ClipClearPixelRect(4, 4, 1, 1, 64, 64, &span));
   CHECK(!ClipClearPixelRect(1, 4, 4, 1, 64, 64, &span));
   CHECK(!ClipClearPixelRect(70, 0, 80, 10, 64, 64, &span));
   CHECK(!ClipClearPixelRect(-8, -6, -1, -1, 64, 64, &span));
   CHECK(ClipClearPixelRect(60, 60, 80, 90, 64, 64, &span));
   CHECK(span.x == 60 && span.y == 60 && span.width == 4 && span.height == 4);
   CHECK(ClipClearPixelRect(-4, -2, 2, 3, 64, 64, &span));
   CHECK(span.x == 0 && span.y == 0 && span.width == 2 && span.height == 3);

   /* 缓冲元素范围。探针的矩形是 [4, 12)，32 个元素。 */
   unsigned first = 99, count = 99;
   CHECK(ClipClearElementRect(4, 0, 12, 1, 32, &first, &count));
   CHECK(first == 4 && count == 8);
   CHECK(!ClipClearElementRect(4, 0, 12, 0, 32, &first, &count));
   CHECK(!ClipClearElementRect(8, 1, 4, 2, 32, &first, &count));
   CHECK(!ClipClearElementRect(0, 2, 4, 1, 32, &first, &count));
   CHECK(!ClipClearElementRect(40, 0, 50, 1, 32, &first, &count));
   CHECK(ClipClearElementRect(-4, 0, 4, 1, 32, &first, &count));
   CHECK(first == 0 && count == 4);
   CHECK(ClipClearElementRect(30, 0, 40, 1, 32, &first, &count));
   CHECK(first == 30 && count == 2);
}

/* 纹理清除一层暂存的字节数。尺寸取 D3D11 FL11 的二维纹理上限 16384（功能规范
 * 的资源限制表）与 R32G32B32A32 的 16 字节元素：一行 262144 字节，16384 行正好
 * 4 GiB，放不进 32 位，拒绝；16383 行是 4294705152，收下。探针的 64×64 R8G8B8A8
 * 一层 16384 字节。行字节数为 0、输出指针为空都拒绝。 */
static void
TestClearStagingLayerBytes(void)
{
   using namespace d3d10umd_uavclear;
   unsigned bytes = 0;

   CHECK(!ClearStagingLayerBytes(262144u, 16384u, &bytes));
   CHECK(ClearStagingLayerBytes(262144u, 16383u, &bytes));
   CHECK(bytes == 4294705152u);
   CHECK(ClearStagingLayerBytes(256u, 64u, &bytes));
   CHECK(bytes == 16384u);
   CHECK(ClearStagingLayerBytes(1u, 0xffffffffu, &bytes));
   CHECK(bytes == 0xffffffffu);
   CHECK(!ClearStagingLayerBytes(2u, 0x80000000u, &bytes));
   CHECK(!ClearStagingLayerBytes(0u, 64u, &bytes));
   CHECK(!ClearStagingLayerBytes(256u, 64u, NULL));
}

int
main(void)
{
   TestChannelTableMatchesDescription();
   TestUintPatterns();
   TestFloatPatterns();
   TestRawAndStructured();
   TestClearView();
   TestClearStagingLayerBytes();

   if (g_failures) {
      fprintf(stderr, "UavClearPolicy_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("UavClearPolicy_test: OK (%u formats)\n", num_formats);
   return 0;
}
