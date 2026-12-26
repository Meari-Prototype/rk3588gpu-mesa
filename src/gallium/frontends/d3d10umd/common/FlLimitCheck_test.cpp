/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * FlLimitCheck_test.cpp --
 *    必需能力自查纯逻辑的 PC 单测（FlLimitCheck.h）。
 *
 *    输入分三部分：
 *      1. 按 panfrost 屏的代码算出的快照（Mali-G610，arch 10）。取值来自
 *         pan_screen.c 的 max_texture_* / max_render_targets / max_viewports /
 *         max_texture_anisotropy / max_stream_output_buffers 赋值；
 *         max_render_targets = 8 由 pan_model.c 的 32768 字节分块缓冲经
 *         pan_get_max_cbufs 算出。计算上限来自 pan_compute_caps.h，格式结论
 *         来自 pan_format.c 里 BPTC 与 16 位格式行的绑定与纹理特性位。开发板
 *         尚无整份快照，这里写的是"按代码算出"。BPTC 的四项按开发板纹理特性
 *         寄存器的原值 0xc1ffff9e 的第 14、15、16 位求出。max_viewports 在
 *         v10 且几何模拟开着时报 16，RK_GS=0 时报 1（pan_screen.c）。
 *      2. 软件屏的快照：外壳与域阶段为 0，没有强制采样数的私有入口。
 *      3. 每一项取门槛与门槛减一的快照：由一份全部满足 11_1 的快照逐项改动
 *         一项得到，核对报出的第一条不满足项、要求值与实际值。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_fl_limit。只包含
 *    FlLimitCheck.h，不依赖 WDK、D3D、gallium 与 meson 的其它目标。
 *
 *    缺省改档的部分：ModeFor 按测试开关与预核结论给出模式；HighestReportedFor
 *    取 min(11_1, 关闭开关的上限, 预核结论)，测试模式只免预核、关闭开关的上限
 *    仍压着它；DecideLevels 把模式、最终最高档与报告的档一处算出（适配器只调它），
 *    BuildVerdictFor 接拒建判定。
 * 文档：D11-FL-LIMIT
 */

#include "FlLimitCheck.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_flcheck;

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

/* 开发板 Mali-G610 的纹理特性寄存器原值（开发板实测）：第 14、15、16 位为 1
 * （BC6H UF16、BC6H SF16、BC7 UNORM）。 */
static const unsigned BOARD_TEXFEAT = 0xc1ffff9eu;

/* 全部满足 11_1 的快照。每一项都取门槛值；改一项即得门槛减一的用例。 */
static ScreenSnapshot
PerfectSnapshot(void)
{
   ScreenSnapshot s = {};

   /* pan_screen.c：PAN_MAX_MIP_LEVELS 为 15，2D 边长 1 << 14 = 16384，
    * 3D 与立方的级数都是 15；数组层数 2048；渲染目标 8；各向异性 16；
    * 流输出缓冲 4。 */
   s.max_texture_2d_size = 16384;
   s.max_texture_cube_levels = 15;
   s.max_texture_3d_levels = 15;
   s.max_texture_array_layers = 2048;
   s.max_render_targets = 8;
   s.max_viewports = 16;
   s.max_texture_anisotropy = 16;
   s.max_stream_output_buffers = 4;

   /* pan_compute_caps.h：arch 10 每组 1024 个线程、共享内存 32768 字节；
    * pan_screen.c 的三个方向组数都是 65535。 */
   s.compute_max_threads_per_block = 1024;
   s.compute_max_local_size = 32768;
   for (unsigned d = 0; d < 3; ++d)
      s.compute_max_grid_size[d] = 65535;

   /* panfrost 的六个阶段都报 16384 条指令，顶点输入 32；图像与缓冲槽取
    * 11_1 的门槛。 */
   for (unsigned st = 0; st < STAGE_COUNT; ++st) {
      s.stage[st].max_instructions = 16384;
      s.stage[st].max_inputs = 32;
      s.stage[st].max_shader_images = 64;
      s.stage[st].max_shader_buffers = 32;
   }

   s.formats.bptc_bc6h_uf16_sample = true;
   s.formats.bptc_bc6h_sf16_sample = true;
   s.formats.bptc_bc7_unorm_sample = true;
   s.formats.bptc_bc7_unorm_srgb_sample = true;
   s.formats.rgba8_unorm_4x_rt = true;
   s.formats.rgba8_unorm_8x_rt = true;
   s.formats.rgba16f_4x_rt = true;
   s.formats.rgba16f_8x_rt = true;
   s.formats.rgba32f_4x_rt = true;
   s.formats.b5g6r5_unorm_4x_rt = true;
   s.formats.b5g6r5_unorm_8x_rt = true;
   s.formats.b5g6r5_unorm_sample = true;
   s.formats.b5g6r5_unorm_rt = true;
   s.formats.b5g6r5_unorm_blend = true;
   s.formats.b5g5r5a1_unorm_sample = true;
   s.formats.b4g4r4a4_unorm_sample = true;

   s.panfrost_force_samples = true;
   return s;
}

