/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 格式能力的两个设备核心表入口与纯函数的单测（meson test，套件 d3d12，名称
 * D12-TEX-FMT (support)；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_format_support.c。通用级建设备时运行时查过一次格式 28
 * （DXGI_FORMAT_R8G8B8A8_UNORM）。输入按
 * "单测要求"逐个给出：dxgiformat.h 的全部取值（0～191 与表外数）、每个名单内格式、
 * 采样数 0～33、质量标志 0、1、2。期望值按 D3D 用户态驱动的格式能力规则独立写：
 * 名单内格式只报 NOT_SUPPORTED，没有资源格式回答 0，只作采样视图的深度视图不报
 * 渲染目标与多重采样位，渲染目标、混合、两个多重采样位、BUFFER、UAV 两位与
 * SHADER_GATHER 各自看对应的特性位；OUTPUT_MERGER_LOGIC_OP 另要设备的逻辑运算
 * 能力（调用方传入），格式是纯 UINT 且已报渲染目标时才报；VERTEX_BUFFER 一位
 * 不在规则表里，由 d3d12_format_vertex_buffer_supported 按取数格式的缓冲特性回答，
 * 恰好在微软
 * 格式支持表 Input Assembler Vertex Buffer 一行的 47 个允许取值上为 1；按
 * vkd3d-proton 的格式支持查询，无类型母格式只报与类型无关的位，深度 DXGI 格式
 * 不报着色器用途，SHADER_SAMPLE 要线性过滤位，整数格式不报 SHADER_SAMPLE 与
 * BLENDABLE，读模板分量的视图只报 SHADER_GATHER；DISPLAY 报给翻页模型交换链的
 * 六种缓冲格式（四个格式与两个 _SRGB 视图）、其余格式不报，MULTIPLANE_OVERLAY
 * 报给 B8G8R8A8、B8G8R8X8 与 R8G8B8A8 三族的九个成员（TYPELESS、UNORM 与
 * _SRGB）、其余格式不报。开发板实测的六个格式查询原样输入（第 4 组）。
 *
 * TILED 位按平铺资源层级分两组运行：
 * - 层级 0（开关 RK_D3D12_TILED_TIER=0）：除下面一组外的全部用例，TILED 不报、
 *   平铺多重采样质量档为 0，回答与平铺资源接入之前逐项相同。
 * - 缺省（开关不设）：假后端报稀疏特性，没有适配器的设备层级判为 1。开发板实测
 *   的六个格式回答实测值加 TILED；全部取值再扫一遍，TILED 按
 *   d3d12_reserved_format_tiled 的规则报（能作二维纹理、不是视频与带模板的深度
 *   格式、后端的稀疏块尺寸等于标准块尺寸），其余各条不变式照旧，无类型母格式只多
 *   TILED 一位；另核对查询的 pipe 格式（颜色一侧优先，深度格式取深度格式本身）、
 *   压缩格式、视频格式与后端不支持时的回答。
 *
 * 视频位单列一组：`d3d12_format_support_video_bits` 按五组三类判定（都报、都不
 * 报、只报处理、只报解码、只报编码）与四种格式核对四位，另核三个非视频格式的
 * 处理两位（期望按同一个 C 外壳函数求出）；测试用 103、104 两个开发板实测的
 * 格式号原样输入。另一组按 profile 计划核对"报出的 profile 与格式能力一致"：
 * 配置 A（十八行）、只有旧格式、一个都不报、现装开关四种计划，每一行的每一个
 * 输出格式都带解码输出一位，YUY2 的这一位只跟"报出了收 YUY2 的 profile"走。
 * 经入口查 NV12、P010 时，假后端交回的特性与各平面视图格式的
 * 特性并进普通位（SHADER_SAMPLE 来自平面视图格式的采样位与线性过滤位），查询
 * 次序按多平面格式与各平面视图格式核对；后端交回零特性时普通位为 0。
 *
 * 假后端交回固定的特性：采样图像、线性过滤、存储图像、颜色附件、颜色混合、深度模板附件、
 * 顶点缓冲与有类型缓冲位，采样数掩码 1、2、4、8、16。族内每个成员交回的量相同，
 * 因此族内交集的答案与单格式相同；族内取交集的按项比较另用纯函数直接核对。查询
 * 次数用来核对入口按族逐个查询。
 *
 * 答复表单列三组（排在最后）：
 * - 等价：假后端按 pipe 格式交回不同的特性（varied_features），全部格式号 × 采样数
 *   × 标志在 v10 与 v12 上各查两轮，两种查询次序各一遍，答案都等于测试里按逐次
 *   计算规则独立写的参照（ref_support、ref_quality）。
 * - 缓存与失败：同一格式第二次查询不再问后端；后端失败那一次按失败规则回答、不记
 *   进表，下一次重算。
 * - 开发板实测输入的日志：按开发板那一轮的次序查格式 1 的采样数 2～31，运行两轮，
 *   核对关键行、原因行、详细行的条数与汇总行。这一组清空日志模块的状态。
 * 用例换了假后端交回的特性之后调 fresh_device 换一台新设备：同一台设备上已算过
 * 的格式按答复表回答，不再问后端。
 */
// 文档：D12-TEX-FMT

#include "d3d12_format_support.h"

#include "d3d12_arch.h"
#include "d3d12_device.h"
#include "d3d12_fake_backend.h"
#include "d3d12_format.h"
#include "d3d12_log.h"
#include "d3d12_reserved.h"
#include "d3d12_tile_rules.h"
#include "d3d12_video_caps.h"
#include "d3d12_video_rules.h"

#include "rockchip/vcore/VideoFormat.h"
#include "rockchip/vcore/vcore_c.h"

#include "util/format/u_format.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_log_test.c）。 */
static char sink_buf[64 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
}

static int
sink_count(const char *needle)
{
   const char *p = sink_buf;
   int n = 0;

   while ((p = strstr(p, needle)) != NULL) {
      n++;
      p += strlen(needle);
   }
   return n;
}

/* 假后端交回的一组固定特性与采样数掩码。线性过滤位按 PanVK 对非整数格式的回答
 * 给出（panvk_physical_device.c 的 get_image_plane_format_features）；假后端对
 * 整数格式交回同一组位，整数格式不报 SHADER_SAMPLE 与 BLENDABLE 由换算按格式
 * 类别回答，不靠后端少报。 */
#define FULL_OPTIMAL                                                         \
   (D3D12_FORMAT_FEATURE_SAMPLED_IMAGE |                                     \
    D3D12_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR |                       \
    D3D12_FORMAT_FEATURE_STORAGE_IMAGE |                                     \
    D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |                                  \
    D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND |                            \
    D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT)
#define FULL_BUFFER                                                          \
   (D3D12_FORMAT_FEATURE_VERTEX_BUFFER |                                     \
    D3D12_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER)
#define FULL_SAMPLES 0x1fu

/* 视频支持位的四个取值在 D3D11 与 D3D12 的头里相同：D3D12DDI_FORMAT_SUPPORT_*
 * 取 WDK 头（um/d3d12umddi.h），VID_FMT_SUPPORT_* 取公共层 VideoFormat.h。 */
_Static_assert(D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT ==
                  VID_FMT_SUPPORT_DECODER_OUTPUT,
               "DECODER_OUTPUT has the same value in both headers");
_Static_assert(D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT ==
                  VID_FMT_SUPPORT_VP_OUTPUT,
               "VIDEO_PROCESSOR_OUTPUT has the same value in both headers");
_Static_assert(D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT ==
                  VID_FMT_SUPPORT_VP_INPUT,
               "VIDEO_PROCESSOR_INPUT has the same value in both headers");

/* 一个静态的设备对象：入口只读设备对象的后端表与架构表，假后端的格式能力一项不
 * 读设备字段。 */
static struct d3d12_device dev;
static D3D12DDI_HDEVICE hdevice;

/* 换一台新设备（v10，答复表全空），假后端的设置不变。用例换了假后端交回的特性
 * 之后要调它：同一台设备上已算过的格式按答复表回答，不再问后端。 */
static void
fresh_device(void)
{
   memset(&dev, 0, sizeof(dev));
   dev.backend = d3d12_fake_backend_table();
   dev.arch_funcs = d3d12_arch_get(D3D12_ARCH_V10);
   memset(&hdevice, 0, sizeof(hdevice));
   hdevice.pDrvPrivate = &dev;
}

static void
full_features(void)
{
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_format_features(FULL_OPTIMAL, FULL_OPTIMAL,
                                          FULL_BUFFER, FULL_SAMPLES);
   fresh_device();
}

/* 一组全是 1 的答案。 */
static void
case_pure(void)
{
   struct d3d12_format_features color = { .optimal_tiling = FULL_OPTIMAL,
                                          .buffer = FULL_BUFFER,
                                          .sample_counts = FULL_SAMPLES };
   struct d3d12_format_features depth = { .optimal_tiling = FULL_OPTIMAL,
                                          .buffer = FULL_BUFFER,
                                          .sample_counts = FULL_SAMPLES };
   struct d3d12_format_features plain = { .optimal_tiling =
                                             D3D12_FORMAT_FEATURE_SAMPLED_IMAGE,
                                          .sample_counts = FULL_SAMPLES };
   unsigned answers_all[] = { 1, 1, 1 };
   unsigned answers_one[] = { 1, 0, 1 };
   unsigned answer_one[] = { 1 };
   unsigned answer_zero[] = { 0 };

   CHECK(d3d12_format_multisample_level(&color, NULL, 1) == 1);
   CHECK(d3d12_format_multisample_level(&color, NULL, 2) == 1);
   CHECK(d3d12_format_multisample_level(&color, NULL, 4) == 1);
   CHECK(d3d12_format_multisample_level(&color, NULL, 8) == 1);
   CHECK(d3d12_format_multisample_level(&color, NULL, 16) == 1);
   CHECK(d3d12_format_multisample_level(&color, NULL, 32) == 0);
   CHECK(d3d12_format_multisample_level(&color, NULL, 3) == 0);
   CHECK(d3d12_format_multisample_level(&color, NULL, 0) == 0);
   CHECK(d3d12_format_multisample_level(NULL, &depth, 4) == 1);
   CHECK(d3d12_format_multisample_level(NULL, &depth, 2) == 1);
   CHECK(d3d12_format_multisample_level(&plain, NULL, 4) == 0);

   CHECK(d3d12_format_multisample_levels_intersect(answers_all, 3) == 1);
   CHECK(d3d12_format_multisample_levels_intersect(answers_one, 3) == 0);
   CHECK(d3d12_format_multisample_levels_intersect(answer_one, 1) == 1);
   CHECK(d3d12_format_multisample_levels_intersect(answer_zero, 1) == 0);
   CHECK(d3d12_format_multisample_levels_intersect(NULL, 3) == 0);
   CHECK(d3d12_format_multisample_levels_intersect(answers_all, 0) == 0);

   CHECK(d3d12_format_support_depth_stencil_bindable(
            DXGI_FORMAT_R32_TYPELESS));
   CHECK(d3d12_format_support_depth_stencil_bindable(DXGI_FORMAT_D24_UNORM_S8_UINT));
   CHECK(!d3d12_format_support_depth_stencil_bindable(
      DXGI_FORMAT_R24_UNORM_X8_TYPELESS));
   CHECK(d3d12_format_support_depth_view_only(
            DXGI_FORMAT_R24_UNORM_X8_TYPELESS));
   CHECK(d3d12_format_support_depth_view_only(
            DXGI_FORMAT_X32_TYPELESS_G8X24_UINT));
   CHECK(!d3d12_format_support_depth_view_only(DXGI_FORMAT_D24_UNORM_S8_UINT));
}

/* 位换算的几处逐一核对：格式 28 的整套位、名单内格式、只作采样视图的深度视图、
 * 深度 DXGI 格式、A8_UNORM 与压缩格式不报 UAV。 */
