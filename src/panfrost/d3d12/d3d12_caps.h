/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 能力回答的对外接口（模块文档 rk3588gpu-win/docs/d3d12/loading/caps/）。
 *
 * pfnGetCaps 的实现从适配器入口移到本模块：分派规则、回答表与日志行见模块文档
 * design.md 与 reference.md，开关的判定在 d3d12_caps_rules.h（纯函数）。
 * 适配器入口在 OpenAdapter12 放行之后调用 d3d12_caps_read_switches 一次，把结果
 * 存进适配器对象，pfnGetCaps 每次带着这份快照调用 d3d12_caps_get。
 *
 * 文档：D12-LOAD-CAPS
 */

#ifndef D3D12_CAPS_H
#define D3D12_CAPS_H

#include <stdio.h>

#include "d3d12_adapter.h"
#include "d3d12_caps_rules.h"
#include "d3d12_fl_rules.h"
#include "d3d12_sm_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 读能力回答的开关（等级上限 RK_D3D12_LEVEL 与两处 rk_d3d12_fl11_off.txt、
 * RK_D3D12_COMPUTE_ONLY 等）并判定；等级取值不是文档列出的值时写一行原因，
 * 按不设处理（上限仍是缺省 11_0）。OpenAdapter12 在放行门之后调用一次；out
 * 不得为空。本函数只判定开关，不填硬件事实，也不定最终等级；硬件事实填好
 * 之后调用 d3d12_caps_level_decide。 */
void
d3d12_caps_read_switches(struct d3d12_caps_switch_state *out);

/* 逐项判定的输入：按功能等级表的次序从各能力回答的同一来源取值（1006 的资源
 * 绑定层级、1082 的四个堆与采样数、1060 的行主序、1012 的最高一档等），不在判定
 * 里重算 PanVK 的能力。sw 是打开适配器的快照（hw 已填好、level 是最终等级时与
 * 各能力的回答相等），out 不得为空。本函数不写日志：原因行的行首是 pfnGetCaps，
 * 由各能力的回答路径按最终等级写。
 *
 * 尚无回答来源的项按 0：11_1 的逻辑运算（1006 的 OutputMergerLogicOp 与格式能力
 * 位）、强制采样数路径、12_0 的类型化 UAV 读格式数。按 0 即未满足，判定不向上
 * 排到那些档。 */
void
d3d12_caps_fl_inputs(const struct d3d12_caps_switch_state *sw,
                     struct d3d12_fl_inputs *out);

/* 设备后端表有没有强制采样数的入口（cmd_set_forced_sample_count）：返回 1 有、0 没有。
 * 定义在 d3d12_device.c（后端表是设备模块的私有量）；能力回答在适配器上、那一刻没有
 * 设备对象时用，只能看这张表本身登记的入口。逐项判定据此回答 11_1 的 tir 一项，建设备
 * 之后的核对也用这一个回答。单测经 d3d12_device_set_backend_for_test 换表时回答随之
 * 改变；没有后端表（不带 PanVK 一侧的构建）时按没有入口回答。 */
int
d3d12_device_forced_sample_count_path(void);

/* 最终等级：用 d3d12_fl_decide 逐项判定三档，再用 d3d12_fl_final_level 与开关
 * 上限、只计算开关的上限取最小，写回 sw->level；同时按结论写每档一行与最终一行
 * （四行，格式见模块文档）。绑定层级 3 要求等级 11_1，而等级由这次判定得出，因此
 * 先粗判一次定等级、写回后再按最终等级取一次输入重判一次，四行只在后一次写。
 * OpenAdapter12 在填好 sw->hw 之后调用一次，1007、1074、1006 与 1082 的自检都按
 * 写回的这个等级回答。 */
void
d3d12_caps_level_decide(struct d3d12_caps_switch_state *sw);

/* pfnGetCaps 的实现：按类型查回答表、核对 DataSize、由回答函数写 pData。sw 是
 * 打开适配器时读下的开关快照，为空时按缺省回答。返回 S_OK；表外类型
 * E_NOTIMPL；pCaps 为空、pData 为空、DataSize 不是该类型的任一版结构大小，或
 * 带节点号的类型给了 0 以外的节点时 E_INVALIDARG。 */
HRESULT
d3d12_caps_get(const struct d3d12_caps_switch_state *sw,
               const D3D12DDIARG_GETCAPS *pCaps);

/* "只写一次再计数"的原因键的缓冲长度：十进制的类型号（最多 10 位）加最长的
 * 用途后缀（":unsupported"，12 个字符）与结尾的 NUL。 */
#define D3D12_TYPE_KEY_LEN 32

/* 把"类型号 + 用途后缀"（例如 1007 与 ":invalid" 得 "1007:invalid"）写进调用方
 * 的缓冲 buf（size 字节）并返回 buf，交给 D3D12_LOG_ONCE 作原因键。日志模块登
 * 记时复制键的内容，buf 可以是调用方栈上的数组。能力回答与填表共用这一种写
 * 法；what 为空指针时按空串处理。 */
static inline const char *
d3d12_type_key_format(char *buf, size_t size, unsigned long value,
                      const char *what)
{
   snprintf(buf, size, "%lu%s", value, what ? what : "");
   return buf;
}