/* 按 panfrost 屏的代码算出的快照。tessellation 为假时外壳与域阶段不在
 * 阶段表里（max_instructions 为 0，panfrost_init_shader_caps 的 default
 * 分支跳过这两个阶段，图像与缓冲槽也保持 0）。几何着色器模拟开着时
 * allow_side_effects 含顶点、几何与（在场时）外壳、域四个阶段，六个在场的
 * 阶段都报 PIPE_MAX_SHADER_IMAGES = 64 与 PIPE_MAX_SHADER_BUFFERS = 32，
 * 两档的 uav 与 ctr 都过。 */
static ScreenSnapshot
G610Snapshot(bool tessellation)
{
   ScreenSnapshot s = PerfectSnapshot();

   for (unsigned st = 0; st < STAGE_COUNT; ++st) {
      s.stage[st].max_shader_images = 64;
      s.stage[st].max_shader_buffers = 32;
   }
   if (!tessellation) {
      s.stage[STAGE_TESS_CTRL].max_instructions = 0;
      s.stage[STAGE_TESS_EVAL].max_instructions = 0;
      s.stage[STAGE_TESS_CTRL].max_shader_images = 0;
      s.stage[STAGE_TESS_CTRL].max_shader_buffers = 0;
      s.stage[STAGE_TESS_EVAL].max_shader_images = 0;
      s.stage[STAGE_TESS_EVAL].max_shader_buffers = 0;
   }

   /* 假屏与真屏的格式结论都按开发板特性位：BC6H 与 BC7 四位为 1。 */
   const bool bptc_ok = (BOARD_TEXFEAT & (1u << 14)) != 0 &&
                        (BOARD_TEXFEAT & (1u << 15)) != 0 &&
                        (BOARD_TEXFEAT & (1u << 16)) != 0;
   s.formats.bptc_bc6h_uf16_sample = bptc_ok;
   s.formats.bptc_bc6h_sf16_sample = bptc_ok;
   s.formats.bptc_bc7_unorm_sample = bptc_ok;
   s.formats.bptc_bc7_unorm_srgb_sample = bptc_ok;
   return s;
}

static void
ExpectPass(const ScreenSnapshot &s, unsigned level)
{
   const LevelCheck c = CheckLevel(s, level);
   if (!c.pass) {
      fprintf(stderr, "FAIL level %u: expected pass, got item %s actual %u\n",
              level, ItemName(c.item), c.actual);
      g_failures++;
   }
}

/* required 为 0 表示本用例不核对要求值；检查表的每一项至少有一个用例给出它，
 * 核对日志要写的要求值与门槛一致。 */
static void
ExpectFail(const ScreenSnapshot &s, unsigned level, Item item, unsigned actual,
           unsigned stage = STAGE_NONE, const char *subject = NULL,
           unsigned required = 0)
{
   const LevelCheck c = CheckLevel(s, level);
   if (c.pass || c.item != item || c.actual != actual || c.stage != stage ||
       c.level != level || (required != 0 && c.required != required) ||
       (subject != NULL && strcmp(c.subject, subject) != 0)) {
      fprintf(stderr,
              "FAIL level %u: expected item %s actual %u required %u stage %u "
              "subject %s; got pass=%d item %s actual %u required %u stage %u "
              "subject %s\n",
              level, ItemName(item), actual, required, stage,
              subject != NULL ? subject : "(any)", c.pass, ItemName(c.item),
              c.actual, c.required, c.stage, c.subject);
      g_failures++;
   }
}

/* 三项纹理上限：2D、立方、3D 的边长由级数算出。 */
static void
TestTextureExtent(void)
{
   CHECK(TextureExtent(0) == 0);
   CHECK(TextureExtent(1) == 1);
   CHECK(TextureExtent(12) == 2048);
   CHECK(TextureExtent(15) == 16384);
   CHECK(TextureExtent(31) == 0x40000000u);
   CHECK(TextureExtent(32) == 0x80000000u);
   CHECK(TextureExtent(64) == 0x80000000u);
}

/* 每一项取门槛与门槛减一。门槛值下两档都过（PerfectSnapshot 已先核过），
 * 这里只核改一项后的第一条不满足项与日志要写的两个值。 */
