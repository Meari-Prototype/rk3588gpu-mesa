/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9StateConvert.h --
 *    D3D9 渲染状态取值到 gallium 状态取值的纯换算
 *    （D3D9Draw.cpp 建混合、深度模板、光栅化状态对象时调用，单测
 *    D3D9StateConvert_test.cpp）。覆盖剔除、填充模式、深度偏移、双面模板、
 *    颜色写掩码、混合运算与独立 alpha 混合、混合因子常量。四个换算函数
 *    （BlendFactor/BlendOp/Compare/StencilOp）与导入的 D3D9Draw.cpp 里的同名
 *    函数相同，FillMode、CullMode、颜色与深度偏移也在这里换算。Alpha 测试的
 *    语义（丢不丢像素）归着色器侧（alpha_test_emulation，D9-SHD-SEM），
 *    CompareToPipe 也为它供值。
 *
 *    采样状态（D3DSAMP_/D3DTSS 的采样半边）的换算：
 *    寻址（MIRRORONCE 换算为 mirror-clamp，panfrost 的采样器描述字无条件
 *    支持 mirror-clamp，D3D10/11 前端同仓同款换算）、过滤（含各向异性与最大
 *    各向异性）、mip 偏移（Fetch4 私有标记与非有限位型按 0）、最大 mip 级到
 *    采样视图级次、采样器槽号（D3DDMAPSAMPLER 一族）换算与 sRGB 使能。
 *    TextureAddress/TextureFilter/TextureMipFilter 三个函数与各向异性、mip
 *    级次的判定在导入的 D3D9Draw.cpp 里也有（MIRRORONCE 一处除外）。sRGB 的
 *    格式换算（util_format_srgb）依赖 gallium，留在 D3D9Draw.cpp，这里只出
 *    使能判定。
 *
 *    视口与深度范围的换算（ViewportToPipe）、点大小的换算（PointSizeToPipe，
 *    对应 D3D9Draw.cpp 的 D3D9PointSize），与三个 gallium 状态对象（混合、
 *    光栅化、深度模板）的缓存键。缓存键是"状态脏标记只在变化时重建对象"的
 *    判定：键的字段集合与建构函数消费的设备状态一一对应，键相等就复用已建
 *    对象。键结构只收原始 SDK 取值，解释留在 D3D9Draw.cpp 的建构函数里。
 *
 *    alpha 测试仿真函数的换算（AlphaTestEmulation 与它的翻译键位段
 *    AlphaTestKeyBits，D9-SHD-SEM）：D3DRS_ALPHATESTENABLE/ALPHAFUNC 决定
 *    nine 翻译尾段的 alpha 测试，比较函数复用 CompareToPipe。
 *
 *    用户裁剪面掩码的换算（ClipPlaneMaskToPipe）与点精灵角点坐标
 *    （PointSpriteCornerSt，几何着色器展开用），光栅化键含 clip_plane_enable
 *    字段（掩码同时进顶点着色器翻译键；不进键时 panfrost 的片元 discard
 *    不生效）。
 *
 *    sRGB 写出方向的使能判定（SrgbWriteEnable，与采样侧
 *    SamplerSrgbEnable 同口径）。写出方向的格式换算（util_format_srgb）依赖
 *    gallium，判定留在 D3D9Draw.cpp 的帧缓冲绑定；写出的 sRGB 写在
 *    rk3588gpu-win/docs/d3d9/shaders/semantics/README.md。
 *
 *    流频率解码（SetStreamSourceFreq 存的原始 Divider 怎么拆成标志与分频
 *    数值、两种标志怎么进 gallium 的实例数与元素 instance_divisor）、绘制 2 号
 *    入口顶点偏移的适用流判定（StreamDrawOffsetAppliesTo）与 nine 常量槽位
 *    布局解码（NineVs/NinePs SlotDecode，D3D9Draw.cpp 的两个
 *    StoreNine*ConstantSlot 按它分派）。未在开发板收到过 SetStreamSourceFreq
 *    与 DrawPrimitive2/DrawIndexedPrimitive2，单测按 SDK 逐值输入。
 *
 *    顶点着色器翻译键（VertexShaderTranslateKey，雾、POSITIONT、裁剪面三段）
 *    与变体槽选择（VertexShaderVariantSlot）。同一个顶点着色器按顶点声明在
 *    两种键之间来回用（开发板实测一帧里 11 次），一个槽时每次切换都重翻重建
 *    CSO，panfrost 连带重编整份顶点着色器与它的软件变体。
 *
 *    POSITIONT 辅助顶点着色器的缓存键与槽选择（PositionTVsKey 一族）。前端为
 *    已变换顶点生成的顶点着色器只取决于视口、深度范围、像素着色器输入表与
 *    雾/COLOR0 标志，同一组取值可以共用一份 CSO；单槽时每笔全屏后勤绘制都
 *    新建一份、画完即删（开发板实测每帧约 23 份，每份约 7.7 ms）。像素着色器
 *    的翻译键与变体槽（PixelShaderTranslateKey 一族）：同一个像素着色器按
 *    alpha 测试开关等七组字段在两种键之间切换时不再每次重翻、删建 CSO。
 *
 *    这里只收不依赖 windows.h / WDK 头 / gallium 的判定；两侧取值都写死并
 *    注明出处，D3D9Draw.cpp 用 static_assert 与真头对齐（做法同 D3D9Lock.h）。
 *    单测按每个 SDK 枚举的每个取值输入，另传入枚举外的取值（0、超界、
 *    FORCE_DWORD 哨兵）与开发板日志里出现过的未定取值形态 0xffffffff。
 *
 *    命名与 D3D9Lock.h 有一处不同：gallium 的 PIPE_FACE_*、PIPE_MASK_* 与
 *    PIPE_BLENDFACTOR_INVERT_BIT 是宏（#define），不是枚举值，本头在 DLL 里
 *    晚于 gallium 头包含时同名声明会被展开，所以这三组去掉 PIPE_ 前缀
 *    （FACE_*、MASK_*、BLENDFACTOR_INVERT_BIT）；对齐靠 D3D9Draw.cpp 的
 *    static_assert 对着真宏核。其余 PIPE_* 在 gallium 头里是枚举值，不冲突，
 *    保留原名。
 * 文档：D9-DEV-STATE
 */

#ifndef D3D10UMD_D3D9_STATE_CONVERT_H
#define D3D10UMD_D3D9_STATE_CONVERT_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "D3D9Varying.h"

