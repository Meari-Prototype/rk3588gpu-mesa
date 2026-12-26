/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9StateConvert_test.cpp --
 *    D3D9StateConvert.h 纯换算的 PC 单测——渲染状态取值到
 *    gallium 取值的逐枚举换算。三十六组输入：
 *      1. D3DBLEND 1～17 全取值过 BlendFactorToPipe；BOTHSRCALPHA 族由
 *         BlendPairExpandBoth 展开成一对（D3D9 的组合因子，gallium 无单一
 *         对应）；枚举外的取值回 ONE。SRCBLEND/DESTBLEND/BLENDOP 按 D3D9
 *         缺省值（ONE/ZERO/ADD）的组合传入一遍 [SDK: shared/d3d9types.h 的
 *         D3DBLEND、D3DBLENDOP 与 D3DRS 缺省注释]。
 *      2. D3DBLENDOP 1～5 全取值；枚举外回 ADD。
 *      3. D3DCMPFUNC 1～8 全取值；枚举外回 ALWAYS。调用方对"没设过"的 0
 *         先按 D3D9 缺省替换（ZFUNC→LESSEQUAL、ALPHAFUNC/STENCILFUNC→
 *         ALWAYS）再换算，这里一并核。
 *      4. D3DSTENCILOP 1～8 全取值；枚举外回 KEEP。INCRSAT/DECRSAT 是饱和
 *         增减、INCR/DECR 是回绕增减，两组不能对调。
 *      5. D3DCULL 1～3 全取值（CW→FRONT、CCW→BACK，front_ccw=0 下 FRONT 是
 *         顺时针面）；D3DFILLMODE 1～3 全取值；D3DSHADEMODE 只有 FLAT 平。
 *      6. D3DCOLORWRITEENABLE 四位全组合（0～15）逐位过 PIPE_MASK，定义外
 *         的位不进结果（SetRenderState 对定义外的位回 E_INVALIDARG）。
 *      7. D3DRS_BLENDFACTOR 的 D3DCOLOR 拆位进 pipe_blend_color（ARGB 排列）。
 *      8. 浮点状态位型重解释：已知位型逐个核；开发板日志里出现过的 0xffffffff
 *         （NaN 位型，运行时保留槽 DDI 196 的取值，不是深度偏移）按原样输入
。
 *      9. 深度偏移：零与零不动 offset（offset_tri 不置位），单项非零置位，
 *         单位直传；非有限位型（NaN 与无穷）按 0 忽略，与旧代码对该状态的
 *         整体忽略一致；开发板还没收到过非零深度偏移，未定取值形态按第 8 组传入。
 *      开发板日志另外记过 D3DDDIRS_PATCHSEGMENTS(164)=0x00000000（运行时发的
 *      实收值），它走 tessellation 忽略路径，不进换算，记在
 *      rk3588gpu-win/docs/d3d9/device/state/README.md 的未转表里。
 *
 *    采样状态（D3DSAMP 的采样半边）的十～十七组：
 *      10. D3DTEXTUREADDRESS 1～5 全取值过 TextureAddressToPipe（BORDER 是
 *          真边框寻址，MIRRORONCE 是真 mirror-clamp，不再退化）；枚举外回
 *          REPEAT。开发板实收值：探针 -tex 的 tx_state 相在开发板设过
 *          ADDRESSU/V=D3DTADDRESS_WRAP(1)（SetSamplerState 回 0）。
 *      11. D3DTEXTUREFILTERTYPE 全取值（NONE/POINT/LINEAR/ANISOTROPIC/
 *          PYRAMIDALQUAD/GAUSSIANQUAD 加未定义的 4、5）分别过图像过滤
 *          （TextureFilterToPipe）与 mip 过滤（TextureMipFilterToPipe）两个
 *          换算；PYRAMIDALQUAD/GAUSSIANQUAD 校验已拒，这里只核缺省去向。
 *          开发板实收值：同上探针相设过 MIN/MAGFILTER=D3DTEXF_POINT(1)。
 *      12. D3DSAMP_MAXANISOTROPY 收进 1..16（0→1、超 16→16，与能力应答
 *          MaxAnisotropy=16 一致 [SDK: D3D9Caps.h 的 ClampMaxAnisotropy]）；
 *          开发板没收到过该状态，按 SDK 逐值输入。
 *      13. D3DSAMP_MIPMAPLODBIAS 位型重解释（0、±1.0、0.1 的位型）；取 4
 *          取样的私有标记 FourCC 'GET4' 按参考实现回 0 偏移、Fetch4Requested
 *          为真；非有限位型（NaN 0xffffffff、±无穷）按 0；开发板没收到过非零
 *          mip 偏移。
 *      14. D3DSAMP_MAXMIPLEVEL 到采样视图级次：mip 三线性开（LINEAR）时
 *          视图从 MAXMIPLEVEL 那级到纹理最后一级（0 取全部级次，设 2 从
 *          第 2 级往下，SDK 语义不钳末级）；mip 过滤 NONE/POINT 维持单级
 *          视图；超界收到最后一级；枚举外（0xffffffff）的 mip 过滤与
 *          MAXMIPLEVEL 输入确定输出。
 *      15. 采样器槽号（D3DDMAPSAMPLER 一族）[SDK: shared/d3d9types.h 的
 *          D3DDMAPSAMPLER 与 D3DVERTEXTEXTURESAMPLER0]：
 *          0..15 与 256..260 有效、16..255 空档与越界无效；顶点纹理采样器
 *          257..260 与顶点采样器序号 0..3 双向换算，DMAP 与空档回
 *          SAMPLER_INDEX_NONE；开发板没收到过空档槽号（探针只用 0）。
 *      16. D3DSAMP_SRGBTEXTURE 使能：任意非零按 TRUE（BOOL 语义保留原始
 *          DWORD）；开发板没收到过该状态（-states 的 srgb 相是
 *          SRGBWRITEENABLE）。
 *      17. D3DSAMP_BORDERCOLOR 的 D3DCOLOR 拆位（与 D3DRS_BLENDFACTOR 共用
 *          BlendColorToPipe）：0 是透明黑（设备缺省），开发板没收到过非零
 *          边框色。
 *
 *    十八～二十一组：
 *      18. 视口与深度范围（ViewportToPipe）：开发板 -states 相的 256x256 呈现
 *          目标（视口由运行时按渲染目标全幅下发，读回坐标到 165 在窗口内）
 *          没设过的形态（Width/Height/MaxZ 为 0 按 1 收）、Y 翻转、半像素
 *          平移、Z 按 MinZ/MaxZ 缩放。MinZ > MaxZ 由 pfnSetZRange 校验拒绝，
 *          进不了换算（D3D9State.cpp）。
 *      19. 点大小（PointSizeToPipe）：开发板点精灵相实收 POINTSIZE=64.0f 位型
 point 相，d3d9probe.c]；0 与负数按缺省
 *          1.0，MIN 收缩、MAX 收缩、min>max 后一个赢；非有限位型（NaN
 *          0xffffffff、±无穷）按缺省或"没设"处理。
 *      20. 缓存键相等（StateKeySame）：BlendKey 12 个字（含 color_write[4]）、
 *          RasterizerKey 13 个字、DepthStencilKey 19 个字逐字翻转各核一次
 *          不等；枚举外取值（0xffffffff、FORCE_DWORD）进键确定输出。
 *      21. 开发板 -states alpha 相实收值填进 DepthStencilKey（ALPHATESTENABLE=1、
 *          ALPHAFUNC=D3DCMP_GREATEREQUAL(7)、ALPHAREF=128） 相，d3d9probe.c]：同相两帧键相等（缓存命中），
 *          任一实收字段变键变（缓存重建）。
 *
 *    二十二组（alpha 测试仿真，D9-SHD-SEM）：
 *      22. AlphaTestEmulation（D3DRS_ALPHATESTENABLE/ALPHAFUNC → nine 的
 *          alpha_test_emulation）：关闭一律 ALWAYS（尾段编译为空）；使能时
 *          D3DCMPFUNC 1～8 逐值过 CompareToPipe，枚举外（0 没设过、9、
 *          FORCE_DWORD、0xffffffff）回 ALWAYS。AlphaTestKeyBits 位段：bit0
 *          使能、bit1..3 函数，使能时逐函数取值互异（函数变化必须触发重翻），
 *          枚举外与 ALWAYS 同键（不触发多余重翻）。开发板实收值：探针 -states
 *          的 alpha 相设过 ALPHATESTENABLE=1、ALPHAFUNC=D3DCMP_GREATEREQUAL(7)、
 *          ALPHAREF=128  alpha 相，d3d9probe.c；GREATEREQUAL=7、
 *          ALWAYS=8，SDK: shared/d3d9types.h 的 D3DCMPFUNC]；参考值不进键
 *          （槽 14 逐绘制现取）。
 *
 *    二十三、二十四组（D9-SHD-SEM）：
 *      23. ClipPlaneMaskToPipe：D3DRS_CLIPPLANEENABLE 低 8 位逐位透传
 *          （0～255 全查），高位丢弃；掩码进光栅化键，任一位变键变。
 *      24. PointSpriteCornerSt：四角逐点（bit0 左右、bit1 上下，v=0 在上边）
 *          加高位不影响；开发板实收解码——-states point 相修前像素着色器的
 *          diffuse 输入收到精灵坐标，got 恰为 纹素色×(u,v,0)，把四点原文
 *          按原样复核（0.25*255=63.75→64=0x40、0.75*255=191.25→191=0xbf）
 相原文；读点精灵坐标按点占像素 [96,160) 推得，
 *          d3d9probe.c、]。
 *
 *    二十五组（D9-SHD-SEM）：
 *      25. SrgbWriteEnable（D3DRS_SRGBWRITEENABLE 的使能判定）：任意非零按
 *          TRUE（BOOL 语义保留原始 DWORD），与采样侧 SamplerSrgbEnable 同
 *          口径；写出方向的格式选择（util_format_srgb）依赖 gallium，留在
 *          D3D9Draw.cpp 的帧缓冲绑定，这里只核使能判定。开发板实收值：探针
 *          -states 的 srgb 相设 SRGBWRITEENABLE=1，线性绿 64/255 按规范
 *          曲线写回 sRGB 137，读回吻合（st_read[3] match=yes）
 srgb 相，d3d9probe.c 的下发侧]。
 *
 *    二十六～二十八组（D9-SHD-CONST）：
 *      26. 流频率解码：SetStreamSourceFreq 的原始 Divider 按两个标志位拆
 *          （INDEXEDDATA=1<<30、INSTANCEDATA=2<<30，SDK: shared/
 *          d3d9types.h 的 D3DSTREAMSOURCE_INDEXEDDATA 与
 *          D3DSTREAMSOURCE_INSTANCEDATA）——分频数值去标志（StreamFreqValue）、
 *          实例流步进分频（StreamFreqInstanceDivisor，无标志 0、数值 0 收
 *          1）、stream 0 的 INDEXEDDATA 值当实例数（StreamFreqInstanceCount，
 *          无标志 1、数值 0 按 0 不画）。SDK 合法形态（无标志、单标志加
 *          数值）、未定义形态（数值 0 带标志、两标志同置、0xffffffff、
 *          哨兵形态 0x7fffffff，Divider 无 FORCE_DWORD 一类的枚举哨兵
 *          定义，取的是数值域上界与全 1 形态）逐值输入并核确定结果。
 *      27. nine 常量槽位布局解码（NineVs/NinePsSlotDecode）：浮点/整数/
 *          布尔（4 位一槽）/特殊槽四个区域的边界槽逐值，布局外回 VOID；
 *          布局数字与 D3D9NineShader.h 的 NINE_MAX_CONST_* 靠 D3D9Draw.cpp
 *          的 static_assert 对齐。
 *      28. 绘制 2 号入口顶点偏移的适用流（StreamDrawOffsetAppliesTo）：
 *          FirstVertexOffset/BaseVertexOffset 按 SDK 注释只作用 stream 0
 *          的非实例流（[SDK: um/d3dumddi.h 的 D3DDDIARG_DRAWPRIMITIVE2 与
 *          D3DDDIARG_DRAWINDEXEDPRIMITIVE2]），逐流号 × 逐 Divider
 *          形态核判定。
 *      未在开发板上收到过 SetStreamSourceFreq 与 DrawPrimitive2/
 *      DrawIndexedPrimitive2，三组全部按 SDK 逐值输入，实收形态未验证。
 *
 *    点精灵与 POSITIONT 顶点着色器的输入：
 *      29. PsLegacyInputList：ps<3 像素着色器按颜色、纹理坐标掩码列输入，
 *          开发板实测的掩码（color 0x01、texcoord 0x0001）按原样输入；开雾
 *          多一项雾、只读常量的着色器为空、掩码高位不进清单、容量不够截断。
 *
 *    多渲染目标的混合描述：
 *      30. BlendRtLayout：不是双源混合时 max_rt 取 3（4 个渲染目标都描述），
 *          开发板 mrt 相的四个写掩码 0x0F 按原样输入；任一目标掩码不同才开
 *          独立混合，定义外的位不算不同。
 *
 *    顶点着色器的翻译键与变体槽：
 *      31. VertexShaderTranslateKey / VertexShaderVariantSlot：雾、POSITIONT、
 *          裁剪面三段按位段核（裁剪面超出的位不进键）；开发板一帧 22 次
 *          交替翻译（position_t 1/0）按原样输入，两个槽后全部命中；四个槽
 *          占满后按轮转覆盖最旧的一槽、命中不推进轮转位置。
 *
 *    POSITIONT 辅助顶点着色器的缓存键与槽：
 *      32. PositionTVsKey 一族：视口、深度范围、输入表、雾与 COLOR0 标志
 *          逐字段核相等与哈希；开发板实测的视口（640x480、160x120、82x62
 *          等九种）与深度范围 0..1 按原样输入；命中、未命中、空槽与四个槽
 *          占满后的轮转各走一遍；一帧十种键在 32 槽里第二遍全部命中。
 *
 *    像素着色器的翻译键与变体槽：
 *      33. PixelShaderTranslateKey 一族：主键、alpha 键、采样类型覆盖与掩码、
 *          fetch4 三个位段逐字段核相等；开发板实测的缺省键、alpha 测试
 *          开关两种键与后勤绘制的三组采样覆盖按原样输入；命中、未命中、
 *          空槽与四个槽占满后的轮转各走一遍；一帧两种键第二遍全部命中。
 *
 *    SetRenderState 的取值判定与双源混合：
 *      34. RenderStateValueCheck：ZENABLE 取 0、1、2、3、0x7FFFFFFF、
 *          0xFFFFFFFF；四个混合因子状态各取 D3DBLEND 的 0～17、18、0x7FFFFFFF
 *          [SDK: shared/d3d9types.h 的 D3DZBUFFERTYPE 与 D3DBLEND]。开发板
 *          实测的状态与取值按原样输入，处置与加这项判定之前相同（收下）：
 *          PATCHSEGMENTS(164)=0x00000000、保留槽 196 与 197=0xffffffff、
 *          ALPHATESTENABLE=1、ALPHAFUNC=7、ALPHAREF=128。WRAP0～15 的状态号
 *          不归本判定（掩码换算在 D3D9Wrap.h），各取 0、1、2、4、8、0xF、
 *          0x10、0xFFFFFFFF 都是收下。
 *      35. 双源混合：SRCCOLOR2、INVSRCCOLOR2 换成 SRC1_COLOR、INV_SRC1_COLOR；
 *          BlendResolveFactors 的缺省替换、BOTHSRCALPHA 族展开与 alpha 因子
 *          跟随；BlendUsesDualSource 只在混合开着且生效因子里有双源取值时
 *          为真；双源时 BlendRtLayout 的 max_rt 取 0、不开独立混合，与四个
 *          写掩码的组合无关。探针 -states 双源相的状态（ALPHABLENDENABLE=1、
 *          SRCBLEND=ONE、DESTBLEND=SRCCOLOR2）按原样输入，按换算出的因子算
 *          一遍混合结果，等于 oC0 + 底色 × oC1。
 *
 *    着色器之间 varying 的 GENERIC 槽（D3D9Varying.h，经 D3D9StateConvert.h 包含）：
 *      36. d3d9_varying_semantic 按 nine 的式子给出的下标：SM3 声明里落到 32 及
 *          以上的组合（POSITION3 37、COLOR4 38、BLENDWEIGHT2 39、BLENDINDICES2
 *          40、NORMAL2 41、TANGENT1 32、BINORMAL1 33、TESSFACTOR1 34、DEPTH1 35，
 *          以及 DEPTH15 175）逐个核；SAMPLE、TEXCOORD16、FOG1、PSIZE1 回 false。
 *          ps_3_0 的输入声明成这类用途（再加与 COLOR1 同落在 8 的 TEXCOORD8、
 *          式子为 31 的 NORMAL1）时，像素着色器一侧按 DCL 次序登记、各项的槽在
 *          0～31 以内互不相同且不占保留槽 0、8、15、16；顶点一侧按同一张表取到
 *          同样的槽，像素着色器不读的高下标输出、落在分出去的槽上的输出与
 *          TEXCOORD15 丢掉，COLOR1、FOG 与低下标的输出照式子；空表时各项与式子
 *          相同、高下标丢掉；要换槽的项超过十项时回 DROP。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 D3D9Lock_test.cpp）。
 * 文档：D9-DEV-STATE
 */

