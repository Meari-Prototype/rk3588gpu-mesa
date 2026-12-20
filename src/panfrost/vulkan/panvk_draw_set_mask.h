/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 一次绘制要上传哪些推送描述符集。
 *
 * 推送描述符集的内容先记在命令缓冲的主机内存里，绘制时由
 * cmd_prepare_push_descs 拷进显存，资源表里这个集的地址才有效。只上传
 * "这次绘制里有着色器段用到"的集：没有段用到的集不占显存。
 *
 * 一次绘制里建资源表的着色器段不止硬件顶点阶段与片元着色器：
 * - 绑了几何着色器时，硬件顶点阶段是几何着色器的 rast 段。应用的几何着色器、
 *   内部直通几何着色器与多边形模式几何着色器都算。几何着色器的四段共用一张表。
 * - 绑了几何着色器或细分时，派发链的第一步是顶点着色器的软件变体，它按自己的
 *   集合掩码另建一张表（csf/panvk_vX_cmd_gs.c）。顶点着色器写内存、且应用打开
 *   vertexPipelineStoresAndAtomics 时，驱动绑定内部直通几何着色器，所以只有
 *   顶点着色器和片元着色器的管线也会使用软件变体。
 * - 外壳着色器与域着色器的两个变体各有一张表。
 *
 * 只按硬件顶点阶段与片元着色器取掩码时，只被软件变体用到的推送集不上传，地址
 * 为 0，建表时被拒，命令缓冲进入错误状态。所以这里取所有段的并集。并集里多出
 * 的集（例如这次绘制不运行的软件变体用到的集）只多拷一次描述符，不影响结果。
 *
 * 纯函数，驱动与离线单测共用（单测见 tests/panvk_draw_set_mask_test.c）。
 */
// 文档：VK-CMD-GFX

#ifndef PANVK_DRAW_SET_MASK_H
#define PANVK_DRAW_SET_MASK_H

#include <stdint.h>

/* 各着色器段读的描述符集：第 i 位为 1 表示读集 i。没有绑定的阶段、没有编出的
 * 变体填 0。 */
struct panvk_draw_set_masks {
   /* 硬件顶点阶段实际运行的那一段：顶点着色器的硬件变体，或替它的几何着色器
    * rast 段、域着色器的硬件变体。 */
   uint32_t hw_vertex;
   /* 应用顶点着色器的硬件变体与软件变体。 */
   uint32_t vs_hw;
   uint32_t vs_sw;
   uint32_t fs;
   /* 几何着色器四段的并集。 */
   uint32_t gs;
   uint32_t tcs;
   /* 域着色器的硬件变体与软件变体。 */
   uint32_t tes_hw;
   uint32_t tes_sw;
};

static inline uint32_t
panvk_draw_push_set_mask(const struct panvk_draw_set_masks *m)
{
   return m->hw_vertex | m->vs_hw | m->vs_sw | m->fs | m->gs | m->tcs |
          m->tes_hw | m->tes_sw;
}

#endif