static void
case_bits(void)
{
   struct d3d12_format_features color = { .optimal_tiling = FULL_OPTIMAL,
                                          .buffer = FULL_BUFFER,
                                          .sample_counts = FULL_SAMPLES };
   struct d3d12_format_features depth = { .optimal_tiling = FULL_OPTIMAL,
                                          .buffer = FULL_BUFFER,
                                          .sample_counts = FULL_SAMPLES };
   const UINT full = D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                     D3D12DDI_FORMAT_SUPPORT_RENDERTARGET |
                     D3D12DDI_FORMAT_SUPPORT_BLENDABLE |
                     D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                     D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD |
                     D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER |
                     D3D12DDI_FORMAT_SUPPORT_UAV_WRITES |
                     D3D12DDI_FORMAT_SUPPORT_BUFFER |
                     D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER |
                     D3D12DDI_FORMAT_SUPPORT_UAV_READS |
                     D3D12DDI_FORMAT_SUPPORT_DISPLAY |
                     D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY;
   const UINT no_ms = full - (D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                              D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD);
   UINT bits;

   /* 格式 28 是通用级建设备时运行时查询的那一个（开发板实测）。28 在顶点缓冲
    * 允许表里，color 的缓冲特性带 VERTEX_BUFFER 位，顶点缓冲判定传真。 */
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_R8G8B8A8_UNORM, &color, NULL,
                                   true, true, false) == full);
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_R8G8B8A8_UNORM, &color, NULL,
                                   false, true, false) == no_ms);

   bits = d3d12_format_support_bits(DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM,
                                    &color, NULL, true, false, false);
   CHECK(bits == D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED);

   /* 只作采样视图的深度视图：没有渲染目标、混合与多重采样位。 */
   bits = d3d12_format_support_bits(
      DXGI_FORMAT_R24_UNORM_X8_TYPELESS, &color, NULL, true, false, false);
   CHECK(bits == (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                  D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER));

   /* 深度 DXGI 格式只有深度组：有渲染目标与多重采样位，没有混合与缓冲位
    * （顶点缓冲判定传假：深度格式不在允许表里，没有取数格式）。 */
   bits = d3d12_format_support_bits(DXGI_FORMAT_D24_UNORM_S8_UINT, NULL, &depth,
                                    true, false, false);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_RENDERTARGET) != 0);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET) != 0);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_BLENDABLE) == 0);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) == 0);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_BUFFER) == 0);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_UAV_WRITES) == 0);
   /* 深度 DXGI 格式不报着色器用途（vkd3d-proton 的格式支持查询同此）。 */
   CHECK((bits & (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                  D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER |
                  D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD)) == 0);

   /* Mali 的图像格式规则：A8_UNORM 与压缩格式不报 UAV 两位。 */
   bits = d3d12_format_support_bits(DXGI_FORMAT_A8_UNORM, &color, NULL, true,
                                    false, false);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_UAV_WRITES) == 0);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_UAV_READS) == 0);
   bits = d3d12_format_support_bits(DXGI_FORMAT_BC1_UNORM, &color, NULL, true,
                                    false, false);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_UAV_WRITES) == 0);

   /* 两组特性都为 0 时可显示格式只剩 DISPLAY 与 MULTIPLANE_OVERLAY 两位，其余
    * 格式没有位可报。 */
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_R8G8B8A8_UNORM, NULL, NULL,
                                   false, false, false) ==
         (D3D12DDI_FORMAT_SUPPORT_DISPLAY |
          D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY));
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_R16G16B16A16_UNORM, NULL, NULL,
                                   false, false, false) == 0);

   /* DISPLAY 只看格式：翻页模型交换链的六种缓冲格式报，同族的 B8G8R8X8、同族的
    * R16G16B16A16_UNORM、深度模板格式与名单内格式都不报。 */
   CHECK((d3d12_format_support_bits(DXGI_FORMAT_B8G8R8X8_UNORM, &color, NULL,
                                    true, true, false) &
          D3D12DDI_FORMAT_SUPPORT_DISPLAY) == 0);
   CHECK((d3d12_format_support_bits(DXGI_FORMAT_R16G16B16A16_UNORM, &color, NULL,
                                    true, false, false) &
          D3D12DDI_FORMAT_SUPPORT_DISPLAY) == 0);
   CHECK((d3d12_format_support_bits(DXGI_FORMAT_D24_UNORM_S8_UINT, NULL, &depth,
                                    true, false, false) &
          D3D12DDI_FORMAT_SUPPORT_DISPLAY) == 0);
   bits = d3d12_format_support_bits(DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM,
                                    &color, NULL, true, false, false);
   CHECK(bits == D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED);

   /* MULTIPLANE_OVERLAY 与 DISPLAY 是两位独立的位：B8G8R8X8_UNORM 报前者、
    * R10G10B10A2_UNORM 报后者，两者互不蕴含。 */
   CHECK((d3d12_format_support_bits(DXGI_FORMAT_B8G8R8X8_UNORM, NULL, NULL,
                                    false, false, false) &
          D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY) != 0);
   CHECK((d3d12_format_support_bits(DXGI_FORMAT_R10G10B10A2_UNORM, NULL, NULL,
                                    false, false, false) &
          D3D12DDI_FORMAT_SUPPORT_DISPLAY) != 0);
   CHECK((d3d12_format_support_bits(DXGI_FORMAT_R10G10B10A2_UNORM, NULL, NULL,
                                    false, false, false) &
          D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY) == 0);
}

/* 逻辑运算位（OUTPUT_MERGER_LOGIC_OP）：11_1 的格式表要求报这一位的 11 种可渲染
 * UINT 格式（格式号取开发板上探针 fl_fmt_logicop 查询的那一组原样输入）；同组的
 * UNORM、浮点与带符号整数格式不报；逻辑运算不可用时 11 种都不报；全部格式号
 * 0～132 逐个比对两份回答，只在这一位上不同。设备的逻辑运算能力由调用方传入，
 * 入口取内部设备的 gfx_caps.logic_op（假后端的缺省值为真）。 */
static void
case_logic_op(void)
{
   static const unsigned uints[] = { 3, 7, 12, 17, 25, 30, 36, 42, 50, 57, 62 };
   static const unsigned without[] = { 28, 41, 32, 24 };
   struct d3d12_format_features color = { .optimal_tiling = FULL_OPTIMAL,
                                          .buffer = FULL_BUFFER,
                                          .sample_counts = FULL_SAMPLES };
   const UINT logic = D3D12DDI_FORMAT_SUPPORT_OUTPUT_MERGER_LOGIC_OP;
   unsigned i;
   unsigned format;

   /* 11 种格式：有渲染目标位、有逻辑运算位；不可用的那份只有这一位不同。 */
   for (i = 0; i < sizeof(uints) / sizeof(uints[0]); i++) {
      const UINT on = d3d12_format_support_bits(
         (DXGI_FORMAT)uints[i], &color, NULL, true, false, true);
      const UINT off = d3d12_format_support_bits(
         (DXGI_FORMAT)uints[i], &color, NULL, true, false, false);

      CHECK((on & D3D12DDI_FORMAT_SUPPORT_RENDERTARGET) != 0);
      CHECK((on & logic) != 0);
      CHECK((off & logic) == 0);
      CHECK((on & ~logic) == off);
   }

   /* UNORM（28、24）、浮点（41）与带符号整数（32）格式不报，即使有渲染目标位。 */
   for (i = 0; i < sizeof(without) / sizeof(without[0]); i++) {
      const UINT on = d3d12_format_support_bits(
         (DXGI_FORMAT)without[i], &color, NULL, true, false, true);

      CHECK((on & logic) == 0);
   }

   /* 没有渲染目标位（后端不报颜色附件）的 UINT 格式：能力为真也不报。 */
   CHECK((d3d12_format_support_bits(DXGI_FORMAT_R8_UINT, NULL, NULL, false,
                                    false, true) &
          logic) == 0);

   /* 全部格式号 0～132：两份回答只在这一位上不同，且不在不可用的那份里出现。 */
   for (format = 0; format <= 132; format++) {
      const UINT on = d3d12_format_support_bits(
         (DXGI_FORMAT)format, &color, NULL, true, false, true);
      const UINT off = d3d12_format_support_bits(
         (DXGI_FORMAT)format, &color, NULL, true, false, false);

      CHECK((on ^ off) == 0 || (on ^ off) == logic);
      CHECK((off & logic) == 0);
   }

   /* 适配器上没有设备时的个数：能力为真 11 个，为假 0 个。 */
   CHECK(d3d12_format_support_logic_op_count(true) == 11);
   CHECK(d3d12_format_support_logic_op_count(false) == 0);

   /* 经入口查（设备的逻辑运算能力取假后端的缺省值，为真）：11 种有这一位，
    * 另外四种没有。 */
   full_features();
   for (i = 0; i < sizeof(uints) / sizeof(uints[0]); i++) {
      UINT support = 0xdeadbeef;

      d3d12_format_check_support(hdevice, (DXGI_FORMAT)uints[i], &support);
      CHECK((support & logic) != 0);
   }
   for (i = 0; i < sizeof(without) / sizeof(without[0]); i++) {
      UINT support = 0xdeadbeef;

      d3d12_format_check_support(hdevice, (DXGI_FORMAT)without[i], &support);
      CHECK((support & logic) == 0);
   }
}

/* 规则表与参考逐条对照：无类型母格式只报与类型无关的位；整数格式不报
 * SHADER_SAMPLE 与 BLENDABLE；SHADER_SAMPLE 要线性过滤位；BLENDABLE 要颜色附件
 * 位；读模板分量的视图只报 SHADER_GATHER。特性组取 PanVK 对这几类格式的真实
 * 回答形状：整数格式没有线性过滤位（panvk_physical_device.c 的
 * get_image_plane_format_features），另用带线性过滤位的一组核对换算不靠后端
 * 少报。 */
static void
case_reference_rules(void)
{
   struct d3d12_format_features full = { .optimal_tiling = FULL_OPTIMAL,
                                         .buffer = FULL_BUFFER,
                                         .sample_counts = FULL_SAMPLES };
   struct d3d12_format_features integer = {
      .optimal_tiling = FULL_OPTIMAL &
                        ~(uint64_t)D3D12_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR,
      .buffer = FULL_BUFFER,
      .sample_counts = FULL_SAMPLES,
   };
   struct d3d12_format_features no_attachment = {
      .optimal_tiling = D3D12_FORMAT_FEATURE_SAMPLED_IMAGE |
                        D3D12_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR |
                        D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND,
      .sample_counts = 0x1u,
   };
   const UINT format_only = D3D12DDI_FORMAT_SUPPORT_DISPLAY |
                            D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY;
   static const DXGI_FORMAT integers[] = {
      DXGI_FORMAT_R32G32B32A32_UINT, DXGI_FORMAT_R32G32B32A32_SINT,
      DXGI_FORMAT_R16G16B16A16_UINT, DXGI_FORMAT_R8G8B8A8_UINT,
      DXGI_FORMAT_R8G8B8A8_SINT,     DXGI_FORMAT_R10G10B10A2_UINT,
      DXGI_FORMAT_R32_UINT,          DXGI_FORMAT_R32_SINT,
      DXGI_FORMAT_R16_UINT,          DXGI_FORMAT_R8_UINT,
   };
   UINT bits;
   unsigned i;

   /* 无类型母格式：全部特性都在时也只剩按格式回答的两位（R8G8B8A8_TYPELESS
    * 是 MULTIPLANE_OVERLAY 的三族成员之一，R16G16B16A16_TYPELESS 什么都不报）。 */
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_R8G8B8A8_TYPELESS, &full, NULL,
                                   true, false, false) ==
         D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY);
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_R16G16B16A16_TYPELESS, &full,
                                   NULL, true, false, false) == 0);
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_R24G8_TYPELESS, &full, &full,
                                   true, false, false) == 0);
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_BC1_TYPELESS, &full, NULL,
                                   false, false, false) == 0);
   CHECK((d3d12_format_support_bits(DXGI_FORMAT_B8G8R8X8_TYPELESS, &full, NULL,
                                    true, false, false) &
          ~format_only) == 0);

   /* 整数格式：后端照 PanVK 不报线性过滤位，回答有渲染目标、聚集、多重采样、
    * 缓冲与 UAV，没有 SHADER_SAMPLE 与 BLENDABLE；后端多报线性过滤位时同样
    * 不报这两位。 */
   for (i = 0; i < sizeof(integers) / sizeof(integers[0]); i++) {
      bits = d3d12_format_support_bits(integers[i], &integer, NULL, true,
                                       false, false);
      CHECK((bits & D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE) == 0);
      CHECK((bits & D3D12DDI_FORMAT_SUPPORT_BLENDABLE) == 0);
      CHECK((bits & D3D12DDI_FORMAT_SUPPORT_RENDERTARGET) != 0);
      CHECK((bits & D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER) != 0);
      CHECK((bits & D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD) != 0);
      bits = d3d12_format_support_bits(integers[i], &full, NULL, true,
                                       false, false);
      CHECK((bits & (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                     D3D12DDI_FORMAT_SUPPORT_BLENDABLE)) == 0);
   }

   /* 非整数格式没有线性过滤位时只能聚集，不报 SHADER_SAMPLE。 */
   bits = d3d12_format_support_bits(DXGI_FORMAT_R16G16B16A16_FLOAT, &integer,
                                    NULL, true, false, false);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE) == 0);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER) != 0);
   CHECK((bits & D3D12DDI_FORMAT_SUPPORT_BLENDABLE) != 0);

   /* 混合位在、颜色附件位不在：DDI 要求 BLENDABLE 只在能当渲染目标时报。取
    * 不报 DISPLAY 的 R16G16B16A16_UNORM，回答里只剩两个着色器位。 */
   bits = d3d12_format_support_bits(DXGI_FORMAT_R16G16B16A16_UNORM,
                                    &no_attachment, NULL, false, false, false);
   CHECK(bits == (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                  D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER));

   /* 读模板分量的两个视图：模板是整数，只报 SHADER_GATHER。读深度分量的两个
    * 视图报 SHADER_SAMPLE 与 SHADER_GATHER。 */
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_X24_TYPELESS_G8_UINT, &full,
                                   NULL, true, false, false) ==
         D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER);
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_X32_TYPELESS_G8X24_UINT, &full,
                                   NULL, true, false, false) ==
         D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER);
   CHECK(d3d12_format_support_bits(DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS, &full,
                                   NULL, true, false, false) ==
         (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
          D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER));

   /* 无类型判定：22 个母格式，四个深度视图格式与有类型成员不在内。 */
   CHECK(d3d12_format_typeless(DXGI_FORMAT_BC7_TYPELESS));
   CHECK(d3d12_format_typeless(DXGI_FORMAT_R32G8X24_TYPELESS));
   CHECK(!d3d12_format_typeless(DXGI_FORMAT_R24_UNORM_X8_TYPELESS));
   CHECK(!d3d12_format_typeless(DXGI_FORMAT_X32_TYPELESS_G8X24_UINT));
   CHECK(!d3d12_format_typeless(DXGI_FORMAT_R8G8B8A8_UNORM));
   CHECK(!d3d12_format_typeless(DXGI_FORMAT_UNKNOWN));
   {
      unsigned v;
      unsigned n = 0;

      for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
         if (d3d12_format_typeless((DXGI_FORMAT)v))
            n++;
      }
      CHECK(n == 22);
   }
}

