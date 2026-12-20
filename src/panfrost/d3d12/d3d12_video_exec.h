/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频命令队列的执行器（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 解码与编码命令列表录制下来的是一串记录（d3d12_video_cmd.h），不是一张命令
 * 缓冲。本文件把记录逐条执行：本批的列表逐张校验之后，按列表次序、记录次序取
 * 执行器表（d3d12_video_exec_table.c）里那一行，交给它执行。执行器只经后端表的
 * 视频子表（d3d12_video_backend.h）提交与同步，不认 kmod 与 PanVK。
 *
 * 段号：一条队列的上下文组每开一段取下一个段号 k（从 1 起，跨批递增）。三条栅栏
 * 的值都取段号：seg_start（P）由主上下文 GPU 信号，deferred_done（X）由工作线程
 * CPU 信号，companion_done（Q）由伴随队列 GPU 信号；同一段只用其中两条。
 *
 * 执行器对象只在一批之内有效（d3d12_video_exec_execute 就地构造）：它记本批的
 * 设备、队列、组、最近一段的段号与作业数，以及失败时停在哪一条。段号计数器归
 * 队列对象（跨批递增），执行器只取用，不自己保存。
 *
 * 失败即停：一条记录的执行器回失败时后面的记录不再执行（已交给内核的作业不
 * 撤回），整批结束后把设备置为已移除，按"每台设备只报一次"经 pfnSetErrorCb 报
 * D3DDDIERR_DEVICEREMOVED；设备已移除时整批丢弃，与 3D 队列同一规则与日志。
 *
 * 本头给前端库、PanVK 一侧的库与单测共用：包含主仓库的契约头取 RKG_VID_SUB_PRIV
 * （写表），不包含 Vulkan 与 kmod 的头。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_EXEC_H
#define D3D12_VIDEO_EXEC_H

#include "d3d12_adapter.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_cmd.h"
#include "d3d12_video_queue_rules.h"

#include "rk3588gpu_wddm.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;
struct d3d12_queue;
struct d3d12_video_job;
/* 执行器对象在本头后面定义；这里的声明不能省：执行器表的函数指针类型里首次
 * 出现的 struct 标记只在那个声明符内有效，省了它就会另起一个同名而不同的类型。 */
struct d3d12_video_exec;

/* 执行器表的一行：种类的名字（日志用）与执行一条载荷的入口。载荷是该条记录的
 * 载荷（d3d12_video_cmd_payload），按种类解释。执行器返回 S_OK 表示这一条已交给
 * 后端；回失败时执行器停在这一条。 */
struct d3d12_video_exec_ops {
   const char *name;
   HRESULT (*execute)(struct d3d12_video_exec *ex, const void *payload);
};

/* 执行器表的行数：记录种类的最大值加一。下标就是种类（enum d3d12_video_cmd_kind
 * 从 1 起），下标 0 不用。表在 d3d12_video_exec_table.c，单测可以换掉一行。 */
#define D3D12_VIDEO_EXEC_TABLE_ROWS (D3D12_VIDEO_CMD_SET_PREDICATION + 1)

extern struct d3d12_video_exec_ops
   d3d12_video_exec_table[D3D12_VIDEO_EXEC_TABLE_ROWS];

/* 伴随段等的组栅栏（d3d12_video_exec_companion 的 wait_on）：段起点 P，或本批最近
 * 一段延后段的完成 X（延后段由 d3d12_video_exec_defer 入队）。 */
enum d3d12_video_wait {
   D3D12_VIDEO_WAIT_SEG_START = 0,
   D3D12_VIDEO_WAIT_DEFERRED_DONE,
};

/* 一份执行器对象：一批之内有效。字段对调用方只读，由
 * d3d12_video_exec_execute 或 d3d12_video_exec_init 填好之后交给各执行器与下面
 * 五个入口。 */
