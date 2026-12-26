/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9CapsR1.h --
 *    D3D9 GetCaps 退回开关 RK_UMD_D3D9_CAPS_R1 的纯判定与退回表
 *    （D3D9Adapter.cpp 调用，单测 D3D9Caps_test.cpp）。
 *
 *    退回表是早先一版能力应答的逐值拷贝：那一版在开发板三个架构都建成
 *    设备、清屏、画三角形。D3D9 运行时停用 HAL 时不调驱动入口、也不说原因，
 *    能力应答哪一组出错只能逐组换回旧值在开发板对照。开关的值是逗号分隔的
 *    组名，列出的组按退回表应答，没列的组仍然：
 *      d3d9    GETD3D9CAPS（类型 13）的 D3DCAPS9
 *      format  GETFORMATCOUNT / GETFORMATDATA（类型 3、4）的格式表，
 *              GETMULTISAMPLEQUALITYLEVELS（类型 5）同表回答
 *      query   GETD3DQUERYCOUNT / GETD3DQUERYDATA（类型 6、7）的查询类型
 *      gamma   GETGAMMARAMPCAPS（类型 34）
 *    读法照 RK_UMD_D3D9_WIN7：只认进程环境变量，每次打开适配器现读。读取与
 *    日志在 D3D9Adapter.cpp，本头不碰 Windows 接口。
 *
 *    不引 WDK 头：表里的值写死，结构布局与 SDK 的对齐由 D3D9Adapter.cpp 的
 *    static_assert 核对；单测把格式表退回表与按 panfrost v10 真表算出的旧
 *    口径逐行比对，防止抄错。
 * 文档：D9-LOAD-CAPS
 */

#ifndef D3D10UMD_D3D9_CAPS_R1_H
#define D3D10UMD_D3D9_CAPS_R1_H

#include <stdint.h>

#include "D3D9Caps.h"

