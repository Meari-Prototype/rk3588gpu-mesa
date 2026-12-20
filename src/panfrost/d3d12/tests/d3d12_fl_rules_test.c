/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 功能等级逐项判定的单测（meson test，套件 d3d12-load；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_fl_rules.h 的纯函数里：不建设备、不调 Vulkan、不读环境变量、
 * 不写日志，只把输入结构填好再比结果。用例与模块文档
 * rk3588gpu-win/docs/d3d12/loading/feature-level-11-1/ 的检查表逐条对应：
 *   1. 项的日志名，14 项逐个核对（两档同名的项返回同一名称）。
 *   2. 全满足：最高档 12_0；平铺资源层级为 0（开发板现状）时 12_0 停在
 *      tiled_tier2，要求值 2、实际值 0，最高档 11_1。
 *   3. 开发板现状快照：按开发板实测的一组回答原样输入，11_0 通过、11_1 停在
 *      logic_op、12_0 skipped、最高档 11_0。
 *   3b. 开发板现状快照加上本驱动现在的三项回答（逻辑运算的能力位与 11 种格式位、
 *      强制采样数路径、无输出渲染的采样数 0x1d）：11_0 与 11_1 都通过，12_0 停在
 *      平铺资源层级 2（要求值 2、实际值 0），最高档 11_1。
 *   4. 逐项边界：在全满足的输入上每次只改一项，核这一档的项、要求值与实际值，
 *      以及更低档通过、更高档 skipped。
 *   5. 1082 的边界：无输出采样数取 0x0d、0x1c 停在 11_1 的 runtime_1082，取 0x1d、
 *      0x1f 通过；视口堆、采样器堆、带静态采样器的采样器堆的各条上限。
 *   6. 最终等级：逐项最高档 2、10、11、12 与开关（未设、core、generic、11_0、
 *      11_1、12_0、未认出）与只计算开关的全组合，结果等于三者最小值，且不高于
 *      逐项最高档。
 *   7. 绑定层级 3 的等级门槛：等级 1、2、10、11、12、14 与层级 1、2、3 的全组合。
 *   8. 等级数值取 D3D12DDI_3DPIPELINELEVEL 的全部取值与非法值（0、3～9、15，
 *      "未定"一类）：判定不崩溃，逐项最高档只取 2、10、11、12，最终等级只落在
 *      1、2、10、11、12 上。
 *
 * 输入说明：第 3 组是开发板实收的值（RK_D3D12=1、
 * RK_D3D12_LEVEL=11_0；1006 的 OutputMergerLogicOp=0、ResourceBindingTier=2、
 * TiledResourcesTier=0，1082 的 MaxViewDescriptorHeapSize=1000000、
 * MaxSamplerDescriptorHeapSize=4080、MaxSamplerDescriptorHeapSizeWithStaticSamplers
 * =2048、SupportedSampleCountsWithNoOutputs=0x1，1012 的最高档 6.5，两组格式能力
 * 0/11 与 18/18），第 2、4～5 组在它之上把要核的项改成满足值，只有库路径上不可能
 * 出现的取值（0x0d、0x1c、0x1f、3999、0x50）用于核边界。着色器模型的边界输入按
 * 运行时交给应用的 D3D_SHADER_MODEL 写法（0x50、0x51、0x65），另有一组按适配器报出
 * 的 D3D12DDI_SHADER_MODEL 正式版取值（0x00050015、0x00060055），核两种来源换成同一
 * 比较值。
 */
// 文档：D12-LOAD-FL111

#include "d3d12_fl_rules.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                           \
   do {                                                                       \
      if (!(cond)) {                                                          \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                   \
         fails++;                                                             \
      }                                                                       \
   } while (0)

