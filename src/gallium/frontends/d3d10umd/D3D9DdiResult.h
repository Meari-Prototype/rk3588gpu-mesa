/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9DdiResult.h --
 *   D3D9 设备函数表每个有实现的入口返回失败码（HRESULT 为负）时写一行：
 *   入口名、返回码、本入口第几次失败。
 *
 *   原因：d3d9.dll 在工作线程里执行编进命令缓冲的设备入口，任何一个入口
 *   返回失败码，运行时都记进设备的错误字段，之后由应用线程上的另一个入口
 *   （Present、Lock、GetData 等）交回应用，应用收到失败码的那一次不经过
 *   驱动（见 rk3588gpu-win/docs/d3d9/device/README.md 的"DDI 返回失败时运行时怎样处理"）。
 *   入口里还有一批参数核对直接返回 E_INVALIDARG 而不写原因；没有本包装时，
 *   驱动日志里"没有失败行"不能说明没有失败码交给运行时。
 *
 *   写法：失败计数到第 1、2、4、8……次时写一行，其余只计数；成功码（含
 *   S_FALSE 这类正值）不计。计数按入口分开（每个入口一个包装实例，各有
 *   一个静态计数器），多线程下用原子加。报告去处由填表点装上（D3D9State.cpp
 *   的 D3D9FillDeviceFuncs，写进程日志（`d3d10umd-<pid>.log`）的关键行）；
 *   单测可换成自己的钩子。
 *
 *   未实现桩（D3D9FuncTable.h 的 NOTIMPL 项）不装本包装：桩自己第一次被调
 *   时写一行、之后只计数。
 * 文档：D9-DEV-CREAT
 */
#pragma once

#include <windows.h>

namespace d3d10umd_d9result {

/* 报告钩子：入口名、返回码、本入口的失败序号（1 起）。 */
typedef void (*ReportFn)(const char *ddi, HRESULT hr, unsigned count);

/* 当前的报告钩子（进程内一份）。为空时只计数不报告。 */
inline ReportFn &
Reporter(void)
{
   static ReportFn fn = nullptr;
   return fn;
}

/* 第 1、2、4、8……次失败时报告。 */
inline bool
ShouldReport(unsigned count)
{
   return count != 0 && (count & (count - 1)) == 0;
}

/* 返回值不是 HRESULT 的入口（例如返回 void 的 GetInfo 类入口）没有失败码
 * 交给运行时，不包装，直接取原函数。 */
template <typename FnType>
struct Thunk
{
   template <const char *DdiName, FnType Impl>
   static FnType
   Address(void)
   {
      return Impl;
   }
};

template <typename... Args>
struct Thunk<HRESULT (APIENTRY *)(Args...)>
{
   template <const char *DdiName, HRESULT (APIENTRY *Impl)(Args...)>
   static HRESULT APIENTRY
   Call(Args... args)
   {
      const HRESULT hr = Impl(args...);
      if (FAILED(hr)) {
         static volatile LONG failures;
         const unsigned n = (unsigned)InterlockedIncrement(&failures);
         ReportFn fn = Reporter();
         if (fn && ShouldReport(n))
            fn(DdiName, hr, n);
      }
      return hr;
   }

   template <const char *DdiName, HRESULT (APIENTRY *Impl)(Args...)>
   static HRESULT (APIENTRY *Address(void))(Args...)
   {
      return &Call<DdiName, Impl>;
   }
};

/* 取包装函数的地址。DdiName 是有静态存储期的入口名数组（D3D9State.cpp 按
 * 处置表成员名生成，与堆校验共用），Impl 是被包装的函数（有实现的入口本身，
 * 或开着堆校验时堆校验的包装）。 */
template <const char *DdiName, typename FnType, FnType Impl>
inline FnType
Wrapped(void)
{
   return Thunk<FnType>::template Address<DdiName, Impl>();
}

} /* namespace d3d10umd_d9result */
