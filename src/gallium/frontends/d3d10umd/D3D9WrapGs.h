/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9WrapGs.h --
 *    D3D9 坐标环绕（D3DRS_WRAP0～D3DRS_WRAP15）的几何着色器生成。输入只有缓存键
 *    WrapGsKey（D3D9Wrap.h），输出是写好程序的 ureg：绘制路径拿它建 CSO
 *    （D3D9Draw.cpp），主机单测拿它取 TGSI 做 tgsi_to_nir 与逐指令解释
 *    （D3D9WrapGs_test.cpp）。生成与建 CSO 分开，单测才能在没有设备的情况下
 *    调用生成这一步。
 *
 *    生成的程序：输入图元是线段或三角形，输出同样的图元（各一条 2 或 3 个
 *    顶点的条带）。位置与裁剪距离原样转发；键里每项 varying 原样转发，掩码
 *    非零的分量按 D3D9Wrap.h 的 WrapReference 换算后转发：
 *
 *        delta = v[i] - v[0]
 *        below = delta < -0.5 ? 1 : 0        (SLT)
 *        above = delta >  0.5 ? 1 : 0        (SGT)
 *        out   = v[i] + (below - above)
 *
 *    第 0 个顶点是基准，原样转发。
 * 文档：D9-DEV-STATE
 */

#ifndef D3D10UMD_D3D9_WRAP_GS_H
#define D3D10UMD_D3D9_WRAP_GS_H

#include "D3D9Wrap.h"

#include "pipe/p_defines.h"
#include "pipe/p_shader_tokens.h"
#include "tgsi/tgsi_ureg.h"
#include "util/bitscan.h"

