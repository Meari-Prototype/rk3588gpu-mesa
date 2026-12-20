/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 第三方库调用期间的 abort() 拦截（模块文档 rk3588gpu-win/docs/d3d12/shaders/dxil-spirv/
 * design.md 的"翻译库内的断言"）。
 *
 * 翻译库（dxil-spirv、它带的 glslang SPIR-V 构造器与 dxbc-spirv）在带断言的构建
 * 里遇到内部不变式不成立时调用 assert：C 运行库把断言文本写到标准错误，再调用
 * abort()。abort() 先按 SIGABRT 调用已装的信号处理函数，处理函数返回后才以
 * __fastfail 结束进程（0xC0000409）。d3d12_abort_guard_run 在调用 fn 之前装上
 * 本模块的 SIGABRT 处理函数并记下本线程的返回点：fn 执行期间本线程调用 abort()
 * 时，处理函数以 longjmp 回到 d3d12_abort_guard_run，函数返回 1，进程继续运行。
 * 调用方据此把这次调用当作失败处理（写原因行、返回错误码）。
 *
 * 约束：
 *   - fn 被打断时停在库内部的任意位置，库对象的状态不可信。调用方不再使用、
 *     也不释放这次调用涉及的库对象（只泄漏，不访问）；库自己的线程分配器
 *     上下文仍然结束，由它一次释放的内存不受影响。
 *   - 只拦截本线程在 fn 执行期间的 abort()。其余线程在这期间的 abort() 照原行为
 *     结束进程：处理函数先调用装上它之前的那个处理函数（是函数时），再返回，
 *     abort() 接着以 __fastfail 结束进程并留下 WER 转储。
 *   - 处理函数只在有线程处于保护区内时装着，最后一个线程离开时放回原来的那个。
 *     x64 的驱动 DLL 用私有 UCRT，处理函数只对本 DLL 内的 abort() 生效；ARM64 与
 *     x86 用系统共享的 ucrtbase.dll，处理函数在保护期间对全进程生效，因此不在
 *     保护区之外留下它。
 *   - 错误模式为消息框时（共享 UCRT 下的窗口程序），C 运行库在调用 abort() 之前
 *     先弹出断言消息框，拦截在消息框关闭之后才生效。
 *   - 可以嵌套：内层返回时恢复外层的返回点。
 *
 * 文档：D12-DXIL-DXSPV
 */

#ifndef D3D12_ABORT_GUARD_H
#define D3D12_ABORT_GUARD_H

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*d3d12_abort_guard_fn)(void *arg);

/* 调用 fn(arg)。返回 0：fn 正常返回。返回 1：fn 执行期间本线程调用了
 * abort()，fn 没有执行完，控制已回到这里。 */
int d3d12_abort_guard_run(d3d12_abort_guard_fn fn, void *arg);

/* 单测用：hook 非空时，每次 d3d12_abort_guard_run 在调用 fn 之前、在保护区内
 * 先调用 hook()。单测在 hook 里按自己的计数调用 abort()，以此走一遍被打断的
 * 路径。驱动不设这个函数。传 NULL 取消。 */
void d3d12_abort_guard_set_test_hook(void (*hook)(void));

#ifdef __cplusplus
}
#endif

#endif