namespace d3d10umd_d9caps {

/* ------------------------------------------------------------------ */
/* 1. 开关取值                                                          */
/* ------------------------------------------------------------------ */

static const unsigned R1_GROUP_D3D9 = 1u << 0;
static const unsigned R1_GROUP_FORMAT = 1u << 1;
static const unsigned R1_GROUP_QUERY = 1u << 2;
static const unsigned R1_GROUP_GAMMA = 1u << 3;
static const unsigned R1_GROUP_ALL =
   R1_GROUP_D3D9 | R1_GROUP_FORMAT | R1_GROUP_QUERY | R1_GROUP_GAMMA;

struct R1GroupName {
   const char *name;
   unsigned bit;
};

/* 组名与位，日志按这个次序列出。 */
static const R1GroupName R1_GROUP_NAMES[] = {
   { "d3d9", R1_GROUP_D3D9 },
   { "format", R1_GROUP_FORMAT },
   { "query", R1_GROUP_QUERY },
   { "gamma", R1_GROUP_GAMMA },
};
static const unsigned R1_GROUP_NAME_COUNT =
   sizeof(R1_GROUP_NAMES) / sizeof(R1_GROUP_NAMES[0]);

struct R1Groups {
   unsigned mask;     /* 认出的组 */
   unsigned unknown;  /* 认不出的非空段数 */
};

/* 一段（不含逗号）与组名完全相同时回该组的位，否则返回 0。大小写、前后空格
 * 都算不同：与 RK_UMD_D3D9_WIN7 只认 "1" 同一口径，认不出的段在日志里
 * 计数，开发板一眼看出拼写错误。 */
inline unsigned
R1GroupBit(const char *segment, unsigned length)
{
   for (unsigned g = 0; g < R1_GROUP_NAME_COUNT; ++g) {
      const char *name = R1_GROUP_NAMES[g].name;
      unsigned i = 0;
      while (i < length && name[i] != '\0' && name[i] == segment[i])
         ++i;
      if (i == length && name[i] == '\0')
         return R1_GROUP_NAMES[g].bit;
   }
   return 0;
}

/* 解析开关的值。NULL（没设）与空串回全 0；空段（",,"、首尾逗号）跳过。 */
inline R1Groups
ParseR1Groups(const char *value)
{
   R1Groups groups = { 0u, 0u };
   if (!value)
      return groups;

   const char *p = value;
   while (*p != '\0') {
      const char *start = p;
      while (*p != '\0' && *p != ',')
         ++p;
      const unsigned length = (unsigned)(p - start);
      if (length) {
         const unsigned bit = R1GroupBit(start, length);
         if (bit)
            groups.mask |= bit;
         else
            ++groups.unknown;
      }
      if (*p == ',')
         ++p;
   }
   return groups;
}

/* 把组位写成 "d3d9,format" 这样的列表（日志用）；没有组时写 "none"。
 * size 至少 1；放不下时截断，结尾总是 '\0'。 */
inline void
R1GroupList(unsigned mask, char *out, unsigned size)
{
   unsigned n = 0;
   const char *none = "none";
   if (!size)
      return;
   if (!(mask & R1_GROUP_ALL)) {
      while (none[n] != '\0' && n + 1 < size) {
         out[n] = none[n];
         ++n;
      }
      out[n] = '\0';
      return;
   }
   for (unsigned g = 0; g < R1_GROUP_NAME_COUNT; ++g) {
      if (!(mask & R1_GROUP_NAMES[g].bit))
         continue;
      if (n && n + 1 < size)
         out[n++] = ',';
      for (const char *c = R1_GROUP_NAMES[g].name; *c != '\0' && n + 1 < size; ++c)
         out[n++] = *c;
   }
   out[n] = '\0';
}

/* ------------------------------------------------------------------ */
/* 2. 退回表                                                            */
/* ------------------------------------------------------------------ */

/* D3DCAPS9 按 32 位字逐个写出（304 字节，76 个字；浮点字段写位型）。字段
 * 次序按 [SDK: shared/d3d9caps.h 的 _D3DCAPS9]。每行 6 个字，注释
 * 标出该行第一个字段。 */
static const unsigned R1_D3DCAPS9_DWORDS = 76;
static const uint32_t R1_D3DCAPS9[R1_D3DCAPS9_DWORDS] = {
   /* DeviceType */
   0x00000001u, 0x00000000u, 0x00020000u, 0xe0020000u, 0x00000320u, 0x8000000fu,
   /* CursorCaps */
   0x00000001u, 0x061bbff0u, 0x002eecf2u, 0x07732190u, 0x000000ffu, 0x00003fffu,
   /* DestBlendCaps */
   0x000027ffu, 0x000000ffu, 0x00084208u, 0x0001ecd5u, 0x07030700u, 0x07030700u,
   /* VolumeTextureFilterCaps */
   0x07030700u, 0x0000003fu, 0x0000003fu, 0x0000001fu, 0x00004000u, 0x00004000u,
   /* MaxVolumeExtent */
   0x00004000u, 0x00002000u, 0x00002000u, 0x00000010u, 0x501502f9u, 0xccbebc20u,
   /* GuardBandTop */
   0xccbebc20u, 0x4cbebc20u, 0x4cbebc20u, 0x00000000u, 0x000001ffu, 0x00100008u,
   /* TextureOpCaps */
   0x03ffffffu, 0x00000008u, 0x00000008u, 0x0000017bu, 0x00000008u, 0x00000008u,
   /* MaxVertexBlendMatrices */
   0x00000004u, 0x00000000u, 0x46000000u, 0x007fffffu, 0x00ffffffu, 0x00000010u,
   /* MaxStreamStride */
   0x000000ffu, 0xfffe0300u, 0x00000100u, 0xffff0300u, 0x7f7fffffu, 0x00000041u,
   /* MaxNpatchTessellationLevel */
   0x3f800000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u, 0x0000033fu,
   /* NumSimultaneousRTs */
   0x00000004u, 0x03000300u, 0x00000001u, 0x00000018u, 0x00000020u, 0x00000004u,
   /* PS20Caps.Caps */
   0x0000001fu, 0x00000018u, 0x00000020u, 0x00000004u, 0x00000200u, 0x03030300u,
   /* MaxVShaderInstructionsExecuted */
   0xffffffffu, 0xffffffffu, 0x00008000u, 0x00008000u,
};

/* 退回表里各字段的字下标（单测与日志点名用）。 */
static const unsigned R1_CAPS9_CAPS = 2;
static const unsigned R1_CAPS9_CAPS2 = 3;
static const unsigned R1_CAPS9_DEVCAPS = 7;
static const unsigned R1_CAPS9_VS_VERSION = 49;
static const unsigned R1_CAPS9_PS_VERSION = 51;
static const unsigned R1_CAPS9_DEVCAPS2 = 53;

/* 格式表：43 行，按应答次序。采样位是 NONMASKABLE+4x+8x（0x89）。 */
static const unsigned R1_MS = 0x00000089u;
static const FormatOpRow R1_FORMATS[] = {
   { FMT_X8R8G8B8,       0x008aec1fu, R1_MS, 0u,    0u },
   { FMT_R5G6B5,         0x008a6c1fu, R1_MS, 0u,    0u },
   { FMT_A8R8G8B8,       0x00dae01fu, R1_MS, R1_MS, 0u },
   { FMT_A8B8G8R8,       0x00dae01fu, R1_MS, 0u,    0u },
   { FMT_A1R5G5B5,       0x00ca601fu, R1_MS, 0u,    0u },
   { FMT_X1R5G5B5,       0x00ca601fu, R1_MS, 0u,    0u },
   { FMT_A4R4G4B4,       0x00c2401fu, R1_MS, 0u,    0u },
   { FMT_A16B16G16R16,   0x00ca6007u, R1_MS, 0u,    0u },
   { FMT_G16R16,         0x00c24007u, R1_MS, 0u,    0u },
   { FMT_A2B10G10R10,    0x00ca601fu, R1_MS, 0u,    0u },
   { FMT_A16B16G16R16F,  0x00ca601fu, R1_MS, 0u,    0u },
   { FMT_R16F,           0x00c2401fu, R1_MS, 0u,    0u },
   { FMT_G16R16F,        0x00c2401fu, R1_MS, 0u,    0u },
   { FMT_R32F,           0x00c24007u, R1_MS, 0u,    0u },
   { FMT_G32R32F,        0x00c24007u, R1_MS, 0u,    0u },
   { FMT_A32B32G32R32F,  0x00ca6007u, R1_MS, 0u,    0u },
   { FMT_V8U8,           0x00834007u, R1_MS, 0u,    0u },
   { FMT_Q8W8V8U8,       0x00834007u, R1_MS, 0u,    0u },
   { FMT_V16U16,         0x00834007u, R1_MS, 0u,    0u },
   { FMT_Q16W16V16U16,   0x00834007u, R1_MS, 0u,    0u },
   { FMT_L8,             0x00c2401fu, R1_MS, 0u,    0u },
   { FMT_L16,            0x00c24007u, R1_MS, 0u,    0u },
   { FMT_A8,             0x00c2401fu, R1_MS, 0u,    0u },
   { FMT_A8L8,           0x00c2401fu, R1_MS, 0u,    0u },
   { FMT_A2R10G10B10,    0x00ca601fu, R1_MS, 0u,    0u },
   { FMT_DXT1,           0x00828007u, 0u,    0u,    0u },
   { FMT_DXT2,           0x00828007u, 0u,    0u,    0u },
   { FMT_DXT3,           0x00828007u, 0u,    0u,    0u },
   { FMT_DXT4,           0x00828007u, 0u,    0u,    0u },
   { FMT_DXT5,           0x00828007u, 0u,    0u,    0u },
   { FMT_ATI1,           0x0082d007u, 0u,    0u,    8u },
   { FMT_P8,             0x00824007u, 0u,    0u,    0u },
   { FMT_A8P8,           0x00820007u, 0u,    0u,    0u },
   { FMT_D24S8,          0x000000c0u, R1_MS, R1_MS, 0u },
   { FMT_D24X8,          0x000000c0u, 0u,    0u,    0u },
   { FMT_D16,            0x000000c0u, 0u,    0u,    0u },
   { FMT_D16_LOCKABLE,   0x000000c0u, 0u,    0u,    0u },
   { FMT_D32F_LOCKABLE,  0x000000c0u, 0u,    0u,    0u },
   { FMT_DF16,           0x000410c1u, 0u,    0u,    0u },
   { FMT_DF24,           0x000410c1u, 0u,    0u,    0u },
   { FMT_INTZ,           0x000410c1u, 0u,    0u,    0u },
   { FMT_R8,             0x00c2401fu, R1_MS, 0u,    0u },
   { FMT_G8R8,           0x00c2401fu, R1_MS, 0u,    0u },
};
static const unsigned R1_FORMAT_COUNT =
   sizeof(R1_FORMATS) / sizeof(R1_FORMATS[0]);

/* 查询类型只有 EVENT 与 OCCLUSION（值见 D3D9Caps.h 的 QUERY_TYPES）。 */
static constexpr unsigned R1_QUERY_TYPES[] = { 8u, 9u };
static constexpr unsigned R1_QUERY_TYPE_COUNT =
   sizeof(R1_QUERY_TYPES) / sizeof(R1_QUERY_TYPES[0]);

/* Gamma：GAMMA_CAP_RGB256x3x16。 */
static const unsigned R1_GAMMA_CAPS = 0x00000001u;

/* ------------------------------------------------------------------ */
/* 3. 退回表与缺省应答的差异计数（开关的日志行用）                      */
/* ------------------------------------------------------------------ */

inline unsigned
DwordsDiffer(const uint32_t *a, const uint32_t *b, unsigned count)
{
   unsigned n = 0;
   for (unsigned i = 0; i < count; ++i)
      n += a[i] != b[i];
   return n;
}

/* 按下标逐行比，行数不同时多出的行都算不同。 */
inline unsigned
FormatRowsDiffer(const FormatOpRow *a, unsigned a_count,
                 const FormatOpRow *b, unsigned b_count)
{
   const unsigned common = a_count < b_count ? a_count : b_count;
   unsigned n = (a_count > b_count ? a_count : b_count) - common;
   for (unsigned i = 0; i < common; ++i) {
      n += a[i].format != b[i].format || a[i].operations != b[i].operations ||
           a[i].flip_ms != b[i].flip_ms || a[i].blt_ms != b[i].blt_ms ||
           a[i].priv_bits != b[i].priv_bits;
   }
   return n;
}

} /* namespace d3d10umd_d9caps */

#endif /* D3D10UMD_D3D9_CAPS_R1_H */