/* 视频处理两位：公共层的格式支持位用 D3D11 视频处理 DDI 的取值（1 输入、2
 * 输出），换成 D3D12 格式支持位的两位。用例按同一个函数求期望。 */
static UINT
expect_video_process_bits(DXGI_FORMAT format)
{
   uint32_t vp = vcore_c_vp_format_support_bits((uint32_t)format);
   UINT bits = 0;

   if ((vp & 0x1u) != 0)
      bits |= D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT;
   if ((vp & 0x2u) != 0)
      bits |= D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;
   return bits;
}

/* 视频支持位（d3d12_format_support_video_bits）：六组三类判定与六个格式。开发板
 * 上运行时查格式支持的两个格式号 103（NV12）、104（P010）原样输入。 */
static void
case_video_bits(void)
{
   static const struct d3d12_video_classes all = {
      .decode_capable = 1,
      .process_capable = 1,
      .encode_capable = 1,
      .decode_reported = 1,
      .process_reported = 1,
      .encode_reported = 1,
      .video_feature = 1,
   };
   static const struct d3d12_video_classes none = { 0 };
   static const struct d3d12_video_classes process = { .process_reported = 1 };
   static const struct d3d12_video_classes decode = { .decode_reported = 1 };
   static const struct d3d12_video_classes encode = { .encode_reported = 1 };
   static const struct {
      const struct d3d12_video_classes *classes;
      DXGI_FORMAT format;
      UINT bits;
   } cases[] = {
      /* 都报：NV12 四位都有（0x1000 是编码输入位），P010 没有编码输入位，
       * P010 与 YUY2、AYUV 的视频处理只有输入位。 */
      { &all, DXGI_FORMAT_NV12, 0x10E0u },
      { &all, DXGI_FORMAT_P010, 0xA0u },
      { &all, DXGI_FORMAT_YUY2, 0x80u },
      { &all, DXGI_FORMAT_AYUV, 0x80u },
      /* 都不报：四位全清。 */
      { &none, DXGI_FORMAT_NV12, 0 },
      { &none, DXGI_FORMAT_P010, 0 },
      { &none, DXGI_FORMAT_YUY2, 0 },
      { &none, DXGI_FORMAT_AYUV, 0 },
      /* 只报处理。 */
      { &process, DXGI_FORMAT_NV12, 0xC0u },
      { &process, DXGI_FORMAT_P010, 0x80u },
      { &process, DXGI_FORMAT_YUY2, 0x80u },
      { &process, DXGI_FORMAT_AYUV, 0x80u },
      /* 只报解码：仅两平面解码输出格式（NV12、P010）置 DECODER_OUTPUT，YUY2 与 AYUV 为 0。 */
      { &decode, DXGI_FORMAT_NV12, 0x20u },
      { &decode, DXGI_FORMAT_P010, 0x20u },
      { &decode, DXGI_FORMAT_YUY2, 0 },
      { &decode, DXGI_FORMAT_AYUV, 0 },
      /* 只报编码：只有 NV12 有编码输入位。 */
      { &encode, DXGI_FORMAT_NV12, 0x1000u },
      { &encode, DXGI_FORMAT_P010, 0 },
      { &encode, DXGI_FORMAT_YUY2, 0 },
      { &encode, DXGI_FORMAT_AYUV, 0 },
   };   /* 格式 6：都报时三个非视频格式只有视频处理的两位，期望按同一函数求。 */
   static const DXGI_FORMAT process_only[] = {
      DXGI_FORMAT_B8G8R8A8_UNORM,
      DXGI_FORMAT_R10G10B10A2_UNORM,
      DXGI_FORMAT_R16G16B16A16_FLOAT,
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      CHECK(d3d12_format_support_video_bits(cases[i].format,
                                            cases[i].classes) ==
            cases[i].bits);
   }

   for (i = 0; i < sizeof(process_only) / sizeof(process_only[0]); i++) {
      UINT expected = expect_video_process_bits(process_only[i]);

      CHECK(expected != 0);
      CHECK(d3d12_format_support_video_bits(process_only[i], &all) == expected);
   }

   /* 开发板实测的两个格式号（103 NV12、104 P010）与打包视频格式枚举原值（107 YUY2、
    * 100 AYUV）原样输入。 */
   CHECK(d3d12_format_support_video_bits((DXGI_FORMAT)103, &all) == 0x10E0u);
   CHECK(d3d12_format_support_video_bits((DXGI_FORMAT)104, &all) == 0xA0u);
   CHECK(d3d12_format_support_video_bits((DXGI_FORMAT)107, &all) == 0x80u);
   CHECK(d3d12_format_support_video_bits((DXGI_FORMAT)100, &all) == 0x80u);
   CHECK(d3d12_format_support_video_bits((DXGI_FORMAT)107, &decode) == 0);
   CHECK(d3d12_format_support_video_bits((DXGI_FORMAT)100, &decode) == 0);
   CHECK(d3d12_format_support_video_bits((DXGI_FORMAT)103, &none) == 0);
   CHECK(d3d12_format_support_video_bits((DXGI_FORMAT)104, &none) == 0);
   CHECK(d3d12_format_support_video_bits(DXGI_FORMAT_R8G8B8A8_UNORM, &all) ==
         expect_video_process_bits(DXGI_FORMAT_R8G8B8A8_UNORM));

   /* 全表单一来源一致性核对：按开发板实测的 0xE08 版本 2 读数（size=104、version=2、
    * nodes=3、video_enable=1、running=1）与节点映射（VDPU381=1、VDPU981=2、VEPU580=3）
    * 求出 D3D12 实际支持的六个解码 profile，0～191 每一个格式的四个视频位与各单一来源
    * 逐项相等。 */
   {
      struct VcoreCVideoState st;
      struct VcoreCNodeMap nodes;
      struct VcoreCProfilePlan plan;
      unsigned v;

      memset(&st, 0, sizeof(st));
      st.ok = 1;
      st.backfill = 104;
      st.size = 104;
      st.version = 2;
      st.nodes = 3;
      st.video_enable = 1;
      st.running = 1;
      memset(&nodes, 0, sizeof(nodes));
      CHECK(vcore_c_node_map_add(&nodes, "VDPU381",
                                 VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 1) ==
            VCORE_C_NODE_ADD_TAKEN);
      CHECK(vcore_c_node_map_add(&nodes, "VDPU981",
                                 VCORE_C_ENGINE_TYPE_VIDEO_DECODE, 2) ==
            VCORE_C_NODE_ADD_TAKEN);
      CHECK(vcore_c_node_map_add(&nodes, "VEPU580",
                                 VCORE_C_ENGINE_TYPE_VIDEO_ENCODE, 3) ==
            VCORE_C_NODE_ADD_TAKEN);
      vcore_c_build_profile_plan_d3d12(1, 1, 1, 1, &st, &nodes, &plan);
      CHECK(plan.reported_count == 6u);

      for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
         DXGI_FORMAT format = (DXGI_FORMAT)v;
         UINT bits = d3d12_format_support_video_bits(format, &all);
         bool in_decode_plan = false;
         unsigned c;

         for (c = 0; c < (unsigned)VCORE_C_CODEC_COUNT; c++) {
            if (!plan.rows[c].reported)
               continue;
            if (plan.rows[c].output_format == v ||
                (plan.rows[c].output_format_alt != 0u &&
                 plan.rows[c].output_format_alt == v)) {
               in_decode_plan = true;
               break;
            }
         }
         CHECK(((bits & D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT) != 0) ==
               in_decode_plan);
         CHECK(((bits & D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT) != 0) ==
               d3d12_format_is_video_planar(format));
         CHECK((bits & (D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT |
                        D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT)) ==
               expect_video_process_bits(format));
         CHECK(((bits & D3D12DDI_FORMAT_SUPPORT_VIDEO_ENCODER) != 0) ==
               (format == DXGI_FORMAT_NV12));
      }
   }

   /* 没有判定时回答 0。 */
   CHECK(d3d12_format_support_video_bits(DXGI_FORMAT_NV12, NULL) == 0);
}

/* ---- 视频位与 JPEG 4:2:2：报出的 profile 与格式能力一致 ---------------------- */

/* 一份 0xE08 读数与节点映射（ordinal 为 0 表示该单元没有节点），算出 profile
 * 计划。读数取开发板实测的版本 2（size 104、回填 104），开关按调用方给。 */
static struct VcoreCProfilePlan
video_plan(uint32_t vdpu381, uint32_t vdpu981, uint32_t vepu580,
           uint32_t vdpu121, uint32_t rkjpegd, int sw_h264, int sw_hevc)
{
   struct VcoreCVideoState st;
   struct VcoreCNodeMap nodes;
   struct VcoreCProfilePlan plan;

   memset(&st, 0, sizeof st);
   st.ok = 1;
   st.backfill = 104;
   st.size = 104;
   st.version = 2;
   st.nodes = (vdpu381 != 0u) + (vdpu981 != 0u) + (vepu580 != 0u) +
              (vdpu121 != 0u) + (rkjpegd != 0u);
   st.video_enable = 1;
   st.running = 1;

   memset(&nodes, 0, sizeof nodes);
   if (vdpu381 != 0u)
      CHECK(vcore_c_node_map_add(&nodes, "VDPU381",
                                 VCORE_C_ENGINE_TYPE_VIDEO_DECODE,
                                 vdpu381) == VCORE_C_NODE_ADD_TAKEN);
   if (vdpu981 != 0u)
      CHECK(vcore_c_node_map_add(&nodes, "VDPU981",
                                 VCORE_C_ENGINE_TYPE_VIDEO_DECODE,
                                 vdpu981) == VCORE_C_NODE_ADD_TAKEN);
   if (vepu580 != 0u)
      CHECK(vcore_c_node_map_add(&nodes, "VEPU580",
                                 VCORE_C_ENGINE_TYPE_VIDEO_ENCODE,
                                 vepu580) == VCORE_C_NODE_ADD_TAKEN);
   if (vdpu121 != 0u)
      CHECK(vcore_c_node_map_add(&nodes, "VDPU121",
                                 VCORE_C_ENGINE_TYPE_VIDEO_DECODE,
                                 vdpu121) == VCORE_C_NODE_ADD_TAKEN);
   if (rkjpegd != 0u)
      CHECK(vcore_c_node_map_add(&nodes, "RKJPEGD",
                                 VCORE_C_ENGINE_TYPE_VIDEO_DECODE,
                                 rkjpegd) == VCORE_C_NODE_ADD_TAKEN);

   memset(&plan, 0, sizeof plan);
   vcore_c_build_profile_plan_d3d12(1, sw_h264 ? 1u : 0u, 1, sw_hevc ? 1u : 0u,
                                    &st, &nodes, &plan);
   return plan;
}