namespace d3d10umd_d9state {

/* ------------------------------------------------------------------ */
/* D3D9 取值 [SDK: shared/d3d9types.h]                                  */
/* ------------------------------------------------------------------ */

/* D3DBLEND [SDK: shared/d3d9types.h] */
static const unsigned BLEND_ZERO = 1;
static const unsigned BLEND_ONE = 2;
static const unsigned BLEND_SRCCOLOR = 3;
static const unsigned BLEND_INVSRCCOLOR = 4;
static const unsigned BLEND_SRCALPHA = 5;
static const unsigned BLEND_INVSRCALPHA = 6;
static const unsigned BLEND_DESTALPHA = 7;
static const unsigned BLEND_INVDESTALPHA = 8;
static const unsigned BLEND_DESTCOLOR = 9;
static const unsigned BLEND_INVDESTCOLOR = 10;
static const unsigned BLEND_SRCALPHASAT = 11;
static const unsigned BLEND_BOTHSRCALPHA = 12;
static const unsigned BLEND_BOTHINVSRCALPHA = 13;
static const unsigned BLEND_BLENDFACTOR = 14;
static const unsigned BLEND_INVBLENDFACTOR = 15;
static const unsigned BLEND_SRCCOLOR2 = 16;          /* 双源混合：第二个颜色输出 */
static const unsigned BLEND_INVSRCCOLOR2 = 17;

/* D3DBLENDOP [SDK: shared/d3d9types.h] */
static const unsigned BLENDOP_ADD = 1;
static const unsigned BLENDOP_SUBTRACT = 2;
static const unsigned BLENDOP_REVSUBTRACT = 3;
static const unsigned BLENDOP_MIN = 4;
static const unsigned BLENDOP_MAX = 5;

/* D3DCMPFUNC [SDK: shared/d3d9types.h] */
static const unsigned CMP_NEVER = 1;
static const unsigned CMP_LESS = 2;
static const unsigned CMP_EQUAL = 3;
static const unsigned CMP_LESSEQUAL = 4;
static const unsigned CMP_GREATER = 5;
static const unsigned CMP_NOTEQUAL = 6;
static const unsigned CMP_GREATEREQUAL = 7;
static const unsigned CMP_ALWAYS = 8;

/* D3DSTENCILOP [SDK: shared/d3d9types.h] */
static const unsigned STENCILOP_KEEP = 1;
static const unsigned STENCILOP_ZERO = 2;
static const unsigned STENCILOP_REPLACE = 3;
static const unsigned STENCILOP_INCRSAT = 4;
static const unsigned STENCILOP_DECRSAT = 5;
static const unsigned STENCILOP_INVERT = 6;
static const unsigned STENCILOP_INCR = 7;
static const unsigned STENCILOP_DECR = 8;

/* D3DCULL [SDK: shared/d3d9types.h] */
static const unsigned CULL_NONE = 1;
static const unsigned CULL_CW = 2;
static const unsigned CULL_CCW = 3;

/* D3DFILLMODE [SDK: shared/d3d9types.h] */
static const unsigned FILL_POINT = 1;
static const unsigned FILL_WIREFRAME = 2;
static const unsigned FILL_SOLID = 3;

/* D3DSHADEMODE [SDK: shared/d3d9types.h] */
static const unsigned SHADE_FLAT = 1;
static const unsigned SHADE_GOURAUD = 2;
static const unsigned SHADE_PHONG = 3;   /* 本驱动按 GOURAUD 退化 */

/* D3DCOLORWRITEENABLE [SDK: shared/d3d9types.h] */
static const unsigned COLORWRITE_RED = 1u << 0;
static const unsigned COLORWRITE_GREEN = 1u << 1;
static const unsigned COLORWRITE_BLUE = 1u << 2;
static const unsigned COLORWRITE_ALPHA = 1u << 3;

/* D3DTEXTUREADDRESS [SDK: shared/d3d9types.h] */
static const unsigned TEXADDRESS_WRAP = 1;
static const unsigned TEXADDRESS_MIRROR = 2;
static const unsigned TEXADDRESS_CLAMP = 3;
static const unsigned TEXADDRESS_BORDER = 4;
static const unsigned TEXADDRESS_MIRRORONCE = 5;

/* D3DTEXTUREFILTERTYPE [SDK: shared/d3d9types.h]。4 与 5 未定义；
 * PYRAMIDALQUAD/GAUSSIANQUAD 是 4 取样的准各向异性，能力位没 advertise
 * （TextureFilterCaps=0x07030700，D3D9Adapter.cpp），SetTextureStageState
 * 校验拒绝，这里只定换算去向。 */
static const unsigned TEXF_NONE = 0;
static const unsigned TEXF_POINT = 1;
static const unsigned TEXF_LINEAR = 2;
static const unsigned TEXF_ANISOTROPIC = 3;
static const unsigned TEXF_PYRAMIDALQUAD = 6;
static const unsigned TEXF_GAUSSIANQUAD = 7;

/* 采样器槽号 [SDK: shared/d3d9types.h]。0～15 是像素采样器；
 * D3DDMAPSAMPLER(256) 是位移图采样器（本驱动无细分路径，槽收下但无取样
 * 对象）；D3DVERTEXTEXTURESAMPLER0..3(257..260) 是顶点纹理采样器；
 * 16..255 是 SDK 未定义的空档。设备数组 D3D9_TEXTURE_STAGE_COUNT
 * （D3D9Private.h）按 261 开。 */
static const unsigned STAGE_PIXEL_SAMPLER_COUNT = 16;
static const unsigned STAGE_DMAPSAMPLER = 256;
static const unsigned STAGE_VERTEXTEXTURE0 = 257;
static const unsigned STAGE_VERTEXTEXTURE3 = 260;
static const unsigned STAGE_TEXTURE_COUNT = 261;

/* 取 4 取样的私有标记：D3DSAMP_MIPMAPLODBIAS 槽位上的 FourCC 'GE'。
 * 这是参考实现 pan_d3d9 的私有扩展，不是 SDK 定义，位值按 D3D9FourCC
 * 的拼法写死（D3D9Draw.cpp 用 static_assert 对着 D3D9FourCC 核）。 */
static const unsigned FETCH4_MARKER = 0x34544547u;

/* 枚举哨兵 D3D*_FORCE_DWORD = 0x7fffffff [SDK: shared/d3d9types.h]，单测按
 * "枚举外的取值"输入。 */
static const unsigned ENUM_FORCE_DWORD = 0x7fffffffu;

/* ------------------------------------------------------------------ */
/* gallium 取值                        */
/* ------------------------------------------------------------------ */

/* PIPE_FUNC_* [参考: src/gallium/include/pipe/p_defines.h] */
static const unsigned PIPE_FUNC_NEVER = 0;
static const unsigned PIPE_FUNC_LESS = 1;
static const unsigned PIPE_FUNC_EQUAL = 2;
static const unsigned PIPE_FUNC_LEQUAL = 3;
static const unsigned PIPE_FUNC_GREATER = 4;
static const unsigned PIPE_FUNC_NOTEQUAL = 5;
static const unsigned PIPE_FUNC_GEQUAL = 6;
static const unsigned PIPE_FUNC_ALWAYS = 7;

/* PIPE_POLYGON_MODE_* [参考: src/gallium/include/pipe/p_defines.h] */
static const unsigned PIPE_POLYGON_MODE_FILL = 0;
static const unsigned PIPE_POLYGON_MODE_LINE = 1;
static const unsigned PIPE_POLYGON_MODE_POINT = 2;

/* PIPE_FACE_* [参考: src/gallium/include/pipe/p_defines.h] */
static const unsigned FACE_NONE = 0;
static const unsigned FACE_FRONT = 1;
static const unsigned FACE_BACK = 2;

/* PIPE_STENCIL_OP_* [参考: src/gallium/include/pipe/p_defines.h] */
static const unsigned PIPE_STENCIL_OP_KEEP = 0;
static const unsigned PIPE_STENCIL_OP_ZERO = 1;
static const unsigned PIPE_STENCIL_OP_REPLACE = 2;
static const unsigned PIPE_STENCIL_OP_INCR = 3;
static const unsigned PIPE_STENCIL_OP_DECR = 4;
static const unsigned PIPE_STENCIL_OP_INCR_WRAP = 5;
static const unsigned PIPE_STENCIL_OP_DECR_WRAP = 6;
static const unsigned PIPE_STENCIL_OP_INVERT = 7;

/* PIPE_BLENDFACTOR_*。数值来自 enum pipe_blendfactor 的序数：ONE 起于 1、
 * 带 INVERT_BIT(0x10) 的是反转组 [参考: src/util/blend.h]。 */
static const unsigned BLENDFACTOR_INVERT_BIT = 0x10u;
static const unsigned PIPE_BLENDFACTOR_ONE = 1;
static const unsigned PIPE_BLENDFACTOR_SRC_COLOR = 2;
static const unsigned PIPE_BLENDFACTOR_SRC_ALPHA = 3;
static const unsigned PIPE_BLENDFACTOR_DST_ALPHA = 4;
static const unsigned PIPE_BLENDFACTOR_DST_COLOR = 5;
static const unsigned PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE = 6;
static const unsigned PIPE_BLENDFACTOR_CONST_COLOR = 7;
static const unsigned PIPE_BLENDFACTOR_SRC1_COLOR = 9;
static const unsigned PIPE_BLENDFACTOR_ZERO = 0x11u;
static const unsigned PIPE_BLENDFACTOR_INV_SRC_COLOR = 0x12u;
static const unsigned PIPE_BLENDFACTOR_INV_SRC_ALPHA = 0x13u;
static const unsigned PIPE_BLENDFACTOR_INV_DST_ALPHA = 0x14u;
static const unsigned PIPE_BLENDFACTOR_INV_DST_COLOR = 0x15u;
static const unsigned PIPE_BLENDFACTOR_INV_CONST_COLOR = 0x17u;
static const unsigned PIPE_BLENDFACTOR_INV_SRC1_COLOR = 0x19u;

/* PIPE_BLEND_* [参考: src/util/blend.h] */
static const unsigned PIPE_BLEND_ADD = 0;
static const unsigned PIPE_BLEND_SUBTRACT = 1;
static const unsigned PIPE_BLEND_REVERSE_SUBTRACT = 2;
static const unsigned PIPE_BLEND_MIN = 3;
static const unsigned PIPE_BLEND_MAX = 4;

/* PIPE_MASK_* [参考: src/util/format/u_formats.h] */
static const unsigned MASK_R = 0x1u;
static const unsigned MASK_G = 0x2u;
static const unsigned MASK_B = 0x4u;
static const unsigned MASK_A = 0x8u;

/* PIPE_TEX_WRAP_* [参考: src/gallium/include/pipe/p_defines.h] */
static const unsigned PIPE_TEX_WRAP_REPEAT = 0;
static const unsigned PIPE_TEX_WRAP_CLAMP = 1;
static const unsigned PIPE_TEX_WRAP_CLAMP_TO_EDGE = 2;
static const unsigned PIPE_TEX_WRAP_CLAMP_TO_BORDER = 3;
static const unsigned PIPE_TEX_WRAP_MIRROR_REPEAT = 4;
static const unsigned PIPE_TEX_WRAP_MIRROR_CLAMP = 5;
static const unsigned PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE = 6;
static const unsigned PIPE_TEX_WRAP_MIRROR_CLAMP_TO_BORDER = 7;

/* PIPE_TEX_FILTER_* [参考: src/gallium/include/pipe/p_defines.h] */
static const unsigned PIPE_TEX_FILTER_NEAREST = 0;
static const unsigned PIPE_TEX_FILTER_LINEAR = 1;

/* PIPE_TEX_MIPFILTER_* [参考: src/gallium/include/pipe/p_defines.h] */
static const unsigned PIPE_TEX_MIPFILTER_NEAREST = 0;
static const unsigned PIPE_TEX_MIPFILTER_LINEAR = 1;
static const unsigned PIPE_TEX_MIPFILTER_NONE = 2;

/* ------------------------------------------------------------------ */
/* 换算函数                                                             */
/* ------------------------------------------------------------------ */

/* D3DBLEND → PIPE_BLENDFACTOR。枚举外的取值（含 BOTHSRCALPHA/
 * BOTHINVSRCALPHA 一对）返回 ONE：BOTHSRCALPHA 族由 BlendPairExpandBoth 先展开，
 * 走到这里就是缺省。SRCCOLOR2 与 INVSRCCOLOR2 是双源混合的因子，读像素着色器
 * 第二个颜色输出（oC1）：用在颜色因子上取它的 RGB，用在 alpha 因子上取它的
 * alpha，与 gallium 的 SRC1_COLOR 族同一口径。 */
inline unsigned
BlendFactorToPipe(unsigned blend)
{
   switch (blend) {
   case BLEND_ZERO: return PIPE_BLENDFACTOR_ZERO;
   case BLEND_ONE: return PIPE_BLENDFACTOR_ONE;
   case BLEND_SRCCOLOR: return PIPE_BLENDFACTOR_SRC_COLOR;
   case BLEND_INVSRCCOLOR: return PIPE_BLENDFACTOR_INV_SRC_COLOR;
   case BLEND_SRCALPHA: return PIPE_BLENDFACTOR_SRC_ALPHA;
   case BLEND_INVSRCALPHA: return PIPE_BLENDFACTOR_INV_SRC_ALPHA;
   case BLEND_DESTALPHA: return PIPE_BLENDFACTOR_DST_ALPHA;
   case BLEND_INVDESTALPHA: return PIPE_BLENDFACTOR_INV_DST_ALPHA;
   case BLEND_DESTCOLOR: return PIPE_BLENDFACTOR_DST_COLOR;
   case BLEND_INVDESTCOLOR: return PIPE_BLENDFACTOR_INV_DST_COLOR;
   case BLEND_SRCALPHASAT: return PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE;
   case BLEND_BLENDFACTOR: return PIPE_BLENDFACTOR_CONST_COLOR;
   case BLEND_INVBLENDFACTOR: return PIPE_BLENDFACTOR_INV_CONST_COLOR;
   case BLEND_SRCCOLOR2: return PIPE_BLENDFACTOR_SRC1_COLOR;
   case BLEND_INVSRCCOLOR2: return PIPE_BLENDFACTOR_INV_SRC1_COLOR;
   default: return PIPE_BLENDFACTOR_ONE;
   }
}

/* D3DBLEND 的 BOTHSRCALPHA / BOTHINVSRCALPHA 是"源乘 alpha 加源乘反 alpha"
 * 的组合因子，gallium 没有对应的单一因子，按参考实现的展开拆成一对
 * （src←SRCALPHA、dst←INVSRCALPHA，或反过来）。其余取值原样过。原
 * D3D9CreateBlendState 里的两个 if 原样收编。 */
inline void
BlendPairExpandBoth(unsigned src, unsigned dst,
                    unsigned *out_src, unsigned *out_dst)
{
   if (src == BLEND_BOTHSRCALPHA) {
      *out_src = BLEND_SRCALPHA;
      *out_dst = BLEND_INVSRCALPHA;
   } else if (src == BLEND_BOTHINVSRCALPHA) {
      *out_src = BLEND_INVSRCALPHA;
      *out_dst = BLEND_SRCALPHA;
   } else {
      *out_src = src;
      *out_dst = dst;
   }
}

/* 混合因子是不是双源混合的两个取值之一。 */
inline bool
BlendFactorIsDualSource(unsigned blend)
{
   return blend == BLEND_SRCCOLOR2 || blend == BLEND_INVSRCCOLOR2;
}

/* 混合打开时实际生效的四个因子，仍是 D3DBLEND 取值。次序是颜色源、颜色目的、
 * alpha 源、alpha 目的。没设过的 0 按 D3D9 缺省替换（源 ONE、目的 ZERO），
 * BOTHSRCALPHA 族先展开；SEPARATEALPHABLENDENABLE 关着或 alpha 因子没设过时
 * alpha 因子跟随颜色因子。建混合状态对象与判定是否双源都用这一份结果。 */
static const unsigned BLEND_FACTOR_COUNT = 4u;

inline void
BlendResolveFactors(unsigned src_blend, unsigned dest_blend,
                    unsigned separate_alpha, unsigned src_blend_alpha,
                    unsigned dest_blend_alpha,
                    unsigned factors[BLEND_FACTOR_COUNT])
{
   unsigned src = src_blend ? src_blend : BLEND_ONE;
   unsigned dst = dest_blend ? dest_blend : BLEND_ZERO;
   BlendPairExpandBoth(src, dst, &src, &dst);

   factors[0] = src;
   factors[1] = dst;
   factors[2] = separate_alpha && src_blend_alpha ? src_blend_alpha : src;
   factors[3] = separate_alpha && dest_blend_alpha ? dest_blend_alpha : dst;
}

/* 这组混合状态是不是双源混合：混合开着，且生效的四个因子里有 SRCCOLOR2 或
 * INVSRCCOLOR2。混合关着时因子不参与运算，不算双源。 */
inline bool
BlendUsesDualSource(unsigned alpha_blend_enable, unsigned src_blend,
                    unsigned dest_blend, unsigned separate_alpha,
                    unsigned src_blend_alpha, unsigned dest_blend_alpha)
{
   if (!alpha_blend_enable)
      return false;

   unsigned factors[BLEND_FACTOR_COUNT];
   BlendResolveFactors(src_blend, dest_blend, separate_alpha, src_blend_alpha,
                       dest_blend_alpha, factors);
   for (unsigned i = 0; i < BLEND_FACTOR_COUNT; ++i) {
      if (BlendFactorIsDualSource(factors[i]))
         return true;
   }
   return false;
}

/* D3DBLENDOP → PIPE_BLEND_*，枚举外返回 ADD（D3D9BlendOpToPipe）。 */
inline unsigned
BlendOpToPipe(unsigned op)
{
   switch (op) {
   case BLENDOP_SUBTRACT: return PIPE_BLEND_SUBTRACT;
   case BLENDOP_REVSUBTRACT: return PIPE_BLEND_REVERSE_SUBTRACT;
   case BLENDOP_MIN: return PIPE_BLEND_MIN;
   case BLENDOP_MAX: return PIPE_BLEND_MAX;
   case BLENDOP_ADD:
   default: return PIPE_BLEND_ADD;
   }
}

/* D3DCMPFUNC → PIPE_FUNC_*，枚举外返回 ALWAYS（D3D9CompareToPipe）。
 * 调用方对"没设过"的 0 先按各状态的 D3D9 缺省替换（ZFUNC→LESSEQUAL、
 * ALPHAFUNC/STENCILFUNC→ALWAYS），再进来换算。 */
inline unsigned
CompareToPipe(unsigned func)
{
   switch (func) {
   case CMP_NEVER: return PIPE_FUNC_NEVER;
   case CMP_LESS: return PIPE_FUNC_LESS;
   case CMP_EQUAL: return PIPE_FUNC_EQUAL;
   case CMP_LESSEQUAL: return PIPE_FUNC_LEQUAL;
   case CMP_GREATER: return PIPE_FUNC_GREATER;
   case CMP_NOTEQUAL: return PIPE_FUNC_NOTEQUAL;
   case CMP_GREATEREQUAL: return PIPE_FUNC_GEQUAL;
   case CMP_ALWAYS:
   default: return PIPE_FUNC_ALWAYS;
   }
}

/* D3DSTENCILOP → PIPE_STENCIL_OP_*，枚举外返回 KEEP（D3D9StencilOpToPipe）。
 * INCRSAT/DECRSAT 是饱和增减（INCR/DECR），INCR/DECR 是回绕增减（WRAP）。 */
inline unsigned
StencilOpToPipe(unsigned op)
{
   switch (op) {
   case STENCILOP_ZERO: return PIPE_STENCIL_OP_ZERO;
   case STENCILOP_REPLACE: return PIPE_STENCIL_OP_REPLACE;
   case STENCILOP_INCRSAT: return PIPE_STENCIL_OP_INCR;
   case STENCILOP_DECRSAT: return PIPE_STENCIL_OP_DECR;
   case STENCILOP_INVERT: return PIPE_STENCIL_OP_INVERT;
   case STENCILOP_INCR: return PIPE_STENCIL_OP_INCR_WRAP;
   case STENCILOP_DECR: return PIPE_STENCIL_OP_DECR_WRAP;
   case STENCILOP_KEEP:
   default: return PIPE_STENCIL_OP_KEEP;
   }
}

/* D3DCULL → PIPE_FACE_*。D3DCULL_CW 是剔除顺时针环绕的三角形，D3DCULL_CCW
 * 是剔除逆时针的；本前端建光栅化状态时 front_ccw=0，gallium 以顺时针面为
 * FRONT，所以 CW→FRONT、CCW→BACK（导入参考实现的同款换算；CW/CCW 的实际
 * 剔除效果开发板还没有探针相验证过，归探针的状态相扩展核对）。枚举外回
 * NONE。 */
inline unsigned
CullModeToPipe(unsigned mode)
{
   switch (mode) {
   case CULL_CW: return FACE_FRONT;
   case CULL_CCW: return FACE_BACK;
   case CULL_NONE:
   default: return FACE_NONE;
   }
}

/* D3DFILLMODE → PIPE_POLYGON_MODE_*，枚举外返回 FILL。D3D9 的填充模式不分
 * 前后面，调用方把结果同时写进 fill_front 与 fill_back。前端不展开三角形：
 * panfrost 的硬件没有填充模式字段，由驱动的多边形模式几何着色器按这两项把
 * 三角形画成边或点（D3D9Unfilled.h）。 */
inline unsigned
FillModeToPipe(unsigned mode)
{
   switch (mode) {
   case FILL_POINT: return PIPE_POLYGON_MODE_POINT;
   case FILL_WIREFRAME: return PIPE_POLYGON_MODE_LINE;
   case FILL_SOLID:
   default: return PIPE_POLYGON_MODE_FILL;
   }
}

/* SetRenderState 校验用：只有 SDK 定义的三个取值合法。 */
inline bool
FillModeValid(unsigned mode)
{
   return mode == FILL_POINT || mode == FILL_WIREFRAME || mode == FILL_SOLID;
}

/* D3DSHADEMODE → flatshade 位：只有 FLAT 平着色，GOURAUD/PHONG 平滑着色
 * （PHONG 在 D3D9 里按 GOURAUD 退化，SetRenderState 校验放行）。 */
inline bool
ShadeModeIsFlat(unsigned mode)
{
   return mode == SHADE_FLAT;
}

/* D3DCOLORWRITEENABLE 位 → PIPE_MASK 位。D3DCOLORWRITEENABLE 是 ARGB 排列
 * 里的 RGBA 四位，与 PIPE_MASK 的 R/G/B/A 同位序逐位过；定义外的位不进
 * 结果（SetRenderState 校验对定义外的位返回 E_INVALIDARG，这里不重复判）。 */
inline unsigned
ColorWriteMaskToPipe(unsigned mask)
{
   unsigned pipe_mask = 0;
   if (mask & COLORWRITE_RED)
      pipe_mask |= MASK_R;
   if (mask & COLORWRITE_GREEN)
      pipe_mask |= MASK_G;
   if (mask & COLORWRITE_BLUE)
      pipe_mask |= MASK_B;
   if (mask & COLORWRITE_ALPHA)
      pipe_mask |= MASK_A;
   return pipe_mask;
}

/* 混合状态对象描述几个渲染目标。D3D9 最多同时绑 4 个渲染目标
 * （D3DCAPS9.NumSimultaneousRTs，本驱动报 4），混合状态建的时候不知道会绑
 * 几个，所以 4 个都描述：pipe_blend_state.max_rt（"index of max rt"）恒取 3，
 * 与写掩码是否相同无关。panfrost 只给前 max_rt+1 个目标算混合信息，其余目标
 * 的信息是零、按"不写"处理 [参考: src/gallium/drivers/panfrost/pan_cmdstream.c
 * 的 panfrost_create_blend_state，rt_count = max_rt + 1]；max_rt 留 0 时多渲染
 * 目标绘制只写第 0 个目标。四个写掩码不同才开独立混合（各目标用自己的
 * rt[i]），相同时都用 rt[0]。
 *
 * 双源混合例外：只描述第 0 个目标（max_rt 取 0，不开独立混合）。双源混合时
 * 像素着色器的第二个颜色输出是第 0 个目标的第二个混合源，不再是第 1 个目标
 * 的颜色；gallium 的屏也只允许 1 个渲染目标做双源混合 [参考:
 * src/gallium/drivers/panfrost/pan_screen.c 的 max_dual_source_render_targets]。
 * 此时绑着的第 1～3 个目标不写入。 */
static const unsigned BLEND_RT_COUNT = 4u;

inline void
BlendRtLayout(const unsigned color_write[BLEND_RT_COUNT], bool dual_source,
              unsigned *max_rt, bool *independent)
{
   *independent = false;
   if (dual_source) {
      *max_rt = 0u;
      return;
   }
   *max_rt = BLEND_RT_COUNT - 1u;
   const unsigned first = ColorWriteMaskToPipe(color_write[0]);
   for (unsigned i = 1; i < BLEND_RT_COUNT; ++i) {
      if (ColorWriteMaskToPipe(color_write[i]) != first)
         *independent = true;
   }
}

/* ------------------------------------------------------------------ */
/* SetRenderState 的取值判定                                            */
/* ------------------------------------------------------------------ */

/* D3DRENDERSTATETYPE 里由本判定负责的五个状态号 [SDK: shared/d3d9types.h 的
 * D3DRS_ZENABLE、D3DRS_SRCBLEND、D3DRS_DESTBLEND、D3DRS_SRCBLENDALPHA、
 * D3DRS_DESTBLENDALPHA]。 */
static const unsigned RS_ZENABLE = 7;
static const unsigned RS_SRCBLEND = 19;
static const unsigned RS_DESTBLEND = 20;
static const unsigned RS_SRCBLENDALPHA = 207;
static const unsigned RS_DESTBLENDALPHA = 208;

/* D3DZBUFFERTYPE [SDK: shared/d3d9types.h 的 D3DZB_FALSE、D3DZB_TRUE、
 * D3DZB_USEW] */
static const unsigned ZB_FALSE = 0;
static const unsigned ZB_TRUE = 1;
static const unsigned ZB_USEW = 2;

enum RenderStateVerdict
{
   RS_ACCEPT,            /* 收下，按取值工作 */
   RS_ACCEPT_FALLBACK,   /* 收下并存原值，按降级后的行为工作，调用方记一次原因 */
   RS_INVALID,           /* 参数无效，调用方写原因并返回 E_INVALIDARG */
};

/* 状态号与取值 → 处置。只判 ZENABLE 与四个混合因子状态，其余状态号一律
 * RS_ACCEPT（它们的校验在 SetRenderState 各自的分支里）。
 *
 * ZENABLE：FALSE 与 TRUE 收下；USEW 收下并降级为 Z 缓冲——设备不报
 * D3DPRASTERCAPS_WBUFFER，W 缓冲是能力位控制的可选功能，没有它时深度缓冲按 Z
 * 工作；其余取值无效。
 *
 * 混合因子：BOTHSRCALPHA 与 BOTHINVSRCALPHA 同时决定源与目的两个因子，只在
 * SRCBLEND 上有意义（BlendPairExpandBoth），DestBlendCaps 不报这两位，用在其余
 * 三个状态上无效。SDK 定义的
 * 其余取值（含双源的 SRCCOLOR2 族）四个状态都收。枚举外的取值（0、18 以上）
 * 也收下：0 是没设过的状态，建混合状态对象时按 D3D9 缺省替换；其余按 ONE
 * 换算（BlendFactorToPipe）。 */
inline RenderStateVerdict
RenderStateValueCheck(unsigned state, unsigned value)
{
   switch (state) {
   case RS_ZENABLE:
      if (value == ZB_FALSE || value == ZB_TRUE)
         return RS_ACCEPT;
      return value == ZB_USEW ? RS_ACCEPT_FALLBACK : RS_INVALID;
   case RS_DESTBLEND:
   case RS_SRCBLENDALPHA:
   case RS_DESTBLENDALPHA:
      if (value == BLEND_BOTHSRCALPHA || value == BLEND_BOTHINVSRCALPHA)
         return RS_INVALID;
      return RS_ACCEPT;
   case RS_SRCBLEND:
   default:
      return RS_ACCEPT;
   }
}

/* D3D9 把浮点渲染状态（深度偏移、雾参数、点大小）按 DWORD 位型直传。
 * 位型重解释成 float（D3D9Draw.cpp 的 D3D9RenderStateFloat）。 */
inline float
RenderStateFloat(unsigned value)
{
   union {
      unsigned u;
      float f;
   } data;
   data.u = value;
   return data.f;
}

/* D3DRS_DEPTHBIAS 与 D3DRS_SLOPESCALEDEPTHBIAS 的换算。D3D9 的深度偏移是
 * 斜率项加偏移项、偏移项以深度缓冲最小可分辨值为单位的浮点（SDK 头只有
 * 枚举定义 [SDK: shared/d3d9types.h 的 D3DRS_DEPTHBIAS 与
 * D3DRS_SLOPESCALEDEPTHBIAS]，公式是 D3D9 文档的语义）。
 * gallium 的 offset_units/offset_scale 同口径：GL 的 Polygon.OffsetUnits/
 * OffsetFactor 直传进 pipe（st_atom_rasterizer.c），panfrost 对定点深度格式
 * 再乘 2 补最小可分辨值的换算（pan_cmdstream.c）。所以两个状态按
 * DWORD 位型重解释成 float 直传。返回是否非零：深度偏移只对三角形起效，
 * 调用方用它置 offset_tri（offset_line/offset_point 保持 0）。非有限位型
 * （NaN 与无穷）按 0 处理：NaN 经 panfrost 的乘 2 换算仍是 NaN，会原样进
 * TSD 的 depth_units（pan_cmdstream.c）。开发板实测收到过 0xffffffff（NaN
 * 位型），出现在运行时保留槽 DDI 196 的取值（DEPTHBIAS=195 与 WRAP8=198
 * 之间的空档，D3D9State.cpp 单独收下忽略），不是深度偏移；深度偏移本身在
 * 开发板没收到过非零值。 */
inline bool
DepthBiasOffsets(unsigned depthbias, unsigned slopescale,
                 float *out_units, float *out_scale)
{
   float units = RenderStateFloat(depthbias);
   float scale = RenderStateFloat(slopescale);
   if (!isfinite(units))
      units = 0.0f;
   if (!isfinite(scale))
      scale = 0.0f;
   if (out_units)
      *out_units = units;
   if (out_scale)
      *out_scale = scale;
   return units != 0.0f || scale != 0.0f;
}

/* D3DRS_POINTSIZE 与 D3DRS_POINTSIZE_MIN/MAX 的换算（D3D9Draw.cpp 的
 * D3D9PointSize 收编）：DWORD 位型重解释成 float，0 与负数按设备缺省 1.0
 * （建设备时的初值，D3D9Adapter.cpp），MIN/MAX 各自收缩，min>max 时后一个
 * 收缩赢。非有限位型（NaN 与无穷）按缺省或"没设"处理：NaN 会原样进
 * panfrost TSD 的 point_size，与  深度偏移、 mip 偏移的口径一致；开发板没收到
 * 过非有限点大小，未定取值按最安全口径。开发板实收值：探针 -states 的点精灵
 * 相设过 POINTSIZE=64.0f 的位型 （开发板实测） point 相，d3d9probe.c 的位型来源]。 */
inline float
PointSizeToPipe(unsigned point_size, unsigned point_min, unsigned point_max)
{
   float size = RenderStateFloat(point_size);
   if (!isfinite(size) || size <= 0.0f)
      size = 1.0f;

   const float min_size = RenderStateFloat(point_min);
   const float max_size = RenderStateFloat(point_max);
   if (isfinite(min_size) && min_size > 0.0f && size < min_size)
      size = min_size;
   if (isfinite(max_size) && max_size > 0.0f && size > max_size)
      size = max_size;
   return size;
}

/* D3D9 视口（D3DDDIARG_VIEWPORTINFO）与深度范围（D3DDDIARG_ZRANGE）→
 * pipe_viewport_state 的 scale/translate（D3D9BindViewport 的算式收编）。
 * D3D9 的像素中心在整数窗口坐标，gallium 光栅化状态按 half_pixel_center=1
 * 建（D3D9CreateRasterizerState），平移补上这半像素；Y 翻转（D3D9 的 Y 向
 * 下、裁剪空间的 Y 向上）；Z 按 MinZ/MaxZ 缩放。Width/Height 为 0 与 MaxZ
 * 为 0 是"没设过"的形态，按 1 收（避免除零），与原算式一致；MinZ > MaxZ
 * 的取值 pfnSetZRange 校验返回 E_INVALIDARG（D3D9State.cpp），进不来。 */
inline void
ViewportToPipe(unsigned x, unsigned y, unsigned width, unsigned height,
               float min_z, float max_z,
               float out_scale[3], float out_translate[3])
{
   const float half_width = (width ? (float)width : 1.0f) / 2.0f;
   const float half_height = (height ? (float)height : 1.0f) / 2.0f;
   const float z_max = max_z ? max_z : 1.0f;

   out_scale[0] = half_width;
   out_scale[1] = -half_height;
   out_scale[2] = z_max - min_z;
   out_translate[0] = half_width + (float)x + 0.5f;
   out_translate[1] = half_height + (float)y + 0.5f;
   out_translate[2] = min_z;
}

/* D3DCOLOR（0xAARRGGBB）→ pipe_blend_color 的 RGBA 浮点（原
 * D3D9SetBlendColor 的拆位，混进 D3DRS_BLENDFACTOR 与
 * D3DBLEND_(INV)BLENDFACTOR 供值）。D3DSAMP_BORDERCOLOR 也是 D3DCOLOR，
 * D3D9FillSamplerState 的边框色拆位共用本函数。 */
inline void
BlendColorToPipe(unsigned color, float out[4])
{
   out[0] = (float)((color >> 16) & 0xff) / 255.0f;
   out[1] = (float)((color >> 8) & 0xff) / 255.0f;
   out[2] = (float)(color & 0xff) / 255.0f;
   out[3] = (float)((color >> 24) & 0xff) / 255.0f;
}

/* ------------------------------------------------------------------ */
/* 采样状态换算                                                       */
/* ------------------------------------------------------------------ */

/* D3DTEXTUREADDRESS → PIPE_TEX_WRAP_*。BORDER 是边框色寻址：gallium 的
 * CLAMP_TO_BORDER 配 border_color（BlendColorToPipe 拆位）就是 D3D9 语义。
 * MIRRORONCE 是"镜像一次后收边"：gallium 的 MIRROR_CLAMP_TO_EDGE。导入
 * 实现把 MIRRORONCE 退化成 CLAMP_TO_EDGE，是 Venus2（panvk 虚拟后端）没开
 * VK_KHR_sampler_mirror_clamp_to_edge 的迁就；本项目后端是 panfrost，采样器
 * 描述字无条件支持 mirror-clamp（pan_cmdstream.c），D3D10/11 前端同仓也是
 * 真换算（Shader.cpp 的 translate_address_mode），不退化。枚举外回
 * REPEAT。 */
inline unsigned
TextureAddressToPipe(unsigned address)
{
   switch (address) {
   case TEXADDRESS_WRAP: return PIPE_TEX_WRAP_REPEAT;
   case TEXADDRESS_MIRROR: return PIPE_TEX_WRAP_MIRROR_REPEAT;
   case TEXADDRESS_CLAMP: return PIPE_TEX_WRAP_CLAMP_TO_EDGE;
   case TEXADDRESS_BORDER: return PIPE_TEX_WRAP_CLAMP_TO_BORDER;
   case TEXADDRESS_MIRRORONCE: return PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE;
   default: return PIPE_TEX_WRAP_REPEAT;
   }
}

/* D3DTEXTUREFILTERTYPE（MIN/MAGFILTER 半边）→ PIPE_TEX_FILTER_*。各向
 * 异性在 gallium 里是 LINEAR 图像过滤配 max_anisotropy > 1，见
 * SamplerAnisotropyToPipe。枚举外返回 NEAREST（D3D9TextureFilterToPipe
 * 的缺省；PYRAMIDALQUAD/GAUSSIANQUAD 在校验已被拒，走到这里就是缺省）。
 * 原 D3D9Draw.cpp 的 D3D9TextureFilterToPipe 原样收编。 */
inline unsigned
TextureFilterToPipe(unsigned filter)
{
   return (filter == TEXF_LINEAR || filter == TEXF_ANISOTROPIC) ?
      PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST;
}

/* D3DTEXTUREFILTERTYPE（MIPFILTER 半边）→ PIPE_TEX_MIPFILTER_*。
 * D3DTEXF_NONE 是"mip 关闭"，POINT 是最近邻级次切换，LINEAR 是级次线性；
 * 枚举外（含各向异性，mip 半边不合法）返回 NEAREST。原 D3D9Draw.cpp 的
 * D3D9TextureMipFilterToPipe 原样收编。 */
inline unsigned
TextureMipFilterToPipe(unsigned filter)
{
   switch (filter) {
   case TEXF_NONE: return PIPE_TEX_MIPFILTER_NONE;
   case TEXF_LINEAR: return PIPE_TEX_MIPFILTER_LINEAR;
   default: return PIPE_TEX_MIPFILTER_NEAREST;
   }
}

/* D3DSAMP_MAXANISOTROPY 收进 1..16。上限 16 与能力应答一致
 * （D3D9Caps.h 的 ClampMaxAnisotropy / PAN10_MAX_TEXTURE_ANISOTROPY，
 * panfrost v10 屏报 max_texture_anisotropy=16 ）；SetTextureStageState
 * 校验已拒 0 与超 16，这里再把"没设过"的 0 与枚举外的取值收到合法域。
 * 原 D3D9FillSamplerState 的 MIN2(MAX2()) 原样收编。 */
inline unsigned
SamplerAnisotropyToPipe(unsigned requested)
{
   unsigned v = requested < 1u ? 1u : requested;
   return v > 16u ? 16u : v;
}

/* D3DSAMP_MIPMAPLODBIAS 的 DWORD 位型重解释成 float。取 4 取样的私有
 * 标记（FETCH4_MARKER，见上）不是浮点数：按参考实现返回 0 偏移，取 4 取样
 * 的开关另经 Fetch4Requested 进着色器侧。非有限位型（NaN 与无穷）按 0
 * 处理：开发板没收到过非零 mip 偏移，未定取值按最安全口径；NaN 进采样器
 * 描述字与深度偏移进 TSD 是同款风险（panfrost 把 lod_bias 原样写进
 * SAMPLER 描述字，pan_cmdstream.c）。 */
inline float
SamplerLodBias(unsigned value)
{
   if (value == FETCH4_MARKER)
      return 0.0f;
   const float bias = RenderStateFloat(value);
   return isfinite(bias) ? bias : 0.0f;
}

/* Fetch4（一次取样取 2x2 四个纹素的 D3D9 扩展语义）是否被请求：由
 * MIPMAPLODBIAS 槽位上的私有标记表达，供着色器翻译侧的状态键
 * （D3D9TranslatedPsFetch4）。 */
inline bool
SamplerFetch4Requested(unsigned value)
{
   return value == FETCH4_MARKER;
}

/* D3DSAMP_MAXMIPLEVEL 到采样视图的首级。D3D9 语义：最大 mip 级是"所用
 * 最大（最清晰）那一级"的索引，0 表示最大 [SDK: shared/d3d9types.h 的
 * D3DSAMP_MAXMIPLEVEL]，采样只从它往下；mip 过滤关闭时整个采样只取基级
 * （级次 0）。级次超出纹理级数时收到最后一级。D3D9TextureBaseLevel 的判定
 * 在此，纹理级数由调用方从 pipe_resource 取。 */
inline unsigned
SamplerViewFirstLevel(unsigned mip_filter, unsigned max_mip_level,
                      unsigned texture_levels)
{
   unsigned level = mip_filter == TEXF_NONE ? 0u : max_mip_level;
   if (texture_levels && level >= texture_levels)
      level = texture_levels - 1u;
   return level;
}

/* 采样视图的末级，两种情形：mip 三线性开（LINEAR）时到纹理最后一级，
 * 视图从 MAXMIPLEVEL 那级往下走全程；mip 过滤 NONE 只取基级（单级，
 * MAXMIPLEVEL 不参与），POINT 与枚举外维持参考实现的单级视图——设了
 * 非零 MAXMIPLEVEL 停在那一级，没设时回到全程按最近选级。参考实现对一切
 * mip 过滤都按非零 MAXMIPLEVEL 把末级钳到首级，这是简化：SDK 里
 * MAXMIPLEVEL 只是"所用最大贴图那一级"的索引（LOD index of largest map to
 * use，0 是最大）[SDK: shared/d3d9types.h 的 D3DSAMP_MAXMIPLEVEL]，
 * 三线性采样应从该级走到最小一级，钳住末级等于把三线性降成单级；gallium
 * 的视图只有 first/last 一对，把范围给全即可。panfrost 按视图的 first/last
 * 建纹理描述字（cfg.levels = last_level - first_level + 1，pan_texture.c），
 * 多级视图无条件支持，不做钳制。 */
inline unsigned
SamplerViewLastLevel(unsigned mip_filter, unsigned max_mip_level,
                     unsigned first_level, unsigned resource_last_level)
{
   return (mip_filter == TEXF_NONE ||
           (mip_filter != TEXF_LINEAR && max_mip_level)) ?
      first_level : resource_last_level;
}

/* 采样器槽号是不是 SDK 定义的入口：像素 0..15、位移图与顶点纹理
 * 256..260。16..255 是未定义空档，SetTexture/SetTextureStageState 收到时
 * 按元数据保留并记一次原因行（D3D9State.cpp）。 */
inline bool
TextureStageValid(unsigned stage)
{
   return stage < STAGE_PIXEL_SAMPLER_COUNT ||
          (stage >= STAGE_DMAPSAMPLER && stage <= STAGE_VERTEXTEXTURE3);
}

/* 顶点纹理采样器槽号（D3DVERTEXTEXTURESAMPLER0..3）→ 顶点着色器采样器
 * 序号 0..3；D3DDMAPSAMPLER 与空档、越界返回 SAMPLER_INDEX_NONE（本驱动无
 * 细分路径，位移图采样器没有取样对象）。 */
static const unsigned SAMPLER_INDEX_NONE = 0xffffffffu;

inline unsigned
SamplerIndexOfVertexTextureStage(unsigned stage)
{
   return (stage >= STAGE_VERTEXTEXTURE0 && stage <= STAGE_VERTEXTEXTURE3) ?
      stage - STAGE_VERTEXTEXTURE0 : SAMPLER_INDEX_NONE;
}

/* 顶点着色器采样器序号 0..3 → 顶点纹理采样器槽号；越界回
 * SAMPLER_INDEX_NONE。D3D9BindTranslatedTextures 的顶点循环用它换算
 * （原 D3DVERTEXTEXTURESAMPLER0 + i 的内联算式）。 */
inline unsigned
VertexTextureStageOfSamplerIndex(unsigned index)
{
   return index <= STAGE_VERTEXTEXTURE3 - STAGE_VERTEXTEXTURE0 ?
      STAGE_VERTEXTEXTURE0 + index : SAMPLER_INDEX_NONE;
}

/* D3DSAMP_SRGBTEXTURE 的使能判定：BOOL 语义的采样器状态保留调用者的
 * 原始 DWORD，任意非零按 TRUE（原生驱动同口径，SetTextureStageState 校验
 * 不改写取值）。格式有没有 sRGB 视图（util_format_srgb）依赖 gallium，
 * 判定在 D3D9Draw.cpp。 */
inline bool
SamplerSrgbEnable(unsigned value)
{
   return value != 0u;
}

/* ------------------------------------------------------------------ */
/* alpha 测试仿真（D9-SHD-SEM）                                        */
/* ------------------------------------------------------------------ */

/* D3DRS_ALPHATESTENABLE/D3DRS_ALPHAFUNC → nine 翻译信息的
 * alpha_test_emulation（PIPE_FUNC_*）。D3D9 的 alpha 测试在着色器尾段仿真
 * （shader_add_ps_alpha_test_stage 对颜色 alpha 与特殊常量槽 14 的参考值做
 * 比较，失败 KILL_IF）。参考实现把测试函数恒置 ALWAYS（尾段编译为空），
 * 本驱动按设备状态换算：关闭时回
 * ALWAYS：尾段编译为空，等价"永真"。使能时的函数换算走 CompareToPipe：
 * "没设过"的 0 与枚举外的取值返回 ALWAYS（同一缺省口径，与深度模板侧
 * D3D9CreateDepthStencilState 的 alpha_func 一致）。参考值不进本换算：
 * ALPHAREF 经特殊常量槽 14 在每次绘制建常量缓冲时现取
 * （D3D9StoreNinePsConstantSlot），变化不触发重翻。 */
inline unsigned
AlphaTestEmulation(unsigned enable, unsigned func)
{
   return enable ? CompareToPipe(func) : PIPE_FUNC_ALWAYS;
}

/* alpha 测试进像素着色器翻译键的位段：bit0 使能、bit1..3 换算后的
 * PIPE_FUNC_*。键存换算结果而不是原始取值：重翻的触发条件是"仿真函数
 * 变了"，原始取值里映射到同一 PIPE_FUNC 的取值（枚举外一族）不触发。
 * 位段独立于 translated_ps_key 的 UINT：translated_ps_key 的 bit13 起被
 * ps1x 采样器类型占用（D3D9TranslatedPs1xSamplerTypes 每槽 2 位、16 槽
 * 满 32 位），没有空位。 */
inline unsigned
AlphaTestKeyBits(unsigned enable, unsigned func)
{
   const unsigned emulation = AlphaTestEmulation(enable, func);
   return (enable ? 1u : 0u) | (emulation << 1);
}

/* ------------------------------------------------------------------ */
/* 用户裁剪面与点精灵（D9-SHD-SEM）                                    */
/* ------------------------------------------------------------------ */

/* D3DRS_CLIPPLANEENABLE 的低 8 位是 8 个用户裁剪面的使能位，每个位对应
 * SetClipPlane 的一个面号（SDK: shared/d3d9types.h 的 D3DRS_CLIPPLANEENABLE
 * 注释；能力应答的 MaxUserClipPlanes 上限 8）。高位保留，丢弃。掩码有
 * 两个消费处：进光栅化状态键（panfrost 的像素着色器编译只在
 * pipe_rasterizer_state.clip_plane_enable 非零时，把"插值裁剪距离小于 0
 * 就丢弃"注进片元，pan_shader.c 的 build_fs_key 与 nir_lower_clip_fs），
 * 与进顶点着色器翻译键（翻译尾段按它对 oPos 求点积产出 CLIPDIST，
 * D3D9NineShader.c 的 clip_plane_emulation 尾段）。两侧吃同一个掩码，
 * 键相等判定按字节比，掩码一变两边都重建。 */
inline uint8_t
ClipPlaneMaskToPipe(unsigned render_state)
{
   return (uint8_t)(render_state & 0xffu);
}

/* 点精灵的角点纹理坐标：点位置几何着色器把一个点展成四角见方，corner 的
 * bit0 选左右、bit1 选上下，(s,t) = (corner&1, (corner>>1)&1)，v=0 在上边
 * （gallium 的 PIPE_SPRITE_COORD_UPPER_LEFT 约定，panfrost 硬件也是上原点）。
 * corner 取值 0..3（几何着色器的四角展开序号）；更高位不影响结果，与展开
 * 的 x_sign（corner&1）、y_sign（corner&2）同口径。
 * 探针 -states 的 point 相按它验证：点占像素 [96,160) 见方，四象限各取
 * 2x2 纹理的一个纹素 （开发板实测） 相，d3d9probe.c 的期望值侧]。 */
inline void
PointSpriteCornerSt(unsigned corner, float *s, float *t)
{
   *s = (corner & 1u) ? 1.0f : 0.0f;
   *t = (corner & 2u) ? 1.0f : 0.0f;
}

/* ps<3 像素着色器的输入清单。ps_1_x 与 ps_2_x 没有带用途的 DCL 输入表，
 * 翻译器在实际读到 v#（颜色）与 t#（纹理坐标）的位置记下两个掩码。前端自己
 * 生成的 POSITIONT 顶点着色器与大点几何着色器都要按这张清单输出 varying：
 * 漏掉一项，像素着色器读到的就是 0。例如固定功能的"纹理色乘顶点色"读 v0，
 * 顶点着色器不输出 COLOR0 时整个点是黑的。
 * 输出顺序：颜色 0..7、纹理坐标 0..15、雾（include_fog 为真时）；max 不够时
 * 截断，返回写入的项数。雾不在两个掩码里：ps<3 的雾混合由翻译器在尾段按
 * 渲染状态加，要不要传雾由调用方定（几何着色器转发，POSITIONT 顶点着色器
 * 的声明里没有雾元素，不传）。 */
enum PsLegacyInputKind
{
   PS_INPUT_COLOR = 0,
   PS_INPUT_TEXCOORD = 1,
   PS_INPUT_FOG = 2,
};

struct PsLegacyInput
{
   unsigned kind;   /* PsLegacyInputKind */
   unsigned index;  /* 颜色或纹理坐标的序号；雾恒 0 */
};

static const unsigned PS_LEGACY_COLOR_SLOTS = 8u;
static const unsigned PS_LEGACY_TEXCOORD_SLOTS = 16u;
static const unsigned PS_LEGACY_INPUT_MAX =
   PS_LEGACY_COLOR_SLOTS + PS_LEGACY_TEXCOORD_SLOTS + 1u;

inline unsigned
PsLegacyInputList(unsigned color_mask, unsigned texcoord_mask,
                  bool include_fog, PsLegacyInput *out, unsigned max)
{
   unsigned n = 0;
   for (unsigned i = 0; i < PS_LEGACY_COLOR_SLOTS && n < max; ++i) {
      if (color_mask & (1u << i)) {
         out[n].kind = PS_INPUT_COLOR;
         out[n].index = i;
         ++n;
      }
   }
   for (unsigned i = 0; i < PS_LEGACY_TEXCOORD_SLOTS && n < max; ++i) {
      if (texcoord_mask & (1u << i)) {
         out[n].kind = PS_INPUT_TEXCOORD;
         out[n].index = i;
         ++n;
      }
   }
   if (include_fog && n < max) {
      out[n].kind = PS_INPUT_FOG;
      out[n].index = 0;
      ++n;
   }
   return n;
}

/* ------------------------------------------------------------------ */
/* sRGB 写出（D9-SHD-SEM）                                              */
/* ------------------------------------------------------------------ */

/* D3DRS_SRGBWRITEENABLE 的使能判定：BOOL 语义的渲染状态保留调用者的原始
 * DWORD，任意非零按 TRUE（SetRenderState 校验不改写取值），与采样侧
 * SamplerSrgbEnable 同口径。写出方向没有驱动侧的"要不要换算"判定：sRGB
 * 写出经渲染目标的视图格式实现——使能时帧缓冲 cbuf 的格式换成 sRGB 变体，
 * 硬件写回时做线性到 sRGB 的换算；格式有没有 sRGB 变体（util_format_srgb）
 * 依赖 gallium，判定与无变体时的缺省（记一次原因后按线性写）留在
 * D3D9Draw.cpp 的帧缓冲绑定。清除路径不经帧缓冲：清屏颜色由
 * D3D9ColorToPipe 自己换算，与本判定共用同一个状态取值。
 * [SDK: shared/d3d9types.h 的 D3DRS_SRGBWRITEENABLE、um/d3dumddi.h 的
 * D3DDDIRS_SRGBWRITEENABLE] */
inline bool
SrgbWriteEnable(unsigned value)
{
   return value != 0u;
}

/* ------------------------------------------------------------------ */
/* 流频率与常量槽位布局（D9-SHD-CONST）                                 */
/* ------------------------------------------------------------------ */

/* SetStreamSourceFreq 的 Divider 参数把两个标志位与分频数值叠在一个
 * UINT 里 [SDK: shared/d3d9types.h 的 D3DSTREAMSOURCE_INDEXEDDATA 与
 * D3DSTREAMSOURCE_INSTANCEDATA]：
 *   D3DSTREAMSOURCE_INDEXEDDATA (1<<30)：设在本驱动把该值当"要绘制的实例
 *     数"（SDK 注释 Values for SetStreamSourceFreq's Setting parameter；
 *     D3D9 文档的语义：stream 0 设它加实例数，一次 draw 画 N 个实例）；
 *   D3DSTREAMSOURCE_INSTANCEDATA (2<<30)：该流是实例数据，分频数值 N 是
 *     "每个顶点连用 N 个实例"（gallium 的 instance_divisor 同口径）。
 * 两个标志同置、数值 0 都是 SDK 未定义的取值，解码函数给出确定结果，
 * 不产出未定义行为。未在开发板收到过 SetStreamSourceFreq，实收形态
 * 未验证。 */
static const unsigned STREAMSOURCE_INDEXEDDATA = 1u << 30;
static const unsigned STREAMSOURCE_INSTANCEDATA = 2u << 30;

/* Divider 去掉两个标志位后的分频数值（D3D9Draw.cpp 的
 * D3D9StreamSourceFreqValue 收编；数值域在 bit0..29，高两位之外无标志）。 */
inline unsigned
StreamFreqValue(unsigned divider)
{
   return divider & ~(STREAMSOURCE_INDEXEDDATA | STREAMSOURCE_INSTANCEDATA);
}

inline bool
StreamFreqIsIndexedData(unsigned divider)
{
   return (divider & STREAMSOURCE_INDEXEDDATA) != 0u;
}

inline bool
StreamFreqIsInstanced(unsigned divider)
{
   return (divider & STREAMSOURCE_INSTANCEDATA) != 0u;
}

/* 实例流的元素 instance_divisor：gallium 语义"每 N 个实例前进一个顶点"
 * 与 D3D9 INSTANCEDATA 的分频同口径；非实例流返回 0（gallium 的"非实例"）。
 * 数值 0 是 SDK 未定义取值，收 1（等于每实例前进一步，不产出除零）——
 * 原 D3D9StreamInstanceDivisor 的守卫收编。 */
inline unsigned
StreamFreqInstanceDivisor(unsigned divider)
{
   if (!StreamFreqIsInstanced(divider))
      return 0;
   const unsigned value = StreamFreqValue(divider);
   return value ? value : 1u;
}

/* stream 0 的 INDEXEDDATA 值是本次绘制的实例数（D3D9DrawInstanceCount
 * 收编）；没有标志返回 1（普通一次绘制）。数值 0 按 0 传给 gallium：实例数
 * 为 0 的绘制什么也不画，是未定义输入下最安全的确定结果。 */
inline unsigned
StreamFreqInstanceCount(unsigned divider)
{
   if (!StreamFreqIsIndexedData(divider))
      return 1u;
   return StreamFreqValue(divider);
}

/* 绘制 2 号入口的顶点字节偏移只作用 stream 0 的非实例流：
 * D3DDDIARG_DRAWPRIMITIVE2.FirstVertexOffset 是 "Offset in bytes in the
 * stream 0" [SDK: um/d3dumddi.h 的 D3DDDIARG_DRAWPRIMITIVE2]，
 * D3DDDIARG_DRAWINDEXEDPRIMITIVE2.BaseVertexOffset 是 "Stream 0 offset of
 * the vertex which corresponds to index 0" [SDK: um/d3dumddi.h 的
 * D3DDDIARG_DRAWINDEXEDPRIMITIVE2]。套用到其余非实例流时，多流 + 绘制 2
 * 的第二个顶点流会被错误偏移，本判定收窄到 SDK 语义。 */
inline bool
StreamDrawOffsetAppliesTo(unsigned stream, unsigned divider)
{
   return stream == 0u && !StreamFreqIsInstanced(divider);
}

/* nine 的常量槽位布局（D3D9NineShader.h 的 NINE_MAX_CONST_*；
 * 数字在这里写死，D3D9Draw.cpp 用 static_assert 对着真宏核）。浮点槽在前，
 * 其后整数（每槽 4 分量）、布尔（4 位打包一槽），再后特殊槽；特殊槽内容
 * 依赖设备状态，由 D3D9Draw.cpp 的 StoreNine*ConstantSlot 计算，这里只出
 * 区域与区域内序号。槽号超出布局返回 NINE_SLOT_VOID（翻译器的区间不该超
 * 出，超出的槽不写）。 */
static const unsigned NINE_CONST_F_COUNT = 256;        /* VS 浮点槽 */
static const unsigned NINE_CONST_F_PS_COUNT = 224;     /* PS 浮点槽 */
static const unsigned NINE_CONST_I_COUNT = 16;         /* 整数槽（循环计数） */
static const unsigned NINE_CONST_B_COUNT = 16;         /* 布尔位，4 位一槽 */
static const unsigned NINE_CONST_VS_SPE_COUNT = 11;    /* 裁剪面 0..7、
                                                          点大小 8、视口 9/10 */
static const unsigned NINE_CONST_PS_SPE_COUNT = 15;    /* 凹凸矩阵 0..11、
                                                          雾色 12、雾参数 13、
                                                          alpha 参考 14 */

enum NineConstSlotRegion
{
   NINE_SLOT_FLOAT = 0,
   NINE_SLOT_INT,
   NINE_SLOT_BOOL,
   NINE_SLOT_SPECIAL,
   NINE_SLOT_VOID
};

struct NineConstSlot
{
   enum NineConstSlotRegion region;
   unsigned index;   /* 浮点槽号 / 整数寄存器 / 布尔寄存器（4 位组序号）/
                        特殊槽序号；VOID 时为 0 */
};

inline struct NineConstSlot
NineConstSlotDecode(unsigned slot, unsigned float_count,
                    unsigned special_offset, unsigned special_count)
{
   struct NineConstSlot decoded;
   const unsigned after_float = float_count;
   const unsigned after_int = after_float + NINE_CONST_I_COUNT;
   const unsigned after_bool = after_int + NINE_CONST_B_COUNT / 4u;

   if (slot < after_float) {
      decoded.region = NINE_SLOT_FLOAT;
      decoded.index = slot;
   } else if (slot < after_int) {
      decoded.region = NINE_SLOT_INT;
      decoded.index = slot - after_float;
   } else if (slot < after_bool) {
      decoded.region = NINE_SLOT_BOOL;
      decoded.index = slot - after_int;
   } else if (slot < special_offset + special_count) {
      decoded.region = NINE_SLOT_SPECIAL;
      decoded.index = slot - special_offset;
   } else {
      decoded.region = NINE_SLOT_VOID;
      decoded.index = 0;
   }
   return decoded;
}

/* VS 布局：F 256 + I 16 + B 16（4 槽）+ SPE 11。 */
inline struct NineConstSlot
NineVsSlotDecode(unsigned slot)
{
   return NineConstSlotDecode(slot, NINE_CONST_F_COUNT,
                              NINE_CONST_F_COUNT + NINE_CONST_I_COUNT +
                                 NINE_CONST_B_COUNT / 4u,
                              NINE_CONST_VS_SPE_COUNT);
}

/* PS 布局：F 224 + I 16 + B 16（4 槽）+ SPE 15。 */
inline struct NineConstSlot
NinePsSlotDecode(unsigned slot)
{
   return NineConstSlotDecode(slot, NINE_CONST_F_PS_COUNT,
                              NINE_CONST_F_PS_COUNT + NINE_CONST_I_COUNT +
                                 NINE_CONST_B_COUNT / 4u,
                              NINE_CONST_PS_SPE_COUNT);
}

/* ------------------------------------------------------------------ */
/* 状态对象缓存键                                                     */
/* ------------------------------------------------------------------ */
/* 混合、光栅化、深度模板三个 gallium 状态对象每次绘制都要用。缓存键让
 * "状态没变"的绘制直接复用上一次的对象，不必每笔重建再删除。字段集合与
 * D3D9Draw.cpp 建构函数消费的设备状态一一对应：建构函数只吃键（读不到
 * 设备），键少收一个消费中的状态编译不过，多收只是多比一次。字段是原始
 * SDK 取值，解释（缺省替换、位型重解释）留在建构函数里。 */

/* 混合状态对象的键：D3DRS_ALPHABLENDENABLE、SRCBLEND、DESTBLEND、BLENDOP、
 * SEPARATEALPHABLENDENABLE、SRCBLENDALPHA、DESTBLENDALPHA、BLENDOPALPHA 与
 * D3DRS_COLORWRITEENABLE..3。 */
struct BlendKey
{
   unsigned alpha_blend_enable;
   unsigned src_blend;
   unsigned dest_blend;
   unsigned blend_op;
   unsigned separate_alpha;
   unsigned src_blend_alpha;
   unsigned dest_blend_alpha;
   unsigned blend_op_alpha;
   unsigned color_write[4];   /* D3DRS_COLORWRITEENABLE..ENABLE3 */
};

/* 光栅化状态对象的键：D3DRS_SHADEMODE、SCISSORTESTENABLE、LASTPIXEL、
 * CULLMODE、FILLMODE、DEPTHBIAS、SLOPESCALEDEPTHBIAS、POINTSIZE、
 * POINTSIZE_MIN、POINTSIZE_MAX、POINTSPRITEENABLE、CLIPPLANEENABLE
 * （掩码经 ClipPlaneMaskToPipe 收进键；不进键时 panfrost 的片元 discard
 * 不生效），加两个绘制期参数——
 * POSITIONT 声明把深度收进深度钳制（depth_clamp），点经几何着色器展开时
 * point_quad_rasterization/sprite_coord_enable 不设。 */
struct RasterizerKey
{
   unsigned shade_mode;
   unsigned scissor_test_enable;
   unsigned last_pixel;
   unsigned cull_mode;
   unsigned fill_mode;
   unsigned depth_bias;
   unsigned slope_scale_depth_bias;
   unsigned point_size;
   unsigned point_size_min;
   unsigned point_size_max;
   unsigned point_sprite_enable;
   unsigned clip_plane_enable;
   unsigned position_t_depth_clamp;
   unsigned point_position_gs;
};

/* 深度模板状态对象的键：设备是否绑了深度模板面（深度与模板的使能都以它为
 * 前提）加 D3DDDIRS_ZENABLE、ZWRITEENABLE、ZFUNC，D3DRS_ALPHATESTENABLE、
 * ALPHAFUNC、ALPHAREF，D3DRS_STENCILENABLE、STENCILFUNC、STENCILFAIL、
 * STENCILZFAIL、STENCILPASS、STENCILMASK、STENCILWRITEMASK、
 * TWOSIDEDSTENCILMODE、CCW_STENCILFUNC、CCW_STENCILFAIL、CCW_STENCILZFAIL、
 * CCW_STENCILPASS。 */
struct DepthStencilKey
{
   unsigned has_depth_stencil;
   unsigned z_enable;
   unsigned z_write_enable;
   unsigned z_func;
   unsigned alpha_test_enable;
   unsigned alpha_func;
   unsigned alpha_ref;
   unsigned stencil_enable;
   unsigned stencil_func;
   unsigned stencil_fail;
   unsigned stencil_zfail;
   unsigned stencil_pass;
   unsigned stencil_mask;
   unsigned stencil_writemask;
   unsigned twosided;
   unsigned ccw_stencil_func;
   unsigned ccw_stencil_fail;
   unsigned ccw_stencil_zfail;
   unsigned ccw_stencil_pass;
};

/* 键相等判定：字段全是 unsigned（无填充字节），按字节比。 */
template <typename T>
inline bool
StateKeySame(const T *a, const T *b)
{
   return memcmp(a, b, sizeof(T)) == 0;
}

/* ------------------------------------------------------------------ */
/* 顶点着色器的翻译键与变体槽                                           */
/* ------------------------------------------------------------------ */

/* 翻译键的位段：位 0 雾、位 1 强制 POSITIONT（当前顶点声明里有 POSITIONT）、
 * 位 2 起 8 位用户裁剪面掩码。三段都改变 nine 翻出的 TGSI，所以进键。 */
static const unsigned VS_KEY_FOG = 1u;
static const unsigned VS_KEY_POSITION_T = 1u << 1;
static const unsigned VS_KEY_CLIP_PLANE_SHIFT = 2;
static const unsigned VS_KEY_CLIP_PLANE_BITS = 8;

/* 一个着色器对象能同时留住的变体数。实发只有两种（POSITIONT 的全屏后勤
 * 绘制与 POSITION 的场景网格），留四个给"雾 + 裁剪面"的组合留余量。 */
static const unsigned VS_KEY_SLOTS = 4;

/* 空槽的键值。0 与 2 都是合法键（开发板实测这两种交替出现），所以空槽不能
 * 用 0 表示。 */
static const unsigned VS_KEY_EMPTY = 0xFFFFFFFFu;

inline unsigned
VertexShaderTranslateKey(bool fog_enable, bool position_t,
                         unsigned clip_plane_mask)
{
   return (fog_enable ? VS_KEY_FOG : 0u) |
          (position_t ? VS_KEY_POSITION_T : 0u) |
          ((clip_plane_mask &
            ((1u << VS_KEY_CLIP_PLANE_BITS) - 1u)) << VS_KEY_CLIP_PLANE_SHIFT);
}

/* 选变体槽：命中把 *hit 置真并返回该槽；未命中返回要腾出的槽——先找空槽，
 * 都占满时按 *recycle 轮转，覆盖最旧的一槽并推进轮转位置。
 *
 * 背景：同一个顶点着色器会按顶点声明在两种键之间来回用（一帧里 11 次），
 * 只留一个槽时每次切换都要删掉再新建 CSO，panfrost 会连带重编整份顶点着
 * 色器与它的软件变体，帧率掉到每秒 2 帧级。 */
inline unsigned
VertexShaderVariantSlot(const unsigned *keys, unsigned slots, unsigned key,
                        unsigned *recycle, bool *hit)
{
   *hit = false;
   for (unsigned i = 0; i < slots; ++i) {
      if (keys[i] == key) {
         *hit = true;
         return i;
      }
   }

   for (unsigned i = 0; i < slots; ++i) {
      if (keys[i] == VS_KEY_EMPTY)
         return i;
   }

   const unsigned slot = (*recycle) % slots;
   *recycle = (*recycle + 1) % slots;
   return slot;
}

/* ------------------------------------------------------------------ */
/* POSITIONT 辅助顶点着色器的缓存键与槽                                 */
/* ------------------------------------------------------------------ */

/* 前端为已变换顶点生成的顶点着色器（D3D9Draw.cpp 的
 * D3D9CreatePositionTPsInputFixedFunctionVs 与
 * D3D9CreatePositionTDiffuseFixedFunctionVs）只取决于下面这些取值：视口与深度
 * 范围进位置换算，输入用途表决定输出哪些 varying，雾与 COLOR0 是否在声明里
 * 决定尾段。同一组取值翻出的 TGSI 相同，可以共用一份 CSO。
 *
 * 开发板实测（x64 HDRLighting）：每帧约 23 笔全屏后勤绘制走 DrawPrimitive2
 * （运行时已变换顶点），每笔都按当前声明与像素着色器输入重新生成一份顶点
 * 着色器、画完即删，panfrost 每建一次 CSO 就编主变体与软件变体两份程序，
 * 合计约 7.7 ms；这是换帧缓冲那一次绘制的主要开销。 */
static const unsigned POSITION_T_VS_MAX_INPUTS = 32;
/* 开发板实测的键集合：稳态一帧的视口有 640x480、160x120、64x64、16x16、4x4、
 * 1x1、162x122、82x62、80x60 九种，160x120 的 11 笔后勤绘制又按像素着色器
 * 的输入表分成几组；留 32 槽，一帧的全部键都能同时留住。 */
static const unsigned POSITION_T_VS_KEY_SLOTS = 32;

/* 键的字段全是定宽整数；浮点按位型收，避免 -0.0 与 NaN 的比较口径问题。
 * 空槽用 num_inputs == 0 表示：生成的着色器至少有一个 POSITIONT 输入。 */
struct PositionTVsKey
{
   uint32_t viewport[4];   /* Viewport.X/Y/Width/Height 的位型 */
   uint32_t zrange[2];     /* ZRange.MinZ/MaxZ 的位型 */
   uint16_t inputs[POSITION_T_VS_MAX_INPUTS];
   uint8_t num_inputs;
   uint8_t outputs_fog;
   uint8_t color0_in_decl;
   uint8_t diffuse;
   /* 像素着色器的 GENERIC 换槽表（D3D9Varying.h）：输出按它取槽 */
   struct d3d9_varying_map varying_map;
};

inline void
PositionTVsKeySetVaryingMap(PositionTVsKey *key,
                            const struct d3d9_varying_map *map)
{
   if (map)
      memcpy(&key->varying_map, map, sizeof(key->varying_map));
   else
      d3d9_varying_map_init(&key->varying_map);
}

inline void
PositionTVsKeyInit(PositionTVsKey *key)
{
   memset(key, 0, sizeof(*key));
}

inline void
PositionTVsKeySetViewport(PositionTVsKey *key, float x, float y, float width,
                          float height)
{
   memcpy(&key->viewport[0], &x, sizeof(float));
   memcpy(&key->viewport[1], &y, sizeof(float));
   memcpy(&key->viewport[2], &width, sizeof(float));
   memcpy(&key->viewport[3], &height, sizeof(float));
}

inline void
PositionTVsKeySetZRange(PositionTVsKey *key, float min_z, float max_z)
{
   memcpy(&key->zrange[0], &min_z, sizeof(float));
   memcpy(&key->zrange[1], &max_z, sizeof(float));
}

inline void
PositionTVsKeySetInputs(PositionTVsKey *key, const uint16_t *inputs,
                        unsigned count)
{
   if (count > POSITION_T_VS_MAX_INPUTS)
      count = POSITION_T_VS_MAX_INPUTS;
   memcpy(key->inputs, inputs, count * sizeof(key->inputs[0]));
   key->num_inputs = (uint8_t)count;
}

inline void
PositionTVsKeySetFlags(PositionTVsKey *key, bool outputs_fog,
                       bool color0_in_decl, bool diffuse)
{
   key->outputs_fog = outputs_fog ? 1 : 0;
   key->color0_in_decl = color0_in_decl ? 1 : 0;
   key->diffuse = diffuse ? 1 : 0;
}

inline bool
PositionTVsKeySame(const PositionTVsKey *a, const PositionTVsKey *b)
{
   return memcmp(a, b, sizeof(*a)) == 0;
}

inline bool
PositionTVsKeyIsEmpty(const PositionTVsKey *key)
{
   return key->num_inputs == 0;
}

/* 选槽：命中返回该槽；未命中先找空槽，都占满时按 *recycle 轮转覆盖最旧的
 * 一槽并推进轮转位置。与 VertexShaderVariantSlot 同一口径。 */
inline unsigned
PositionTVsVariantSlot(const PositionTVsKey *keys, unsigned slots,
                       const PositionTVsKey *key, unsigned *recycle, bool *hit)
{
   *hit = false;
   for (unsigned i = 0; i < slots; ++i) {
      if (PositionTVsKeySame(&keys[i], key)) {
         *hit = true;
         return i;
      }
   }

   for (unsigned i = 0; i < slots; ++i) {
      if (PositionTVsKeyIsEmpty(&keys[i]))
         return i;
   }

   const unsigned slot = (*recycle) % slots;
   *recycle = (*recycle + 1) % slots;
   return slot;
}

/* 键的 32 位哈希（FNV-1a），只用于日志里把一整组取值压成一个可对账的数。 */
inline uint32_t
PositionTVsKeyHash(const PositionTVsKey *key)
{
   const uint8_t *bytes = (const uint8_t *)key;
   uint32_t hash = 2166136261u;

   for (size_t i = 0; i < sizeof(*key); ++i) {
      hash ^= bytes[i];
      hash *= 16777619u;
   }

   return hash;
}

/* ------------------------------------------------------------------ */
/* 像素着色器的翻译键与变体槽                                           */
/* ------------------------------------------------------------------ */

/* 像素着色器没有顶点着色器那样的四段翻译键，键由绘制前比较的七组字段组成：
 * 主键（雾、投影、着色、ps1x 采样类型）、alpha 测试位段、采样类型覆盖与掩码、
 * fetch4 的三个位段。开发板实测（x64 HDRLighting）同一个场景像素着色器按
 * alpha 测试开关在两种键之间每帧切换一次，没有变体槽时每次切换都要重翻、
 * 删建 CSO。 */
struct PixelShaderTranslateKey
{
   unsigned main;
   unsigned alpha;
   uint64_t sampler_type_overrides;
   uint16_t sampler_type_override_mask;
   uint16_t fetch4;
   uint16_t fetch4_ati1;
   uint16_t fetch4_projected_fallback;
   uint8_t occupied;   /* 0 = 空槽；主键 0 是合法键 */
};

static const unsigned PS_KEY_SLOTS = 4;

inline void
PixelShaderTranslateKeyInit(PixelShaderTranslateKey *key)
{
   memset(key, 0, sizeof(*key));
}

inline PixelShaderTranslateKey
PixelShaderTranslateKeyBuild(unsigned main, unsigned alpha,
                             uint64_t sampler_type_overrides,
                             uint16_t sampler_type_override_mask,
                             uint16_t fetch4, uint16_t fetch4_ati1,
                             uint16_t fetch4_projected_fallback)
{
   PixelShaderTranslateKey key;
   PixelShaderTranslateKeyInit(&key);
   key.main = main;
   key.alpha = alpha;
   key.sampler_type_overrides = sampler_type_overrides;
   key.sampler_type_override_mask = sampler_type_override_mask;
   key.fetch4 = fetch4;
   key.fetch4_ati1 = fetch4_ati1;
   key.fetch4_projected_fallback = fetch4_projected_fallback;
   key.occupied = 1;
   return key;
}

inline bool
PixelShaderTranslateKeySame(const PixelShaderTranslateKey *a,
                            const PixelShaderTranslateKey *b)
{
   return memcmp(a, b, sizeof(*a)) == 0;
}

inline bool
PixelShaderTranslateKeyIsEmpty(const PixelShaderTranslateKey *key)
{
   return key->occupied == 0;
}

/* 选槽：与 VertexShaderVariantSlot 同一口径。 */
inline unsigned
PixelShaderVariantSlot(const PixelShaderTranslateKey *keys, unsigned slots,
                       const PixelShaderTranslateKey *key, unsigned *recycle,
                       bool *hit)
{
   *hit = false;
   for (unsigned i = 0; i < slots; ++i) {
      if (PixelShaderTranslateKeySame(&keys[i], key)) {
         *hit = true;
         return i;
      }
   }

   for (unsigned i = 0; i < slots; ++i) {
      if (PixelShaderTranslateKeyIsEmpty(&keys[i]))
         return i;
   }

   const unsigned slot = (*recycle) % slots;
   *recycle = (*recycle + 1) % slots;
   return slot;
}

} /* namespace d3d10umd_d9state */

#endif /* D3D10UMD_D3D9_STATE_CONVERT_H */