static void
TestThresholds(void)
{
   ScreenSnapshot s = PerfectSnapshot();
   ExpectPass(s, LEVEL_11_0);
   ExpectPass(s, LEVEL_11_1);

   /* tex2d：2D 边长与立方边长各自判。 */
   s = PerfectSnapshot();
   s.max_texture_2d_size = 16383;
   ExpectFail(s, LEVEL_11_0, ITEM_TEX2D, 16383, STAGE_NONE,
              "max_texture_2d_size", REQ_TEXTURE_SIZE_2D);
   s = PerfectSnapshot();
   s.max_texture_cube_levels = 14;
   ExpectFail(s, LEVEL_11_0, ITEM_TEX2D, 8192, STAGE_NONE,
              "max_texture_cube_levels", REQ_TEXTURE_SIZE_2D);

   /* tex3d、layers。tex3d 的门槛 2048 是 12 级。 */
   s = PerfectSnapshot();
   s.max_texture_3d_levels = 11;
   ExpectFail(s, LEVEL_11_0, ITEM_TEX3D, 1024, STAGE_NONE,
              "max_texture_3d_levels", REQ_TEXTURE_SIZE_3D);
   s = PerfectSnapshot();
   s.max_texture_3d_levels = 12;
   ExpectPass(s, LEVEL_11_0);
   s = PerfectSnapshot();
   s.max_texture_array_layers = 2047;
   ExpectFail(s, LEVEL_11_0, ITEM_LAYERS, 2047, STAGE_NONE,
              "max_texture_array_layers", REQ_ARRAY_LAYERS);

   /* rt、vp、aniso、input、so。 */
   s = PerfectSnapshot();
   s.max_render_targets = 7;
   ExpectFail(s, LEVEL_11_0, ITEM_RT, 7, STAGE_NONE, "max_render_targets",
              REQ_RENDER_TARGETS);
   /* vp：11_0 与 11_1 都要求 16，取门槛减一与门槛。 */
   s = PerfectSnapshot();
   s.max_viewports = 15;
   ExpectFail(s, LEVEL_11_0, ITEM_VP, 15, STAGE_NONE, "max_viewports",
              REQ_VIEWPORTS);
   ExpectFail(s, LEVEL_11_1, ITEM_VP, 15, STAGE_NONE, "max_viewports",
              REQ_VIEWPORTS);
   s = PerfectSnapshot();
   s.max_viewports = 16;
   ExpectPass(s, LEVEL_11_0);
   ExpectPass(s, LEVEL_11_1);
   s = PerfectSnapshot();
   s.max_texture_anisotropy = 15;
   ExpectFail(s, LEVEL_11_0, ITEM_ANISO, 15, STAGE_NONE,
              "max_texture_anisotropy", REQ_ANISOTROPY);
   s = PerfectSnapshot();
   s.stage[STAGE_VERTEX].max_inputs = 31;
   ExpectFail(s, LEVEL_11_0, ITEM_INPUT, 31, STAGE_VERTEX, "max_inputs",
              REQ_INPUTS);
   s = PerfectSnapshot();
   s.max_stream_output_buffers = 3;
   ExpectFail(s, LEVEL_11_0, ITEM_SO, 3, STAGE_NONE,
              "max_stream_output_buffers", REQ_SO_BUFFERS);

   /* cs：三个上限各自判，每维组数逐维判。 */
   s = PerfectSnapshot();
   s.compute_max_threads_per_block = 1023;
   ExpectFail(s, LEVEL_11_0, ITEM_CS, 1023, STAGE_NONE,
              "max_threads_per_block", REQ_COMPUTE_THREADS);
   s = PerfectSnapshot();
   s.compute_max_local_size = 32767;
   ExpectFail(s, LEVEL_11_0, ITEM_CS, 32767, STAGE_NONE, "max_local_size",
              REQ_COMPUTE_LOCAL_SIZE);
   s = PerfectSnapshot();
   s.compute_max_grid_size[0] = 65534;
   ExpectFail(s, LEVEL_11_0, ITEM_CS, 65534, STAGE_NONE, "max_grid_size[0]",
              REQ_COMPUTE_GRID);
   s = PerfectSnapshot();
   s.compute_max_grid_size[1] = 65534;
   ExpectFail(s, LEVEL_11_0, ITEM_CS, 65534, STAGE_NONE, "max_grid_size[1]",
              REQ_COMPUTE_GRID);
   s = PerfectSnapshot();
   s.compute_max_grid_size[2] = 65534;
   ExpectFail(s, LEVEL_11_0, ITEM_CS, 65534, STAGE_NONE, "max_grid_size[2]",
              REQ_COMPUTE_GRID);

   /* stages：四个必需阶段各自判；顶点与像素阶段不在检查表里，为 0 不失败。
    * 门槛是 max_instructions > 0，四个必需阶段取 1 时通过。 */
   s = PerfectSnapshot();
   s.stage[STAGE_TESS_CTRL].max_instructions = 0;
   ExpectFail(s, LEVEL_11_0, ITEM_STAGES, 0, STAGE_TESS_CTRL,
              "max_instructions", 1);
   s = PerfectSnapshot();
   s.stage[STAGE_TESS_EVAL].max_instructions = 0;
   ExpectFail(s, LEVEL_11_0, ITEM_STAGES, 0, STAGE_TESS_EVAL,
              "max_instructions", 1);
   s = PerfectSnapshot();
   s.stage[STAGE_GEOMETRY].max_instructions = 0;
   ExpectFail(s, LEVEL_11_0, ITEM_STAGES, 0, STAGE_GEOMETRY,
              "max_instructions", 1);
   s = PerfectSnapshot();
   s.stage[STAGE_COMPUTE].max_instructions = 0;
   ExpectFail(s, LEVEL_11_0, ITEM_STAGES, 0, STAGE_COMPUTE,
              "max_instructions", 1);
   s = PerfectSnapshot();
   s.stage[STAGE_VERTEX].max_instructions = 0;
   s.stage[STAGE_FRAGMENT].max_instructions = 0;
   ExpectPass(s, LEVEL_11_0);
   ExpectPass(s, LEVEL_11_1);
   s = PerfectSnapshot();
   s.stage[STAGE_VERTEX].max_instructions = 0;
   s.stage[STAGE_FRAGMENT].max_instructions = 0;
   static const unsigned required_four[] = {
      STAGE_TESS_CTRL, STAGE_TESS_EVAL, STAGE_GEOMETRY, STAGE_COMPUTE,
   };
   for (unsigned i = 0; i < sizeof required_four / sizeof required_four[0]; ++i)
      s.stage[required_four[i]].max_instructions = 1;
   ExpectPass(s, LEVEL_11_0);
   ExpectPass(s, LEVEL_11_1);

   /* uav：11_0 只看像素与计算；11_1 看六个阶段。 */
   s = PerfectSnapshot();
   s.stage[STAGE_FRAGMENT].max_shader_images = 7;
   ExpectFail(s, LEVEL_11_0, ITEM_UAV, 7, STAGE_FRAGMENT, "max_shader_images",
              REQ_UAV_11_0);
   s = PerfectSnapshot();
   s.stage[STAGE_FRAGMENT].max_shader_images = 8;
   ExpectPass(s, LEVEL_11_0);
   s = PerfectSnapshot();
   s.stage[STAGE_COMPUTE].max_shader_images = 7;
   ExpectFail(s, LEVEL_11_0, ITEM_UAV, 7, STAGE_COMPUTE, "max_shader_images",
              REQ_UAV_11_0);
   s = PerfectSnapshot();
   s.stage[STAGE_VERTEX].max_shader_images = 0;
   ExpectPass(s, LEVEL_11_0);
   ExpectFail(s, LEVEL_11_1, ITEM_UAV, 0, STAGE_VERTEX, "max_shader_images",
              REQ_UAV_11_1);
   for (unsigned st = 0; st < STAGE_COUNT; ++st) {
      s = PerfectSnapshot();
      s.stage[st].max_shader_images = 63;
      ExpectFail(s, LEVEL_11_1, ITEM_UAV, 63, st, "max_shader_images",
                 REQ_UAV_11_1);
   }

   /* ctr：范围同 uav。 */
   s = PerfectSnapshot();
   s.stage[STAGE_FRAGMENT].max_shader_buffers = 7;
   ExpectFail(s, LEVEL_11_0, ITEM_CTR, 7, STAGE_FRAGMENT,
              "max_shader_buffers", REQ_CTR_11_0);
   s = PerfectSnapshot();
   s.stage[STAGE_FRAGMENT].max_shader_buffers = 8;
   ExpectPass(s, LEVEL_11_0);
   s = PerfectSnapshot();
   s.stage[STAGE_COMPUTE].max_shader_buffers = 7;
   ExpectFail(s, LEVEL_11_0, ITEM_CTR, 7, STAGE_COMPUTE,
              "max_shader_buffers", REQ_CTR_11_0);
   s = PerfectSnapshot();
   s.stage[STAGE_VERTEX].max_shader_buffers = 0;
   ExpectPass(s, LEVEL_11_0);
   ExpectFail(s, LEVEL_11_1, ITEM_CTR, 0, STAGE_VERTEX,
              "max_shader_buffers", REQ_CTR_11_1);
   for (unsigned st = 0; st < STAGE_COUNT; ++st) {
      s = PerfectSnapshot();
      s.stage[st].max_shader_buffers = 31;
      ExpectFail(s, LEVEL_11_1, ITEM_CTR, 31, st, "max_shader_buffers",
                 REQ_CTR_11_1);
   }

   /* bptc：四个格式各自判。 */
   s = PerfectSnapshot();
   s.formats.bptc_bc6h_uf16_sample = false;
   ExpectFail(s, LEVEL_11_0, ITEM_BPTC, 0, STAGE_NONE, "BC6H_UF16 sample", 1);
   s = PerfectSnapshot();
   s.formats.bptc_bc6h_sf16_sample = false;
   ExpectFail(s, LEVEL_11_0, ITEM_BPTC, 0, STAGE_NONE, "BC6H_SF16 sample");
   s = PerfectSnapshot();
   s.formats.bptc_bc7_unorm_sample = false;
   ExpectFail(s, LEVEL_11_0, ITEM_BPTC, 0, STAGE_NONE, "BC7_UNORM sample");
   s = PerfectSnapshot();
   s.formats.bptc_bc7_unorm_srgb_sample = false;
   ExpectFail(s, LEVEL_11_0, ITEM_BPTC, 0, STAGE_NONE,
              "BC7_UNORM_SRGB sample");

   /* msaa：11_0 的五行，11_1 另加 B5G6R5 两行。B5G6R5 不在时 11_0 仍过。 */
   s = PerfectSnapshot();
   s.formats.rgba8_unorm_4x_rt = false;
   ExpectFail(s, LEVEL_11_0, ITEM_MSAA, 0, STAGE_NONE,
              "R8G8B8A8_UNORM 4x render target", 1);
   s = PerfectSnapshot();
   s.formats.rgba8_unorm_8x_rt = false;
   ExpectFail(s, LEVEL_11_0, ITEM_MSAA, 0, STAGE_NONE,
              "R8G8B8A8_UNORM 8x render target");
   s = PerfectSnapshot();
   s.formats.rgba16f_4x_rt = false;
   ExpectFail(s, LEVEL_11_0, ITEM_MSAA, 0, STAGE_NONE,
              "R16G16B16A16_FLOAT 4x render target");
   s = PerfectSnapshot();
   s.formats.rgba16f_8x_rt = false;
   ExpectFail(s, LEVEL_11_0, ITEM_MSAA, 0, STAGE_NONE,
              "R16G16B16A16_FLOAT 8x render target");
   s = PerfectSnapshot();
   s.formats.rgba32f_4x_rt = false;
   ExpectFail(s, LEVEL_11_0, ITEM_MSAA, 0, STAGE_NONE,
              "R32G32B32A32_FLOAT 4x render target");
   s = PerfectSnapshot();
   s.formats.b5g6r5_unorm_4x_rt = false;
   ExpectPass(s, LEVEL_11_0);
   ExpectFail(s, LEVEL_11_1, ITEM_MSAA, 0, STAGE_NONE,
              "B5G6R5_UNORM 4x render target");
   s = PerfectSnapshot();
   s.formats.b5g6r5_unorm_8x_rt = false;
   ExpectFail(s, LEVEL_11_1, ITEM_MSAA, 0, STAGE_NONE,
              "B5G6R5_UNORM 8x render target");

   /* bpp16：只查 11_1。五项各自判；五项全假时 11_0 仍过。 */
   s = PerfectSnapshot();
   s.formats.b5g6r5_unorm_sample = false;
   ExpectPass(s, LEVEL_11_0);
   ExpectFail(s, LEVEL_11_1, ITEM_BPP16, 0, STAGE_NONE, "B5G6R5_UNORM sample",
              1);
   s = PerfectSnapshot();
   s.formats.b5g6r5_unorm_rt = false;
   ExpectFail(s, LEVEL_11_1, ITEM_BPP16, 0, STAGE_NONE,
              "B5G6R5_UNORM render target");
   s = PerfectSnapshot();
   s.formats.b5g6r5_unorm_blend = false;
   ExpectFail(s, LEVEL_11_1, ITEM_BPP16, 0, STAGE_NONE,
              "B5G6R5_UNORM blend");
   s = PerfectSnapshot();
   s.formats.b5g5r5a1_unorm_sample = false;
   ExpectFail(s, LEVEL_11_1, ITEM_BPP16, 0, STAGE_NONE,
              "B5G5R5A1_UNORM sample");
   s = PerfectSnapshot();
   s.formats.b4g4r4a4_unorm_sample = false;
   ExpectFail(s, LEVEL_11_1, ITEM_BPP16, 0, STAGE_NONE,
              "B4G4R4A4_UNORM sample");
   s = PerfectSnapshot();
   s.formats.b5g6r5_unorm_sample = false;
   s.formats.b5g6r5_unorm_rt = false;
   s.formats.b5g6r5_unorm_blend = false;
   s.formats.b5g5r5a1_unorm_sample = false;
   s.formats.b4g4r4a4_unorm_sample = false;
   ExpectPass(s, LEVEL_11_0);

   /* fsc：两档都查。 */
   s = PerfectSnapshot();
   s.panfrost_force_samples = false;
   ExpectFail(s, LEVEL_11_0, ITEM_FSC, 0, STAGE_NONE, "force_samples entry", 1);
   ExpectFail(s, LEVEL_11_1, ITEM_FSC, 0, STAGE_NONE, "force_samples entry");
}

