/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 能力回答的开关与等级判定段（模块文档
 * rk3588gpu-win/docs/d3d12/loading/caps/）：渲染通道开关、缺省开关状态、
 * 环境变量与关闭文件读取，以及功能等级的逐项判定与最终等级。
 *
 * 从 d3d12_caps.c 按原次序搬出；对外接口见 d3d12_caps.h，与 d3d12_caps.c、
 * d3d12_caps_options.c 共用的内部声明见 d3d12_caps_priv.h。
 *
 * 文档：D12-LOAD-CAPS
 */

#include "d3d12_caps.h"
#include "d3d12_caps_priv.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_format_support.h"
#include "d3d12_log.h"
#include "d3d12_sm_rules.h"

/* 单测用：设了之后不读环境变量，开关都取这份原文
 * （d3d12_caps_set_test_switches；渲染通道与 PanVK 的光追开关也读它）。声明在这里
 * 是因为渲染通道的判定在"实验开关"一节之前就要用它。 */
static const struct d3d12_caps_switches *d3d12_caps_test_in;

/* ---- 渲染通道的开关 ---------------------------------------------------------- */

/* 当前的 RK_D3D12_RPASS 判定：单测钩子优先，否则读进程环境变量。只在扩展特性
 * 查询（只有设备句柄）与打开适配器时快照为空的两条路径上用到；设备对象上不存
 * 开关快照，查询时读的环境变量与打开适配器时快照读的是同一个，进程内不变。 */
static int
caps_render_pass_switch(void)
{
   char text[32];

   if (d3d12_caps_test_in != NULL)
      return d3d12_caps_render_pass_from_text(d3d12_caps_test_in->render_pass);
   return d3d12_caps_render_pass_from_text(
      d3d12_caps_read_env("RK_D3D12_RPASS", text, sizeof(text)));
}

int
d3d12_caps_render_pass_supported(const struct d3d12_caps_switch_state *sw)
{
   if (sw == NULL)
      return caps_render_pass_switch();
   return !sw->render_pass_off;
}

int APIENTRY
d3d12_caps_render_pass_feature_supported(D3D12DDI_HDEVICE hDevice)
{
   (void)hDevice;
   return d3d12_caps_render_pass_supported(NULL);
}

/* 缺省的开关状态：各项开关都未设（等级上限为缺省 11_0、非只计算、支持渲染通道、
 * 打开标记）。hAdapter 为空时用。render_pass_off 按"支持"取 0；kernel_caps 为 0，
 * 没有适配器时也没有内核能力位，标记的合成判定为假。 */
void
d3d12_caps_default_state(struct d3d12_caps_switch_state *out)
{
   static const struct d3d12_caps_switches defaults = { NULL, NULL };

   memset(out, 0, sizeof(*out));
   d3d12_caps_switches_decide(&defaults, out);
   out->render_pass_off = 0;
   /* 没有适配器时也没有硬件事实，后端不报告光追管线，光线追踪层级回答 0
    * （不写原因行）。 */
   out->rt_pipeline_off = 0;
}

/* ---- 实验开关 -------------------------------------------------------------- */

/* 读一个环境变量到 buf：未设或超长时不给原文（按未设处理）。 */
const char *
d3d12_caps_read_env(const char *name, char *buf, size_t buf_size)
{
   DWORD n = GetEnvironmentVariableA(name, buf, (DWORD)buf_size);

   if (n > 0 && n < buf_size)
      return buf;
   return NULL;
}

/* 等级上限的两处关闭文件：固定路径与 DLL 同目录的文件名（reference.md"开关"
 * 表）。文件存在且不是目录即为关闭开关打开。 */
#define D3D12_CAPS_FL11_OFF_PATH "C:\\rock5t\\rk_d3d12_fl11_off.txt"
#define D3D12_CAPS_FL11_OFF_NAME "rk_d3d12_fl11_off.txt"
#define D3D12_CAPS_FILEATTR_INVALID 0xFFFFFFFFul
#define D3D12_CAPS_FILEATTR_DIRECTORY 0x00000010ul

/* GetFileAttributesA 的返回值 → 文件存在且不是目录。 */
static int
d3d12_caps_attrs_enabled(unsigned long attrs)
{
   return attrs != D3D12_CAPS_FILEATTR_INVALID &&
          !(attrs & D3D12_CAPS_FILEATTR_DIRECTORY);
}

