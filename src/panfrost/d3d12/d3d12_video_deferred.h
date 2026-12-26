/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频命令队列的延后段：工作线程、暂存块与诊断开关（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/queue/）。
 *
 * 延后段是一条解码或编码队列上"要等结果才能定后面的作业"的一段：主上下文先 GPU
 * 信号段起点 P = k、再 GPU 等完成栅栏 X ≥ k；工作线程 W 按段号先进先出取任务，在
 * 影子上下文上 GPU 等 P ≥ k、执行任务、最后 CPU 信号 X = k。主上下文此后的作业与
 * 运行时的信号都排在"等 X"之后，可见次序与一条队列按序执行相同。W 只往影子上下文
 * 提交：执行器直接提交的上下文里，后一段的作业排在前面又要等本段的 X，两者会互等。
 *
 * 任务失败仍信号 X：不信号会使整条队列停在"等 X"上。设备已移除时只按段号信号 X、
 * 不执行任务：设备已移除时提交只会失败，而信号使已入队的 GPU 等待不永远挂着。
 *
 * 线程按需启动：一条队列第一次有延后段时建一个线程，此后这条队列一直用它。表用
 * SRWLOCK 与条件变量保护；持锁只做入队、出队与状态读写，等栅栏（CPU 等）一律在
 * 释放表锁之后做。
 *
 * 暂存块：每组一块 CPU 可见的内部缓冲，按段号循环分格。第 k 段写格 k % 16 之前，
 * 工作线程 CPU 等伴随完成栅栏 Q ≥ k − 16（该格上一次的拷贝已完成）。格数与格大小
 * 取 D3D12_VIDEO_SCRATCH_SLOTS 与 D3D12_VIDEO_SCRATCH_SLOT_BYTES。
 *
 * W 专用队列：工作线程在任务里要往 Mali 上做的事（把应用码流拷进作业槽的码流块、
 * 派发内部着色器）经 d3d12_video_worker_cmdbuf_begin / _submit_wait 录、交、等，
 * 走的是组里的一条 W 专用节点 0 PanVK 队列，不是伴随队列。理由（死锁）：伴随队列
 * 由执行线程在提交锁内按段排"GPU 等 X ≥ k"，同一批其后若有一段等本段的 X，W 往
 * 伴随队列提交并 CPU 等它完成就会排在"等 X"之后，而 X 要等 W 的任务返回才信号，
 * 三者互等。加锁解不开：锁只串行化提交，不改变上下文里已排的 GPU 等待的次序。
 *
 * 不变式：W 专用队列上只有 W 交的命令缓冲；它不 GPU 等也不 GPU 信号 P、X、Q 任何
 * 一条组栅栏，也不等任何角色的作业栅栏；它的完成只经 PanVK 队列自己的完成时间线
 * 由 W CPU 等。与其它时间线的先后全部靠 W 的 CPU 等：提交之前 CPU 等 P ≥ 本段段
 * 号（分片等 100 ms，已移除时不再等、不提交），任务里后续的视频提交与 X 都在
 * CPU 等到完成之后。由此 W 专用队列的完成只取决于 Mali 执行它自己的命令，不依赖
 * 任何会等 W 的东西，互等不成立。
 *
 * 三个入口只在 job->run 之内、由这条队列的工作线程调用，不加锁：W 专用队列、它的
 * 命令池与命令缓冲只有 W 一个线程用，拆队列时 d3d12_video_worker_shutdown 在工作
 * 线程结束之后才碰它们；PanVK 的内部提交入口要求同一条队列的提交由调用方串行化。
 *
 * 诊断开关 RK_D3D12_VIDEO_SEGMENT_PROBE（1 开、缺省关、其它值按关并写一行原因）按
 * 进程读一次：开时每次在解码、编码队列上执行之后追加一段空伴随段与一段空延后段，
 * 前 8 次再在空延后段之后追加一个只有 P 信号的量时段，并各写一行 video segment
 * probe，第 9 次起只计数。前 8 个空延后段另在任务成功之后、信号 X 之前，在 W 专用
 * 队列上交一张只有关闭屏障的命令缓冲并等到完成，各写一行 video worker queue probe。
 * 开关不是面向应用的接口，只供开发板上读回段之间的延迟与 W 专用队列的一次往返。
 *
 * 本头给执行器、工作线程实现与单测共用；不包含 Windows 与 Vulkan 的头。
 *
 * 文档：VID-D12V-QUE
 */

#ifndef D3D12_VIDEO_DEFERRED_H
#define D3D12_VIDEO_DEFERRED_H