/* 计划到三类判定：解码报出看计划的行数，"报出了收 YUY2 的 profile"看计划里第二
 * 种输出格式为 YUY2 的行（与 d3d12_video_caps.c 的 video_classes_from_facts 同一
 * 算式）。处理按有能力且已实现报出，编码不报。 */
static void
video_classes_of_plan(const struct VcoreCProfilePlan *plan,
                      struct d3d12_video_classes *out)
{
   struct d3d12_video_classes_in in;
   unsigned i;

   memset(&in, 0, sizeof in);
   in.decode_rows = plan->reported_count;
   in.e08_ok = 1;
   in.e08_video_enable = 1;
   in.e08_running = 1;
   for (i = 0; i < VCORE_C_CODEC_COUNT; ++i)
      if (plan->rows[i].reported &&
          plan->rows[i].output_format_alt == (uint32_t)DXGI_FORMAT_YUY2)
         in.decode_yuy2_reported = 1;
   d3d12_video_classes_judge(&in, 1, 1, 0, 0, out);
}

/* 一种格式的三位视频位（解码输出、视频处理输出、视频处理输入）。开发板实测的
 * 0x242e7（NV12）、0x242a7（P010）与 0x80（YUY2）里，0x20 是解码输出、
 * 0x40 是视频处理输出、0x80 是视频处理输入
 * [SDK: um/d3d10umddi.h 的 D3D11 同义位取 0x20/0x40/0x80]。 */
static UINT
video_bits_3(DXGI_FORMAT format, const struct d3d12_video_classes *classes)
{
   return d3d12_format_support_video_bits(format, classes) &
          (D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT |
           D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT |
           D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT);
}

/* 首要要求：配置 A 下报出的每一个 profile 的每一个输出格式，格式能力的回答都带
 * 解码输出一位；现装开关与"解码报出、JPEG 不报"两种情形下 YUY2 的这一位与改动
 * 之前相同。计划与 DECODE_FORMATS 的回答同源（d3d12_video_caps.c 的
 * answer_decode_formats 取的就是计划行的 output_format 与 output_format_alt）。 */
static void
case_video_plan(void)
{
   struct VcoreCProfilePlan plan = video_plan(1, 2, 0, 3, 4, 1, 1);
   struct d3d12_video_classes classes;
   unsigned c, i;

   /* A1：配置 A（VDPU381 = 1、VDPU981 = 2、VEPU580 无节点、VDPU121 = 3、
    * RKJPEGD = 4，两个专利开关开）报出的十七行（十八行里 MPEG-1 不报），两两输出
    * 格式逐一核对。 */
   CHECK(plan.reported_count == 17u);
   CHECK(plan.rows[VCORE_C_CODEC_MPEG1].reported == 0);
   video_classes_of_plan(&plan, &classes);
   CHECK(classes.decode_reported == 1);
   CHECK(classes.decode_yuy2_reported == 1);
   for (c = 0; c < (unsigned)VCORE_C_CODEC_COUNT; ++c) {
      UINT formats[2];
      unsigned n = 0;

      if (c == (unsigned)VCORE_C_CODEC_MPEG1)
         continue;
      CHECK(plan.rows[c].reported == 1);
      formats[n++] = plan.rows[c].output_format;
      if (plan.rows[c].output_format_alt != 0u)
         formats[n++] = plan.rows[c].output_format_alt;
      for (i = 0; i < n; ++i) {
         UINT bits =
            d3d12_format_support_video_bits((DXGI_FORMAT)formats[i], &classes);

         if ((bits & D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT) == 0u) {
            fprintf(stderr,
                    "FAIL %d: codec %u format %u has no DECODER_OUTPUT\n",
                    __LINE__, c, formats[i]);
            fails++;
         }
         /* 运行时建视频设备时看到的其余视频位：三种格式都有视频处理输入，
          * NV12 另有视频处理输出（开发板实测）。 */
         CHECK((bits & D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT) != 0u);
         if (formats[i] == (UINT)DXGI_FORMAT_NV12)
            CHECK((bits & D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT) != 0u);
      }
   }
   /* 开发板实测的三笔读数逐位：NV12 0x242e7 → 0xE0、P010 0x242a7 → 0xA0、YUY2 0x80
    * → 只有视频处理输入、缺 0x20；补齐之后 YUY2 为 0xA0。 */
   CHECK(video_bits_3(DXGI_FORMAT_NV12, &classes) == 0xE0u);
   CHECK(video_bits_3(DXGI_FORMAT_P010, &classes) == 0xA0u);
   CHECK(video_bits_3(DXGI_FORMAT_YUY2, &classes) == 0xA0u);
   /* 4:4:4 两行输出 NV12，不涉及 AYUV：AYUV 的解码输出位仍是 0。 */
   CHECK((d3d12_format_support_video_bits(DXGI_FORMAT_AYUV, &classes) &
          D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT) == 0u);

   /* A2：三类判定的三种组合。 */
   {
      /* 解码报出、JPEG 4:2:2 报出（RKJPEGD 有节点、VDPU121 没有）：YUY2 带
       * 解码输出一位。 */
      struct VcoreCProfilePlan p = video_plan(1, 2, 0, 0, 4, 1, 1);

      video_classes_of_plan(&p, &classes);
      CHECK(classes.decode_reported == 1);
      CHECK(classes.decode_yuy2_reported == 1);
      CHECK((video_bits_3(DXGI_FORMAT_YUY2, &classes) & 0x20u) != 0u);
   }
   {
      /* 解码报出、JPEG 不报（只有旧格式六行）：YUY2 没有这一位，NV12 与 P010
       * 仍与改动之前相同。 */
      struct VcoreCProfilePlan p = video_plan(1, 2, 0, 3, 0, 1, 1);

      video_classes_of_plan(&p, &classes);
      CHECK(classes.decode_reported == 1);
      CHECK(classes.decode_yuy2_reported == 0);
      CHECK(video_bits_3(DXGI_FORMAT_YUY2, &classes) == 0x80u);
      CHECK(video_bits_3(DXGI_FORMAT_NV12, &classes) == 0xE0u);
      CHECK(video_bits_3(DXGI_FORMAT_P010, &classes) == 0xA0u);
   }
   {
      /* 解码不报（一个视频单元都没有节点）：三个格式都没有解码输出一位。 */
      struct VcoreCProfilePlan p = video_plan(0, 0, 0, 0, 0, 1, 1);

      video_classes_of_plan(&p, &classes);
      CHECK(classes.decode_reported == 0);
      CHECK(classes.decode_yuy2_reported == 0);
      CHECK((video_bits_3(DXGI_FORMAT_NV12, &classes) & 0x20u) == 0u);
      CHECK((video_bits_3(DXGI_FORMAT_YUY2, &classes) & 0x20u) == 0u);
   }

   /* A3：现装开关（VDPU381 = 1、VDPU981 = 2，其余没有节点，两个专利开关关）。
    * 计划报出 VP9 的两行（ABI 之后的表另报 AV1，共三行，见 capability 单测的 C1
    * 用例）；NV12、P010、YUY2 的回答与改动之前逐位相同。 */
   {
      struct VcoreCProfilePlan p = video_plan(1, 2, 0, 0, 0, 0, 0);

      CHECK(p.rows[VCORE_C_CODEC_VP9_PROFILE0].reported == 1);
      CHECK(p.rows[VCORE_C_CODEC_VP9_PROFILE2].reported == 1);
      CHECK(p.rows[VCORE_C_CODEC_H264].reported == 0);
      CHECK(p.rows[VCORE_C_CODEC_MJPEG_422].reported == 0);
      video_classes_of_plan(&p, &classes);
      CHECK(classes.decode_reported == 1);
      CHECK(classes.decode_yuy2_reported == 0);
      CHECK(video_bits_3(DXGI_FORMAT_NV12, &classes) == 0xE0u);
      CHECK(video_bits_3(DXGI_FORMAT_P010, &classes) == 0xA0u);
      CHECK(video_bits_3(DXGI_FORMAT_YUY2, &classes) == 0x80u);
   }
}

/* 经入口查两个两平面视频格式：普通位并进各平面视图格式的图像特性，视频位按三类
 * 判定（假设备没有适配器，三位都假）。 */
static void
case_video_entry(void)
{
   UINT support;

   /* 后端对每个 pipe 格式交回同一组特性：多平面格式的采样图像位缺失也不影响
    * 回答，平面视图格式的采样位与线性过滤位并进普通位。 */
   full_features();
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_NV12, &support);
   CHECK((support & D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE) != 0);
   CHECK((support & (D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT |
                     D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT |
                     D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT |
                     D3D12DDI_FORMAT_SUPPORT_VIDEO_ENCODER)) == 0);
   /* 查询次序：多平面资源格式一次，其后是四个平面视图格式（vfmtFindView 的
    * 四个）；族内取交集再查一遍同样的五个。 */
   CHECK(d3d12_fake_backend_format_call_count() == 10);
   CHECK(d3d12_fake_backend_format_call(0)->pipe_format ==
         PIPE_FORMAT_G8_B8R8_420_UNORM);
   CHECK(d3d12_fake_backend_format_call(1)->pipe_format ==
         PIPE_FORMAT_R8_UNORM);
   CHECK(d3d12_fake_backend_format_call(2)->pipe_format ==
         PIPE_FORMAT_R8_UINT);
   CHECK(d3d12_fake_backend_format_call(3)->pipe_format ==
         PIPE_FORMAT_R8G8_UNORM);
   CHECK(d3d12_fake_backend_format_call(4)->pipe_format ==
         PIPE_FORMAT_R8G8_UINT);

   /* P010：多平面格式一次，其后是五个平面视图格式（含只作色度 UAV 的
    * R32_UINT）。 */
   full_features();
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_P010, &support);
   CHECK((support & D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE) != 0);
   CHECK(d3d12_fake_backend_format_call_count() == 12);
   CHECK(d3d12_fake_backend_format_call(0)->pipe_format == PIPE_FORMAT_P016);
   CHECK(d3d12_fake_backend_format_call(5)->pipe_format ==
         PIPE_FORMAT_R32_UINT);

   /* 后端交回零特性：普通位为 0，视频位按判定给出（假设备三位都假，也为 0）。 */
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_format_features(0, 0, 0, 0);
   fresh_device();
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_NV12, &support);
   CHECK(support == 0);
}

static void
case_bgrx_entry(void)
{
   UINT bgra = 0xdeadbeef;
   UINT bgrx = 0xdeadbeef;

   full_features();
   d3d12_format_check_support(hdevice, DXGI_FORMAT_B8G8R8A8_UNORM, &bgra);
   full_features();
   d3d12_format_check_support(hdevice, DXGI_FORMAT_B8G8R8X8_UNORM, &bgrx);
   CHECK(d3d12_fake_backend_format_call_count() >= 1);
   CHECK(d3d12_fake_backend_format_call(0)->pipe_format ==
         d3d12_format_resource_pipe(DXGI_FORMAT_B8G8R8X8_UNORM, false));
   CHECK((bgra & D3D12DDI_FORMAT_SUPPORT_DISPLAY) != 0);
   CHECK(bgrx == (bgra & ~(UINT)D3D12DDI_FORMAT_SUPPORT_DISPLAY));
}

