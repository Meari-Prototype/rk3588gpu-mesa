/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * d3d12_dxil_board_test 的 C++ 部分：中止跨过 C++ 栈帧时的拦截。
 *
 * 翻译库是 C++，库内的 assert 在库函数的帧里失败，longjmp 要越过带局部对象的
 * C++ 帧回到 d3d12_abort_guard_run。这里在保护区内调用 guarded_entry，它带一个
 * 有析构函数的局部对象往下调两层（每层各带一个），第二层 assert(false)（带断言
 * 的构建；NDEBUG 时改为直接 abort()，走同一条 abort 路径）。
 *
 * 调用方（C 部分）核对：拦截返回 1、进程继续、同一线程之后仍然翻译。三个
 * 局部对象的析构次数只记录、不判定：Windows 的 longjmp 按异常展开逐帧退回，
 * 析构是否执行取决于各帧有没有展开信息（/EHsc 下编译器认为不抛异常的调用点
 * 可能没有），翻译库被打断时的约束本来就是"库对象不再使用、不释放"。
 *
 * 文档：D12-DXIL-DXSPV
 */

#include "d3d12_abort_guard.h"

#include <cassert>
#include <cstdlib>

namespace {

/* 析构时把计数加一的局部对象。 */
struct counted {
   explicit counted(volatile int *n) : count(n) {}
   ~counted() { ++*count; }
   volatile int *count;
};

volatile int depth_reached;

__declspec(noinline) void
level2(volatile int *dtors)
{
   counted c(dtors);

   depth_reached = 2;
#ifndef NDEBUG
   assert(false && "d3d12_dxil_board_test: expected assertion two C++ frames "
                   "below the guard");
#endif
   std::abort();
}

__declspec(noinline) void
level1(volatile int *dtors)
{
   counted c(dtors);

   depth_reached = 1;
   level2(dtors);
}

void
guarded_entry(void *arg)
{
   volatile int *dtors = static_cast<volatile int *>(arg);
   counted c(dtors);

   level1(dtors);
}

} // namespace

/* 返回 d3d12_abort_guard_run 的结果；*dtors 是三个局部对象里执行了析构的个数，
 * *depth 是中止前到达的层数（应为 2）。 */
extern "C" int
d3d12_board_test_cpp_abort(int *dtors, int *depth)
{
   static volatile int count;
   int r;

   count = 0;
   depth_reached = 0;
   r = d3d12_abort_guard_run(guarded_entry, (void *)&count);
   *dtors = count;
   *depth = depth_reached;
   return r;
}