/* 按代码算出的屏快照与软件屏快照。 */
static void
TestPanfrostSnapshots(void)
{
   /* 没有外壳与域阶段：两档都停在 stages，正是上板判据记的"11_0 的结论
    * 是 stages 不满足（预期）"。 */
   ScreenSnapshot s = G610Snapshot(false);
   ExpectFail(s, LEVEL_11_0, ITEM_STAGES, 0, STAGE_TESS_CTRL,
              "max_instructions");
   ExpectFail(s, LEVEL_11_1, ITEM_STAGES, 0, STAGE_TESS_CTRL,
              "max_instructions");

   /* 外壳与域阶段在场：六个阶段的图像槽 64、着色器缓冲槽 32，两档都过。 */
   s = G610Snapshot(true);
   ExpectPass(s, LEVEL_11_0);
   ExpectPass(s, LEVEL_11_1);

   /* 几何模拟关闭（RK_GS=0）：pan_screen.c 把 max_viewports 报成 1，外壳与
    * 域阶段也不在阶段表里。vp 在 stages 之前，两档都停在 vp；预核也已把最高
    * 档压到 10_1（gs_enabled 为假）。 */
   s = G610Snapshot(false);
   s.max_viewports = 1;
   ExpectFail(s, LEVEL_11_0, ITEM_VP, 1, STAGE_NONE, "max_viewports",
              REQ_VIEWPORTS);
   ExpectFail(s, LEVEL_11_1, ITEM_VP, 1, STAGE_NONE, "max_viewports",
              REQ_VIEWPORTS);

   /* 其余能力齐全、只有视口数不足：两档都停在 vp。 */
   s = G610Snapshot(true);
   s.max_viewports = 1;
   ExpectFail(s, LEVEL_11_0, ITEM_VP, 1, STAGE_NONE, "max_viewports",
              REQ_VIEWPORTS);
   ExpectFail(s, LEVEL_11_1, ITEM_VP, 1, STAGE_NONE, "max_viewports",
              REQ_VIEWPORTS);

   /* 缓存取整套核对的结论。 */
   {
      LevelCheck checks[2];
      ScreenSnapshot first = G610Snapshot(false);
      CheckAllLevels(first, checks);
      CHECK(!checks[0].pass && !checks[1].pass);
      CHECK(HighestPassed(checks) == LEVEL_10_1);

      ScreenSnapshot tess = G610Snapshot(true);
      CheckAllLevels(tess, checks);
      CHECK(checks[0].pass && checks[1].pass);
      CHECK(HighestPassed(checks) == LEVEL_11_1);
   }

   /* 软件屏：外壳与域阶段为 0，没有强制采样数的私有入口，格式表也不全。
    * 11_0 的第一条不满足项是 stages。 */
   {
      ScreenSnapshot sw = PerfectSnapshot();
      sw.stage[STAGE_TESS_CTRL].max_instructions = 0;
      sw.stage[STAGE_TESS_EVAL].max_instructions = 0;
      sw.panfrost_force_samples = false;
      ExpectFail(sw, LEVEL_11_0, ITEM_STAGES, 0, STAGE_TESS_CTRL,
                 "max_instructions");

      /* 只有 fsc 一项不满足时，报的是 fsc。 */
      ScreenSnapshot only_fsc = PerfectSnapshot();
      only_fsc.panfrost_force_samples = false;
      ExpectFail(only_fsc, LEVEL_11_0, ITEM_FSC, 0, STAGE_NONE,
                 "force_samples entry");
   }
}