/* 辅助函数里的核对：行号由调用方给出，指向出错的用例。 */
#define CHECKF(line, cond)                                                    \
   do {                                                                       \
      if (!(cond)) {                                                          \
         fprintf(stderr, "FAIL %d: %s\n", (line), #cond);                     \
         fails++;                                                             \
      }                                                                       \
   } while (0)

/* 判定一次并核一档的结论。want_slot 为 -1 表示三档全部通过；否则这一档的项、要求值
 * 与实际值要与预期相同，更低的档全部通过，更高的档全部 skipped。 */
static void
check_decide(int line, const struct d3d12_fl_inputs *in, unsigned want_highest,
             int want_slot, enum d3d12_fl_item want_item, unsigned want_need,
             unsigned want_have)
{
   struct d3d12_fl_result res;
   int i;

   d3d12_fl_decide(in, &res);
   CHECKF(line, res.highest == want_highest);
   for (i = 0; i < D3D12_FL_SLOT_COUNT; i++) {
      const struct d3d12_fl_level_result *lv = &res.levels[i];

      if (want_slot < 0 || i < want_slot) {
         CHECKF(line, lv->item == D3D12_FL_ITEM_NONE);
         CHECKF(line, !lv->skipped);
      } else if (i == want_slot) {
         CHECKF(line, lv->item == want_item);
         CHECKF(line, lv->need == want_need);
         CHECKF(line, lv->have == want_have);
         CHECKF(line, !lv->skipped);
      } else {
         CHECKF(line, lv->skipped);
      }
   }
}

/* 开发板实测的一组回答（取值见文件头的"输入说明"）。 */
static struct d3d12_fl_inputs
board_inputs(void)
{
   return (struct d3d12_fl_inputs){
      .compute_only = 0,
      .graphics_stages = 1,      /* 架构号 10，RK_VK_GS 未设 */
      .max_viewports = 16,       /* 几何模拟打开时 PanVK 报 16 */
      .row_major = 0,            /* 1060 的 SupportsRowMajorTexture 为假 */
      .no_output_samples = 0x1,  /* 1082 实收 0x1（只有 1 个采样） */
      .max_samplers = 4080,
      .max_samplers_with_static = 2048,
      .max_views = 1000000,
      .shader_model = 0x65,      /* 1012 的最高档 6.5 */
      .logic_op = 0,             /* 1006 的 OutputMergerLogicOp 为 0 */
      .logic_op_formats = 0,     /* fl_fmt_logicop count=0/11 */
      .binding_tier = 2,         /* 1006 的 ResourceBindingTier 为 2 */
      .vertex_stores = 1,
      .tir = 0,
      .tiled_tier = 0,           /* 1006 的 TiledResourcesTier 为 0 */
      .typed_uav_load = 1,
      .typed_uav_formats = 18,   /* fl_fmt_uavload count=18/18 */
   };
}

/* 三档全部满足的一组回答：在开发板实测值上把要判定的四项改成满足值，其余保持实测
 * （采样器堆上限、视口号、格式能力个数都是实测值）。 */
static struct d3d12_fl_inputs
all_pass_inputs(void)
{
   struct d3d12_fl_inputs in = board_inputs();

   in.logic_op = 1;
   in.logic_op_formats = 11;
   in.tir = 1;
   in.no_output_samples = 0x1d;
   in.tiled_tier = 2;
   return in;
}

static void
case_item_names(void)
{
   static const struct {
      enum d3d12_fl_item item;
      const char *name;
   } names[] = {
      {D3D12_FL_ITEM_NONE, "none"},
      {D3D12_FL_ITEM_COMPUTE_ONLY, "compute_only"},
      {D3D12_FL_ITEM_GRAPHICS_STAGES, "graphics_stages"},
      {D3D12_FL_ITEM_VIEWPORTS, "viewports"},
      {D3D12_FL_ITEM_ROW_MAJOR, "row_major"},
      {D3D12_FL_ITEM_RUNTIME_1082_11_0, "runtime_1082"},
      {D3D12_FL_ITEM_SHADER_MODEL_11_0, "shader_model"},
      {D3D12_FL_ITEM_LOGIC_OP, "logic_op"},
      {D3D12_FL_ITEM_UAV64, "uav64"},
      {D3D12_FL_ITEM_TIR, "tir"},
      {D3D12_FL_ITEM_RUNTIME_1082_11_1, "runtime_1082"},
      {D3D12_FL_ITEM_BINDING_TIER2, "binding_tier2"},
      {D3D12_FL_ITEM_TILED_TIER2, "tiled_tier2"},
      {D3D12_FL_ITEM_TYPED_UAV_LOAD, "typed_uav_load"},
      {D3D12_FL_ITEM_SHADER_MODEL_12_0, "shader_model"},
   };
   unsigned i;

   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
      CHECK(strcmp(d3d12_fl_item_name(names[i].item), names[i].name) == 0);
   /* 14 项加 D3D12_FL_ITEM_NONE。 */
   CHECK(D3D12_FL_ITEM_SHADER_MODEL_12_0 == 14);
   CHECK((unsigned)D3D12_FL_ITEM_LOGIC_OP > (unsigned)D3D12_FL_ITEM_SHADER_MODEL_11_0);
   CHECK((unsigned)D3D12_FL_ITEM_BINDING_TIER2 >
         (unsigned)D3D12_FL_ITEM_RUNTIME_1082_11_1);
}

static void
case_all_pass(void)
{
   struct d3d12_fl_inputs in = all_pass_inputs();

   check_decide(__LINE__, &in, 12, -1, D3D12_FL_ITEM_NONE, 0, 0);

   /* 开发板现状的平铺资源层级：12_0 停在 tiled_tier2，最高档 11_1。 */
   in.tiled_tier = 0;
   check_decide(__LINE__, &in, 11, D3D12_FL_SLOT_12_0,
                D3D12_FL_ITEM_TILED_TIER2, 2, 0);
}

static void
case_board_snapshot(void)
{
   const struct d3d12_fl_inputs in = board_inputs();

   /* 11_0 通过；11_1 的第一项是逻辑运算，能力为假时格式位按 0 算。 */
   check_decide(__LINE__, &in, 10, D3D12_FL_SLOT_11_1, D3D12_FL_ITEM_LOGIC_OP,
                11, 0);
}

/* 开发板现状快照加上本驱动现在的三项回答：1006 的逻辑运算能力与 11 种格式位都报
 * （架构号 10）、11_1 的强制采样数路径可用、1082 的无输出渲染采样数是 0x1d。
 * 11_0 与 11_1 都通过，12_0 的第一条不满足是平铺资源层级 2。 */
static void
case_board_after_reports(void)
{
   struct d3d12_fl_inputs in = board_inputs();

   in.logic_op = 1;
   in.logic_op_formats = 11;
   in.tir = 1;
   in.no_output_samples = 0x1d;
   check_decide(__LINE__, &in, 11, D3D12_FL_SLOT_12_0,
                D3D12_FL_ITEM_TILED_TIER2, 2, 0);
}

static void
case_single_items(void)
{
   struct d3d12_fl_inputs in;

   /* 11_0：只计算开关。 */
   in = all_pass_inputs();
   in.compute_only = 1;
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0,
                D3D12_FL_ITEM_COMPUTE_ONLY, 0, 1);

   /* 11_0：几何、外壳、域三个阶段（RK_VK_GS=0）。 */
   in = all_pass_inputs();
   in.graphics_stages = 0;
   in.max_viewports = 1;
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0,
                D3D12_FL_ITEM_GRAPHICS_STAGES, 1, 0);

   /* 11_0：视口数。 */
   in = all_pass_inputs();
   in.max_viewports = 1;
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0, D3D12_FL_ITEM_VIEWPORTS,
                16, 1);

   /* 11_0：行主序纹理回答为真（必须为假）。 */
   in = all_pass_inputs();
   in.row_major = 1;
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0, D3D12_FL_ITEM_ROW_MAJOR,
                0, 1);

   /* 11_0：着色器模型低于 5.1。 */
   in = all_pass_inputs();
   in.shader_model = 0x50;
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0,
                D3D12_FL_ITEM_SHADER_MODEL_11_0, 0x51, 0x50);

   /* 11_1：逻辑运算能力为真但只有 10 种格式有位。 */
   in = all_pass_inputs();
   in.logic_op_formats = 10;
   check_decide(__LINE__, &in, 10, D3D12_FL_SLOT_11_1, D3D12_FL_ITEM_LOGIC_OP,
                11, 10);

   /* 11_1：绑定层级 1。 */
   in = all_pass_inputs();
   in.binding_tier = 1;
   check_decide(__LINE__, &in, 10, D3D12_FL_SLOT_11_1, D3D12_FL_ITEM_UAV64, 2,
                1);

   /* 11_1：顶点阶段不能写。 */
   in = all_pass_inputs();
   in.vertex_stores = 0;
   check_decide(__LINE__, &in, 10, D3D12_FL_SLOT_11_1, D3D12_FL_ITEM_UAV64, 2,
                1);

   /* 11_1：后端没有强制采样数路径。 */
   in = all_pass_inputs();
   in.tir = 0;
   check_decide(__LINE__, &in, 10, D3D12_FL_SLOT_11_1, D3D12_FL_ITEM_TIR, 1, 0);

   /* 12_0：类型化 UAV 读的能力为假，格式位按 0 算。 */
   in = all_pass_inputs();
   in.typed_uav_load = 0;
   check_decide(__LINE__, &in, 11, D3D12_FL_SLOT_12_0,
                D3D12_FL_ITEM_TYPED_UAV_LOAD, 18, 0);

   /* 12_0：只有 17 种格式有位。 */
   in = all_pass_inputs();
   in.typed_uav_formats = 17;
   check_decide(__LINE__, &in, 11, D3D12_FL_SLOT_12_0,
                D3D12_FL_ITEM_TYPED_UAV_LOAD, 18, 17);

   /* 12_0 的 binding_tier2 在 d3d12_fl_decide 里不会被走到：11_1 的 uav64 已经要求
    * 绑定层级不低于 2。这一项留给 12_0 的等级要求本身，直接调这一档的判定函数核。 */
   {
      struct d3d12_fl_level_result lv = {0};

      in = all_pass_inputs();
      in.binding_tier = 1;
      CHECK(!d3d12_fl_check_12_0(&in, &lv));
      CHECK(lv.item == D3D12_FL_ITEM_BINDING_TIER2);
      CHECK(lv.need == 2);
      CHECK(lv.have == 1);
      /* 11_1 先停在 uav64，12_0 不再判定。 */
      check_decide(__LINE__, &in, 10, D3D12_FL_SLOT_11_1, D3D12_FL_ITEM_UAV64,
                   2, 1);
   }

   /* 12_0：着色器模型 5.1（11_0 通过，12_0 要 6.0）。 */
   in = all_pass_inputs();
   in.shader_model = 0x51;
   check_decide(__LINE__, &in, 11, D3D12_FL_SLOT_12_0,
                D3D12_FL_ITEM_SHADER_MODEL_12_0, 0x60, 0x51);

   /* 清零的输入：几何阶段为假先不满足，不崩溃。 */
   in = (struct d3d12_fl_inputs){0};
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0,
                D3D12_FL_ITEM_GRAPHICS_STAGES, 1, 0);
}

