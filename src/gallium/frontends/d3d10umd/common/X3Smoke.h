/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * X3Smoke.h -- OpenAdapter 的进程放行门、各开关的读取、功能等级的预核与屏种类的
 * 声明（实现在 X3Smoke.cpp）。文件名是沿用的旧名。屏种类与 target 层建屏 / 拆屏
 * 两项是 C 接口（targets/d3d10umd/d3d10_gdi.c 包含本头，TargetScreenStub.c 也包含），
 * 其余只给 C++ 文件用。
 * 文档：D3D-LOAD-ALLOW
 */

#ifndef X3SMOKE_H
#define X3SMOKE_H

#include <stdbool.h>

struct pipe_screen;

#ifdef __cplusplus
extern "C" {
#endif

/* 屏种类：0 = 硬件屏（panfrost），1 = 软件屏，2 = 软件屏按 panfrost v10 回答
 * （UmdCaps.h 的 ScreenKind，判定是 ScreenKindFor）。不带 panfrost 的构建
 * （D3D10UMD_HAVE_PANFROST 未定义）恒回 1：环境变量本来会得出硬件屏或 v10 仿真时降为
 * 软件屏，每进程写一行原因。每次调用都现读两个环境变量，打开适配器时读一次记在
 * 适配器上，建屏时 d3d10_gdi.c 再读一次（同一进程内两个环境变量不变）。 */
unsigned
d3d10umd_screen_kind(void);

/* target 层按设备建屏与拆屏：定义在 targets/d3d10umd/d3d10_gdi.c（它包含本头，编译器
 * 按这份原型核签名），D3D10/11 的 CreateDevice / DestroyDevice（Device.cpp）与 D3D9
 * （D3D9Adapter.cpp、D3D9State.cpp）走同一对入口；链接 libd3d10umd 而不建设备的单测
 * 用 TargetScreenStub.c 的桩。编入 panfrost 时缺省建 panfrost 屏，cookie 非空表示
 * panfrost 屏。回调传输只在建屏时把 p_kt_callbacks 记进 xctx（pan_wddm_xport_d3dddi.c），
 * 传进去的表要活到拆屏。open_disk_cache 为 true 时，建 panfrost 屏的函数在调试包装
 * 之前打开盘上着色器缓存（D3D9 传 true，D3D10/11 用运行时的缓存，传 false）。 */
struct pipe_screen *
d3d10_create_device_screen(void *h_rt_adapter, const void *p_adapter_callbacks,
                           void *h_rt_device, const void *p_kt_callbacks,
                           bool open_disk_cache, void **cookie);
void
d3d10_destroy_device_screen(struct pipe_screen *screen, void *cookie);

#ifdef __cplusplus
}

#include "UmdPolicy.h"

/* 本进程能不能用本驱动。缺省放行；进程名（GetModuleFileName(NULL) 的
 * basename，不区分大小写）在拒绝名单里，或总开关开着时拒绝。拒绝名单的两处
 * 来源是环境变量 RK_UMD_DENY 与 DLL 同目录的 rk_umd_deny.txt；总开关是
 * RK_UMD_OFF=1、C:\rock5t\rk_umd_off.txt 或 DLL 同目录的 rk_umd_off.txt。
 * 每次调用都重读，放行与拒绝各写一行日志，拒绝行带命中的来源。语法与判定
 * 次序见。 */
bool
d3d10umd_process_allowed(const char *entry);

/* 适配器键查询的挂钩。打开适配器时（Adapter.cpp、D3D9Adapter.cpp）交出本适配器的
 * 句柄与回调；开关链用它在环境变量之后、旧版本的固定路径文件之前读适配器键里的
 * REG_DWORD（1 = 命中）。没交过或读失败时按没设，退回文件来源。 */
typedef long (*X3RegQueryFn)(void *h_adapter, const void *callbacks,
                             const wchar_t *name, unsigned *value);
void
d3d10umd_set_adapter_reg_query(X3RegQueryFn fn, void *h_adapter,
                               const void *callbacks);

/* 适配器键里的那个值恰为 1。没交过查询、读不到、不是 1 都返回 false。 */
bool
d3d10umd_adapter_key_on(const wchar_t *name);

/* 发一次适配器键的 REG_DWORD 查询（Adapter.cpp）：读到 1 返回 1 并写 value=1，
 * 读到别的值返回 1 并写 value=0，没读到返回 0。打开适配器时作为挂钩交进来。 */
long
d3d10umd_query_adapter_reg_dword(void *h_adapter, const void *callbacks,
                                 const wchar_t *name, unsigned *value);

/* 以下读取函数的 fl100_registry 是这个适配器读到的注册表来源
 * （d3d10umd_policy::RegSwitchState，Adapter::fl100_registry）：回退开关的前三处
 * 来源都没命中时用它。 */

/* 这次打开适配器要不要报 D3D10.1 的 DDI（功能等级 10_1）。回退开关开着时
 * 返回 false：RK_UMD_FL100=1、C:\rock5t\rk_umd_fl100.txt、DLL 同目录的
 * rk_umd_fl100.txt 或适配器键的注册表值；本进程
 * 里运行时拒过 10.1 设备时也返回 false。每次调用都重读（OpenAdapter 把答案
 * 记在适配器上）；前几次与答案变化时写一行日志。 */
bool
d3d10umd_fl101_enabled(unsigned fl100_registry, const char *entry);

/* 功能等级退路：运行时在建任何混合状态或资源之前就销毁了 10_1 设备，即它
 * 拒绝了这个设备（DXGI_ERROR_DRIVER_INTERNAL_ERROR）。从下一次 OpenAdapter
 * 起，本进程只报 D3D10.0 的 DDI。只写一次日志。 */
void
d3d10umd_fl101_note_rejected(const char *why);

/* D3D11.1 接口开关 RK_UMD_D3D11（判定见 ）。每次调用都重读，
 * 前几次与答案变化时写一行。 */
bool d3d10umd_d3d11_enabled(unsigned fl100_registry, const char *entry);

/* 功能等级测试开关 RK_UMD_FL11（判定见 ）。 */
bool d3d10umd_fl11_enabled(unsigned fl100_registry, const char *entry);

/* 接口档开关 RK_UMD_DDI（判定见 ）。 */
d3d10umd_policy::DdiLimit d3d10umd_ddi_limit(const char *entry);

/* 整套核对结论的进程缓存（原子量）。没有核对过时 cached 返回 11_1；note 在每次
 * 整套核对之后写入通过的最高档。 */
unsigned d3d10umd_flcheck_cached_passed(void);
void d3d10umd_flcheck_note_passed(unsigned level);

/* 预核（纯函数在 FlLimitCheck.h 的 PrecheckHighest），不建屏。 */
unsigned d3d10umd_flcheck_precheck_highest(unsigned fl100_registry);

/* 几何着色器模拟的开关 RK_GS（与 pan_screen.c 同判）。 */
bool d3d10umd_rk_gs_enabled(void);

/* 缺省改档的两个关闭开关（读六处；判定是 UmdPolicy.h 的纯函数 FlLevelCapFor）。
 * 返回上限（1 = 10_1、2 = 11_0、3 = 11_1）与起作用的那一处（FlLevelCapSource 的
 * 数值）。 */
void d3d10umd_fllevel_cap(unsigned *highest, unsigned *source);
const char *d3d10umd_fllevel_source_name(unsigned source, bool test_switch);

#endif   /* __cplusplus */

#endif   /* X3SMOKE_H */