/* 两个入口的答复、日志行与输出指针为空。 */
static void
case_entries(void)
{
   UINT support;
   UINT levels;

   full_features();
   sink_reset();

   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
   CHECK(support == (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                     D3D12DDI_FORMAT_SUPPORT_RENDERTARGET |
                     D3D12DDI_FORMAT_SUPPORT_BLENDABLE |
                     D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                     D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD |
                     D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER |
                     D3D12DDI_FORMAT_SUPPORT_UAV_WRITES |
                     D3D12DDI_FORMAT_SUPPORT_BUFFER |
                     D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER |
                     D3D12DDI_FORMAT_SUPPORT_UAV_READS |
                     D3D12DDI_FORMAT_SUPPORT_DISPLAY |
                     D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY));
   /* 每个格式的关键行本进程只写第一次：开发板实测的六个格式在前面一组已查过，
    * 这里不再写；格式 2 第一次查，查两遍只写一行。详细开关关着，逐次的答复行
    * 一行也不写。 */
   CHECK(sink_count("format caps: format 28:") == 0);
   CHECK(sink_count("pfnCheckFormatSupport: format 28 -> ") == 0);
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R32G32B32A32_FLOAT, &support);
   CHECK(support == 0x2471fu);
   CHECK(sink_count(" K format caps: format 2: support 0x2471f (without video "
                    "bits), quality levels 2:1 4:1 8:1 16:1 32:0 (device ") == 1);
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R32G32B32A32_FLOAT, &support);
   CHECK((support & D3D12DDI_FORMAT_SUPPORT_DISPLAY) == 0);
   CHECK(sink_count("format caps: format 2:") == 1);
   CHECK(sink_count("pfnCheckFormatSupport: format 2 -> ") == 0);

   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 1);
   CHECK(sink_count("pfnCheckMultisampleQualityLevels: format 28 samples 4 "
                    "flags 0x0 -> 1") == 0);

   /* 输出指针为空：写原因，不写输出。 */
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, NULL);
   CHECK(strstr(sink_buf, "pFormatSupport is NULL") != NULL);
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, NULL);
   CHECK(strstr(sink_buf, "pNumQualityLevels is NULL") != NULL);

   /* 设备句柄为空：写原因，回答 0。 */
   support = 0xdeadbeef;
   hdevice.pDrvPrivate = NULL;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
   CHECK(support == 0);
   CHECK(strstr(sink_buf, "hDevice is NULL") != NULL);
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 0);
   hdevice.pDrvPrivate = &dev;
}

/* 采样数 0～33、质量标志 0、1、2 与 v10 的 2 采样。 */
static void
case_samples(void)
{
   static const unsigned flags_set[] = { 0, 1, 2 };
   unsigned flags;
   unsigned n;
   UINT levels;

   full_features();
   sink_reset();

   for (flags = 0; flags < 3; flags++) {
      for (n = 0; n <= 33; n++) {
         unsigned expected;

         if (n == 1)
            expected = 1;
         else if (n == 0 || n > 32 || (n & (n - 1)) != 0)
            expected = 0;
         else if (flags_set[flags] == 1)
            expected = 0;
         else if (n == 2)
            expected = 0; /* v10 没有 2 采样 */
         else
            expected = (n == 4 || n == 8 || n == 16) ? 1 : 0;

         levels = 0xdeadbeef;
         d3d12_format_check_multisample_quality_levels(
            hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, n,
            (D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS)flags_set[flags],
            &levels);
         CHECK(levels == expected);
      }
   }
   CHECK(strstr(sink_buf, "v10 (Mali-G610) has no 2-sample counts") != NULL);

   /* 架构不是 v10 时 2 采样由采样数掩码回答：假后端交回 2 采样位，回答 1。 */
   dev.arch_funcs = d3d12_arch_get(D3D12_ARCH_V12);
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 2,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 1);
   dev.arch_funcs = NULL;
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 2,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 1);
}

/* 族内取交集：一行答复按族逐个查询成员，每个成员只查一次（五档采样数都由这一次
 * 的特性求出）。R16G16B16A16 族有六个成员：有类型成员先查自己一次，再查族内六个
 * 成员，最后为顶点缓冲位查一次取数格式，共 8 次；无类型母格式没有取数格式，查
 * 自己一次加六个成员，共 7 次（多重采样质量要族内交集，因此格式支持也查族内）；
 * 先问多重采样质量时同一行同样是 7 次。每组换一台新设备。 */
static void
case_family_queries(void)
{
   UINT support;
   UINT levels;

   full_features();
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R16G16B16A16_TYPELESS,
                              &support);
   CHECK(d3d12_fake_backend_format_call_count() == 7);
   CHECK(d3d12_fake_backend_format_call(0)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_UNORM);
   CHECK(d3d12_fake_backend_format_call(2)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_FLOAT);

   full_features();
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R16G16B16A16_UNORM,
                              &support);
   /* 第一次是自己；其后是族内六个成员按名单顺序的资源格式（母格式与 UNORM
    * 成员的代表都是 UNORM）；最后一次是顶点缓冲位问的取数格式（与资源格式
    * 相同）。 */
   CHECK(d3d12_fake_backend_format_call_count() == 8);
   CHECK(d3d12_fake_backend_format_call(0)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_UNORM);
   CHECK(d3d12_fake_backend_format_call(1)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_UNORM);
   CHECK(d3d12_fake_backend_format_call(2)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_FLOAT);
   CHECK(d3d12_fake_backend_format_call(3)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_UNORM);
   CHECK(d3d12_fake_backend_format_call(4)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_UINT);
   CHECK(d3d12_fake_backend_format_call(5)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_SNORM);
   CHECK(d3d12_fake_backend_format_call(6)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_SINT);
   CHECK(d3d12_fake_backend_format_call(7)->pipe_format ==
         PIPE_FORMAT_R16G16B16A16_UNORM);

   full_features();
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R16G16B16A16_TYPELESS, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 1);
   CHECK(d3d12_fake_backend_format_call_count() == 7);
}

/* 顶点缓冲位的允许表：微软格式支持表 Input Assembler Vertex Buffer 一行的
 * 47 个取值（必需 44 个、可选 3 个），按 DXGI 取值升序，与实现里的表独立列出。 */
static const unsigned k_vertex_allowed[] = {
   2,  3,  4,  6,  7,  8,  10, 11, 12, 13, 14, 16, 17, 18, 24, 25, 26,
   28, 30, 31, 32, 34, 35, 36, 37, 38, 41, 42, 43, 49, 50, 51, 52, 54,
   56, 57, 58, 59, 61, 62, 63, 64, 85, 86, 87, 88, 115,
};

static bool
is_vertex_allowed(unsigned v)
{
   unsigned i;

   for (i = 0; i < sizeof(k_vertex_allowed) / sizeof(k_vertex_allowed[0]);
        i++) {
      if (k_vertex_allowed[i] == v)
         return true;
   }
   return false;
}

/* 经入口查一次格式支持。 */
static UINT
query_support(DXGI_FORMAT format)
{
   UINT support = 0xdeadbeef;

   d3d12_format_check_support(hdevice, format, &support);
   return support;
}

/* 顶点缓冲位经入口的回答：假后端的缓冲特性含 VERTEX_BUFFER 时恰好在允许表的
 * 47 个取值上为 1（29、65、67 为 0），问的是取数格式（88 问 B8G8R8_UNORM）；
 * 缓冲特性不含 VERTEX_BUFFER 时 47 个取值的位都为 0，其余位不变。 */
static void
case_vertex_buffer_entry(void)
{
   static const unsigned disallowed[] = { 29, 65, 67 };
   UINT without_vb[2];
   UINT with_vb[2];
   UINT support;
   unsigned v;
   int n;
   int i;

   full_features();
   for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
      support = query_support((DXGI_FORMAT)v);
      CHECK(((support & D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) != 0) ==
            is_vertex_allowed(v));
   }
   /* 允许表以外的具名取值（29 sRGB 视图、65、67）位为 0。 */
   for (i = 0; i < (int)(sizeof(disallowed) / sizeof(disallowed[0])); i++) {
      support = query_support((DXGI_FORMAT)disallowed[i]);
      CHECK((support & D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) == 0);
   }

   /* 顶点缓冲位按取数格式问后端：88 的取数格式是 B8G8R8_UNORM，一次；资源
    * 格式（B8G8R8X8_UNORM）与族内代表的查询不问它。 */
   full_features();
   support = query_support(DXGI_FORMAT_B8G8R8X8_UNORM);
   n = 0;
   for (i = 0; i < d3d12_fake_backend_format_call_count(); i++) {
      if (d3d12_fake_backend_format_call(i)->pipe_format ==
          PIPE_FORMAT_B8G8R8_UNORM)
         n++;
   }
   CHECK(n == 1);
   CHECK((support & D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) != 0);

   /* 87：取数格式与资源格式相同，记录里有 B8G8R8A8_UNORM。 */
   full_features();
   support = query_support(DXGI_FORMAT_B8G8R8A8_UNORM);
   n = 0;
   for (i = 0; i < d3d12_fake_backend_format_call_count(); i++) {
      if (d3d12_fake_backend_format_call(i)->pipe_format ==
          PIPE_FORMAT_B8G8R8A8_UNORM)
         n++;
   }
   CHECK(n >= 1);
   CHECK((support & D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) != 0);

   /* 缓冲特性不含 VERTEX_BUFFER：全部取值的位都为 0，其余位与含顶点位的回答
    * 相同（28 与 88 各差一位）。 */
   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_format_features(
      FULL_OPTIMAL, FULL_OPTIMAL,
      FULL_BUFFER & ~(uint64_t)D3D12_FORMAT_FEATURE_VERTEX_BUFFER,
      FULL_SAMPLES);
   fresh_device();
   without_vb[0] = query_support(DXGI_FORMAT_R8G8B8A8_UNORM);
   without_vb[1] = query_support(DXGI_FORMAT_B8G8R8X8_UNORM);
   for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
      support = query_support((DXGI_FORMAT)v);
      CHECK((support & D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) == 0);
   }

   d3d12_fake_backend_reset();
   d3d12_fake_backend_set_format_features(FULL_OPTIMAL, FULL_OPTIMAL,
                                          FULL_BUFFER, FULL_SAMPLES);
   fresh_device();
   with_vb[0] = query_support(DXGI_FORMAT_R8G8B8A8_UNORM);
   with_vb[1] = query_support(DXGI_FORMAT_B8G8R8X8_UNORM);
   for (i = 0; i < 2; i++) {
      CHECK((with_vb[i] & D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) != 0);
      CHECK((with_vb[i] & ~(UINT)D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER) ==
            without_vb[i]);
   }
}

/* 参照：缺省层级下一个格式报不报 TILED，按 d3d12_reserved_format_tiled 的规则
 * 独立写：二维平铺块形状成立（d3d12_tile_shape 已排除视频格式、带模板的两族、
 * 96 位格式与没有块字节数的格式），有资源格式（颜色一侧优先，没有时取深度一侧），
 * 且假后端交回的块尺寸等于标准块尺寸。假后端缺省交回 128×128，只有每像素 4 字节
 * 的非压缩格式相等。 */
static bool
ref_tiled(DXGI_FORMAT format, uint32_t backend_width, uint32_t backend_height)
{
   struct d3d12_tile_shape_info shape;
   enum pipe_format pipe;

   if (!d3d12_tile_shape(format, 1u, D3D12DDI_RT_TEXTURE2D, &shape, NULL))
      return false;
   pipe = d3d12_format_resource_pipe(format, false);
   if (pipe == PIPE_FORMAT_NONE)
      pipe = d3d12_format_resource_pipe(format, true);
   return pipe != PIPE_FORMAT_NONE && shape.width == backend_width &&
          shape.height == backend_height && shape.depth == 1u;
}

/* 全部 DXGI 取值（0～191 与表外的数）逐个走一遍格式支持。tiled 为假时在层级 0
 * 下运行，TILED 与视频位、CAPTURE 一样一律不报；为真时在缺省层级 1 下运行，TILED
 * 按 ref_tiled 报，其余不变式相同，无类型母格式另可报 TILED。 */