namespace d3d10umd_d9wrap {

/* 键里的分量掩码与 TGSI 的写掩码逐位相同（位 0 是 x）。 */
static_assert(TGSI_WRITEMASK_X == 0x1 && TGSI_WRITEMASK_Y == 0x2 &&
                 TGSI_WRITEMASK_Z == 0x4 && TGSI_WRITEMASK_W == 0x8,
              "wrap mask bit order differs from TGSI writemask");
/* 键用 8 位存语义名。 */
static_assert(TGSI_SEMANTIC_COUNT <= 256, "TGSI semantic does not fit the key");

/* 按键生成几何着色器的程序。返回写到 END 的 ureg，调用方用
 * ureg_create_shader_and_destroy 建 CSO，或用 ureg_get_tokens 取 TGSI 后
 * ureg_destroy。键的图元不是线段或三角形、或 ureg 分配失败时返回 NULL。 */
inline struct ureg_program *
WrapGsBuild(const WrapGsKey *key)
{
   const unsigned vertices = key->prim_vertices;
   if (vertices != WRAP_PRIM_LINE && vertices != WRAP_PRIM_TRIANGLE)
      return NULL;

   struct ureg_program *ureg = ureg_create(MESA_SHADER_GEOMETRY);
   if (!ureg)
      return NULL;

   /* 输入不带顶点下标声明，用到时再按顶点取（ureg_src_dimension）。 */
   const struct ureg_src pos =
      ureg_DECL_input(ureg, TGSI_SEMANTIC_POSITION, 0, 0, 1);

   struct ureg_src inputs[WRAP_GS_MAX_VARYINGS];
   struct ureg_dst outputs[WRAP_GS_MAX_VARYINGS];
   for (unsigned i = 0; i < key->num_varyings; ++i) {
      const enum tgsi_semantic semantic =
         (enum tgsi_semantic)key->varyings[i].semantic;
      inputs[i] = ureg_DECL_input(ureg, semantic, key->varyings[i].index, 0, 1);
      outputs[i] = ureg_DECL_output(ureg, semantic, key->varyings[i].index);
   }

   /* 裁剪距离每 4 个面一个向量，只声明有面打开的那一个。个数与顶点着色器
    * 尾段相同：最高一个打开的面号加 1。不设这个属性时 tgsi_to_nir 按 0 个
    * 处理，裁剪距离的输出一个分量都不存。 */
   const unsigned clip_mask = key->clip_plane_mask;
   struct ureg_src in_clipdist[2];
   struct ureg_dst out_clipdist[2];
   for (unsigned i = 0; i < 2; ++i) {
      if (!(clip_mask & (0x0fu << (i * 4))))
         continue;
      in_clipdist[i] = ureg_DECL_input(ureg, TGSI_SEMANTIC_CLIPDIST, i, 0, 1);
      out_clipdist[i] = ureg_DECL_output(ureg, TGSI_SEMANTIC_CLIPDIST, i);
   }
   if (clip_mask)
      ureg_property(ureg, TGSI_PROPERTY_NUM_CLIPDIST_ENABLED,
                    util_last_bit(clip_mask));

   const struct ureg_dst out_pos =
      ureg_DECL_output(ureg, TGSI_SEMANTIC_POSITION, 0);
   const struct ureg_dst delta = ureg_DECL_temporary(ureg);
   const struct ureg_dst below = ureg_DECL_temporary(ureg);
   const struct ureg_dst value = ureg_DECL_temporary(ureg);

   ureg_property(ureg, TGSI_PROPERTY_GS_INPUT_PRIM,
                 vertices == WRAP_PRIM_LINE ? MESA_PRIM_LINES :
                 MESA_PRIM_TRIANGLES);
   ureg_property(ureg, TGSI_PROPERTY_GS_OUTPUT_PRIM,
                 vertices == WRAP_PRIM_LINE ? MESA_PRIM_LINE_STRIP :
                 MESA_PRIM_TRIANGLE_STRIP);
   ureg_property(ureg, TGSI_PROPERTY_GS_MAX_OUTPUT_VERTICES, vertices);
   ureg_property(ureg, TGSI_PROPERTY_GS_INVOCATIONS, 1);

   for (unsigned v = 0; v < vertices; ++v) {
      ureg_MOV(ureg, out_pos, ureg_src_dimension(pos, v));

      for (unsigned i = 0; i < key->num_varyings; ++i) {
         const struct ureg_src in_v = ureg_src_dimension(inputs[i], v);
         const unsigned mask = key->varyings[i].mask & WRAP_COORD_BITS;
         if (v == 0 || !mask) {
            ureg_MOV(ureg, outputs[i], in_v);
            continue;
         }

         const struct ureg_src in_0 = ureg_src_dimension(inputs[i], 0);
         ureg_ADD(ureg, ureg_writemask(delta, mask), in_v, ureg_negate(in_0));
         ureg_SLT(ureg, ureg_writemask(below, mask), ureg_src(delta),
                  ureg_imm1f(ureg, -0.5f));
         ureg_SGT(ureg, ureg_writemask(delta, mask), ureg_src(delta),
                  ureg_imm1f(ureg, 0.5f));
         ureg_ADD(ureg, ureg_writemask(delta, mask), ureg_src(below),
                  ureg_negate(ureg_src(delta)));
         ureg_MOV(ureg, value, in_v);
         ureg_ADD(ureg, ureg_writemask(value, mask), in_v, ureg_src(delta));
         ureg_MOV(ureg, outputs[i], ureg_src(value));
      }

      for (unsigned i = 0; i < 2; ++i) {
         if (clip_mask & (0x0fu << (i * 4)))
            ureg_MOV(ureg, out_clipdist[i],
                     ureg_src_dimension(in_clipdist[i], v));
      }
      ureg_EMIT(ureg, ureg_imm1u(ureg, 0));
   }
   ureg_ENDPRIM(ureg, ureg_imm1u(ureg, 0));

   ureg_release_temporary(ureg, value);
   ureg_release_temporary(ureg, below);
   ureg_release_temporary(ureg, delta);
   ureg_END(ureg);
   return ureg;
}

} /* namespace d3d10umd_d9wrap */

#endif