/* 预核：开关组合与缓存结论。 */
static void
TestPrecheck(void)
{
   PrecheckInputs in = {};
   in.d3d11_interface = true;
   in.gs_enabled = true;
   in.cached_passed = LEVEL_11_1;
   CHECK(PrecheckHighest(in) == LEVEL_11_1);

   /* 回退开关最优先。 */
   in.fl100 = true;
   CHECK(PrecheckHighest(in) == LEVEL_10_0);
   in.fl100 = false;

   /* 三个上限各自把最高档压到 10_1。 */
   in.d3d11_interface = false;
   CHECK(PrecheckHighest(in) == LEVEL_10_1);
   in.d3d11_interface = true;
   in.software_screen = true;
   CHECK(PrecheckHighest(in) == LEVEL_10_1);
   in.software_screen = false;
   in.gs_enabled = false;
   CHECK(PrecheckHighest(in) == LEVEL_10_1);
   in.gs_enabled = true;

   /* 上一次整套核对不过的档及以上不报。 */
   in.cached_passed = LEVEL_11_0;
   CHECK(PrecheckHighest(in) == LEVEL_11_0);
   in.cached_passed = LEVEL_10_1;
   CHECK(PrecheckHighest(in) == LEVEL_10_1);
   in.cached_passed = LEVEL_10_0;
   CHECK(PrecheckHighest(in) == LEVEL_10_0);

   /* 组合：没有屏、没有几何阶段、缓存也低时仍取最低的那个上限。 */
   in.software_screen = true;
   in.gs_enabled = false;
   in.cached_passed = LEVEL_11_1;
   CHECK(PrecheckHighest(in) == LEVEL_10_1);
   in.fl100 = true;
   CHECK(PrecheckHighest(in) == LEVEL_10_0);
}

