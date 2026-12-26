/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdPolicy_test_priv.h --
 *    UmdPolicy_test.cpp 拆分为核心与 Present / Caps / Resource 三份主题单测后
 *    共用的私有头：包含 UmdPolicy.h、CHECK 宏、全局计数与开关 extern，以及
 *    全部 60 个 test_* 入口原型。
 * 文档：D3D
 */

#ifndef D3D10UMD_UMD_POLICY_TEST_PRIV_H
#define D3D10UMD_UMD_POLICY_TEST_PRIV_H

#include "UmdPolicy.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_policy;

extern bool g_threading_switch_on;
extern int g_failures;
extern unsigned g_checks;

#define CHECK(cond) \
   do { \
      ++g_checks; \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* UmdPolicy_test.cpp（骨架核心，11 个） */
void test_deny_eval_core(void);
void test_deny_default_and_kill_switch(void);
void test_deny_file_normalize(void);
void test_log_sampling_and_cap(void);
void test_pv_adapter_state(void);
void test_pv_adapter_entry(void);
void test_pv_adapter_render_side(void);
void test_pv_qai_luid(void);
void test_registry_switch(void);
void test_adapter_registry_switch(void);
void test_key_line_flush(void);

/* UmdPolicyPresent_test.cpp（呈现与 Present1，16 个） */
void test_present_route_basic(void);
void test_map_fail_report(void);
void test_flip_model_present_fallback(void);
void test_present_gpu_copy_route(void);
void test_present_gpu_switch_and_reasons(void);
void test_gdi_readback_10bit(void);
void test_present_convert_10bit(void);
void test_direct_flip(void);
void test_present_context_and_window_unknown(void);
void test_present_route_window_unknown(void);
void test_present1_args(void);
void test_present1_submit(void);
void test_present_duration(void);
void test_present_subresource(void);
void test_present_resolve_route(void);
void test_present_stage_dda(void);

/* UmdPolicyCaps_test.cpp（接口版本、能力、平铺与线程，21 个） */
void test_d3d11_switch_eval(void);
void test_d3d11_version_table(void);
void test_screen_kind(void);
void test_ddi_interface_pre11_1(void);
void test_caps_answer_11_1(void);
void test_caps_answer_wddm20(void);
void test_caps_answer_default_and_pipeline(void);
void test_cb_window(void);
void test_dxgi_table_version(void);
void test_forced_sample_count(void);
void test_pan_draw_state_tristate(void);
void test_fl11_switch_and_level(void);
void test_ddi_limit_switch(void);
void test_resource_dimension_caps(void);
void test_shader_cache_caps(void);
void test_fl_level_cap_switches(void);
void test_tiled_resource_limits(void);
void test_tiled_pool_and_pipeline(void);
void test_tiled_tier1_caps(void);
void test_video_format_caps_and_format_names(void);
void test_threading_caps(void);

/* UmdPolicyResource_test.cpp（共享分配、拷贝、布局与视频表面，12 个） */
void test_shared_alloc_plan(void);
void test_copy_split_subresource(void);
void test_cpu_invisible_and_subresource_copy(void);
void test_shared_alloc_shape(void);
void test_shared_reject_core(void);
void test_shared_reject_formats_and_errors(void);
void test_shared_open_shape(void);
void test_mappable_default(void);
void test_texture_layout(void);
void test_wddm20_dropped_fields(void);
void test_dsa_variant(void);
void test_displayable_video_alloc(void);

#endif /* D3D10UMD_UMD_POLICY_TEST_PRIV_H */
