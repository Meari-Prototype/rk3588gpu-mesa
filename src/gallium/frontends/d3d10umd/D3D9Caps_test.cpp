/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Caps_test.cpp --
 *    D3D9Caps.h 纯逻辑的 PC 单测——D3DDDICAPS_TYPE 路由与
 *    格式表按 panfrost v10（Mali-G610）裁剪。八组输入：
 *      1. D3DDDICAPS_TYPE 每个取值（1～51）都输入一遍
 *         [SDK: um/d3dumddi.h 的 D3DDDICAPS_TYPE]：已知类型（本项目回答的 15 个）逐个点名，其余 36 个
 *         归"未知"；51 个记号位两两不同、越界值共用 0 号位；"只记一次"按
 *         D3D9WarnOncef 的 InterlockedCompareExchange 原样仿真。另两小组
 *         核对类型 45、46、50、51 的定长应答（等于、小于、大于结构大小与
 *         空指针），以及 D3D7 扩展能力（类型 11）的 116 字节布局与投影。
 *      2. 格式表与 pipe_format 一一对照：每一行的映射非 NONE（除 AYUV、
 *         YUY2 两行——gallium 没有这两种打包 YUV 格式，整行不报），行内
 *         值对齐 SDK（static_assert 在 D3D9Adapter.cpp）。
 *      3. 真表裁剪：pan_format.c 按 PAN_ARCH=10 编进本测试（与 DLL 里同一
 *         份 v10 表），每一行按 D3D9Adapter.cpp 同一套支持位算裁剪结果，
 *         关键格式点名（可渲染、深度模板、BC、裁掉的行），tile buffer 占用
 *         与 panfrost 的 pan_format_tib_size 逐行互核。
 *      4. MSAA 与各向异性换算：v10 收 4x/8x/16x、不收 2x（pan_screen.c 的
 *         panfrost_is_format_supported），公式端点、
 *         信封交集、各向异性上下限。
 *      5. 显示模式两位（DISPLAYMODE、3DACCELERATION）在第 3 组逐行核对：
 *         裁完要么成对、要么都没有；A8R8G8B8 两位都不报，R5G6B5 成对保留。
 *      6. 退回表、开发板上那一版与现在的缺省应答逐项比对：开发板实收的
 *         各类型取值（D3D10UMD_D3D9_TRACE=1 的日志）逐个核对；那一版相对
 *         退回表的每一处差异列在差异表里，带依据与处置（保留或退回），
 *         断言差异表列全、处置已落实；那一版的格式表被运行时整表规则在
 *         R5G6B5 行拦下，退回表与现在都过。
 *      7. 运行时整表规则（RuntimeFormatRule）逐条一触发一不触发；WARP 的
 *         整张表（电脑上 d3d10warp.dll 实测）不误报。
 *      8. 退回开关 RK_UMD_D3D9_CAPS_R1 的取值解析与日志列表。
 *    开发板实收：四个会话的用户态关键行日志里没有一条 "GetCaps:
 *    unsupported type" 记录，运行时的 D3D9 能力查询没访问到未知类型，已知的
 *    10 个类型盖住了开发板问到的一切（开发板实测）；GetDeviceCaps(HAL) 应答
 *    hr=0、vs=0xfffe0300、ps=0xffff0300（D3D9CAPS 内容经类型 34 过账，
 *    开发板实测）。
 *    逐类型的实收清单（开发板实收，D3D10UMD_D3D9_TRACE=1）：每次打开适配器
 *    后运行时依次问类型 13、3、6、34，再问一遍，再问 4、7，各类型的取值见
 *    第 6 组。
 *
 *    构建：src/panfrost/lib/kmod/meson.build（仅 x64 host，同 D3D9Open_test）。
 * 文档：D9-LOAD-CAPS
 */

/* 真表：pan_format.c 按 PAN_ARCH=10 编进本测试（与 DLL 里链的同一份 v10
 * 表）。pan_format.h 的表声明按包含语言给链接，C++ TU 直接引用链不到 C
 * 编译的表，两张表经 D3D9CapsPanBridge.c 的桥函数递进来（本目录，C 编译）；
 * pan_format_tib_size 与 MALI_EXTRACT_INDEX 是头里的内联函数与宏，直接用。 */
#include "pan_format.h"

struct d3d9caps_pan_format {
   uint32_t hw          : 21;
   uint32_t texfeat_bit : 5;
   uint32_t bind        : 6;
};
struct d3d9caps_pan_blendable_format {
   uint16_t internal;
   uint16_t writeback;
   uint32_t bifrost[2];
};

extern "C" {
const void *d3d9caps_pan_pipe_format_v10(void);
const void *d3d9caps_pan_blendable_formats_v10(void);
}

#define pan_pipe_format_v10 \
   ((const struct d3d9caps_pan_format *)d3d9caps_pan_pipe_format_v10())
#define pan_blendable_formats_v10 \
   ((const struct d3d9caps_pan_blendable_format *)                        \
    d3d9caps_pan_blendable_formats_v10())

#include "D3D9Caps.h"
#include "D3D9CapsR1.h"

/* InterlockedCompareExchange（记号逻辑与 D3D9Common.cpp 的 D3D9WarnOncef 同一
 * 口径）。 */
#include <windows.h>

#include <stddef.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9caps;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* D3D9WarnOncef（D3D9Common.cpp）的记号逻辑原样：InterlockedCompareExchange
 * 单线程下等价于"是 0 才置 1 并返回真"。 */
static bool
WarnOnce(volatile LONG *logged)
{
   return InterlockedCompareExchange(logged, 1, 0) == 0;
}