/* 结论到"报不报、建不建"。 */
static void
TestDecision(void)
{
   /* 报告的档：10_0 与 10_1 与自查无关恒报，所以 reported 至少 10_1；OFF（预核
    * 只到 10_x）时不报 11_x。测试开关、预核与关闭开关的每个组合逐个输入。 */
   for (unsigned test = 0; test < 2; ++test) {
      for (unsigned pre = LEVEL_10_0; pre <= LEVEL_11_1; ++pre) {
         for (unsigned cap = 1u; cap <= 3u; ++cap) {
            const LevelDecision d = DecideLevels(test != 0, pre, cap);
            CHECK(d.mode == ModeFor(test != 0, pre));
            CHECK(d.precheck == pre);
            CHECK(d.highest == HighestReportedFor(d.mode, pre, cap));
            CHECK(d.reported >= LEVEL_10_1 && d.reported <= LEVEL_11_1);
            if (d.mode == MODE_OFF)
               CHECK(d.reported == LEVEL_10_1);
            else
               CHECK(d.reported == (d.highest >= LEVEL_11_0 ? d.highest : LEVEL_10_1));
         }
      }
   }
   /* OFF：回退开关开着（预核 10_0）与软件屏（预核 10_1）都只报到 10_1 */
   CHECK(DecideLevels(false, LEVEL_10_0, 3u).reported == LEVEL_10_1);
   CHECK(DecideLevels(false, LEVEL_10_0, 3u).highest == LEVEL_10_0);
   CHECK(DecideLevels(false, LEVEL_10_1, 3u).reported == LEVEL_10_1);
   /* 测试开关与缺省模式收同一个最终最高档；测试模式的预核在计算最高档时让开 */
   CHECK(DecideLevels(true, LEVEL_10_1, 2u).reported == LEVEL_11_0);
   CHECK(DecideLevels(true, LEVEL_10_1, 1u).reported == LEVEL_10_1);
   CHECK(DecideLevels(false, LEVEL_11_0, 3u).reported == LEVEL_11_0);
   CHECK(DecideLevels(false, LEVEL_11_1, 1u).reported == LEVEL_10_1);

   /* 整套核对只在 11_x 的设备上做。9_x 与 12_x 的枚举值比 11_0 大，逐值比较：
    * 4～8（9_1～12_1）与表外的 9 都不做。 */
   CHECK(!NeedsFullCheck(LEVEL_10_0));
   CHECK(!NeedsFullCheck(LEVEL_10_1));
   CHECK(NeedsFullCheck(LEVEL_11_0));
   CHECK(NeedsFullCheck(LEVEL_11_1));
   for (unsigned level = 4u; level <= 9u; ++level)
      CHECK(!NeedsFullCheck(level));

   /* 10_x 恒允许建；测试模式只写日志；缺省模式按结论。 */
   const LevelCheck pass_11_0 = CheckLevel(PerfectSnapshot(), LEVEL_11_0);
   CHECK(pass_11_0.pass);
   const LevelCheck fail_11_0 =
      CheckLevel(G610Snapshot(false), LEVEL_11_0);
   CHECK(!fail_11_0.pass);

   CHECK(BuildVerdictFor(MODE_OFF, fail_11_0) == BUILD_ALLOWED);
   CHECK(BuildVerdictFor(MODE_TEST, fail_11_0) == BUILD_ALLOWED);
   CHECK(BuildVerdictFor(MODE_DEFAULT, fail_11_0) == BUILD_REFUSED);
   CHECK(BuildVerdictFor(MODE_DEFAULT, pass_11_0) == BUILD_ALLOWED);
}