#include "d3d12_adapter.h"
#include "d3d12_video_backend.h"

#include "rk3588gpu_wddm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_video_exec;
struct d3d12_queue;
struct d3d12_video_worker;

/* 暂存块的格数与每格的字节数。编码一帧的不透明元数据（错误位、码流字节数、QP 和、
 * 宏块数与寄存器原值）与解码统计都远小于 4 KiB [推断]；16 格覆盖一条队列上同时未
 * 完成的段数（一条视频队列同一时刻在途的段不超过几段，16 留足余量）。 */
#define D3D12_VIDEO_SCRATCH_SLOTS 16u
#define D3D12_VIDEO_SCRATCH_SLOT_BYTES 4096u

/* W 专用队列上 CPU 等一段命令完成的时限，与拆队列等最后一个提交点同一上限：一次
 * Mali 拷贝或两趟转换远小于它，超时说明这条队列已不再完成。 */
#define D3D12_VIDEO_WORKER_QUEUE_WAIT_MS 10000u

/* 提交之前 CPU 等本段段起点 P 的分片长度：每片超时后核一次设备是否已移除，已移除
 * 时不再等、不提交。拆队列在设备已移除时要等工作线程结束，无限等会让它挂住。 */
#define D3D12_VIDEO_WORKER_SEG_WAIT_SLICE_MS 100u

/* 一段延后段的任务。载荷在入队时按 payload_bytes 拷贝一份，任务读到的是副本：
 * 应用可以在执行之后、完成之前复位命令列表。 */
struct d3d12_video_job {
   /* 任务名（静态串），失败行与诊断行用。必须非空。 */
   const char *name;
   /* 工作线程调用的任务；w 只在任务执行期间有效。回失败时本段仍信号 X = k，失败
    * 结果由任务自己写进它的输出。为空时按参数无效拒绝入队。 */
   HRESULT (*run)(struct d3d12_video_worker *w, void *payload);
   /* 载荷与字节数：payload_bytes 为 0 时 payload 可以为空。 */
   const void *payload;
   size_t payload_bytes;
   /* 为真表示任务的结果要经伴随队列拷到 CPU 不可映射的目标（例如编码的不透明
    * 元数据）：任务在暂存块里写结果，伴随段在本段 X 之后拷出。 */
   bool copy_out_via_companion;
   /* 诊断开关追加的空延后段用：为真时执行器在本段之后紧跟一个量时段（主上下文在
    * "等 X"之后 GPU 信号 P = k + 1，不交作业），工作线程从 CPU 信号 X = k 之前一刻
    * 量到 CPU 等到 P >= k + 1，写一行 video segment probe。probe_companion_us 是同一
    * 批的空伴随段的耗时（微秒），只进那一行。后续包不用这两项。 */
   bool probe_signal_latency;
   uint32_t probe_companion_us;
};

/* 工作线程一侧的入口：只在 job->run 内调用，参数 w 就是交给任务的那一个。 */

/* 在影子上下文上提交一张写表：先 GPU 等本段的段起点 P ≥ k，再提交。role 只接受
 * SHADOW_MAIN、SHADOW_AUX、SHADOW_LEG 与 SHADOW_JPG（工作线程只往影子上下文提交）。
 * table_bytes 是写表的字节数（解码表 3088、编码表 16408）。成功返回 S_OK 并经
 * out_fence 交出这一次的作业值。 */
HRESULT
d3d12_video_worker_submit(struct d3d12_video_worker *w,
                          enum d3d12_video_role role,
                          const RKG_VID_SUB_PRIV *table, uint32_t table_bytes,
                          uint32_t frame, const char *tag, uint64_t *out_fence);

/* 取本队列影子上下文的下一个用户序号（从 1 起）。计数挂在工作线程上，每个影子
 * 上下文一个：编码器堆重建不重置它，旧堆在结果环里的项不会被新堆的序号命中。
 * 只在任务里调用；w 或 out_seq 为空时返回 E_INVALIDARG。 */
HRESULT
d3d12_video_worker_next_seq(struct d3d12_video_worker *w, uint64_t *out_seq);

/* CPU 等一条组栅栏或某个角色的作业栅栏到 value。timeout_ms 取
 * D3D12_VIDEO_CPU_WAIT_INFINITE 时不设上限；超时返回 DXGI_ERROR_WAIT_TIMEOUT，
 * 设备丢失返回 DXGI_ERROR_DEVICE_REMOVED。不持任务表锁。 */
HRESULT
d3d12_video_worker_cpu_wait(struct d3d12_video_worker *w,
                            enum d3d12_video_fence_select which_fence,
                            uint64_t value, uint32_t timeout_ms);

