/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Wrap.h --
 *    D3D9 坐标环绕（D3DRS_WRAP0～D3DRS_WRAP15）的纯判定：渲染状态取值到分量
 *    掩码、像素着色器的输入到各自的掩码、图元要不要经几何着色器、换算的参考
 *    实现，以及坐标环绕几何着色器的缓存键。只依赖标准头，单测
 *    D3D9Wrap_test.cpp。
 *
 *    语义：WRAPn 的低 4 位（D3DWRAPCOORD_0～3）对第 n 组纹理坐标的 x、y、z、w
 *    分量生效。WRAP0～7 对应第 0～7 组纹理坐标，WRAP8～15 给 vs_3_0 以上
 *    TEXCOORD 用途的属性 [SDK: shared/d3d9types.h 的 D3DRS_WRAP* 与 D3DWRAPCOORD_*]。
 *    打开的分量把取值看成周长为 1 的环上的位置，图元内部沿两个顶点之间较短的
 *    一段插值。做法：每个线段或三角形以第 0 个顶点为准，其余顶点该分量与它的
 *    差大于 0.5 时减 1，小于 -0.5 时加 1，再交光栅化。差恰为 0.5 或 -0.5 时两段
 *    一样长，不改 [推断：Direct3D 9 文档"Texture Wrapping"的最短路径定义；
 *    期望值以电脑上 NVIDIA 原生 D3D9 的读回为准，见 D3D9Wrap_test.cpp]。
 *
 *    D3D9 没有表示"不支持坐标环绕"的能力位，所以驱动必须实现。光栅化硬件没有
 *    这项功能，由绘制路径在掩码非零时绑一个几何着色器逐图元换算
 *    （D3D9Draw.cpp）。
 * 文档：D9-DEV-STATE
 */

#ifndef D3D10UMD_D3D9_WRAP_H
#define D3D10UMD_D3D9_WRAP_H

#include <stdint.h>
#include <string.h>