/* 缺省改档后的模式与最高档。测试开关（UmdPolicy.h 的 Fl11SwitchIsOn）开着时
 * 预核结论不压上报；否则预核只到 10_x 时没有 11_x 档，进入 OFF。最高档取
 * min(11_1, 关闭开关的上限, 预核结论)，关闭开关的上限在测试模式下也起作用。 */
static void
TestDefaultMode(void)
{
   /* 模式：测试开关开着时无论预核结论都进入 TEST；关着时预核只到 10_x
    * 进 OFF，到 11_0 或 11_1 进 DEFAULT。 */
   for (unsigned level = LEVEL_10_0; level <= LEVEL_11_1; ++level)
      CHECK(ModeFor(true, level) == MODE_TEST);
   CHECK(ModeFor(false, LEVEL_10_0) == MODE_OFF);
   CHECK(ModeFor(false, LEVEL_10_1) == MODE_OFF);
   CHECK(ModeFor(false, LEVEL_11_0) == MODE_DEFAULT);
   CHECK(ModeFor(false, LEVEL_11_1) == MODE_DEFAULT);

   /* 缺省模式：三个值取最小。关闭开关的三档 10_1、11_0、11_1 逐个核。 */
   CHECK(HighestReportedFor(MODE_DEFAULT, LEVEL_11_1, 3u) == LEVEL_11_1);
   CHECK(HighestReportedFor(MODE_DEFAULT, LEVEL_11_1, 2u) == LEVEL_11_0);
   CHECK(HighestReportedFor(MODE_DEFAULT, LEVEL_11_1, 1u) == LEVEL_10_1);
   CHECK(HighestReportedFor(MODE_DEFAULT, LEVEL_11_0, 3u) == LEVEL_11_0);
   CHECK(HighestReportedFor(MODE_DEFAULT, LEVEL_11_0, 2u) == LEVEL_11_0);
   CHECK(HighestReportedFor(MODE_DEFAULT, LEVEL_11_0, 1u) == LEVEL_10_1);

   /* 预核结论高于 11_1（表外值）与缓存异常值都钳回 11_1。 */
   CHECK(HighestReportedFor(MODE_DEFAULT, 8u, 9u) == LEVEL_11_1);
   CHECK(HighestReportedFor(MODE_DEFAULT, 31u, 3u) == LEVEL_11_1);

   /* 测试模式报 11_1，不受预核结论限制（软件屏、没有几何阶段时预核只到
    * 10_1，测试开关仍要建 11_x 设备）；关闭开关的上限仍压着它。 */
   CHECK(HighestReportedFor(MODE_TEST, LEVEL_10_0, 3u) == LEVEL_11_1);
   CHECK(HighestReportedFor(MODE_TEST, LEVEL_10_1, 3u) == LEVEL_11_1);
   CHECK(HighestReportedFor(MODE_TEST, LEVEL_11_0, 3u) == LEVEL_11_1);
   CHECK(HighestReportedFor(MODE_TEST, LEVEL_11_1, 3u) == LEVEL_11_1);
   CHECK(HighestReportedFor(MODE_TEST, LEVEL_10_1, 2u) == LEVEL_11_0);
   CHECK(HighestReportedFor(MODE_TEST, LEVEL_11_1, 1u) == LEVEL_10_1);

   /* OFF：没有 11_x 档，预核结论原样（10_0 与 10_1），再与上限取小。 */
   CHECK(HighestReportedFor(MODE_OFF, LEVEL_10_0, 3u) == LEVEL_10_0);
   CHECK(HighestReportedFor(MODE_OFF, LEVEL_10_1, 3u) == LEVEL_10_1);
   CHECK(HighestReportedFor(MODE_OFF, LEVEL_10_1, 1u) == LEVEL_10_1);

   /* 报告 11_x 收 HighestReportedFor 的最终最高档：缺省模式按它，OFF 不报。测试
    * 开关只免预核——预核只到 10_1 时最终最高档仍是 11_1，11_1 照报；关闭开关压到
    * 11_0 时 11_0 照报、11_1 不报；压到 10_1 时只报到 10_1。 */
   CHECK(DecideLevels(false, LEVEL_11_1, 3u).reported == LEVEL_11_1);
   CHECK(DecideLevels(false, LEVEL_11_0, 3u).reported == LEVEL_11_0);
   {
      const LevelDecision t = DecideLevels(true, LEVEL_10_1, 3u);
      CHECK(t.mode == MODE_TEST);
      CHECK(t.highest == LEVEL_11_1);
      CHECK(t.reported == LEVEL_11_1);
      /* 预核结论本身（10_1）不是报告的档 */
      CHECK(t.precheck == LEVEL_10_1);
      CHECK(DecideLevels(true, LEVEL_10_1, 2u).reported == LEVEL_11_0);
      CHECK(DecideLevels(true, LEVEL_11_1, 1u).reported == LEVEL_10_1);
   }

   /* 接到 BuildVerdictFor：缺省模式下 11_1 的整套核对不过就拒建；测试模式
    * 与 OFF 只写日志或没有 11_x 档，都允许。G610 的快照按屏现在的能力位两档
    * 都过，这里用没有外壳与域阶段的快照造 11_1 不过。 */
   const LevelCheck fail_11_1 =
      CheckLevel(G610Snapshot(false), LEVEL_11_1);
   CHECK(!fail_11_1.pass);
   CHECK(ModeFor(false, LEVEL_11_1) == MODE_DEFAULT);
   CHECK(BuildVerdictFor(MODE_DEFAULT, fail_11_1) == BUILD_REFUSED);
   CHECK(BuildVerdictFor(MODE_TEST, fail_11_1) == BUILD_ALLOWED);
   CHECK(BuildVerdictFor(MODE_OFF, fail_11_1) == BUILD_ALLOWED);
   CHECK(HighestReportedFor(ModeFor(false, LEVEL_11_1), LEVEL_11_1, 3u) ==
         LEVEL_11_1);

   /* 关闭开关压到 11_0 时缺省模式只核到 11_0；11_0 通过即允许建设备。 */
   const LevelCheck pass_11_0 = CheckLevel(PerfectSnapshot(), LEVEL_11_0);
   CHECK(pass_11_0.pass);
   CHECK(HighestReportedFor(MODE_DEFAULT, LEVEL_11_1, 2u) == LEVEL_11_0);
   CHECK(BuildVerdictFor(MODE_DEFAULT, pass_11_0) == BUILD_ALLOWED);
}