/* 本 DLL 自身的模块基址：关闭文件在"加载的那份 DLL 同目录"（与放行门同一
 * 写法）。 */
extern IMAGE_DOS_HEADER __ImageBase;

/* DLL 同目录的 fname 的属性原样；拼不出路径时按不存在算。 */
static unsigned long
d3d12_caps_dll_file_attrs(const char *fname)
{
   char path[MAX_PATH + 32];
   char *s;

   if (!GetModuleFileNameA((HMODULE)&__ImageBase, path, sizeof path))
      return D3D12_CAPS_FILEATTR_INVALID;
   s = strrchr(path, '\\');
   if (s == NULL || (size_t)(s + 1 - path) + strlen(fname) >= sizeof path)
      return D3D12_CAPS_FILEATTR_INVALID;
   memcpy(s + 1, fname, strlen(fname) + 1);
   return GetFileAttributesA(path);
}

/* 把诊断掩码里的字段名按位的次序写成以空格分隔的一串，供开关生效行使用。 */
static void
d3d12_caps_sm_field_names(unsigned mask, char *buf, size_t buf_size)
{
   static const struct {
      unsigned bit;
      const char *name;
   } fields[] = {
      { D3D12_SM_FIELD_NATIVE16, "Native16BitOps" },
      { D3D12_SM_FIELD_GROUP_SHARED_INT64, "AtomicInt64OnGroupShared" },
      { D3D12_SM_FIELD_TYPED_INT64, "AtomicInt64OnTypedResource" },
   };
   size_t used = 0;
   size_t i;

   buf[0] = '\0';
   for (i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
      int n;

      if ((mask & fields[i].bit) == 0)
         continue;
      n = snprintf(buf + used, buf_size - used, "%s%s", used != 0 ? " " : "",
                   fields[i].name);
      if (n < 0 || (size_t)n >= buf_size - used)
         return;
      used += (size_t)n;
   }
}

