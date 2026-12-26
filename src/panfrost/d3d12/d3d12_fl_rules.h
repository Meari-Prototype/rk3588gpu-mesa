/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 功能等级逐项判定的纯函数（模块文档 rk3588gpu-win/docs/d3d12/loading/feature-level-11-1/）。
 *
 * 输入是各能力回答函数已经算好的一份快照（struct d3d12_fl_inputs），输出是 11_0、
 * 11_1、12_0 三档各自的结论与最高通过档。d3d12_caps.c 在打开适配器时组装输入、按
 * 结论定最终等级并写日志；本头只比较数值：不读环境变量、不调 PanVK、不建设备、
 * 不写日志。本头不引 windows.h 与 d3d12umddi.h，等级数值与 D3D12DDI_3DPIPELINELEVEL
 * 相同，电脑上可以单独编译；单测直接 include 本文件，逐项输入边界取值。
 *
 * 判定次序按功能等级表的次序：11_0 依次是只计算开关、几何与外壳与域三个阶段、视口数、
 * 行主序纹理、1082 的运行时上限、着色器模型；11_1 依次是逻辑运算、各阶段的 64 个
 * 可读写资源、强制采样数路径、1082 的无输出采样数；12_0 依次是绑定层级 2、平铺资源
 * 层级 2、类型化 UAV 读、着色器模型。每档只记第一条不满足的项，更高档不再判定
 * （skipped），与 D3D11 一侧的自查相同（src/gallium/frontends/d3d10umd/
 * common/FlLimitCheck.h 的 LevelCheck）。与 vkd3d-proton 的判定相比多出"运行时一致性"一类
 * 项（1082 的堆上限与无输出采样数、只计算开关）：本驱动的回答要经过 D3D12Core.dll
 * 的核对，vkd3d-proton 不经过。
 *
 * 文档：D12-LOAD-FL111
 */

#ifndef D3D12_FL_RULES_H
#define D3D12_FL_RULES_H

#include <string.h>

#include "d3d12_caps_rules.h"

/* 12_0 的等级数值（D3D12DDI_3DPIPELINELEVEL_12_0，12）。d3d12_caps_rules.h 的
 * 等级枚举列到 12_0，本头的判定档值取同一个数（11_0、11_1 与 12_0 三档逐项判定）。 */
#define D3D12_FL_LEVEL_12_0 12u

/* 11_0 要求着色器模型不低于 5.1，12_0 要求不低于 6.0。取值是按
 * d3d12_fl_shader_model_code 的写法（5.1 是 0x51，6.0 是 0x60）。 */
#define D3D12_FL_SHADER_MODEL_5_1 0x51u
#define D3D12_FL_SHADER_MODEL_6_0 0x60u

/* 11_1 与 12_0 的格式能力要求：11 种可渲染的 UINT 格式都报逻辑运算位，18 种格式都报
 * 类型化 UAV 读位（格式号与位见模块文档 caps/design.md 的回答表）。 */
#define D3D12_FL_LOGIC_OP_FORMATS 11u
#define D3D12_FL_TYPED_UAV_FORMATS 18u

/* 11_0 要的视口与裁剪框数。几何模拟关闭时 PanVK 报 1，规则值随之取 1：此时
 * graphics_stages 已经先不满足，视口一项只影响原因行。 */
#define D3D12_FL_VIEWPORTS 16u

/* 判定项。次序就是判定的次序：11_0 六项、11_1 四项、12_0 四项。shader_model 与
 * runtime_1082 在 11_0 与 11_1／12_0 里各占一个枚举值（同一项在两档的要求值不同），
 * 日志名相同，档位由调用方的日志行给出。D3D12_FL_ITEM_NONE 表示这一档全部通过。 */
enum d3d12_fl_item {
   D3D12_FL_ITEM_NONE = 0,

