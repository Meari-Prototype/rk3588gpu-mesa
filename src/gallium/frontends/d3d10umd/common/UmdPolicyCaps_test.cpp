/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdPolicyCaps_test.cpp --
 *    UmdPolicy.h 接口版本、能力应答、平铺资源、视频格式能力与线程能力
 *    纯逻辑的 PC 单测（从 UmdPolicy_test.cpp 拆出）。
 * 文档：D3D
 */

#include "UmdPolicy_test_priv.h"

/* 第 25 节的模拟批次：宏与生产代码共用，字段名与 panfrost_batch 相同；
 * 三态值按 util/u_tristate.h 的 U_TRISTATE_UNSET/NO/YES = 0/1/2 写。 */
#define U_TRISTATE_UNSET 0
#define U_TRISTATE_NO 1
#define U_TRISTATE_YES 2
#include "../../../drivers/panfrost/PanDrawState.h"
#include "../../../../rockchip/vcore/VideoFormat.h"
/* 第 49 节：视频格式能力位或上的多平面叠加位（OverlayFormatSupportBit） */
#include "MpoPresent.h"

/* 第 36 节的会话回调计数：会话切换是纯逻辑，只通过回调改状态；这里数
 * AddRef / Release 的次数与最后一次的会话句柄。 */
struct SessionCallbackCount {
   unsigned addrefs;
   unsigned releases;
   void *last_addref;
   void *last_release;
};

static void
CountAddRef(void *context, void *rt_session)
{
   SessionCallbackCount *c = (SessionCallbackCount *)context;
   ++c->addrefs;
   c->last_addref = rt_session;
}

static void
CountRelease(void *context, void *rt_session)
{
   SessionCallbackCount *c = (SessionCallbackCount *)context;
   ++c->releases;
   c->last_release = rt_session;
}

void
test_d3d11_switch_eval(void)
{
   /* 18. D3D11.1 接口上报——开关判定、版本
    *     表、能力应答。带系统调用的读取（X3Smoke.cpp 的 x3_d3d11_switch）不进
    *     本测，判定的次序与"恰好 0 / 1"在这里核。缺省开，只留关闭开关。 */
   {
      /* 18a. 开关判定：缺省开；回退开关最优先，其后三处任一处关即关，次序
       *      环境变量 → 固定路径 → DLL 同目录 */
      CHECK(strcmp(D3D10UMD_D3D11_SWITCH_ENV, "RK_UMD_D3D11") == 0);
      CHECK(strcmp(D3D10UMD_D3D11_OFF_SWITCH_PATH, "C:\\rock5t\\rk_umd_d3d11_off.txt") == 0);
      CHECK(strcmp(D3D10UMD_D3D11_OFF_SWITCH_NAME, "rk_umd_d3d11_off.txt") == 0);
      CHECK(strcmp(D3D10UMD_D3D11_LEGACY_ON_PATH, "C:\\rock5t\\rk_umd_d3d11.txt") == 0);
      CHECK(strcmp(D3D10UMD_D3D11_LEGACY_ON_NAME, "rk_umd_d3d11.txt") == 0);

      /* 都不设 = 缺省开 */
      CHECK(EvaluateD3D11Switch(false, NULL, false, false, false) == D3D11_SWITCH_ON_DEFAULT);
      CHECK(D3D11SwitchIsOn(D3D11_SWITCH_ON_DEFAULT));

      /* 三处各自关闭：哪一路关就关，来源记那一路 */
      CHECK(EvaluateD3D11Switch(false, "0", false, false, false) == D3D11_SWITCH_OFF_ENV);
      CHECK(EvaluateD3D11Switch(false, NULL, true, false, false) == D3D11_SWITCH_OFF_FIXED_FILE);
      CHECK(EvaluateD3D11Switch(false, NULL, false, true, false) == D3D11_SWITCH_OFF_DLL_FILE);
      CHECK(!D3D11SwitchIsOn(D3D11_SWITCH_OFF_ENV) && !D3D11SwitchIsOn(D3D11_SWITCH_OFF_FIXED_FILE) &&
            !D3D11SwitchIsOn(D3D11_SWITCH_OFF_DLL_FILE));

      /* 多处同关：环境变量最前，固定路径压过 DLL 同目录（日志写最前那一路） */
      CHECK(EvaluateD3D11Switch(false, "0", true, true, false) == D3D11_SWITCH_OFF_ENV);
      CHECK(EvaluateD3D11Switch(false, NULL, true, true, false) == D3D11_SWITCH_OFF_FIXED_FILE);

      /* 环境变量取 1：旧的打开写法，等同缺省开，不报错。开发板探针就是这样开的
 */
      CHECK(EvaluateD3D11Switch(false, "1", false, false, false) == D3D11_SWITCH_ON_LEGACY);
      CHECK(D3D11SwitchIsOn(D3D11_SWITCH_ON_LEGACY));
      /* 取 1 不压过关闭文件：文件在就关 */
      CHECK(EvaluateD3D11Switch(false, "1", true, false, false) == D3D11_SWITCH_OFF_FIXED_FILE);
      CHECK(EvaluateD3D11Switch(false, "1", false, true, false) == D3D11_SWITCH_OFF_DLL_FILE);

      /* 环境变量取其它值：不算关，也不算旧的打开写法，按缺省开；两处关闭文件
       * 在时仍由文件那一路关 */
      const char *other[] = { "", "yes", "no", "off", "false", "00", "0 ", " 0", "01",
                              "1 ", " 1", "10", "2", "on", NULL };
      for (size_t i = 0; i < sizeof other / sizeof other[0]; i++) {
         CHECK(EvaluateD3D11Switch(false, other[i], false, false, false) == D3D11_SWITCH_ON_DEFAULT);
         CHECK(EvaluateD3D11Switch(false, other[i], true, false, false) == D3D11_SWITCH_OFF_FIXED_FILE);
         CHECK(EvaluateD3D11Switch(false, other[i], false, true, false) == D3D11_SWITCH_OFF_DLL_FILE);
      }

      /* 旧的打开文件在场：等同缺省开，只换来源让日志注明它已不需要。开发板最近一轮
       * 用的就是固定路径的旧文件。关闭开关在时仍关 */
      CHECK(EvaluateD3D11Switch(false, NULL, false, false, true) == D3D11_SWITCH_ON_LEGACY);
      CHECK(EvaluateD3D11Switch(false, "1", false, false, true) == D3D11_SWITCH_ON_LEGACY);
      CHECK(EvaluateD3D11Switch(false, "0", false, false, true) == D3D11_SWITCH_OFF_ENV);
      CHECK(EvaluateD3D11Switch(false, NULL, true, false, true) == D3D11_SWITCH_OFF_FIXED_FILE);
      CHECK(EvaluateD3D11Switch(false, NULL, false, true, true) == D3D11_SWITCH_OFF_DLL_FILE);

      /* 回退开关 RK_UMD_FL100 开着（或进程内退路）：最优先，任何组合都判关 */
      const char *fb_env[] = { NULL, "0", "1", "yes" };
      for (size_t e = 0; e < sizeof fb_env / sizeof fb_env[0]; e++) {
         for (unsigned files = 0; files < 8; files++) {
            CHECK(EvaluateD3D11Switch(true, fb_env[e], (files & 1) != 0, (files & 2) != 0,
                                      (files & 4) != 0) == D3D11_SWITCH_OFF_FL100);
         }
      }
      CHECK(!D3D11SwitchIsOn(D3D11_SWITCH_OFF_FL100));

      /* EnvFlagIsZero 同样严格；这里只核开关用的 EnvFlagIsOne 与 EnvFlagIsZero 两个判定 */
      CHECK(EnvFlagIsOne("1"));
      CHECK(!EnvFlagIsOne(NULL) && !EnvFlagIsOne("") && !EnvFlagIsOne("1 ") &&
            !EnvFlagIsOne(" 1") && !EnvFlagIsOne("10") && !EnvFlagIsOne("yes"));
      CHECK(EnvFlagIsZero("0"));
      CHECK(!EnvFlagIsZero(NULL) && !EnvFlagIsZero("") && !EnvFlagIsZero("0 ") &&
            !EnvFlagIsZero(" 0") && !EnvFlagIsZero("00") && !EnvFlagIsZero("no") &&
            !EnvFlagIsZero("1"));
   }
}

void
test_d3d11_version_table(void)
{
   {
      /* 18b. 版本表：开关关 = 起点的 6 项逐项相同（开发板原值）；
 */
      unsigned long long v[14];
      unsigned long long v_off[14];
      const unsigned n_off = SupportedDDIVersions(true, false, DDI_LIMIT_111, v);
      CHECK(n_off == 6);
      /* 起点列表另存一份：v 马上要被后面的调用覆盖，开列表前缀要回头对它比 */
      memcpy(v_off, v, n_off * sizeof v_off[0]);
      CHECK(v[0] == 0x000a000100040000ull && v[1] == 0x000a000600000000ull &&
            v[2] == 0x000a000900000000ull);
      CHECK(v[3] == 0x000a000200010000ull && v[4] == 0x000a000700000000ull &&
            v[5] == 0x000a000a00000000ull);

      /* 回退开关开（fl101 = false）= 10.0 的 3 项；d3d11 开着也不追加（回退优先） */
      CHECK(SupportedDDIVersions(false, false, DDI_LIMIT_111, v) == 3);
      CHECK(v[0] == 0x000a000100040000ull && v[1] == 0x000a000600000000ull &&
            v[2] == 0x000a000900000000ull);
      const unsigned n_fb = SupportedDDIVersions(false, true, DDI_LIMIT_111, v);
      CHECK(n_fb == 3);
      CHECK(v[0] == 0x000a000100040000ull && v[1] == 0x000a000600000000ull &&
            v[2] == 0x000a000900000000ull);

      /* 开关开 = 7 项：前 6 项不动，只追加 D3D11.1 一项；11.0 的两个接口
       * （0x000b000a、0x000b000b）不报：本驱动只实现 11.1 的设备函数表，11.0 表
       * 比它短 5 项、16 个槽的签名不同 [SDK: um/d3d10umddi.h 的
       * D3D11_1DDI_DEVICEFUNCS] */
      const unsigned n_on = SupportedDDIVersions(true, true, DDI_LIMIT_111, v);
      CHECK(n_on == 7);
      CHECK(v[0] == 0x000a000100040000ull && v[3] == 0x000a000200010000ull &&
            v[5] == 0x000a000a00000000ull);
      CHECK(v[6] == 0x000b000f00000000ull);
      CHECK((v[6] >> 32) == 0x000b000full);
      for (unsigned i = 0; i < n_on; i++) {
         CHECK((v[i] >> 32) != 0x000b000aull && (v[i] >> 32) != 0x000b000bull);
      }
      /* 开关开时的列表仍含起点的每一项（10.x 不被顶掉，运行时自己挑最高）：
       * v 此刻是开列表，前 n_off 项对另存的起点列表 v_off 逐项比 */
      for (unsigned i = 0; i < n_off; i++) {
         CHECK(v[i] == v_off[i]);
      }

      /* 18b'. 判定结果接到版本表。缺省开（含旧的打开写法）报开发板 dwm 那 9 项
 去掉 11.0 两项
       *       后的 7 项；三处关闭报 10.x 的 6 项；回退开关开着时是 10.0 的 3 项。 */
      {
         static const unsigned long long board_on[7] = {
            0x000a000100040000ull, 0x000a000600000000ull, 0x000a000900000000ull,
            0x000a000200010000ull, 0x000a000700000000ull, 0x000a000a00000000ull,
            0x000b000f00000000ull,
         };
         struct { D3D11SwitchSource src; unsigned want_n; } rows[] = {
            { EvaluateD3D11Switch(false, NULL, false, false, false), 7 },  /* 缺省 */
            { EvaluateD3D11Switch(false, "1", false, false, false), 7 },   /* 旧写法 env=1 */
            { EvaluateD3D11Switch(false, NULL, false, false, true), 7 },   /* 旧打开文件 */
            { EvaluateD3D11Switch(false, "0", false, false, false), 6 },   /* env=0 */
            { EvaluateD3D11Switch(false, NULL, true, false, false), 6 },   /* 固定路径关闭文件 */
            { EvaluateD3D11Switch(false, NULL, false, true, false), 6 },   /* DLL 同目录关闭文件 */
         };
         for (size_t r = 0; r < sizeof rows / sizeof rows[0]; r++) {
            unsigned long long got[14];
            const unsigned n = SupportedDDIVersions(
               true, D3D11SwitchIsOn(rows[r].src), DDI_LIMIT_111, got);
            CHECK(n == rows[r].want_n);
            for (unsigned i = 0; i < n && i < 7; i++) {
               CHECK(got[i] == board_on[i]);   /* 关时的 6 项就是开列表的前 6 项 */
            }
         }
         /* 回退开关开着：Adapter::fl101 为假，判定也为关，两者都只给 3 项 */
         const D3D11SwitchSource fb = EvaluateD3D11Switch(true, NULL, false, false, false);
         unsigned long long got_fb[14];
         CHECK(SupportedDDIVersions(false, D3D11SwitchIsOn(fb), DDI_LIMIT_111,
                                    got_fb) == 3);
         CHECK(got_fb[0] == board_on[0] && got_fb[1] == board_on[1] && got_fb[2] == board_on[2]);
      }
   }
}

void
test_screen_kind(void)
{
   {
      /* 18e. 屏种类（ScreenKindFor）：带 panfrost 的构建里 RK_D3D10_SW 恰为 "1" 才是
       *      软件屏；同时 RK_D3D10_FAKE_SCREEN 恰为 "pan10" 时按 pan10 仿真，能力按
       *      硬件回答。不带 panfrost 的构建一律软件屏 */
      CHECK(ScreenKindFor(NULL, NULL, true) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor(NULL, "pan10", true) == SCREEN_KIND_HARDWARE);   /* 只设仿真不算 */
      CHECK(ScreenKindFor("0", NULL, true) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor("", NULL, true) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor("11", NULL, true) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor("1 ", NULL, true) == SCREEN_KIND_HARDWARE);
      CHECK(ScreenKindFor("1", NULL, true) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "", true) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "pan1", true) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "pan10 ", true) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "PAN10", true) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "pan10", true) == SCREEN_KIND_PAN10_EMULATION);
      /* 不带 panfrost 的构建（have_panfrost = false）：不看环境变量，一律软件屏，
       * 硬件屏与 pan10 仿真都降级 */
      CHECK(ScreenKindFor(NULL, NULL, false) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor(NULL, "pan10", false) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", NULL, false) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindFor("1", "pan10", false) == SCREEN_KIND_SOFTWARE);
      CHECK(ScreenKindAnswersAsHardware(SCREEN_KIND_HARDWARE));
      CHECK(ScreenKindAnswersAsHardware(SCREEN_KIND_PAN10_EMULATION));
      CHECK(!ScreenKindAnswersAsHardware(SCREEN_KIND_SOFTWARE));
      /* 类型 152：几何着色器模拟开着且屏按硬件回答才报 TRUE；软件屏即使
       * RK_GS 开着也回 FALSE（同类型 136）。 */
      CHECK(VpRtIndexFromAnyShaderSupported(true, SCREEN_KIND_HARDWARE));
      CHECK(VpRtIndexFromAnyShaderSupported(true, SCREEN_KIND_PAN10_EMULATION));
      CHECK(!VpRtIndexFromAnyShaderSupported(true, SCREEN_KIND_SOFTWARE));
      CHECK(!VpRtIndexFromAnyShaderSupported(false, SCREEN_KIND_HARDWARE));
      CHECK(!VpRtIndexFromAnyShaderSupported(false, SCREEN_KIND_SOFTWARE));
   }
}