void
d3d12_caps_read_switches(struct d3d12_caps_switch_state *out)
{
   char level_text[32];
   char compute_only_text[32];
   char sm_max_text[128];
   char sm_false_text[128];
   char sm_true_text[128];
   char render_pass_text[32];
   char rt_pipeline_text[32];
   char markers_text[32];
   char field_names[96];
   struct d3d12_caps_switches in;

   if (d3d12_caps_test_in != NULL) {
      in = *d3d12_caps_test_in;
   } else {
      in.level = d3d12_caps_read_env("RK_D3D12_LEVEL", level_text,
                                     sizeof(level_text));
      in.compute_only = d3d12_caps_read_env("RK_D3D12_COMPUTE_ONLY",
                                            compute_only_text,
                                            sizeof(compute_only_text));
      in.sm_max = d3d12_caps_read_env("RK_D3D12_SM_MAX", sm_max_text,
                                      sizeof(sm_max_text));
      in.sm_false = d3d12_caps_read_env("RK_D3D12_SM_FALSE", sm_false_text,
                                        sizeof(sm_false_text));
      in.sm_true = d3d12_caps_read_env("RK_D3D12_SM_TRUE", sm_true_text,
                                       sizeof(sm_true_text));
      in.render_pass = d3d12_caps_read_env("RK_D3D12_RPASS", render_pass_text,
                                           sizeof(render_pass_text));
      in.rt_pipeline = d3d12_caps_read_env("RK_VK_RT", rt_pipeline_text,
                                           sizeof(rt_pipeline_text));
      in.markers = d3d12_caps_read_env("RK_D3D12_MARKERS", markers_text,
                                       sizeof(markers_text));
   }
   d3d12_caps_switches_decide(&in, out);
   /* 两处 rk_d3d12_fl11_off.txt 把上限压到 1_0_CORE。单测钩子路径不读这台电脑
    * 的文件，两处按不在场算；文件组合由单测直接调纯函数
    * d3d12_caps_level_cap 逐个输入。 */
   {
      unsigned long fixed_attrs = D3D12_CAPS_FILEATTR_INVALID;
      unsigned long dll_attrs = D3D12_CAPS_FILEATTR_INVALID;
      const char *source;
      int fixed_off, dll_off;

      if (d3d12_caps_test_in == NULL) {
         fixed_attrs = GetFileAttributesA(D3D12_CAPS_FL11_OFF_PATH);
         dll_attrs = d3d12_caps_dll_file_attrs(D3D12_CAPS_FL11_OFF_NAME);
      }
      fixed_off = d3d12_caps_attrs_enabled(fixed_attrs);
      dll_off = d3d12_caps_attrs_enabled(dll_attrs);
      out->level = d3d12_caps_level_cap(in.level, fixed_off, dll_off, &source,
                                        &out->level_known);
      out->level_set = in.level != NULL || fixed_off || dll_off;
      snprintf(out->level_source, sizeof(out->level_source), "%s", source);
   }
   d3d12_sm_switches_decide(&in, out);
   /* 渲染通道开关按"关闭"取反存放：只有 "0" 关，未设与其它取值都支持。 */
   out->render_pass_off = !d3d12_caps_render_pass_from_text(in.render_pass);
   /* PanVK 的光追开关：按"关闭"取反存放，只有 "0" 关。后端报不报光追管线
    * 还要看架构号，合成在能力回答那一侧（d3d12_caps_rt_for_adapter）。 */
   out->rt_pipeline_off = !d3d12_caps_rt_pipeline_switch_from_text(in.rt_pipeline);

   /* 取值不被认出时写一行原因再按缺省处理：开发板上只看得到结果，没有这一行
    * 就分不清开关拼错与缺省。未设的开关不写行。 */
   if (!out->level_known) {
      D3D12_LOG_ONCE("level value",
                     "caps switch: RK_D3D12_LEVEL=\"%s\": unknown value, "
                     "ignored (accepted: core, generic, 11_0; the level stays "
                     "%s)",
                     in.level ? in.level : "",
                     d3d12_caps_level_name((unsigned)out->level));
   }
   if (!out->compute_only_known) {
      D3D12_LOG_ONCE("compute_only value",
                     "caps switch: RK_D3D12_COMPUTE_ONLY=\"%s\": unknown "
                     "value, use 0 (accepted: 0, 1)",
                     in.compute_only ? in.compute_only : "");
   }
   if (!out->markers_known) {
      D3D12_LOG_ONCE("markers value",
                     "caps switch: RK_D3D12_MARKERS=\"%s\": unknown value, "
                     "use 1 (accepted: 0, 1)",
                     in.markers ? in.markers : "");
   }
   if (!out->sm_max_known) {
      D3D12_LOG_ONCE("sm max value",
                     "caps switch: RK_D3D12_SM_MAX=\"%s\": unknown value, no "
                     "cap (accepted: 6_0, 6_1, 6_2, 6_3, 6_4, 6_5, 6_6, 6_7, "
                     "6_8, 6_9)",
                     in.sm_max ? in.sm_max : "");
   }
   if (!out->sm_false_known) {
      D3D12_LOG_ONCE("sm false value",
                     "caps switch: RK_D3D12_SM_FALSE=\"%s\": unknown field "
                     "name, the known names are applied (accepted: "
                     "Native16BitOps, AtomicInt64OnGroupShared, "
                     "AtomicInt64OnTypedResource, all)",
                     in.sm_false ? in.sm_false : "");
   }
   if (!out->sm_true_known) {
      D3D12_LOG_ONCE("sm true value",
                     "caps switch: RK_D3D12_SM_TRUE=\"%s\": unknown field "
                     "name, the known names are applied (accepted: "
                     "Native16BitOps, AtomicInt64OnGroupShared, "
                     "AtomicInt64OnTypedResource, all)",
                     in.sm_true ? in.sm_true : "");
   }

   /* 三个着色器模型开关只用于诊断，生效时每次打开适配器各写一行。 */
   if (out->sm_max != 0) {
      d3d12_log("caps switch: RK_D3D12_SM_MAX=%s is a diagnostic switch: the "
                "shader model list (1012) stops at %s at most and the 1004 "
                "fields follow it",
                in.sm_max ? in.sm_max : "",
                d3d12_sm_rules_model_name_dotted(
                   (D3D12DDI_SHADER_MODEL)out->sm_max));
   }
   if (out->sm_false != 0) {
      d3d12_caps_sm_field_names(out->sm_false, field_names, sizeof(field_names));
      d3d12_log("caps switch: RK_D3D12_SM_FALSE=%s is a diagnostic switch: "
                "1004 answers FALSE for %s",
                in.sm_false ? in.sm_false : "", field_names);
   }
   if (out->sm_true != 0) {
      d3d12_caps_sm_field_names(out->sm_true, field_names, sizeof(field_names));
      d3d12_log("caps switch: RK_D3D12_SM_TRUE=%s is a diagnostic switch: "
                "1004 answers %s by GPU support alone, ignoring the shader "
                "model the D3D12 runtime requires",
                in.sm_true ? in.sm_true : "", field_names);
   }
   if ((out->sm_true & out->sm_false & D3D12_SM_FIELD_NATIVE16) != 0) {
      D3D12_LOG_ONCE("sm true false native16",
                     "caps switch: RK_D3D12_SM_TRUE and RK_D3D12_SM_FALSE "
                     "both name Native16BitOps: answered FALSE");
   }
   if ((out->sm_true & out->sm_false & D3D12_SM_FIELD_GROUP_SHARED_INT64) != 0) {
      D3D12_LOG_ONCE("sm true false group shared int64",
                     "caps switch: RK_D3D12_SM_TRUE and RK_D3D12_SM_FALSE "
                     "both name AtomicInt64OnGroupShared: answered FALSE");
   }
   if ((out->sm_true & out->sm_false & D3D12_SM_FIELD_TYPED_INT64) != 0) {
      D3D12_LOG_ONCE("sm true false typed resource int64",
                     "caps switch: RK_D3D12_SM_TRUE and RK_D3D12_SM_FALSE "
                     "both name AtomicInt64OnTypedResource: answered FALSE");
   }
   /* 渲染通道开关关闭时每次打开适配器写一行：开发板上据此确认开关被读到。 */
   if (out->render_pass_off) {
      d3d12_log("caps switch: RK_D3D12_RPASS=\"0\" turns render passes off: "
                "extended feature 10 is not reported and 1006 answers "
                "RenderPassTier=0, the runtime converts render passes");
   }
}

