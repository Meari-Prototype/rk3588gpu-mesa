/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 拷贝式共享对象的 acquire 与 release 在应用线程上等什么（已知缺陷 A6.10 的修法）。
 *
 * 拷贝式对象（D3D11 的 GPU 影子与 CPU 暂存，D3D10 与 D3D9 的 CPU 暂存）的拷入与拷回要用应用
 * 的 D3D 设备：立即上下文同一时刻只许一个 CPU 线程调用，所以这些调用只能在应用调用 acquire
 * 或 release 的那个线程上、入口返回之前做。
 *
 * 入口在应用线程上等的只能是"本队列此前提交的工作"：那部分由实现自己推进，等到就会到。
 * 等待表（event_wait_list）里的事件不能等：应用可以在入口返回之后才用 clSetUserEventStatus
 * 置位它，等它等于自己等自己——应用在等入口返回，入口在等应用置位。所以 CPU 暂存的读回单独
 * 排一条内部命令，排在本命令之前、只依赖此前提交的工作；入口只等它。
 *
 * 判定写成只依赖标准头的纯函数，主机单测 rusticl_d3d11_test.c、rusticl_d3d10_test.c 与
 * rusticl_dx9_test.c 直接包含；Rust 侧把这条路的种类与有没有要拷回的对象交进来
 * （api/memory.rs 的三个 acquire 与 release、core/d3d11.rs 的 SyncPath）。
 */
// 文档：CMP-FEAT-D3D11、CMP-FEAT-DX9

#ifndef RUSTICL_D3D_WAIT_H
#define RUSTICL_D3D_WAIT_H

#include <stdbool.h>
#include <stdint.h>

/* 同步路的种类：与 core/d3d11.rs、core/d3d10.rs、core/dx9.rs 的 SyncPath 一一对应，取值由
 * Rust 侧换算（Rust 的枚举顺序不写进头里，头只认自己的三个常量）。 */
#define RUSTICL_D3D_PATH_USER_SYNC 0x0u
#define RUSTICL_D3D_PATH_SHARED_FENCE 0x1u
#define RUSTICL_D3D_PATH_EVENT_QUERY 0x2u

/* 入口在应用线程上等什么 */
#define RUSTICL_D3D_ENTRY_WAIT_NONE 0x0u /* 不等，直接返回 */
#define RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK 0x1u /* 等本队列此前提交的工作 */

/* 入口这一次在应用线程上等什么。
 *
 * copy_back 是这次 release 有要拷回的对象（CPU 暂存与 GPU 影子都算），d3d_side_ordered 是
 * D3D 一侧已经排好对栅栏的 Wait（只有共享栅栏那条路可能为真），wait_list_user_events 是
 * 本次调用等待表里属于用户事件（clCreateUserEvent 建）的项数。
 *
 * 规则：
 *   - 有要拷回的对象：等此前的工作（读回那条命令跑完才有 CL 写的内容）。
 *   - 共享栅栏且 D3D 一侧已排好 Wait：不等。此后应用的 D3D 命令由那个 Wait 排在 CL 做完
 *     之后，拷入、拷回都不需要 CPU 等。
 *   - 用户同步：不等，顺序由应用排（实现插入的拷回仍排在本入口返回之前）。
 *   - 其余（事件查询这条路，以及取不到 release 栅栏、D3D 不收 Wait 的退回）：等此前的工作。
 *     CL 已经做完此前提交的命令，应用此后发出的 D3D 命令才不会读到旧内容。
 *
 * 等待表不参与判定：等它等于自己等自己，见文件头。参数留着是为了让主机单测能断言这一条
 * （有没有未置位的用户事件，结果都一样）。 */
static inline uint32_t
rusticl_d3d_entry_wait(uint32_t path, bool copy_back, bool d3d_side_ordered,
                       uint32_t wait_list_user_events)
{
   (void)wait_list_user_events;

   if (copy_back)
      return RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK;

   if (path == RUSTICL_D3D_PATH_SHARED_FENCE && d3d_side_ordered)
      return RUSTICL_D3D_ENTRY_WAIT_NONE;

   if (path == RUSTICL_D3D_PATH_USER_SYNC)
      return RUSTICL_D3D_ENTRY_WAIT_NONE;

   return RUSTICL_D3D_ENTRY_WAIT_PRIOR_WORK;
}

/* 拷回这一步要不要做：读回那条命令跑过（主机缓冲里是 CL 写的内容）才拷回。
 *
 * 读回没跑（本命令的等待表里有失败的事件、或此前提交的工作失败）时不拷回，D3D 一侧的资源
 * 保持 acquire 之前的内容，由调用方写一行原因。 */
static inline bool
rusticl_d3d_copy_back(bool copies_back, bool read_back_ran)
{
   return copies_back && read_back_ran;
}

/* 等待表里有应用之后才置位的用户事件时入口不等等待表，调用方写这一行说明为什么不等：
 * 拷回排在入口返回之前，D3D 一侧排在此前提交的工作之后；要严格的"等待表做完之后 D3D 才开始
 * 执行"，应用等本入口交回的那个事件（它在等待表做完之后才完成）。 */
static inline const char *
rusticl_d3d_wait_list_skip_reason(void)
{
   return "the wait list has a user event the application can only signal after this call "
          "returns, the entry does not wait for it: the copy back is ordered after the work "
          "submitted to the queue before this call";
}

#endif /* RUSTICL_D3D_WAIT_H */