/* 本段在暂存块里的一格：交出该格的 CPU 指针与 GPU 地址。第 k 段写格 k % 16 之前
 * CPU 等伴随完成栅栏 Q ≥ k − 16，等栅栏时不持任务表锁。暂存块在这条队列第一次
 * 要格时建，线程结束时拆。 */
HRESULT
d3d12_video_worker_scratch(struct d3d12_video_worker *w, void **out_cpu,
                           uint64_t *out_gpu_va);

/* 在本队列的 W 专用节点 0 计算队列上取一张已开始录制的 PanVK 命令缓冲。
 * 只在 job->run 之内、由这条队列的工作线程调用；同一时刻至多一张未交出。
 * 录制经设备后端表的命令项（dev->backend->cmd->cmd_copy_buffer 等）与
 * d3d12_internal_shader_dispatch_cmdbuf。成功返回 S_OK 并写 *out_cmdbuf；
 * 回值约定见 d3d12_video_worker_cmdbuf_submit_wait。 */
HRESULT
d3d12_video_worker_cmdbuf_begin(struct d3d12_video_worker *w, void **out_cmdbuf);

/* 关闭 cmdbuf（先录关闭前的全局屏障）、CPU 等本段段起点 P、交给 W 专用队列并
 * CPU 等到完成（上限 10 秒）。cmdbuf 必须是 begin 交出、尚未交出的那一张。
 * 返回 S_OK 表示命令已在 GPU 上执行完、写入对 CPU 与视频单元可见；
 * E_INVALIDARG、E_FAIL、E_OUTOFMEMORY 表示没有提交、设备未移除；
 * DXGI_ERROR_DEVICE_REMOVED 表示设备已置移除，任务应把"设备丢失"写进结果后返回。
 * W 专用队列不 GPU 等也不信号 P、X、Q（不变式见本文件开头）。 */
HRESULT
d3d12_video_worker_cmdbuf_submit_wait(struct d3d12_video_worker *w,
                                      void *cmdbuf);

/* 结束 cmdbuf 的录制、不提交（录制中途失败时用），下一次 begin 复用它。
 * cmdbuf 不是打开的那一张时什么都不做并写一行原因。 */
void
d3d12_video_worker_cmdbuf_cancel(struct d3d12_video_worker *w, void *cmdbuf);

/* 把一段延后段交给本队列的工作线程（由 d3d12_video_exec_defer 在队列的提交锁内
 * 调用）。第一次入队时建工作线程；stop 之后返回 E_FAIL 并写一行原因。 */
HRESULT
d3d12_video_worker_enqueue(struct d3d12_video_exec *ex,
                           const struct d3d12_video_job *job, uint32_t segment);

/* 执行器（d3d12_video_exec.c）的入队失败路径用：把延后段的 X 信号到 segment。与
 * 工作线程同一套"读后决定"：先读 X 的当前值，再决定是否信号到段号，X 不会倒退；
 * 没有工作线程（线程无法创建）时只按栅栏的当前值决定。ex、它的组、设备或后端表为空
 * 时返回 E_INVALIDARG。 */
HRESULT
d3d12_video_exec_signal_deferred_done(struct d3d12_video_exec *ex,
                                      uint64_t segment);

/* 排空并结束一个工作线程。device_removed 为真时不执行仍排队的任务，只按段号信号
 * X；为假时先停止接收、唤醒线程走完队列，再等线程结束。暂存块在最后拆掉。 */
void
d3d12_video_worker_shutdown(struct d3d12_video_worker *w, bool device_removed);

/* 诊断开关当前是否打开；第一次调用时读一次，此后只回缓存的值。非 0/1 的取值按关
 * 并写一行原因（带原值）。 */
bool
d3d12_video_segment_probe_enabled(void);

/* 执行器每 append 一对探针段调一次，交出这一段在本进程里是第几次（从 1 起）。
 * 前 8 次的那一对要写 video segment probe 行，第 9 次起只计数。 */
uint32_t
d3d12_video_segment_probe_next(void);

/* 只供单测：换掉诊断开关的取值（NULL 恢复读环境变量）并重置"已读一次"与已写的
 * 行数。value 必须指向静态存储。 */
void
d3d12_video_segment_probe_set_test_value(const char *value);

/* 只供单测：取一条队列的工作线程，没有时返回 NULL。驱动代码不使用。 */
struct d3d12_video_worker *
d3d12_video_worker_lookup_for_test(struct d3d12_queue *queue);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_DEFERRED_H */
