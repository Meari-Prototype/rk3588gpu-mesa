/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Open.h --
 *    D3D9 OpenAdapter 入口两道门的纯判定（D3D9Adapter.cpp
 *    调用，单测 D3D9Open_test.cpp）。d3d9.dll 建 HAL 设备时装载本 DLL、
 *    GetProcAddress("OpenAdapter")，按接口版本从高往低逐档调，失败换低一档
 *    [推断]。一次打开成不成立由两道门决定：
 *      1. 进程放行门：与 D3D10/11 的 OpenAdapter10(_2) 同一份拒绝名单（缺省放行，UmdPolicy.h 的 EvaluateDeny；读环境变量与名单文件、写
 *         ACCEPT/REFUSE 日志在 X3Smoke.cpp 的 d3d10umd_process_allowed，判定
 *         次序见 ）。
 *      2. 接口版本档：只收运行时会试的档位区间，档外的值返回 E_FAIL 让运行时
 *         换低一档再试。
 *    这里只收不依赖 windows.h / WDK 头 / gallium 的判定；系统侧（名单读取、
 *    日志、函数表填写）在 D3D9Adapter.cpp。
 * 文档：D9-LOAD-OPEN
 */

#ifndef D3D10UMD_D3D9_OPEN_H
#define D3D10UMD_D3D9_OPEN_H

namespace d3d10umd_d9open {

/* 档位区间的两端：0x2003 = D3D_UMD_INTERFACE_VERSION_WIN7（Windows 7 档，
 * 也是编译档的下限与关闭开关退回的档），0x11000 =
 * D3D_UMD_INTERFACE_VERSION_WDDM3_2_1（WDDM 3.2 档，运行时试的最高档）
 * [SDK: shared/d3dukmdt.h 的 D3D_UMD_INTERFACE_VERSION]。值写死避免单测要 WDK 头，
 * D3D9Adapter.cpp 用 static_assert 对齐（做法同 UmdPolicy.h 的 DDI_SUPPORTED_*）。 */
static const unsigned VERSION_MIN = 0x2003u;
static const unsigned VERSION_MAX = 0x11000u;

/* 编译档：0x4002 = D3D_UMD_INTERFACE_VERSION_WDDM1_3
 * [SDK: shared/d3dukmdt.h 的 D3D_UMD_INTERFACE_VERSION_WDDM1_3]。处置表（D3D9FuncTable.h 的
 * D3D9_UMD_COMPILED_VERSION）与它缺省一致，D3D9Adapter.cpp 用 static_assert
 * 两头核对。运行时对后续 DDI 按 DriverVersion 出参采用这一档的结构布局。 */
static const unsigned VERSION_COMPILED = 0x4002u;

/* 收不收这个 Version。运行时只会送区间内的档（最低 0x2003、最高 0x11000），
 * 区间比较而不是逐档点名：SDK 头在区间内有定义的接口版本值是 33 个，反汇编
 * 数到运行时试其中 17 档，33 个值逐档传入单测（D3D9Open_test.cpp）。 */
inline bool
AcceptsVersion(unsigned version)
{
   return version >= VERSION_MIN && version <= VERSION_MAX;
}

/* 一次打开请求的判定结果。reject 是拒绝原因：REJECT_PROCESS 的原因行由
 * d3d10umd_process_allowed 写 REFUSE 行（对象 = 进程名、取值 = 命中的名单来源，与 D3D10/11
 * 同一口径，不重复写）；REJECT_VERSION 的原因行由调用方写（对象 = 本次打开，
 * 字段 = Version，取值在行里）。 */
enum OpenReject {
   OPEN_OK = 0,             /* 两道门都过：调用方接着填函数表、建适配器 */
   OPEN_REJECT_PROCESS,     /* 进程被拒绝名单或总开关拦下 */
   OPEN_REJECT_VERSION,     /* Version 不在档内 */
};

struct OpenDecision {
   bool ok;
   OpenReject reject;
};

/* 一次打开的判定：先名单后版本。两道门任一不过，调用方都在分配适配器之前
 * 返回 E_FAIL——拒绝时不建设备（D3D9Adapter.cpp 的 OpenAdapter，分配在判定
 * 之后）。process_allowed 是调用方查好的拒绝名单结果；version 是
 * D3DDDIARG_OPENADAPTER.Version（运行时给的档）。 */
inline OpenDecision
DecideOpen(bool process_allowed, unsigned version)
{
   if (!process_allowed) {
      OpenDecision d = { false, OPEN_REJECT_PROCESS };
      return d;
   }
   if (!AcceptsVersion(version)) {
      OpenDecision d = { false, OPEN_REJECT_VERSION };
      return d;
   }
   OpenDecision d = { true, OPEN_OK };
   return d;
}

/* 拒绝原因的日志词（调用方的 REJECT 行与单测用）。 */
inline const char *
OpenRejectName(OpenReject r)
{
   switch (r) {
   case OPEN_OK: return "ok";
   case OPEN_REJECT_PROCESS: return "process not allowed";
   case OPEN_REJECT_VERSION: return "version out of range";
   }
   return "?";
}

/* ------------------------------------------------------------------ */
/* 接口档关闭开关与 DriverVersion 的取值                             */
/* ------------------------------------------------------------------ */

/* 关闭开关的判定：环境变量的值恰好是 "1" 才算开（"0"、空串、"true"、
 * " 1"、"11" 都不算）。取值与读法照 D3D10/11 前端的测试开关
 * （d11.t1-t17 的 Fl11SwitchIsOn 一节）：只认进程环境变量、每次打开适配器
 * 现读、开着才写日志。环境变量的读取在 D3D9Adapter.cpp（纯判定头不碰
 * Windows 接口），NULL = 没设或超长。 */
inline bool
Win7SwitchOn(const char *value)
{
   return value && value[0] == '1' && value[1] == '\0';
}

/* 本次 DriverVersion 出参写哪一档。编译档高于 Win7 档时：开关开着退回
 * Win7 档（0x2003，运行时对后续 DDI 按 Win7 档布局解释），开关不设报编译档（0x4002）。按 Win7 档编译时没有可退
 * 的新档，恒返回 0x2003（旧档编译口径也走这条）。 */
inline unsigned
DriverVersionFor(bool win7_switch_on, unsigned compiled_version)
{
   if (compiled_version <= VERSION_MIN)
      return VERSION_MIN;
   return win7_switch_on ? VERSION_MIN : compiled_version;
}

} /* namespace d3d10umd_d9open */

#endif /* D3D10UMD_D3D9_OPEN_H */
