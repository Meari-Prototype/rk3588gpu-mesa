/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理硬件（RGA3 与 IEP2）的可用性入口（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 建处理队列与之后的硬件分流从这里问两个单元是否可用；规则由公共层
 * src/rockchip/vcore/vcore_c.h 与 VideoCaps.h 的同一组判断给出，本文件只把
 * struct d3d12_video_facts 映射到该接口。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VP_HW_H
#define D3D12_VP_HW_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct d3d12_device;
struct d3d12_queue;
struct d3d12_resource;
struct d3d12_video_exec;
struct d3d12_video_facts;
struct d3d12_video_processor;
struct d3d12_vp_iep2_session;
struct iep2_session;

#ifdef __cplusplus
extern "C" {
#endif

/* 问指定的视频处理硬件单元在本适配器的视频事实下是否可用。unit 取
 * D3D12_VIDEO_UNIT_RGA3（7）或 D3D12_VIDEO_UNIT_IEP2（8）；f 为空或其它单元
 * 一律返回 false。 */
bool
d3d12_vp_hw_available(const struct d3d12_video_facts *f, uint32_t unit);

/* 视频处理硬件段的种类：下标 0 不用，后续各包按种类登记段执行表。 */
enum d3d12_vp_hw_kind {
   D3D12_VP_HW_RGA3 = 1,
   D3D12_VP_HW_IEP2 = 2,
};

#define D3D12_VP_HW_KIND_COUNT (D3D12_VP_HW_IEP2 + 1)

/* 视频处理硬件段记录（从命令分配器的 CPU 内存区分配）：记下硬件种类、对应的处
 * 理器对象指针、排在第几个主线命令缓冲之前（before）、录制好的后备命令缓冲，以
 * 及紧跟在结构后面的变长记录（rec_bytes 与 rec）。 */
struct d3d12_vp_hw_seg {
   enum d3d12_vp_hw_kind kind;
   const void *proc;
   uint32_t before;
   void *fallback_cmdbuf;
   size_t rec_bytes;
   const void *rec;
};

/* 段执行表的一行：run 返回 S_OK 表示硬件已提交或复用，返回 S_FALSE 表示走这
 * 一段的后备命令缓冲，返回失败码表示停止本批并上报设备移除或错误。 */
struct d3d12_vp_hw_ops {
   HRESULT (*run)(struct d3d12_video_exec *ex, const struct d3d12_vp_hw_seg *s);
};

extern struct d3d12_vp_hw_ops d3d12_vp_hw_table[D3D12_VP_HW_KIND_COUNT];

/* RGA3 段执行入口（在 d3d12_vp_hw_table[D3D12_VP_HW_RGA3] 静态挂好），另提供
 * 重置后的重挂入口供测试复位全局表时恢复 RGA3 行。 */
HRESULT
d3d12_vp_rga3_run(struct d3d12_video_exec *ex, const struct d3d12_vp_hw_seg *s);

void
d3d12_vp_hw_rga3_register(void);

/* 处理队列拆除前记账的四项合计计数与本队列的 IEP2 用户序号。 */
struct d3d12_vp_hw_totals {
   uint64_t rga3_segs;
   uint64_t iep2_runs;
   uint64_t iep2_reuse;
   uint64_t fallback;
   /* 本队列最后分配的 IEP2 用户序号（0 = 还没有）。0xE0C 按（上下文，用户序号）
    * 取结果，上下文属于本队列的组，序号在队列内唯一递增即可。与上面四项同在
    * submit_lock 下改；不进拆队列的合计行。 */
   uint64_t iep2_user_seq;
};

/* 在处理列表上开始一段硬件段：结束当前主线命令缓冲、把变长记录与段登记从命令池
 * 的 CPU 内存区分配并记下 before、为后备取一个新命令缓冲设为当前并经 out_cmdbuf
 * 交回。每次切换命令缓冲按复位规则清空按命令缓冲记的状态，查询堆与列表级状态
 * 保留；失败经 d3d12_cmd_list_backend_failed 上报。 */
HRESULT
d3d12_vp_hw_seg_begin(D3D12DDI_HCOMMANDLIST list, enum d3d12_vp_hw_kind kind,
                      const void *proc, const void *rec, size_t bytes,
                      void **out_cmdbuf);

/* 结束当前硬件段的后备命令缓冲，并取一个新的主线命令缓冲继续后续录制。 */
HRESULT
d3d12_vp_hw_seg_end(D3D12DDI_HCOMMANDLIST list);

/* 执行单条段记录：若该种类尚未登记或 run 为空则返回 S_FALSE（走后备）。 */
HRESULT
d3d12_vp_hw_seg_run(struct d3d12_video_exec *ex,
                    const struct d3d12_vp_hw_seg *seg);

/* 有上下文组时的一批分段执行（调用方已持有提交锁并完成查询堆认领）：在主线命令
 * 缓冲片段、段执行表（main_role = COMPANION）与 S_FALSE 时的后备命令缓冲之间
 * 交替提交，每次成功的 queue_submit 更新 *out_last_point；init_pools 只在第一
 * 次 queue_submit 时带上（若成功则置 *out_init_sent = true 并记录
 * *out_init_point）。全部完成后返回 S_OK，失败即停并交回对应的 HRESULT。 */
HRESULT
d3d12_vp_hw_execute_batch(struct d3d12_device *dev, struct d3d12_queue *queue,
                          void *backend_queue,
                          const D3D12DDI_HCOMMANDLIST *cmd_lists,
                          uint32_t list_count, void **scratch_cmdbufs,
                          void *const *init_pools, uint32_t init_count,
                          uint64_t *out_init_point, uint64_t *out_last_point,
                          bool *out_any_point, bool *out_init_sent);

/* 合计计数登记与只读查询（各执行路径或测试使用）。 */
void
d3d12_vp_hw_note_rga3_seg(struct d3d12_video_exec *ex);

void
d3d12_vp_hw_note_iep2_run(struct d3d12_video_exec *ex);

void
d3d12_vp_hw_note_iep2_reuse(struct d3d12_video_exec *ex);

/* 分配本队列的下一个 IEP2 用户序号（从 1 起递增，同一队列组的处理器共用一个
 * HW_IEP2 上下文，所以按队列分配）。ex、ex->queue 或计数结构为空时回 0（不取
 * 结果）。调用方持有本队列的 submit_lock。 */
uint64_t
d3d12_vp_hw_next_iep2_user_seq(struct d3d12_video_exec *ex);

void
d3d12_vp_hw_queue_totals(const struct d3d12_queue *queue,
                         struct d3d12_vp_hw_totals *out);

struct d3d12_vp_hw_totals *
d3d12_queue_vp_hw_totals_rw(struct d3d12_queue *queue);

/* 队列上下文组销毁时的 UAF 防护回调：d3d12_queue_destroy 在 group_destroy 之后
 * 调 d3d12_vp_hw_queue_gone(group) 通知已登记的会话清理失效组指针。回调内不可
 * 再调 register / unregister；unregister 保证在返回前等待进行中的回调完成。 */
typedef void (*d3d12_vp_hw_queue_gone_fn)(void *group, void *user);

bool
d3d12_vp_hw_queue_gone_register(d3d12_vp_hw_queue_gone_fn fn, void *user);

void
d3d12_vp_hw_queue_gone_unregister(d3d12_vp_hw_queue_gone_fn fn, void *user);

void
d3d12_vp_hw_queue_gone(void *group);

/* ---- IEP2 每流会话对象与生命周期 ---- */

/* 取指定输入流的 IEP2 会话：尚无会话则按给定宽高新建并初始化内部纹理/缓冲；
 * 尺寸变化时先同步销毁旧会话（等待在途作业）再新建；建立失败写一次原因并回空。 */
struct d3d12_vp_iep2_session *
d3d12_vp_iep2_session_get(struct d3d12_device *dev,
                          struct d3d12_video_processor *proc,
                          uint32_t stream, uint32_t width, uint32_t height);

/* 销毁单个 IEP2 会话：注销队列销毁回调，若仍绑定在未拆的队列上且最近围栏非 0，
 * CPU 等 HW_IEP2 作业围栏完成后释放全部 5 个内部资源与会话内存。 */
void
d3d12_vp_iep2_session_destroy(struct d3d12_vp_iep2_session *session);

/* 销毁视频处理器下所有已建立的 IEP2 流会话并置空槽位。 */
void
d3d12_vp_iep2_proc_destroy(struct d3d12_video_processor *proc);

/* 记录或清除最近一次在硬件上提交 IEP2 作业时所绑的视频组与作业围栏值。 */
void
d3d12_vp_iep2_session_set_fence(struct d3d12_vp_iep2_session *session,
                                void *group, uint64_t fence);

/* 读取当前会话记录的视频组与最近作业围栏值（供执行侧与单测检查）。 */
void
d3d12_vp_iep2_session_get_fence(struct d3d12_vp_iep2_session *session,
                                void **out_group, uint64_t *out_fence);

/* 取得会话持有的 5 个内部资源句柄（两张 NV12 输出纹理与 MD、MV、ROI 三块缓冲）。 */
void
d3d12_vp_iep2_session_get_resources(
   const struct d3d12_vp_iep2_session *session,
   struct d3d12_resource **out_dst0, struct d3d12_resource **out_dst1,
   struct d3d12_resource **out_md, struct d3d12_resource **out_mv,
   struct d3d12_resource **out_roi);

/* 取得内部嵌入的状态机结构指针（仅在引入 iep2_session.h 的调用方解引用）。 */
const struct iep2_session *
d3d12_vp_iep2_session_iep2(const struct d3d12_vp_iep2_session *session);

#ifdef __cplusplus
}
#endif

#endif