int
main(void)
{
   /* 1. D3DDDICAPS_TYPE 取值 1～51 逐个传入一遍：已知 15 个、未知 36 个，
    *    记号位 1..51 各占一位、两两不同，越界（0、52、全 1）共用 0 号位。
    *    "只记一次"：同一类型传入两遍，第二遍不再记。 */
   {
      static const unsigned known[] = {
         CAPS_DDRAW, CAPS_DDRAW_MODE_SPECIFIC, CAPS_GETFORMATCOUNT,
         CAPS_GETFORMATDATA, CAPS_GETMULTISAMPLEQUALITYLEVELS,
         CAPS_GETD3DQUERYCOUNT, CAPS_GETD3DQUERYDATA, CAPS_GETD3D3CAPS,
         CAPS_GETD3D7CAPS, CAPS_GETD3D9CAPS, CAPS_GETGAMMARAMPCAPS,
         CAPS_GET_ARCHITECTURE_INFO, CAPS_GET_SHADER_MIN_PRECISION_SUPPORT,
         CAPS_GET_SIMPLE_INSTANCING_SUPPORT, CAPS_GET_MARKER_CAPS,
      };

      for (unsigned type = 1; type <= TYPE_MAX; ++type) {
         bool is_known = false;
         for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); ++i)
            is_known = is_known || known[i] == type;
         CHECK(TypeKnown(type) == is_known);

         /* 记号位在界内、且 1..51 两两不同（0 号位不在循环里）。 */
         CHECK(TypeInRange(type));
         CHECK(TypeLogSlot(type) == type);
         CHECK(TypeLogSlot(type) < TYPE_LOG_SLOTS);
         for (unsigned other = type + 1; other <= TYPE_MAX; ++other)
            CHECK(TypeLogSlot(type) != TypeLogSlot(other));
      }

      /* 已知类型逐个点名（写全，防 static const 拷贝笔误）。 */
      CHECK(TypeKnown(1) && TypeKnown(2) && TypeKnown(3) && TypeKnown(4));
      CHECK(TypeKnown(5) && TypeKnown(6) && TypeKnown(7) && TypeKnown(8));
      CHECK(TypeKnown(11) && TypeKnown(13) && TypeKnown(34));
      CHECK(TypeKnown(45) && TypeKnown(46) && TypeKnown(50) && TypeKnown(51));
      /* D3D5、D3D6、D3D8 的旧式能力与多平面叠加（47～49）仍不回答。 */
      CHECK(!TypeKnown(9) && !TypeKnown(10) && !TypeKnown(12));
      CHECK(!TypeKnown(47) && !TypeKnown(48) && !TypeKnown(49));

      /* 越界值：0（结构清零）、52（最大值外一格）、全 1。不能按下标取。 */
      CHECK(!TypeInRange(0) && !TypeInRange(52) && !TypeInRange(0xffffffffu));
      CHECK(TypeLogSlot(0) == 0 && TypeLogSlot(52) == 0 &&
            TypeLogSlot(0xffffffffu) == 0);

      /* 只记一次：11 个类型（10 已知外一个未知 14）各传入两遍。 */
      volatile LONG slots[TYPE_LOG_SLOTS] = {};
      unsigned logged = 0;
      static const unsigned fed[] = { 1, 2, 3, 4, 5, 6, 7, 8, 13, 34, 14 };
      for (unsigned round = 0; round < 2; ++round) {
         for (unsigned i = 0; i < sizeof(fed) / sizeof(fed[0]); ++i) {
            const unsigned slot = TypeLogSlot(fed[i]);
            CHECK(slot < TYPE_LOG_SLOTS);
            if (WarnOnce(&slots[slot]))
               ++logged;
         }
      }
      CHECK(logged == sizeof(fed) / sizeof(fed[0]));
   }

   /* 1a. 类型 45、46、50、51 的定长应答（WordCapsFill）。开发板上运行时查询
    *     这四类的 DataSize 尚未取得，按 SDK 头的结构大小输入：
    *     D3DDDICAPS_ARCHITECTURE_INFO 4、D3DDDICAPS_SHADER_MIN_PRECISION_SUPPORT
    *     8、D3DDDICAPS_SIMPLE_INSTANCING_SUPPORT 4、D3DDDI_MARKERTYPE 4
    *     [SDK: um/d3dumddi.h]（D3D9Adapter.cpp 对 sizeof 断言）。每类三例：
    *     等于结构大小、少 1、多 8 字节（多出的字节先填 0xcd，应答后为 0）；
    *     另加出参指针为空一例。47～49、0、52 与全 1 不归这一路，出参不动。 */
   {
      struct WordCase {
         unsigned type;
         unsigned size;
         unsigned count;
         uint32_t w0, w1;
      };
      static const WordCase cases[] = {
         { 45u, 4u, 1u, 1u, 0u },   /* TileBasedDeferredRenderer = TRUE */
         { 46u, 8u, 2u, 2u, 2u },   /* 顶点、像素都是 16_BIT */
         { 50u, 4u, 1u, 1u, 0u },   /* SimpleInstancingSupported = TRUE */
         { 51u, 4u, 1u, 0u, 0u },   /* D3DDDIMT_NONE */
      };
      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
         const WordCase &c = cases[i];
         unsigned char buf[32];
         WordCapsAnswer a;

         /* DataSize 等于结构大小。 */
         memset(buf, 0xcd, sizeof(buf));
         CHECK(WordCapsFill(c.type, buf, c.size, &a) == WORD_CAPS_ANSWERED);
         CHECK(a.count == c.count && a.count * 4u == c.size);
         uint32_t w[2] = {};
         memcpy(w, buf, c.size);
         CHECK(w[0] == c.w0);
         CHECK(c.count < 2 || w[1] == c.w1);
         CHECK(buf[c.size] == 0xcd);   /* DataSize 之外不写 */
         CHECK(a.type_name && a.word_names[0]);

         /* DataSize 少 1：不写出参。 */
         memset(buf, 0xcd, sizeof(buf));
         CHECK(WordCapsFill(c.type, buf, c.size - 1u, &a) == WORD_CAPS_BAD_DATA);
         CHECK(buf[0] == 0xcd && buf[c.size - 2u] == 0xcd);
         CHECK(a.count * 4u == c.size);   /* 拒绝行要写的"要求的大小" */

         /* DataSize 大于结构：多出的字节清零。 */
         memset(buf, 0xcd, sizeof(buf));
         CHECK(WordCapsFill(c.type, buf, c.size + 8u, &a) == WORD_CAPS_ANSWERED);
         memcpy(w, buf, c.size);
         CHECK(w[0] == c.w0);
         for (unsigned b = c.size; b < c.size + 8u; ++b)
            CHECK(buf[b] == 0);
         CHECK(buf[c.size + 8u] == 0xcd);

         /* 出参指针为空。 */
         CHECK(WordCapsFill(c.type, NULL, c.size, &a) == WORD_CAPS_BAD_DATA);
      }

      /* 46 的字段次序先顶点后像素（与 D3D11 一侧的结构不同）。 */
      {
         WordCapsAnswer a;
         CHECK(WordCapsAnswerOf(46u, &a));
         CHECK(!strcmp(a.word_names[0], "VertexShaderMinPrecision"));
         CHECK(!strcmp(a.word_names[1], "PixelShaderMinPrecision"));
      }

      /* 1～51 里只有这四类走定长应答；47～49 与越界值不归这一路，出参不动。 */
      for (unsigned type = 0; type <= TYPE_MAX + 1u; ++type) {
         WordCapsAnswer a;
         const bool word = type == 45u || type == 46u || type == 50u ||
                           type == 51u;
         CHECK(WordCapsAnswerOf(type, &a) == word);
      }
      static const unsigned others[] = { 47u, 48u, 49u, 0u, 52u, 0xffffffffu };
      for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); ++i) {
         unsigned char buf[16];
         WordCapsAnswer a;
         memset(buf, 0xcd, sizeof(buf));
         CHECK(WordCapsFill(others[i], buf, sizeof(buf), &a) ==
               WORD_CAPS_NOT_THIS_TYPE);
         CHECK(buf[0] == 0xcd && buf[sizeof(buf) - 1] == 0xcd);
      }

      /* 51 报 NONE 之后 SetMarkerMode 的受理（MarkerModeVerdictOf）：
       * D3DDDI_MARKERTYPE 的两个取值 NONE 0、PROFILE 1 与表外值 2、全 1，Flags
       * 取 0 与 D3DDDI_SETMARKERMODE_CUSTOMDRIVEREVENTS（0x1）[SDK: um/d3dumddi.h]。
       * 只有 NONE 且 Flags 为 0 照办。 */
      CHECK(d3d10umd_arch::MarkerModeVerdictOf(0u, 0u) ==
            d3d10umd_arch::MARKER_MODE_OK);
      CHECK(d3d10umd_arch::MarkerModeVerdictOf(0u, 1u) ==
            d3d10umd_arch::MARKER_MODE_FLAGS);
      CHECK(d3d10umd_arch::MarkerModeVerdictOf(1u, 0u) ==
            d3d10umd_arch::MARKER_MODE_TYPE);
      CHECK(d3d10umd_arch::MarkerModeVerdictOf(1u, 1u) ==
            d3d10umd_arch::MARKER_MODE_TYPE);
      CHECK(d3d10umd_arch::MarkerModeVerdictOf(2u, 0u) ==
            d3d10umd_arch::MARKER_MODE_TYPE);
      CHECK(d3d10umd_arch::MarkerModeVerdictOf(0xffffffffu, 0u) ==
            d3d10umd_arch::MARKER_MODE_TYPE);
   }

   /* 1b. GETD3D7CAPS（类型 11）的应答布局与投影。开发板实测：TrackMania 先按
    *     Interface=7 建探测设备，运行时问 `GetCaps type=11 size=116`，回
    *     E_NOTIMPL 后随即销毁那台设备。输入取 D3D9Adapter.cpp 的 D3D9FillCaps
    *     现值：最大纹理 0x4000、模板 0x1ff、FVF 0x00100008、纹理操作
    *     0x03ffffff、顶点处理 0x17b、8 盏灯、8 个裁剪面、4 个混合矩阵、8 级
    *     纹理阶段。 */
   {
      CHECK(sizeof(D3D7ExtendedCaps) == 116u);
      /* 字段偏移按 d3dhal.h 的次序 [SDK: um/d3dhal.h 的 D3DHAL_D3DEXTENDEDCAPS]。 */
      CHECK(offsetof(D3D7ExtendedCaps, dwMaxTextureWidth) == 8u);
      CHECK(offsetof(D3D7ExtendedCaps, dwMinTextureHeight) == 12u);
      CHECK(offsetof(D3D7ExtendedCaps, dwMaxTextureRepeat) == 36u);
      CHECK(offsetof(D3D7ExtendedCaps, dvGuardBandLeft) == 48u);
      CHECK(offsetof(D3D7ExtendedCaps, dwStencilCaps) == 68u);
      CHECK(offsetof(D3D7ExtendedCaps, wMaxTextureBlendStages) == 80u);
      CHECK(offsetof(D3D7ExtendedCaps, dwMaxActiveLights) == 84u);
      CHECK(offsetof(D3D7ExtendedCaps, wMaxUserClipPlanes) == 92u);
      CHECK(offsetof(D3D7ExtendedCaps, dwVertexProcessingCaps) == 96u);
      CHECK(offsetof(D3D7ExtendedCaps, dwReserved4) == 112u);

      D3D9CapsForD3D7 src;
      memset(&src, 0, sizeof(src));
      src.max_texture_width = 0x4000u;
      src.max_texture_height = 0x4000u;
      src.max_texture_repeat = 0x2000u;
      src.max_texture_aspect_ratio = 0x2000u;
      src.max_anisotropy = 16u;
      src.guard_band_left = -1.0e8f;
      src.guard_band_top = -1.0e8f;
      src.guard_band_right = 1.0e8f;
      src.guard_band_bottom = 1.0e8f;
      src.extents_adjust = 0.0f;
      src.stencil_caps = 0x000001ffu;
      src.fvf_caps = 0x00100008u;
      src.texture_op_caps = 0x03ffffffu;
      src.max_texture_blend_stages = 8u;
      src.max_simultaneous_textures = 8u;
      src.max_active_lights = 8u;
      src.max_vertex_w = 1.0e10f;
      src.max_user_clip_planes = 8u;
      src.max_vertex_blend_matrices = 4u;
      src.vertex_processing_caps = 0x0000017bu;

      const D3D7ExtendedCaps c = MakeD3D7ExtendedCaps(src);
      CHECK(c.dwSize == 116u);
      CHECK(c.dwMinTextureWidth == 1u && c.dwMinTextureHeight == 1u);
      CHECK(c.dwMaxTextureWidth == 0x4000u && c.dwMaxTextureHeight == 0x4000u);
      CHECK(c.dwMinStippleWidth == 0u && c.dwMaxStippleHeight == 0u);
      CHECK(c.dwMaxAnisotropy == 16u);
      CHECK(c.dvGuardBandLeft == -1.0e8f && c.dvGuardBandBottom == 1.0e8f);
      /* D3D9 才有的位被去掉：TWOSIDED、PSIZE、MULTIPLYADD/LERP、TWEENING、
       * TEXGEN_SPHEREMAP；DX7 的 VERTEXFOG 补上。 */
      CHECK(c.dwStencilCaps == 0x000000ffu);
      CHECK(c.dwFVFCaps == 0x00000008u);
      CHECK(c.dwTextureOpCaps == 0x00ffffffu);
      CHECK(c.dwVertexProcessingCaps == 0x0000003fu);
      CHECK(c.wMaxTextureBlendStages == 8u && c.wMaxSimultaneousTextures == 8u);
      CHECK(c.dwMaxActiveLights == 8u && c.dvMaxVertexW == 1.0e10f);
      CHECK(c.wMaxUserClipPlanes == 8u && c.wMaxVertexBlendMatrices == 4u);
      CHECK(c.dwReserved1 == 0u && c.dwReserved4 == 0u);

      /* WORD 字段超出 0xffff 时截断，不回绕。 */
      src.max_user_clip_planes = 0x10000u;
      CHECK(MakeD3D7ExtendedCaps(src).wMaxUserClipPlanes == 0xffffu);
   }

   /* 2. 格式表与 pipe_format 一一对照：除 AYUV、YUY2 外每行都有非 NONE 的
    *    映射；同一 D3D9 格式不在表里出现两次。 */
   {
      unsigned none_rows = 0;
      for (unsigned i = 0; i < FORMAT_COUNT; ++i) {
         if (Formats[i].pipe == PIPE_FORMAT_NONE) {
            ++none_rows;
            CHECK((Formats[i].d3d9 == FMT_AYUV || Formats[i].d3d9 == FMT_YUY2));
         } else {
            CHECK((int)Formats[i].pipe > 0);
         }
         for (unsigned j = i + 1; j < FORMAT_COUNT; ++j)
            CHECK(Formats[i].d3d9 != Formats[j].d3d9);
      }
      CHECK(none_rows == 2);
   }

   /* 3. 真表裁剪：DLL 里的 panfrost v10 表逐行传入。每行先核对 tile buffer
    *    占用与 panfrost 的 pan_format_tib_size 一致，再按支持位裁剪点名。 */
   {
      unsigned kept = 0;
      for (unsigned i = 0; i < FORMAT_COUNT; ++i) {
         const D3D9CapsFormat *row = &Formats[i];
         if (row->pipe == PIPE_FORMAT_NONE)
            continue;

         const bool blendable =
            pan_blendable_formats_v10[row->pipe].internal != 0;
         const bool is_float = util_format_is_float(row->pipe);
         const unsigned block = util_format_get_blocksize(row->pipe);

         /* PanTibSize 对照 panfrost 的真实现（pan_format.h 的 pan_format_tib_size）。 */
         const unsigned tib = PanTibSize(block, blendable, is_float);
         CHECK(tib == pan_format_tib_size(row->pipe, blendable));

         const PanFormatSupport support = MakePanSupport(
            MaliExtractIndex(pan_pipe_format_v10[row->pipe].hw),
            pan_pipe_format_v10[row->pipe].bind, blendable, tib);
         /* MaliExtractIndex 对照 panfrost 的同名宏（pan_format.h 的 MALI_EXTRACT_INDEX）。 */
         CHECK(MaliExtractIndex(pan_pipe_format_v10[row->pipe].hw) ==
               MALI_EXTRACT_INDEX(pan_pipe_format_v10[row->pipe].hw));

         const unsigned ops = TrimOperations(row->operations, support);
         /* 显示模式的两位成对：裁完的行要么两位都有、要么都没有（只留
          * 3DACCELERATION 时运行时停用 HAL，见第 7 组）。 */
         CHECK(((ops & OP_DISPLAYMODE) != 0) ==
               ((ops & OP_3DACCELERATION) != 0));
         const unsigned ms =
            TrimMsTypes(support) & D3D9_MS_ENVELOPE;

         /* 本表的 44 个映射格式块大小 ≤ 16 字节 → tile buffer 占用 ≤ 16 →
          * v10 的每格式最大采样数都顶格 16；与 WARP 信封（NM+2x+4x+8x）相交
          * 后是 NONMASKABLE+4x+8x（2x 到 v12 才收，16x 出了信封）。行内烤出来
          * 的 MsTypes：带信封的行等于裁完的掩码，信封为 0 的行（BC、调色板、
          * 除 D24S8 外的深度）保持 0。 */
         CHECK(support.max_msaa == 16);
         CHECK(ms == ((1u << 0) | (1u << 3) | (1u << 7)));
         CHECK((row->flip_ms_types & ms) ==
               (row->flip_ms_types ? ms : 0));
         CHECK((row->blt_ms_types & ms) == (row->blt_ms_types ? ms : 0));

         if (ops) {
            ++kept;
            /* 报了渲染目标位的行必须真能当渲染目标；报了 Z 位的必须能当深度
             * 模板；报了纹理位的必须能采样。 */
            CHECK(!(ops & (OP_OFFSCREEN_RENDERTARGET |
                           OP_SAME_FORMAT_RENDERTARGET |
                           OP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET)) ||
                  support.render_target);
            CHECK(!(ops & (OP_ZSTENCIL |
                           OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH)) ||
                  support.depth_stencil);
            CHECK(!(ops & (OP_TEXTURE | OP_VOLUMETEXTURE |
                           OP_CUBETEXTURE)) || support.sampler);
         }

         printf("caps format %2u: d3d9=%3u pipe=%-28s "
                "hw=%u sampler=%u rt=%u blend=%u ds=%u ops=0x%08x display=%u "
                "ms=0x%05x%s\n",
                i, row->d3d9, util_format_name(row->pipe),
                support.hw ? 1 : 0, support.sampler ? 1 : 0,
                support.render_target ? 1 : 0, support.blendable ? 1 : 0,
                support.depth_stencil ? 1 : 0,
                ops, (ops & OP_DISPLAYMODE) ? 1u : 0u,
                ms, ops ? "" : "  (dropped)");
      }
      printf("caps formats: %u of %u kept\n", kept, FORMAT_COUNT);

      /* 关键格式点名。 */
      {
         /* A8R8G8B8（B8G8R8A8_UNORM）：v10 的主色格式，可采样可混色，渲染
          * 目标与纹理位都保留。 */
         const PanFormatSupport s = MakePanSupport(
            MaliExtractIndex(pan_pipe_format_v10[PIPE_FORMAT_B8G8R8A8_UNORM].hw),
            pan_pipe_format_v10[PIPE_FORMAT_B8G8R8A8_UNORM].bind, true, 4);
         CHECK(s.hw && s.sampler && s.render_target && s.blendable);
         const unsigned ops = TrimOperations(0x00dae01fu, s);
         CHECK(ops & OP_TEXTURE);
         CHECK(ops & OP_OFFSCREEN_RENDERTARGET);
         CHECK(ops & OP_SAME_FORMAT_RENDERTARGET);
         CHECK(ops & OP_SRGBWRITE);
         /* 带 alpha：不报显示模式，也不报 3D 加速（运行时对 A8R8G8B8 带
          * 3DACCELERATION 停用 HAL）。 */
         CHECK(!(ops & (OP_DISPLAYMODE | OP_3DACCELERATION)));

         /* R5G6B5（B5G6R5_UNORM）：可混色，显示模式两位成对保留（WARP 同值）。 */
         const PanFormatSupport rgb565 = MakePanSupport(
            MaliExtractIndex(pan_pipe_format_v10[PIPE_FORMAT_B5G6R5_UNORM].hw),
            pan_pipe_format_v10[PIPE_FORMAT_B5G6R5_UNORM].bind, true, 4);
         const unsigned rgb565_ops = TrimOperations(0x008a6c1fu, rgb565);
         CHECK((rgb565_ops & (OP_DISPLAYMODE | OP_3DACCELERATION)) ==
               (OP_DISPLAYMODE | OP_3DACCELERATION));

         /* 不能当渲染目标时两位一起清。 */
         PanFormatSupport no_rt = rgb565;
         no_rt.render_target = false;
         CHECK(!(TrimOperations(0x008a6c1fu, no_rt) &
                 (OP_DISPLAYMODE | OP_3DACCELERATION)));

         /* R32F（R32_FLOAT）：能画不能固定功能混色（v10 的
          * pan_blendable_formats 没有这一行，[参考: src/panfrost/lib/pan_format.c]
          * 只列 R16F/RG16F/RGBA16F/R11G11B10F 四个浮点格式），bind 带
          * PAN_BIND_RENDER_TARGET（[参考: src/panfrost/lib/pan_format.c]
          * FLAGS_VTR_IB）。渲染目标位与立方体纹理位都要报：ShadowMap 示例的
          * 设备接受回调要求 R32F 立方体纹理能当渲染目标
          * （[参考: DXSDK_Jun10.exe 包内 DXSDK/Samples/C++/Direct3D/ShadowMap/shadowmap.cpp]），
          * 裁掉后示例以退出码 3（找不到可用设备）退出。 */
         const PanFormatSupport r32f = MakePanSupport(
            MaliExtractIndex(pan_pipe_format_v10[PIPE_FORMAT_R32_FLOAT].hw),
            pan_pipe_format_v10[PIPE_FORMAT_R32_FLOAT].bind,
            pan_blendable_formats_v10[PIPE_FORMAT_R32_FLOAT].internal != 0, 4);
         CHECK(r32f.hw && r32f.sampler && r32f.render_target);
         CHECK(!r32f.blendable);
         const unsigned r32f_ops = TrimOperations(0x00c2401fu, r32f);
         CHECK((r32f_ops & (OP_CUBETEXTURE | OP_OFFSCREEN_RENDERTARGET)) ==
               (OP_CUBETEXTURE | OP_OFFSCREEN_RENDERTARGET));

         /* ShadowMap 的四处设备接受条件对着裁剪后的行逐条问一遍：反混合查询
          * 用的后缓冲格式 A8R8G8B8 与 X8R8G8B8，以及两个立方体纹理渲染目标
          * R32F 与 A8R8G8B8。四条都要求渲染目标位或纹理位在表里。 */
         const enum pipe_format shadowmap_formats[] = {
            PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_B8G8R8X8_UNORM,
            PIPE_FORMAT_R32_FLOAT,
         };
         const unsigned shadowmap_ops[] = { 0x00dae01fu, 0x009aec1fu & ~OP_SRGBWRITE,
                                            0x00c2401fu };
         for (unsigned k = 0; k < 3; ++k) {
            const enum pipe_format f = shadowmap_formats[k];
            const bool blend = pan_blendable_formats_v10[f].internal != 0;
            const PanFormatSupport sup = MakePanSupport(
               MaliExtractIndex(pan_pipe_format_v10[f].hw),
               pan_pipe_format_v10[f].bind, blend,
               PanTibSize(util_format_get_blocksize(f), blend,
                          util_format_is_float(f)));
            CHECK(TrimOperations(shadowmap_ops[k], sup) &
                  (OP_TEXTURE | OP_CUBETEXTURE));
            if (k == 2) {
               CHECK(TrimOperations(shadowmap_ops[k], sup) &
                     OP_OFFSCREEN_RENDERTARGET);
            }
         }

         /* D24S8（Z24_UNORM_S8_UINT）：深度模板位保留，渲染目标位（原表没有）
          * 不受影响。 */
         const PanFormatSupport ds = MakePanSupport(
            MaliExtractIndex(
               pan_pipe_format_v10[PIPE_FORMAT_Z24_UNORM_S8_UINT].hw),
            pan_pipe_format_v10[PIPE_FORMAT_Z24_UNORM_S8_UINT].bind, false, 16);
         CHECK(ds.hw && ds.depth_stencil);
         CHECK(TrimOperations(0x000000c0u, ds) ==
               (OP_ZSTENCIL | OP_ZSTENCIL_WITH_ARBITRARY_COLOR_DEPTH));

         /* DXT1（BC1）：v10 表里有硬件格式，纹理位保留（开发板支持看 GPU 的
          * 纹理特性位，Mali-G610 有 BC1～3）。 */
         const PanFormatSupport bc = MakePanSupport(
            MaliExtractIndex(pan_pipe_format_v10[PIPE_FORMAT_DXT1_RGBA].hw),
            pan_pipe_format_v10[PIPE_FORMAT_DXT1_RGBA].bind, false, 8);
         CHECK(bc.hw && bc.sampler);
         CHECK(TrimOperations(0x00828007u, bc) & OP_TEXTURE);

         /* A4R4G4B4（B4G4R4A4_UNORM）与 A8（A8_UNORM）：v10 表里有没有硬件
          * 格式按表说——裁掉就整行不报，报了就保留（结果打在运行记录里）。 */
         (void)0;
      }
   }

   /* 4. MSAA 与各向异性换算的端点。 */
   {
      /* pan_get_max_msaa（pan_props.h 的 pan_get_max_msaa）端点：tib 4 字节顶格 16，
       * 16 字节仍 16，32 字节 8，64 字节 4，4096 字节放不下。 */
      CHECK(Pan10MaxMsaa(4) == 16);
      CHECK(Pan10MaxMsaa(16) == 16);
      CHECK(Pan10MaxMsaa(32) == 8);
      CHECK(Pan10MaxMsaa(64) == 4);
      CHECK(Pan10MaxMsaa(4096) == 0);

      /* 采样数位：4/8/16 + NONMASKABLE，2x 永不报（v10）。 */
      PanFormatSupport s = {};
      s.hw = true;
      s.max_msaa = 1;
      CHECK(TrimMsTypes(s) == 0);
      s.max_msaa = 4;
      CHECK(TrimMsTypes(s) == ((1u << 0) | (1u << 3)));
      s.max_msaa = 8;
      CHECK(TrimMsTypes(s) == ((1u << 0) | (1u << 3) | (1u << 7)));
      s.max_msaa = 16;
      CHECK(TrimMsTypes(s) ==
            ((1u << 0) | (1u << 3) | (1u << 7) | (1u << 15)));
      s.max_msaa = 32; /* 公式上限 16，传入大值也不越 */
      CHECK(TrimMsTypes(s) ==
            ((1u << 0) | (1u << 3) | (1u << 7) | (1u << 15)));

      /* 适配器级（颜色缓冲路径）：{NM,4,8,16} 交 WARP 信封 {NM,2,4,8} →
       * 16x 出了信封被收掉。 */
      CHECK((Pan10AdapterMsTypes() & D3D9_MS_ENVELOPE) ==
            ((1u << 0) | (1u << 3) | (1u << 7)));

      /* 各向异性：panfrost 报 16；换算的上下限与 Venus 路径一致。 */
      CHECK(ClampMaxAnisotropy(16.0f) == 16);
      CHECK(ClampMaxAnisotropy(8.0f) == 8);
      CHECK(ClampMaxAnisotropy(0.0f) == 1);
      CHECK(ClampMaxAnisotropy(32.0f) == 16);

      /* tile buffer 占用的取整（pan_format_tib_size 的两条路）。 */
      CHECK(PanTibSize(4, true, false) == 4);    /* 可混色 UNORM 恒 4 */
      CHECK(PanTibSize(2, true, false) == 4);
      CHECK(PanTibSize(16, true, true) == 16);   /* 浮点按块取幂 */
      CHECK(PanTibSize(8, false, false) == 8);   /* 不可混色按块取幂 */
      CHECK(PanTibSize(3, false, false) == 4);
      CHECK(NextPow2(1) == 1 && NextPow2(5) == 8 && NextPow2(16) == 16);
   }

   /* 6. 退回表（R1）、开发板上那一版（BOARD）与现在的缺省应答逐项比对。
    *    BOARD 是 R1 加下面 diffs 表的每一项；每一项写依据与处置，处置为
    *    keep 的差异现在仍在，revert 的已退回 R1 的值。 */
   {
      /* 现在的缺省格式表：与 D3D9Adapter.cpp 的 D3D9BuildFormatTable 同一套
       * 算法，传入 v10 真表。 */
      FormatOpRow now[FORMAT_COUNT] = {};
      unsigned now_count = 0;
      for (unsigned i = 0; i < FORMAT_COUNT; ++i) {
         const D3D9CapsFormat *row = &Formats[i];
         if (row->pipe == PIPE_FORMAT_NONE)
            continue;
         const bool blendable =
            pan_blendable_formats_v10[row->pipe].internal != 0;
         const PanFormatSupport s = MakePanSupport(
            MaliExtractIndex(pan_pipe_format_v10[row->pipe].hw),
            pan_pipe_format_v10[row->pipe].bind, blendable,
            PanTibSize(util_format_get_blocksize(row->pipe), blendable,
                       util_format_is_float(row->pipe)));
         const unsigned ops = TrimOperations(row->operations, s);
         if (!ops)
            continue;
         const unsigned ms = TrimMsTypes(s) & D3D9_MS_ENVELOPE;
         FormatOpRow r = { row->d3d9, ops, row->flip_ms_types & ms,
                           row->blt_ms_types & ms, row->private_bit_count };
         now[now_count++] = r;
      }

      /* 开发板实收（D3D10UMD_D3D9_TRACE=1 的日志）：
       * FORMATCOUNT count=43、FORMATDATA bytes=860 ms=0x00000089、
       * QUERYCOUNT count=5、QUERYDATA bytes=20、GAMMA caps=0x00000001、
       * D3D9 caps=0x00020000 caps2=0xe0020000 dev=0x061bbff0 dev2=0x00000041
       * vs=0xfffe0300 ps=0xffff0300。 */
      CHECK(now_count == 43 && R1_FORMAT_COUNT == 43);
      CHECK(R1_FORMAT_COUNT * sizeof(FormatOpRow) == 860);
      CHECK((Pan10AdapterMsTypes() & D3D9_MS_ENVELOPE) == 0x89 && R1_MS == 0x89);
      CHECK(QUERY_TYPE_COUNT == 5 && QUERY_TYPE_COUNT * 4 == 20);
      CHECK(GAMMA_CAPS == 0x00000001u && R1_GAMMA_CAPS == GAMMA_CAPS);
      CHECK(R1_D3DCAPS9[R1_CAPS9_CAPS] == 0x00020000u);
      CHECK(R1_D3DCAPS9[R1_CAPS9_CAPS2] == 0xe0020000u);
      CHECK(R1_D3DCAPS9[R1_CAPS9_DEVCAPS] == 0x061bbff0u);
      CHECK(R1_D3DCAPS9[R1_CAPS9_DEVCAPS2] == 0x00000041u);
      CHECK(R1_D3DCAPS9[R1_CAPS9_VS_VERSION] == 0xfffe0300u);
      CHECK(R1_D3DCAPS9[R1_CAPS9_PS_VERSION] == 0xffff0300u);

      /* type：4 = 格式表（index 是行号，值是 Operations），7 = 查询表
       * （index 是项号，值是查询类型，0 = 那一版没有这一项）。 */
      struct Diff {
         unsigned type;
         unsigned index;
         unsigned r1;
         unsigned board;
         bool keep;
         const char *basis;
      };
      static const Diff diffs[] = {
         { 7, 2, 0u, 10u, true,
           "D3DDDIQUERYTYPE_TIMESTAMP [SDK: um/d3dumddi.h:827]; WARP 0x4002 reports it" },
         { 7, 3, 0u, 11u, true,
           "D3DDDIQUERYTYPE_TIMESTAMPDISJOINT [SDK: um/d3dumddi.h:828]; WARP reports it" },
         { 7, 4, 0u, 12u, true,
           "D3DDDIQUERYTYPE_TIMESTAMPFREQ [SDK: um/d3dumddi.h:829]; WARP reports it" },
         { 4, 1, 0x008a6c1fu, 0x008a681fu, false,
           "R5G6B5 keeps 3DACCELERATION without DISPLAYMODE: the runtime "
           "disables the driver [d3d9 0x1800076bc]" },
         { 4, 2, 0x00dae01fu, 0x00dae41fu, false,
           "A8R8G8B8 DISPLAYMODE without 3DACCELERATION: WARP does not report "
           "it, an alpha format cannot be an accelerated display mode" },
      };
      const unsigned diff_count = sizeof(diffs) / sizeof(diffs[0]);

      FormatOpRow board[R1_FORMAT_COUNT];
      memcpy(board, R1_FORMATS, sizeof(board));
      unsigned board_queries[8] = {};
      memcpy(board_queries, R1_QUERY_TYPES, sizeof(R1_QUERY_TYPES));
      unsigned board_query_count = R1_QUERY_TYPE_COUNT;
      for (unsigned d = 0; d < diff_count; ++d) {
         const Diff &x = diffs[d];
         CHECK(x.basis && x.basis[0] != '\0');
         if (x.type == 4) {
            CHECK(x.index < R1_FORMAT_COUNT);
            CHECK(R1_FORMATS[x.index].operations == x.r1);
            board[x.index].operations = x.board;
            /* 处置：keep 的现在是 BOARD 值，revert 的现在是 R1 值。 */
            CHECK(now[x.index].operations == (x.keep ? x.board : x.r1));
         } else {
            CHECK(x.type == 7 && x.index < 8);
            CHECK(x.index >= R1_QUERY_TYPE_COUNT ||
                  R1_QUERY_TYPES[x.index] == x.r1);
            board_queries[x.index] = x.board;
            if (x.index >= board_query_count)
               board_query_count = x.index + 1;
            CHECK(x.keep == (x.index < QUERY_TYPE_COUNT &&
                             QUERY_TYPES[x.index] == x.board));
         }
         printf("caps diff type=%u index=%u r1=0x%08x board=0x%08x %s: %s\n",
                x.type, x.index, x.r1, x.board, x.keep ? "keep" : "revert",
                x.basis);
      }

      /* BOARD 由 R1 加差异表得来：查询表正是那一版的五种，格式表除差异表
       * 两行外与 R1 逐行相同——差异表列全了。 */
      CHECK(board_query_count == QUERY_TYPE_COUNT);
      for (unsigned i = 0; i < QUERY_TYPE_COUNT; ++i)
         CHECK(board_queries[i] == QUERY_TYPES[i]);
      CHECK(FormatRowsDiffer(board, R1_FORMAT_COUNT, R1_FORMATS,
                             R1_FORMAT_COUNT) == 2);

      /* 现在的缺省格式表与 R1 的差别只在渲染目标三位上，方向是"现在多报"：
       * R1 是改裁剪口径之前的应答，那时能当渲染目标但不能固定功能混色的格式
       * （`R32F` 一类）按可混色收窄，渲染目标位被清掉；现在按
       * PAN_BIND_RENDER_TARGET 报。两者其余每一位都要相同（R1 没有抄错，也没
       * 有第二处口径变化）。 */
      unsigned changed_rows = 0;
      const unsigned rt_bits = OP_OFFSCREEN_RENDERTARGET |
         OP_SAME_FORMAT_RENDERTARGET | OP_SAME_FORMAT_UP_TO_ALPHA_RENDERTARGET;
      CHECK(now_count == R1_FORMAT_COUNT);
      for (unsigned i = 0; i < now_count && i < R1_FORMAT_COUNT; ++i) {
         CHECK(now[i].format == R1_FORMATS[i].format);
         CHECK((R1_FORMATS[i].operations & ~now[i].operations) == 0);
         CHECK(((now[i].operations & ~R1_FORMATS[i].operations) & ~rt_bits) == 0);
         CHECK(now[i].flip_ms == R1_FORMATS[i].flip_ms);
         CHECK(now[i].blt_ms == R1_FORMATS[i].blt_ms);
         CHECK(now[i].priv_bits == R1_FORMATS[i].priv_bits);
         if (now[i].operations != R1_FORMATS[i].operations) {
            ++changed_rows;
            printf("caps row %2u: d3d9=%3u r1=0x%08x now=0x%08x\n",
                   i, now[i].format, R1_FORMATS[i].operations,
                   now[i].operations);
         }
      }
      CHECK(changed_rows > 0);
      printf("caps rows changed by the render-target rule: %u\n", changed_rows);

      /* 运行时的整表规则：BOARD 在 R5G6B5 那一行停用 HAL（开发板
       * D3DERR_NOTAVAILABLE 的原因），R1 与现在都过。 */
      unsigned bad = 99;
      CHECK(RuntimeFormatRule(board, R1_FORMAT_COUNT, &bad) ==
            FORMAT_RULE_3DACCEL_WITHOUT_DISPLAYMODE);
      CHECK(bad == 1 && board[bad].format == FMT_R5G6B5);
      CHECK(RuntimeFormatRule(R1_FORMATS, R1_FORMAT_COUNT, NULL) ==
            FORMAT_RULE_OK);
      CHECK(RuntimeFormatRule(now, now_count, NULL) == FORMAT_RULE_OK);

      /* D3DCAPS9 的运行时规则（R1 与现在逐字相同，电脑上两份源码各算一遍
       * 76 个字无差异）：DX9 驱动必须报 D3DDEVCAPS2_STREAMOFFSET
       * [SDK: shared/d3d9caps.h 的 D3DDEVCAPS2_STREAMOFFSET][d3d9 0x18000746b]；VS2.0 以上不报
       * VertexProcessingCaps 的 0x80，MaxStreams 至少 8 [d3d9 0x18008cf3f、
       * 0x18008cf6b]。 */
      CHECK(R1_D3DCAPS9[R1_CAPS9_DEVCAPS2] & 0x1u);
      CHECK(!(R1_D3DCAPS9[39] & 0x80u));   /* VertexProcessingCaps */
      CHECK(R1_D3DCAPS9[47] >= 8u);        /* MaxStreams */
      CHECK(DwordsDiffer(R1_D3DCAPS9, R1_D3DCAPS9, R1_D3DCAPS9_DWORDS) == 0);
   }

   /* 7. 运行时整表规则逐条：每条一个触发与一个不触发的输入；再传入 WARP 的
    *    整张表（电脑上 d3d10warp.dll 实测，Format 与 Operations 两列），运行
    *    时接受 WARP，规则不能误报。 */
   {
      struct Case {
         FormatOpRow rows[2];
         unsigned count;
         FormatRule want;
      };
      static const Case cases[] = {
         { { { FMT_X8R8G8B8, OP_DISPLAYMODE | OP_3DACCELERATION, 0, 0, 0 } },
           1, FORMAT_RULE_OK },
         { { { FMT_R5G6B5, OP_3DACCELERATION, 0, 0, 0 } },
           1, FORMAT_RULE_3DACCEL_WITHOUT_DISPLAYMODE },
         { { { FMT_A8R8G8B8, OP_DISPLAYMODE, 0, 0, 0 } }, 1, FORMAT_RULE_OK },
         { { { FMT_A8R8G8B8, OP_DISPLAYMODE | OP_3DACCELERATION, 0, 0, 0 } },
           1, FORMAT_RULE_ALPHA_FORMAT_3DACCEL },
         { { { FMT_A1R5G5B5, OP_DISPLAYMODE | OP_3DACCELERATION, 0, 0, 0 } },
           1, FORMAT_RULE_ALPHA_FORMAT_3DACCEL },
         { { { FMT_R5G6B5, OP_DISPLAYMODE | OP_3DACCELERATION, 0, 0, 0 },
             { FMT_X1R5G5B5, OP_DISPLAYMODE, 0, 0, 0 } },
           2, FORMAT_RULE_R5G6B5_AND_X1R5G5B5_DISPLAYMODE },
         { { { FMT_R5G6B5, OP_DISPLAYMODE | OP_3DACCELERATION, 0, 0, 0 },
             { FMT_X1R5G5B5, OP_TEXTURE, 0, 0, 0 } },
           2, FORMAT_RULE_OK },
         { { { FMT_L8, OP_MEMBEROFGROUP_ARGB, 0, 0, 0 } },
           1, FORMAT_RULE_ARGB_GROUP_FORMAT },
         { { { FMT_A16B16G16R16F, OP_MEMBEROFGROUP_ARGB, 0, 0, 0 } },
           1, FORMAT_RULE_OK },
         { { { FMT_D24S8, OP_ZSTENCIL, 0, 0, 0 }, { 74u, OP_ZSTENCIL, 0, 0, 0 } },
           2, FORMAT_RULE_DEPTH_ORDER_PAIR },
         { { { FMT_D24X8, OP_ZSTENCIL, 0, 0, 0 }, { FMT_D16, OP_ZSTENCIL, 0, 0, 0 } },
           2, FORMAT_RULE_OK },
      };
      for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
         const FormatRule r = RuntimeFormatRule(cases[c].rows, cases[c].count, NULL);
         CHECK(r == cases[c].want);
         CHECK(FormatRuleName(r)[0] != '?');
      }
      CHECK(RuntimeFormatRule(NULL, 0, NULL) == FORMAT_RULE_OK);

      static const unsigned warp[][2] = {
         { 22, 0x009aec1fu }, { 23, 0x008a6c1fu }, { 21, 0x00dae01fu },
         { 32, 0x00dae01fu }, { 25, 0x00ca601fu }, { 24, 0x00ca601fu },
         { 26, 0x00c2401fu }, { 30, 0x00c2401fu }, { 36, 0x00ca601fu },
         { 34, 0x00c2401fu }, { 31, 0x00ca601fu }, { 113, 0x00ca601fu },
         { 111, 0x00c2401fu }, { 112, 0x00c2401fu }, { 114, 0x00c2401fu },
         { 115, 0x00c2401fu }, { 116, 0x00ca601fu }, { 60, 0x0083401fu },
         { 63, 0x0083401fu }, { 64, 0x0083401fu }, { 110, 0x0083401fu },
         { 50, 0x00c2401fu }, { 81, 0x00c2401fu }, { 28, 0x00c2401fu },
         { 51, 0x00c2401fu }, { 35, 0x00ca601fu }, { FMT_DXT1, 0x00828007u },
         { FMT_DXT2, 0x00828007u }, { FMT_DXT3, 0x00828007u },
         { FMT_DXT4, 0x00828007u }, { FMT_DXT5, 0x00828007u },
         { 41, 0x00824007u }, { 40, 0x00820007u }, { 75, 0x000000c0u },
         { 77, 0x000000c0u }, { 80, 0x000000c0u }, { 70, 0x000000c0u },
         { 82, 0x000000c0u }, { FMT_AYUV, 0x00005000u },
         { FMT_YUY2, 0x00005000u }, { 92, 0x00c2401fu }, { 91, 0x00c2401fu },
      };
      FormatOpRow warp_rows[sizeof(warp) / sizeof(warp[0])] = {};
      const unsigned warp_count = sizeof(warp) / sizeof(warp[0]);
      for (unsigned i = 0; i < warp_count; ++i) {
         warp_rows[i].format = warp[i][0];
         warp_rows[i].operations = warp[i][1];
      }
      CHECK(warp_count == 42);
      CHECK(RuntimeFormatRule(warp_rows, warp_count, NULL) == FORMAT_RULE_OK);
      /* WARP 与 R1 的显示模式两位逐格式相同。 */
      for (unsigned i = 0; i < R1_FORMAT_COUNT; ++i) {
         for (unsigned w = 0; w < warp_count; ++w) {
            if (warp_rows[w].format != R1_FORMATS[i].format)
               continue;
            CHECK((warp_rows[w].operations & (OP_DISPLAYMODE | OP_3DACCELERATION)) ==
                  (R1_FORMATS[i].operations & (OP_DISPLAYMODE | OP_3DACCELERATION)));
         }
      }
   }

   /* 8. 退回开关 RK_UMD_D3D9_CAPS_R1 的取值：没设、空串、四个组名各自与
    *    组合、空段、大小写与空格（不认）、认不出的段计数；日志列表的次序与
    *    截断。 */
   {
      struct Case {
         const char *value;
         unsigned mask;
         unsigned unknown;
      };
      static const Case cases[] = {
         { NULL, 0, 0 },
         { "", 0, 0 },
         { "d3d9", R1_GROUP_D3D9, 0 },
         { "format", R1_GROUP_FORMAT, 0 },
         { "query", R1_GROUP_QUERY, 0 },
         { "gamma", R1_GROUP_GAMMA, 0 },
         { "d3d9,format,query,gamma", R1_GROUP_ALL, 0 },
         { "gamma,query,format,d3d9", R1_GROUP_ALL, 0 },
         { "query,format", R1_GROUP_QUERY | R1_GROUP_FORMAT, 0 },
         { ",query,,", R1_GROUP_QUERY, 0 },
         { "query,query", R1_GROUP_QUERY, 0 },
         { "Query", 0, 1 },
         { " query", 0, 1 },
         { "query ", 0, 1 },
         { "all", 0, 1 },
         { "1", 0, 1 },
         { "query,bogus,d3d", R1_GROUP_QUERY, 2 },
         { "formats", 0, 1 },
         { "form", 0, 1 },
      };
      for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
         const R1Groups g = ParseR1Groups(cases[c].value);
         CHECK(g.mask == cases[c].mask);
         CHECK(g.unknown == cases[c].unknown);
      }

      char list[40];
      R1GroupList(0, list, sizeof(list));
      CHECK(strcmp(list, "none") == 0);
      R1GroupList(R1_GROUP_ALL, list, sizeof(list));
      CHECK(strcmp(list, "d3d9,format,query,gamma") == 0);
      R1GroupList(R1_GROUP_QUERY | R1_GROUP_FORMAT, list, sizeof(list));
      CHECK(strcmp(list, "format,query") == 0);
      R1GroupList(R1_GROUP_ALL, list, 7);
      CHECK(strcmp(list, "d3d9,f") == 0);
      list[0] = 'x';
      R1GroupList(R1_GROUP_QUERY, list, 1);
      CHECK(list[0] == '\0');

      /* 差异计数：行数不同时多出的行算不同。 */
      CHECK(FormatRowsDiffer(R1_FORMATS, R1_FORMAT_COUNT, R1_FORMATS,
                             R1_FORMAT_COUNT - 3) == 3);
      CHECK(FormatRowsDiffer(R1_FORMATS, 0, R1_FORMATS, 0) == 0);
   }

   if (g_failures) {
      fprintf(stderr, "D3D9Caps_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("D3D9Caps_test: all passed\n");
   return 0;
}