static void
case_runtime_1082(void)
{
   struct d3d12_fl_inputs in;

   /* 11_1 的无输出采样数：缺 8、缺 16 各一例。 */
   in = all_pass_inputs();
   in.no_output_samples = 0x0d; /* 1、4、8 */
   check_decide(__LINE__, &in, 10, D3D12_FL_SLOT_11_1,
                D3D12_FL_ITEM_RUNTIME_1082_11_1, 0x1d, 0x0d);

   in = all_pass_inputs();
   in.no_output_samples = 0x1c; /* 4、8、16 */
   check_decide(__LINE__, &in, 10, D3D12_FL_SLOT_11_1,
                D3D12_FL_ITEM_RUNTIME_1082_11_1, 0x1d, 0x1c);

   /* 含全部四位时通过；多报 2 号位也通过。 */
   in = all_pass_inputs();
   in.no_output_samples = 0x1f;
   check_decide(__LINE__, &in, 12, -1, D3D12_FL_ITEM_NONE, 0, 0);

   /* 11_0 的视口堆与采样器堆上限。 */
   in = all_pass_inputs();
   in.max_views = 999999;
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0,
                D3D12_FL_ITEM_RUNTIME_1082_11_0, 1000000, 999999);

   in = all_pass_inputs();
   in.max_samplers = 3999;
   in.max_samplers_with_static = 2048;
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0,
                D3D12_FL_ITEM_RUNTIME_1082_11_0, 4000, 3999);

   in = all_pass_inputs();
   in.max_samplers_with_static = 2047;
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0,
                D3D12_FL_ITEM_RUNTIME_1082_11_0, 2048, 2047);

   /* 带静态采样器的上限大于总上限：要求值写总上限，实际值写前者。 */
   in = all_pass_inputs();
   in.max_samplers_with_static = 4081;
   check_decide(__LINE__, &in, 2, D3D12_FL_SLOT_11_0,
                D3D12_FL_ITEM_RUNTIME_1082_11_0, 4080, 4081);
}