void
test_ddi_interface_pre11_1(void)
{
   {
      /* 18b''. CreateDevice 拒绝 11.1 之前的 11.x 接口（只实现 11.1 的表）：11.0
       *       （0x000b000a）、11.0_7（0x000b000b）与 11.1 RC（0x000b000e）拒；
       *       11.1（0x000b000f）与 WDDM 1.3 起的接口、10.x 接口照收 */
      CHECK(DdiInterfaceIsPre11_1(0x000b000au));
      CHECK(DdiInterfaceIsPre11_1(0x000b000bu));
      CHECK(DdiInterfaceIsPre11_1(0x000b000eu));
      CHECK(DdiInterfaceIsPre11_1(0x000b0000u));
      CHECK(!DdiInterfaceIsPre11_1(0x000b000fu));
      CHECK(!DdiInterfaceIsPre11_1(0x000b0010u));
      CHECK(!DdiInterfaceIsPre11_1(0x000b0027u));
      CHECK(!DdiInterfaceIsPre11_1(0x000a000au));
      CHECK(!DdiInterfaceIsPre11_1(0x000a0001u));
      CHECK(!DdiInterfaceIsPre11_1(0x000c0000u));
   }
}

void
test_caps_answer_11_1(void)
{
   {
      /* 18c. 能力应答：把 D3D10_2DDICAPS_TYPE 的每个枚举值都传入一遍
       *      [SDK: um/d3d10umddi.h 的 D3D10_2DDICAPS_TYPE；头版本 25 时的全集（146/147 只在
       *      小于 6 的头里有，被 149/150 顶替）]，另传入空档（133、135）、比 128 小的
       *      旧值（0、127）、200 之后的（255）与极端值。开关关：一概不答（照现有
       *      做法回全 0）；开关开：只答 128/129/131/132/134/136/137 这七类。 */
      static const unsigned all_types[] = {
         128, 129, 130, 131, 132, 134, 136, 137, 143, 145,
         149, 150, 152, 153, 154, 155, 156, 157, 158, 200,
         0, 1, 127, 133, 135, 255, 256, 0x7fffffffu, 0xffffffffu,
      };
      unsigned words[D3D11_CAPS_MAX_WORDS];
      unsigned nwords;

      for (size_t i = 0; i < sizeof all_types / sizeof all_types[0]; i++) {
         const unsigned t = all_types[i];

         /* D3D11.1 接口开关关：全不答（含 128/129 这些 11.1 会答的类型） */
         CHECK(!D3D11CapsAnswer(t, false, false, words, &nwords));

         /* 接口开关开、最终最高档在 10_x：128/129/131/132/134/136/137 答，其余（含 130）不答 */
         const bool answered = D3D11CapsAnswer(t, true, false, words, &nwords);
         switch (t) {
         case 128:    /* 线程：开关开时报自由线程与命令列表构建版本 2（0x5；缺省开） */
            CHECK(answered && nwords == 1 && words[0] == 0x5u);
            break;
         case 129:    /* 着色器：最终最高档在 10_x 时全 0（不报双精度，也不暴露计算） */
            CHECK(answered && nwords == 1 && words[0] == 0);
            break;
         case 131:    /* 11.1 选项：逻辑运算与调试二进制 */
            CHECK(answered && nwords == 2 && words[0] == 1 && words[1] == 1);
            break;
         case 132:    /* 架构信息：分块渲染器 */
            CHECK(answered && nwords == 1 && words[0] == 1);
            break;
         case 134:    /* 最低精度：16 位 */
            CHECK(answered && nwords == 2 && words[0] == 2 && words[1] == 2);
            break;
         case 136:    /* WDDM 1.3 的 D3D11 选项：最终最高档在 10_x 时回 0（不报 Tier 1） */
            CHECK(answered && nwords == 1 && words[0] == 0);
            break;
         case 137:    /* WDDM 1.3 的标记：MARKER_TYPE_NONE（不支持时间戳标记） */
            CHECK(answered && nwords == 1 && words[0] == 0);
            break;
         default:
            CHECK(!answered);
            break;
         }
      }
      /* 类型常量与 SDK 枚举值一致（Adapter.cpp 另有 static_assert） */
      CHECK(CAPS_TYPE_THREADING == 128u && CAPS_TYPE_SHADER == 129u &&
            CAPS_TYPE_D3D11_OPTIONS == 131u && CAPS_TYPE_ARCHITECTURE_INFO == 132u &&
            CAPS_TYPE_SHADER_MIN_PRECISION == 134u && CAPS_TYPE_D3D11_OPTIONS1 == 136u &&
            CAPS_TYPE_MARKER == 137u);
      CHECK(D3D11_CAPS_MAX_WORDS == 2u);
   }
}

