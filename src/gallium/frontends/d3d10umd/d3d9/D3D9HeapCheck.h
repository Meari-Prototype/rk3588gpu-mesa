/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9HeapCheck.h --
 *   D3D9 设备函数表每个入口在调用前与返回后各校验一次进程堆。写坏堆的代码
 *   不在崩溃栈上（系统是在之后才发现块头被改），按 DDI 调用校验能把范围
 *   缩到一次调用。开关 RK_UMD_HEAPCHECK=1，缺省关：
 *     - 开：适配器创建时读一次环境变量；填设备函数表时给每个非保留成员装上
 *           本文件的包装，入口与出口都校验（出口用作用域守卫，实现里提前
 *           return 也一定执行）。
 *     - 关：填表时填原函数，不产生额外调用，也不做任何堆校验。
 *   第一次校验失败写一行进程日志（`d3d10umd-<pid>.log`，DDI 名、调用序号、
 *   上一次校验通过的 DDI 与
 *   序号），随后 abort()，由 Debug.cpp 的 SIGABRT 钩子留下栈；同一个进程里
 *   只写第一次失败。
 *   校验只在设备函数表的统一填表点 D3D9State.cpp 的 D3D9FillDeviceFuncs 上
 *   接，覆盖表里全部非保留成员（有实现的入口与未实现桩都覆盖；pfnReserved1
 *   不是函数，恒 NULL，也不调）。
 * 文档：D9-DEV-CREAT
 */
#pragma once

#include <windows.h>

#include <type_traits>

namespace d3d10umd_d9heap {

/* 适配器创建时调用一次：读 RK_UMD_HEAPCHECK，只认取值为 "1"。 */
void
InitFromEnv(void);

/* 本次进程的开关值（InitFromEnv 之后有效）。 */
bool
Enabled(void);

/* 一次 DDI 调用的序号。入口检查分配它，出口检查沿用它（同一个序号）。 */
struct CallState
{
   unsigned seq;
};

/* 入口 / 出口各校验一次进程堆，成功时把本次检查记成"上一次校验通过"。
 * 入口返回 false 表示入口已报过失败：生产路径随后 abort()，只有单测替换
 * abort 钩子时才可能走到，包装函数此时不再调用实现、也不做出口检查。 */
bool
CheckEntry(const char *ddi, CallState *state);
void
CheckExit(const char *ddi, const CallState &state);

/* 已做的校验次数与已装的包装函数数（单测核对开关关时为零、开时覆盖全部
 * 非保留成员）。 */
unsigned
ChecksDone(void);
void
ResetThunkInstalled(void);
void
RecordThunkInstalled(void);
unsigned
InstalledThunks(void);

/* 单测替换日志去处与 abort，不替换时写 DebugPrintf 的进程日志并 abort。 */
typedef void (*ReportHook)(const char *line, void *user);
typedef void (*AbortHook)(void *user);
void
SetTestHooks(ReportHook report, AbortHook abort_hook, void *user);
void
SetHeapForTest(HANDLE heap);
void
SetEnabledForTest(bool enabled);
void
ResetForTest(void);

/* 包装函数：按实现的函数指针类型推出参数，入口检查后建作用域守卫，实现正常
 * 返回或提前返回后都由守卫做出口检查。 */
template <typename FnType>
struct Thunk;

template <typename Ret, typename... Args>
struct Thunk<Ret (APIENTRY *)(Args...)>
{
   template <const char *DdiName, Ret (APIENTRY *Impl)(Args...)>
   static Ret APIENTRY
   Call(Args... args)
   {
      if (!Enabled())
         return Impl(args...);

      CallState state;
      if (!CheckEntry(DdiName, &state)) {
         if constexpr (std::is_void<Ret>::value)
            return;
         else
            return Ret();
      }

      struct ExitGuard
      {
         const char *name;
         const CallState *state;
         ~ExitGuard() { CheckExit(name, *state); }
      } guard = {DdiName, &state};

      return Impl(args...);
   }
};

/* 取包装函数的地址。DdiName 是 D3D9State.cpp 按处置表成员名生成的静态数组，
 * 有静态存储期，可作模板的非类型参数。 */
template <const char *DdiName, typename FnType, FnType Impl>
inline FnType
Wrapped(void)
{
   return &Thunk<FnType>::template Call<DdiName, Impl>;
}

} /* namespace d3d10umd_d9heap */