/* 1004 的 `ShaderSpecifiedStencilRef` 回答（真表示像素着色器可以写模板参考
 * 值）。图形管线状态按同一回答决定写 `SV_StencilRef` 的管线能否建成，两处不
 * 各写一份判断。 */
int
d3d12_caps_shader_stencil_ref_supported(void);

/* PanVK 的几何着色器开关（RK_VK_GS）是否打开：只有值为 "0" 关闭，未设与其它
 * 取值都打开（与 panvk_gs_enabled_init 同一判据）。1006 的视口号与层号输出能力
 * 按它回答，建设备之后的核对也读同一份；读的是本进程的环境变量（Windows 上
 * GetEnvironmentVariableA），与 PanVK 的 os_get_option 同源。 */
int
d3d12_caps_gs_switch_on(void);

/* 渲染通道是否报：1006 的 RenderPassTier 与扩展特性 10 的"报不报"都调本函数
 * 。sw 是打开
 * 适配器时读下的开关快照；sw 为空时（扩展特性查询只有设备句柄）读当前的
 * RK_D3D12_RPASS（单测钩子优先）。只有 RK_D3D12_RPASS 为 "0" 时为假。 */
int
d3d12_caps_render_pass_supported(const struct d3d12_caps_switch_state *sw);

/* 扩展特性 10（D3D12DDI_FEATURE_0043_RENDER_PASS）登记表的"本设备报不报"，
 * 由 d3d12_ext_features.c 的登记行调用：取 d3d12_caps_render_pass_supported
 * （sw 为空，读当前的开关），与 1006 同一个判定。hDevice 不参与判定。 */
int APIENTRY
d3d12_caps_render_pass_feature_supported(D3D12DDI_HDEVICE hDevice);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用：把几何着色器开关换成给定值。取 0 或 1 时直接用这个值，取负数恢复
 * 读环境变量。只存一个整数，测试是单线程的，不加锁。 */
void
d3d12_caps_set_test_gs_switch(int on);

/* PanVK 的网格开关（RK_VK_MESH）是否打开：只有值为 "0" 关闭，未设与其它取值都
 * 打开（与 panvk_mesh_caps.h 的 panvk_mesh_shader_enabled 同一判据）。1006 与
 * 1004 的网格能力位按它回答；读的是本进程的环境变量。 */
int
d3d12_caps_mesh_switch_on(void);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用：把网格开关换成给定值。取 0 或 1 时直接用这个值，取负数恢复读环境
 * 变量。只存一个整数，测试是单线程的，不加锁。 */
void
d3d12_caps_set_test_mesh_switch(int on);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用：把 1006 的平铺资源判定层级换成给定值（0～3），用来核"回答不超过
 * 层级 2"与三维平铺的原因行；开关 RK_D3D12_TILED_TIER 的截断仍然生效。取负数
 * 恢复按判定规则回答。只存一个整数，测试是单线程的，不加锁。 */
void
d3d12_caps_set_test_tiled_judged(int tier);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用：把内部设备是否启用 nullDescriptor（决定 1006 的资源绑定层级）与
 * 1004 是否报模板参考值换成给定值。两项各取 0 或 1；取负数恢复驱动自己的回
 * 答。只存两个整数，测试是单线程的，不加锁。 */
void
d3d12_caps_set_test_internal_flags(int null_descriptor, int stencil_ref);

/* 以下两项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用。第一项把 1077 的 RelaxedFormatCastingSupported 换成给定值（0 假、
 * 1 真、负数恢复驱动自己的回答）；第二项把 1079 判据里的两个采样数掩码换成给定
 * 值，模拟后端只报出一部分采样数，两个都为 0 时恢复按架构号取的表值。只存三个
 * 整数，测试是单线程的，不加锁。 */
void
d3d12_caps_set_test_relaxed_format_casting(int on);

void
d3d12_caps_set_test_msaa_sample_counts(unsigned storage, unsigned color);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用：把 pfnGetCaps 的回答摘要缓冲长度换成给定字节数，用来检查缓冲写满
 * 时的截断原因行。取 0 恢复缓冲的实际长度；大于缓冲的字节数按缓冲长度截住。只存
 * 一个长度值，测试是单线程的，不加锁。 */
void
d3d12_caps_set_test_summary_size(size_t size);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 不使用：把着色器模型判定的输入换成给定的一份（空指针恢复按架构号的表值），并把
 * 驱动报告的 DDI 构建号换成给定值（0 恢复 D3D12_DDI_BUILD_HIGHEST）。单测用它把
 * 适配器一侧判到 6.9 并检查按构建号的截断。只存一个指针与一个整数，测试是单线程
 * 的，不加锁。 */
void
d3d12_caps_set_test_sm_inputs(const struct d3d12_sm_inputs *in,
                              unsigned ddi_build);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用。设了输入之后，d3d12_caps_read_switches 不读环境变量，直接用这份
 * 原文判定与记日志；传 NULL 恢复读真实环境变量。只存指针，测试是单线程的，
 * 不加锁。 */
void
d3d12_caps_set_test_switches(const struct d3d12_caps_switches *in);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_CAPS_H */