static void
case_dxgi_all(bool tiled)
{
   static const unsigned outside[] = { 192, 255, 1000, 0x7fffffffu,
                                       0xffffffffu };
   const UINT forbidden =
      D3D12DDI_FORMAT_SUPPORT_DECODER_OUTPUT |
      D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT |
      D3D12DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT |
      D3D12DDI_FORMAT_SUPPORT_CAPTURE |
      D3D12DDI_FORMAT_SUPPORT_VIDEO_ENCODER |
      (tiled ? 0u : (UINT)D3D12DDI_FORMAT_SUPPORT_TILED);
   /* 无类型母格式可报的位：按格式回答的两位，缺省层级下另有 TILED。 */
   const UINT typeless_bits =
      D3D12DDI_FORMAT_SUPPORT_DISPLAY |
      D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY |
      (tiled ? (UINT)D3D12DDI_FORMAT_SUPPORT_TILED : 0u);
   unsigned tiled_count = 0;
   /* 翻页模型交换链的四种缓冲格式与两个 _SRGB 视图：只有这六个报 DISPLAY。数值
    * 与开发板实测的格式号相同（10、24、28、29、87、91）。 */
   static const unsigned displayable[] = { 10, 24, 28, 29, 87, 91 };
   /* MULTIPLANE_OVERLAY 的三族九个成员：R8G8B8A8（27、28、29）、B8G8R8A8（90、
    * 87、91）与 B8G8R8X8（92、88、93）。 */
   static const unsigned overlayable[] = { 27, 28, 29, 87, 88, 90, 91, 92, 93 };
   unsigned v;

   full_features();
   if (tiled)
      CHECK(d3d12_reserved_tiled_tier(&dev) == D3D12DDI_TILED_RESOURCES_TIER_1);
   for (v = 0; v <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM; v++) {
      DXGI_FORMAT format = (DXGI_FORMAT)v;
      bool has_resource =
         d3d12_format_resource_pipe(format, false) != PIPE_FORMAT_NONE ||
         (d3d12_format_support_depth_stencil_bindable(format) &&
          d3d12_format_resource_pipe(format, true) != PIPE_FORMAT_NONE);
      bool display = false;
      bool overlay = false;
      unsigned d;
      UINT support = 0xdeadbeef;

      for (d = 0; d < sizeof(displayable) / sizeof(displayable[0]); d++) {
         if (v == displayable[d])
            display = true;
      }
      for (d = 0; d < sizeof(overlayable) / sizeof(overlayable[0]); d++) {
         if (v == overlayable[d])
            overlay = true;
      }
      d3d12_format_check_support(hdevice, format, &support);
      CHECK(support != 0xdeadbeef);
      CHECK((support & forbidden) == 0);
      if (tiled) {
         const bool want = ref_tiled(format, 128u, 128u);

         CHECK(((support & D3D12DDI_FORMAT_SUPPORT_TILED) != 0) == want);
         if (want)
            tiled_count++;
      }
      CHECK(((support & D3D12DDI_FORMAT_SUPPORT_DISPLAY) != 0) == display);
      CHECK(((support & D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY) != 0) ==
            overlay);
      if (format == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM) {
         CHECK(support == D3D12DDI_FORMAT_SUPPORT_NOT_SUPPORTED);
      } else if (!has_resource) {
         CHECK(support == 0);
      }
      /* 只作采样视图的深度视图：读深度分量的两个报 SHADER_SAMPLE 与
       * SHADER_GATHER；读模板分量的两个是整数，只报 SHADER_GATHER。 */
      if (format == DXGI_FORMAT_X24_TYPELESS_G8_UINT ||
          format == DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) {
         CHECK(support == D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER);
      } else if (d3d12_format_support_depth_view_only(format)) {
         CHECK(support == (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                           D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER));
      }
      /* 无类型母格式只报按格式回答的两位（缺省层级下另有 TILED）。 */
      if (d3d12_format_typeless(format))
         CHECK((support & ~typeless_bits) == 0);
      /* 整数格式（_UINT 与 _SINT）：假后端交回线性过滤位与混合位，回答仍不报
       * SHADER_SAMPLE 与 BLENDABLE。 */
      {
         enum pipe_format pipe = d3d12_format_to_pipe(format);

         if (pipe != PIPE_FORMAT_NONE && util_format_is_pure_integer(pipe)) {
            CHECK((support & (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                              D3D12DDI_FORMAT_SUPPORT_BLENDABLE)) == 0);
         }
      }
      /* 深度 DXGI 格式不报着色器用途。 */
      if (format == DXGI_FORMAT_D32_FLOAT || format == DXGI_FORMAT_D16_UNORM ||
          format == DXGI_FORMAT_D24_UNORM_S8_UINT ||
          format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT) {
         CHECK((support & (D3D12DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
                           D3D12DDI_FORMAT_SUPPORT_SHADER_GATHER |
                           D3D12DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD |
                           D3D12DDI_FORMAT_SUPPORT_UAV_WRITES |
                           D3D12DDI_FORMAT_SUPPORT_UAV_READS)) == 0);
         CHECK((support & D3D12DDI_FORMAT_SUPPORT_RENDERTARGET) != 0);
      }
   }
   for (v = 0; v < sizeof(outside) / sizeof(outside[0]); v++) {
      UINT support = 0xdeadbeef;

      d3d12_format_check_support(hdevice, (DXGI_FORMAT)outside[v], &support);
      CHECK(support == 0);
   }
   /* 缺省层级下确有格式报 TILED（规则不是恒假）。 */
   if (tiled)
      CHECK(tiled_count > 0);
}

/* 4. 开发板实测的格式查询原样输入：运行时建交换链缓冲时对 28、87、24、10、29、
 * 91 六个格式各查一次，回答是 0x2471f 与 0x2461f（两个 _SRGB 视图不报顶点缓冲
 * 位）。这两个值不含 DISPLAY 与 MULTIPLANE_OVERLAY（本模块不报这两位）；
 * B8G8R8A8 与 R8G8B8A8 两族的四个取值再加 0x208000，R10G10B10A2 与
 * R16G16B16A16_FLOAT 两个只加 DISPLAY。
 *
 * tiled 为真时在缺省层级 1 下运行：六个格式都能作平铺纹理，回答再加 TILED
 * （0x10000）。假后端按 PanVK 在 residencyStandard2DBlockShape 为真时的回答交回
 * 标准块尺寸：每像素 4 字节的五个格式 128×128，R16G16B16A16_FLOAT（8 字节）
 * 128×64。关键行记的是答复表里的值，不含 TILED（TILED 由入口按层级补上），两种
 * 层级下相同。 */
static void
case_board_formats(bool tiled)
{
   static const struct {
      unsigned format;
      UINT board;
      UINT added;
      uint32_t tile_width;
      uint32_t tile_height;
   } queried[] = {
      {28, 0x2471fu, D3D12DDI_FORMAT_SUPPORT_DISPLAY |
                     D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY, 128u, 128u},
      {87, 0x2471fu, D3D12DDI_FORMAT_SUPPORT_DISPLAY |
                     D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY, 128u, 128u},
      {24, 0x2471fu, D3D12DDI_FORMAT_SUPPORT_DISPLAY, 128u, 128u},
      {10, 0x2471fu, D3D12DDI_FORMAT_SUPPORT_DISPLAY, 128u, 64u},
      /* 两个 _SRGB 视图：开发板的回答没有顶点缓冲位（0x2471f 与 0x2461f 只差
       * 这一位）。 */
      {29, 0x2461fu, D3D12DDI_FORMAT_SUPPORT_DISPLAY |
                     D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY, 128u, 128u},
      {91, 0x2461fu, D3D12DDI_FORMAT_SUPPORT_DISPLAY |
                     D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY, 128u, 128u},
   };
   const UINT tiled_bit = tiled ? (UINT)D3D12DDI_FORMAT_SUPPORT_TILED : 0u;
   unsigned i;
   UINT support;

   full_features();
   sink_reset();
   for (i = 0; i < sizeof(queried) / sizeof(queried[0]); i++) {
      d3d12_fake_backend_set_sparse_format_props(
         true, queried[i].tile_width, queried[i].tile_height);
      /* 两个 _SRGB 视图的回答是 0x2461f：假后端对每个格式交回同一组特性，这里
       * 对这两个格式把缓冲组里的顶点缓冲位去掉再查，复现开发板的回答。 */
      d3d12_fake_backend_set_format_features(
         FULL_OPTIMAL, FULL_OPTIMAL,
         queried[i].board == 0x2461fu
            ? (FULL_BUFFER &
               ~(uint64_t)D3D12_FORMAT_FEATURE_VERTEX_BUFFER)
            : FULL_BUFFER,
         FULL_SAMPLES);
      support = 0xdeadbeef;
      d3d12_format_check_support(hdevice, (DXGI_FORMAT)queried[i].format,
                                 &support);
      CHECK(support == (queried[i].board | queried[i].added | tiled_bit));
      CHECK((support & ~(queried[i].added | tiled_bit)) == queried[i].board);
      CHECK((support & D3D12DDI_FORMAT_SUPPORT_DISPLAY) != 0);
      /* 同一格式再查一次：回答不变（取自答复表），关键行不再写。 */
      support = 0xdeadbeef;
      d3d12_format_check_support(hdevice, (DXGI_FORMAT)queried[i].format,
                                 &support);
      CHECK(support == (queried[i].board | queried[i].added | tiled_bit));
   }
   d3d12_fake_backend_set_sparse_format_props(true, 128u, 128u);
   /* 每个格式一行关键行（开发板实测的格式号与回答，加上本模块新报的两位）；
    * 详细开关关着，逐次的答复行不写。 */
   CHECK(sink_count("format caps: format 28: support 0x22c71f (without "
                    "video bits),") == 1);
   CHECK(sink_count("format caps: format 87: support 0x22c71f (without "
                    "video bits),") == 1);
   CHECK(sink_count("format caps: format 24: support 0x22471f (without "
                    "video bits),") == 1);
   CHECK(sink_count("format caps: format 10: support 0x22471f (without "
                    "video bits),") == 1);
   CHECK(sink_count("format caps: format 29: support 0x22c61f (without "
                    "video bits),") == 1);
   CHECK(sink_count("format caps: format 91: support 0x22c61f (without "
                    "video bits),") == 1);
   CHECK(sink_count("pfnCheckFormatSupport: format ") == 0);
}

/* 缺省层级下 TILED 按格式类别逐类核对（假后端的块尺寸按各格式的标准块尺寸设）：
 * 查一个格式，回答 TILED 位，并取最后一次稀疏格式查询的 pipe 格式（没有查询时
 * 为 PIPE_FORMAT_NONE）。 */
static bool
tiled_query(DXGI_FORMAT format, uint32_t tile_width, uint32_t tile_height,
            enum pipe_format *queried)
{
   UINT support = 0xdeadbeef;
   int i;

   full_features();
   d3d12_fake_backend_set_sparse_format_props(true, tile_width, tile_height);
   d3d12_format_check_support(hdevice, format, &support);
   *queried = PIPE_FORMAT_NONE;
   for (i = 0; i < d3d12_fake_backend_sparse_call_count(); i++) {
      const struct d3d12_fake_backend_sparse_call *c =
         d3d12_fake_backend_sparse_call(i);

      if (c != NULL && strcmp(c->name, "sparse:format_props") == 0)
         *queried = (enum pipe_format)c->format;
   }
   return support != 0xdeadbeef &&
          (support & D3D12DDI_FORMAT_SUPPORT_TILED) != 0;
}