/* ---- 功能等级的逐项判定与最终等级 ------------------------------------------ */

/* 11_0 的几何、外壳、域三个阶段与视口数取同一份判据：架构号 10 且 PanVK 的几何
 * 着色器开关不关闭时报出三个阶段，maxViewports 也随之是 16（panvk_vX_physical_
 * device.c 的 has_gs）；否则只有 1 个视口。与 1006 的
 * VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation 同一
 * 判据，调 d3d12_caps_rules.h 的纯函数，不另写一份。 */
static int
caps_fl_geometry_stages(const struct d3d12_caps_switch_state *sw)
{
   struct d3d12_caps_vp_rt_result res;

   d3d12_caps_vp_rt_index_for_adapter(&sw->hw, d3d12_caps_gs_switch_on(), &res);
   return res.supported;
}

/* 判定项的字段名：原因行的 field= 与 struct d3d12_fl_inputs 的字段同名。一项由两
 * 个字段折成时按实际值指出缺的是哪一个。 */
static const char *
caps_fl_item_field(enum d3d12_fl_item item, const struct d3d12_fl_inputs *in)
{
   switch (item) {
   case D3D12_FL_ITEM_COMPUTE_ONLY:
      return "compute_only";
   case D3D12_FL_ITEM_GRAPHICS_STAGES:
      return "graphics_stages";
   case D3D12_FL_ITEM_VIEWPORTS:
      return "max_viewports";
   case D3D12_FL_ITEM_ROW_MAJOR:
      return "row_major";
   case D3D12_FL_ITEM_RUNTIME_1082_11_0:
      return d3d12_caps_options_0102_reject_field(
         (unsigned)D3D12_CAPS_LEVEL_11_0, in->no_output_samples,
         in->max_samplers, in->max_samplers_with_static, in->max_views);
   case D3D12_FL_ITEM_RUNTIME_1082_11_1:
      return d3d12_caps_options_0102_reject_field(
         (unsigned)D3D12_CAPS_LEVEL_11_1, in->no_output_samples,
         in->max_samplers, in->max_samplers_with_static, in->max_views);
   case D3D12_FL_ITEM_SHADER_MODEL_11_0:
   case D3D12_FL_ITEM_SHADER_MODEL_12_0:
      return "shader_model";
   case D3D12_FL_ITEM_LOGIC_OP:
      /* 能力位为假时格式位一并按 0 算，缺的是整项能力（d3d12_fl_check_11_1）。 */
      return in->logic_op ? "logic_op_formats" : "logic_op";
   case D3D12_FL_ITEM_UAV64:
      return in->binding_tier < 2 ? "binding_tier" : "vertex_stores";
   case D3D12_FL_ITEM_TIR:
      return "tir";
   case D3D12_FL_ITEM_BINDING_TIER2:
      return "binding_tier";
   case D3D12_FL_ITEM_TILED_TIER2:
      return "tiled_tier";
   case D3D12_FL_ITEM_TYPED_UAV_LOAD:
      return in->typed_uav_load ? "typed_uav_formats" : "typed_uav_load";
   default:
      return "none";
   }
}