void
test_caps_answer_wddm20(void)
{
   {
      /* 18d. WDDM 2.0 / 2.1 / 2.2 的新能力：143 可为 4/8 字节；类型 153 仅在空间
       * 足够时写 40；类型 155 在运行时询问时回 1（请求运行时着色器缓存），其余
       * 类型全零（154、156、157 是 2.1/2.2 的纹理布局与 swizzle 查询，本驱动回
       * 全 0：没有设备相关布局、不支持标准交错）。短缓冲与更大的结构都不应越过
       * 两个本地 DWORD；类型 156 在任何 DataSize 下都必须回答成功（运行时回错误
       * 码会把建设备判失败 0x887a0020）。 */
      {
         static const unsigned wddm20_types[] = {
            CAPS_TYPE_D3D11_OPTIONS2,
            CAPS_TYPE_MEMORY_ARCHITECTURE,
            CAPS_TYPE_TEXTURE_LAYOUT_SETS,
            CAPS_TYPE_TEXTURE_LAYOUT_OLD,
            CAPS_TYPE_TEXTURE_LAYOUT,
            CAPS_TYPE_SWIZZLE_PATTERN,
            CAPS_TYPE_WDDM20_RESERVED,
            CAPS_TYPE_D3D11_OPTIONS3,
            CAPS_TYPE_GPUVA_CAPS,
            CAPS_TYPE_TEXTURE_LAYOUT1,
            CAPS_TYPE_SHADERCACHE,
            CAPS_TYPE_TEXTURE_LAYOUT_2_2,
            CAPS_TYPE_SWIZZLE_PATTERN_2_2,
         };
         /* 0、3、4、8、12 是短缓冲与小结构；16 = sizeof(D3DWDDM2_2DDI_TEXTURE_
          * LAYOUT_CAPS)（类型 156 的应答结构，四个 32 位字段）；104 = sizeof(
          * D3DWDDM2_0DDI_SWIZZLE_PATTERN_DESC)（3×32 个 1 字节位项 + 8，类型 150），
          * 232 = sizeof(D3DWDDM2_2DDI_SWIZZLE_PATTERN_DESC)（7×32 个位项 + 2 个
          * UINT，类型 157），96 = sizeof(D3DWDDM2_0DDI_DEVICE_DEPENDENT_SWIZZLE_
          * LAYOUT_CAPS)（旧结构 3×32 个位项，类型 147）[SDK: um/d3d10umddi.h:
          * 7428-7431、:7482-7494、]；超过两个本地 DWORD 的按上限截。 */
         static const unsigned sizes[] = {0u, 3u, 4u, 8u, 12u, 16u, 96u, 104u, 232u};
         /* 电脑上 `-swdll` 的 2.6 设备实测：143、151、152、155 的 DataSize 是 4，
          * 156 是 16（`GetCaps: Type=… DataSize=…` 行）；两个值都在上面。 */

         for (size_t t = 0; t < sizeof wddm20_types / sizeof wddm20_types[0]; ++t) {
            for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; ++s) {
               unsigned words[WDDM20_CAPS_MAX_WORDS] = {0xffffffffu, 0xffffffffu};
               unsigned nwords = 0xffffffffu;
               const unsigned type = wddm20_types[t];
               const unsigned data_size = sizes[s];
               const bool answered = Wddm20CapsAnswer(type, data_size, true, true,
                                                      words, &nwords);
               CHECK(answered);

               unsigned expected_words = data_size / (unsigned)sizeof(unsigned);
               if (expected_words > WDDM20_CAPS_MAX_WORDS)
                  expected_words = WDDM20_CAPS_MAX_WORDS;
               if (type == CAPS_TYPE_GPUVA_CAPS)
                  expected_words = data_size >= sizeof(unsigned) ? 1u : 0u;
               CHECK(nwords == expected_words);
               if (type == CAPS_TYPE_GPUVA_CAPS && data_size >= sizeof(unsigned)) {
                  CHECK(words[0] == WDDM20_GPUVA_BITS_PER_RESOURCE);
                  CHECK(words[1] == 0u);
               } else if (type == CAPS_TYPE_MEMORY_ARCHITECTURE &&
                          data_size >= sizeof(unsigned)) {
                  /* 内存统一、缓存不一致：第一个字 UMA=1，第二个字
                   * CacheCoherent=0（DataSize 只放得下第一个字时只拷第一个）。 */
                  CHECK(words[0] == WDDM20_MEMORY_UMA);
                  CHECK(words[1] == WDDM20_MEMORY_CACHE_COHERENT);
               } else if (type == CAPS_TYPE_D3D11_OPTIONS3 &&
                          data_size >= sizeof(unsigned)) {
                  /* 类型 152 只有一个 BOOL：顶点、域、几何任一阶段写下标都可用
                   * （运行时判据见 VpRtIndexFromAnyShaderQueried）。 */
                  CHECK(words[0] == WDDM20_VP_RT_INDEX_FROM_ANY_SHADER);
                  CHECK(words[1] == 0u);
               } else if (type == CAPS_TYPE_SHADERCACHE &&
                          data_size >= sizeof(unsigned)) {
                  /* 类型 155 只有一个 BOOL：运行时询问时请求运行时着色器缓存
                   * （判据见 RuntimeShaderCacheQueried）。 */
                  CHECK(words[0] == WDDM22_RUNTIME_SHADER_CACHE);
                  CHECK(words[1] == 0u);
               } else {
                  CHECK(words[0] == 0u && words[1] == 0u);
               }
            }
         }

         /* 表外类型（142 空档、158 的 3.2 选项、200 的 D3D12 下降层文件名）不
          * 答：调用点保持 GetCaps 已清零的缓冲区并回 S_OK。 */
         unsigned words[WDDM20_CAPS_MAX_WORDS] = {0x12345678u, 0x87654321u};
         unsigned nwords = 9u;
         static const unsigned outside[] = {142u, 158u, 200u, 0u, 255u};
         for (size_t i = 0; i < sizeof outside / sizeof outside[0]; ++i) {
            CHECK(!Wddm20CapsAnswer(outside[i], 8u, true, true, words, &nwords));
            CHECK(nwords == 0u && words[0] == 0x12345678u &&
                  words[1] == 0x87654321u);
         }
         CHECK(CAPS_TYPE_D3D11_OPTIONS2 == 143u &&
               CAPS_TYPE_MEMORY_ARCHITECTURE == 145u &&
               CAPS_TYPE_TEXTURE_LAYOUT_SETS == 146u &&
               CAPS_TYPE_TEXTURE_LAYOUT_OLD == 147u &&
               CAPS_TYPE_TEXTURE_LAYOUT == 149u &&
               CAPS_TYPE_SWIZZLE_PATTERN == 150u &&
               CAPS_TYPE_WDDM20_RESERVED == 151u &&
               CAPS_TYPE_D3D11_OPTIONS3 == 152u && CAPS_TYPE_GPUVA_CAPS == 153u);
         CHECK(CAPS_TYPE_TEXTURE_LAYOUT1 == 154u &&
               CAPS_TYPE_SHADERCACHE == 155u &&
               CAPS_TYPE_TEXTURE_LAYOUT_2_2 == 156u &&
               CAPS_TYPE_SWIZZLE_PATTERN_2_2 == 157u);
         CHECK(WDDM20_GPUVA_BITS_PER_RESOURCE == 40u);
         CHECK(WDDM20_MEMORY_UMA == 1u && WDDM20_MEMORY_CACHE_COHERENT == 0u);
         CHECK(WDDM20_VP_RT_INDEX_FROM_ANY_SHADER == 1u);
         CHECK(WDDM22_RUNTIME_SHADER_CACHE == 1u);

         /* 128～158 与 200 逐个输入：两个纯函数的应答范围互不重叠。11.1 的
          * 七类（128/129/131/132/134/136/137）由 D3D11CapsAnswer 答，2.0 起的
          * 十三类（143/145/146/147/149/150/151/152/153/154/155/156/157）由
          * Wddm20CapsAnswer 答；其余空档与表外类型两边都不答，GetCaps 保持
          * 清零的缓冲区并回 S_OK（应答的 S_OK 在 Adapter.cpp 的调用点，单测
          * 核的是"不答"这一半）。 */
         for (unsigned t = 128u; t <= 158u; ++t) {
            unsigned words11[D3D11_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
            unsigned nwords11 = 7u;
            const bool a11 = D3D11CapsAnswer(t, true, false, words11, &nwords11);
            const bool want11 = t == 128u || t == 129u || t == 131u ||
                                t == 132u || t == 134u || t == 136u ||
                                t == 137u;
            CHECK(a11 == want11);

            unsigned words20[WDDM20_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
            unsigned nwords20 = 7u;
            const bool a20 = Wddm20CapsAnswer(t, 8u, true, true, words20, &nwords20);
            const bool want20 = t == CAPS_TYPE_D3D11_OPTIONS2 ||
                                t == CAPS_TYPE_MEMORY_ARCHITECTURE ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT_SETS ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT_OLD ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT ||
                                t == CAPS_TYPE_SWIZZLE_PATTERN ||
                                t == CAPS_TYPE_WDDM20_RESERVED ||
                                t == CAPS_TYPE_D3D11_OPTIONS3 ||
                                t == CAPS_TYPE_GPUVA_CAPS ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT1 ||
                                t == CAPS_TYPE_SHADERCACHE ||
                                t == CAPS_TYPE_TEXTURE_LAYOUT_2_2 ||
                                t == CAPS_TYPE_SWIZZLE_PATTERN_2_2;
            CHECK(a20 == want20);
            if (!a20) {
               CHECK(nwords20 == 0u && words20[0] == 0xdeadbeefu &&
                     words20[1] == 0xfeedfaceu);
            }
         }
         {
            unsigned words20[WDDM20_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
            unsigned nwords20 = 7u;
            CHECK(!Wddm20CapsAnswer(200u, 8u, true, true, words20, &nwords20));
            CHECK(nwords20 == 0u && words20[0] == 0xdeadbeefu &&
                  words20[1] == 0xfeedfaceu);
            CHECK(!D3D11CapsAnswer(200u, true, false, words20, &nwords20));
         }
      }
   }
}

void
test_caps_answer_default_and_pipeline(void)
{
   {
   unsigned words[D3D11_CAPS_MAX_WORDS];
   unsigned nwords;
      /* 缺省开时 11.1 能力照"开关开"答（开发板 dwm 收到的原值
）；三处关闭与回退
       * 开关开着时一概不答 */
      {
         const D3D11SwitchSource def = EvaluateD3D11Switch(false, NULL, false, false, false);
         CHECK(D3D11CapsAnswer(131, D3D11SwitchIsOn(def), false, words, &nwords) &&
               nwords == 2 && words[0] == 1 && words[1] == 1);
         CHECK(D3D11CapsAnswer(134, D3D11SwitchIsOn(def), false, words, &nwords) &&
               nwords == 2 && words[0] == 2 && words[1] == 2);
         const D3D11SwitchSource offs[] = {
            EvaluateD3D11Switch(false, "0", false, false, false),
            EvaluateD3D11Switch(false, NULL, true, false, false),
            EvaluateD3D11Switch(false, NULL, false, true, false),
            EvaluateD3D11Switch(true, NULL, false, false, false),
         };
         for (size_t i = 0; i < sizeof offs / sizeof offs[0]; i++) {
            for (unsigned t = 128; t <= 137; t++) {
               if (t == 133 || t == 135)
                  continue;   /* 空档，本来就不答 */
               CHECK(!D3D11CapsAnswer(t, D3D11SwitchIsOn(offs[i]), false, words, &nwords));
            }
         }
      }

      /* 130 走 PipelineSupportCaps：值由回退开关与最终最高档定，最高档按第二十
       * 一节取 min(11_1, 关闭开关的上限, 预核结论)，测试开关只免预核（见第 32
       * 节的逐值表） */
      CHECK(PipelineSupportCaps(true, 1u) == 0x3u);
      CHECK(PipelineSupportCaps(false, 1u) == 0u);
   }
}

void
test_cb_window(void)
{
   /* 19. 11.x 常量缓冲的窗口（文件头第九节）：pFirstConstant /
    *    pNumConstants 的单位是着色器常数（16 B），折成 pipe_constant_buffer 的
     *   buffer_offset / buffer_size。个数钳到剩余长度；偏移越界给空窗口并置
     *    out_of_range（调用点记原因日志）。缓冲尺寸取探针与 D3D11 的真实值：
     *    d3d11probe.c 的 d3d111_vs_cb1 用 64 槽 float4（1024 B）按 first=16/num=16
     *    绑定；D3D11 常量
     *    缓冲上限 4096 常数（64 KiB）。 */
   {
      /* 没绑缓冲：空窗口，不算越界（10.x 路径同值） */
      CbWindow w = CbWindowFor(false, 0, false, 0, false, 0);
      CHECK(w.offset == 0 && w.size == 0 && !w.out_of_range);

      /* 两样都不给 = 10.x 语义（整个缓冲），开关关的 10.x 路径走的就是这组值 */
      w = CbWindowFor(true, 1024, false, 0, false, 0);
      CHECK(w.offset == 0 && w.size == 1024 && !w.out_of_range);

      /* 偏移 0：first=0 与没给 first 同值；个数给多少是多少 */
      w = CbWindowFor(true, 1024, true, 0, true, 16);
      CHECK(w.offset == 0 && w.size == 256 && !w.out_of_range);

      /* 偏移非 0：探针 d3d111_vs_cb1 的实际绑定（first=16 num=16，1024 B 缓冲） */
      w = CbWindowFor(true, 1024, true, 16, true, 16);
      CHECK(w.offset == 256 && w.size == 256 && !w.out_of_range);

      /* 只给偏移不给个数：剩余整段 */
      w = CbWindowFor(true, 1024, true, 16, false, 0);
      CHECK(w.offset == 256 && w.size == 768 && !w.out_of_range);

      /* 只给个数不给偏移：从头数 */
      w = CbWindowFor(true, 1024, false, 0, true, 16);
      CHECK(w.offset == 0 && w.size == 256 && !w.out_of_range);

      /* 个数 0：空窗口，不算越界 */
      w = CbWindowFor(true, 1024, true, 16, true, 0);
      CHECK(w.offset == 256 && w.size == 0 && !w.out_of_range);

      /* 个数上限：D3D11 常量缓冲最大 4096 常数（64 KiB），整个缓冲装得下 */
      w = CbWindowFor(true, 4096 * 16, false, 0, true, 4096);
      CHECK(w.offset == 0 && w.size == 4096 * 16 && !w.out_of_range);

      /* 个数超过剩余长度：钳到剩余（first=48 num=17，末尾只剩 16 常数） */
      w = CbWindowFor(true, 1024, true, 48, true, 17);
      CHECK(w.offset == 768 && w.size == 256 && !w.out_of_range);

      /* 正好贴到缓冲末尾：不算越界 */
      w = CbWindowFor(true, 1024, true, 48, true, 16);
      CHECK(w.offset == 768 && w.size == 256 && !w.out_of_range);

      /* 偏移越界：first 起在缓冲末尾之外（= 末尾或再往后），空窗口并置位 */
      w = CbWindowFor(true, 1024, true, 64, true, 16);
      CHECK(w.offset == 0 && w.size == 0 && w.out_of_range);
      w = CbWindowFor(true, 1024, true, 65, true, 16);
      CHECK(w.size == 0 && w.out_of_range);

      /* 越界还要算得了撑爆 32 位的乘法：0x10000000 常数 × 16 = 2^32，先乘完
       * 再比会把偏移折回 0、误当整个缓冲——内部按 64 位算 */
      w = CbWindowFor(true, 1024, true, 0x10000000u, true, 16);
      CHECK(w.size == 0 && w.out_of_range);
      w = CbWindowFor(true, 4096 * 16, true, 0xffffffffu, false, 0);
      CHECK(w.size == 0 && w.out_of_range);

      /* 非 16 常数倍的值：运行时在 API 层把这类调用整个丢掉（探针实测，
       * graphics-probes README），DDI 侧照算不依赖那条规则 */
      w = CbWindowFor(true, 1024, true, 4, true, 1);
      CHECK(w.offset == 64 && w.size == 16 && !w.out_of_range);

      /* 常数 = 16 B 的字面量对齐（Shader.cpp 与 panfrost 的对齐要求都靠它） */
      CHECK(CB_CONSTANT_BYTES == 16u);
   }
}

void
test_dxgi_table_version(void)
{
   /* 20. DXGI 基础函数表的版本（文件头第十节）：按表版本填 1.0～1.3。
    *     DxgiTableFor 是 WDK 判版本宏（IS_DXGI1_x_BASE_FUNCTIONS）的逐条转写，
    *     与真实宏同判在 DxgiFns.cpp 用 static_assert 核；这里测纯函数本身的
    *     代表点。Version 低 16 位是运行时产品版本——开发板 dwm 实测 0x177a
     *    （开发板实测，DxgiFns.cpp 的注释同值）。 */
   {
      /* 1.0：10.1 接口、Version 低 16 位 < 6009（GetSupportedVersions 报的低
       * 32 位 0x00010000 就是这种）；11.x 接口 < 9 同样只有 1.0 的 7 项 */
      CHECK(DxgiTableFor(0x000a0002, 0x00010000) == DXGI_TABLE_1_0);
      CHECK(DxgiTableFor(0x000b000a, 0x00020000) == DXGI_TABLE_1_0);

      /* 1.1（8 项，多 pfnResolveSharedResource）：10.x 接口看产品版本 ≥ 6009
       *（开发板 dwm 的 0x177a）；11.x 看 ≥ 9 */
      CHECK(DxgiTableFor(0x000a0002, 0x0001177a) == DXGI_TABLE_1_1);
      CHECK(DxgiTableFor(0x000a0002, 0x00011779) == DXGI_TABLE_1_1);
      CHECK(DxgiTableFor(0x000b000a, 0x0001177a) == DXGI_TABLE_1_1);
      /* 11.0_7：Version 低 16 位恰好贴线 9 也算 1.1（0x00020001 的低 16 位是
       * 1，按宏是 1.0——11.x 的判据看的是 Version 低 16 位，不是 build） */
      CHECK(DxgiTableFor(0x000b000b, 0x00020009) == DXGI_TABLE_1_1);
      CHECK(DxgiTableFor(0x000b000b, 0x00020001) == DXGI_TABLE_1_0);

      /* 1.2（15 项，多 Blt1 / 让出与收回 / 多平面叠加四槽）：判的是接口本身
       * 的 minor ≥ 14（11.1 RC 起），与 Version 无关——11.1 接口退化 Version
       * 也是 1.2；11.0（minor 10/11）到不了 */
      CHECK(DxgiTableFor(0x000b000e, 0x0001177a) == DXGI_TABLE_1_2);
      CHECK(DxgiTableFor(0x000b000f, 0x00000000) == DXGI_TABLE_1_2);
      CHECK(DxgiTableFor(0x000b000f, 0x0001177a) == DXGI_TABLE_1_2);
      CHECK(DxgiTableFor(0x000b000a, 0x0001177a) == DXGI_TABLE_1_1);

      /* 1.3（18 项，多 Present1 / CheckPresentDurationSupport）：接口 ≥ WDDM
       * 1.3（0x000b0010）才到，一直到 2.0 的前一档（0x000b001f）都是 1.3；
       * 更高 major 一样 */
      CHECK(DxgiTableFor(0x000b0010, 0x00010000) == DXGI_TABLE_1_3);
      CHECK(DxgiTableFor(0x000b001f, 0x00010000) == DXGI_TABLE_1_3);

      /* 1.4（21 项，多 TrimResidencySet / 叠加颜色空间核对 /
       * PresentMultiplaneOverlay1）：接口 ≥ WDDM 2.0（0x000b0020）、不到
       * 2.1（0x000b0022）。2.1 接口的 minor 是 34（0x22）、2.0 的 minor 是 32
       * （0x20）[SDK: um/d3d10umddi.h]。 */
      CHECK(DxgiTableFor(0x000b0020, 0x00010000) == DXGI_TABLE_1_4);
      CHECK(DxgiTableFor(0x000b0021, 0x00010000) == DXGI_TABLE_1_4);

      /* 1.5（22 项，让出槽换 OfferResources1、尾部加 ReclaimResources1）：
       * 接口 ≥ WDDM 2.1（0x000b0022），到 2.2（0x000b0023）且 Version 高 16 位
       * 小于 5 为止。 */
      CHECK(DxgiTableFor(0x000b0022, 0x00000000) == DXGI_TABLE_1_5);
      CHECK(DxgiTableFor(0x000b0022, 0x0001177a) == DXGI_TABLE_1_5);
      CHECK(DxgiTableFor(0x000b0022, 0xffff0000) == DXGI_TABLE_1_5);   /* 2.1 不看 Version */
      CHECK(DxgiTableFor(0x000b0023, 0x00020005) == DXGI_TABLE_1_5);
      CHECK(DxgiTableFor(0x000b0023, 0x00040000) == DXGI_TABLE_1_5);

      /* 1.6.1（22 项，与 1.5 同序，Present1 与 PresentMultiplaneOverlay1 带旋转
       * 提示）：IS_DXGI1_6_1_BASE_FUNCTIONS 的原文——接口大于 2.2，或等于 2.2 且
       * Version 高 16 位 ≥ 5 [SDK: um/d3d10umddi.h]。开发板实测的缺省
       * 2.6 接口 0x000b0027 是这一档。 */
      CHECK(DxgiTableFor(0x000b0023, 0x00050000) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000b0023, 0x0005177a) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000b0024, 0x00000000) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000b0027, 0x00020004) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000b0027, 0x00040000) == DXGI_TABLE_1_6_1);
      CHECK(DxgiTableFor(0x000c0000, 0x00000000) == DXGI_TABLE_1_6_1);

      /* 表项数与 dxgiddi.h 的六张表一致（结构体侧另有 DxgiFns.cpp 的
       * static_assert 按成员逐个核） */
      CHECK(DXGI_TABLE_ITEMS_1_0 == 7 && DXGI_TABLE_ITEMS_1_1 == 8 &&
            DXGI_TABLE_ITEMS_1_2 == 15 && DXGI_TABLE_ITEMS_1_3 == 18 &&
            DXGI_TABLE_ITEMS_1_4 == 21 && DXGI_TABLE_ITEMS_1_5 == 22 &&
            DXGI_TABLE_ITEMS_1_6_1 == 22);

      /* 日志行的表版本串六档都给得出；1.0 与 1.1 的表版本串与预期逐字相同
       *（"1.0"、"1.1 (pfnResolveSharedResource filled)"；开关关时按日志逐行相同判断） */
      for (int v = DXGI_TABLE_1_0; v <= DXGI_TABLE_1_6_1; v++) {
         CHECK(DxgiTableName((DxgiTableVersion)v) != NULL);
         CHECK(strcmp(DxgiTableName((DxgiTableVersion)v), "?") != 0);
      }
      CHECK(strcmp(DxgiTableName(DXGI_TABLE_1_0), "1.0") == 0);
      CHECK(strcmp(DxgiTableName(DXGI_TABLE_1_1),
                   "1.1 (pfnResolveSharedResource filled)") == 0);
      /* CreateDevice 行的判据是 "DXGI base table 1.4" / "1.5" 开头 */
      CHECK(strncmp(DxgiTableName(DXGI_TABLE_1_4), "1.4", 3) == 0);
      CHECK(strncmp(DxgiTableName(DXGI_TABLE_1_5), "1.5", 3) == 0);
      CHECK(strncmp(DxgiTableName(DXGI_TABLE_1_6_1), "1.6.1", 5) == 0);
      CHECK(strncmp(DxgiTableName(DXGI_TABLE_1_2), "1.2", 3) == 0);

      /* 让出与收回未接时的应答：DxgiFns.cpp 的 _OfferResources
       * / _ReclaimResources 照 UmdPolicy.h 的纯函数回——参数给了回 S_OK、
       * pDiscarded 逐个 FALSE（没让出过就没有内容被丢弃），参数没给回
       * E_INVALIDARG。写死的回执值与真实宏同判在 DxgiFns.cpp 用
       * static_assert，这里核值本身（单测不要 WDK 头）。这两个入口的边界
       * 按 SDK 头传入，尚未在开发板上验证 [SDK: um/dxgiddi.h 的 DXGI_DDI_BASE_FUNCTIONS]：
       * Resources 0（空数组）、1、多个（pDiscarded 按 Resources 个数给，
       * 越界下标不该发生、同 FALSE），Offer 的 Priority 不影响应答。 */
      CHECK(DXGI_REPLY_S_OK == 0);
      CHECK(DXGI_REPLY_E_INVALIDARG == (long)0x80070057);
      CHECK(DxgiOfferReclaimReplyFor(true) == DXGI_REPLY_S_OK);
      CHECK(DxgiOfferReclaimReplyFor(false) == DXGI_REPLY_E_INVALIDARG);
      for (unsigned r = 0; r <= 4; ++r) {
         for (unsigned i = 0; i <= r; ++i) {   /* 越界一项也核：同 FALSE */
            CHECK(!DxgiReclaimDiscardedFor(i, r));
         }
      }
   }
}