namespace d3d10umd_d9wrap {

/* D3DRS_WRAP0 与 D3DRS_WRAP8 的状态号 [SDK: shared/d3d9types.h 的 D3DRS_WRAP0 与 D3DRS_WRAP8]。
 * 两段各 8 个连续的号。 */
static const unsigned RS_WRAP0 = 128;
static const unsigned RS_WRAP8 = 198;
static const unsigned WRAP_STATE_COUNT = 16;

/* D3DWRAPCOORD_0～3 [SDK: shared/d3d9types.h 的 D3DWRAPCOORD_*]：位 i 对应第 i 个分量。 */
static const unsigned WRAP_COORD_BITS = 0xfu;

/* 渲染状态号 → 第几组纹理坐标（0～15）。不是 WRAP 状态时返回 false。 */
inline bool
WrapStateIndex(unsigned state, unsigned *index)
{
   if (state >= RS_WRAP0 && state < RS_WRAP0 + 8u) {
      *index = state - RS_WRAP0;
      return true;
   }
   if (state >= RS_WRAP8 && state < RS_WRAP8 + 8u) {
      *index = 8u + (state - RS_WRAP8);
      return true;
   }
   return false;
}

/* 第几组纹理坐标 → 渲染状态号（WrapStateIndex 的逆）。index 须小于 16。 */
inline unsigned
WrapStateForIndex(unsigned index)
{
   return index < 8u ? RS_WRAP0 + index : RS_WRAP8 + (index - 8u);
}

/* 取值 → 分量掩码。低 4 位以外的位 SDK 没有定义，不进掩码。 */
inline unsigned
WrapValueMask(unsigned value)
{
   return value & WRAP_COORD_BITS;
}

/* 取值里有没有 SDK 没定义的位（调用方收下原值并记一次原因）。 */
inline bool
WrapValueHasUndefinedBits(unsigned value)
{
   return (value & ~WRAP_COORD_BITS) != 0;
}

/* 像素着色器的一项输入不是纹理坐标时的组号。 */
static const unsigned WRAP_NOT_TEXCOORD = 0xffffffffu;

/* 像素着色器的一项输入 → 它的分量掩码。wrap_values 是 16 个 WRAP 状态的原值
 * （按组号排），texcoord_index 是这项输入的纹理坐标组号：ps_3_0 是 TEXCOORD
 * 用途的用途号，ps_3_0 以前是 tn 的 n；不是纹理坐标的输入（颜色、雾等）传
 * WRAP_NOT_TEXCOORD。组号 16 以上没有对应的状态，掩码为 0。 */
inline unsigned
WrapInputMask(const unsigned wrap_values[WRAP_STATE_COUNT],
              unsigned texcoord_index)
{
   if (texcoord_index >= WRAP_STATE_COUNT)
      return 0;
   return WrapValueMask(wrap_values[texcoord_index]);
}

/* 16 个 WRAP 状态里有没有打开的分量。全零时绘制路径不必看像素着色器的输入。 */
inline bool
WrapAnyStateSet(const unsigned wrap_values[WRAP_STATE_COUNT])
{
   for (unsigned i = 0; i < WRAP_STATE_COUNT; ++i) {
      if (WrapValueMask(wrap_values[i]))
         return true;
   }
   return false;
}

/* 一个图元的顶点数：点 1、线段 2、三角形 3。条带与扇形按拆开后的图元算。 */
static const unsigned WRAP_PRIM_POINT = 1;
static const unsigned WRAP_PRIM_LINE = 2;
static const unsigned WRAP_PRIM_TRIANGLE = 3;

/* 这次绘制要不要经坐标环绕的几何着色器：图元是线段或三角形，且像素着色器读的
 * 输入里至少一项掩码非零。点只有一个顶点，没有可换算的差。 */
inline bool
WrapNeedsGs(unsigned prim_vertices, bool any_input_mask)
{
   return any_input_mask &&
          (prim_vertices == WRAP_PRIM_LINE ||
           prim_vertices == WRAP_PRIM_TRIANGLE);
}

/* 参考换算：一个图元的一项输入，vertex_count 个顶点（2 或 3），每个顶点 4 个
 * 分量，就地改写。几何着色器生成的指令与它逐步对应（D3D9WrapGs.h）。 */
inline void
WrapReference(float values[][4], unsigned vertex_count, unsigned mask)
{
   for (unsigned v = 1; v < vertex_count; ++v) {
      for (unsigned c = 0; c < 4; ++c) {
         if (!(mask & (1u << c)))
            continue;
         const float delta = values[v][c] - values[0][c];
         if (delta > 0.5f)
            values[v][c] -= 1.0f;
         else if (delta < -0.5f)
            values[v][c] += 1.0f;
      }
   }
}

/* ------------------------------------------------------------------ */
/* 坐标环绕几何着色器的缓存键                                           */
/* ------------------------------------------------------------------ */

/* 生成的几何着色器只取决于下面这些取值：输入图元的顶点数、原样转发的裁剪距离
 * （用户裁剪面掩码）、转发的每项 varying 的 TGSI 语义名与序号、它的分量掩码。
 * 同一组取值生成的程序相同，共用一份 CSO。varying 的清单就是像素着色器实际
 * 读的输入：多转发一项，上游顶点着色器没写它；少转发一项，像素着色器读到的
 * 是未定义的值。 */
static const unsigned WRAP_GS_MAX_VARYINGS = 32;
/* 一个设备上同时留住的几何着色器个数，与 POSITIONT 辅助顶点着色器的缓存同数。
 * 键随像素着色器的输入清单变化，槽少了会在几个像素着色器之间反复新建，而
 * panfrost 每建一份几何着色器都要重新编译。 */
static const unsigned WRAP_GS_KEY_SLOTS = 32;

struct WrapGsVarying
{
   uint16_t index;      /* TGSI 语义序号 */
   uint8_t semantic;    /* TGSI 语义名（TGSI_SEMANTIC_*） */
   uint8_t mask;        /* 要换算的分量，0 是原样转发 */
};

/* 字段全是定宽整数、没有填充字节，按字节比较与哈希。空槽用 prim_vertices == 0
 * 表示。 */
struct WrapGsKey
{
   WrapGsVarying varyings[WRAP_GS_MAX_VARYINGS];
   uint8_t num_varyings;
   uint8_t prim_vertices;     /* WRAP_PRIM_LINE 或 WRAP_PRIM_TRIANGLE */
   uint8_t clip_plane_mask;   /* 打开的用户裁剪面，位 i 对应第 i 个面 */
   uint8_t reserved;          /* 恒 0 */
};

inline void
WrapGsKeyInit(WrapGsKey *key, unsigned prim_vertices, unsigned clip_plane_mask)
{
   memset(key, 0, sizeof(*key));
   key->prim_vertices = (uint8_t)prim_vertices;
   key->clip_plane_mask = (uint8_t)clip_plane_mask;
}

/* 加一项 varying。语义名与序号都相同的项只留一份，掩码取并集。放不下时返回
 * false，调用方放弃这次换算。 */
inline bool
WrapGsKeyAddVarying(WrapGsKey *key, unsigned semantic, unsigned index,
                    unsigned mask)
{
   for (unsigned i = 0; i < key->num_varyings; ++i) {
      if (key->varyings[i].semantic == semantic &&
          key->varyings[i].index == index) {
         key->varyings[i].mask |= (uint8_t)(mask & WRAP_COORD_BITS);
         return true;
      }
   }
   if (key->num_varyings >= WRAP_GS_MAX_VARYINGS)
      return false;

   WrapGsVarying *v = &key->varyings[key->num_varyings++];
   v->semantic = (uint8_t)semantic;
   v->index = (uint16_t)index;
   v->mask = (uint8_t)(mask & WRAP_COORD_BITS);
   return true;
}

/* 键里有没有要换算的分量。没有时不必绑几何着色器。 */
inline bool
WrapGsKeyAnyMask(const WrapGsKey *key)
{
   for (unsigned i = 0; i < key->num_varyings; ++i) {
      if (key->varyings[i].mask)
         return true;
   }
   return false;
}

inline bool
WrapGsKeySame(const WrapGsKey *a, const WrapGsKey *b)
{
   return memcmp(a, b, sizeof(*a)) == 0;
}

inline bool
WrapGsKeyIsEmpty(const WrapGsKey *key)
{
   return key->prim_vertices == 0;
}

/* 选槽：命中把 *hit 置真并返回该槽；未命中先找空槽，都占满时按 *recycle 轮转
 * 覆盖最旧的一槽并推进轮转位置。 */
inline unsigned
WrapGsVariantSlot(const WrapGsKey *keys, unsigned slots, const WrapGsKey *key,
                  unsigned *recycle, bool *hit)
{
   *hit = false;
   for (unsigned i = 0; i < slots; ++i) {
      if (WrapGsKeySame(&keys[i], key)) {
         *hit = true;
         return i;
      }
   }

   for (unsigned i = 0; i < slots; ++i) {
      if (WrapGsKeyIsEmpty(&keys[i]))
         return i;
   }

   const unsigned slot = (*recycle) % slots;
   *recycle = (*recycle + 1) % slots;
   return slot;
}

/* 键的 32 位哈希（FNV-1a），只用于日志里把一整组取值压成一个可对照的数。 */
inline uint32_t
WrapGsKeyHash(const WrapGsKey *key)
{
   const uint8_t *bytes = (const uint8_t *)key;
   uint32_t hash = 2166136261u;

   for (size_t i = 0; i < sizeof(*key); ++i) {
      hash ^= bytes[i];
      hash *= 16777619u;
   }

   return hash;
}

} /* namespace d3d10umd_d9wrap */

#endif