void
d3d12_caps_fl_inputs(const struct d3d12_caps_switch_state *sw,
                     struct d3d12_fl_inputs *out)
{
   struct d3d12_caps_0102_values values;
   struct d3d12_sm_inputs sm_in;
   struct d3d12_caps_logic_op_result logic_op;
   const char *sm_unmet = NULL;
   int by_switch = 0;
   int by_ddi = 0;

   memset(out, 0, sizeof(*out));

   /* 11_0。 */
   out->compute_only = sw->compute_only;
   out->graphics_stages = caps_fl_geometry_stages(sw);
   out->max_viewports = out->graphics_stages ? D3D12_FL_VIEWPORTS : 1;
   /* 1060 的行主序纹理：回答全为 0（caps_texture_layout），不支持。 */
   out->row_major = 0;
   d3d12_caps_0102_values(sw, &values);
   out->no_output_samples = values.sample_counts_no_outputs;
   out->max_samplers = values.max_samplers;
   out->max_samplers_with_static = values.max_samplers_with_static;
   out->max_views = values.max_views;
   /* 1012 的最高一档，与 1004、1012 的回答同一来源。逐项判定在打开适配器时取值，
    * 本函数不写原因行：行首是 pfnGetCaps，留给 1004、1012 的回答路径写。 */
   out->shader_model = (unsigned)d3d12_caps_reported_shader_model(
      sw, &sm_in, &sm_unmet, &by_switch, &by_ddi, 0);

   /* 11_1。逻辑运算的能力位取 1006 的同一判定（d3d12_caps_logic_op_for_adapter，
    * 与 caps_d3d12_options 同一来源）；格式位在适配器上没有设备，按格式表对这 11
    * 种 UINT 格式逐个判，能力为真时 11 个都报（d3d12_format_support_logic_op_count）。
    * 强制采样数的路径要后端表的入口（cmd_set_forced_sample_count，绘制时把取值交给
    * PanVK）与架构号 10 两项：这一路径按 v10 的帧缓冲描述符与片元覆盖加宽编出。
    * 各阶段 64 个可读写资源：绑定层级取 1006 在同一等级下的回答（sw->level 是最终
    * 等级时与 1006 的回答相等），原因行由 1006 的回答路径写。 */
   d3d12_caps_logic_op_for_adapter(&sw->hw, &logic_op);
   out->logic_op = logic_op.supported;
   out->logic_op_formats =
      d3d12_format_support_logic_op_count(logic_op.supported != 0);
   out->binding_tier = d3d12_caps_adapter_bind_tier(sw, 0);
   out->vertex_stores = out->graphics_stages;
   out->tir = d3d12_device_forced_sample_count_path() &&
              values.arch == D3D12_ARCH_V10;

   /* 12_0。平铺资源层级取 1006 的同一回答函数（caps_tiled_resources_tier，与
    * caps_d3d12_options 同一来源，按 sw->level 判定）。层级 2 要求等级不低于
    * 11_1，等级第一遍按开关取值判、第二遍按写回的等级判；层级随等级只升不降，
    * 第二遍若因此满足 12_0，写回的等级上 1006 仍答同一层级。
    * 1004 的类型化 UAV 读能力恒报真，18 种格式的读位由格式能力的回答接上之后才有值。 */
   out->tiled_tier = d3d12_caps_tiled_resources_tier(sw, 0);
   out->typed_uav_load = 1;
}

