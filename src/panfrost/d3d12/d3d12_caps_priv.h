/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 能力回答三份实现文件（d3d12_caps.c、d3d12_caps_options.c 与
 * d3d12_caps_switches.c）之间的内部接口（模块文档
 * rk3588gpu-win/docs/d3d12/loading/caps/）。只给这三份 .c 包含；对外的接口
 * 见 d3d12_caps.h。
 *
 * 文档：D12-LOAD-CAPS
 */

#ifndef D3D12_CAPS_PRIV_H
#define D3D12_CAPS_PRIV_H

#include <stddef.h>

#include "d3d12_caps.h"

#define D3D12_CAPS_N_ELEMENTS(a) (sizeof(a) / sizeof((a)[0]))

/* 一类能力的回答：把回答写进已经清零的 pData，并写一句摘要供日志用。失败时
 * 回答函数自己写原因行。summary 至少 1 字节，始终写成 NUL 结尾。 */
typedef HRESULT (*d3d12_caps_answer_fn)(
   const struct d3d12_caps_switch_state *sw,
   const D3D12DDIARG_GETCAPS *pCaps, char *summary, size_t summary_size);

/* 回答表的一行：类型、可收的各版结构大小与回答函数。 */
struct d3d12_caps_entry {
   D3D12DDICAPS_TYPE type;
   const UINT *data_sizes;
   unsigned data_size_count;
   d3d12_caps_answer_fn answer;
};

/* 采样器反馈层级的判定与依据（1070 与 1006 的 SamplerFeedbackTier 共用）。 */
enum d3d12_caps_sfb_basis {
   D3D12_CAPS_SFB_SUPPORTED = 0,
   /* 后端（PanVK 物理设备的表值）不报 shaderInt64。 */
   D3D12_CAPS_SFB_NO_INT64,
   /* 报出的最高着色器模型低于 6.5。 */
   D3D12_CAPS_SFB_SM_LOW,
   /* 可编程采样位置层级低于 1：运行时不把 ResolveSubresourceRegion 交给驱动。 */
   D3D12_CAPS_SFB_NO_REGION_RESOLVE,
};

struct d3d12_caps_sfb_result {
   unsigned tier;            /* 0 或 90 */
   enum d3d12_caps_sfb_basis basis;
   unsigned shader_model;    /* 报出的最高一档，原因行用它 */
   unsigned psp_tier;        /* 可编程采样位置层级，原因行用它 */
};

/* 1082 的四个回答值。回答函数与逐项判定（d3d12_caps_fl_inputs）取这一份，
 * 避免判定用的值与回答的值各写一处而不一致。
 * 无输出渲染支持的采样数按 GPU 架构号取：架构 10 为 0x1d（1、4、8、16 四个采样
 * 数，2 号位不报），其余架构为 0。这一位与无附件渲染的光栅化采样数取同一个函数
 * （d3d12_fsc_rules.h 的 d3d12_fsc_no_attachment_sample_counts）：管线状态按它挑
 * 无附件渲染的采样数，1082 必须报同一个上限，否则应用可以要一个驱动画不出的
 * 采样数。 */
struct d3d12_caps_0102_values {
   unsigned sample_counts_no_outputs;
   unsigned arch;
   unsigned max_samplers;
   unsigned max_samplers_with_static;
   unsigned max_views;
};

/* 选项段回答表（d3d12_caps_options.c，8 类）。 */
extern const struct d3d12_caps_entry d3d12_caps_options_answers[];
extern const size_t d3d12_caps_options_answers_count;

/* d3d12_caps_switches.c 提供的跨段函数。 */
void
d3d12_caps_default_state(struct d3d12_caps_switch_state *out);

const char *
d3d12_caps_read_env(const char *name, char *buf, size_t buf_size);

/* d3d12_caps.c 提供的跨段函数。 */
HRESULT
d3d12_caps_check_node(const D3D12DDIARG_GETCAPS *pCaps);

void
d3d12_caps_mesh_answer(const struct d3d12_caps_switch_state *sw,
                       D3D12DDI_SHADER_MODEL shader_model,
                       struct d3d12_caps_mesh_result *out);

void
d3d12_caps_mesh_reason(unsigned type, const char *field,
                       const struct d3d12_caps_switch_state *sw,
                       const struct d3d12_caps_mesh_result *mesh,
                       D3D12DDI_SHADER_MODEL shader_model);

/* 名称避让 d3d12_caps_rules.h 的纯函数 d3d12_caps_bind_tier。 */
unsigned
d3d12_caps_adapter_bind_tier(const struct d3d12_caps_switch_state *sw,
                             int write_log);

D3D12DDI_SHADER_MODEL
d3d12_caps_reported_shader_model(const struct d3d12_caps_switch_state *sw,
                                 struct d3d12_sm_inputs *in,
                                 const char **unmet, int *by_switch,
                                 int *by_ddi, int write_log);

void
d3d12_caps_0102_values(const struct d3d12_caps_switch_state *sw,
                       struct d3d12_caps_0102_values *out);

/* d3d12_caps_options.c 提供的跨段函数。 */
D3D12DDI_TILED_RESOURCES_TIER
d3d12_caps_tiled_resources_tier(const struct d3d12_caps_switch_state *sw,
                                int write_log);

struct d3d12_caps_sfb_result
d3d12_caps_sampler_feedback_tier(const struct d3d12_caps_switch_state *sw);

void
d3d12_caps_sampler_feedback_reason(unsigned type,
                                   const struct d3d12_caps_sfb_result *res);

#endif /* D3D12_CAPS_PRIV_H */
