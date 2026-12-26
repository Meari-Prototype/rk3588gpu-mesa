/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * FlLimitCheck.h --
 *    必需能力自查的纯逻辑：屏能力快照、适配器层的预核、建屏后的整套核对，
 *    以及核对结论到"报告哪一档、建不建设备"的判定。
 *    纯逻辑：不依赖 WDK、D3D、gallium 头与全局状态。PC 单测直接 #include
 *    （src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_fl_limit）。
 *
 *    两级核对：
 *      1. 预核在 GetCaps 查询 3D 管线等级能力时执行，此时还没有屏。输入是
 *         回退开关、D3D11.1 接口开关、软件屏、几何着色器是否可用，以及本进程
 *         上一次整套核对的结论。返回最高能报告的档。
 *      2. 整套核对在 CreateDevice 建屏之后执行。按屏能力快照逐项比较 11_0
 *         与 11_1 的必需能力，每档给出第一条不满足的项、要求值与实际值。
 *
 *    检查表（门槛值与依据）见 rk3588gpu-win/docs/d3d11/feature-level/limits-check/design.md
 *    的"检查表"一节；本文件的常量与那张表一一对应。
 *
 *    本文件不写日志、不回错误码：调用点决定写哪一行、回哪个码。
 * 文档：D11-FL-LIMIT
 */

#ifndef D3D10UMD_FL_LIMIT_CHECK_H
#define D3D10UMD_FL_LIMIT_CHECK_H