struct d3d12_video_exec {
   struct d3d12_device *dev;
   struct d3d12_queue *queue;
   void *group;                       /* 队列的上下文组（后端表交出） */
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_type; /* 解码或编码（只回视频位） */
   uint32_t segment;                  /* 本批最近一段的段号，0 表示还没开段 */
   uint32_t deferred;                 /* 本批最近一段延后段的段号，0 表示没有 */
   uint32_t jobs;                     /* 本批交给后端的作业数 */
   bool failed;                       /* 失败即停：后面的记录不再执行 */
   HRESULT hr;                        /* 失败那一条交回的 HRESULT */
   enum d3d12_video_role main_role;   /* 主上下文角色：零值为 MAIN，处理段为 COMPANION */
   /* 本批已在哪些角色的上下文上等过保留资源的初始化点（按 1 << 角色记，
    * d3d12_video_exec_init_wait）：每批每个角色只取一次记录。 */
   uint32_t init_waited;
};

/* 就地构造一份执行器对象：main_role 指定这一批的主上下文角色（解码与编码传
 * D3D12_VIDEO_ROLE_MAIN，视频处理队列的分段执行传 D3D12_VIDEO_ROLE_COMPANION）。
 * 只读队列的设备与上下文组指针，不调后端、不取锁。 */
void
d3d12_video_exec_init(struct d3d12_video_exec *ex, struct d3d12_device *dev,
                      struct d3d12_queue *queue,
                      D3D12DDI_COMMAND_QUEUE_FLAGS queue_type,
                      enum d3d12_video_role main_role);

/* pfnExecuteCommandLists 的解码与编码分支（装进两张视频队列表）。在取提交锁
 * 之前逐张校验（魔数、已关闭、队列类型相同），任一张不合格整批不交；再按列表
 * 次序、记录次序执行。设备已移除时整批丢弃。Count 为 0 时什么都不做。 */
void APIENTRY
d3d12_video_exec_execute(D3D12DDI_HCOMMANDQUEUE hCommandQueue, UINT Count,
                         const D3D12DDI_HCOMMANDLIST *pCommandLists);

/* 在主上下文或从属上下文提交一张写表（本包对后续包提供的接口）。只在持有队列
 * 提交锁的执行器回调内调用：取下一个段号与提交都由锁串行化。取下一个段号
 * k，在 ex->main_role（主上下文）上 GPU 信号段起点 P = k；role 不是
 * ex->main_role 时先在 role 的上下文上 GPU 等 P ≥ k，再提交，调用方随后用
 * d3d12_video_exec_join 把它接回 ex->main_role。table 是填好的写表，
 * table_bytes 是它的字节数（解码表 3088、编码表 16408），frame 与 tag 只进日志。
 * 成功返回 S_OK 并经 out_fence 交出这一次的作业值（该上下文作业栅栏的信号值）；
 * 失败返回后端交回的 HRESULT，段号仍然前进。 */
HRESULT
d3d12_video_exec_submit(struct d3d12_video_exec *ex,
                        enum d3d12_video_role role,
                        const RKG_VID_SUB_PRIV *table, uint32_t table_bytes,
                        uint32_t frame, const char *tag, uint64_t *out_fence);

/* ex->main_role（主上下文）GPU 等某个上下文的作业栅栏到 fence_value（把从属
 * 上下文接回主上下文，例如 AV1 的 AUX 接回 MAIN）。role 是交出作业的那个角色；
 * fence_value 是 d3d12_video_exec_submit 交回的作业值。成功返回 S_OK，其余见
 * 后端表。 */
HRESULT
d3d12_video_exec_join(struct d3d12_video_exec *ex, enum d3d12_video_role role,
                      uint64_t fence_value);

/* 一段伴随段（本包对后续包提供的接口）。只在持有队列提交锁的执行器回调内调用：
 * 取下一个段号与伴随队列的提交都由锁串行化。次序固定：取下一个段号 k → 主上下文
 * GPU 信号 P = k → 伴随队列 GPU 等 wait_on 指定的栅栏（等 P 时等到 k，等 X 时等到
 * 本批最近一段延后段的段号）→ 经后端交 count 条命令缓冲 → 伴随队列 GPU 信号
 * Q = k → 主上下文 GPU 等 Q ≥ k。一步失败即返回它的 HRESULT，后面的步骤不再做。
 * 连续几条伴随段记录各算一段，不合并。
 *
 * 成功返回时"主上下文等 Q ≥ k"已经排在那条上下文上，此后开的任何段的信号 P 都排在
 * 它之后：主上下文按序执行，P 到点意味着此前排的等待都已满足。延后段的工作因此排在
 * 本段完成之后（见 d3d12_video_exec_defer 的注释），所以这一步必须留在本函数的最后
 * 一步。 */