   /* 11_0。只计算设备只报 1_0_CORE：开关为真时 11_0 不满足。 */
   D3D12_FL_ITEM_COMPUTE_ONLY,
   /* 几何、外壳、域三个阶段是 11_0 的必需能力（功能等级表 11_0 列）。架构号 10 且
    * PanVK 的几何着色器开关不为 "0" 时报出，与 PanVK 的 has_gs 同一判据。 */
   D3D12_FL_ITEM_GRAPHICS_STAGES,
   /* 11_0 要 16 个视口与裁剪框。PanVK 的 multiViewport 与 maxViewports 随 has_gs：
    * 几何模拟打开时报 16，关闭时报 1。 */
   D3D12_FL_ITEM_VIEWPORTS,
   /* 1060 的 SupportsRowMajorTexture 必须为假：报真而内核驱动不报
    * CrossAdapterResourceTexture 时，运行时在 11_0 及以上等级的建设备以
    * "Driver set D3D12DDICAPS_TEXTURE_LAYOUT::SupportsRowMajorTexture but not
    * DXGK_VIDMMCAPS::CrossAdapterResourceTexture." 销毁设备（模块文档
    * caps/platform.md 的"行主序纹理与跨适配器纹理"）。 */
   D3D12_FL_ITEM_ROW_MAJOR,
   /* 1082 的运行时上限（视口堆与两个采样器堆）：11_0 起运行时收下回答之后立即核对，
    * 不满足时以 0x887A0020 销毁设备。 */
   D3D12_FL_ITEM_RUNTIME_1082_11_0,
   /* 11_0 要求着色器模型不低于 5.1。 */
   D3D12_FL_ITEM_SHADER_MODEL_11_0,

   /* 11_1。逻辑运算：1006 的 OutputMergerLogicOp 为真，且 11 种可渲染的 UINT 格式
    * 都报 OUTPUT_MERGER_LOGIC_OP 位。 */
   D3D12_FL_ITEM_LOGIC_OP,
   /* 各阶段 64 个可读写资源：资源绑定层级 2 起 UAV 为每阶段 64 个，且顶点阶段要能写
    * （vertexPipelineStoresAndAtomics 的规则值为真）。两项折成一个比较值：都满足时
    * 2，有一项不满足时 1（绑定层级本身低于 2 时取层级值），需要 2。 */
   D3D12_FL_ITEM_UAV64,
   /* 与目标无关的光栅化要后端按强制采样数画（PanVK 帧缓冲描述符的采样图样一路与
    * 片元覆盖加宽）。后端报路径可用时为 1。 */
   D3D12_FL_ITEM_TIR,
   /* 11_1 起 1082 的无输出渲染采样数要含 1、4、8、16 四个采样数（掩码 0x1d）。 */
   D3D12_FL_ITEM_RUNTIME_1082_11_1,

   /* 12_0。绑定层级不低于 2：运行时以
    * "FL12+ driver incorrectly did not report support for resource binding tier
    * 2+." 销毁设备。 */
   D3D12_FL_ITEM_BINDING_TIER2,
   /* 平铺资源层级不低于 2：运行时以
    * "FL12+ driver incorrectly did not report support for tiled resources tier
    * 2+." 销毁设备。 */
   D3D12_FL_ITEM_TILED_TIER2,
   /* 类型化 UAV 读：1004 的 TypedUAVLoadAdditionalFormats 为真，且 18 种格式都报
    * UAV_TYPED_LOAD 位。运行时以 "FL 12+ driver incorrectly does not report
    * support for typed UAV load additional formats." 销毁设备。 */
   D3D12_FL_ITEM_TYPED_UAV_LOAD,
   /* 12_0 要求着色器模型不低于 6.0。 */
   D3D12_FL_ITEM_SHADER_MODEL_12_0,
};

/* 项的日志名（英文小写）。两档同名的项返回同一名称。 */
static inline const char *
d3d12_fl_item_name(enum d3d12_fl_item item)
{
   switch (item) {
   case D3D12_FL_ITEM_COMPUTE_ONLY:
      return "compute_only";
   case D3D12_FL_ITEM_GRAPHICS_STAGES:
      return "graphics_stages";
   case D3D12_FL_ITEM_VIEWPORTS:
      return "viewports";
   case D3D12_FL_ITEM_ROW_MAJOR:
      return "row_major";
   case D3D12_FL_ITEM_RUNTIME_1082_11_0:
   case D3D12_FL_ITEM_RUNTIME_1082_11_1:
      return "runtime_1082";
   case D3D12_FL_ITEM_SHADER_MODEL_11_0:
   case D3D12_FL_ITEM_SHADER_MODEL_12_0:
      return "shader_model";
   case D3D12_FL_ITEM_LOGIC_OP:
      return "logic_op";
   case D3D12_FL_ITEM_UAV64:
      return "uav64";
   case D3D12_FL_ITEM_TIR:
      return "tir";
   case D3D12_FL_ITEM_BINDING_TIER2:
      return "binding_tier2";
   case D3D12_FL_ITEM_TILED_TIER2:
      return "tiled_tier2";
   case D3D12_FL_ITEM_TYPED_UAV_LOAD:
      return "typed_uav_load";
   default:
      return "none";
   }
}

