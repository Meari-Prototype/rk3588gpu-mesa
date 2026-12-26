/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9FfVertex.h --
 *    没有顶点着色器、顶点声明带 POSITIONT（已变换顶点）时的固定功能顶点处理
 *    规则。d3d9.dll 在接口档 0x4002 下把固定功能转成带 `$FF` 注释的着色器交
 *    给驱动，但已变换顶点不经顶点处理，运行时只交像素着色器、不交顶点着色器
 *    （开发板实测：TrackMania 第一帧前的绘制 vs=00000000、ps 是 `$FF`、声明是
 *    POSITIONT + COLOR0 + TEXCOORD0 + TEXCOORD1）。这时顶点阶段由前端生成，
 *    本头给出三条规则：
 *      1. 什么时候为运行时的 `$FF` 像素着色器生成 POSITIONT 顶点着色器；
 *      2. 声明里没有像素着色器要读的颜色时取什么值：固定功能缺漫反射时漫反射
 *         取不透明白色，缺镜面时镜面取 0（与 Gallium Nine 的 nine_ff.c 中
 *         color0in_one、color1in_zero 两个键同义）；
 *      3. 顶点雾从哪里来：已变换顶点的雾因子取镜面颜色的 alpha（雾表模式为
 *         NONE、像素着色器低于 3.0 时由顶点给雾），与翻译器给运行时 `$FF`
 *         顶点着色器的处理（D3D9NineShader.c 的 runtime_fixed_function 分支）
 *         同一口径。
 *    D3D9Draw.cpp 调用，单测 D3D9FfVertex_test.cpp。不依赖 Windows、WDK 与
 *    gallium 头：声明元素的布局与枚举值写死并注明出处。
 * 文档：D9-DEV-FF
 */
#ifndef D3D10UMD_D3D9_FF_VERTEX_H
#define D3D10UMD_D3D9_FF_VERTEX_H

#include <stdint.h>

namespace d3d10umd_d9ffvtx {

/* D3DDDIVERTEXELEMENT 的布局（8 字节）[SDK: um/d3dumddi.h 的 D3DDDIVERTEXELEMENT]。 */
struct DeclElement {
   uint16_t stream;
   uint16_t offset;
   uint8_t type;
   uint8_t method;
   uint8_t usage;
   uint8_t usage_index;
};

/* D3DDECLUSAGE 与 D3DDECLTYPE 的取值 [SDK: shared/d3d9types.h 的 D3DDECLUSAGE
 * 与 D3DDECLTYPE]；
 * 声明以 Stream 0xFF 或 Type UNUSED 的元素结尾 [SDK: shared/d3d9types.h 的 D3DDECLTYPE_UNUSED]。 */
static const unsigned DECLUSAGE_TEXCOORD = 5;
static const unsigned DECLUSAGE_POSITIONT = 9;
static const unsigned DECLUSAGE_COLOR = 10;
static const unsigned DECLTYPE_UNUSED = 17;
static const unsigned DECL_END_STREAM = 0xff;

/* D3DFOG_NONE [SDK: shared/d3d9types.h 的 D3DFOG_NONE]。 */
static const unsigned FOG_NONE = 0;

/* 声明里有没有某个用途与序号的元素（遇到结尾元素即停）。 */
inline bool
DeclHasUsage(const DeclElement *elements, unsigned count, unsigned usage,
             unsigned usage_index)
{
   for (unsigned i = 0; elements && i < count; ++i) {
      const DeclElement *e = &elements[i];
      if (e->stream == DECL_END_STREAM || e->type == DECLTYPE_UNUSED)
         break;
      if (e->usage == usage && e->usage_index == usage_index)
         return true;
   }
   return false;
}

/* 规则 1：设备上没有顶点着色器、像素着色器已翻译且是运行时的 `$FF` 着色器、
 * 当前声明带 POSITIONT 0 时，前端按像素着色器的输入生成 POSITIONT 顶点
 * 着色器（屏幕坐标换算到裁剪空间，其余输入按声明原样输出）。四个条件缺一
 * 不生成：有顶点着色器时走翻译路径；像素着色器没翻译出来时没有可绑的
 * 着色器对；不是 `$FF` 的像素着色器由程序自己写，已有按像素着色器输入生成
 * 的路径；声明不带 POSITIONT 时顶点没有变换过，不能把坐标当屏幕坐标。 */
inline bool
RuntimePsNeedsPositionTVs(bool vertex_shader_bound, bool ps_translated,
                          bool ps_runtime_fixed_function,
                          bool decl_has_position_t)
{
   return !vertex_shader_bound && ps_translated &&
          ps_runtime_fixed_function && decl_has_position_t;
}

/* 规则 2：像素着色器要读、声明里却没有的输入取什么值。 */
enum MissingInputValue {
   MISSING_ZERO = 0,   /* (0, 0, 0, 0)：缺省顶点输入缓冲的取值 */
   MISSING_ONE,        /* (1, 1, 1, 1)：固定功能缺漫反射时的白色 */
};

inline MissingInputValue
MissingInputFor(unsigned usage, unsigned usage_index)
{
   if (usage == DECLUSAGE_COLOR && usage_index == 0)
      return MISSING_ONE;
   return MISSING_ZERO;
}

/* 规则 3：顶点雾。fog_table_mode 取 D3DRS_FOGTABLEMODE 的原值（只看低 2 位，
 * 与 D3D9Draw.cpp 读雾表模式的写法一致）；ps_major 是像素着色器版本令牌的
 * 主版本号。返回真时生成的顶点着色器要输出雾因子：声明有 COLOR1 时取它的
 * alpha 并饱和到 [0,1]，没有时取 0（与翻译器在找不到 COLOR1 时的缺省值
 * 相同）。 */
inline bool
VertexFogFromSpecular(bool fog_enable, unsigned fog_table_mode,
                      unsigned ps_major)
{
   return fog_enable && (fog_table_mode & 0x3u) == FOG_NONE && ps_major < 3;
}

} /* namespace d3d10umd_d9ffvtx */

#endif /* D3D10UMD_D3D9_FF_VERTEX_H */
