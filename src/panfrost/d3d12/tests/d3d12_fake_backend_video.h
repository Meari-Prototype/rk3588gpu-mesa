/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * d3d12_fake_backend.h 的视频子表一节：视频子表两项、上下文组三项、执行器五项与延后段，
 * 以及 VDPU121 的作业计数。
 *
 * 从总头按原次序搬出，只经总头末尾包含：本头不含任何头，用到的类型、宏与前面各节的
 * 声明都由总头在包含本头之前给出。各节的记法见总头开头的说明。
 */
// 文档：D12-TEST-UNIT

#ifndef D3D12_FAKE_BACKEND_H
#error "include d3d12_fake_backend.h instead of d3d12_fake_backend_video.h"
#endif

#ifndef D3D12_FAKE_BACKEND_VIDEO_H
#define D3D12_FAKE_BACKEND_VIDEO_H

/* 视频子表两项（map32 与 unmap32）的记录条数。上限之外的调用只计数。 */
#define D3D12_FAKE_BACKEND_VIDEO_CALLS 16

/* map32 缺省交回的地址：按成功映射的次序从 0x10000000 起每次加 0x100000，用例
 * 据此核对每个堆第一次映射得到的地址；用例可用
 * d3d12_fake_backend_set_video_map32_va 换成固定值（越界用例用 0xFFFF0000）。 */
#define D3D12_FAKE_BACKEND_VIDEO_VA32_BASE 0x10000000ull
#define D3D12_FAKE_BACKEND_VIDEO_VA32_STEP 0x100000ull

/* 视频子表的一次调用：记调的是哪一项、分配句柄与字节数，以及 map32 交回（或
 * unmap32 传进）的地址。用例据此核对映射只做一次、地址与字节数与映射时相同。 */
struct d3d12_fake_backend_video_call {
   const char *name;      /* "video:map32" 或 "video:unmap32" */
   uint32_t h_allocation; /* map32：分配句柄 */
   uint64_t bytes;        /* 两项：字节数 */
   uint64_t va32;         /* map32 交回的地址；unmap32 传进的地址 */
   bool returned;         /* map32：这一次是否成功 */
};

/* 让第 nth 次 map32 返回 hr 且不交回地址（nth 从 1 起按调用次序计，含失败的
 * 这次）；nth 为负数时每一次都失败。传 0（或 hr 为 S_OK）恢复成功路径。失败的
 * 那一次也记入调用记录，returned 为假。 */
void
d3d12_fake_backend_fail_video_map32(int nth, long hr);

/* 换掉 map32 交回的地址（0 恢复按次序递增的缺省值）；d3d12_fake_backend_reset
 * 同样恢复。 */
void
d3d12_fake_backend_set_video_map32_va(uint64_t va);

/* 视频子表的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_video_call_count(void);

const struct d3d12_fake_backend_video_call *
d3d12_fake_backend_video_call(int i);

/* 视频子表的上下文组三项（建组、拆组与只读查询）。建组按计划模拟每一步（每个
 * 视频上下文、三条栅栏、伴随队列），可让第 n 步失败（n 从 1 起，按上下文、栅栏、
 * 伴随队列的次序数）；失败时把已建的步骤按相反次序记为拆除，成功建出的组在拆时
 * 同样记拆除。用例按建拆次数配对核对没有残留。计划原样记下，用例与纯函数算出的
 * 计划逐项对照；group_info 交回假的上下文句柄、节点序与单元号，伴随队列是一个
 * 哨兵指针。 */
#define D3D12_FAKE_BACKEND_GROUP_CALLS 16

struct d3d12_fake_backend_group_call {
   const char *name;                   /* "video:group_create" 或 "_destroy" */
   struct d3d12_video_group_plan plan; /* 建组收到的计划；拆组时为那一组的计划 */
   uint32_t priority;                  /* 建组收到的优先级 */
   void *group;                        /* 建组交回的组；拆组收到的组 */
   bool skip_wait;                     /* 拆组收到的 skip_wait */
   bool returned;                      /* 建组是否成功 */
};