/* 判定的一份输入：每项一个字段，存回答值本身。调用方从各能力回答的同一来源取值
 * （d3d12_caps.c），本头不重算 PanVK 的能力。struct 清零即最保守的一份输入。 */
struct d3d12_fl_inputs {
   /* 11_0 */
   int compute_only;            /* 只计算开关（RK_D3D12_COMPUTE_ONLY）的判定结果 */
   int graphics_stages;         /* 架构号 10 且几何着色器开关不关闭 */
   unsigned max_viewports;      /* PanVK 的 maxViewports（几何模拟关时为 1） */
   int row_major;               /* 1060 的 SupportsRowMajorTexture */
   unsigned no_output_samples;  /* 1082 的 SupportedSampleCountsWithNoOutputs */
   unsigned max_samplers;       /* 1082 的 MaxSamplerDescriptorHeapSize */
   unsigned max_samplers_with_static; /* 1082 的 ...WithStaticSamplers */
   unsigned max_views;          /* 1082 的 MaxViewDescriptorHeapSize */
   unsigned shader_model;       /* 1012 的最高一档（见 d3d12_fl_shader_model_code） */

   /* 11_1 */
   int logic_op;                /* 1006 的 OutputMergerLogicOp */
   unsigned logic_op_formats;   /* 11 种 UINT 格式里有逻辑运算位的个数 */
   unsigned binding_tier;       /* 1006 的 ResourceBindingTier */
   int vertex_stores;           /* vertexPipelineStoresAndAtomics 的规则值 */
   int tir;                     /* 后端报强制采样数路径可用 */

   /* 12_0 */
   unsigned tiled_tier;         /* 1006 的 TiledResourcesTier */
   int typed_uav_load;          /* 1004 的 TypedUAVLoadAdditionalFormats */
   unsigned typed_uav_formats;  /* 18 种格式里有类型化 UAV 读位的个数 */
};

/* 一档的结论。item 为 D3D12_FL_ITEM_NONE 表示这一档通过；不通过时 item 是第一条
 * 不满足的项，need 与 have 是原因行要写的两个值。skipped 为 1 表示这一档低于前面
 * 某一档、没有判定。 */
struct d3d12_fl_level_result {
   enum d3d12_fl_item item;
   unsigned need;
   unsigned have;
   int skipped;
};

/* 结果里三档的下标，与等级数值从小到大一致。 */
enum d3d12_fl_level_slot {
   D3D12_FL_SLOT_11_0 = 0,
   D3D12_FL_SLOT_11_1 = 1,
   D3D12_FL_SLOT_12_0 = 2,
   D3D12_FL_SLOT_COUNT = 3,
};

struct d3d12_fl_result {
   struct d3d12_fl_level_result levels[D3D12_FL_SLOT_COUNT];
   /* 逐项判定的最高档（D3D12_CAPS_LEVEL_* 与 D3D12_FL_LEVEL_12_0 的数值）。11_0
    * 不满足时是 D3D12_CAPS_LEVEL_1_0_CORE，不是 1_0_GENERIC：普通级只在显式要求时
    * 报。 */
   unsigned highest;
};

/* 着色器模型换成"主版本在高 4 位、次版本在低 4 位"的两位十六进制比较值（6.5 是
 * 0x65）。适配器报出的是 D3D12DDI_SHADER_MODEL 的正式版取值（6.5 是 0x00060055），
 * 运行时交给应用的是 D3D_SHADER_MODEL（6.5 是 0x65），两种来源在这里换成同一写法：
 * 主版本取 [19:16]、次版本取 [7:4]；小于 0x100 的取值已是这一写法，原样返回。 */
static inline unsigned
d3d12_fl_shader_model_code(unsigned model)
{
   if (model < 0x100u)
      return model;
   return ((model >> 16) << 4) | ((model >> 4) & 0xfu);
}

/* 1082 的运行时核对：通过与否由 d3d12_caps_options_0102_runtime_reject 判定，这里
 * 只为原因行取出第一条不满足的条件的要求值与实际值。次序与那一函数相同，阈值用它的
 * 同一组常量：视口堆、采样器堆、带静态采样器的采样器堆、无输出采样数。level 是这一
 * 档的等级数值（11_0 或 11_1）。need 与 have 不得为空。 */