/* 两遍判定，写回 sw->level，in 与 res 留第二遍的输入与结论（供调用方写行）。
 * 不写日志。
 *
 * 第一遍只用来定最终等级：资源绑定层级 3 要求等级不低于 11_1，而等级本身由这次
 * 判定得出，两者互相依赖。第一遍的输入里只有绑定层级随等级变，算出的等级写回
 * sw->level；第二遍按写回后的等级重取输入（层级只会从 3 变成 2，而 uav64 与
 * binding_tier2 两项都只要求不低于 2，等级不再变）。判定输入因此与 1006、1082、
 * 1060、1012 的回答值逐项相等，1006 的层级 3 原因行也由回答路径按最终等级写。 */
static unsigned
caps_level_passes(struct d3d12_caps_switch_state *sw,
                  struct d3d12_fl_inputs *in, struct d3d12_fl_result *res)
{
   /* 上限的取值在写回第一遍的等级后仍要用，先留一份。上限始终存在（缺省
    * 11_0），d3d12_caps_level_cap 已把未认出的取值按不设处理，因此后两项恒为
    * 真：不会退回 d3d12_fl_final_level 的 1_0_CORE 作为最后的处理。 */
   const enum d3d12_caps_level switch_level = sw->level;
   unsigned level;

   d3d12_caps_fl_inputs(sw, in);
   d3d12_fl_decide(in, res);
   sw->level = (enum d3d12_caps_level)d3d12_fl_final_level(
      res->highest, (unsigned)switch_level, 1, 1, sw->compute_only);

   d3d12_caps_fl_inputs(sw, in);
   d3d12_fl_decide(in, res);
   level = d3d12_fl_final_level(res->highest, (unsigned)switch_level, 1, 1,
                                sw->compute_only);
   sw->level = (enum d3d12_caps_level)level;
   return level;
}

void
d3d12_caps_level_compute(struct d3d12_caps_switch_state *sw)
{
   struct d3d12_fl_inputs in;
   struct d3d12_fl_result res;

   (void)caps_level_passes(sw, &in, &res);
}

void
d3d12_caps_level_decide(struct d3d12_caps_switch_state *sw)
{
   static const unsigned slots[D3D12_FL_SLOT_COUNT] = {
      (unsigned)D3D12_CAPS_LEVEL_11_0,
      (unsigned)D3D12_CAPS_LEVEL_11_1,
      D3D12_FL_LEVEL_12_0,
   };
   struct d3d12_fl_inputs in;
   struct d3d12_fl_result res;
   unsigned level;
   unsigned below;
   unsigned i;

   /* 四行只按第二遍的结论写。 */
   level = caps_level_passes(sw, &in, &res);
   /* 跳过的档低于逐项判定停下的那一档：11_0 不满足时两档都写 below 11_0。 */
   below = res.levels[D3D12_FL_SLOT_11_1].skipped
              ? (unsigned)D3D12_CAPS_LEVEL_11_0
              : (unsigned)D3D12_CAPS_LEVEL_11_1;

   for (i = 0; i < D3D12_FL_SLOT_COUNT; i++) {
      const struct d3d12_fl_level_result *lv = &res.levels[i];
      const char *name = d3d12_caps_level_name(slots[i]);

      if (lv->skipped) {
         d3d12_log("fl check: %s skipped (below %s)", name,
                   d3d12_caps_level_name(below));
      } else if (lv->item == D3D12_FL_ITEM_NONE) {
         d3d12_log("fl check: %s pass", name);
      } else {
         d3d12_log("fl check: %s unmet item=%s field=%s need=%u have=%u", name,
                   d3d12_fl_item_name(lv->item),
                   caps_fl_item_field(lv->item, &in), lv->need, lv->have);
      }
   }
   d3d12_log("fl level: items=%s switch=%s compute_only=%d answer=%s",
             d3d12_caps_level_name(res.highest),
             sw->level_text[0] != '\0'
                ? sw->level_text
                : (sw->level_set ? "file" : "unset"),
             sw->compute_only,
             d3d12_caps_level_name(level));
}

void
d3d12_caps_set_test_switches(const struct d3d12_caps_switches *in)
{
   d3d12_caps_test_in = in;
}