/* 假后端按步骤记的建拆次数：上下文、栅栏、伴随队列与 W 专用队列。 */
struct d3d12_fake_backend_group_stats {
   uint32_t context_creates;
   uint32_t context_destroys;
   uint32_t fence_creates;
   uint32_t fence_destroys;
   uint32_t companion_creates;
   uint32_t companion_destroys;
   uint32_t worker_queue_creates;
   uint32_t worker_queue_destroys;
};

/* 让建组在第 nth_step 步失败（从 1 起；0 取消），失败返回 hr。步骤按上下文、三条
 * 栅栏、伴随队列、W 专用队列的次序数。hr 为 S_OK 时不注入。 */
void
d3d12_fake_backend_fail_group_create(int nth_step, long hr);

/* 延后段 CPU 等的失败注入：非 0 时 group_cpu_wait 直接回它（例如
 * DXGI_ERROR_WAIT_TIMEOUT）。传 S_OK 恢复成功路径。 */
void
d3d12_fake_backend_fail_group_cpu_wait(long hr);

/* 上下文组三项的调用条数与第 i 条记录；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_group_call_count(void);

const struct d3d12_fake_backend_group_call *
d3d12_fake_backend_group_call(int i);

/* 假后端按步骤记的建拆次数；指针指向静态结构，下一次调用会覆盖。 */
const struct d3d12_fake_backend_group_stats *
d3d12_fake_backend_group_stats(void);

/* 建组时交回的伴随队列指针（按组指针找回）；group 不是本假后端建出的组时返回
 * NULL。用例据此核对前端把伴随队列当成了队列的后端队列。 */
void *
d3d12_fake_backend_group_companion(void *group);

/* 视频子表执行器用的五项（写表提交、GPU 等与信号、读组栅栏、一段伴随段）：按
 * 调用次序各记一条操作串，用例逐条比对。串的写法：
 *   `MAIN signal P=1`、`AUX wait P>=1`、`AUX submit`、`MAIN wait AUX>=100`、
 *   `COMPANION wait P>=1`、`COMPANION submit 1`、`COMPANION signal Q=1`、
 *   `MAIN wait Q>=1`。
 * 栅栏名 P、X、Q 是三条组栅栏，角色的作业栅栏写角色名。group_submit 交回可设的
 * 作业值（缺省 D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE），group_fence_read 交回该组
 * 栅栏最后一次信号的值。上限之外的调用只计数。
 *
 * 延后段的四项（CPU 信号、CPU 等、暂存块）另记 CPU 信号与等待两条操作串
 * （`cpu signal X=1`、`cpu wait SHADOW_MAIN>=100`）；CPU 等真的等到值或超时，因此
 * 多线程用例可以靠它同步。暂存块交回一块静态缓冲，不记操作串。
 *
 * W 专用队列的两项另记两条操作串（`WORKER submit 1`、`WORKER wait point>=1`）；
 * 点从 1 起每次加 1，等待立即回成功（假后端不模拟执行）。 */
#define D3D12_FAKE_BACKEND_VIDEO_OPS 128
#define D3D12_FAKE_BACKEND_VIDEO_OP_CHARS 48
#define D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE 100ull

/* 假暂存块的字节数与交回的 GPU 地址：16 格 × 4 KiB，与暂存块的常量一致。 */
#define D3D12_FAKE_BACKEND_VIDEO_SCRATCH (16u * 4096u)
#define D3D12_FAKE_BACKEND_VIDEO_SCRATCH_VA 0x30000000ull

/* 换掉 group_submit 交回的作业值；d3d12_fake_backend_reset 恢复缺省值。 */
void
d3d12_fake_backend_set_video_job_fence(uint64_t value);

/* 换掉或读取一条组栅栏的当前值（模拟伴随队列的 GPU 信号与拆队列时的排空）。
 * d3d12_fake_backend_reset 把三条组栅栏都恢复成 0。which_fence 不是组栅栏时
 * 设置无效、读取返回 0。 */
void
d3d12_fake_backend_set_video_group_fence(
   enum d3d12_video_fence_select which_fence, uint64_t value);