static inline void
d3d12_fl_runtime_1082_values(unsigned level, const struct d3d12_fl_inputs *in,
                             unsigned *need, unsigned *have)
{
   *need = 0;
   *have = 0;
   if (in->max_views < D3D12_CAPS_RUNTIME_MIN_VIEW_HEAP) {
      *need = D3D12_CAPS_RUNTIME_MIN_VIEW_HEAP;
      *have = in->max_views;
      return;
   }
   if (level < (unsigned)D3D12_CAPS_LEVEL_11_0)
      return;
   if (in->max_samplers < D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP) {
      *need = D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP;
      *have = in->max_samplers;
      return;
   }
   if (in->max_samplers_with_static <
       D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP_WITH_STATIC) {
      *need = D3D12_CAPS_RUNTIME_MIN_SAMPLER_HEAP_WITH_STATIC;
      *have = in->max_samplers_with_static;
      return;
   }
   if (in->max_samplers_with_static > in->max_samplers) {
      *need = in->max_samplers;
      *have = in->max_samplers_with_static;
      return;
   }
   if (level < (unsigned)D3D12_CAPS_LEVEL_11_1)
      return;
   *need = D3D12_CAPS_RUNTIME_NO_OUTPUT_SAMPLE_COUNTS;
   *have = in->no_output_samples;
}

static inline void
d3d12_fl_set_unmet(struct d3d12_fl_level_result *lv, enum d3d12_fl_item item,
                   unsigned need, unsigned have)
{
   lv->item = item;
   lv->need = need;
   lv->have = have;
}

/* 11_0 的六项，次序与枚举相同。返回 1 表示这一档通过，否则把第一条不满足的项写进
 * lv。in 与 lv 不得为空。 */
static inline int
d3d12_fl_check_11_0(const struct d3d12_fl_inputs *in,
                    struct d3d12_fl_level_result *lv)
{
   unsigned need;
   unsigned have;

   if (in->compute_only != 0) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_COMPUTE_ONLY, 0,
                         (unsigned)in->compute_only);
      return 0;
   }
   if (in->graphics_stages == 0) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_GRAPHICS_STAGES, 1, 0);
      return 0;
   }
   need = in->graphics_stages ? D3D12_FL_VIEWPORTS : 1u;
   if (in->max_viewports < need) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_VIEWPORTS, need, in->max_viewports);
      return 0;
   }
   if (in->row_major != 0) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_ROW_MAJOR, 0,
                         (unsigned)in->row_major);
      return 0;
   }
   if (d3d12_caps_options_0102_runtime_reject(
          (unsigned)D3D12_CAPS_LEVEL_11_0, in->no_output_samples,
          in->max_samplers, in->max_samplers_with_static, in->max_views) !=
       NULL) {
      d3d12_fl_runtime_1082_values((unsigned)D3D12_CAPS_LEVEL_11_0, in, &need,
                                   &have);
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_RUNTIME_1082_11_0, need, have);
      return 0;
   }
   have = d3d12_fl_shader_model_code(in->shader_model);
   if (have < D3D12_FL_SHADER_MODEL_5_1) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_SHADER_MODEL_11_0,
                         D3D12_FL_SHADER_MODEL_5_1, have);
      return 0;
   }
   return 1;
}

/* 11_1 的四项，次序与枚举相同。 */
static inline int
d3d12_fl_check_11_1(const struct d3d12_fl_inputs *in,
                    struct d3d12_fl_level_result *lv)
{
   unsigned need;
   unsigned have;

   /* 逻辑运算能力为假时格式位一并按 0 算：原因行写出 0/11，指出缺的是整项能力。 */
   have = in->logic_op ? in->logic_op_formats : 0;
   if (have < D3D12_FL_LOGIC_OP_FORMATS) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_LOGIC_OP,
                         D3D12_FL_LOGIC_OP_FORMATS, have);
      return 0;
   }
   if (in->binding_tier < 2 || !in->vertex_stores) {
      have = in->binding_tier < 2 ? in->binding_tier : 1;
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_UAV64, 2, have);
      return 0;
   }
   if (!in->tir) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_TIR, 1, 0);
      return 0;
   }
   if (d3d12_caps_options_0102_runtime_reject(
          (unsigned)D3D12_CAPS_LEVEL_11_1, in->no_output_samples,
          in->max_samplers, in->max_samplers_with_static, in->max_views) !=
       NULL) {
      d3d12_fl_runtime_1082_values((unsigned)D3D12_CAPS_LEVEL_11_1, in, &need,
                                   &have);
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_RUNTIME_1082_11_1, need, have);
      return 0;
   }
   return 1;
}

/* 12_0 的四项，次序与枚举相同。 */
static inline int
d3d12_fl_check_12_0(const struct d3d12_fl_inputs *in,
                    struct d3d12_fl_level_result *lv)
{
   unsigned have;