#include "D3D9StateConvert.h"

#include <math.h>
#include <stdio.h>

using namespace d3d10umd_d9state;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

int
main(void)
{
   /* 1. D3DBLEND 全取值 + 组合因子展开 + 枚举外取值。 */
   {
      CHECK(BlendFactorToPipe(BLEND_ZERO) == PIPE_BLENDFACTOR_ZERO);
      CHECK(BlendFactorToPipe(BLEND_ONE) == PIPE_BLENDFACTOR_ONE);
      CHECK(BlendFactorToPipe(BLEND_SRCCOLOR) ==
            PIPE_BLENDFACTOR_SRC_COLOR);
      CHECK(BlendFactorToPipe(BLEND_INVSRCCOLOR) ==
            PIPE_BLENDFACTOR_INV_SRC_COLOR);
      CHECK(BlendFactorToPipe(BLEND_SRCALPHA) ==
            PIPE_BLENDFACTOR_SRC_ALPHA);
      CHECK(BlendFactorToPipe(BLEND_INVSRCALPHA) ==
            PIPE_BLENDFACTOR_INV_SRC_ALPHA);
      CHECK(BlendFactorToPipe(BLEND_DESTALPHA) ==
            PIPE_BLENDFACTOR_DST_ALPHA);
      CHECK(BlendFactorToPipe(BLEND_INVDESTALPHA) ==
            PIPE_BLENDFACTOR_INV_DST_ALPHA);
      CHECK(BlendFactorToPipe(BLEND_DESTCOLOR) ==
            PIPE_BLENDFACTOR_DST_COLOR);
      CHECK(BlendFactorToPipe(BLEND_INVDESTCOLOR) ==
            PIPE_BLENDFACTOR_INV_DST_COLOR);
      CHECK(BlendFactorToPipe(BLEND_SRCALPHASAT) ==
            PIPE_BLENDFACTOR_SRC_ALPHA_SATURATE);
      CHECK(BlendFactorToPipe(BLEND_BLENDFACTOR) ==
            PIPE_BLENDFACTOR_CONST_COLOR);
      CHECK(BlendFactorToPipe(BLEND_INVBLENDFACTOR) ==
            PIPE_BLENDFACTOR_INV_CONST_COLOR);
      /* 组合因子不单独换算：BOTH* 由 BlendPairExpandBoth 先展开。 */
      CHECK(BlendFactorToPipe(BLEND_BOTHSRCALPHA) ==
            PIPE_BLENDFACTOR_ONE);
      CHECK(BlendFactorToPipe(BLEND_BOTHINVSRCALPHA) ==
            PIPE_BLENDFACTOR_ONE);
      /* 双源族读像素着色器的第二个颜色输出。 */
      CHECK(BlendFactorToPipe(BLEND_SRCCOLOR2) ==
            PIPE_BLENDFACTOR_SRC1_COLOR);
      CHECK(BlendFactorToPipe(BLEND_INVSRCCOLOR2) ==
            PIPE_BLENDFACTOR_INV_SRC1_COLOR);
      CHECK(PIPE_BLENDFACTOR_INV_SRC1_COLOR ==
            (PIPE_BLENDFACTOR_SRC1_COLOR | BLENDFACTOR_INVERT_BIT));

      /* 枚举外的取值：0（D3D9 "没设过"的形态）、超界、FORCE_DWORD 哨兵、
       * 开发板日志里见过的未定取值形态 0xffffffff。 */
      CHECK(BlendFactorToPipe(0) == PIPE_BLENDFACTOR_ONE);
      CHECK(BlendFactorToPipe(18) == PIPE_BLENDFACTOR_ONE);
      CHECK(BlendFactorToPipe(255) == PIPE_BLENDFACTOR_ONE);
      CHECK(BlendFactorToPipe(ENUM_FORCE_DWORD) == PIPE_BLENDFACTOR_ONE);
      CHECK(BlendFactorToPipe(0xffffffffu) == PIPE_BLENDFACTOR_ONE);

      /* BOTHSRCALPHA 展开成一对：src←SRCALPHA、dst←INVSRCALPHA（或反向）。
       * D3D9 的组合因子语义，gallium 无单一对应。 */
      unsigned src = 0, dst = 0;
      BlendPairExpandBoth(BLEND_BOTHSRCALPHA, BLEND_ZERO, &src, &dst);
      CHECK(src == BLEND_SRCALPHA && dst == BLEND_INVSRCALPHA);
      BlendPairExpandBoth(BLEND_BOTHINVSRCALPHA, BLEND_ZERO, &src, &dst);
      CHECK(src == BLEND_INVSRCALPHA && dst == BLEND_SRCALPHA);
      /* 普通因子原样过，dst 不被改写。 */
      BlendPairExpandBoth(BLEND_SRCALPHA, BLEND_INVSRCALPHA, &src, &dst);
      CHECK(src == BLEND_SRCALPHA && dst == BLEND_INVSRCALPHA);

      /* D3D9 缺省混合组合（运行时设备初始态按这三个值恢复）。 */
      CHECK(BlendFactorToPipe(BLEND_ONE) == PIPE_BLENDFACTOR_ONE &&
            BlendFactorToPipe(BLEND_ZERO) == PIPE_BLENDFACTOR_ZERO &&
            BlendOpToPipe(BLENDOP_ADD) == PIPE_BLEND_ADD);
   }

   /* 2. D3DBLENDOP 全取值 + 枚举外。 */
   {
      CHECK(BlendOpToPipe(BLENDOP_ADD) == PIPE_BLEND_ADD);
      CHECK(BlendOpToPipe(BLENDOP_SUBTRACT) == PIPE_BLEND_SUBTRACT);
      CHECK(BlendOpToPipe(BLENDOP_REVSUBTRACT) ==
            PIPE_BLEND_REVERSE_SUBTRACT);
      CHECK(BlendOpToPipe(BLENDOP_MIN) == PIPE_BLEND_MIN);
      CHECK(BlendOpToPipe(BLENDOP_MAX) == PIPE_BLEND_MAX);
      CHECK(BlendOpToPipe(0) == PIPE_BLEND_ADD);
      CHECK(BlendOpToPipe(6) == PIPE_BLEND_ADD);
      CHECK(BlendOpToPipe(ENUM_FORCE_DWORD) == PIPE_BLEND_ADD);
      CHECK(BlendOpToPipe(0xffffffffu) == PIPE_BLEND_ADD);
   }

   /* 3. D3DCMPFUNC 全取值 + 枚举外 + 调用方的"没设过"缺省替换。 */
   {
      CHECK(CompareToPipe(CMP_NEVER) == PIPE_FUNC_NEVER);
      CHECK(CompareToPipe(CMP_LESS) == PIPE_FUNC_LESS);
      CHECK(CompareToPipe(CMP_EQUAL) == PIPE_FUNC_EQUAL);
      CHECK(CompareToPipe(CMP_LESSEQUAL) == PIPE_FUNC_LEQUAL);
      CHECK(CompareToPipe(CMP_GREATER) == PIPE_FUNC_GREATER);
      CHECK(CompareToPipe(CMP_NOTEQUAL) == PIPE_FUNC_NOTEQUAL);
      CHECK(CompareToPipe(CMP_GREATEREQUAL) == PIPE_FUNC_GEQUAL);
      CHECK(CompareToPipe(CMP_ALWAYS) == PIPE_FUNC_ALWAYS);
      CHECK(CompareToPipe(0) == PIPE_FUNC_ALWAYS);
      CHECK(CompareToPipe(9) == PIPE_FUNC_ALWAYS);
      CHECK(CompareToPipe(ENUM_FORCE_DWORD) == PIPE_FUNC_ALWAYS);
      CHECK(CompareToPipe(0xffffffffu) == PIPE_FUNC_ALWAYS);
      /* 深度缺省 LESSEQUAL、alpha/模板缺省 ALWAYS（调用方替换后进来）。 */
      CHECK(CompareToPipe(CMP_LESSEQUAL) == PIPE_FUNC_LEQUAL);
      CHECK(CompareToPipe(CMP_ALWAYS) == PIPE_FUNC_ALWAYS);
   }

   /* 4. D3DSTENCILOP 全取值 + 枚举外。饱和与回绕两组不能对调。 */
   {
      CHECK(StencilOpToPipe(STENCILOP_KEEP) == PIPE_STENCIL_OP_KEEP);
      CHECK(StencilOpToPipe(STENCILOP_ZERO) == PIPE_STENCIL_OP_ZERO);
      CHECK(StencilOpToPipe(STENCILOP_REPLACE) == PIPE_STENCIL_OP_REPLACE);
      CHECK(StencilOpToPipe(STENCILOP_INCRSAT) == PIPE_STENCIL_OP_INCR);
      CHECK(StencilOpToPipe(STENCILOP_DECRSAT) == PIPE_STENCIL_OP_DECR);
      CHECK(StencilOpToPipe(STENCILOP_INVERT) == PIPE_STENCIL_OP_INVERT);
      CHECK(StencilOpToPipe(STENCILOP_INCR) == PIPE_STENCIL_OP_INCR_WRAP);
      CHECK(StencilOpToPipe(STENCILOP_DECR) == PIPE_STENCIL_OP_DECR_WRAP);
      CHECK(StencilOpToPipe(0) == PIPE_STENCIL_OP_KEEP);
      CHECK(StencilOpToPipe(9) == PIPE_STENCIL_OP_KEEP);
      CHECK(StencilOpToPipe(ENUM_FORCE_DWORD) == PIPE_STENCIL_OP_KEEP);
      CHECK(StencilOpToPipe(0xffffffffu) == PIPE_STENCIL_OP_KEEP);
      CHECK(PIPE_STENCIL_OP_INCR != PIPE_STENCIL_OP_INCR_WRAP);
      CHECK(PIPE_STENCIL_OP_DECR != PIPE_STENCIL_OP_DECR_WRAP);
   }

   /* 5. D3DCULL、D3DFILLMODE、D3DSHADEMODE 全取值 + 枚举外。 */
   {
      CHECK(CullModeToPipe(CULL_NONE) == FACE_NONE);
      CHECK(CullModeToPipe(CULL_CW) == FACE_FRONT);
      CHECK(CullModeToPipe(CULL_CCW) == FACE_BACK);
      CHECK(CullModeToPipe(0) == FACE_NONE);
      CHECK(CullModeToPipe(4) == FACE_NONE);
      CHECK(CullModeToPipe(ENUM_FORCE_DWORD) == FACE_NONE);

      CHECK(FillModeToPipe(FILL_POINT) == PIPE_POLYGON_MODE_POINT);
      CHECK(FillModeToPipe(FILL_WIREFRAME) == PIPE_POLYGON_MODE_LINE);
      CHECK(FillModeToPipe(FILL_SOLID) == PIPE_POLYGON_MODE_FILL);
      CHECK(FillModeToPipe(0) == PIPE_POLYGON_MODE_FILL);
      CHECK(FillModeToPipe(4) == PIPE_POLYGON_MODE_FILL);
      CHECK(FillModeToPipe(ENUM_FORCE_DWORD) == PIPE_POLYGON_MODE_FILL);
      CHECK(FillModeValid(FILL_POINT) && FillModeValid(FILL_WIREFRAME) &&
            FillModeValid(FILL_SOLID));
      CHECK(!FillModeValid(0) && !FillModeValid(4) &&
            !FillModeValid(ENUM_FORCE_DWORD));

      CHECK(ShadeModeIsFlat(SHADE_FLAT));
      CHECK(!ShadeModeIsFlat(SHADE_GOURAUD));
      CHECK(!ShadeModeIsFlat(SHADE_PHONG));
      CHECK(!ShadeModeIsFlat(0));
   }

   /* 6. D3DCOLORWRITEENABLE 四位全组合（16 组）+ 定义外的位。 */
   {
      for (unsigned combo = 0; combo < 16u; ++combo) {
         const unsigned mask =
            (combo & 1u ? COLORWRITE_RED : 0u) |
            (combo & 2u ? COLORWRITE_GREEN : 0u) |
            (combo & 4u ? COLORWRITE_BLUE : 0u) |
            (combo & 8u ? COLORWRITE_ALPHA : 0u);
         const unsigned pipe_mask = ColorWriteMaskToPipe(mask);
         CHECK((pipe_mask & MASK_R) == (mask & 1u ? MASK_R : 0u));
         CHECK((pipe_mask & MASK_G) ==
               (mask & 2u ? MASK_G : 0u));
         CHECK((pipe_mask & MASK_B) ==
               (mask & 4u ? MASK_B : 0u));
         CHECK((pipe_mask & MASK_A) ==
               (mask & 8u ? MASK_A : 0u));
         CHECK(!(pipe_mask & ~0xfu));
      }
      /* 定义外的位不进结果（SetRenderState 校验单独回 E_INVALIDARG）。 */
      CHECK(ColorWriteMaskToPipe(0x10u) == 0);
      CHECK(ColorWriteMaskToPipe(0xf0u) == 0);
      CHECK(ColorWriteMaskToPipe(0xff0fu) == 0xfu);
      CHECK(ColorWriteMaskToPipe(0xffffffffu) == 0xfu);
   }

   /* 7. D3DRS_BLENDFACTOR 的 D3DCOLOR（0xAARRGGBB）拆位。 */
   {
      float color[4];
      BlendColorToPipe(0xffffffffu, color);
      CHECK(color[0] == 1.0f && color[1] == 1.0f && color[2] == 1.0f &&
            color[3] == 1.0f);
      BlendColorToPipe(0x00000000u, color);
      CHECK(color[0] == 0.0f && color[1] == 0.0f && color[2] == 0.0f &&
            color[3] == 0.0f);
      /* 开发板缺省（建设备填 0xffffffff）之外的组合按 ARGB 逐通道核。 */
      BlendColorToPipe(0x80402010u, color);
      CHECK(color[0] == 0x40 / 255.0f);
      CHECK(color[1] == 0x20 / 255.0f);
      CHECK(color[2] == 0x10 / 255.0f);
      CHECK(color[3] == 0x80 / 255.0f);
      BlendColorToPipe(0xff0000ffu, color);
      CHECK(color[0] == 0.0f && color[1] == 0.0f && color[2] == 1.0f &&
            color[3] == 1.0f);
   }

   /* 8. 浮点状态位型重解释：已知位型 + 开发板见过的未定形态 0xffffffff。 */
   {
      CHECK(RenderStateFloat(0x00000000u) == 0.0f);
      CHECK(RenderStateFloat(0x3f800000u) == 1.0f);
      CHECK(RenderStateFloat(0xbf800000u) == -1.0f);
      CHECK(RenderStateFloat(0x3dcccccdu) == 0.1f);
      CHECK(isnan(RenderStateFloat(0xffffffffu)));
   }

   /* 9. 深度偏移：非零置 offset_tri，非有限位型按 0；线与点由调用方保持 0。 */
   {
      float units = -1.0f, scale = -1.0f;
      CHECK(!DepthBiasOffsets(0x00000000u, 0x00000000u, &units, &scale));
      CHECK(units == 0.0f && scale == 0.0f);
      CHECK(DepthBiasOffsets(0x3f800000u, 0x00000000u, &units, &scale));
      CHECK(units == 1.0f && scale == 0.0f);
      CHECK(DepthBiasOffsets(0x00000000u, 0x3e99999au, &units, &scale));
      CHECK(units == 0.0f && scale == 0.3f);
      CHECK(DepthBiasOffsets(0xbf800000u, 0x3f800000u, &units, &scale));
      CHECK(units == -1.0f && scale == 1.0f);
      /* 非有限位型（NaN 位型 0xffffffff 与无穷位型 0x7f800000）按 0 忽略：
       * 与旧代码对该状态的整体忽略一致，不置 offset_tri，出参为 0。 */
      CHECK(!DepthBiasOffsets(0xffffffffu, 0x00000000u, &units, &scale));
      CHECK(units == 0.0f && scale == 0.0f);
      CHECK(!DepthBiasOffsets(0x00000000u, 0x7f800000u, &units, &scale));
      CHECK(units == 0.0f && scale == 0.0f);
      /* 两个状态逐项判，一项非有限不影响另一项。 */
      CHECK(DepthBiasOffsets(0x3f800000u, 0xffffffffu, &units, &scale));
      CHECK(units == 1.0f && scale == 0.0f);
      /* 输出指针可空，只取置位结论。 */
      CHECK(DepthBiasOffsets(0x3f800000u, 0x00000000u, NULL, NULL));
      CHECK(!DepthBiasOffsets(0x00000000u, 0x00000000u, NULL, NULL));
   }

   /* 10. D3DTEXTUREADDRESS 全取值 + 枚举外。 */
   {
      CHECK(TextureAddressToPipe(TEXADDRESS_WRAP) == PIPE_TEX_WRAP_REPEAT);
      CHECK(TextureAddressToPipe(TEXADDRESS_MIRROR) ==
            PIPE_TEX_WRAP_MIRROR_REPEAT);
      CHECK(TextureAddressToPipe(TEXADDRESS_CLAMP) ==
            PIPE_TEX_WRAP_CLAMP_TO_EDGE);
      /* BORDER 是真边框寻址：CLAMP_TO_BORDER 配 border_color。 */
      CHECK(TextureAddressToPipe(TEXADDRESS_BORDER) ==
            PIPE_TEX_WRAP_CLAMP_TO_BORDER);
      /* MIRRORONCE 是真 mirror-clamp（panfrost 支持，不再退化成
       * CLAMP_TO_EDGE；D3D10/11 前端同仓同款换算）。 */
      CHECK(TextureAddressToPipe(TEXADDRESS_MIRRORONCE) ==
            PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE);
      CHECK(PIPE_TEX_WRAP_MIRROR_CLAMP_TO_EDGE !=
            PIPE_TEX_WRAP_CLAMP_TO_EDGE);
      /* 枚举外：0（没设过的形态）、超界、FORCE_DWORD、未定形态 0xffffffff。 */
      CHECK(TextureAddressToPipe(0) == PIPE_TEX_WRAP_REPEAT);
      CHECK(TextureAddressToPipe(6) == PIPE_TEX_WRAP_REPEAT);
      CHECK(TextureAddressToPipe(255) == PIPE_TEX_WRAP_REPEAT);
      CHECK(TextureAddressToPipe(ENUM_FORCE_DWORD) == PIPE_TEX_WRAP_REPEAT);
      CHECK(TextureAddressToPipe(0xffffffffu) == PIPE_TEX_WRAP_REPEAT);
      /* 开发板实收值：探针 -tex 的 tx_state 相设过 ADDRESSU/V=WRAP(1)
。 */
      CHECK(TextureAddressToPipe(1u) == PIPE_TEX_WRAP_REPEAT);
   }

   /* 11. D3DTEXTUREFILTERTYPE 全取值：图像过滤与 mip 过滤两个换算。 */
   {
      CHECK(TextureFilterToPipe(TEXF_NONE) == PIPE_TEX_FILTER_NEAREST);
      CHECK(TextureFilterToPipe(TEXF_POINT) == PIPE_TEX_FILTER_NEAREST);
      CHECK(TextureFilterToPipe(TEXF_LINEAR) == PIPE_TEX_FILTER_LINEAR);
      /* 各向异性按 LINEAR 收敛，配 max_anisotropy > 1 生效。 */
      CHECK(TextureFilterToPipe(TEXF_ANISOTROPIC) == PIPE_TEX_FILTER_LINEAR);
      /* 4、5 未定义；PYRAMIDALQUAD/GAUSSIANQUAD 校验已拒，走到换算按缺省。 */
      CHECK(TextureFilterToPipe(4) == PIPE_TEX_FILTER_NEAREST);
      CHECK(TextureFilterToPipe(5) == PIPE_TEX_FILTER_NEAREST);
      CHECK(TextureFilterToPipe(TEXF_PYRAMIDALQUAD) ==
            PIPE_TEX_FILTER_NEAREST);
      CHECK(TextureFilterToPipe(TEXF_GAUSSIANQUAD) ==
            PIPE_TEX_FILTER_NEAREST);
      CHECK(TextureFilterToPipe(ENUM_FORCE_DWORD) ==
            PIPE_TEX_FILTER_NEAREST);
      CHECK(TextureFilterToPipe(0xffffffffu) == PIPE_TEX_FILTER_NEAREST);

      CHECK(TextureMipFilterToPipe(TEXF_NONE) == PIPE_TEX_MIPFILTER_NONE);
      CHECK(TextureMipFilterToPipe(TEXF_POINT) == PIPE_TEX_MIPFILTER_NEAREST);
      CHECK(TextureMipFilterToPipe(TEXF_LINEAR) == PIPE_TEX_MIPFILTER_LINEAR);
      /* mip 半边不收各向异性与其余枚举外取值，都回 NEAREST。 */
      CHECK(TextureMipFilterToPipe(TEXF_ANISOTROPIC) ==
            PIPE_TEX_MIPFILTER_NEAREST);
      CHECK(TextureMipFilterToPipe(TEXF_PYRAMIDALQUAD) ==
            PIPE_TEX_MIPFILTER_NEAREST);
      CHECK(TextureMipFilterToPipe(TEXF_GAUSSIANQUAD) ==
            PIPE_TEX_MIPFILTER_NEAREST);
      CHECK(TextureMipFilterToPipe(4) == PIPE_TEX_MIPFILTER_NEAREST);
      CHECK(TextureMipFilterToPipe(ENUM_FORCE_DWORD) ==
            PIPE_TEX_MIPFILTER_NEAREST);
      CHECK(TextureMipFilterToPipe(0xffffffffu) ==
            PIPE_TEX_MIPFILTER_NEAREST);
      /* 开发板实收值：探针相设过 MIN/MAGFILTER=POINT(1)。 */
      CHECK(TextureFilterToPipe(1u) == PIPE_TEX_FILTER_NEAREST);
   }

   /* 12. D3DSAMP_MAXANISOTROPY 收进 1..16。 */
   {
      CHECK(SamplerAnisotropyToPipe(0) == 1);
      CHECK(SamplerAnisotropyToPipe(1) == 1);
      CHECK(SamplerAnisotropyToPipe(2) == 2);
      CHECK(SamplerAnisotropyToPipe(15) == 15);
      CHECK(SamplerAnisotropyToPipe(16) == 16);
      CHECK(SamplerAnisotropyToPipe(17) == 16);
      CHECK(SamplerAnisotropyToPipe(64) == 16);
      CHECK(SamplerAnisotropyToPipe(ENUM_FORCE_DWORD) == 16);
      CHECK(SamplerAnisotropyToPipe(0xffffffffu) == 16);
   }

   /* 13. D3DSAMP_MIPMAPLODBIAS 位型重解释 + Fetch4 私有标记 + 非有限按 0。 */
   {
      CHECK(SamplerLodBias(0x00000000u) == 0.0f);
      CHECK(SamplerLodBias(0x3f800000u) == 1.0f);
      CHECK(SamplerLodBias(0xbf800000u) == -1.0f);
      CHECK(SamplerLodBias(0x3dccccCdu) == 0.1f);
      /* 取 4 取样的私有标记（FourCC 'GET4'）：偏移回 0，开关另走
       * Fetch4Requested。 */
      CHECK(SamplerLodBias(FETCH4_MARKER) == 0.0f);
      CHECK(SamplerFetch4Requested(FETCH4_MARKER));
      CHECK(!SamplerFetch4Requested(0x3f800000u));
      CHECK(!SamplerFetch4Requested(0u));
      CHECK(!SamplerFetch4Requested(0xffffffffu));
      /* 非有限位型（NaN 与无穷）按 0，不进采样器描述字。 */
      CHECK(SamplerLodBias(0xffffffffu) == 0.0f);
      CHECK(SamplerLodBias(0x7f800000u) == 0.0f);
      CHECK(SamplerLodBias(0xff800000u) == 0.0f);
   }

   /* 14. D3DSAMP_MAXMIPLEVEL 到采样视图级次。 */
   {
      /* mip 关闭：只取基级（级次 0），MAXMIPLEVEL 不参与。 */
      CHECK(SamplerViewFirstLevel(TEXF_NONE, 0u, 5u) == 0u);
      CHECK(SamplerViewLastLevel(TEXF_NONE, 0u, 0u, 4u) == 0u);
      CHECK(SamplerViewFirstLevel(TEXF_NONE, 2u, 5u) == 0u);
      CHECK(SamplerViewLastLevel(TEXF_NONE, 2u, 0u, 4u) == 0u);
      /* 情形一，mip 三线性开（LINEAR）：末级到纹理最后一级。MAXMIPLEVEL=0
       * 首级 0；设 2 首级 2、从第 2 级走到最后一级（SDK 语义：MAXMIPLEVEL
       * 只是所用最大贴图那级，不钳末级）。 */
      CHECK(SamplerViewFirstLevel(TEXF_LINEAR, 0u, 5u) == 0u);
      CHECK(SamplerViewLastLevel(TEXF_LINEAR, 0u, 0u, 4u) == 4u);
      CHECK(SamplerViewFirstLevel(TEXF_LINEAR, 2u, 5u) == 2u);
      CHECK(SamplerViewLastLevel(TEXF_LINEAR, 2u, 2u, 4u) == 4u);
      /* 情形二，mip 过滤 NONE/POINT：单级视图口径维持。NONE 只取基级；
       * POINT 设 MAXMIPLEVEL=3 停在第 3 级（参考实现原行为），没设时按
       * 全程最近选级。 */
      CHECK(SamplerViewLastLevel(TEXF_POINT, 3u, 3u, 4u) == 3u);
      CHECK(SamplerViewLastLevel(TEXF_POINT, 0u, 0u, 4u) == 4u);
      /* 级次超出纹理级数：收到最后一级。 */
      CHECK(SamplerViewFirstLevel(TEXF_LINEAR, 9u, 4u) == 3u);
      CHECK(SamplerViewLastLevel(TEXF_LINEAR, 9u, 3u, 3u) == 3u);
      /* 纹理级数 0（调用方不会遇到，判定不越界）。 */
      CHECK(SamplerViewFirstLevel(TEXF_LINEAR, 2u, 0u) == 2u);
      /* 枚举外（0xffffffff）：mip 过滤按非 NONE、MAXMIPLEVEL 按超界。 */
      CHECK(SamplerViewFirstLevel(0xffffffffu, 0xffffffffu, 4u) == 3u);
      CHECK(SamplerViewLastLevel(0xffffffffu, 0xffffffffu, 3u, 3u) == 3u);
      CHECK(SamplerViewLastLevel(0xffffffffu, 0u, 0u, 3u) == 3u);
   }

   /* 15. 采样器槽号（D3DDMAPSAMPLER 一族）。 */
   {
      /* 像素采样器 0..15 与顶点纹理 256..260 有效；空档与越界无效。 */
      for (unsigned stage = 0; stage < STAGE_PIXEL_SAMPLER_COUNT; ++stage)
         CHECK(TextureStageValid(stage));
      CHECK(TextureStageValid(STAGE_DMAPSAMPLER));
      for (unsigned stage = STAGE_VERTEXTEXTURE0;
           stage <= STAGE_VERTEXTEXTURE3; ++stage)
         CHECK(TextureStageValid(stage));
      CHECK(!TextureStageValid(STAGE_PIXEL_SAMPLER_COUNT));
      CHECK(!TextureStageValid(17u));
      CHECK(!TextureStageValid(255u));
      CHECK(!TextureStageValid(STAGE_VERTEXTEXTURE3 + 1u));
      CHECK(!TextureStageValid(ENUM_FORCE_DWORD));
      CHECK(!TextureStageValid(0xffffffffu));

      /* 顶点纹理采样器 257..260 → 顶点采样器序号 0..3，双向。 */
      CHECK(SamplerIndexOfVertexTextureStage(STAGE_VERTEXTEXTURE0) == 0u);
      CHECK(SamplerIndexOfVertexTextureStage(STAGE_VERTEXTEXTURE0 + 1u) ==
            1u);
      CHECK(SamplerIndexOfVertexTextureStage(STAGE_VERTEXTEXTURE0 + 2u) ==
            2u);
      CHECK(SamplerIndexOfVertexTextureStage(STAGE_VERTEXTEXTURE3) == 3u);
      /* D3DDMAPSAMPLER 无细分路径，没有取样对象。 */
      CHECK(SamplerIndexOfVertexTextureStage(STAGE_DMAPSAMPLER) ==
            SAMPLER_INDEX_NONE);
      CHECK(SamplerIndexOfVertexTextureStage(0u) == SAMPLER_INDEX_NONE);
      CHECK(SamplerIndexOfVertexTextureStage(15u) == SAMPLER_INDEX_NONE);
      CHECK(SamplerIndexOfVertexTextureStage(STAGE_VERTEXTEXTURE3 + 1u) ==
            SAMPLER_INDEX_NONE);
      CHECK(SamplerIndexOfVertexTextureStage(0xffffffffu) ==
            SAMPLER_INDEX_NONE);

      CHECK(VertexTextureStageOfSamplerIndex(0u) == STAGE_VERTEXTEXTURE0);
      CHECK(VertexTextureStageOfSamplerIndex(3u) == STAGE_VERTEXTEXTURE3);
      CHECK(VertexTextureStageOfSamplerIndex(4u) == SAMPLER_INDEX_NONE);
      CHECK(VertexTextureStageOfSamplerIndex(0xffffffffu) ==
            SAMPLER_INDEX_NONE);
      /* 往返一致。 */
      for (unsigned i = 0; i < 4u; ++i) {
         CHECK(SamplerIndexOfVertexTextureStage(
                  VertexTextureStageOfSamplerIndex(i)) == i);
      }
   }

   /* 16. D3DSAMP_SRGBTEXTURE 使能：任意非零按 TRUE。 */
   {
      CHECK(!SamplerSrgbEnable(0u));
      CHECK(SamplerSrgbEnable(1u));
      CHECK(SamplerSrgbEnable(2u));
      CHECK(SamplerSrgbEnable(ENUM_FORCE_DWORD));
      CHECK(SamplerSrgbEnable(0xffffffffu));
   }

   /* 17. D3DSAMP_BORDERCOLOR 的 D3DCOLOR 拆位（共用 BlendColorToPipe）。 */
   {
      float border[4];
      BlendColorToPipe(0x00000000u, border);
      CHECK(border[0] == 0.0f && border[1] == 0.0f && border[2] == 0.0f &&
            border[3] == 0.0f);
      BlendColorToPipe(0x80ff0000u, border);
      CHECK(border[0] == 1.0f && border[1] == 0.0f && border[2] == 0.0f &&
            border[3] == 0x80u / 255.0f);
      BlendColorToPipe(0xffffffffu, border);
      CHECK(border[0] == 1.0f && border[1] == 1.0f && border[2] == 1.0f &&
            border[3] == 1.0f);
      BlendColorToPipe(0x00102030u, border);
      CHECK(border[0] == 0x10u / 255.0f && border[1] == 0x20u / 255.0f &&
            border[2] == 0x30u / 255.0f && border[3] == 0.0f);
   }

   /* 18. 视口与深度范围（ViewportToPipe）。 */
   {
      float scale[3];
      float translate[3];

      /* 开发板实收：-states 相的 256x256 呈现目标，视口按渲染目标全幅、
       * 深度范围缺省 0..1。像素中心补半像素、Y 翻转、Z 全程。 */
      ViewportToPipe(0, 0, 256, 256, 0.0f, 1.0f, scale, translate);
      CHECK(scale[0] == 128.0f && scale[1] == -128.0f && scale[2] == 1.0f);
      CHECK(translate[0] == 128.5f && translate[1] == 128.5f &&
            translate[2] == 0.0f);

      /* 没设过的形态：Width/Height 为 0 按 1 收（半宽 0.5），MaxZ 为 0 按
       * 1 收（Z 全程 0.5）。 */
      ViewportToPipe(0, 0, 0, 0, 0.5f, 0.0f, scale, translate);
      CHECK(scale[0] == 0.5f && scale[1] == -0.5f && scale[2] == 0.5f);
      CHECK(translate[0] == 1.0f && translate[1] == 1.0f &&
            translate[2] == 0.5f);

      /* Z 按 MinZ/MaxZ 缩放：scale_z = MaxZ-MinZ、translate_z = MinZ。 */
      ViewportToPipe(0, 0, 256, 256, 0.25f, 0.75f, scale, translate);
      CHECK(scale[2] == 0.5f && translate[2] == 0.25f);

      /* 非零原点与尺寸：平移带 X/Y 与半像素。 */
      ViewportToPipe(10, 20, 320, 240, 0.0f, 1.0f, scale, translate);
      CHECK(scale[0] == 160.0f && scale[1] == -120.0f);
      CHECK(translate[0] == 170.5f && translate[1] == 140.5f);

      /* MinZ > MaxZ 由 pfnSetZRange 校验回 E_INVALIDARG（D3D9State.cpp），
       * 不进本换算，这里不传入。 */
   }

   /* 19. 点大小（PointSizeToPipe）。 */
   {
      /* 开发板实收：点精灵相 POINTSIZE=64.0f 的位型，MIN/MAX 用设备缺省
       * 1.0/8192.0 的位型。 */
      CHECK(PointSizeToPipe(0x42800000u /* 64.0f */, 0x3f800000u /* 1.0f */,
                            0x46000000u /* 8192.0f */) == 64.0f);
      /* 0 与负数按缺省 1.0。 */
      CHECK(PointSizeToPipe(0, 0, 0) == 1.0f);
      CHECK(PointSizeToPipe(0xbf800000u /* -1.0f */, 0, 0) == 1.0f);
      /* MIN 收缩（取大）、MAX 收缩（取小），min>max 时后一个赢。 */
      CHECK(PointSizeToPipe(0x40000000u /* 2.0f */, 0x40800000u /* 4.0f */,
                            0x46000000u) == 4.0f);
      CHECK(PointSizeToPipe(0x42480000u /* 50.0f */, 0x3f800000u,
                            0x41f00000u /* 30.0f */) == 30.0f);
      CHECK(PointSizeToPipe(0x40000000u, 0x41200000u /* 10.0f */,
                            0x40400000u /* 3.0f */) == 3.0f);
      /* MIN/MAX 为 0 与负数是"没设"，不参与收缩。 */
      CHECK(PointSizeToPipe(0x40000000u, 0, 0) == 2.0f);
      CHECK(PointSizeToPipe(0x40000000u, 0xbf800000u, 0xbf800000u) == 2.0f);
      /* 非有限位型按缺省或"没设"处理：NaN 与 ±无穷的点大小回 1.0，
       * 无穷的 MIN 不再收缩（原先 inf 会进状态对象）。 */
      CHECK(PointSizeToPipe(0xffffffffu /* NaN */, 0, 0) == 1.0f);
      CHECK(PointSizeToPipe(0x7f800000u /* +inf */, 0, 0) == 1.0f);
      CHECK(PointSizeToPipe(0xff800000u /* -inf */, 0, 0) == 1.0f);
      CHECK(PointSizeToPipe(0x40000000u, 0x7f800000u /* +inf MIN */,
                            0x46000000u) == 2.0f);
      CHECK(PointSizeToPipe(0x40000000u, 0x3f800000u,
                            0x7f800000u /* +inf MAX */) == 2.0f);
   }

   /* 20. 缓存键相等（StateKeySame）：逐字翻转各核一次。 */
   {
      BlendKey blend_base;
      memset(&blend_base, 0, sizeof(blend_base));
      blend_base.alpha_blend_enable = 1;
      blend_base.src_blend = BLEND_SRCALPHA;
      blend_base.dest_blend = BLEND_INVSRCALPHA;
      blend_base.blend_op = BLENDOP_ADD;
      blend_base.separate_alpha = 1;
      blend_base.src_blend_alpha = BLEND_ONE;
      blend_base.dest_blend_alpha = BLEND_ZERO;
      blend_base.blend_op_alpha = BLENDOP_MAX;
      for (unsigned i = 0; i < 4; ++i)
         blend_base.color_write[i] = 0xfu;

      BlendKey blend_same = blend_base;
      CHECK(StateKeySame(&blend_base, &blend_same));
      static_assert(sizeof(blend_base) % sizeof(unsigned) == 0,
                    "BlendKey has padding");
      for (size_t word = 0;
           word < sizeof(blend_base) / sizeof(unsigned); ++word) {
         BlendKey other = blend_base;
         ((unsigned *)&other)[word] += 1u;
         CHECK(!StateKeySame(&blend_base, &other));
      }
      /* 枚举外取值进键确定输出（键只存原始取值，解释在建构函数）。 */
      blend_same.color_write[3] = 0xffffffffu;
      CHECK(!StateKeySame(&blend_base, &blend_same));

      RasterizerKey rast_base;
      memset(&rast_base, 0, sizeof(rast_base));
      rast_base.shade_mode = SHADE_GOURAUD;
      rast_base.scissor_test_enable = 1;
      rast_base.last_pixel = 1;
      rast_base.cull_mode = CULL_CCW;
      rast_base.fill_mode = FILL_SOLID;
      rast_base.depth_bias = 0x3d800000u;
      rast_base.slope_scale_depth_bias = 0x3f000000u;
      rast_base.point_size = 0x42800000u;
      rast_base.point_size_min = 0x3f800000u;
      rast_base.point_size_max = 0x46000000u;
      rast_base.point_sprite_enable = 1;
      rast_base.position_t_depth_clamp = 1;
      rast_base.point_position_gs = 1;
      RasterizerKey rast_same = rast_base;
      CHECK(StateKeySame(&rast_base, &rast_same));
      static_assert(sizeof(rast_base) % sizeof(unsigned) == 0,
                    "RasterizerKey has padding");
      for (size_t word = 0;
           word < sizeof(rast_base) / sizeof(unsigned); ++word) {
         RasterizerKey other = rast_base;
         ((unsigned *)&other)[word] += 1u;
         CHECK(!StateKeySame(&rast_base, &other));
      }
      RasterizerKey rast_out_of_range = rast_base;
      rast_out_of_range.fill_mode = ENUM_FORCE_DWORD;
      CHECK(!StateKeySame(&rast_base, &rast_out_of_range));

      DepthStencilKey dsa_base;
      memset(&dsa_base, 0, sizeof(dsa_base));
      dsa_base.has_depth_stencil = 1;
      dsa_base.z_enable = 1;
      dsa_base.z_write_enable = 1;
      dsa_base.z_func = CMP_LESSEQUAL;
      dsa_base.stencil_mask = 0xffffffffu;
      dsa_base.stencil_writemask = 0xffffffffu;
      DepthStencilKey dsa_same = dsa_base;
      CHECK(StateKeySame(&dsa_base, &dsa_same));
      static_assert(sizeof(dsa_base) % sizeof(unsigned) == 0,
                    "DepthStencilKey has padding");
      for (size_t word = 0;
           word < sizeof(dsa_base) / sizeof(unsigned); ++word) {
         DepthStencilKey other = dsa_base;
         ((unsigned *)&other)[word] += 1u;
         CHECK(!StateKeySame(&dsa_base, &other));
      }
      DepthStencilKey dsa_reserved = dsa_base;
      dsa_reserved.z_func = 0xffffffffu;
      CHECK(!StateKeySame(&dsa_base, &dsa_reserved));
   }

   /* 21. 开发板实测的 alpha 相取值进 DepthStencilKey：
    *     ALPHATESTENABLE=1、ALPHAFUNC=D3DCMP_GREATEREQUAL(7)、ALPHAREF=128
    *     （GREATEREQUAL=7，SDK: shared/d3d9types.h 的 D3DCMPFUNC）。
    *     同相两帧键相等（缓存命中），任一实测字段变键变（缓存重建）。 */
   {
      DepthStencilKey frame_a;
      memset(&frame_a, 0, sizeof(frame_a));
      frame_a.has_depth_stencil = 1;
      frame_a.z_enable = 1;
      frame_a.z_func = CMP_LESSEQUAL;
      frame_a.alpha_test_enable = 1;
      frame_a.alpha_func = CMP_GREATEREQUAL;
      frame_a.alpha_ref = 128;

      DepthStencilKey frame_b = frame_a;
      CHECK(StateKeySame(&frame_a, &frame_b));

      frame_b.alpha_ref = 64;
      CHECK(!StateKeySame(&frame_a, &frame_b));
      frame_b = frame_a;
      frame_b.alpha_func = CMP_GREATER;
      CHECK(!StateKeySame(&frame_a, &frame_b));
      frame_b = frame_a;
      frame_b.has_depth_stencil = 0;
      CHECK(!StateKeySame(&frame_a, &frame_b));
   }

   /* 22. alpha 测试仿真：AlphaTestEmulation 与
    *     AlphaTestKeyBits。参考值 ALPHAREF 不进键（特殊常量槽 14 逐绘制
    *     现取），键只收使能与函数。 */
   {
      /* 关闭：一律 ALWAYS，尾段编译为空（等价"永真"），与函数取值无关。 */
      CHECK(AlphaTestEmulation(0u, CMP_NEVER) == PIPE_FUNC_ALWAYS);
      CHECK(AlphaTestEmulation(0u, CMP_GREATEREQUAL) == PIPE_FUNC_ALWAYS);
      CHECK(AlphaTestEmulation(0u, CMP_ALWAYS) == PIPE_FUNC_ALWAYS);
      CHECK(AlphaTestEmulation(0u, 0xffffffffu) == PIPE_FUNC_ALWAYS);
      /* 关闭的键是常量（bit0=0、函数位 ALWAYS），与任何使能键异键。 */
      CHECK(AlphaTestKeyBits(0u, CMP_GREATEREQUAL) ==
            (0u | (PIPE_FUNC_ALWAYS << 1)));
      CHECK(AlphaTestKeyBits(0u, 0xffffffffu) ==
            AlphaTestKeyBits(0u, CMP_NEVER));

      /* 使能：D3DCMPFUNC 1～8 逐值过 CompareToPipe。 */
      CHECK(AlphaTestEmulation(1u, CMP_NEVER) == PIPE_FUNC_NEVER);
      CHECK(AlphaTestEmulation(1u, CMP_LESS) == PIPE_FUNC_LESS);
      CHECK(AlphaTestEmulation(1u, CMP_EQUAL) == PIPE_FUNC_EQUAL);
      CHECK(AlphaTestEmulation(1u, CMP_LESSEQUAL) == PIPE_FUNC_LEQUAL);
      CHECK(AlphaTestEmulation(1u, CMP_GREATER) == PIPE_FUNC_GREATER);
      CHECK(AlphaTestEmulation(1u, CMP_NOTEQUAL) == PIPE_FUNC_NOTEQUAL);
      CHECK(AlphaTestEmulation(1u, CMP_GREATEREQUAL) == PIPE_FUNC_GEQUAL);
      CHECK(AlphaTestEmulation(1u, CMP_ALWAYS) == PIPE_FUNC_ALWAYS);
      /* 枚举外：0（没设过）、超界、FORCE_DWORD、未定形态 0xffffffff 都回
       * ALWAYS（CompareToPipe 的缺省口径，与深度模板侧一致）。 */
      CHECK(AlphaTestEmulation(1u, 0u) == PIPE_FUNC_ALWAYS);
      CHECK(AlphaTestEmulation(1u, 9u) == PIPE_FUNC_ALWAYS);
      CHECK(AlphaTestEmulation(1u, ENUM_FORCE_DWORD) == PIPE_FUNC_ALWAYS);
      CHECK(AlphaTestEmulation(1u, 0xffffffffu) == PIPE_FUNC_ALWAYS);

      /* 键位段：使能时逐函数取值互异——函数一变键就变，保证触发重翻；
       * bit0 使能、bit1..3 函数。 */
      for (unsigned func_a = CMP_NEVER; func_a <= CMP_ALWAYS; ++func_a) {
         for (unsigned func_b = CMP_NEVER; func_b <= CMP_ALWAYS; ++func_b) {
            const unsigned key_a = AlphaTestKeyBits(1u, func_a);
            const unsigned key_b = AlphaTestKeyBits(1u, func_b);
            CHECK(key_a == ((1u) | (AlphaTestEmulation(1u, func_a) << 1)));
            if (func_a == func_b)
               CHECK(key_a == key_b);
            else
               CHECK(key_a != key_b);
         }
      }
      /* 使能与关闭必然异键（同一函数下）。 */
      CHECK(AlphaTestKeyBits(1u, CMP_GREATEREQUAL) !=
            AlphaTestKeyBits(0u, CMP_GREATEREQUAL));
      /* 枚举外与 ALWAYS 同键：不触发多余重翻（翻译结果相同）。 */
      CHECK(AlphaTestKeyBits(1u, 0xffffffffu) ==
            AlphaTestKeyBits(1u, CMP_ALWAYS));
      CHECK(AlphaTestKeyBits(1u, 0u) == AlphaTestKeyBits(1u, CMP_ALWAYS));

      /* 开发板实收值：探针 -states 的 alpha 相设过 ALPHATESTENABLE=1、
       * ALPHAFUNC=D3DCMP_GREATEREQUAL(7)、ALPHAREF=128  alpha 相，
       * d3d9probe.c 的下发侧；GREATEREQUAL=7，SDK:
       * shared/d3d9types.h 的 D3DCMPFUNC]：仿真函数 GEQUAL，键位段
       * 1|6<<1=13。 */
      CHECK(AlphaTestEmulation(1u, 7u) == PIPE_FUNC_GEQUAL);
      CHECK(AlphaTestKeyBits(1u, 7u) == 13u);
   }

   /* 23. 用户裁剪面掩码：D3DRS_CLIPPLANEENABLE 的低 8 位
    *     逐位透传（0～255 全查），高位丢弃（SDK: shared/d3d9types.h 的
    *     D3DRS_CLIPPLANEENABLE 注释，面号 0..7）。掩码进光栅化键：任一位
    *     变键就变（光栅化状态对象重建、FS 键重选变体，panfrost 的片元
    *     discard 随掩码生效）。
    *     开发板实收值：探针 -states 的 clip 相设 CLIPPLANEENABLE=1（只开
    *     0 号面） clip 相，d3d9probe.c 的下发侧]。 */
   {
      for (unsigned mask = 0; mask <= 0xffu; ++mask)
         CHECK(ClipPlaneMaskToPipe(mask) == (uint8_t)mask);
      /* 高位保留位：bit8 以上丢弃。 */
      CHECK(ClipPlaneMaskToPipe(0x100u) == 0u);
      CHECK(ClipPlaneMaskToPipe(0xffffff00u) == 0u);
      CHECK(ClipPlaneMaskToPipe(0xffffffffu) == 0xffu);
      /* 开发板实收值：clip 相只开 0 号面。 */
      CHECK(ClipPlaneMaskToPipe(1u) == 1u);

      /* 键字段：掩码逐位翻转必然异键（任一位变触发重建）。 */
      RasterizerKey clip_base;
      memset(&clip_base, 0, sizeof(clip_base));
      clip_base.clip_plane_enable = 1u;
      for (unsigned bit = 0; bit < 8; ++bit) {
         RasterizerKey other = clip_base;
         other.clip_plane_enable ^= (1u << bit);
         CHECK(!StateKeySame(&clip_base, &other));
      }
      RasterizerKey clip_same = clip_base;
      CHECK(StateKeySame(&clip_base, &clip_same));
   }

   /* 24. 点精灵角点坐标：四角逐点（bit0 左右、bit1 上下，
    *     v=0 在上边，与 PIPE_SPRITE_COORD_UPPER_LEFT 和 panfrost 硬件的上
    *     原点一致），高位不影响。开发板实收解码：修前像素着色器的 diffuse
    *     输入收到精灵坐标（u,v,0），MODULATE 后 got 恰为 纹素色×(u,v,0)，
    *     四读点 11 个通道值全部吻合——按原样复核一遍，钉住根因解码。
:
    *     (112,112) got=0x00400000、(144,112) got=0x00004000、
    *     (112,144) got=0x00000000、(144,144) got=0x00bf0000；读点精灵坐标
    *     (0.25,0.25)/(0.75,0.25)/(0.25,0.75)/(0.75,0.75) 按点占像素
    *     [96,160) 推得，d3d9probe.c、] */
   {
      float s = -1.0f, t = -1.0f;
      PointSpriteCornerSt(0u, &s, &t);
      CHECK(s == 0.0f && t == 0.0f);
      PointSpriteCornerSt(1u, &s, &t);
      CHECK(s == 1.0f && t == 0.0f);
      PointSpriteCornerSt(2u, &s, &t);
      CHECK(s == 0.0f && t == 1.0f);
      PointSpriteCornerSt(3u, &s, &t);
      CHECK(s == 1.0f && t == 1.0f);
      /* 位口径：只有 bit0/bit1 参与，高位不影响（与展开的 x_sign/y_sign
       * 同口径）。 */
      PointSpriteCornerSt(4u, &s, &t);
      CHECK(s == 0.0f && t == 0.0f);
      PointSpriteCornerSt(5u, &s, &t);
      CHECK(s == 1.0f && t == 0.0f);
      PointSpriteCornerSt(6u, &s, &t);
      CHECK(s == 0.0f && t == 1.0f);
      PointSpriteCornerSt(0xffffffffu, &s, &t);
      CHECK(s == 1.0f && t == 1.0f);

      /* 开发板实收解码：2x2 四色纹素（红/绿/蓝/品红，行是 v、列是 u），
       * POINT 采样取纹素，MODULATE 乘 diffuse=(u,v,0)，8 位舍入。
       * 读回包是 XRGB 位型：R 在 byte2、G 在 byte1、B 在 byte0。 */
      static const float texel[2][2][3] = {
         { { 255.0f, 0.0f, 0.0f }, { 0.0f, 255.0f, 0.0f } },
         { { 0.0f, 0.0f, 255.0f }, { 255.0f, 0.0f, 255.0f } },
      };
      static const float read_uv[4][2] = {
         { 0.25f, 0.25f }, { 0.75f, 0.25f }, { 0.25f, 0.75f }, { 0.75f, 0.75f },
      };
      static const unsigned long board_got[4] = {
         0x00400000ul, 0x00004000ul, 0x00000000ul, 0x00bf0000ul,
      };
      for (unsigned p = 0; p < 4; ++p) {
         const unsigned tx = read_uv[p][0] >= 0.5f ? 1u : 0u;
         const unsigned ty = read_uv[p][1] >= 0.5f ? 1u : 0u;
         unsigned long packed = 0ul;
         for (unsigned c = 0; c < 3; ++c) {
            const float factor =
               c == 0 ? read_uv[p][0] : c == 1 ? read_uv[p][1] : 0.0f;
            const unsigned long ch =
               (unsigned long)(texel[ty][tx][c] * factor + 0.5f);
            /* c=0 是 R 放 byte2、c=1 是 G 放 byte1、c=2 是 B 放 byte0。 */
            const unsigned shift = c == 0 ? 16u : c == 1 ? 8u : 0u;
            packed |= (ch & 0xfful) << shift;
         }
         CHECK(packed == board_got[p]);
      }
   }

   /* 25. sRGB 写出使能：任意非零按 TRUE，与采样侧同口径。 */
   {
      CHECK(!SrgbWriteEnable(0u));
      CHECK(SrgbWriteEnable(1u));
      CHECK(SrgbWriteEnable(2u));
      CHECK(SrgbWriteEnable(ENUM_FORCE_DWORD));
      CHECK(SrgbWriteEnable(0xffffffffu));
      /* 两个方向（采样 SRGBTEXTURE 与写出 SRGBWRITEENABLE）是同一条 BOOL
       * 语义：同一取值判定必须一致。 */
      for (unsigned v = 0u; v <= 2u; ++v)
         CHECK(SrgbWriteEnable(v) == SamplerSrgbEnable(v));
      /* 开发板实收值：srgb 相的下发值 1（读回 64 线性 → 137 sRGB 吻合）。 */
      CHECK(SrgbWriteEnable(1u));
   }

   /* 26. 流频率解码：SetStreamSourceFreq 的原始 Divider
    * 按两个标志位拆 [SDK: shared/d3d9types.h 的 D3DSTREAMSOURCE_INDEXEDDATA
    * 与 D3DSTREAMSOURCE_INSTANCEDATA]。未在开发板上收到过该
    * 入口，按 SDK 逐值输入，实收形态未验证。 */
   {
      const unsigned indexed = STREAMSOURCE_INDEXEDDATA;
      const unsigned instanced = STREAMSOURCE_INSTANCEDATA;

      /* 没设过（0）：无数值、非实例流、普通一次绘制。 */
      CHECK(StreamFreqValue(0u) == 0u);
      CHECK(!StreamFreqIsIndexedData(0u));
      CHECK(!StreamFreqIsInstanced(0u));
      CHECK(StreamFreqInstanceDivisor(0u) == 0u);
      CHECK(StreamFreqInstanceCount(0u) == 1u);

      /* SDK 合法形态：stream 0 设 INDEXEDDATA|实例数，实例流设
       * INSTANCEDATA|分频。 */
      CHECK(StreamFreqValue(indexed | 1u) == 1u);
      CHECK(StreamFreqValue(indexed | 4u) == 4u);
      CHECK(StreamFreqIsIndexedData(indexed | 4u));
      CHECK(!StreamFreqIsInstanced(indexed | 4u));
      CHECK(StreamFreqInstanceCount(indexed | 4u) == 4u);
      CHECK(StreamFreqInstanceCount(indexed | 1u) == 1u);
      CHECK(StreamFreqValue(instanced | 3u) == 3u);
      CHECK(StreamFreqIsInstanced(instanced | 3u));
      CHECK(!StreamFreqIsIndexedData(instanced | 3u));
      CHECK(StreamFreqInstanceDivisor(instanced | 3u) == 3u);
      CHECK(StreamFreqInstanceDivisor(instanced | 1u) == 1u);

      /* 分频数值域是 bit0..29（高两位是标志），上界形态也核。 */
      CHECK(StreamFreqValue(indexed | (1u << 29)) == (1u << 29));
      CHECK(StreamFreqValue(0x3fffffffu) == 0x3fffffffu);

      /* SDK 未定义形态给确定结果：数值 0 带标志——实例流收 1（不除零）、
       * 实例数 0 按 0（什么都不画）；两标志同置都报；枚举哨兵值
       * 0x7fffffff 去两位。 */
      CHECK(StreamFreqInstanceDivisor(instanced | 0u) == 1u);
      CHECK(StreamFreqInstanceCount(indexed | 0u) == 0u);
      CHECK(StreamFreqIsIndexedData(indexed | instanced | 5u));
      CHECK(StreamFreqIsInstanced(indexed | instanced | 5u));
      CHECK(StreamFreqValue(indexed | instanced | 5u) == 5u);
      CHECK(StreamFreqValue(0x7fffffffu) == 0x3fffffffu);
      CHECK(StreamFreqIsIndexedData(0xffffffffu));
      CHECK(StreamFreqIsInstanced(0xffffffffu));
      CHECK(StreamFreqValue(0xffffffffu) == 0x3fffffffu);
   }

   /* 27. nine 常量槽位布局解码：四个区域的边界槽逐值。
    * 布局数字与 D3D9NineShader.h 的对齐靠 D3D9Draw.cpp 的 static_assert。
    * 开发板没收到过翻译区间越界的槽，VOID 只按布局推得。 */
   {
      const unsigned vs_i_base = NINE_CONST_F_COUNT;
      const unsigned vs_b_base = vs_i_base + NINE_CONST_I_COUNT;
      const unsigned vs_spe_base = vs_b_base + NINE_CONST_B_COUNT / 4u;

      NineConstSlot d = NineVsSlotDecode(0u);
      CHECK(d.region == NINE_SLOT_FLOAT && d.index == 0u);
      d = NineVsSlotDecode(NINE_CONST_F_COUNT - 1u);
      CHECK(d.region == NINE_SLOT_FLOAT && d.index == NINE_CONST_F_COUNT - 1u);
      d = NineVsSlotDecode(vs_i_base);
      CHECK(d.region == NINE_SLOT_INT && d.index == 0u);
      d = NineVsSlotDecode(vs_i_base + NINE_CONST_I_COUNT - 1u);
      CHECK(d.region == NINE_SLOT_INT && d.index == NINE_CONST_I_COUNT - 1u);
      d = NineVsSlotDecode(vs_b_base);
      CHECK(d.region == NINE_SLOT_BOOL && d.index == 0u);
      d = NineVsSlotDecode(vs_b_base + NINE_CONST_B_COUNT / 4u - 1u);
      CHECK(d.region == NINE_SLOT_BOOL &&
            d.index == NINE_CONST_B_COUNT / 4u - 1u);
      d = NineVsSlotDecode(vs_spe_base);
      CHECK(d.region == NINE_SLOT_SPECIAL && d.index == 0u);
      d = NineVsSlotDecode(vs_spe_base + NINE_CONST_VS_SPE_COUNT - 1u);
      CHECK(d.region == NINE_SLOT_SPECIAL &&
            d.index == NINE_CONST_VS_SPE_COUNT - 1u);
      d = NineVsSlotDecode(vs_spe_base + NINE_CONST_VS_SPE_COUNT);
      CHECK(d.region == NINE_SLOT_VOID && d.index == 0u);
      d = NineVsSlotDecode(0xffffffffu);
      CHECK(d.region == NINE_SLOT_VOID && d.index == 0u);

      const unsigned ps_i_base = NINE_CONST_F_PS_COUNT;
      const unsigned ps_b_base = ps_i_base + NINE_CONST_I_COUNT;
      const unsigned ps_spe_base = ps_b_base + NINE_CONST_B_COUNT / 4u;

      d = NinePsSlotDecode(NINE_CONST_F_PS_COUNT - 1u);
      CHECK(d.region == NINE_SLOT_FLOAT &&
            d.index == NINE_CONST_F_PS_COUNT - 1u);
      d = NinePsSlotDecode(ps_i_base);
      CHECK(d.region == NINE_SLOT_INT && d.index == 0u);
      d = NinePsSlotDecode(ps_b_base);
      CHECK(d.region == NINE_SLOT_BOOL && d.index == 0u);
      d = NinePsSlotDecode(ps_spe_base);
      CHECK(d.region == NINE_SLOT_SPECIAL && d.index == 0u);
      d = NinePsSlotDecode(ps_spe_base + NINE_CONST_PS_SPE_COUNT - 1u);
      CHECK(d.region == NINE_SLOT_SPECIAL &&
            d.index == NINE_CONST_PS_SPE_COUNT - 1u);
      d = NinePsSlotDecode(ps_spe_base + NINE_CONST_PS_SPE_COUNT);
      CHECK(d.region == NINE_SLOT_VOID && d.index == 0u);
      d = NinePsSlotDecode(0x7fffffffu);
      CHECK(d.region == NINE_SLOT_VOID && d.index == 0u);
   }

   /* 28. 绘制 2 号入口顶点偏移的适用流：FirstVertexOffset/
    * BaseVertexOffset 按 SDK 注释只作用 stream 0 的非实例流
    * [SDK: um/d3dumddi.h 的 D3DDDIARG_DRAWPRIMITIVE2 与
    * D3DDDIARG_DRAWINDEXEDPRIMITIVE2]。未在开发板上收到过 DrawPrimitive2/
    * DrawIndexedPrimitive2，逐流号 × 逐 Divider 形态核判定，实收形态未验证。 */
   {
      const unsigned indexed = STREAMSOURCE_INDEXEDDATA;
      const unsigned instanced = STREAMSOURCE_INSTANCEDATA;

      for (unsigned stream = 0u; stream < 16u; ++stream) {
         CHECK(StreamDrawOffsetAppliesTo(stream, 0u) == (stream == 0u));
         CHECK(StreamDrawOffsetAppliesTo(stream, indexed | 2u) ==
               (stream == 0u));
         CHECK(!StreamDrawOffsetAppliesTo(stream, instanced | 2u));
         CHECK(!StreamDrawOffsetAppliesTo(stream, indexed | instanced | 2u));
      }
   }

   /* 29. ps<3 像素着色器的输入清单（PsLegacyInputList）。开发板实测：
    * -states 点精灵相的固定功能像素着色器 ps_color_mask=0x01、
    * ps_texcoord_mask=0x0001（大点几何着色器日志行），清单必须是 COLOR0、
    * TEXCOORD0——POSITIONT 顶点着色器漏掉 COLOR0 时四点读回全 0。 */
   {
      PsLegacyInput list[PS_LEGACY_INPUT_MAX];
      unsigned n = PsLegacyInputList(0x01u, 0x0001u, false, list,
                                     PS_LEGACY_INPUT_MAX);
      CHECK(n == 2u);
      CHECK(list[0].kind == PS_INPUT_COLOR && list[0].index == 0u);
      CHECK(list[1].kind == PS_INPUT_TEXCOORD && list[1].index == 0u);

      /* 同一着色器开雾时几何着色器多转发一项雾，排在最后。 */
      n = PsLegacyInputList(0x01u, 0x0001u, true, list, PS_LEGACY_INPUT_MAX);
      CHECK(n == 3u);
      CHECK(list[2].kind == PS_INPUT_FOG && list[2].index == 0u);

      /* 只读常量的着色器：没有输入；开雾也只有雾。 */
      CHECK(PsLegacyInputList(0u, 0u, false, list, PS_LEGACY_INPUT_MAX) == 0u);
      n = PsLegacyInputList(0u, 0u, true, list, PS_LEGACY_INPUT_MAX);
      CHECK(n == 1u && list[0].kind == PS_INPUT_FOG);

      /* v1（镜面色）与 t3：序号按位取，不按出现次序压缩。 */
      n = PsLegacyInputList(0x02u, 0x0008u, false, list, PS_LEGACY_INPUT_MAX);
      CHECK(n == 2u);
      CHECK(list[0].kind == PS_INPUT_COLOR && list[0].index == 1u);
      CHECK(list[1].kind == PS_INPUT_TEXCOORD && list[1].index == 3u);

      /* 掩码全 1：8 个颜色、16 个纹理坐标再加雾，正好 PS_LEGACY_INPUT_MAX 项；
       * 掩码高位（颜色第 8 位起、纹理坐标第 16 位起）不进清单。 */
      n = PsLegacyInputList(0xffffffffu, 0xffffffffu, true, list,
                            PS_LEGACY_INPUT_MAX);
      CHECK(n == PS_LEGACY_INPUT_MAX);
      CHECK(list[7].kind == PS_INPUT_COLOR && list[7].index == 7u);
      CHECK(list[8].kind == PS_INPUT_TEXCOORD && list[8].index == 0u);
      CHECK(list[23].kind == PS_INPUT_TEXCOORD && list[23].index == 15u);
      CHECK(list[24].kind == PS_INPUT_FOG);

      /* 容量不够时截断，不越界写。 */
      PsLegacyInput small[2] = {};
      n = PsLegacyInputList(0x03u, 0x0001u, true, small, 2u);
      CHECK(n == 2u);
      CHECK(small[0].index == 0u && small[1].index == 1u &&
            small[1].kind == PS_INPUT_COLOR);
   }

   /* 30. 混合状态描述的渲染目标范围（BlendRtLayout）。开发板 -states 的 mrt 相
    * 四个 COLORWRITEENABLE 都是 0x0F（探针复位设第 0 个、1～3 是设备缺省），
    * 旧换算在掩码相同时把 max_rt 留 0，开发板实测第 1 个目标读回清屏色
    * 0x00404040；不是双源混合时 max_rt 必须为 3，独立混合只在掩码不同时开。 */
   {
      unsigned max_rt = 99u;
      bool independent = true;
      const unsigned board_mrt[BLEND_RT_COUNT] = { 0x0fu, 0x0fu, 0x0fu, 0x0fu };
      BlendRtLayout(board_mrt, false, &max_rt, &independent);
      CHECK(max_rt == 3u && !independent);

      const unsigned all_off[BLEND_RT_COUNT] = { 0u, 0u, 0u, 0u };
      BlendRtLayout(all_off, false, &max_rt, &independent);
      CHECK(max_rt == 3u && !independent);

      /* 第 0 个与其余任一个不同都开独立混合（探针 writemask 相只写红）。 */
      for (unsigned rt = 0; rt < BLEND_RT_COUNT; ++rt) {
         unsigned masks[BLEND_RT_COUNT] = { 0x0fu, 0x0fu, 0x0fu, 0x0fu };
         masks[rt] = COLORWRITE_RED;
         BlendRtLayout(masks, false, &max_rt, &independent);
         CHECK(max_rt == 3u && independent);
      }

      /* 定义外的位不进 PIPE_MASK（ColorWriteMaskToPipe），只差这些位不算不同。 */
      const unsigned undefined_bits[BLEND_RT_COUNT] = {
         0x0fu, 0xfffffff0u | 0x0fu, 0x0fu, 0x0fu };
      BlendRtLayout(undefined_bits, false, &max_rt, &independent);
      CHECK(max_rt == 3u && !independent);
   }

   /* 31. 顶点着色器翻译键与变体槽。键三段取开发板实发值：两个 HDR
    * 示例一帧里同一个顶点着色器按 position_t=1（POSITIONT 的全屏后勤绘制）
    * 与 0（POSITION 的场景网格）交替，雾与用户裁剪面都是 0。 */
   {
      CHECK(VertexShaderTranslateKey(false, false, 0) == 0u);
      CHECK(VertexShaderTranslateKey(false, true, 0) == 2u);
      CHECK(VertexShaderTranslateKey(true, false, 0) == 1u);
      CHECK(VertexShaderTranslateKey(false, false, 1) == 4u);
      CHECK(VertexShaderTranslateKey(false, false, 0xff) == 0x3fcu);
      /* 掩码只有 8 位，超出的位不进键；空槽的键与任何合法键都不同。 */
      CHECK(VertexShaderTranslateKey(false, false, 0x1ff) == 0x3fcu);
      CHECK(VS_KEY_EMPTY != VertexShaderTranslateKey(false, false, 0));

      /* 一帧 22 次翻译（11 次交替 ×2）全部走缓存后只该真翻两次，其余都是
       * 命中；改前一个槽时每次都要重翻（22 次建 CSO，panfrost 连带重编整份
       * 顶点着色器与它的软件变体）。 */
      unsigned keys[VS_KEY_SLOTS] = { VS_KEY_EMPTY, VS_KEY_EMPTY,
                                      VS_KEY_EMPTY, VS_KEY_EMPTY };
      unsigned recycle = 0;
      unsigned translations = 0;
      for (unsigned i = 0; i < 22; ++i) {
         const bool position_t = (i % 2) == 0;
         const unsigned key = VertexShaderTranslateKey(false, position_t, 0);
         bool hit = false;
         const unsigned slot =
            VertexShaderVariantSlot(keys, VS_KEY_SLOTS, key, &recycle, &hit);
         if (hit)
            continue;
         CHECK(slot < VS_KEY_SLOTS);
         CHECK(keys[slot] == VS_KEY_EMPTY);
         keys[slot] = key;
         translations++;
      }
      CHECK(translations == 2u);
      CHECK(recycle == 0u);
      CHECK(keys[0] == 2u && keys[1] == 0u);

      /* 四个槽都占满后按轮转覆盖最旧的一槽，recycle 依次推进；命中不推进。 */
      unsigned full[VS_KEY_SLOTS] = { 0u, 2u, 1u, 4u };
      unsigned next = 0;
      bool hit = false;
      CHECK(VertexShaderVariantSlot(full, VS_KEY_SLOTS, 2u, &next, &hit) == 1u);
      CHECK(hit && next == 0u);
      CHECK(VertexShaderVariantSlot(full, VS_KEY_SLOTS, 8u, &next, &hit) == 0u);
      CHECK(!hit && next == 1u);
      CHECK(VertexShaderVariantSlot(full, VS_KEY_SLOTS, 12u, &next, &hit) == 1u);
      CHECK(!hit && next == 2u);
      CHECK(VertexShaderVariantSlot(full, VS_KEY_SLOTS, 16u, &next, &hit) == 2u);
      CHECK(!hit && next == 3u);
      CHECK(VertexShaderVariantSlot(full, VS_KEY_SLOTS, 20u, &next, &hit) == 3u);
      CHECK(!hit && next == 0u);
   }

   /* 32. POSITIONT 辅助顶点着色器的缓存键与槽。键取开发板实测值：
    * 视口 640x480、160x120、82x62（逐调用日志的 SetViewport 行），深度范围
    * 0..1（同日志的 SetZRange 行），输入表是 POSITIONT 加后勤绘制读的纹理
    * 坐标（一笔一个纹理与一笔四个纹理两种）。 */
   {
      PositionTVsKey a;
      PositionTVsKey b;
      PositionTVsKey c;
      /* nine 的声明用途编码：POSITIONT=8、TEXCOORD=4，序号乘 15 加到用途上
       * （D3D9NineShader.h 的 NINE_DECLUSAGE_i；本单测只含纯头，按数值写）。 */
      const uint16_t one_texcoord[] = { 8, 4 };
      const uint16_t four_texcoords[] = { 8, 4, 19, 34, 49 };

      PositionTVsKeyInit(&a);
      PositionTVsKeySetViewport(&a, 0.0f, 0.0f, 640.0f, 480.0f);
      PositionTVsKeySetZRange(&a, 0.0f, 1.0f);
      PositionTVsKeySetInputs(&a, one_texcoord, 2);
      PositionTVsKeySetFlags(&a, false, true, false);
      CHECK(a.num_inputs == 2u);

      /* 同一组取值命中；空槽判定与键相等判定一致。 */
      PositionTVsKey same = a;
      CHECK(PositionTVsKeySame(&a, &same));
      CHECK(!PositionTVsKeyIsEmpty(&a));
      PositionTVsKey empty;
      PositionTVsKeyInit(&empty);
      CHECK(PositionTVsKeyIsEmpty(&empty));
      CHECK(!PositionTVsKeySame(&a, &empty));

      /* 视口、深度范围、输入表、标志任一不同都算不同的键。 */
      PositionTVsKeyInit(&b);
      PositionTVsKeySetViewport(&b, 0.0f, 0.0f, 160.0f, 120.0f);
      PositionTVsKeySetZRange(&b, 0.0f, 1.0f);
      PositionTVsKeySetInputs(&b, one_texcoord, 2);
      PositionTVsKeySetFlags(&b, false, true, false);
      CHECK(!PositionTVsKeySame(&a, &b));

      PositionTVsKeyInit(&c);
      PositionTVsKeySetViewport(&c, 0.0f, 0.0f, 640.0f, 480.0f);
      PositionTVsKeySetZRange(&c, 0.0f, 1.0f);
      PositionTVsKeySetInputs(&c, four_texcoords, 5);
      PositionTVsKeySetFlags(&c, false, true, false);
      CHECK(!PositionTVsKeySame(&a, &c));

      PositionTVsKey z = a;
      PositionTVsKeySetZRange(&z, 0.0f, 0.5f);
      CHECK(!PositionTVsKeySame(&a, &z));
      PositionTVsKey fog = a;
      PositionTVsKeySetFlags(&fog, true, true, false);
      CHECK(!PositionTVsKeySame(&a, &fog));
      PositionTVsKey diffuse = a;
      PositionTVsKeySetFlags(&diffuse, false, true, true);
      CHECK(!PositionTVsKeySame(&a, &diffuse));

      /* 哈希：同一键相同，改一个字段就不同（日志按它对账）。 */
      CHECK(PositionTVsKeyHash(&a) == PositionTVsKeyHash(&same));
      CHECK(PositionTVsKeyHash(&a) != PositionTVsKeyHash(&b));
      CHECK(PositionTVsKeyHash(&a) != PositionTVsKeyHash(&empty));

      /* 命中、未命中与空槽：第一笔进 0 槽，第二笔进 1 槽，回头再查第一笔
       * 命中 0 槽且不推进轮转。 */
      PositionTVsKey keys[4];
      for (unsigned i = 0; i < 4; ++i)
         PositionTVsKeyInit(&keys[i]);
      unsigned recycle = 0;
      bool hit = false;
      CHECK(PositionTVsVariantSlot(keys, 4, &a, &recycle, &hit) == 0u);
      CHECK(!hit && recycle == 0u);
      keys[0] = a;
      CHECK(PositionTVsVariantSlot(keys, 4, &b, &recycle, &hit) == 1u);
      CHECK(!hit && recycle == 0u);
      keys[1] = b;
      CHECK(PositionTVsVariantSlot(keys, 4, &a, &recycle, &hit) == 0u);
      CHECK(hit && recycle == 0u);

      /* 四个槽都占满后按轮转覆盖最旧的一槽，recycle 依次推进；命中不推进。 */
      keys[2] = c;
      keys[3] = z;
      CHECK(PositionTVsVariantSlot(keys, 4, &fog, &recycle, &hit) == 0u);
      CHECK(!hit && recycle == 1u);
      keys[0] = fog;
      CHECK(PositionTVsVariantSlot(keys, 4, &diffuse, &recycle, &hit) == 1u);
      CHECK(!hit && recycle == 2u);
      keys[1] = diffuse;
      CHECK(PositionTVsVariantSlot(keys, 4, &a, &recycle, &hit) == 2u);
      CHECK(!hit && recycle == 3u);
      CHECK(PositionTVsVariantSlot(keys, 4, &b, &recycle, &hit) == 3u);
      CHECK(!hit && recycle == 0u);
      CHECK(PositionTVsVariantSlot(keys, 4, &fog, &recycle, &hit) == 0u);
      CHECK(hit && recycle == 0u);

      /* 开发板实测的一帧键集合：九种视口加 160x120 的两种输入表，共 10 个
       * 不同的键；32 槽全部命中后不再新建。 */
      PositionTVsKey frame_keys[10];
      const unsigned viewports[9][2] = {
         { 640, 480 }, { 160, 120 }, { 64, 64 }, { 16, 16 }, { 4, 4 },
         { 1, 1 }, { 162, 122 }, { 82, 62 }, { 80, 60 },
      };
      for (unsigned i = 0; i < 9; ++i) {
         PositionTVsKeyInit(&frame_keys[i]);
         PositionTVsKeySetViewport(&frame_keys[i], 0.0f, 0.0f,
                                   (float)viewports[i][0],
                                   (float)viewports[i][1]);
         PositionTVsKeySetZRange(&frame_keys[i], 0.0f, 1.0f);
         PositionTVsKeySetInputs(&frame_keys[i], one_texcoord, 2);
         PositionTVsKeySetFlags(&frame_keys[i], false, true, false);
      }
      frame_keys[9] = frame_keys[1];
      PositionTVsKeySetInputs(&frame_keys[9], four_texcoords, 5);

      PositionTVsKey cache[POSITION_T_VS_KEY_SLOTS];
      for (unsigned i = 0; i < POSITION_T_VS_KEY_SLOTS; ++i)
         PositionTVsKeyInit(&cache[i]);
      unsigned frame_recycle = 0;
      unsigned created = 0;
      for (unsigned pass = 0; pass < 2; ++pass) {
         for (unsigned i = 0; i < 10; ++i) {
            const unsigned slot = PositionTVsVariantSlot(
               cache, POSITION_T_VS_KEY_SLOTS, &frame_keys[i], &frame_recycle,
               &hit);
            if (hit)
               continue;
            cache[slot] = frame_keys[i];
            created++;
         }
      }
      CHECK(created == 10u);
      CHECK(frame_recycle == 0u);
   }

   /* 33. 像素着色器的翻译键与变体槽。键取开发板实测值：建着色器时
    * 的缺省键 0x00000000/0x00000000/0/0/0，场景里 alpha 测试开关切换后的
    * alpha 键（alpha_test=1、alpha_func=5），后勤绘制的采样类型覆盖
    * 0x2/0x1、0x12/0x3、0x492/0xf（逐调用日志的 translated D3D9 PS 行）。 */
   {
      const unsigned default_alpha = AlphaTestKeyBits(0, 8);
      const unsigned tested_alpha = AlphaTestKeyBits(1, 5);
      CHECK(default_alpha != tested_alpha);

      const PixelShaderTranslateKey a = PixelShaderTranslateKeyBuild(
         0u, default_alpha, 0, 0, 0, 0, 0);
      const PixelShaderTranslateKey b = PixelShaderTranslateKeyBuild(
         0u, tested_alpha, 0, 0, 0, 0, 0);
      CHECK(!PixelShaderTranslateKeyIsEmpty(&a));
      CHECK(!PixelShaderTranslateKeySame(&a, &b));

      PixelShaderTranslateKey empty;
      PixelShaderTranslateKeyInit(&empty);
      CHECK(PixelShaderTranslateKeyIsEmpty(&empty));
      CHECK(!PixelShaderTranslateKeySame(&a, &empty));

      /* 采样类型覆盖与掩码、fetch4 三个位段都进键。 */
      const PixelShaderTranslateKey ov1 = PixelShaderTranslateKeyBuild(
         0u, default_alpha, 0x2u, 0x1u, 0, 0, 0);
      const PixelShaderTranslateKey ov2 = PixelShaderTranslateKeyBuild(
         0u, default_alpha, 0x12u, 0x3u, 0, 0, 0);
      const PixelShaderTranslateKey ov3 = PixelShaderTranslateKeyBuild(
         0u, default_alpha, 0x492u, 0xfu, 0, 0, 0);
      CHECK(!PixelShaderTranslateKeySame(&a, &ov1));
      CHECK(!PixelShaderTranslateKeySame(&ov1, &ov2));
      CHECK(!PixelShaderTranslateKeySame(&ov2, &ov3));
      const PixelShaderTranslateKey f4 = PixelShaderTranslateKeyBuild(
         0u, default_alpha, 0x2u, 0x1u, 1, 0, 0);
      CHECK(!PixelShaderTranslateKeySame(&ov1, &f4));

      /* 命中、未命中、空槽与轮转。 */
      PixelShaderTranslateKey keys[4];
      for (unsigned i = 0; i < 4; ++i)
         PixelShaderTranslateKeyInit(&keys[i]);
      unsigned recycle = 0;
      bool hit = false;
      CHECK(PixelShaderVariantSlot(keys, 4, &a, &recycle, &hit) == 0u);
      CHECK(!hit && recycle == 0u);
      keys[0] = a;
      CHECK(PixelShaderVariantSlot(keys, 4, &b, &recycle, &hit) == 1u);
      CHECK(!hit && recycle == 0u);
      keys[1] = b;
      CHECK(PixelShaderVariantSlot(keys, 4, &a, &recycle, &hit) == 0u);
      CHECK(hit && recycle == 0u);

      keys[2] = ov1;
      keys[3] = ov2;
      CHECK(PixelShaderVariantSlot(keys, 4, &ov3, &recycle, &hit) == 0u);
      CHECK(!hit && recycle == 1u);
      keys[0] = ov3;
      CHECK(PixelShaderVariantSlot(keys, 4, &f4, &recycle, &hit) == 1u);
      CHECK(!hit && recycle == 2u);
      keys[1] = f4;
      CHECK(PixelShaderVariantSlot(keys, 4, &a, &recycle, &hit) == 2u);
      CHECK(!hit && recycle == 3u);
      CHECK(PixelShaderVariantSlot(keys, 4, &b, &recycle, &hit) == 3u);
      CHECK(!hit && recycle == 0u);
      CHECK(PixelShaderVariantSlot(keys, 4, &ov3, &recycle, &hit) == 0u);
      CHECK(hit && recycle == 0u);

      /* 开发板实测的一帧两种键（alpha 开关切换）在四个槽里第二遍全部命中。 */
      PixelShaderTranslateKey cache[PS_KEY_SLOTS];
      for (unsigned i = 0; i < PS_KEY_SLOTS; ++i)
         PixelShaderTranslateKeyInit(&cache[i]);
      unsigned frame_recycle = 0;
      unsigned created = 0;
      for (unsigned pass = 0; pass < 2; ++pass) {
         const PixelShaderTranslateKey *frame[2] = { &a, &b };
         for (unsigned i = 0; i < 2; ++i) {
            const unsigned slot = PixelShaderVariantSlot(
               cache, PS_KEY_SLOTS, frame[i], &frame_recycle, &hit);
            if (hit)
               continue;
            cache[slot] = *frame[i];
            created++;
         }
      }
      CHECK(created == 2u);
      CHECK(frame_recycle == 0u);
   }

   /* 34. SetRenderState 的取值判定（RenderStateValueCheck）。 */
   {
      /* ZENABLE：D3DZBUFFERTYPE 的三个取值、紧邻的 3、FORCE_DWORD 哨兵与
       * 0xFFFFFFFF。USEW 收下并降级为 Z 缓冲。 */
      CHECK(RenderStateValueCheck(RS_ZENABLE, ZB_FALSE) == RS_ACCEPT);
      CHECK(RenderStateValueCheck(RS_ZENABLE, ZB_TRUE) == RS_ACCEPT);
      CHECK(RenderStateValueCheck(RS_ZENABLE, ZB_USEW) == RS_ACCEPT_FALLBACK);
      CHECK(RenderStateValueCheck(RS_ZENABLE, 3u) == RS_INVALID);
      CHECK(RenderStateValueCheck(RS_ZENABLE, ENUM_FORCE_DWORD) == RS_INVALID);
      CHECK(RenderStateValueCheck(RS_ZENABLE, 0xffffffffu) == RS_INVALID);

      /* 四个混合因子状态 × D3DBLEND 的 0～17、18 与 FORCE_DWORD 哨兵：只有
       * BOTHSRCALPHA 族用在 SRCBLEND 以外无效，其余（含双源族）都收下。 */
      const unsigned blend_states[4] = {
         RS_SRCBLEND, RS_DESTBLEND, RS_SRCBLENDALPHA, RS_DESTBLENDALPHA };
      unsigned invalid = 0;
      for (unsigned s = 0; s < 4; ++s) {
         for (unsigned i = 0; i <= 19; ++i) {
            const unsigned value = i == 19 ? ENUM_FORCE_DWORD : i;
            const bool both = value == BLEND_BOTHSRCALPHA ||
                              value == BLEND_BOTHINVSRCALPHA;
            const RenderStateVerdict expect =
               both && blend_states[s] != RS_SRCBLEND ? RS_INVALID : RS_ACCEPT;
            CHECK(RenderStateValueCheck(blend_states[s], value) == expect);
            if (expect == RS_INVALID)
               invalid++;
         }
      }
      CHECK(invalid == 6u);
      CHECK(RenderStateValueCheck(RS_SRCBLEND, BLEND_BOTHSRCALPHA) ==
            RS_ACCEPT);
      CHECK(RenderStateValueCheck(RS_DESTBLEND, BLEND_BOTHINVSRCALPHA) ==
            RS_INVALID);
      CHECK(RenderStateValueCheck(RS_DESTBLENDALPHA, BLEND_SRCCOLOR2) ==
            RS_ACCEPT);
      CHECK(RenderStateValueCheck(RS_SRCBLENDALPHA, BLEND_INVSRCCOLOR2) ==
            RS_ACCEPT);

      /* 开发板实测的状态与取值按原样输入：都不归本判定，处置是收下，与加
       * 这项判定之前相同。164 是 PATCHSEGMENTS，196 与 197 是运行时恢复的
       * 保留槽，15、25、24 是 ALPHATESTENABLE、ALPHAFUNC、ALPHAREF。 */
      CHECK(RenderStateValueCheck(164u, 0x00000000u) == RS_ACCEPT);
      CHECK(RenderStateValueCheck(196u, 0xffffffffu) == RS_ACCEPT);
      CHECK(RenderStateValueCheck(197u, 0xffffffffu) == RS_ACCEPT);
      CHECK(RenderStateValueCheck(15u, 1u) == RS_ACCEPT);
      CHECK(RenderStateValueCheck(25u, 7u) == RS_ACCEPT);
      CHECK(RenderStateValueCheck(24u, 128u) == RS_ACCEPT);

      /* WRAP0～7 是 128～135，WRAP8～15 是 198～205
       * [SDK: shared/d3d9types.h 的 D3DRS_WRAP0、D3DRS_WRAP8]。 */
      const unsigned wrap_values[8] = {
         0u, 1u, 2u, 4u, 8u, 0xfu, 0x10u, 0xffffffffu };
      for (unsigned n = 0; n < 16; ++n) {
         const unsigned state = n < 8 ? 128u + n : 198u + (n - 8u);
         for (unsigned v = 0; v < 8; ++v)
            CHECK(RenderStateValueCheck(state, wrap_values[v]) == RS_ACCEPT);
      }
   }

   /* 35. 双源混合。 */
   {
      CHECK(BlendFactorIsDualSource(BLEND_SRCCOLOR2));
      CHECK(BlendFactorIsDualSource(BLEND_INVSRCCOLOR2));
      for (unsigned value = 0; value <= 15; ++value)
         CHECK(!BlendFactorIsDualSource(value));
      CHECK(!BlendFactorIsDualSource(18u));
      CHECK(!BlendFactorIsDualSource(ENUM_FORCE_DWORD));

      /* 生效因子：没设过的 0 按缺省 ONE/ZERO，alpha 因子跟随颜色因子。 */
      unsigned f[BLEND_FACTOR_COUNT];
      BlendResolveFactors(0u, 0u, 0u, 0u, 0u, f);
      CHECK(f[0] == BLEND_ONE && f[1] == BLEND_ZERO &&
            f[2] == BLEND_ONE && f[3] == BLEND_ZERO);
      /* BOTHSRCALPHA 族先展开，目的因子被改写，alpha 因子跟随展开后的值。 */
      BlendResolveFactors(BLEND_BOTHSRCALPHA, BLEND_ONE, 0u, 0u, 0u, f);
      CHECK(f[0] == BLEND_SRCALPHA && f[1] == BLEND_INVSRCALPHA &&
            f[2] == BLEND_SRCALPHA && f[3] == BLEND_INVSRCALPHA);
      /* 独立 alpha 混合开着才用 alpha 因子；开着但没设过的那个仍然跟随。 */
      BlendResolveFactors(BLEND_SRCALPHA, BLEND_INVSRCALPHA, 0u,
                          BLEND_ONE, BLEND_ZERO, f);
      CHECK(f[2] == BLEND_SRCALPHA && f[3] == BLEND_INVSRCALPHA);
      BlendResolveFactors(BLEND_SRCALPHA, BLEND_INVSRCALPHA, 1u,
                          BLEND_ONE, 0u, f);
      CHECK(f[0] == BLEND_SRCALPHA && f[1] == BLEND_INVSRCALPHA &&
            f[2] == BLEND_ONE && f[3] == BLEND_INVSRCALPHA);

      /* 探针 -states 双源相的状态按原样输入：ALPHABLENDENABLE=1、
       * SRCBLEND=ONE、DESTBLEND=SRCCOLOR2，独立 alpha 混合没开。 */
      BlendResolveFactors(BLEND_ONE, BLEND_SRCCOLOR2, 0u, 0u, 0u, f);
      CHECK(f[0] == BLEND_ONE && f[1] == BLEND_SRCCOLOR2 &&
            f[2] == BLEND_ONE && f[3] == BLEND_SRCCOLOR2);
      CHECK(BlendUsesDualSource(1u, BLEND_ONE, BLEND_SRCCOLOR2, 0u, 0u, 0u));
      /* 按换算出的因子算一遍混合：结果 = 源 × 源因子 + 底色 × 目的因子，
       * SRC1_COLOR 因子取第二个颜色输出。应等于 oC0 + 底色 × oC1。 */
      {
         const float oc0[4] = { 0.25f, 0.125f, 0.0f, 0.5f };
         const float oc1[4] = { 0.5f, 0.25f, 1.0f, 0.5f };
         const float dst[4] = { 0.5f, 0.5f, 0.5f, 1.0f };
         for (unsigned c = 0; c < 4; ++c) {
            const unsigned sf = BlendFactorToPipe(c < 3 ? f[0] : f[2]);
            const unsigned df = BlendFactorToPipe(c < 3 ? f[1] : f[3]);
            const float sfv = sf == PIPE_BLENDFACTOR_ONE ? 1.0f : -1.0f;
            const float dfv = df == PIPE_BLENDFACTOR_SRC1_COLOR ? oc1[c] : -1.0f;
            CHECK(oc0[c] * sfv + dst[c] * dfv == oc0[c] + dst[c] * oc1[c]);
         }
      }

      /* 混合关着时因子不参与运算，不算双源。 */
      CHECK(!BlendUsesDualSource(0u, BLEND_ONE, BLEND_SRCCOLOR2, 0u, 0u, 0u));
      /* 四个因子位置各放一次双源取值。 */
      CHECK(BlendUsesDualSource(1u, BLEND_INVSRCCOLOR2, BLEND_ZERO, 0u, 0u,
                                0u));
      CHECK(BlendUsesDualSource(1u, BLEND_ONE, BLEND_ZERO, 1u,
                                BLEND_SRCCOLOR2, 0u));
      CHECK(BlendUsesDualSource(1u, BLEND_ONE, BLEND_ZERO, 1u, 0u,
                                BLEND_INVSRCCOLOR2));
      /* alpha 因子是双源取值但独立 alpha 混合没开：不生效，不算双源。 */
      CHECK(!BlendUsesDualSource(1u, BLEND_ONE, BLEND_ZERO, 0u,
                                 BLEND_SRCCOLOR2, BLEND_INVSRCCOLOR2));
      /* SRCBLEND 是 BOTHSRCALPHA 时目的因子被展开覆盖，写的双源取值不
       * 生效。 */
      CHECK(!BlendUsesDualSource(1u, BLEND_BOTHSRCALPHA, BLEND_SRCCOLOR2, 0u,
                                 0u, 0u));
      CHECK(!BlendUsesDualSource(1u, BLEND_SRCALPHA, BLEND_INVSRCALPHA, 0u,
                                 0u, 0u));

      /* 双源时只描述第 0 个目标，与写掩码的组合无关：四个相同、全关、
       * 第 0 个不同、第 3 个不同。同样的掩码不是双源时 max_rt 是 3。 */
      const unsigned mask_sets[4][BLEND_RT_COUNT] = {
         { 0x0fu, 0x0fu, 0x0fu, 0x0fu },
         { 0u, 0u, 0u, 0u },
         { COLORWRITE_RED, 0x0fu, 0x0fu, 0x0fu },
         { 0x0fu, 0x0fu, 0x0fu, COLORWRITE_ALPHA },
      };
      for (unsigned i = 0; i < 4; ++i) {
         unsigned max_rt = 99u;
         bool independent = true;
         BlendRtLayout(mask_sets[i], true, &max_rt, &independent);
         CHECK(max_rt == 0u && !independent);
         BlendRtLayout(mask_sets[i], false, &max_rt, &independent);
         CHECK(max_rt == 3u && independent == (i >= 2));
      }
   }

   /* 36. GENERIC 槽：式子、像素着色器的换槽表与顶点一侧的取槽。 */
   {
      unsigned name = 99u, index = 99u;
      const struct {
         unsigned base, usage_index, generic;
      } high[] = {
         { D3D9_VARYING_POSITION, 3u, 37u },
         { D3D9_VARYING_COLOR, 4u, 38u },
         { D3D9_VARYING_BLENDWEIGHT, 2u, 39u },
         { D3D9_VARYING_BLENDINDICES, 2u, 40u },
         { D3D9_VARYING_NORMAL, 2u, 41u },
         { D3D9_VARYING_TANGENT, 1u, 32u },
         { D3D9_VARYING_BINORMAL, 1u, 33u },
         { D3D9_VARYING_TESSFACTOR, 1u, 34u },
         { D3D9_VARYING_DEPTH, 1u, 35u },
         { D3D9_VARYING_DEPTH, 15u, 175u },
      };
      for (unsigned i = 0; i < sizeof(high) / sizeof(high[0]); ++i) {
         CHECK(d3d9_varying_semantic(
                  D3D9_VARYING_USAGE(high[i].base, high[i].usage_index), true,
                  &name, &index));
         CHECK(name == D3D9_VARYING_SEM_GENERIC && index == high[i].generic);
      }
      /* 下标 0 的专用语义与低下标的 GENERIC */
      CHECK(d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_POSITION, 0),
                                  true, &name, &index) &&
            name == D3D9_VARYING_SEM_POSITION && index == 0u);
      CHECK(d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_COLOR, 0),
                                  true, &name, &index) &&
            name == D3D9_VARYING_SEM_COLOR && index == 0u);
      CHECK(d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_COLOR, 1),
                                  true, &name, &index) &&
            name == D3D9_VARYING_SEM_GENERIC &&
            index == D3D9_VARYING_SLOT_COLOR1);
      CHECK(d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_TEXCOORD, 7),
                                  true, &name, &index) &&
            name == D3D9_VARYING_SEM_TEXCOORD && index == 7u);
      CHECK(d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_TEXCOORD, 7),
                                  false, &name, &index) &&
            name == D3D9_VARYING_SEM_GENERIC && index == 7u);
      CHECK(d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_NORMAL, 0),
                                  true, &name, &index) &&
            name == D3D9_VARYING_SEM_GENERIC && index == 21u);
      CHECK(d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_FOG, 0), true,
                                  &name, &index) &&
            name == D3D9_VARYING_SEM_GENERIC && index == D3D9_VARYING_SLOT_FOG);
      CHECK(d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_PSIZE, 0),
                                  true, &name, &index) &&
            name == D3D9_VARYING_SEM_PSIZE);
      /* 做不了 varying 的用途 */
      CHECK(!d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_SAMPLE, 0),
                                   true, &name, &index));
      CHECK(!d3d9_varying_semantic(
               D3D9_VARYING_USAGE(D3D9_VARYING_TEXCOORD, 16), true, &name,
               &index));
      CHECK(!d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_FOG, 1),
                                   true, &name, &index));
      CHECK(!d3d9_varying_semantic(D3D9_VARYING_USAGE(D3D9_VARYING_PSIZE, 1),
                                   true, &name, &index));
      CHECK(!d3d9_varying_semantic(D3D9_VARYING_NONE, true, &name, &index));

      /* ps_3_0 的输入，DCL 次序：七项高下标、与 COLOR1 同落在 8 的 TEXCOORD8、
       * 式子为 31 的 NORMAL1（31 已被先换槽的 TANGENT1 占去）。槽从 31 往下
       * 分：31、30、29、28、27、26、25、24、23。 */
      const uint16_t ps_inputs[] = {
         D3D9_VARYING_USAGE(D3D9_VARYING_TANGENT, 1),
         D3D9_VARYING_USAGE(D3D9_VARYING_BINORMAL, 1),
         D3D9_VARYING_USAGE(D3D9_VARYING_NORMAL, 2),
         D3D9_VARYING_USAGE(D3D9_VARYING_DEPTH, 1),
         D3D9_VARYING_USAGE(D3D9_VARYING_COLOR, 4),
         D3D9_VARYING_USAGE(D3D9_VARYING_BLENDWEIGHT, 2),
         D3D9_VARYING_USAGE(D3D9_VARYING_BLENDINDICES, 2),
         D3D9_VARYING_USAGE(D3D9_VARYING_TEXCOORD, 8),
         D3D9_VARYING_USAGE(D3D9_VARYING_NORMAL, 1),
      };
      const unsigned ps_count = sizeof(ps_inputs) / sizeof(ps_inputs[0]);
      struct d3d9_varying_map map;
      d3d9_varying_map_init(&map);
      unsigned slots[sizeof(ps_inputs) / sizeof(ps_inputs[0])];
      uint32_t seen = 0;
      for (unsigned i = 0; i < ps_count; ++i) {
         CHECK(d3d9_varying_semantic(ps_inputs[i], true, &name, &index) &&
               name == D3D9_VARYING_SEM_GENERIC);
         slots[i] = d3d9_varying_map_add_input(&map, ps_inputs[i], index);
         CHECK(slots[i] < D3D9_VARYING_GENERIC_SLOTS);
         CHECK(slots[i] == 31u - i);
         CHECK(!(seen & (1u << (slots[i] & 31u))));
         CHECK(!d3d9_varying_slot_reserved(slots[i]));
         seen |= 1u << (slots[i] & 31u);
      }
      CHECK(map.used == seen);
      CHECK(map.count == ps_count);
      /* 顶点一侧按同一张表取到同样的槽 */
      for (unsigned i = 0; i < ps_count; ++i) {
         CHECK(d3d9_varying_semantic(ps_inputs[i], true, &name, &index));
         CHECK(d3d9_varying_output_slot(&map, ps_inputs[i], index) == slots[i]);
      }
      /* 像素着色器不读的输出：高下标的 TANGENT2 丢掉；POSITION2 的式子 27 落在
       * 分给 COLOR4 的槽上，丢掉；TEXCOORD15 与点大小副本同槽，丢掉；COLOR1、
       * FOG 与 TEXCOORD9 照式子 */
      CHECK(d3d9_varying_output_slot(
               &map, D3D9_VARYING_USAGE(D3D9_VARYING_TANGENT, 2), 42u) ==
            D3D9_VARYING_DROP);
      CHECK(d3d9_varying_output_slot(
               &map, D3D9_VARYING_USAGE(D3D9_VARYING_POSITION, 2), 27u) ==
            D3D9_VARYING_DROP);
      CHECK(d3d9_varying_output_slot(
               &map, D3D9_VARYING_USAGE(D3D9_VARYING_TEXCOORD, 15), 15u) ==
            D3D9_VARYING_DROP);
      CHECK(d3d9_varying_output_slot(
               &map, D3D9_VARYING_USAGE(D3D9_VARYING_COLOR, 1),
               D3D9_VARYING_SLOT_COLOR1) == D3D9_VARYING_SLOT_COLOR1);
      CHECK(d3d9_varying_output_slot(
               &map, D3D9_VARYING_USAGE(D3D9_VARYING_FOG, 0),
               D3D9_VARYING_SLOT_FOG) == D3D9_VARYING_SLOT_FOG);
      CHECK(d3d9_varying_output_slot(
               &map, D3D9_VARYING_USAGE(D3D9_VARYING_TEXCOORD, 9), 9u) == 9u);

      /* 第十个输入 TEXCOORD9 照式子；表里第十项换到 22；再要换槽的一项回 DROP */
      CHECK(d3d9_varying_map_add_input(
               &map, D3D9_VARYING_USAGE(D3D9_VARYING_TEXCOORD, 9), 9u) == 9u);
      CHECK(d3d9_varying_map_add_input(
               &map, D3D9_VARYING_USAGE(D3D9_VARYING_DEPTH, 2), 45u) == 22u);
      CHECK(d3d9_varying_map_add_input(
               &map, D3D9_VARYING_USAGE(D3D9_VARYING_DEPTH, 3), 55u) ==
            D3D9_VARYING_DROP);

      /* 空表（ps<3、没有高下标输入的 ps_3_0、固定功能）：照式子，高下标与保留槽
       * 冲突的丢掉；NULL 同空表 */
      struct d3d9_varying_map empty;
      d3d9_varying_map_init(&empty);
      CHECK(d3d9_varying_output_slot(
               &empty, D3D9_VARYING_USAGE(D3D9_VARYING_NORMAL, 0), 21u) == 21u);
      CHECK(d3d9_varying_output_slot(
               NULL, D3D9_VARYING_USAGE(D3D9_VARYING_NORMAL, 1), 31u) == 31u);
      CHECK(d3d9_varying_output_slot(
               &empty, D3D9_VARYING_USAGE(D3D9_VARYING_TANGENT, 1), 32u) ==
            D3D9_VARYING_DROP);
      CHECK(d3d9_varying_output_slot(
               NULL, D3D9_VARYING_USAGE(D3D9_VARYING_TEXCOORD, 8), 8u) ==
            D3D9_VARYING_DROP);
      CHECK(!d3d9_varying_map_equal(&map, &empty));

      /* 只有低下标输入的 ps_3_0（NORMAL0、COLOR1、FOG）：表里没有换槽的项，各项
       * 照式子 */
      struct d3d9_varying_map low;
      d3d9_varying_map_init(&low);
      CHECK(d3d9_varying_map_add_input(
               &low, D3D9_VARYING_USAGE(D3D9_VARYING_NORMAL, 0), 21u) == 21u);
      CHECK(d3d9_varying_map_add_input(
               &low, D3D9_VARYING_USAGE(D3D9_VARYING_COLOR, 1), 8u) == 8u);
      CHECK(d3d9_varying_map_add_input(
               &low, D3D9_VARYING_USAGE(D3D9_VARYING_FOG, 0), 16u) == 16u);
      CHECK(low.count == 0u &&
            low.used == ((1u << 21) | (1u << 8) | (1u << 16)));

      /* 换槽表进 POSITIONT 顶点着色器的键：表不同的两把键不相等 */
      PositionTVsKey ka, kb;
      PositionTVsKeyInit(&ka);
      PositionTVsKeyInit(&kb);
      PositionTVsKeySetVaryingMap(&ka, &map);
      PositionTVsKeySetVaryingMap(&kb, NULL);
      CHECK(!PositionTVsKeySame(&ka, &kb));
      PositionTVsKeySetVaryingMap(&kb, &map);
      CHECK(PositionTVsKeySame(&ka, &kb));
   }

   if (g_failures) {
      fprintf(stderr, "D3D9StateConvert_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("D3D9StateConvert_test: OK\n");
   return 0;
}