static void
case_shader_model_code(void)
{
   /* 运行时交给应用的写法原样返回。 */
   CHECK(d3d12_fl_shader_model_code(0x50) == 0x50);
   CHECK(d3d12_fl_shader_model_code(0x51) == 0x51);
   CHECK(d3d12_fl_shader_model_code(0x60) == 0x60);
   CHECK(d3d12_fl_shader_model_code(0x65) == 0x65);
   /* 适配器报出的 D3D12DDI_SHADER_MODEL 正式版取值换成同一写法。 */
   CHECK(d3d12_fl_shader_model_code(0x00050015) == 0x51);
   CHECK(d3d12_fl_shader_model_code(0x00060005) == 0x60);
   CHECK(d3d12_fl_shader_model_code(0x00060055) == 0x65);
   CHECK(d3d12_fl_shader_model_code(0x00060085) == 0x68);

   /* DDI 的 6.5 通过 12_0 的 6.0 要求；DDI 的 5.1 只通过 11_0。 */
   {
      struct d3d12_fl_inputs in = all_pass_inputs();

      in.shader_model = 0x00060055;
      check_decide(__LINE__, &in, 12, -1, D3D12_FL_ITEM_NONE, 0, 0);

      in.shader_model = 0x00050015;
      check_decide(__LINE__, &in, 11, D3D12_FL_SLOT_12_0,
                   D3D12_FL_ITEM_SHADER_MODEL_12_0, 0x60, 0x51);
   }
}