void
test_forced_sample_count(void)
{
   /* 21. 11.1 光栅状态的强制采样数（文件头第十一节）：合法值按功能规范 3.5.6.1
    *     节是 0、1、4、8、16，2 与其余值拒；软件屏上大于 1 拒。不为 0 又绑 DSV
    *     或开深度测试是未定义的组合。SDK 的 D3D11_1_DDI_RASTERIZER_DESC 结构没有
    *     列取值 [SDK: um/d3d10umddi.h]，边界按 0～17 逐值传入，另传入 0xFFFFFFFF。 */
   {
      /* panfrost 屏：规范的五个取值收下，逐个核判定 */
      CHECK(ForcedSampleCountVerdictFor(0, false) == FSC_ACCEPT);
      CHECK(ForcedSampleCountVerdictFor(1, false) == FSC_ACCEPT_FORCED);
      CHECK(ForcedSampleCountVerdictFor(4, false) == FSC_ACCEPT_FORCED);
      CHECK(ForcedSampleCountVerdictFor(8, false) == FSC_ACCEPT_FORCED);
      CHECK(ForcedSampleCountVerdictFor(16, false) == FSC_ACCEPT_FORCED);
      /* 2 不是规范的取值；WARP 对 2 回 0x80070057
       * （rk3588gpu-win/docs/d3d11/validation/probe-fl/reference.md） */
      CHECK(ForcedSampleCountVerdictFor(2, false) == FSC_REJECT);
      CHECK(ForcedSampleCountVerdictFor(2, true) == FSC_REJECT);

      /* 0～17 逐值：只有 0、1、4、8、16 收 */
      for (unsigned v = 0; v <= 17; ++v) {
         const ForcedSampleCountVerdict got = ForcedSampleCountVerdictFor(v, false);
         const bool accepted = v == 0 || v == 1 || v == 4 || v == 8 || v == 16;
         CHECK((got != FSC_REJECT) == accepted);
      }
      CHECK(ForcedSampleCountVerdictFor(0xffffffffu, false) == FSC_REJECT);
      /* 大于 16 的值（运行时不该送）同样拒 */
      CHECK(ForcedSampleCountVerdictFor(32, false) == FSC_REJECT);
      CHECK(ForcedSampleCountVerdictFor(0x7fffffffu, false) == FSC_REJECT);

      /* 开发板 dwm 建光栅状态实际送的值：1，拒绝时 dwm 崩溃重启
       * 两种屏都收。 */
      const unsigned dwm_fsc = 1;
      CHECK(ForcedSampleCountVerdictFor(dwm_fsc, false) == FSC_ACCEPT_FORCED);
      CHECK(ForcedSampleCountVerdictFor(dwm_fsc, true) == FSC_ACCEPT_FORCED);

      /* 软件屏（softpipe / llvmpipe）：没有 panfrost 的强制采样数入口，
       * 0 与 1 收，大于 1 一律拒。 */
      CHECK(ForcedSampleCountVerdictFor(0, true) == FSC_ACCEPT);
      for (unsigned v = 2; v <= 17; ++v)
         CHECK(ForcedSampleCountVerdictFor(v, true) == FSC_REJECT);
      CHECK(ForcedSampleCountVerdictFor(0xffffffffu, true) == FSC_REJECT);

      /* constexpr：编译期可用（与 DxgiTableFor 同口径） */
      static_assert(ForcedSampleCountVerdictFor(1, false) == FSC_ACCEPT_FORCED,
                    "ForcedSampleCount=1 must be accepted");
      static_assert(ForcedSampleCountVerdictFor(2, false) == FSC_REJECT,
                    "ForcedSampleCount=2 is not a valid value");
      static_assert(ForcedSampleCountVerdictFor(16, false) == FSC_ACCEPT_FORCED,
                    "ForcedSampleCount=16 must be accepted on a panfrost screen");
      static_assert(ForcedSampleCountVerdictFor(16, true) == FSC_REJECT,
                    "ForcedSampleCount=16 must be rejected on a software screen");

      /* 与深度模板状态的组合：不为 0 时绑了深度模板视图或开了深度测试都是规格
       * 未定义的组合，四组输入的每一种都核；取值 0 无论绑什么都不算冲突。 */
      for (unsigned v = 0; v <= 17; ++v) {
         for (int dsv = 0; dsv <= 1; ++dsv) {
            for (int depth = 0; depth <= 1; ++depth) {
               const bool want = v != 0 && (dsv || depth);
               CHECK(ForceSampleCountDepthConflictFor(v, dsv != 0, depth != 0) == want);
            }
         }
      }
      CHECK(ForceSampleCountDepthConflictFor(0xffffffffu, true, true));
      CHECK(ForceSampleCountDepthConflictFor(0xffffffffu, false, false) == false);

      /* 开发板 dwm 送的 1：没有深度模板视图、深度测试关，不冲突；同一个取值绑了
       * DSV 就冲突。 */
      CHECK(ForceSampleCountDepthConflictFor(dwm_fsc, false, false) == false);
      CHECK(ForceSampleCountDepthConflictFor(dwm_fsc, true, false));

      static_assert(!ForceSampleCountDepthConflictFor(0, true, true),
                    "ForcedSampleCount=0 is never the undefined combination");
      static_assert(ForceSampleCountDepthConflictFor(1, true, false),
                    "ForcedSampleCount=1 with a depth-stencil view is undefined");
      static_assert(ForceSampleCountDepthConflictFor(16, false, true),
                    "ForcedSampleCount=16 with depth testing is undefined");

      /* 绑哪一份光栅变体。开发板实测的三项探针输入：tir_cov 与 uavonly_fsc 是
       * 强制采样数 4、帧缓冲 1 个采样（无附件时帧缓冲采样数取强制采样数，见下面
       * NoAttachmentSamplesFor）；fsc1_msaa 是强制采样数 1、4 倍目标，按功能规范
       * 3.5.6.2 节 SampleMask 要生效，用多重采样变体。dwm 送的 1 配单采样目标仍用
       * 单采样变体。采样数 0 与未列出的强制采样数（3、7、32、0xFFFFFFFF）各传入
       * 一遍。 */
      CHECK(!RasterizerUsesMultisampleVariant(0, 1));
      CHECK(RasterizerUsesMultisampleVariant(0, 4));
      CHECK(!RasterizerUsesMultisampleVariant(dwm_fsc, 1));
      CHECK(RasterizerUsesMultisampleVariant(1, 4));      /* fsc1_msaa */
      CHECK(RasterizerUsesMultisampleVariant(4, 1));      /* tir_cov */
      CHECK(RasterizerUsesMultisampleVariant(4, 4));      /* uavonly_fsc 无附件 */
      CHECK(RasterizerUsesMultisampleVariant(8, 1));
      CHECK(RasterizerUsesMultisampleVariant(16, 1));
      CHECK(!RasterizerUsesMultisampleVariant(1, 0));
      CHECK(!RasterizerUsesMultisampleVariant(0, 0));
      CHECK(RasterizerUsesMultisampleVariant(3, 1));
      CHECK(RasterizerUsesMultisampleVariant(7, 0));
      CHECK(RasterizerUsesMultisampleVariant(32, 1));
      CHECK(RasterizerUsesMultisampleVariant(0xffffffffu, 1));
      static_assert(RasterizerUsesMultisampleVariant(4, 1),
                    "ForcedSampleCount=4 on a single-sample target uses the multisample variant");
      static_assert(RasterizerUsesMultisampleVariant(1, 4),
                    "ForcedSampleCount=1 on a 4x target uses the multisample variant");
      static_assert(!RasterizerUsesMultisampleVariant(1, 1),
                    "ForcedSampleCount=1 on a single-sample target stays on the original variant");

      /* 无附件帧缓冲的采样数（功能规范 3.5.6.4 节）：0 与 1 都是单采样，4、8、16
       * 原样。uavonly_fsc 的 0 一档与 4 一档是开发板实测的两组输入。 */
      CHECK(NoAttachmentSamplesFor(0) == 1u);
      CHECK(NoAttachmentSamplesFor(1) == 1u);
      CHECK(NoAttachmentSamplesFor(4) == 4u);
      CHECK(NoAttachmentSamplesFor(8) == 8u);
      CHECK(NoAttachmentSamplesFor(16) == 16u);
      for (unsigned v = 0; v <= 17; ++v) {
         if (ForcedSampleCountVerdictFor(v, false) == FSC_REJECT)
            continue;
         CHECK(NoAttachmentSamplesFor(v) == (v > 1 ? v : 1u));
      }
      static_assert(NoAttachmentSamplesFor(0) == 1u,
                    "a no-attachment framebuffer without forced samples is single-sampled");

      /* 无附件帧缓冲的宽高按等级取最大渲染目标尺寸，各等级都非零。等级 0～8 与
       * 表外的 9、31 逐值；开发板上建过的两档是缺省的 10_1（1）与开关下的
       * 11_1（3）。 */
      static const unsigned extent_want[9] = {
         8192u, 8192u, 16384u, 16384u, 2048u, 2048u, 4096u, 16384u, 16384u,
      };
      for (unsigned level = 0; level < 9; ++level)
         CHECK(NoAttachmentFramebufferExtentFor(level) == extent_want[level]);
      CHECK(NoAttachmentFramebufferExtentFor(9u) == 8192u);
      CHECK(NoAttachmentFramebufferExtentFor(31u) == 8192u);
      CHECK(NoAttachmentFramebufferExtentFor(1u) == 8192u);
      CHECK(NoAttachmentFramebufferExtentFor(3u) == 16384u);
      static_assert(NoAttachmentFramebufferExtentFor(1u) != 0u,
                    "10_1 no-attachment framebuffers are not 0x0");

      /* 软件屏上做不到的两种光栅化（只写日志）。开发板对照的电脑软件屏：uavonly_fsc 的 0 一档读回全 0
       * （无附件且绑了 UAV，覆盖系统值是 0）；只解开渲染目标（UAV 也空）不拒绝，
       * 否则收尾解绑会拆设备。fsc1_msaa 建 4 倍目标时回 0x8007000e
       * （softpipe 不收 sample_count>1）。10_x 的空帧缓冲不在这条拒绝里。
       * 采样数 0、2、3、7、32 与颜色附件数 0、8 各输入一遍。 */
      CHECK(SoftwareRasterRejectFor(false, true, 0, false, 1, true) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(false, true, 1, false, 4, false) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, false, 0, false, 1, true) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 0, false) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 1, false) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 0, true) == SW_RASTER_NO_ATTACHMENT);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 1, true) == SW_RASTER_NO_ATTACHMENT);
      CHECK(SoftwareRasterRejectFor(true, true, 1, false, 1, true) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 0, true, 1, true) == SW_RASTER_OK);
      CHECK(SoftwareRasterRejectFor(true, true, 1, false, 4, false) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 4, true) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 8, true, 2, false) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 8, false, 3, true) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 0, false, 7, true) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, false, 1, false, 32, false) == SW_RASTER_MULTISAMPLE);
      CHECK(SoftwareRasterRejectFor(true, true, 8, false, 0, true) == SW_RASTER_OK);
      static_assert(SoftwareRasterRejectFor(true, true, 0, false, 1, true) ==
                       SW_RASTER_NO_ATTACHMENT,
                    "a software screen rejects UAV-only rendering with no attachment");
      static_assert(SoftwareRasterRejectFor(true, true, 0, false, 1, false) ==
                       SW_RASTER_OK,
                    "unbinding render targets on a software screen is not a rejection");
      static_assert(SoftwareRasterRejectFor(true, true, 1, false, 4, false) ==
                       SW_RASTER_MULTISAMPLE,
                    "a software screen rejects a 4x framebuffer");
   }
}

void
test_pan_draw_state_tristate(void)
{
   /* ---- 第 25 节：prepare_draw 换批时的三态复位 ---------------------
    * 开发板 Explorer 的 abort 解析到 pan_cmdstream.c 的 assert：旧批次被
    * 跳过的绘制留下相反的 tristate，且没有绘制或计算任务。这里输入触发该
    * 断言的计数与三态值；开发板日志未记各字段数值，不伪称它们来自日志。 */
   {
      struct mock_batch {
         unsigned draw_count, compute_count;
         unsigned line_smoothing, sprite_coord_origin, first_provoking_vertex;
      } b;

      /* draw_count=0、compute_count=0：批次可复用，三种旧值都清成 UNSET。 */
      b.draw_count = 0;
      b.compute_count = 0;
      b.line_smoothing = U_TRISTATE_YES;
      b.sprite_coord_origin = U_TRISTATE_NO;
      b.first_provoking_vertex = U_TRISTATE_YES;
      panfrost_reset_empty_batch_draw_state(&b);
      CHECK(b.line_smoothing == U_TRISTATE_UNSET);
      CHECK(b.sprite_coord_origin == U_TRISTATE_UNSET);
      CHECK(b.first_provoking_vertex == U_TRISTATE_UNSET);

      /* 反向组合也清：状态从 NO 变 YES 与从 YES 变 NO 都可能触发冲突。 */
      b.line_smoothing = U_TRISTATE_NO;
      b.sprite_coord_origin = U_TRISTATE_YES;
      b.first_provoking_vertex = U_TRISTATE_NO;
      panfrost_reset_empty_batch_draw_state(&b);
      CHECK(b.line_smoothing == U_TRISTATE_UNSET);
      CHECK(b.sprite_coord_origin == U_TRISTATE_UNSET);
      CHECK(b.first_provoking_vertex == U_TRISTATE_UNSET);

      /* 已有绘制任务：状态可能已编进任务，三个值都必须保留。 */
      b.draw_count = 1;
      b.line_smoothing = U_TRISTATE_NO;
      b.sprite_coord_origin = U_TRISTATE_YES;
      b.first_provoking_vertex = U_TRISTATE_NO;
      panfrost_reset_empty_batch_draw_state(&b);
      CHECK(b.line_smoothing == U_TRISTATE_NO);
      CHECK(b.sprite_coord_origin == U_TRISTATE_YES);
      CHECK(b.first_provoking_vertex == U_TRISTATE_NO);

      /* 只有计算任务同样不能动（几何着色器的软件变体会走计算派发）。 */
      b.draw_count = 0;
      b.compute_count = 1;
      panfrost_reset_empty_batch_draw_state(&b);
      CHECK(b.line_smoothing == U_TRISTATE_NO);
      CHECK(b.sprite_coord_origin == U_TRISTATE_YES);
      CHECK(b.first_provoking_vertex == U_TRISTATE_NO);
   }
}