   if (in->binding_tier < 2) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_BINDING_TIER2, 2,
                         in->binding_tier);
      return 0;
   }
   if (in->tiled_tier < 2) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_TILED_TIER2, 2, in->tiled_tier);
      return 0;
   }
   /* 1004 的类型化 UAV 读能力为假时格式位一并按 0 算，与逻辑运算一项同一写法。 */
   have = in->typed_uav_load ? in->typed_uav_formats : 0;
   if (have < D3D12_FL_TYPED_UAV_FORMATS) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_TYPED_UAV_LOAD,
                         D3D12_FL_TYPED_UAV_FORMATS, have);
      return 0;
   }
   have = d3d12_fl_shader_model_code(in->shader_model);
   if (have < D3D12_FL_SHADER_MODEL_6_0) {
      d3d12_fl_set_unmet(lv, D3D12_FL_ITEM_SHADER_MODEL_12_0,
                         D3D12_FL_SHADER_MODEL_6_0, have);
      return 0;
   }
   return 1;
}

/* 按档、档内按项依次判定，结果写进 out。更高的档在低档不满足时置 skipped，不再
 * 判定。in 与 out 不得为空。 */
static inline void
d3d12_fl_decide(const struct d3d12_fl_inputs *in, struct d3d12_fl_result *out)
{
   memset(out, 0, sizeof(*out));
   out->highest = (unsigned)D3D12_CAPS_LEVEL_1_0_CORE;

   if (!d3d12_fl_check_11_0(in, &out->levels[D3D12_FL_SLOT_11_0])) {
      out->levels[D3D12_FL_SLOT_11_1].skipped = 1;
      out->levels[D3D12_FL_SLOT_12_0].skipped = 1;
      return;
   }
   out->highest = (unsigned)D3D12_CAPS_LEVEL_11_0;

   if (!d3d12_fl_check_11_1(in, &out->levels[D3D12_FL_SLOT_11_1])) {
      out->levels[D3D12_FL_SLOT_12_0].skipped = 1;
      return;
   }
   out->highest = (unsigned)D3D12_CAPS_LEVEL_11_1;

   if (d3d12_fl_check_12_0(in, &out->levels[D3D12_FL_SLOT_12_0]))
      out->highest = D3D12_FL_LEVEL_12_0;
}

/* 最终等级：逐项判定的最高档、开关上限（RK_D3D12_LEVEL）与只计算开关的上限
 * 1_0_CORE 三者取最小。switch_set 为 0 表示开关未设，不设上限；switch_known 为 0
 * 表示开关的原文不被认出，按 1_0_CORE 截断（未认出的取值不放宽）。compute_only 为真
 * 时结果不高于 1_0_CORE。结果只落在定义的档上：低于 11_0 时是 1_0_CORE，普通级只在
 * switch_level 为 1_0_GENERIC 时出现。 */
static inline unsigned
d3d12_fl_final_level(unsigned highest, unsigned switch_level, int switch_known,
                     int switch_set, int compute_only)
{
   unsigned level = highest;

   if (switch_set) {
      const unsigned cap =
         switch_known ? switch_level : (unsigned)D3D12_CAPS_LEVEL_1_0_CORE;

      if (cap < level)
         level = cap;
   }
   if (compute_only && level > (unsigned)D3D12_CAPS_LEVEL_1_0_CORE)
      level = (unsigned)D3D12_CAPS_LEVEL_1_0_CORE;
   /* 作为最后的处理：未认出的开关原文应由调用方以 switch_known=0 交进来；若仍传来 0 与 3～9
    * 一类的数值，按 1_0_CORE 回答，避免把不合法的等级报给 1074 与 1007。 */
   if (level < (unsigned)D3D12_CAPS_LEVEL_11_0 &&
       level != (unsigned)D3D12_CAPS_LEVEL_1_0_GENERIC)
      level = (unsigned)D3D12_CAPS_LEVEL_1_0_CORE;
   return level;
}

/* 资源绑定层级能不能报：层级 3 要求功能等级 11_1（规范的功能等级表
 * "Feature levels | 11.0+ | 11.0+ | 11.1+"，ext-src 的
 * ms-win32-direct3d12/desktop-src/direct3d12/hardware-support.md）；层级 1
 * 与 2 不要求等级。运行时不核对这一条（D3D12Core.dll 10.0.26100.9457 的
 * 0x1801ba050 只在 12_0 及以上要求绑定层级 2），由驱动自守。 */
static inline int
d3d12_fl_binding_tier_allowed(unsigned level, unsigned tier)
{
   if (tier < 3)
      return 1;
   return level >= (unsigned)D3D12_CAPS_LEVEL_11_1;
}

#endif /* D3D12_FL_RULES_H */