static void
case_final_level(void)
{
   static const struct {
      int set;
      int known;
      unsigned level;
   } switches[] = {
      {0, 0, 0},                                      /* 未设 */
      {1, 1, (unsigned)D3D12_CAPS_LEVEL_1_0_CORE},    /* core */
      {1, 1, (unsigned)D3D12_CAPS_LEVEL_1_0_GENERIC}, /* generic */
      {1, 1, (unsigned)D3D12_CAPS_LEVEL_11_0},
      {1, 1, (unsigned)D3D12_CAPS_LEVEL_11_1},
      {1, 1, D3D12_FL_LEVEL_12_0},
      {1, 0, (unsigned)D3D12_CAPS_LEVEL_1_0_CORE}, /* 未认出的原文 */
   };
   static const unsigned highests[] = {2, 10, 11, 12};
   unsigned h;
   unsigned s;
   int compute_only;

   for (h = 0; h < sizeof(highests) / sizeof(highests[0]); h++) {
      for (s = 0; s < sizeof(switches) / sizeof(switches[0]); s++) {
         for (compute_only = 0; compute_only <= 1; compute_only++) {
            unsigned want = highests[h];
            unsigned got;

            if (switches[s].set) {
               const unsigned cap = switches[s].known
                                       ? switches[s].level
                                       : (unsigned)D3D12_CAPS_LEVEL_1_0_CORE;

               if (cap < want)
                  want = cap;
            }
            if (compute_only && want > (unsigned)D3D12_CAPS_LEVEL_1_0_CORE)
               want = (unsigned)D3D12_CAPS_LEVEL_1_0_CORE;

            got = d3d12_fl_final_level(highests[h], switches[s].level,
                                       switches[s].known, switches[s].set,
                                       compute_only);
            CHECKF(__LINE__, got == want);
            CHECKF(__LINE__, got <= highests[h]);
         }
      }
   }

   /* 几个直接写出的组合。 */
   CHECK(d3d12_fl_final_level(12, 0, 0, 0, 0) == 12);
   CHECK(d3d12_fl_final_level(12, 2, 1, 1, 0) == 2);
   CHECK(d3d12_fl_final_level(12, 1, 1, 1, 0) == 1);
   CHECK(d3d12_fl_final_level(11, 12, 1, 1, 0) == 11);
   CHECK(d3d12_fl_final_level(10, 11, 1, 1, 0) == 10);
   CHECK(d3d12_fl_final_level(2, 1, 1, 1, 0) == 1);
   CHECK(d3d12_fl_final_level(12, 2, 0, 1, 0) == 2);
   CHECK(d3d12_fl_final_level(12, 0, 0, 0, 1) == 2);
   CHECK(d3d12_fl_final_level(1, 0, 0, 0, 0) == 1);
   CHECK(d3d12_fl_final_level(1, 0, 0, 0, 1) == 1);
}