void
test_fl11_switch_and_level(void)
{
   /* 32. 功能等级测试开关与等级取出（D11 工作流，文件头第二十节）：开关取值
    *     不设、1、0、true、" 1"、11；与回退开关（RK_UMD_FL100）开、D3D11.1 接口
    *     开关（RK_UMD_D3D11）关的组合；3DPIPELINESUPPORT 的值（最高档 10_1、
    *     11_0、11_1、12_x 与表外值）；129 着色器能力的计算位按最终最高档报，
    *     到 11_0 或 11_1 才报；D3D11DDI_3DPIPELINELEVEL 的每个值（0～8，含
    *     9_x 的 4～6 与 12_0、12_1 的 7、8）经取出函数后的存值与日志文本。
    *     缺省最高档 = min(11_1, 关闭开关的上限, 预核结论)，测试开关只免预核；
    *     最高档仍在 10_x 时 130 报 0x3、129 全 0（第 18 节的原值用例）。 */
   {
      /* 开关取值（Fl11SwitchIsOn(false, true, env)）：恰为 "1" 才开，EnvFlagIsOne
       * 的严格判法（不认 0、空串、true、带空格、其它数字、超长、未设） */
      CHECK(Fl11SwitchIsOn(false, true, "1"));
      CHECK(!Fl11SwitchIsOn(false, true, NULL));    /* 不设：缺省关 */
      CHECK(!Fl11SwitchIsOn(false, true, ""));      /* 空串 */
      CHECK(!Fl11SwitchIsOn(false, true, "0"));
      CHECK(!Fl11SwitchIsOn(false, true, "true"));
      CHECK(!Fl11SwitchIsOn(false, true, " 1"));    /* 前导空格 */
      CHECK(!Fl11SwitchIsOn(false, true, "1 "));    /* 尾随空格 */
      CHECK(!Fl11SwitchIsOn(false, true, "11"));    /* 其它取值 */
      CHECK(!Fl11SwitchIsOn(false, true, "1x"));

      /* 组合：回退开关最优先（RK_UMD_FL100 开着时 env=1 也不开）；D3D11.1 接口
       * 开关关着时同样不开。两道前置没过时环境变量的取值不影响结果。 */
      CHECK(!Fl11SwitchIsOn(true, true, "1"));
      CHECK(!Fl11SwitchIsOn(true, false, "1"));
      CHECK(!Fl11SwitchIsOn(false, false, "1"));
      CHECK(!Fl11SwitchIsOn(true, true, NULL));
      CHECK(!Fl11SwitchIsOn(true, false, NULL));
      CHECK(!Fl11SwitchIsOn(false, false, NULL));

      /* 3DPIPELINESUPPORT（GetCaps 130 类的值）：highest = 最高要报的档。
       * 最高档为 10_1 时报 10_0 与 10_1 两位（0x3）；11_0 加 1 << 2；11_1
       * 再加 1 << 3；12_x 及以上按 11_1 算（本驱动不报 12_x）；回退开关开着回 0。 */
      CHECK(PipelineSupportCaps(true, 0u) == 0x3u);   /* highest 低于 10_1：fl101 开着仍报两档 */
      CHECK(PipelineSupportCaps(true, 1u) == 0x3u);   /* 最高档 10_1：关闭开关退到 10_1 时 */
      CHECK(PipelineSupportCaps(true, 2u) == 0x7u);   /* 11_0 */
      CHECK(PipelineSupportCaps(true, 3u) == 0xFu);   /* 11_1：测试开关或预核到 11_1 时 */
      CHECK(PipelineSupportCaps(true, 4u) == 0xFu);   /* 9_1 的枚举值比 11_0 大，仍只报到 11_1 */
      CHECK(PipelineSupportCaps(true, 7u) == 0xFu);   /* 12_0 */
      CHECK(PipelineSupportCaps(true, 8u) == 0xFu);   /* 12_1 */
      CHECK(PipelineSupportCaps(true, 9u) == 0xFu);   /* 表外值 */
      CHECK(PipelineSupportCaps(false, 1u) == 0u);    /* 回退开关开着 */
      CHECK(PipelineSupportCaps(false, 3u) == 0u);

      /* 129（D3D11DDICAPS_SHADER）：最终最高档仍在 10_x 时全 0；到 11_0 或 11_1
       * 时报计算位——FL 11_x 的设备必须有计算，运行时拿这一位核，全 0 就不认
       * 11_x 设备（PC 实测；参照 ref/virtio-win-mesa 的 GetCaps 同位，MIT）。
       * 同一档还报模板参考值位（0x10）：11_x 的像素着色器可以写
       * SV_StencilRef；以及附加格式的有类型读位（0x20）：15 个成组格式与可选
       * 格式的有类型读可用。双精度照旧不报；D3D11.1 接口开关关着时不答。 */
      {
         unsigned w;
         unsigned nw;
         CHECK(D3D11CapsAnswer(129u, true, false, &w, &nw) && nw == 1 && w == 0u);
         CHECK(D3D11CapsAnswer(129u, true, true, &w, &nw) && nw == 1 &&
               w == (CAPS_SHADER_COMPUTE_4X | CAPS_SHADER_SPECIFIED_STENCIL_REF |
                     CAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS));
         CHECK(CAPS_SHADER_SPECIFIED_STENCIL_REF == 0x10u);
         CHECK(CAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS == 0x20u);
         CHECK(D3D11CapsAnswer(129u, false, true, &w, &nw) == false);
         CHECK(D3D11CapsAnswer(131u, true, true, &w, &nw) && nw == 2);   /* 其余类不受 fl11 影响 */
      }

      /* 等级取出与日志：0～8 每档把 Flags 原样输入（5 位等级摊在 0xCE 上，低 3
       * 位在 0xE 移 1 位、高 2 位在 0xC0 移 3 位 [SDK: um/d3d10umddi.h 的
       * D3D11DDI_EXTRACT_3DPIPELINELEVEL_FROM_FLAGS]；与 WDK 宏同判的 static_assert
       * 在 Device.cpp）。存值 = Device::pipeline_level 的写入值，日志文本 =
       * Fl3DPipelineLevelName。 */
      static const struct {
         unsigned flags;
         unsigned level;       /* 存值 */
         const char *name;     /* 日志文本 */
      } lv[9] = {
         { 0x00u, 0u, "10_0" },
         { 0x02u, 1u, "10_1" },
         { 0x04u, 2u, "11_0" },
         { 0x06u, 3u, "11_1" },
         { 0x08u, 4u, "9_1" },
         { 0x0Au, 5u, "9_2" },
         { 0x0Cu, 6u, "9_3" },
         { 0x0Eu, 7u, "12_0" },
         { 0x40u, 8u, "12_1" },
      };
      for (unsigned i = 0; i < sizeof lv / sizeof lv[0]; i++) {
         const unsigned got = Extract3DPipelineLevel(lv[i].flags);
         CHECK(got == lv[i].level);
         CHECK(Fl3DPipelineLevelName(got) == lv[i].name);   /* 字面量，比指针即可 */
      }
      /* 真实输入：电脑实测 11_0 设备的 Flags 是 0x00000004，11_1 设备是
       * 0x00000006（软件驱动模块的整链，见
       * rk3588gpu-win/docs/d3d11/fl11-1/reporting-11-1/testing.md）。名字与上面的逐值表同一份
       * 字面量。 */
      static const unsigned measured_flags[2] = { 0x00000004u, 0x00000006u };
      for (unsigned i = 0; i < 2; i++) {
         const unsigned got = Extract3DPipelineLevel(measured_flags[i]);
         CHECK(got == lv[2 + i].level);
         CHECK(Fl3DPipelineLevelName(got) == lv[2 + i].name);
      }

      /* 无关标志位不进等级：运行时还会送 SINGLE_THREADED 等位 */
      CHECK(Extract3DPipelineLevel(0x1Au) == 5u);   /* 0x10 在场 + 9_2 的 0x8|0x2 */
      CHECK(Extract3DPipelineLevel(0x50u) == 8u);   /* 0x10 在场 + 12_1 的 0x40 */
      CHECK(Extract3DPipelineLevel(0xFFFFFFFFu) == 31u);   /* 全 1：五个位都收 */
      /* 名字表没覆盖的取值回 "?"（日志行另带数值，不丢信息） */
      const char *const unknown_name = "?";
      CHECK(Fl3DPipelineLevelName(9u) == unknown_name);
      CHECK(Fl3DPipelineLevelName(31u) == unknown_name);

      /* 11_x 判定：0～8 逐值只有 11_0（2）与 11_1（3）为真。9_x 的枚举值比
       * 11_0 大、12_x 更大，逐值判断才不会把 9_x 判成 11_x。表外值不为真。 */
      for (unsigned level = 0; level <= 8; ++level)
         CHECK(Is11PipelineLevel(level) == (level == 2u || level == 3u));
      CHECK(!Is11PipelineLevel(9u));
      CHECK(!Is11PipelineLevel(31u));
      /* 真实输入：电脑实测 11_0 与 11_1 设备的 Flags 分别取出 2 与 3 */
      CHECK(Is11PipelineLevel(Extract3DPipelineLevel(0x00000004u)));
      CHECK(Is11PipelineLevel(Extract3DPipelineLevel(0x00000006u)));
      CHECK(!Is11PipelineLevel(Extract3DPipelineLevel(0x0u)));
      CHECK(!Is11PipelineLevel(Extract3DPipelineLevel(0x2u)));
      CHECK(!Is11PipelineLevel(Extract3DPipelineLevel(0x8u)));
   }
}

void
test_ddi_limit_switch(void)
{
   /* 33. 接口档开关 RK_UMD_DDI（D11-OPT 工作流，文件头第二十一节）：
    *     六个字面量与不认识的取值逐个传入 DdiLimitFromEnv；缺省 26 与三处关闭
    *     开关的优先次序（EvaluateDdiLimit）；上限每档报出的条数与次序；与
    *     回退开关、D3D11.1 接口开关的组合；关闭开关命中时回到起点（接口档
     *     111）的 7 项。 */
   {
      /* 取值：恰为六个字面量才认；"111" 是有效取值（关闭开关，报 7 项）。
       * 其它取值按不设处理（缺省 26）且 invalid 为真。 */
      static const struct {
         const char *env;
         DdiLimit limit;
         bool invalid;
      } vals[] = {
         { NULL,   DDI_LIMIT_26,  false },   /* 不设：缺省 26 */
         { "",     DDI_LIMIT_26,  true },    /* 空串 */
         { "111",  DDI_LIMIT_111, false },
         { "13",   DDI_LIMIT_13,  false },
         { "20",   DDI_LIMIT_20,  false },
         { "21",   DDI_LIMIT_21,  false },
         { "22",   DDI_LIMIT_22,  false },
         { "26",   DDI_LIMIT_26,  false },
         { "0",    DDI_LIMIT_26,  true },
         { " 26",  DDI_LIMIT_26,  true },    /* 前导空格 */
         { "26 ",  DDI_LIMIT_26,  true },    /* 尾随空格 */
         { "260",  DDI_LIMIT_26,  true },    /* 多余字符 */
         { "1",    DDI_LIMIT_26,  true },
         { "13x",  DDI_LIMIT_26,  true },
         { "1111", DDI_LIMIT_26,  true },
      };
      for (size_t i = 0; i < sizeof vals / sizeof vals[0]; i++) {
         bool inv = false;
         const DdiLimit got = DdiLimitFromEnv(vals[i].env, &inv);
         CHECK(got == vals[i].limit);
         CHECK(inv == vals[i].invalid);
      }

      /* 关闭开关与优先次序：环境变量 → 固定路径 → DLL 同目录，前面的赢。
       * 环境变量选了一档时两处文件都不改结果；不认得时按不设处理，文件命中
       * 回 111，都没有时取缺省 26。 */
      {
         static const struct {
            const char *env;
            bool fixed_off;
            bool dll_off;
            DdiLimit want;
            bool want_invalid;
            DdiSwitchSource want_src;
         } rows[] = {
            { NULL,  false, false, DDI_LIMIT_26,  false, DDI_SWITCH_DEFAULT },
            { NULL,  true,  false, DDI_LIMIT_111, false, DDI_SWITCH_OFF_FIXED_FILE },
            { NULL,  false, true,  DDI_LIMIT_111, false, DDI_SWITCH_OFF_DLL_FILE },
            { NULL,  true,  true,  DDI_LIMIT_111, false, DDI_SWITCH_OFF_FIXED_FILE },
            { "26",  true,  true,  DDI_LIMIT_26,  false, DDI_SWITCH_ENV },
            { "13",  true,  true,  DDI_LIMIT_13,  false, DDI_SWITCH_ENV },
            { "111", false, false, DDI_LIMIT_111, false, DDI_SWITCH_ENV },
            { "111", true,  true,  DDI_LIMIT_111, false, DDI_SWITCH_ENV },
            { "0",   false, false, DDI_LIMIT_26,  true,  DDI_SWITCH_INVALID_ENV },
            { "0",   true,  false, DDI_LIMIT_111, true,  DDI_SWITCH_OFF_FIXED_FILE },
            { "0",   false, true,  DDI_LIMIT_111, true,  DDI_SWITCH_OFF_DLL_FILE },
            { "",    false, false, DDI_LIMIT_26,  true,  DDI_SWITCH_INVALID_ENV },
            { " 26", false, false, DDI_LIMIT_26,  true,  DDI_SWITCH_INVALID_ENV },
            { "260", false, false, DDI_LIMIT_26,  true,  DDI_SWITCH_INVALID_ENV },
         };
         for (size_t r = 0; r < sizeof rows / sizeof rows[0]; r++) {
            bool inv = false;
            DdiSwitchSource src = DDI_SWITCH_DEFAULT;
            const DdiLimit got = EvaluateDdiLimit(
               rows[r].env, rows[r].fixed_off, rows[r].dll_off, &inv, &src);
            CHECK(got == rows[r].want);
            CHECK(inv == rows[r].want_invalid);
            CHECK(src == rows[r].want_src);
         }
      }

      /* 日志名：开关行里写的原文。 */
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_111), "111") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_13), "13") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_20), "20") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_21), "21") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_22), "22") == 0);
      CHECK(strcmp(DdiLimitName(DDI_LIMIT_26), "26") == 0);

      /* 版本表：上限每档的条数与次序。前 7 项与起点的开列表逐项相同；
       * 之后按档追加一项。 */
      static const unsigned long long head[7] = {
         0x000a000100040000ull, 0x000a000600000000ull, 0x000a000900000000ull,
         0x000a000200010000ull, 0x000a000700000000ull, 0x000a000a00000000ull,
         0x000b000f00000000ull,
      };
      /* 1.3、2.0、2.1、2.2、2.6 的五项，按追加次序（[SDK: um/d3d10umddi.h:
       * 7796-7800、:7805-7860、]；Adapter.cpp 用 static_assert
       * 对齐）。 */
      static const unsigned long long tail_in_order[5] = {
         0x000b001000010000ull, 0x000b002000090000ull,
         0x000b002200020000ull, 0x000b002300050000ull,
         0x000b002700040000ull,
      };
      static const struct {
         DdiLimit limit;
         unsigned want_n;          /* 报出的条数 */
      } tiers[] = {
         { DDI_LIMIT_111, 7 },
         { DDI_LIMIT_13, 8 },
         { DDI_LIMIT_20, 9 },
         { DDI_LIMIT_21, 10 },
         { DDI_LIMIT_22, 11 },
         { DDI_LIMIT_26, 12 },
      };
      for (size_t t = 0; t < sizeof tiers / sizeof tiers[0]; t++) {
         unsigned long long got[14];
         const unsigned n = SupportedDDIVersions(
            true, true, tiers[t].limit, got);
         CHECK(n == tiers[t].want_n);
         for (unsigned i = 0; i < 7; i++)
            CHECK(got[i] == head[i]);
         for (unsigned i = 0; i + 7 < n; i++)
            CHECK(got[7 + i] == tail_in_order[i]);
      }

      /* 类型 152 的运行时询问判据（反汇编，见 vp-rt-index/design.md）：接口序号
       * 大于 7，或序号为 7（2.0）且构建号不小于 7。本驱动报的六档里 2.0 是构建 9，
       * 2.1 起序号都大于 7，所以 2.0 现为真、1.3 及以下为假。另传入一个构建号 6 与
       * 7 的 2.0，核边界。 */
      {
         static const struct {
            unsigned long long version;
            bool want;
         } rows[] = {
            { DDI_SUPPORTED_D3D11_1, false },
            { DDI_SUPPORTED_D3DWDDM1_3, false },
            { DDI_SUPPORTED_D3DWDDM2_0, true },
            { DDI_SUPPORTED_D3DWDDM2_1, true },
            { DDI_SUPPORTED_D3DWDDM2_2, true },
            { DDI_SUPPORTED_D3DWDDM2_6, true },
            { 0x000b002000060000ull, false },   /* 2.0 构建 6：差一 */
            { 0x000b002000070000ull, true },    /* 2.0 构建 7：恰好满足 */
         };

         CHECK(DdiVersionRank(DDI_SUPPORTED_D3D11_1) == 5);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM1_3) == 6);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM2_0) == 7);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM2_1) == 8);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM2_2) == 10);
         CHECK(DdiVersionRank(DDI_SUPPORTED_D3DWDDM2_6) == 15);
         CHECK(DdiVersionBuild(DDI_SUPPORTED_D3DWDDM2_0) == 9);

         for (size_t r = 0; r < sizeof rows / sizeof rows[0]; r++)
            CHECK(VpRtIndexFromAnyShaderQueried(rows[r].version) == rows[r].want);
      }

      /* 回退开关开着：只有 10.0 的三项，任何上限都不追加；D3D11.1 接口开关
       * 关着：只报 10.x 的六项，任何上限都不追加。 */
      {
         unsigned long long got[14];
         CHECK(SupportedDDIVersions(false, true, DDI_LIMIT_26, got) == 3);
         CHECK(got[0] == head[0] && got[1] == head[1] && got[2] == head[2]);
         CHECK(SupportedDDIVersions(true, false, DDI_LIMIT_26, got) == 6);
         for (unsigned i = 0; i < 6; i++)
            CHECK(got[i] == head[i]);
      }

      /* 缺省 26：不设时报 12 项，前 7 项与起点相同，尾项按 1.3～2.6 追加；
       * 显式 111 是关闭开关，报 7 项，与起点逐项相同。 */
      {
         unsigned long long a[14], b[14];
         bool inv_a = true, inv_b = true;
         const DdiLimit la = DdiLimitFromEnv(NULL, &inv_a);
         const DdiLimit lb = DdiLimitFromEnv("111", &inv_b);
         CHECK(la == DDI_LIMIT_26 && lb == DDI_LIMIT_111);
         CHECK(!inv_a && !inv_b);
         CHECK(SupportedDDIVersions(true, true, la, a) == 12);
         CHECK(SupportedDDIVersions(true, true, lb, b) == 7);
         for (unsigned i = 0; i < 7; i++)
            CHECK(b[i] == head[i]);
         for (unsigned i = 0; i < 12; i++)
            CHECK(a[i] == (i < 7 ? head[i] : tail_in_order[i - 7]));
      }
   }
}

void
test_resource_dimension_caps(void)
{
   /* D3D10DDIRESOURCE_TYPE 的 WDK 值 1～6 全覆盖；该枚举无 0 成员，7 超出
    * 最后一项 BUFFEREX。DeviceFuncsWddm.cpp 用 static_assert 与真实 WDK 值对齐。 */
   {
      static const struct {
         unsigned dimension;
         bool shader_resource;
         bool render_target;
         bool unordered_access;
      } cases[] = {
         { WDDM20_RESOURCE_DIMENSION_BUFFER, true, true, true },
         { WDDM20_RESOURCE_DIMENSION_TEXTURE1D, true, true, true },
         { WDDM20_RESOURCE_DIMENSION_TEXTURE2D, true, true, true },
         { WDDM20_RESOURCE_DIMENSION_TEXTURE3D, true, true, true },
         { WDDM20_RESOURCE_DIMENSION_TEXTURECUBE, true, true, false },
         { WDDM20_RESOURCE_DIMENSION_BUFFEREX, true, false, false },
         { WDDM20_RESOURCE_DIMENSION_UNSPECIFIED, false, false, false },
         { WDDM20_RESOURCE_DIMENSION_OUT_OF_RANGE, false, false, false },
      };
      for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
         CHECK(Wddm20ShaderResourceDimensionSupported(cases[i].dimension) ==
               cases[i].shader_resource);
         CHECK(Wddm20RenderTargetDimensionSupported(cases[i].dimension) ==
               cases[i].render_target);
         CHECK(Wddm20UnorderedAccessDimensionSupported(cases[i].dimension) ==
               cases[i].unordered_access);
      }
   }
}