static void
case_tiled_rules(void)
{
   enum pipe_format queried;
   UINT support;

   /* 无类型母格式：取族内代表去查，报 TILED；其余位仍只有按格式回答的两位。 */
   CHECK(tiled_query(DXGI_FORMAT_R8G8B8A8_TYPELESS, 128u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_R8G8B8A8_UNORM);
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R8G8B8A8_TYPELESS, &support);
   CHECK(support == (D3D12DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY |
                     D3D12DDI_FORMAT_SUPPORT_TILED));

   /* 能作颜色也能作深度的取值按颜色一侧查；深度 DXGI 格式按深度格式本身查。 */
   CHECK(tiled_query(DXGI_FORMAT_R32_TYPELESS, 128u, 128u, &queried));
   CHECK(queried == d3d12_format_resource_pipe(DXGI_FORMAT_R32_TYPELESS, false));
   CHECK(tiled_query(DXGI_FORMAT_R32_FLOAT, 128u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_R32_FLOAT);
   CHECK(tiled_query(DXGI_FORMAT_R16_UNORM, 256u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_R16_UNORM);
   CHECK(tiled_query(DXGI_FORMAT_D32_FLOAT, 128u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_Z32_FLOAT);
   CHECK(tiled_query(DXGI_FORMAT_D16_UNORM, 256u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_Z16_UNORM);

   /* 带模板的深度格式（两族全员）不报，也不问后端。 */
   CHECK(!tiled_query(DXGI_FORMAT_D24_UNORM_S8_UINT, 128u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_NONE);
   CHECK(!tiled_query(DXGI_FORMAT_R24G8_TYPELESS, 128u, 128u, &queried));
   CHECK(!tiled_query(DXGI_FORMAT_R24_UNORM_X8_TYPELESS, 128u, 128u, &queried));
   CHECK(!tiled_query(DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 128u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_NONE);

   /* 压缩格式：块尺寸与标准块尺寸相同时报（BC1 512×256、BC7 256×256），不同时
    * 不报。 */
   CHECK(tiled_query(DXGI_FORMAT_BC1_UNORM, 512u, 256u, &queried));
   CHECK(queried == PIPE_FORMAT_DXT1_RGBA);
   CHECK(tiled_query(DXGI_FORMAT_BC7_TYPELESS, 256u, 256u, &queried));
   CHECK(!tiled_query(DXGI_FORMAT_BC1_UNORM, 128u, 128u, &queried));

   /* 8 字节格式：后端交 128×64 时报，交 128×128（与标准块尺寸不同）时不报。 */
   CHECK(tiled_query(DXGI_FORMAT_R16G16B16A16_FLOAT, 128u, 64u, &queried));
   CHECK(!tiled_query(DXGI_FORMAT_R16G16B16A16_FLOAT, 128u, 128u, &queried));

   /* 视频格式（两平面与单平面打包）、96 位格式、UNKNOWN 不报，也不问后端。 */
   CHECK(!tiled_query(DXGI_FORMAT_NV12, 256u, 256u, &queried));
   CHECK(queried == PIPE_FORMAT_NONE);
   CHECK(!tiled_query(DXGI_FORMAT_YUY2, 128u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_NONE);
   CHECK(!tiled_query(DXGI_FORMAT_R32G32B32_FLOAT, 128u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_NONE);
   CHECK(!tiled_query(DXGI_FORMAT_UNKNOWN, 128u, 128u, &queried));
   CHECK(queried == PIPE_FORMAT_NONE);

   /* 后端对格式回答不支持时不报。 */
   full_features();
   d3d12_fake_backend_set_sparse_format_props(false, 0u, 0u);
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
   CHECK(support != 0xdeadbeef &&
         (support & D3D12DDI_FORMAT_SUPPORT_TILED) == 0);
   d3d12_fake_backend_set_sparse_format_props(true, 128u, 128u);
}

/* 全部 DXGI 取值 × 采样数 0～33 × 质量标志 0、1、2。 */
static void
case_quality_all(void)
{
   static const unsigned outside[] = { 192, 255, 1000, 0x7fffffffu,
                                       0xffffffffu };
   static const unsigned flags_set[] = { 0, 1, 2 };
   unsigned index;
   unsigned total = (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM + 1 +
                    (unsigned)(sizeof(outside) / sizeof(outside[0]));
   unsigned n;
   unsigned f;

   full_features();
   for (index = 0; index < total; index++) {
      DXGI_FORMAT format =
         index <= (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM
            ? (DXGI_FORMAT)index
            : (DXGI_FORMAT)outside[index -
                                   ((unsigned)DXGI_FORMAT_A4B4G4R4_UNORM + 1)];
      bool has_resource =
         d3d12_format_resource_pipe(format, false) != PIPE_FORMAT_NONE ||
         (d3d12_format_support_depth_stencil_bindable(format) &&
          d3d12_format_resource_pipe(format, true) != PIPE_FORMAT_NONE);
      bool view_only = d3d12_format_support_depth_view_only(format);

      for (f = 0; f < 3; f++) {
         for (n = 0; n <= 33; n++) {
            unsigned expected;
            UINT levels = 0xdeadbeef;

            if (n == 1)
               expected = 1;
            else if (n == 0 || n > 32 || (n & (n - 1)) != 0)
               expected = 0;
            else if (flags_set[f] == 1)
               expected = 0;
            else if (format == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM ||
                     view_only || !has_resource)
               expected = 0;
            else if (n == 2)
               expected = 0; /* v10 没有 2 采样 */
            else
               expected = (n == 4 || n == 8 || n == 16) ? 1 : 0;

            d3d12_format_check_multisample_quality_levels(
               hdevice, format, n,
               (D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS)flags_set[f],
               &levels);
            CHECK(levels == expected);
         }
      }
   }
}

/* ---- 答复表：与逐次计算等价、缓存、开发板实测输入的日志 ---------------------- */

/* 假后端按 pipe 格式改写特性：按 pipe 格式号除以 5 的余数分五类，让同族成员的
 * 答案不同（族内交集因此不等于单个格式的答案），也让顶点缓冲、线性过滤与存储
 * 图像位随格式变化。 */
static void
varied_features(uint32_t pipe_format, struct d3d12_format_features *f)
{
   switch (pipe_format % 5u) {
   case 1:
      f->sample_counts &= ~0x8u; /* 没有 8 采样 */
      break;
   case 2:
      f->optimal_tiling &= ~(D3D12_FORMAT_FEATURE_COLOR_ATTACHMENT |
                             D3D12_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT);
      break;
   case 3:
      f->sample_counts = 0x1u;
      f->buffer &= ~D3D12_FORMAT_FEATURE_VERTEX_BUFFER;
      break;
   case 4:
      f->optimal_tiling &= ~(D3D12_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR |
                             D3D12_FORMAT_FEATURE_STORAGE_IMAGE);
      f->sample_counts &= ~0x2u; /* 没有 2 采样 */
      break;
   default:
      break;
   }
}

/* 参照：假后端对一个 pipe 格式交回的特性（同 full_features 加 varied_features）。 */
static struct d3d12_format_features
ref_features(enum pipe_format pipe)
{
   struct d3d12_format_features f = { .optimal_tiling = FULL_OPTIMAL,
                                      .linear_tiling = FULL_OPTIMAL,
                                      .buffer = FULL_BUFFER,
                                      .sample_counts = FULL_SAMPLES };

   varied_features((uint32_t)pipe, &f);
   return f;
}

/* 参照：一个格式的两组特性，按逐次计算的规则独立写出。颜色组取颜色资源格式，
 * 两平面视频格式另并进各平面视图格式的最优 tiling 特性（候选同 vkd3d-proton 的
 * vk_format_features_castable 对 NV12、P010 并入的格式）；能绑深度模板的格式另取
 * 深度资源格式，与颜色资源格式相同时等于颜色组。没有资源格式时两组为零。 */
static void
ref_query(DXGI_FORMAT format, struct d3d12_format_features *color,
          struct d3d12_format_features *depth)
{
   static const DXGI_FORMAT views[] = {
      DXGI_FORMAT_R8_UNORM,     DXGI_FORMAT_R8_UINT,
      DXGI_FORMAT_R8G8_UNORM,   DXGI_FORMAT_R8G8_UINT,
      DXGI_FORMAT_R16_UNORM,    DXGI_FORMAT_R16_UINT,
      DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_UINT,
      DXGI_FORMAT_R32_UINT,
   };
   enum pipe_format color_pipe = d3d12_format_resource_pipe(format, false);
   enum pipe_format depth_pipe =
      d3d12_format_support_depth_stencil_bindable(format)
         ? d3d12_format_resource_pipe(format, true)
         : PIPE_FORMAT_NONE;
   unsigned i;

   memset(color, 0, sizeof(*color));
   memset(depth, 0, sizeof(*depth));
   if (color_pipe != PIPE_FORMAT_NONE) {
      *color = ref_features(color_pipe);
      if (d3d12_format_is_video_planar(format)) {
         for (i = 0; i < sizeof(views) / sizeof(views[0]); i++) {
            enum pipe_format pipe = d3d12_format_to_pipe(views[i]);

            if (d3d12_format_video_plane(format, views[i]) < 0 ||
                pipe == PIPE_FORMAT_NONE)
               continue;
            color->optimal_tiling |= ref_features(pipe).optimal_tiling;
         }
      }
   }
   if (depth_pipe != PIPE_FORMAT_NONE)
      *depth = depth_pipe == color_pipe ? *color : ref_features(depth_pipe);
}

/* 参照：按一个采样数单独查一遍族内成员、取交集（逐个采样数查询的做法）。 */
static unsigned
ref_family(DXGI_FORMAT format, unsigned samples)
{
   struct d3d12_format_family_info family;
   struct d3d12_format_features color;
   struct d3d12_format_features depth;
   unsigned answers[8];
   unsigned n = 0;
   unsigned i;

   d3d12_format_family(format, &family);
   if (family.id == D3D12_FORMAT_FAMILY_NONE) {
      ref_query(format, &color, &depth);
      return d3d12_format_multisample_level(&color, &depth, samples);
   }
   for (i = 0; i < family.member_count && n < 8; i++) {
      DXGI_FORMAT member = family.members[i];

      if (member == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM ||
          d3d12_format_support_depth_view_only(member))
         continue;
      ref_query(member, &color, &depth);
      answers[n++] = d3d12_format_multisample_level(&color, &depth, samples);
   }
   return d3d12_format_multisample_levels_intersect(answers, n);
}

/* 参照：多重采样质量入口的判定次序（模块文档 design.md 的"多重采样质量"）。 */
static unsigned
ref_quality(DXGI_FORMAT format, unsigned samples, unsigned flags, bool v10)
{
   bool has_resource =
      d3d12_format_resource_pipe(format, false) != PIPE_FORMAT_NONE ||
      (d3d12_format_support_depth_stencil_bindable(format) &&
       d3d12_format_resource_pipe(format, true) != PIPE_FORMAT_NONE);

   if (samples == 1)
      return 1;
   if (samples == 0 || samples > 32 || (samples & (samples - 1)) != 0)
      return 0;
   if ((flags & D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_TILED_RESOURCE) != 0)
      return 0;
   if (format == DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM ||
       d3d12_format_support_depth_view_only(format) || !has_resource)
      return 0;
   if (samples == 2 && v10)
      return 0;
   return ref_family(format, samples);
}

/* 参照：格式支持位。两个多重采样位按 4 采样的族内交集；顶点缓冲位按取数格式的
 * 缓冲特性；逻辑运算位按假后端交回的图形能力（缺省值，入口从同一处取）；视频位
 * 按本设备的三类判定（测试设备没有适配器，三类都不报）。 */
static UINT
ref_support(DXGI_FORMAT format)
{
   struct d3d12_format_features color;
   struct d3d12_format_features depth;
   struct d3d12_video_classes classes;
   enum pipe_format vertex = d3d12_format_vertex_pipe(format);
   bool ms_rt;
   bool vb;

   ref_query(format, &color, &depth);
   ms_rt = !d3d12_format_support_depth_view_only(format) &&
           !d3d12_format_typeless(format) && ref_family(format, 4) != 0;
   vb = vertex != PIPE_FORMAT_NONE &&
        (ref_features(vertex).buffer & D3D12_FORMAT_FEATURE_VERTEX_BUFFER) != 0;
   d3d12_video_caps_classes(&dev, &classes);
   return d3d12_format_support_bits(
             format, &color, &depth, ms_rt, vb,
             d3d12_fake_backend_default_gfx_caps().logic_op) |
          d3d12_format_support_video_bits(format, &classes);
}

/* 答复表与逐次计算等价：DXGI 格式号 0～191 与表外数 × 采样数 × 标志，v10 与 v12，
 * 先问格式支持与先问多重采样质量各一遍；每个格式查两轮，第一轮算出并记进表，
 * 第二轮取自表，两轮的答案都等于参照。 */
static void
case_answer_equivalence(void)
{
   static const unsigned outside[] = { 192, 255, 1000, 0x7fffffffu,
                                       0xffffffffu };
   static const unsigned samples[] = { 0, 1, 2, 3, 4, 5, 8, 16, 31, 32, 33 };
   static const unsigned flags_set[] = {
      0, D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_TILED_RESOURCE,
   };
   static const unsigned archs[] = { D3D12_ARCH_V10, D3D12_ARCH_V12 };
   const unsigned in_table = (unsigned)DXGI_FORMAT_A4B4G4R4_UNORM + 1;
   const unsigned total =
      in_table + (unsigned)(sizeof(outside) / sizeof(outside[0]));
   unsigned mismatches = 0;
   unsigned a;
   unsigned order;

   for (a = 0; a < sizeof(archs) / sizeof(archs[0]); a++) {
      for (order = 0; order < 2; order++) {
         unsigned index;

         full_features();
         d3d12_fake_backend_set_format_fn(varied_features);
         dev.arch_funcs = d3d12_arch_get(archs[a]);
         for (index = 0; index < total; index++) {
            DXGI_FORMAT format =
               index < in_table ? (DXGI_FORMAT)index
                                : (DXGI_FORMAT)outside[index - in_table];
            UINT want_support = ref_support(format);
            unsigned round;

            for (round = 0; round < 2; round++) {
               unsigned step;

               for (step = 0; step < 2; step++) {
                  unsigned s;
                  unsigned f;

                  if (step == order) {
                     UINT support = 0xdeadbeef;

                     d3d12_format_check_support(hdevice, format, &support);
                     if (support != want_support) {
                        if (mismatches == 0)
                           fprintf(stderr,
                                   "support mismatch: arch %u format %u "
                                   "round %u got 0x%x want 0x%x\n",
                                   archs[a], (unsigned)format, round,
                                   (unsigned)support, (unsigned)want_support);
                        mismatches++;
                     }
                     continue;
                  }
                  for (f = 0; f < sizeof(flags_set) / sizeof(flags_set[0]);
                       f++) {
                     for (s = 0; s < sizeof(samples) / sizeof(samples[0]);
                          s++) {
                        UINT levels = 0xdeadbeef;
                        unsigned want = ref_quality(
                           format, samples[s], flags_set[f],
                           archs[a] == D3D12_ARCH_V10);

                        d3d12_format_check_multisample_quality_levels(
                           hdevice, format, samples[s],
                           (D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAGS)
                              flags_set[f],
                           &levels);
                        if (levels != want) {
                           if (mismatches == 0)
                              fprintf(stderr,
                                      "quality mismatch: arch %u format %u "
                                      "samples %u flags 0x%x round %u got %u "
                                      "want %u\n",
                                      archs[a], (unsigned)format, samples[s],
                                      flags_set[f], round, (unsigned)levels,
                                      want);
                           mismatches++;
                        }
                     }
                  }
               }
            }
         }
      }
   }
   CHECK(mismatches == 0);
   d3d12_fake_backend_set_format_fn(NULL);
}

/* 答复表的缓存与失败：同一格式第二次查询（两个入口任一）不再调用后端；后端失败
 * 那一次回答 0、不记进表，下一次重新调用后端；表外的格式号每次都调用后端。 */
static void
case_answer_cache(void)
{
   UINT support;
   UINT levels;
   int calls;

   /* 先问格式支持：一行算出，之后两个入口都不再问后端。 */
   full_features();
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
   CHECK(d3d12_fake_backend_format_call_count() > 0);
   calls = d3d12_fake_backend_format_call_count();
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
   CHECK(support == 0x22c71fu);
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 1);
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 16,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 1);
   CHECK(d3d12_fake_backend_format_call_count() == calls);

   /* 先问多重采样质量：同样只算一次，格式支持随后取自表。 */
   full_features();
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R16G16B16A16_UNORM, 8,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 1);
   calls = d3d12_fake_backend_format_call_count();
   CHECK(calls == 8);
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R16G16B16A16_UNORM, &support);
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R16G16B16A16_UNORM, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 1);
   CHECK(d3d12_fake_backend_format_call_count() == calls);

   /* 后端失败一次：这一次回答 0、不记进表；下一次重新问后端并回答 1。 */
   full_features();
   d3d12_fake_backend_fail_format_features(0, 1);
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 0);
   CHECK(d3d12_fake_backend_format_call_count() == 1);
   CHECK(dev.format_answers[DXGI_FORMAT_R8G8B8A8_UNORM].state == 0);
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 1);
   CHECK(d3d12_fake_backend_format_call_count() > 1);
   calls = d3d12_fake_backend_format_call_count();
   d3d12_format_check_multisample_quality_levels(
      hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(d3d12_fake_backend_format_call_count() == calls);

   /* 族内成员失败：第 1 次查询（格式自身）成功，第 2 次（族内第一个成员）失败。
    * 这一次格式支持不报两个多重采样位（0x8 与 0x10，与族内交集失败时相同），
    * 也不记进表；下一次重算并报出。 */
   full_features();
   d3d12_fake_backend_fail_format_features(1, 1);
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
   CHECK(support == (0x22c71fu & ~0x18u));
   CHECK(dev.format_answers[DXGI_FORMAT_R8G8B8A8_UNORM].state == 0);
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
   CHECK(support == 0x22c71fu);
   CHECK(dev.format_answers[DXGI_FORMAT_R8G8B8A8_UNORM].state == 2);

   /* 格式自身第一次查询失败：格式支持回答 0，不判视频位（查询失败即返回）。
    * 是否判过视频位按三类判定那一行的计数核对：三类判定每次调用都登记"video
    * verdict <设备>"一键，这里用 d3d12_log_count 读计数（读一次自身加 1）。用视频
    * 格式 NV12，失败时不判、成功时判一次。 */
   {
      char verdict_key[64];
      unsigned long before;
      unsigned long after;

      full_features();
      snprintf(verdict_key, sizeof(verdict_key), "video verdict %p",
               (void *)&dev);
      before = d3d12_log_count("video_verdict_for_device", verdict_key);
      d3d12_fake_backend_fail_format_features(0, 1);
      support = 0xdeadbeef;
      d3d12_format_check_support(hdevice, DXGI_FORMAT_NV12, &support);
      CHECK(support == 0);
      CHECK(d3d12_fake_backend_format_call_count() == 1);
      CHECK(dev.format_answers[DXGI_FORMAT_NV12].state == 0);
      after = d3d12_log_count("video_verdict_for_device", verdict_key);
      CHECK(after == before + 1);
      /* 下一次查到：普通位不为 0，三类判定判一次。 */
      support = 0xdeadbeef;
      d3d12_format_check_support(hdevice, DXGI_FORMAT_NV12, &support);
      CHECK(support != 0 && support != 0xdeadbeef);
      CHECK(dev.format_answers[DXGI_FORMAT_NV12].state == 2);
      before = after;
      after = d3d12_log_count("video_verdict_for_device", verdict_key);
      CHECK(after == before + 2);
   }

   /* 表外的格式号不进表，每次照逐次计算：192 以上没有资源格式，两个入口都回答
    * 0，不问后端。 */
   full_features();
   support = 0xdeadbeef;
   d3d12_format_check_support(hdevice, (DXGI_FORMAT)192, &support);
   CHECK(support == 0);
   levels = 0xdeadbeef;
   d3d12_format_check_multisample_quality_levels(
      hdevice, (DXGI_FORMAT)0xffffffffu, 4,
      D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
   CHECK(levels == 0);
   CHECK(d3d12_fake_backend_format_call_count() == 0);
}

/* 开发板实测输入：运行时建设备后按格式号逐个查采样数 2～31（标志 0x0），开发板
 * 那一轮的第一个格式是 1。v10 上 2 采样回答 0 并写一次原因行，3 回答 0，4 回答 1
 * （假后端给出 4 采样时）；格式 28 的 2、4、8、16、31 采样回答 0、1、1、1、0，
 * 格式 45 的 4、8、16 采样回答 1（开发板实测）。同一组查询运行两轮：详细开关关着时
 * 整段只有格式 1 的一行关键行与一行原因行，没有逐次答复行；详细开关开着时每次
 * 查询一行详细行。最后核对汇总行里没有逐次答复的键。 */
static void
board_round(unsigned *wrong)
{
   static const struct {
      unsigned format;
      unsigned samples;
      unsigned want;
   } board[] = {
      { 28, 2, 0 }, { 28, 4, 1 }, { 28, 8, 1 }, { 28, 16, 1 }, { 28, 31, 0 },
      { 45, 4, 1 }, { 45, 8, 1 }, { 45, 16, 1 },
   };
   unsigned n;
   unsigned i;

   for (n = 2; n <= 31; n++) {
      UINT levels = 0xdeadbeef;
      unsigned want = (n == 4 || n == 8 || n == 16) ? 1 : 0;

      d3d12_format_check_multisample_quality_levels(
         hdevice, DXGI_FORMAT_R32G32B32A32_TYPELESS, n,
         D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
      if (levels != want)
         (*wrong)++;
   }
   for (i = 0; i < sizeof(board) / sizeof(board[0]); i++) {
      UINT levels = 0xdeadbeef;

      d3d12_format_check_multisample_quality_levels(
         hdevice, (DXGI_FORMAT)board[i].format, board[i].samples,
         D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
      if (levels != board[i].want)
         (*wrong)++;
   }
}

static void
case_board_quality_log(void)
{
   unsigned wrong = 0;

   /* 日志模块从头开始（登记表清空），本组的关键行与原因行都是第一次。 */
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
   d3d12_log_reset_for_test();
   full_features();
   sink_reset();
   board_round(&wrong);
   board_round(&wrong);
   CHECK(wrong == 0);
   CHECK(sink_count(" K format caps: format 1: support 0x0 (without video bits), "
                    "quality levels 2:1 4:1 8:1 16:1 32:0 (device ") == 1);
   CHECK(sink_count("format caps: format 28:") == 1);
   CHECK(sink_count("format caps: format 45:") == 1);
   CHECK(sink_count(" K pfnCheckMultisampleQualityLevels: format 1 samples 2 "
                    "flags 0x0 -> 0: v10 (Mali-G610) has no 2-sample counts "
                    "(1, 4, 8 and 16 are answered)") == 1);
   CHECK(sink_count("v10 (Mali-G610) has no 2-sample counts") == 1);
   CHECK(sink_count("pfnCheckMultisampleQualityLevels: format 1 samples 4 ") ==
         0);
   CHECK(sink_count(" V ") == 0);

   /* 汇总：逐次的答复不登记键，汇总行里没有 pfnCheckMultisampleQualityLevels 的
    * 键；本模块计数大于 1 的键只有 v10 的原因键（两轮各查两次 2 采样）。 */
   sink_reset();
   d3d12_log_summary("test");
   CHECK(sink_count("pfnCheckMultisampleQualityLevels:") == 0);
   CHECK(sink_count("format caps:") == 0);
   CHECK(sink_count("d3d12_format_check_multisample_quality_levels:v10 two "
                    "samples x4") == 1);
   /* 逐次答复键（入口名加"格式:采样数:标志"）没有登记过：这里第一次登记，
    * 计数为 1。 */
   CHECK(d3d12_log_count("pfnCheckMultisampleQualityLevels", "1:4:0") == 1);

   /* 详细开关开着：每次查询一行详细行，关键行仍是每个格式一行（日志模块已清空，
    * 这一轮的关键行又是第一次）。 */
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   d3d12_log_reset_for_test();
   full_features();
   sink_reset();
   board_round(&wrong);
   board_round(&wrong);
   CHECK(wrong == 0);
   CHECK(sink_count(" V pfnCheckMultisampleQualityLevels: format 1 samples ") ==
         60);
   CHECK(sink_count(" V pfnCheckMultisampleQualityLevels: format 28 samples ") ==
         10);
   CHECK(sink_count(" V pfnCheckMultisampleQualityLevels: format 1 samples 4 "
                    "flags 0x0 -> 1") == 2);
   CHECK(sink_count(" K format caps: format 1:") == 1);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
   d3d12_log_reset_for_test();
}

int
main(void)
{
   /* 层级 0 一组：TILED 不报、平铺多重采样质量档为 0，各组的回答与平铺资源接入
    * 之前逐项相同。假后端报稀疏特性，开关未设时设备的层级判为 1，因此这一组设
    * 开关 0。平铺质量档按层级的回答由 d3d12_reserved_test 核对。 */
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", "0");
   d3d12_log_set_sink(sink_collect, NULL);

   /* 开发板实测的六个格式先查：关键行只写第一次，后面几组查到的同一格式不再写
    * 行，因此这一组排在最前。 */
   case_board_formats(false);
   case_pure();
   case_bits();
   case_logic_op();
   case_reference_rules();
   case_video_bits();
   case_video_plan();
   case_video_entry();
   case_bgrx_entry();
   case_entries();
   case_samples();
   case_family_queries();
   case_vertex_buffer_entry();
   case_dxgi_all(false);
   case_quality_all();
   case_answer_equivalence();
   case_answer_cache();
   /* 这一组清空日志模块的状态，排在层级 0 一组的最后。 */
   case_board_quality_log();

   /* 缺省层级（开关不设，层级 1）：上一组清空了日志模块的状态，开发板实测的六个
    * 格式的关键行在这里又是第一次，因此这一组排在本段最前。 */
   SetEnvironmentVariableA("RK_D3D12_TILED_TIER", NULL);
   case_board_formats(true);
   case_tiled_rules();
   case_dxgi_all(true);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_format_support_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