/* 档位名与阶段名（日志用）。 */
static void
TestNames(void)
{
   CHECK(strcmp(ItemName(ITEM_TEX2D), "tex2d") == 0);
   CHECK(strcmp(ItemName(ITEM_TEX3D), "tex3d") == 0);
   CHECK(strcmp(ItemName(ITEM_LAYERS), "layers") == 0);
   CHECK(strcmp(ItemName(ITEM_RT), "rt") == 0);
   CHECK(strcmp(ItemName(ITEM_VP), "vp") == 0);
   CHECK(strcmp(ItemName(ITEM_ANISO), "aniso") == 0);
   CHECK(strcmp(ItemName(ITEM_INPUT), "input") == 0);
   CHECK(strcmp(ItemName(ITEM_SO), "so") == 0);
   CHECK(strcmp(ItemName(ITEM_CS), "cs") == 0);
   CHECK(strcmp(ItemName(ITEM_STAGES), "stages") == 0);
   CHECK(strcmp(ItemName(ITEM_UAV), "uav") == 0);
   CHECK(strcmp(ItemName(ITEM_CTR), "ctr") == 0);
   CHECK(strcmp(ItemName(ITEM_BPTC), "bptc") == 0);
   CHECK(strcmp(ItemName(ITEM_MSAA), "msaa") == 0);
   CHECK(strcmp(ItemName(ITEM_BPP16), "bpp16") == 0);
   CHECK(strcmp(ItemName(ITEM_FSC), "fsc") == 0);
   CHECK(strcmp(ItemName(ITEM_NONE), "none") == 0);

   CHECK(strcmp(StageName(STAGE_VERTEX), "vertex") == 0);
   CHECK(strcmp(StageName(STAGE_TESS_CTRL), "tess_control") == 0);
   CHECK(strcmp(StageName(STAGE_TESS_EVAL), "tess_eval") == 0);
   CHECK(strcmp(StageName(STAGE_GEOMETRY), "geometry") == 0);
   CHECK(strcmp(StageName(STAGE_FRAGMENT), "fragment") == 0);
   CHECK(strcmp(StageName(STAGE_COMPUTE), "compute") == 0);
   CHECK(strcmp(StageName(STAGE_NONE), "?") == 0);
}

int
main(void)
{
   TestTextureExtent();
   TestThresholds();
   TestPanfrostSnapshots();
   TestPrecheck();
   TestDecision();
   TestDefaultMode();
   TestNames();

   if (g_failures) {
      fprintf(stderr, "FlLimitCheck_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("FlLimitCheck_test: all passed\n");
   return 0;
}