namespace d3d10umd_flcheck {

/* 3D 管线等级，数值与 D3D11DDI_3DPIPELINELEVEL_* 相同（10_0 = 0、10_1 = 1、
 * 11_0 = 2、11_1 = 3）。本驱动只报告这四档；9_x 与 12_x 不参与自查。 */
enum Level : unsigned {
   LEVEL_10_0 = 0,
   LEVEL_10_1 = 1,
   LEVEL_11_0 = 2,
   LEVEL_11_1 = 3,
};

/* 着色器阶段。次序与 pipe_screen 的 shader_caps 数组（MESA_SHADER_*）一致，
 * 快照按这个次序填。 */
enum Stage : unsigned {
   STAGE_VERTEX = 0,
   STAGE_TESS_CTRL = 1,
   STAGE_TESS_EVAL = 2,
   STAGE_GEOMETRY = 3,
   STAGE_FRAGMENT = 4,
   STAGE_COMPUTE = 5,
   STAGE_COUNT = 6,
   STAGE_NONE = 0xFF,
};

/* 检查表的门槛值。11_0 与 11_1 共用的项只列一次；两档不同的项分别列。 */
enum Requirement : unsigned {
   REQ_TEXTURE_SIZE_2D = 16384,  /* 2D 与立方纹理的边长 */
   REQ_TEXTURE_SIZE_3D = 2048,   /* 3D 纹理的边长 */
   REQ_ARRAY_LAYERS = 2048,      /* 纹理数组的层数 */
   REQ_RENDER_TARGETS = 8,       /* 同时可绑的渲染目标数 */
   REQ_VIEWPORTS = 16,           /* 同时可用的视口与裁剪框数 */
   REQ_ANISOTROPY = 16,          /* 各向异性的最大采样数 */
   REQ_INPUTS = 32,              /* 顶点阶段的输入数 */
   REQ_SO_BUFFERS = 4,           /* 流输出缓冲数 */
   REQ_COMPUTE_THREADS = 1024,   /* 每组的线程数 */
   REQ_COMPUTE_LOCAL_SIZE = 32768, /* 组内共享内存的字节数 */
   REQ_COMPUTE_GRID = 65535,     /* 每个方向的组数 */
   REQ_UAV_11_0 = 8,             /* 11_0：像素与计算阶段的可读写图像槽 */
   REQ_UAV_11_1 = 64,            /* 11_1：六个阶段的可读写图像槽 */
   REQ_CTR_11_0 = 8,             /* 11_0：像素与计算阶段的着色器缓冲槽 */
   REQ_CTR_11_1 = 32,            /* 11_1：六个阶段的着色器缓冲槽 */
};

/* 一个阶段的取值，字段名取自 pipe_shader_caps。 */
struct StageCaps {
   unsigned max_instructions;
   unsigned max_inputs;
   unsigned max_shader_images;
   unsigned max_shader_buffers;
};

/* 格式问答的结果。每一项是调用点用 is_format_supported 查到的布尔值：
 * 11_0 与 11_1 的格式表按采样数、绑定逐格要求，快照只保存结论。
 * 采样数的写法 "4x" 指 sample_count = 4，storage_sample_count 与它相同。 */
struct FormatChecks {
   /* BC6H 与 BC7 四个格式：可采样 */
   bool bptc_bc6h_uf16_sample;
   bool bptc_bc6h_sf16_sample;
   bool bptc_bc7_unorm_sample;
   bool bptc_bc7_unorm_srgb_sample;
   /* 11.0 格式表的多重采样行：可当渲染目标 */
   bool rgba8_unorm_4x_rt;
   bool rgba8_unorm_8x_rt;
   bool rgba16f_4x_rt;
   bool rgba16f_8x_rt;
   bool rgba32f_4x_rt;
   /* 11.1 格式表另加的一行：可当渲染目标 */
   bool b5g6r5_unorm_4x_rt;
   bool b5g6r5_unorm_8x_rt;
   /* 11.1 格式表的 16 位行 */
   bool b5g6r5_unorm_sample;
   bool b5g6r5_unorm_rt;
   bool b5g6r5_unorm_blend;
   bool b5g5r5a1_unorm_sample;
   bool b4g4r4a4_unorm_sample;
};

/* 屏能力快照。字段名取自 pipe_screen 与 pipe_compute_caps；调用点在建屏之后
 * 读取并填好。max_texture_anisotropy 在 pipe_screen 里是 float，这里取整数
 * 部分：门槛是 16，截断不会把低于 16 的值变成通过。 */
struct ScreenSnapshot {
   unsigned max_texture_2d_size;
   unsigned max_texture_cube_levels;
   unsigned max_texture_3d_levels;
   unsigned max_texture_array_layers;
   unsigned max_render_targets;
   unsigned max_viewports;
   unsigned max_texture_anisotropy;
   unsigned max_stream_output_buffers;
   unsigned compute_max_threads_per_block;
   unsigned compute_max_local_size;
   unsigned compute_max_grid_size[3];
   StageCaps stage[STAGE_COUNT];
   FormatChecks formats;
   /* 屏是 panfrost：强制采样数的私有入口在场（建屏时的 cookie 非空） */
   bool panfrost_force_samples;
};

/* 检查项，名称取自检查表，写进日志。 */
enum Item : unsigned {
   ITEM_NONE = 0,
   ITEM_TEX2D,
   ITEM_TEX3D,
   ITEM_LAYERS,
   ITEM_RT,
   ITEM_VP,
   ITEM_ANISO,
   ITEM_INPUT,
   ITEM_SO,
   ITEM_CS,
   ITEM_STAGES,
   ITEM_UAV,
   ITEM_CTR,
   ITEM_BPTC,
   ITEM_MSAA,
   ITEM_BPP16,
   ITEM_FSC,
};

/* 一档的核对结论。pass 为假时，item 是第一条不满足的项，subject 是出问题的
 * 字段或格式名，required 与 actual 是日志要写的两个值；stage 是出问题的阶段
 * （不按阶段检查的项为 STAGE_NONE）。 */
struct LevelCheck {
   unsigned level;
   bool pass;
   Item item;
   const char *subject;
   unsigned required;
   unsigned actual;
   unsigned stage;
};

inline const char *
ItemName(Item item)
{
   switch (item) {
   case ITEM_TEX2D: return "tex2d";
   case ITEM_TEX3D: return "tex3d";
   case ITEM_LAYERS: return "layers";
   case ITEM_RT: return "rt";
   case ITEM_VP: return "vp";
   case ITEM_ANISO: return "aniso";
   case ITEM_INPUT: return "input";
   case ITEM_SO: return "so";
   case ITEM_CS: return "cs";
   case ITEM_STAGES: return "stages";
   case ITEM_UAV: return "uav";
   case ITEM_CTR: return "ctr";
   case ITEM_BPTC: return "bptc";
   case ITEM_MSAA: return "msaa";
   case ITEM_BPP16: return "bpp16";
   case ITEM_FSC: return "fsc";
   default: return "none";
   }
}

inline const char *
StageName(unsigned stage)
{
   switch (stage) {
   case STAGE_VERTEX: return "vertex";
   case STAGE_TESS_CTRL: return "tess_control";
   case STAGE_TESS_EVAL: return "tess_eval";
   case STAGE_GEOMETRY: return "geometry";
   case STAGE_FRAGMENT: return "fragment";
   case STAGE_COMPUTE: return "compute";
   default: return "?";
   }
}

/* 纹理级数 → 边长（1 << (级数 - 1)）。级数 0 表示没有该纹理，边长按 0 算；
 * 级数不小于 32 时按 2^31 算，避免移位越界。 */
inline unsigned
TextureExtent(unsigned levels)
{
   if (levels == 0)
      return 0;
   if (levels >= 32)
      return 0x80000000u;
   return 1u << (levels - 1);
}

inline LevelCheck
CheckPassed(unsigned level)
{
   LevelCheck c = {};
   c.level = level;
   c.pass = true;
   c.item = ITEM_NONE;
   c.subject = "";
   c.stage = STAGE_NONE;
   return c;
}

inline LevelCheck
CheckFailed(unsigned level, Item item, const char *subject, unsigned required,
            unsigned actual, unsigned stage = STAGE_NONE)
{
   LevelCheck c = {};
   c.level = level;
   c.pass = false;
   c.item = item;
   c.subject = subject;
   c.required = required;
   c.actual = actual;
   c.stage = stage;
   return c;
}

/* 整套核对的一档。检查次序与检查表相同：tex2d → tex3d → layers → rt →
 * vp → aniso → input → so → cs → stages → uav → ctr → bptc → msaa → bpp16 → fsc。
 * 返回第一条不满足的项；全过时 pass 为真。 */
inline LevelCheck
CheckLevel(const ScreenSnapshot &s, unsigned level)
{
   const bool is_11_1 = level >= LEVEL_11_1;

   /* tex2d：2D 与立方纹理的边长。 */
   if (s.max_texture_2d_size < REQ_TEXTURE_SIZE_2D)
      return CheckFailed(level, ITEM_TEX2D, "max_texture_2d_size",
                         REQ_TEXTURE_SIZE_2D, s.max_texture_2d_size);
   const unsigned cube_extent = TextureExtent(s.max_texture_cube_levels);
   if (cube_extent < REQ_TEXTURE_SIZE_2D)
      return CheckFailed(level, ITEM_TEX2D, "max_texture_cube_levels",
                         REQ_TEXTURE_SIZE_2D, cube_extent);

   /* tex3d：3D 纹理的边长；layers：数组层数。 */
   const unsigned tex3d_extent = TextureExtent(s.max_texture_3d_levels);
   if (tex3d_extent < REQ_TEXTURE_SIZE_3D)
      return CheckFailed(level, ITEM_TEX3D, "max_texture_3d_levels",
                         REQ_TEXTURE_SIZE_3D, tex3d_extent);
   if (s.max_texture_array_layers < REQ_ARRAY_LAYERS)
      return CheckFailed(level, ITEM_LAYERS, "max_texture_array_layers",
                         REQ_ARRAY_LAYERS, s.max_texture_array_layers);

   /* rt、aniso、input、so：四个独立的上限。 */
   if (s.max_render_targets < REQ_RENDER_TARGETS)
      return CheckFailed(level, ITEM_RT, "max_render_targets",
                         REQ_RENDER_TARGETS, s.max_render_targets);
   /* vp：视口与裁剪框数。panfrost 在 v10 且几何模拟开着时报 16；RK_GS=0 时
    * 报 1（pan_screen.c 的 max_viewports），11_0 与 11_1 都要求 16。几何模拟
    * 关闭时预核已把最高档压到 10_1，这一项是整套核对里的作为最后的处理判据。 */
   if (s.max_viewports < REQ_VIEWPORTS)
      return CheckFailed(level, ITEM_VP, "max_viewports", REQ_VIEWPORTS,
                         s.max_viewports);
   if (s.max_texture_anisotropy < REQ_ANISOTROPY)
      return CheckFailed(level, ITEM_ANISO, "max_texture_anisotropy",
                         REQ_ANISOTROPY, s.max_texture_anisotropy);
   if (s.stage[STAGE_VERTEX].max_inputs < REQ_INPUTS)
      return CheckFailed(level, ITEM_INPUT, "max_inputs", REQ_INPUTS,
                         s.stage[STAGE_VERTEX].max_inputs, STAGE_VERTEX);
   if (s.max_stream_output_buffers < REQ_SO_BUFFERS)
      return CheckFailed(level, ITEM_SO, "max_stream_output_buffers",
                         REQ_SO_BUFFERS, s.max_stream_output_buffers);

   /* cs：每组线程、组内共享内存、每维组数。 */
   if (s.compute_max_threads_per_block < REQ_COMPUTE_THREADS)
      return CheckFailed(level, ITEM_CS, "max_threads_per_block",
                         REQ_COMPUTE_THREADS, s.compute_max_threads_per_block);
   if (s.compute_max_local_size < REQ_COMPUTE_LOCAL_SIZE)
      return CheckFailed(level, ITEM_CS, "max_local_size",
                         REQ_COMPUTE_LOCAL_SIZE, s.compute_max_local_size);
   for (unsigned d = 0; d < 3; ++d) {
      if (s.compute_max_grid_size[d] < REQ_COMPUTE_GRID) {
         static const char *const grid_fields[3] = {
            "max_grid_size[0]", "max_grid_size[1]", "max_grid_size[2]",
         };
         return CheckFailed(level, ITEM_CS, grid_fields[d], REQ_COMPUTE_GRID,
                            s.compute_max_grid_size[d]);
      }
   }

   /* stages：几何、外壳、域、计算四个阶段都在（max_instructions 非 0）。 */
   static const unsigned required_stages[] = {
      STAGE_TESS_CTRL, STAGE_TESS_EVAL, STAGE_GEOMETRY, STAGE_COMPUTE,
   };
   for (unsigned i = 0; i < sizeof required_stages / sizeof required_stages[0]; ++i) {
      const unsigned st = required_stages[i];
      if (s.stage[st].max_instructions == 0)
         return CheckFailed(level, ITEM_STAGES, "max_instructions", 1, 0, st);
   }

   /* uav：11_0 只看像素与计算阶段；11_1 看六个阶段。 */
   if (is_11_1) {
      for (unsigned st = 0; st < STAGE_COUNT; ++st) {
         if (s.stage[st].max_shader_images < REQ_UAV_11_1)
            return CheckFailed(level, ITEM_UAV, "max_shader_images",
                               REQ_UAV_11_1, s.stage[st].max_shader_images, st);
      }
   } else {
      if (s.stage[STAGE_FRAGMENT].max_shader_images < REQ_UAV_11_0)
         return CheckFailed(level, ITEM_UAV, "max_shader_images", REQ_UAV_11_0,
                            s.stage[STAGE_FRAGMENT].max_shader_images,
                            STAGE_FRAGMENT);
      if (s.stage[STAGE_COMPUTE].max_shader_images < REQ_UAV_11_0)
         return CheckFailed(level, ITEM_UAV, "max_shader_images", REQ_UAV_11_0,
                            s.stage[STAGE_COMPUTE].max_shader_images,
                            STAGE_COMPUTE);
   }

   /* ctr：着色器缓冲槽，范围同 uav。 */
   if (is_11_1) {
      for (unsigned st = 0; st < STAGE_COUNT; ++st) {
         if (s.stage[st].max_shader_buffers < REQ_CTR_11_1)
            return CheckFailed(level, ITEM_CTR, "max_shader_buffers",
                               REQ_CTR_11_1, s.stage[st].max_shader_buffers, st);
      }
   } else {
      if (s.stage[STAGE_FRAGMENT].max_shader_buffers < REQ_CTR_11_0)
         return CheckFailed(level, ITEM_CTR, "max_shader_buffers", REQ_CTR_11_0,
                            s.stage[STAGE_FRAGMENT].max_shader_buffers,
                            STAGE_FRAGMENT);
      if (s.stage[STAGE_COMPUTE].max_shader_buffers < REQ_CTR_11_0)
         return CheckFailed(level, ITEM_CTR, "max_shader_buffers", REQ_CTR_11_0,
                            s.stage[STAGE_COMPUTE].max_shader_buffers,
                            STAGE_COMPUTE);
   }

   /* bptc：四个 BPTC 格式可采样。 */
   if (!s.formats.bptc_bc6h_uf16_sample)
      return CheckFailed(level, ITEM_BPTC, "BC6H_UF16 sample", 1, 0);
   if (!s.formats.bptc_bc6h_sf16_sample)
      return CheckFailed(level, ITEM_BPTC, "BC6H_SF16 sample", 1, 0);
   if (!s.formats.bptc_bc7_unorm_sample)
      return CheckFailed(level, ITEM_BPTC, "BC7_UNORM sample", 1, 0);
   if (!s.formats.bptc_bc7_unorm_srgb_sample)
      return CheckFailed(level, ITEM_BPTC, "BC7_UNORM_SRGB sample", 1, 0);

   /* msaa：11.0 格式表的多重采样行；11_1 另加 B5G6R5。 */
   if (!s.formats.rgba8_unorm_4x_rt)
      return CheckFailed(level, ITEM_MSAA, "R8G8B8A8_UNORM 4x render target", 1, 0);
   if (!s.formats.rgba8_unorm_8x_rt)
      return CheckFailed(level, ITEM_MSAA, "R8G8B8A8_UNORM 8x render target", 1, 0);
   if (!s.formats.rgba16f_4x_rt)
      return CheckFailed(level, ITEM_MSAA, "R16G16B16A16_FLOAT 4x render target", 1, 0);
   if (!s.formats.rgba16f_8x_rt)
      return CheckFailed(level, ITEM_MSAA, "R16G16B16A16_FLOAT 8x render target", 1, 0);
   if (!s.formats.rgba32f_4x_rt)
      return CheckFailed(level, ITEM_MSAA, "R32G32B32A32_FLOAT 4x render target", 1, 0);
   if (is_11_1) {
      if (!s.formats.b5g6r5_unorm_4x_rt)
         return CheckFailed(level, ITEM_MSAA, "B5G6R5_UNORM 4x render target", 1, 0);
      if (!s.formats.b5g6r5_unorm_8x_rt)
         return CheckFailed(level, ITEM_MSAA, "B5G6R5_UNORM 8x render target", 1, 0);
   }

   /* bpp16：只有 11_1 要求。 */
   if (is_11_1) {
      if (!s.formats.b5g6r5_unorm_sample)
         return CheckFailed(level, ITEM_BPP16, "B5G6R5_UNORM sample", 1, 0);
      if (!s.formats.b5g6r5_unorm_rt)
         return CheckFailed(level, ITEM_BPP16, "B5G6R5_UNORM render target", 1, 0);
      if (!s.formats.b5g6r5_unorm_blend)
         return CheckFailed(level, ITEM_BPP16, "B5G6R5_UNORM blend", 1, 0);
      if (!s.formats.b5g5r5a1_unorm_sample)
         return CheckFailed(level, ITEM_BPP16, "B5G5R5A1_UNORM sample", 1, 0);
      if (!s.formats.b4g4r4a4_unorm_sample)
         return CheckFailed(level, ITEM_BPP16, "B4G4R4A4_UNORM sample", 1, 0);
   }

   /* fsc：强制采样数经 panfrost 私有入口传递，软件屏没有这个入口。 */
   if (!s.panfrost_force_samples)
      return CheckFailed(level, ITEM_FSC, "force_samples entry", 1, 0);

   return CheckPassed(level);
}

/* 整套核对两档。out[0] 是 11_0，out[1] 是 11_1。 */
inline void
CheckAllLevels(const ScreenSnapshot &s, LevelCheck out[2])
{
   out[0] = CheckLevel(s, LEVEL_11_0);
   out[1] = CheckLevel(s, LEVEL_11_1);
}

/* 整套核对过到的最高档，记进本进程的缓存。两档都不过时返回 10_1。 */
inline unsigned
HighestPassed(const LevelCheck checks[2])
{
   if (checks[1].pass)
      return LEVEL_11_1;
   if (checks[0].pass)
      return LEVEL_11_0;
   return LEVEL_10_1;
}

/* 预核的输入。各开关的取法在 X3Smoke.cpp：
 *   fl100          回退到 10.0 的开关或进程内退路；
 *   d3d11_interface D3D11.1 接口开关；11_x 的设备要经 11.x 的 DDI 接口收；
 *   software_screen RK_D3D10_SW：软件屏没有外壳、域阶段与强制采样数；
 *   gs_enabled      RK_GS 不为 0：几何阶段是 11_0 的必需能力；
 *   cached_passed   本进程上一次整套核对过到的最高档；没有核对过时填
 *                   LEVEL_11_1（尚未发现任何一个档不过）。 */
struct PrecheckInputs {
   bool fl100;
   bool d3d11_interface;
   bool software_screen;
   bool gs_enabled;
   unsigned cached_passed;
};

/* 预核：不建屏，给出最高能报告的档。回退开关最优先；其余各项是上限，
 * 取最小值。 */
inline unsigned
PrecheckHighest(const PrecheckInputs &in)
{
   if (in.fl100)
      return LEVEL_10_0;

   unsigned highest = LEVEL_11_1;
   if (!in.d3d11_interface || in.software_screen || !in.gs_enabled)
      highest = LEVEL_10_1;
   if (in.cached_passed < highest)
      highest = in.cached_passed;
   return highest;
}

/* 自查在什么模式下起作用。 */
enum Mode : unsigned {
   /* 预核只到 10_x（回退到 10.x、D3D11.1 接口关、软件屏、没有外壳与域
    * 阶段）：没有 11_x 档可报，不做整套核对、不写自查行 */
   MODE_OFF = 0,
   /* 功能等级测试开关打开：核对结论只写日志，照报照建 */
   MODE_TEST = 1,
   /* 缺省改档：预核不过不报该档，整套核对不过时 CreateDevice 返回 E_FAIL */
   MODE_DEFAULT = 2,
};

/* 建屏之后要不要做整套核对。运行时选的等级是 11_0 或 11_1 时才做；
 * 10_0 与 10_1 的设备照旧，不核对、不写行。9_x 与 12_x 的枚举值比 11_0 大，
 * 必须逐值比较，不能用大小判断。 */
inline bool
NeedsFullCheck(unsigned selected_level)
{
   return selected_level == LEVEL_11_0 || selected_level == LEVEL_11_1;
}

/* CreateDevice 的判定。 */
enum BuildVerdict : unsigned {
   BUILD_ALLOWED = 0,
   BUILD_REFUSED = 1,  /* 缺省模式下整套核对不过：返回 E_FAIL 并写原因 */
};

/* 是否允许创建这一档的设备。10_x 恒允许；测试模式只写日志、照建；缺省模式
 * 按这一档的整套核对结论。 */
inline BuildVerdict
BuildVerdictFor(Mode mode, const LevelCheck &check)
{
   if (check.level < LEVEL_11_0)
      return BUILD_ALLOWED;
   if (mode != MODE_DEFAULT)
      return BUILD_ALLOWED;
   return check.pass ? BUILD_ALLOWED : BUILD_REFUSED;
}

/* 缺省改档后的自查模式。测试开关开着时进入测试模式（预核与整套核对只写
 * 日志、照报照建）；否则预核只到 10_x 时没有 11_x 档，进入 OFF（不核对、
 * 不写行）；其余进入缺省模式。预核结论低于 11_0 时缺省模式也不会有 11_x
 * 档，用 OFF 与测试模式区分。 */
inline Mode
ModeFor(bool fl11_test_switch, unsigned precheck_highest)
{
   if (fl11_test_switch)
      return MODE_TEST;
   if (precheck_highest < LEVEL_11_0)
      return MODE_OFF;
   return MODE_DEFAULT;
}

/* 报告的最高档 = min(11_1, 关闭开关给的上限, 预核结论)。测试开关只免预核
 * （照报到 11_1），关闭开关的上限仍压着它；缺省模式与 OFF 取三个值的最小。
 * close_switch_cap 取自 UmdPolicy.h 的 FlLevelCapFor，取值 1（10_1）、2（11_0）、
 * 3（11_1）。 */
inline unsigned
HighestReportedFor(Mode mode, unsigned precheck_highest, unsigned close_switch_cap)
{
   unsigned highest = mode == MODE_TEST ? LEVEL_11_1 : precheck_highest;

   if (close_switch_cap < highest)
      highest = close_switch_cap;
   if (highest > LEVEL_11_1)
      highest = LEVEL_11_1;
   return highest;
}

/* 适配器的功能等级结论：模式、最终最高档与报告的档，一处算出（Adapter.cpp 在打开
 * 适配器与 GetSupportedVersions 重读注册表之后各算一次，存进 Adapter；GetCaps 的
 * 类型 129、130、136 与 CreateDevice 只读它）。
 *   highest  = HighestReportedFor 的最终最高档（OFF 模式下可以是 10_0）；
 *   reported = 类型 130 报到的最高档：10_0 与 10_1 与自查无关恒报（回退开关开着时
 *              由 PipelineSupportCaps 按 fl101 整组折成 0），11_0 与 11_1 只在模式
 *              不是 OFF 且最终最高档到了时报，所以取 max(10_1, 能报的 11_x)。
 * 类型 129 的计算位与类型 136 的平铺档在 reported 到 11_0 时报。CreateDevice 拒绝
 * 运行时选了高于 reported 的 11_x 档。 */
struct LevelDecision {
   Mode mode;
   unsigned precheck;
   unsigned highest;
   unsigned reported;
};

inline LevelDecision
DecideLevels(bool fl11_test_switch, unsigned precheck_highest, unsigned close_switch_cap)
{
   LevelDecision d;
   d.mode = ModeFor(fl11_test_switch, precheck_highest);
   d.precheck = precheck_highest;
   d.highest = HighestReportedFor(d.mode, precheck_highest, close_switch_cap);
   d.reported = (d.mode != MODE_OFF && d.highest >= LEVEL_11_0) ? d.highest : LEVEL_10_1;
   return d;
}

} /* namespace d3d10umd_flcheck */

#endif /* D3D10UMD_FL_LIMIT_CHECK_H */