void
test_shader_cache_caps(void)
{
   /* 36. 运行时着色器缓存（D11-OPT 工作流，文件头第二十七节）：类型 155 的
    *     运行时询问判据、接口档到版本的换算、应答的 DataSize 边界，以及会话
    *     切换的引用计数（空指针、重复设置、换掉与销毁）。 */
   {
      /* 36a. 询问判据：接口序号大于 9，或序号为 9 且构建号不小于 2。2.2 的
       *      构建号 0～5 逐个输入（构建号小于 5 时序号是 9，5 起是 10）；2.1
       *      及以下不询问；2.6 与表外版本按序号判。 */
      static const struct {
         unsigned long long version;
         bool queried;
      } ranks[] = {
         { DDI_SUPPORTED_D3D11_1, false },
         { DDI_SUPPORTED_D3DWDDM1_3, false },
         { DDI_SUPPORTED_D3DWDDM2_0, false },
         { DDI_SUPPORTED_D3DWDDM2_1, false },
         { 0x000b002300000000ull, false },   /* 2.2 构建 0：序号 9，构建号 < 2 */
         { 0x000b002300010000ull, false },   /* 2.2 构建 1 */
         { 0x000b002300020000ull, true },    /* 2.2 构建 2：序号 9，构建号 >= 2 */
         { 0x000b002300030000ull, true },
         { 0x000b002300040000ull, true },
         { DDI_SUPPORTED_D3DWDDM2_2, true }, /* 2.2 构建 5（本驱动报的）：序号 10 */
         { DDI_SUPPORTED_D3DWDDM2_6, true },
         { 0x000b002800000000ull, false },   /* 表外版本：序号 0，不询问 */
      };
      for (size_t i = 0; i < sizeof ranks / sizeof ranks[0]; ++i)
         CHECK(RuntimeShaderCacheQueried(ranks[i].version) == ranks[i].queried);

      /* 接口档到版本的换算：每一档的版本与 SupportedDDIVersions 的最后一项
       * 相同；类型 155 只在 2.2 与 2.6 两档询问。 */
      static const DdiLimit limits[] = {
         DDI_LIMIT_111, DDI_LIMIT_13, DDI_LIMIT_20, DDI_LIMIT_21,
         DDI_LIMIT_22, DDI_LIMIT_26,
      };
      for (size_t i = 0; i < sizeof limits / sizeof limits[0]; ++i) {
         unsigned long long versions[14];
         const unsigned n = SupportedDDIVersions(true, true, limits[i], versions);
         CHECK(n >= 1);
         CHECK(versions[n - 1] == DdiLimitVersion(limits[i]));
         CHECK(RuntimeShaderCacheQueried(DdiLimitVersion(limits[i])) ==
               (limits[i] >= DDI_LIMIT_22));
      }
      CHECK(DdiLimitVersion(DDI_LIMIT_111) == DDI_SUPPORTED_D3D11_1);
      CHECK(DdiLimitVersion(DDI_LIMIT_13) == DDI_SUPPORTED_D3DWDDM1_3);
      CHECK(DdiLimitVersion(DDI_LIMIT_20) == DDI_SUPPORTED_D3DWDDM2_0);
      CHECK(DdiLimitVersion(DDI_LIMIT_21) == DDI_SUPPORTED_D3DWDDM2_1);
      CHECK(DdiLimitVersion(DDI_LIMIT_22) == DDI_SUPPORTED_D3DWDDM2_2);
      CHECK(DdiLimitVersion(DDI_LIMIT_26) == DDI_SUPPORTED_D3DWDDM2_6);

      /* 36b. 类型 155 的应答：DataSize 为 0 与 3 时一个字都不写；4 写一个
       *      BOOL；8、12 按两个本地 DWORD 的上限截。询问时回 1，不询问时回 0。
       *      DataSize 4 是电脑上 `-swdll` 的 2.6 设备实测值（ddi-2-x/testing.md
       *      的 `GetCaps: Type=… DataSize=…` 行）。 */
      {
         static const unsigned sizes[] = { 0u, 3u, 4u, 8u, 12u };
         static const unsigned want_words[] = { 0u, 0u, 1u, 2u, 2u };
         for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
            unsigned words[WDDM20_CAPS_MAX_WORDS] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
            unsigned n = 0xFFFFFFFFu;

            CHECK(Wddm20CapsAnswer(CAPS_TYPE_SHADERCACHE, sizes[i], true, true,
                                   words, &n));
            CHECK(n == want_words[i]);
            if (n >= 1)
               CHECK(words[0] == WDDM22_RUNTIME_SHADER_CACHE);
            if (n >= 2)
               CHECK(words[1] == 0u);

            /* 运行时不询问（2.1 及以下）：回答 0。 */
            words[0] = 0xFFFFFFFFu;
            words[1] = 0xFFFFFFFFu;
            CHECK(Wddm20CapsAnswer(CAPS_TYPE_SHADERCACHE, sizes[i], false, true,
                                   words, &n));
            CHECK(n == want_words[i]);
            if (n >= 1)
               CHECK(words[0] == 0u);
         }
      }

      /* 36b2. 类型 152 按屏能力回答：几何着色器模拟开着（缺省）时 TRUE，RK_GS=0
       *       （屏只报 1 个视口、不报 vs_layer_viewport 与 tes_layer_viewport）时
       *       FALSE。字数与 DataSize 的关系两种情况相同；DataSize 4 是电脑上
       *       `-swdll` 的 2.6 设备实测值（同上）。这一位不影响其它类型的应答。 */
      {
         static const unsigned sizes[] = { 0u, 3u, 4u, 8u, 12u };
         static const unsigned want_words[] = { 0u, 0u, 1u, 2u, 2u };
         for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
            for (int on = 0; on <= 1; ++on) {
               unsigned words[WDDM20_CAPS_MAX_WORDS] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
               unsigned n = 0xFFFFFFFFu;

               CHECK(Wddm20CapsAnswer(CAPS_TYPE_D3D11_OPTIONS3, sizes[i], true,
                                      on != 0, words, &n));
               CHECK(n == want_words[i]);
               if (n >= 1)
                  CHECK(words[0] == (on ? WDDM20_VP_RT_INDEX_FROM_ANY_SHADER : 0u));
               if (n >= 2)
                  CHECK(words[1] == 0u);
            }
         }
         /* 关掉时其余类型的回答不变：153 仍写 40，145 仍是 UMA、155 仍请求缓存 */
         unsigned words[WDDM20_CAPS_MAX_WORDS] = { 0u, 0u };
         unsigned n = 0u;
         CHECK(Wddm20CapsAnswer(CAPS_TYPE_GPUVA_CAPS, 4u, true, false, words, &n));
         CHECK(n == 1u && words[0] == WDDM20_GPUVA_BITS_PER_RESOURCE);
         CHECK(Wddm20CapsAnswer(CAPS_TYPE_MEMORY_ARCHITECTURE, 8u, true, false,
                                words, &n));
         CHECK(n == 2u && words[0] == WDDM20_MEMORY_UMA &&
               words[1] == WDDM20_MEMORY_CACHE_COHERENT);
         CHECK(Wddm20CapsAnswer(CAPS_TYPE_SHADERCACHE, 4u, true, false, words, &n));
         CHECK(n == 1u && words[0] == WDDM22_RUNTIME_SHADER_CACHE);
      }

      /* 36c. 会话切换的引用计数：设为当前会话时 AddRef，换掉时 Release；
       *      同一个会话重复设置不再加引用；清空与销毁各放一次；回调为空时
       *      只改记录、不调用。句柄只要地址不同，内容不重要。 */
      {
         SessionCallbackCount count = { 0, 0, NULL, NULL };
         ShaderCacheCallbacks callbacks = { CountAddRef, CountRelease, &count };
         ShaderCacheCallbacks none = { NULL, NULL, NULL };
         ShaderCacheState state = { NULL };
         int session_a, session_b;

         /* 空回调：只改记录，不调用、不崩溃。 */
         ShaderCacheSetCurrent(&state, &session_a, &none);
         CHECK(state.current == &session_a);
         ShaderCacheSetCurrent(&state, NULL, &none);
         CHECK(state.current == NULL);

         /* 设为当前会话：AddRef 一次。 */
         ShaderCacheSetCurrent(&state, &session_a, &callbacks);
         CHECK(state.current == &session_a);
         CHECK(count.addrefs == 1 && count.releases == 0);
         CHECK(count.last_addref == &session_a);

         /* 重复设置同一个会话：不再加引用。 */
         ShaderCacheSetCurrent(&state, &session_a, &callbacks);
         CHECK(state.current == &session_a);
         CHECK(count.addrefs == 1 && count.releases == 0);

         /* 换一个会话：旧会话 Release，新会话 AddRef。 */
         ShaderCacheSetCurrent(&state, &session_b, &callbacks);
         CHECK(state.current == &session_b);
         CHECK(count.addrefs == 2 && count.releases == 1);
         CHECK(count.last_release == &session_a &&
               count.last_addref == &session_b);

         /* 清空：Release 当前会话。 */
         ShaderCacheSetCurrent(&state, NULL, &callbacks);
         CHECK(state.current == NULL);
         CHECK(count.addrefs == 2 && count.releases == 2);
         CHECK(count.last_release == &session_b);

         /* 已经是空：不再 Release。 */
         ShaderCacheSetCurrent(&state, NULL, &callbacks);
         CHECK(count.addrefs == 2 && count.releases == 2);

         /* 销毁一个不是当前会话的会话：不 Release。 */
         ShaderCacheSetCurrent(&state, &session_a, &callbacks);
         CHECK(count.addrefs == 3 && count.releases == 2);
         ShaderCacheForgetSession(&state, &session_b, &callbacks);
         CHECK(state.current == &session_a);
         CHECK(count.addrefs == 3 && count.releases == 2);

         /* 销毁当前会话：Release 并清空。 */
         ShaderCacheForgetSession(&state, &session_a, &callbacks);
         CHECK(state.current == NULL);
         CHECK(count.addrefs == 3 && count.releases == 3);
         CHECK(count.last_release == &session_a);

         /* 销毁已经清空的会话：不再 Release。 */
         ShaderCacheForgetSession(&state, &session_a, &callbacks);
         CHECK(count.addrefs == 3 && count.releases == 3);

         /* 空指针：会话句柄为 NULL 时按"没有会话"处理，不调回调。 */
         ShaderCacheSetCurrent(&state, NULL, &callbacks);
         CHECK(state.current == NULL);
         CHECK(count.addrefs == 3 && count.releases == 3);
      }
   }
}

void
test_fl_level_cap_switches(void)
{
   /* 37. 缺省改档的两个关闭开关（文件头第二十八节）：退到 10_1 的三处、退到
    *     11_0 的三处、两个开关的先后，以及上限接到 3DPIPELINESUPPORT 的值。
    *     环境变量只认恰好 "0"（同 EnvFlagIsZero）；同一开关内 env → 固定路径
    *     → DLL 同目录；两个开关同时在场时取更低的一档（10_1 的那一处赢）。
    *     新开关尚未上板，dwm 的实际输入是环境变量改不了（NULL）、两处文件都不
    *     存在，按缺省 11_1 起算。 */
   {
      /* 缺省：两处文件都不存在、两个环境变量都不设 */
      FlLevelSwitchInputs in = { NULL, false, false, NULL, false, false };
      FlLevelCap cap = FlLevelCapFor(in);
      CHECK(cap.highest == 3u && cap.source == FL_CAP_SOURCE_DEFAULT);

      /* 退到 10_1：三处各自单独在场，来源与档值逐个核 */
      in = FlLevelSwitchInputs{ "0", false, false, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_ENV_FL11);
      in = FlLevelSwitchInputs{ NULL, true, false, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_FIXED_FL11);
      in = FlLevelSwitchInputs{ NULL, false, true, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_DLL_FL11);

      /* 退到 11_0：三处各自单独在场 */
      in = FlLevelSwitchInputs{ NULL, false, false, "0", false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_ENV_FL111);
      in = FlLevelSwitchInputs{ NULL, false, false, NULL, true, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_FIXED_FL111);
      in = FlLevelSwitchInputs{ NULL, false, false, NULL, false, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_DLL_FL111);

      /* 同一开关内的次序：env 先于两处文件，固定路径先于 DLL 同目录 */
      in = FlLevelSwitchInputs{ "0", true, true, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_ENV_FL11);
      in = FlLevelSwitchInputs{ NULL, true, true, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_FIXED_FL11);
      in = FlLevelSwitchInputs{ NULL, false, false, "0", true, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_ENV_FL111);
      in = FlLevelSwitchInputs{ NULL, false, false, NULL, true, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_FIXED_FL111);

      /* 两个开关同时在场：取更低的一档，来源是起作用的那一处。退到 10_1 的
       * 一档先判，所以两个环境变量都是 "0" 时报 env RK_UMD_FL11；10_1 的
       * DLL 文件配 11_0 的环境变量同样报 10_1 的那一处 */
      in = FlLevelSwitchInputs{ "0", false, false, "0", false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_ENV_FL11);
      in = FlLevelSwitchInputs{ NULL, false, true, NULL, false, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_DLL_FL11);
      in = FlLevelSwitchInputs{ NULL, true, false, "0", true, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_FIXED_FL11);

      /* 环境变量的取值：只有恰好 "0" 才算关。空串、前后空格、"00"、true、
       * "110"、"1" 都按不设（RK_UMD_FL11=1 是测试开关，不是关闭开关）。 */
      static const char *const not_zero[] = {
         NULL, "", "1", " 0", "0 ", "00", "true", "110", "0x0",
      };
      for (unsigned i = 0; i < sizeof not_zero / sizeof not_zero[0]; ++i) {
         in = FlLevelSwitchInputs{ not_zero[i], false, false, NULL, false, false };
         cap = FlLevelCapFor(in);
         CHECK(cap.highest == 3u && cap.source == FL_CAP_SOURCE_DEFAULT);
         in = FlLevelSwitchInputs{ NULL, false, false, not_zero[i], false, false };
         cap = FlLevelCapFor(in);
         CHECK(cap.highest == 3u && cap.source == FL_CAP_SOURCE_DEFAULT);
      }
      /* 不认识的环境变量取值不挡住两处文件 */
      in = FlLevelSwitchInputs{ "1", false, true, NULL, false, false };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 1u && cap.source == FL_CAP_SOURCE_DLL_FL11);
      in = FlLevelSwitchInputs{ NULL, false, false, "1", false, true };
      cap = FlLevelCapFor(in);
      CHECK(cap.highest == 2u && cap.source == FL_CAP_SOURCE_DLL_FL111);

      /* 来源串：日志用英文，逐值核 */
      static const struct {
         FlLevelCapSource source;
         const char *name;
      } names[] = {
         { FL_CAP_SOURCE_DEFAULT, "default" },
         { FL_CAP_SOURCE_ENV_FL11, "env RK_UMD_FL11=0" },
         { FL_CAP_SOURCE_ADAPTER_FL11, "adapter key RK_UMD_FL11=1" },
         { FL_CAP_SOURCE_FIXED_FL11, "file C:\\rock5t\\rk_umd_fl11_off.txt" },
         { FL_CAP_SOURCE_DLL_FL11,
           "file <DLL directory>\\rk_umd_fl11_off.txt" },
         { FL_CAP_SOURCE_ENV_FL111, "env RK_UMD_FL111=0" },
         { FL_CAP_SOURCE_ADAPTER_FL111, "adapter key RK_UMD_FL111=1" },
         { FL_CAP_SOURCE_FIXED_FL111, "file C:\\rock5t\\rk_umd_fl111_off.txt" },
         { FL_CAP_SOURCE_DLL_FL111,
           "file <DLL directory>\\rk_umd_fl111_off.txt" },
      };
      for (unsigned i = 0; i < sizeof names / sizeof names[0]; ++i) {
         CHECK(names[i].source == (FlLevelCapSource)i);
         CHECK(strcmp(FlLevelCapSourceName(names[i].source), names[i].name) == 0);
      }
      CHECK(strcmp(FlLevelCapSourceName((FlLevelCapSource)9u), "?") == 0);

      /* 上限接到 130 类的报告值：最高档为 10_1 时报 10_0 与 10_1 两位（0x3）、
       * 11_0 加 1 << 2、11_1 再加 1 << 3 */
      CHECK(PipelineSupportCaps(true, FlLevelCapFor(FlLevelSwitchInputs{
         "0", false, false, NULL, false, false }).highest) == 0x3u);
      CHECK(PipelineSupportCaps(true, FlLevelCapFor(FlLevelSwitchInputs{
         NULL, false, false, "0", false, false }).highest) == 0x7u);
      CHECK(PipelineSupportCaps(true, FlLevelCapFor(FlLevelSwitchInputs{
         NULL, false, false, NULL, false, false }).highest) == 0xFu);
   }
}