HRESULT
d3d12_video_exec_companion(struct d3d12_video_exec *ex,
                           void *const *cmdbufs, uint32_t count,
                           enum d3d12_video_wait wait_on);

/* 一段延后段（由 d3d12_video_deferred.c 实现）。只在持有队列提交锁的执行器回调内
 * 调用。次序固定：取下一个段号 k → 主上下文 GPU 信号 P = k → 主上下文 GPU 等
 * X ≥ k → 把任务（载荷按字节数拷贝）交给本队列的工作线程。工作线程在影子上下文上
 * GPU 等 P ≥ k、执行任务、最后 CPU 信号 X = k；任务失败仍信号 X。设备已移除时工作
 * 线程只按段号信号 X、不执行任务。入队失败时本函数先 CPU 信号 X = k（已排进主上下
 * 文的等 X 不永远挂着）再回失败。成功返回 S_OK。
 *
 * 排在此前各段之后：工作线程等 P ≥ k，而 P = k 只在主上下文此前排的全部等待都满足
 * 之后才发出，所以本段的工作排在此前各伴随段完成（Q）、各延后段完成（X）以及运行时
 * 此前插进主上下文的应用等待之后。要让本段的工作排在某段伴随段之后时，先调
 * d3d12_video_exec_companion（等 P），返回 S_OK 之后再调本函数；伴随段返回失败时不开
 * 本段，把它的 HRESULT 交回执行器。录制时取的 COMPANION 记录排在延后段记录之前也
 * 满足这一条：执行器按记录次序执行，伴随段失败时停在它那里。 */
HRESULT
d3d12_video_exec_defer(struct d3d12_video_exec *ex,
                       const struct d3d12_video_job *job);

/* 在 role 的上下文上 GPU 等保留资源的初始化点（零页的整份绑定由 3D、计算或复制
 * 队列执行，视频队列不执行）：经 d3d12_reserved_take_init_points 取出这条队列在
 * 这个上下文上还没等过的、未完成的记录，每条经后端表 group_gpu_wait_queue 在
 * role 的上下文上 GPU 等（不在 CPU 上等）。本批已在 role 上等过时直接返回 S_OK。
 * 调用方持有队列的提交锁，在 role 的上下文开段（信号 P 或交作业）之前调用。
 *
 * 执行器的判定次序（d3d12_video_exec_submit、_companion、_defer 的第一步）：
 * 1. 段起点 P 由主上下文（ex->main_role，伴随段与延后段是 MAIN）信号，先在主上下文
 *    上等：从属上下文（AUX 与视频处理的 RGA3、IEP2）、影子上下文与 W 专用队列都等
 *    P ≥ k 之后才开始工作，P 排在这个等待之后，它们因此都排在等待之后，不另等。
 * 2. 伴随段另在 COMPANION 上等：伴随队列按 wait_on 等 P 或等 X，本批没有延后段时
 *    等 X 是空操作，伴随队列不经 P 排在主上下文之后。
 * 视频处理队列这一批的主线片段直接交在伴随队列上（不经执行器），由
 * d3d12_queue_run_reserved_pending_locked 在交任何工作之前在 COMPANION 上调本函数。
 *
 * 失败回后端或保留资源一侧的返回码，原因行写出队列、角色、组、等的队列与点、
 * 返回码；调用方不开这一段，执行器按"失败即停"结束这一批，在锁外按
 * d3d12_removed_submit_report 报告。entry 为空时按 "pfnExecuteCommandLists" 写。 */
HRESULT
d3d12_video_exec_init_wait(struct d3d12_video_exec *ex,
                           enum d3d12_video_role role, const char *entry);

/* 拆队列前的排空（d3d12_queue.c 在拆上下文组之前调用）：停收、排空本队列的工作
 * 线程并结束它。device_removed 为真时不执行仍排队的任务、只按段号信号 X。队列没有
 * 工作线程时什么都不做。工作线程的提交与 CPU 信号都要用上下文组，因此必须在
 * group_destroy 之前调用。 */
void
d3d12_video_exec_shutdown(struct d3d12_queue *queue, bool device_removed);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_EXEC_H */