uint64_t
d3d12_fake_backend_video_group_fence(
   enum d3d12_video_fence_select which_fence);

/* 等工作线程用：操作串与栅栏值的变化计数，以及等它离开 seen。用法是先取计数、
 * 再查条件，条件不满足时调 d3d12_fake_backend_video_wait_change(计数, 上限)，
 * 醒来后重新取计数再查。计数变化（返回 1）或等满 timeout_ms（返回 0）时返回。
 * 查条件之后才发生的变化不会漏掉：那次变化已让计数离开 seen。 */
unsigned
d3d12_fake_backend_video_changes(void);

int
d3d12_fake_backend_video_wait_change(unsigned seen, unsigned timeout_ms);

/* 在角色的上下文上 GPU 等一条 PanVK 队列（group_gpu_wait_queue）记一条操作串
 * `MAIN wait queue 0xa0>=7`（队列按指针的十六进制写，point 为 0 时不记）。让此后
 * 每次调用都返回 hr（照记操作串）；传 S_OK 恢复，d3d12_fake_backend_reset 同样恢复。 */
void
d3d12_fake_backend_fail_video_gpu_wait_queue(long hr);

/* 五项的操作串条数与第 i 条；越界返回 NULL。条数含超出记录上限的调用。 */
int
d3d12_fake_backend_video_op_count(void);

const char *
d3d12_fake_backend_video_op(int i);

/* 最近一次视频 group_submit 交进来的私有数据字节数与表头的 Format。用例据此
 * 核对编码表（16408 字节、Format 0x100/0x101）。 */
uint32_t
d3d12_fake_backend_video_submit_bytes(void);

uint32_t
d3d12_fake_backend_video_submit_format(void);

/* 最近一次编码表（16408 字节）里值为 value 的条目数。用来核对写表里的重建帧、
 * 缩略帧与同位运动矢量地址。不是编码表时返回 0。 */
uint32_t
d3d12_fake_backend_video_table_value_count(uint32_t value);

/* 最近一次提交的私有数据里寄存器 reg（参数是寄存器号，条目里记的是 reg × 4 的
 * 字节偏移）的值；没有这一项、表头不成立或还没有提交时返回 0。解码表的表头同样是
 * 16 字节（条目数在偏移 10，条目在偏移 16、每项 8 字节，寄存器在项首 16 位）。 */
uint32_t
d3d12_fake_backend_video_submit_reg(uint32_t reg);

/* 让第 nth 次 worker_queue_submit / worker_queue_wait 返回 hr（nth 从 1 起，含失败的
 * 这一次；nth 为 0 或负数时每一次都失败）。传 0 或 S_OK 恢复成功路径。
 * d3d12_fake_backend_reset 同样恢复。 */
void
d3d12_fake_backend_fail_video_worker_submit(int nth, long hr);

void
d3d12_fake_backend_fail_video_worker_wait(int nth, long hr);

/* VDPU121 的七项作业计数（旧格式每帧提交前后各读一次）：按调用次序交回 list 里的
 * 快照（至多 8 项，取完之后一直用最后一项）；list 为空或 count 为 0 时按调用次数
 * 递增（ok 与 start 每次加 1，模拟正常执行）。用例按"提交前后三项增量都为 0"判
 * 复位窗口内的延迟完成。失败注入非 0 时每一次都回它（旧格式按计数不可用处理）。
 * present 为假时把这一项从子表摘掉，模拟没有这一项的后端。三者都可由
 * d3d12_fake_backend_reset 恢复。 */
void
d3d12_fake_backend_set_video_v121_counts(
   const struct d3d12_video_v121_counts *list, unsigned count);

void
d3d12_fake_backend_fail_video_v121_counts(long hr);

/* 计数一项的调用次数（含失败的那几次）；d3d12_fake_backend_reset 清零。 */
unsigned
d3d12_fake_backend_video_v121_count_calls(void);

void
d3d12_fake_backend_set_video_v121_counts_present(bool present);

#endif /* D3D12_FAKE_BACKEND_VIDEO_H */