void
test_tiled_resource_limits(void)
{
   /* 42. 平铺池与平铺资源的参数限制（D11-OPT-TILE，UmdPolicy.h 的
    *    TiledResourceVerdictFor / TilePoolVerdictFor）。逐位传入 MiscFlags 与
    *    BindFlags，再原样传入开发板 dwm 的建资源组合（MiscFlags=0x0、BindFlags=0xa8）
    *    加 TILED 位。 */
   {
      /* 允许的基本组合：二维纹理、DEFAULT、TILED、SRV、1 个采样、无初始数据 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURECUBE, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED | DDI_MISC_TEXTURECUBE,
                                    DDI_BIND_RENDER_TARGET, 4,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED | DDI_MISC_BUFFER_STRUCTURED,
                                    DDI_BIND_UNORDERED_ACCESS, 1,
                                    false) == TILED_CREATE_OK);

      /* 维度：一维、三维拒绝；表外维度拒绝 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE1D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_DIMENSION);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE3D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_DIMENSION);
      CHECK(TiledResourceVerdictFor(0, DDI_USAGE_DEFAULT, DDI_MISC_TILED,
                                    DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_DIMENSION);

      /* 用法：只有 DEFAULT */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_IMMUTABLE,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_USAGE);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DYNAMIC,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_USAGE);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_STAGING,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_REJECT_USAGE);

      /* 杂项位逐个：规格 5.9.2.3 允许的七个位（含 TILED 本身）都能加 */
      {
         const unsigned allowed[] = {
            DDI_MISC_AUTO_GEN_MIP_MAP, DDI_MISC_TEXTURECUBE,
            DDI_MISC_DRAWINDIRECT_ARGS, DDI_MISC_BUFFER_ALLOW_RAW_VIEWS,
            DDI_MISC_BUFFER_STRUCTURED, DDI_MISC_RESOURCE_CLAMP,
            DDI_MISC_TILED,
         };
         for (unsigned i = 0; i < sizeof allowed / sizeof allowed[0]; ++i) {
            CHECK(TiledResourceVerdictFor(
                     DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                     DDI_MISC_TILED | allowed[i],
                     DDI_BIND_SHADER_RESOURCE, 1,
                     false) == TILED_CREATE_OK);
         }
         /* 全部允许位一起加 */
         unsigned all = 0;
         for (unsigned i = 0; i < sizeof allowed / sizeof allowed[0]; ++i)
            all |= allowed[i];
         CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D,
                                       DDI_USAGE_DEFAULT, all,
                                       DDI_BIND_SHADER_RESOURCE | DDI_BIND_RENDER_TARGET |
                                          DDI_BIND_DEPTH_STENCIL |
                                          DDI_BIND_UNORDERED_ACCESS,
                                       1, false) == TILED_CREATE_OK);
      }

      /* 杂项位逐个：不允许的位。0x2 SHARED、0x8 DISCARD_ON_PRESENT、0x100
       * SHARED_KEYEDMUTEX、0x200 GDI_COMPATIBLE、0x400 REMOTE、0x800
       * RESTRICTED_CONTENT、0x1000 RESTRICT_SHARED_RESOURCE_DRIVER、0x2000
       * CROSS_ADAPTER、0x8000 TILE_POOL、0x10000 HW_PROTECTED、0x20000
       * DISPLAYABLE_SURFACE、0x40000 CONTAINS_HW_PROTECTED、0x80000
       * NO_SHADER_ACCESS、0x1000000 PHYSICALLY_CONTIGUOUS。 */
      {
         const unsigned forbidden[] = {
            0x00000002u, 0x00000008u, 0x00000100u, 0x00000200u, 0x00000400u,
            0x00000800u, 0x00001000u, 0x00002000u, 0x00008000u, 0x00010000u,
            0x00020000u, 0x00040000u, 0x00080000u, 0x01000000u,
         };
         for (unsigned i = 0; i < sizeof forbidden / sizeof forbidden[0]; ++i) {
            CHECK(TiledResourceVerdictFor(
                     DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                     DDI_MISC_TILED | forbidden[i],
                     DDI_BIND_SHADER_RESOURCE, 1,
                     false) == TILED_CREATE_REJECT_MISC);
         }
         /* 缺 TILED 位、只有别的位 */
         CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                       0, DDI_BIND_SHADER_RESOURCE, 1,
                                       false) == TILED_CREATE_REJECT_MISC);
         CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                       DDI_MISC_TEXTURECUBE,
                                       DDI_BIND_SHADER_RESOURCE, 1,
                                       false) == TILED_CREATE_REJECT_MISC);
      }

      /* 绑定位逐个：SRV、RTV、DSV、UAV 允许 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_DEPTH_STENCIL, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_UNORDERED_ACCESS, 1,
                                    false) == TILED_CREATE_OK);
      /* 顶点、索引、常量、流输出、PRESENT、解码、视频编码、捕获逐个拒绝 */
      {
         const unsigned forbidden[] = {
            0x00000001u, 0x00000002u, 0x00000004u, 0x00000010u, 0x00000080u,
            0x00000200u, 0x00000400u, 0x00000800u,
         };
         for (unsigned i = 0; i < sizeof forbidden / sizeof forbidden[0]; ++i) {
            CHECK(TiledResourceVerdictFor(
                     DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT, DDI_MISC_TILED,
                     DDI_BIND_SHADER_RESOURCE | forbidden[i], 1,
                     false) == TILED_CREATE_REJECT_BIND);
         }
      }

      /* 采样数：只有 1 与 4 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 1,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 4,
                                    false) == TILED_CREATE_OK);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 0,
                                    false) == TILED_CREATE_REJECT_SAMPLES);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 2,
                                    false) == TILED_CREATE_REJECT_SAMPLES);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 8,
                                    false) == TILED_CREATE_REJECT_SAMPLES);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_RENDER_TARGET, 3,
                                    false) == TILED_CREATE_REJECT_SAMPLES);

      /* 初始数据：平铺资源建时没有存储，不能带 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, DDI_BIND_SHADER_RESOURCE, 1,
                                    true) == TILED_CREATE_REJECT_INITIAL_DATA);

      /* 判定次序：一个请求命中几条时写排在前面的原因 */
      CHECK(TiledResourceVerdictFor(0, DDI_USAGE_STAGING, 0, 0, 2,
                                    true) == TILED_CREATE_REJECT_DIMENSION);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_STAGING,
                                    0, 0, 2,
                                    true) == TILED_CREATE_REJECT_USAGE);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    0, 0, 2,
                                    true) == TILED_CREATE_REJECT_MISC);
   }
}

void
test_tiled_pool_and_pipeline(void)
{
   {
      /* 开发板 dwm 的实际建资源组合：MiscFlags=0x0、BindFlags=0xa8（共享交换链
       * 后备缓冲）。原样输入时缺 TILED 位判 REJECT_MISC；加 TILED 位后 0xa8
       * 里的 PRESENT（0x80）不在平铺允许集里，判 REJECT_BIND。 */
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    0x0u, 0xa8u, 1,
                                    false) == TILED_CREATE_REJECT_MISC);
      CHECK(TiledResourceVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                                    DDI_MISC_TILED, 0xa8u, 1,
                                    false) == TILED_CREATE_REJECT_BIND);
      /* 同一份 DDI 请求不带 TILED / TILE_POOL 位时不是平铺资源（Resource.cpp
       * 的分流判据）。 */
      CHECK((0x0u & (DDI_MISC_TILED | DDI_MISC_TILE_POOL)) == 0);

      /* 管线等级门槛：10_0 / 10_1 拒绝；11_0、11_1 与 12_x 收下；9_x 的枚举
       * 值比 11_x 大，逐值判断不比较大小。 */
      CHECK(!TiledResourcePipelineSupported(0));
      CHECK(!TiledResourcePipelineSupported(1));
      CHECK(TiledResourcePipelineSupported(2));
      CHECK(TiledResourcePipelineSupported(3));
      CHECK(!TiledResourcePipelineSupported(4));
      CHECK(!TiledResourcePipelineSupported(5));
      CHECK(!TiledResourcePipelineSupported(6));
      CHECK(TiledResourcePipelineSupported(7));
      CHECK(TiledResourcePipelineSupported(8));
      CHECK(!TiledResourcePipelineSupported(9));
      CHECK(!TiledResourcePipelineSupported(0xffu));

      /* 多重采样查询的 Flags：0 是普通查询，只有 TILED_RESOURCE 位（0x1）
       * 是平铺查询，其余取值都按未定义拒绝。 */
      CHECK(MultisampleFlagsVerdictFor(0) == MSAA_FLAGS_PLAIN);
      CHECK(MultisampleFlagsVerdictFor(DDI_MSAA_FLAGS_TILED) == MSAA_FLAGS_TILED);
      CHECK(MultisampleFlagsVerdictFor(0x2u) == MSAA_FLAGS_REJECT_UNDEFINED);
      CHECK(MultisampleFlagsVerdictFor(0x3u) == MSAA_FLAGS_REJECT_UNDEFINED);
      CHECK(MultisampleFlagsVerdictFor(0x4u) == MSAA_FLAGS_REJECT_UNDEFINED);
      CHECK(MultisampleFlagsVerdictFor(0x80000000u) ==
            MSAA_FLAGS_REJECT_UNDEFINED);

      /* 平铺池：缓冲、DEFAULT、TILE_POOL 位、无绑定、64 KiB 的整数倍 */
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 0) == TILE_POOL_OK);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 65536) == TILE_POOL_OK);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 1024u * 1024u) == TILE_POOL_OK);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 65535) == TILE_POOL_REJECT_SIZE);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 65537) == TILE_POOL_REJECT_SIZE);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_TEXTURE2D, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, 0, 65536) ==
               TILE_POOL_REJECT_DIMENSION);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DYNAMIC,
                               DDI_MISC_TILE_POOL, 0, 65536) ==
               TILE_POOL_REJECT_USAGE);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT, 0, 0,
                               65536) == TILE_POOL_REJECT_MISC);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | DDI_MISC_TILED, 0,
                               65536) == TILE_POOL_REJECT_MISC);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | 0x2000u, 0,
                               65536) == TILE_POOL_REJECT_MISC);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | DDI_MISC_SHARED, 0,
                               65536) == TILE_POOL_REJECT_SHARED);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | DDI_MISC_SHARED_KEYEDMUTEX, 0,
                               65536) == TILE_POOL_REJECT_SHARED);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL | 0x800u, 0,
                               65536) == TILE_POOL_REJECT_MISC);
      CHECK(TilePoolVerdictFor(DDI_DIMENSION_BUFFER, DDI_USAGE_DEFAULT,
                               DDI_MISC_TILE_POOL, DDI_BIND_SHADER_RESOURCE,
                               65536) == TILE_POOL_REJECT_BIND);

      /* 平铺池调整大小：0 与 64 KiB 的整数倍合法；非整数倍与超过
       * 4 GiB - 1 拒绝。 */
      CHECK(TilePoolResizeVerdictFor(0) == TILE_POOL_RESIZE_OK);
      CHECK(TilePoolResizeVerdictFor(65536) == TILE_POOL_RESIZE_OK);
      CHECK(TilePoolResizeVerdictFor(0xffff0000u) == TILE_POOL_RESIZE_OK);
      CHECK(TilePoolResizeVerdictFor(65535) ==
            TILE_POOL_RESIZE_REJECT_ALIGNMENT);
      CHECK(TilePoolResizeVerdictFor(65537) ==
            TILE_POOL_RESIZE_REJECT_ALIGNMENT);
      CHECK(TilePoolResizeVerdictFor(0x100000000ull) ==
            TILE_POOL_RESIZE_REJECT_RANGE);
      CHECK(TilePoolResizeVerdictFor(0x100000000ull + 65536) ==
            TILE_POOL_RESIZE_REJECT_RANGE);
   }
}