static void
case_binding_tier_allowed(void)
{
   static const unsigned levels[] = {1, 2, 10, 11, 12, 14};
   static const unsigned tiers[] = {1, 2, 3};
   unsigned l;
   unsigned t;

   for (l = 0; l < sizeof(levels) / sizeof(levels[0]); l++) {
      for (t = 0; t < sizeof(tiers) / sizeof(tiers[0]); t++) {
         const int want = tiers[t] < 3 || levels[l] >= 11;

         CHECKF(__LINE__, d3d12_fl_binding_tier_allowed(levels[l], tiers[t]) ==
                             want);
      }
   }
}

static void
case_level_values(void)
{
   /* D3D12DDI_3DPIPELINELEVEL 的全部取值，加 0 与 3～9、15 这些头文件里没有的
    * 取值（"未定"一类）。 */
   static const unsigned levels[] = {1,  2,  10, 11, 12, 13, 14,
                                     0,  3,  4,  5,  6,  7,  8,
                                     9,  15};
   static const unsigned highests[] = {2, 10, 11, 12};
   unsigned h;
   unsigned l;
   int known;

   for (h = 0; h < sizeof(highests) / sizeof(highests[0]); h++) {
      for (l = 0; l < sizeof(levels) / sizeof(levels[0]); l++) {
         for (known = 0; known <= 1; known++) {
            const unsigned got =
               d3d12_fl_final_level(highests[h], levels[l], known, 1, 0);

            CHECKF(__LINE__, got == 1 || got == 2 || got >= 10);
            CHECKF(__LINE__, got <= highests[h]);
            CHECKF(__LINE__, got <= 12);
         }
      }
   }

   /* 不合法的开关等级按 1_0_CORE；1_0_GENERIC 只在开关报它时出现。 */
   CHECK(d3d12_fl_final_level(12, 0, 0, 1, 0) == 2);
   CHECK(d3d12_fl_final_level(12, 3, 1, 1, 0) == 2);
   CHECK(d3d12_fl_final_level(12, 15, 1, 1, 0) == 12);
   CHECK(d3d12_fl_final_level(12, 1, 1, 1, 0) == 1);
}

int
main(void)
{
   case_item_names();
   case_all_pass();
   case_board_snapshot();
   case_board_after_reports();
   case_single_items();
   case_runtime_1082();
   case_shader_model_code();
   case_final_level();
   case_binding_tier_allowed();
   case_level_values();

   printf("d3d12_fl_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