void
test_tiled_tier1_caps(void)
{
   /* 43. 平铺资源 Tier 1 的上报（D11-OPT-TILE）：类型 136 的应答、DataSize
    *    边界、FORMAT_SUPPORT_TILED 的格式判据。真实输入用开发板实测的 GPU 号
    *    0xa8670005（架构 10）与纹理特性 0xc1ffff9e（TileLayout_test.cpp 同源）。 */
   {
      unsigned words[D3D11_CAPS_MAX_WORDS];
      unsigned nwords;

      /* 43a. 类型 136：最终最高档不低于 11_0（第三个参数，调用点与 129 同一
       *      判定）且不是软件屏时报 Tier 1（0x1）；软件屏、最终最高档在 10_x、
       *      接口开关关都不报。
       *      运行时把回答 & 1 映射到 ClearViewAlsoSupportsDepthOnlyFormats，
       *      & 6 映射到 MinMaxFiltering：Tier 1 回答 0x1 时前者为 1、后者为 0。 */
      CHECK(CAPS_TILED_RESOURCES_TIER_1 == 0x1u);
      CHECK((CAPS_TILED_RESOURCES_TIER_1 & 1u) != 0u);
      CHECK((CAPS_TILED_RESOURCES_TIER_1 & 6u) == 0u);

      CHECK(D3D11CapsAnswer(CAPS_TYPE_D3D11_OPTIONS1, true, true, words,
                            &nwords, false));
      CHECK(nwords == 1u && words[0] == CAPS_TILED_RESOURCES_TIER_1);

      /* 软件屏：回 0。 */
      CHECK(D3D11CapsAnswer(CAPS_TYPE_D3D11_OPTIONS1, true, true, words,
                            &nwords, true));
      CHECK(nwords == 1u && words[0] == 0u);

      /* FL 11_0 以下：回 0。 */
      CHECK(D3D11CapsAnswer(CAPS_TYPE_D3D11_OPTIONS1, true, false, words,
                            &nwords, false));
      CHECK(nwords == 1u && words[0] == 0u);

      /* 接口开关关：不答，调用点保持 memset 的 0。 */
      CHECK(!D3D11CapsAnswer(CAPS_TYPE_D3D11_OPTIONS1, false, true, words,
                             &nwords, false));

      /* 类型 137 不变：MARKER_TYPE_NONE。 */
      CHECK(D3D11CapsAnswer(CAPS_TYPE_MARKER, true, true, words, &nwords, false));
      CHECK(nwords == 1u && words[0] == 0u);

      /* 43b. DataSize 比结构小：类型 136 的应答是一个 32 位字，DataSize 0～3
       *      不写，4 起写入。GetCaps 的拷贝条件由 CapsAnswerFitsDataSize 判。 */
      CHECK(!CapsAnswerFitsDataSize(0u, 1u));
      CHECK(!CapsAnswerFitsDataSize(1u, 1u));
      CHECK(!CapsAnswerFitsDataSize(3u, 1u));
      CHECK(CapsAnswerFitsDataSize(4u, 1u));
      CHECK(CapsAnswerFitsDataSize(8u, 1u));
      CHECK(!CapsAnswerFitsDataSize(4u, 2u));
      CHECK(CapsAnswerFitsDataSize(8u, 2u));

      /* 43c. 能力类型 128～158 与 200 逐个输入：136 由 D3D11CapsAnswer 答，
       *      其余按原分工；表外类型两边都不答，调用点保持清零的缓冲区。 */
      for (unsigned t = 128u; t <= 158u; ++t) {
         unsigned w11[D3D11_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
         unsigned n11 = 7u;
         const bool a11 = D3D11CapsAnswer(t, true, true, w11, &n11, false);
         const bool want11 = t == 128u || t == 129u || t == 131u ||
                             t == 132u || t == 134u || t == 136u ||
                             t == 137u;
         CHECK(a11 == want11);
         if (t == 136u)
            CHECK(n11 == 1u && w11[0] == CAPS_TILED_RESOURCES_TIER_1);
      }
      {
         unsigned w11[D3D11_CAPS_MAX_WORDS] = {0xdeadbeefu, 0xfeedfaceu};
         unsigned n11 = 7u;
         CHECK(!D3D11CapsAnswer(200u, true, true, w11, &n11, false));
         CHECK(n11 == 0u && w11[0] == 0xdeadbeefu && w11[1] == 0xfeedfaceu);
      }

      /* 43d. FORMAT_SUPPORT_TILED 的格式判据：每种位宽与采样数、非法组合。
       *      真实输入：开发板 Mali-G610 的 GPU 号 0xa8670005（架构 10）与纹理
       *      特性 0xc1ffff9e；BC1、BC7 在开发板存在。 */
      {
         const uint32_t board_gpu_id = 0xa8670005u;
         const uint32_t board_tex_features = 0xc1ffff9eu;
         const uint32_t board_arch = 10u;   /* pan_arch(0xa8670005) */
         CHECK(board_gpu_id == 0xa8670005u);
         CHECK(board_arch == 10u);
         static const struct {
            uint32_t dxgi;
            uint32_t samples;
            bool want;
         } cases[] = {
            /* 8 位：1 个采样可用；4 个采样一个资源块占 128 KiB，不报。 */
            { 61u, 1u, true },    /* R8_UNORM */
            { 61u, 4u, false },
            /* 16 位：1 与 4 个采样都可用。 */
            { 49u, 1u, true },    /* R8G8_UNORM */
            { 49u, 4u, true },
            /* 32 位：1 与 4 个采样都可用。 */
            { 28u, 1u, true },    /* R8G8B8A8_UNORM */
            { 28u, 4u, true },
            { 41u, 1u, true },    /* R32_FLOAT */
            { 41u, 4u, true },
            /* 64 位：1 与 4 个采样都可用。 */
            { 10u, 1u, true },    /* R16G16B16A16_FLOAT */
            { 10u, 4u, true },
            /* 128 位：1 个采样可用；4 个采样不支持。 */
            { 2u, 1u, true },     /* R32G32B32A32_FLOAT */
            { 2u, 4u, false },
            /* BC1：1 个采样可用；BC 没有多重采样版本。 */
            { 71u, 1u, true },    /* BC1_UNORM */
            { 71u, 4u, false },
            /* BC7：同上。 */
            { 98u, 1u, true },    /* BC7_UNORM */
            { 98u, 4u, false },
            /* 96 位、含模板、视频、R1、表外：都不报。 */
            { 6u, 1u, false },    /* R32G32B32_FLOAT（96 位） */
            { 19u, 1u, false },   /* R32G8X24_TYPELESS（含模板族） */
            { 44u, 1u, false },   /* R24G8_TYPELESS（含模板族） */
            { 103u, 1u, false },  /* NV12（视频） */
            { 66u, 1u, false },   /* R1_UNORM */
            { 115u, 1u, true },   /* B4G4R4A4_UNORM（16 位） */
            /* 采样数 0、2、3、8 不是 Tier 1 的组合。 */
            { 28u, 0u, false },
            { 28u, 2u, false },
            { 28u, 3u, false },
            { 28u, 8u, false },
         };
         for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
            const d3d10umd_tile::FormatDesc desc =
               d3d10umd_tile::TileFormatForDxgi(cases[i].dxgi);
            const bool present =
               d3d10umd_tile::TiledFormatPresentOnGpu(
                  board_arch, board_tex_features, desc.format);
            CHECK(TiledFormatSupportBit(desc, cases[i].samples, present) ==
                  cases[i].want);
         }

         /* 屏不支持时一律不报。 */
         const d3d10umd_tile::FormatDesc rgba8 =
            d3d10umd_tile::TileFormatForDxgi(28u);
         CHECK(!TiledFormatSupportBit(rgba8, 1u, false));
         CHECK(!TiledFormatSupportBit(rgba8, 4u, false));

         /* 一维、三维纹理不是 Tier 1 的资源类型（TileShapeFor 拒绝），
          * 格式位只对二维纹理（含数组、立方）与缓冲有意义。 */
         d3d10umd_tile::TileShape shape;
         CHECK(d3d10umd_tile::TileShapeFor(d3d10umd_tile::RESOURCE_TEXTURE_1D,
                                           rgba8, 1u, &shape) ==
               d3d10umd_tile::TILE_SHAPE_REJECT_DIMENSION);
         CHECK(d3d10umd_tile::TileShapeFor(d3d10umd_tile::RESOURCE_TEXTURE_3D,
                                           rgba8, 1u, &shape) ==
               d3d10umd_tile::TILE_SHAPE_REJECT_DIMENSION);
      }
   }
}

void
test_video_format_caps_and_format_names(void)
{
   /* 49. YUY2 与 NV12 的视频格式能力位与 DXGI_FORMAT 名称表。
    *     依据：um/d3d10umddi.h 的 D3D11_1DDI_FORMAT_SUPPORT_DECODER_OUTPUT（0x20）、
    *     D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT（0x40）、
    *     D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT（0x80），以及 um/d3d11.h 的
    *     D3D11_FORMAT_SUPPORT_* 对应位。功能等级 10_1 及以上设备（开发板实测 fl101=1）
    *     在 Device.cpp 的 CheckFormatSupportCaps 中对四种视频格式统一调用
    *     VideoFormat.h 的 vfmtCheckFormatSupportForDeviceWithYuy2：
    *       - 开发板实测（视频设备可用、VDPU381=1、RKJPEGD=0，报告 VP9 两个解码 profile、
    *         无接受 YUY2 的解码 profile，fmt=107 与 fmt=103）：YUY2 返回 0xC0
    *         （VP_OUTPUT | VP_INPUT），NV12 保持 0xE0（DECODER_OUTPUT | VP_OUTPUT | VP_INPUT）；
    *       - 视频设备同时报告 MJPEG/JPEG 4:2:2 解码 profile 时：YUY2 返回 0xE0；
    *       - 未报告任何解码 profile 时：NV12 与 YUY2 均返回 0xC0，P010 与 AYUV 保持 0x80。
    *     格式名：Format.cpp 的 FormatToName 直接调用 UmdPolicy.h 的 DxgiFormatName，
    *     覆盖 shared/dxgiformat.h 的视频格式枚举与未定义取值（UNKNOWN 0、FORCE_UINT
    *     0xFFFFFFFF、缺口值）。 */
   {
      /* 开发板实测输入：fmt=107（DXGI_FORMAT_YUY2）、fmt=103（DXGI_FORMAT_NV12），
       * 视频设备可用且报告解码 profile（decode_profile_reported=1），RKJPEGD=0 时
       * yuy2_profile_reported=0。 */
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(107u, 1, 0) == 0xC0u);
      CHECK((vfmtCheckFormatSupportForDeviceWithYuy2(107u, 1, 0) &
             (VID_FMT_SUPPORT_VP_OUTPUT | VID_FMT_SUPPORT_VP_INPUT)) ==
            (0x40u | 0x80u));
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(107u, 1, 1) == 0xE0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(107u, 0, 0) == 0xC0u);

      /* NV12（103）保持 0xE0（未报告解码 profile 时 0xC0），P010（104）与 AYUV（100）不变 */
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(103u, 1, 0) == 0xE0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(103u, 1, 1) == 0xE0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(103u, 0, 0) == 0xC0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(104u, 1, 0) == 0xA0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(104u, 0, 0) == 0x80u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(100u, 1, 1) == 0x80u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(0u, 1, 1) == 0u);
      CHECK(vfmtCheckFormatSupportForDeviceWithYuy2(0xffffffffu, 1, 1) == 0u);

      /* 11.x 设备、叠加开关开时，CheckFormatSupportCaps 的视频分支在返回前或上
       * MpoPresent.h 的 OverlayFormatSupportBit（D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY
       * 0x8000 [SDK: um/d3d10umddi.h]）：NV12、YUY2 带这一位，P010、AYUV 不带。
       * 开发板实测输入同上（NV12 0xE0、YUY2 0xC0）。 */
      {
         namespace mpo = d3d10umd_mpo;
         struct VideoCase {
            unsigned fmt;
            int decode_reported, yuy2_reported;
            unsigned on11;   /* 11.x 设备、开关开 */
         };
         static const VideoCase cases[] = {
            { 103u, 1, 0, 0x80E0u },   /* NV12，开发板实测输入 0xE0 */
            { 103u, 1, 1, 0x80E0u },
            { 103u, 0, 0, 0x80C0u },
            { 107u, 1, 0, 0x80C0u },   /* YUY2，开发板实测输入 0xC0 */
            { 107u, 1, 1, 0x80E0u },
            { 107u, 0, 0, 0x80C0u },
            { 104u, 1, 0, 0xA0u },     /* P010 不变 */
            { 104u, 0, 0, 0x80u },
            { 100u, 1, 1, 0x80u },     /* AYUV 不变 */
         };
         for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            const VideoCase &c = cases[i];
            const unsigned video =
               vfmtCheckFormatSupportForDeviceWithYuy2(c.fmt, c.decode_reported, c.yuy2_reported);
            CHECK((video | mpo::OverlayFormatSupportBit(true, true, c.fmt)) == c.on11);
            /* 10.x 设备或开关关：与没有这一位时逐位相同 */
            CHECK((video | mpo::OverlayFormatSupportBit(false, true, c.fmt)) == video);
            CHECK((video | mpo::OverlayFormatSupportBit(true, false, c.fmt)) == video);
            CHECK((video | mpo::OverlayFormatSupportBit(false, false, c.fmt)) == video);
         }
         /* 视频能力位与叠加位互不重叠：或上之后视频三位原样保留 */
         CHECK((mpo::FORMAT_SUPPORT_MULTIPLANE_OVERLAY &
                (VID_FMT_SUPPORT_DECODER_OUTPUT | VID_FMT_SUPPORT_VP_OUTPUT |
                 VID_FMT_SUPPORT_VP_INPUT)) == 0u);
      }

      /* DXGI_FORMAT 名称表（FormatToName 共用实现 DxgiFormatName） */
      CHECK(strcmp(DxgiFormatName(103u), "DXGI_FORMAT_NV12") == 0);
      CHECK(strcmp(DxgiFormatName(107u), "DXGI_FORMAT_YUY2") == 0);
      CHECK(strcmp(DxgiFormatName(100u), "DXGI_FORMAT_AYUV") == 0);
      CHECK(strcmp(DxgiFormatName(101u), "DXGI_FORMAT_Y410") == 0);
      CHECK(strcmp(DxgiFormatName(102u), "DXGI_FORMAT_Y416") == 0);
      CHECK(strcmp(DxgiFormatName(104u), "DXGI_FORMAT_P010") == 0);
      CHECK(strcmp(DxgiFormatName(105u), "DXGI_FORMAT_P016") == 0);
      CHECK(strcmp(DxgiFormatName(106u), "DXGI_FORMAT_420_OPAQUE") == 0);
      CHECK(strcmp(DxgiFormatName(108u), "DXGI_FORMAT_Y210") == 0);
      CHECK(strcmp(DxgiFormatName(109u), "DXGI_FORMAT_Y216") == 0);
      CHECK(strcmp(DxgiFormatName(110u), "DXGI_FORMAT_NV11") == 0);
      CHECK(strcmp(DxgiFormatName(111u), "DXGI_FORMAT_AI44") == 0);
      CHECK(strcmp(DxgiFormatName(112u), "DXGI_FORMAT_IA44") == 0);
      CHECK(strcmp(DxgiFormatName(113u), "DXGI_FORMAT_P8") == 0);
      CHECK(strcmp(DxgiFormatName(114u), "DXGI_FORMAT_A8P8") == 0);
      CHECK(strcmp(DxgiFormatName(115u), "DXGI_FORMAT_B4G4R4A4_UNORM") == 0);
      CHECK(strcmp(DxgiFormatName(130u), "DXGI_FORMAT_P208") == 0);
      CHECK(strcmp(DxgiFormatName(131u), "DXGI_FORMAT_V208") == 0);
      CHECK(strcmp(DxgiFormatName(132u), "DXGI_FORMAT_V408") == 0);
      CHECK(strcmp(DxgiFormatName(189u), "DXGI_FORMAT_SAMPLER_FEEDBACK_MIN_MIP_OPAQUE") == 0);
      CHECK(strcmp(DxgiFormatName(190u), "DXGI_FORMAT_SAMPLER_FEEDBACK_MIP_REGION_USED_OPAQUE") == 0);
      CHECK(strcmp(DxgiFormatName(191u), "DXGI_FORMAT_A4B4G4R4_UNORM") == 0);
      /* 既有 RGB 与未定义数值核对 */
      CHECK(strcmp(DxgiFormatName(0u), "DXGI_FORMAT_UNKNOWN") == 0);
      CHECK(strcmp(DxgiFormatName(28u), "DXGI_FORMAT_R8G8B8A8_UNORM") == 0);
      CHECK(strcmp(DxgiFormatName(87u), "DXGI_FORMAT_B8G8R8A8_UNORM") == 0);
      CHECK(strcmp(DxgiFormatName(116u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(129u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(133u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(188u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(192u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(200u), "???") == 0);
      CHECK(strcmp(DxgiFormatName(0xffffffffu), "???") == 0);

      char text[96];
      UnsupportedDxgiFormatText(text, sizeof text, 103u, DxgiFormatName(103u));
      CHECK(strcmp(text, "unsupported DXGI format 103 (DXGI_FORMAT_NV12)") == 0);
      UnsupportedDxgiFormatText(text, sizeof text, 107u, DxgiFormatName(107u));
      CHECK(strcmp(text, "unsupported DXGI format 107 (DXGI_FORMAT_YUY2)") == 0);
      UnsupportedDxgiFormatText(text, sizeof text, 200u, DxgiFormatName(200u));
      CHECK(strcmp(text, "unsupported DXGI format 200 (unknown)") == 0);
   }
}

void
test_threading_caps(void)
{
   /* 50. 类型 128 的线程能力（UmdPolicy.h 的 CAPS_TYPE_THREADING 分支）：开关开时
    *    报 D3D11DDICAPS_FREETHREADED | D3D11DDICAPS_COMMANDLISTS_BUILD_2（0x5），
    *    关时报 0；运行时据此决定是否并发调创建入口、是否用驱动的命令列表。
    *    单线程提示不影响能力字（取能力时还没有设备，ThreadPolicy.h 第一节）。
    *    DataSize 的处理不变：应答仍是一个 32 位字，0～3 不写、4 起写入（第 43b 节）。 */
   {
      unsigned words[D3D11_CAPS_MAX_WORDS] = { 0xdeadbeefu, 0xfeedfaceu };
      unsigned nwords = 7u;

      CHECK(d3d10umd_thread::ThreadingCaps(true, false) == 0x5u);
      CHECK(d3d10umd_thread::ThreadingCaps(true, true) == 0x5u);
      CHECK(d3d10umd_thread::ThreadingCaps(false, false) == 0u);
      CHECK(d3d10umd_thread::ThreadingCaps(false, true) == 0u);

      g_threading_switch_on = true;
      CHECK(D3D11CapsAnswer(CAPS_TYPE_THREADING, true, false, words, &nwords));
      CHECK(nwords == 1u && words[0] == 0x5u);
      CHECK(!CapsAnswerFitsDataSize(0u, nwords));
      CHECK(!CapsAnswerFitsDataSize(3u, nwords));
      CHECK(CapsAnswerFitsDataSize(4u, nwords));
      CHECK(CapsAnswerFitsDataSize(8u, nwords));

      g_threading_switch_on = false;
      CHECK(D3D11CapsAnswer(CAPS_TYPE_THREADING, true, true, words, &nwords, false));
      CHECK(nwords == 1u && words[0] == 0u);
      /* 接口开关（d3d11）关着时照旧一概不答，与线程开关无关 */
      CHECK(!D3D11CapsAnswer(CAPS_TYPE_THREADING, false, false, words, &nwords));

      g_threading_switch_on = true;   /* 之后的用例按缺省开 */
   }
}
