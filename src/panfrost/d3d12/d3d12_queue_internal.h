/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令队列模块交给前端其它模块的内部入口（模块文档
 * rk3588gpu-win/docs/d3d12/queues/command-queues/）。
 *
 * 队列对象对外不透明（字段在 d3d12_queue.c）。视频执行器（d3d12_video_exec.c）、
 * 块映射（d3d12_tile_map.c）与视频解码核心（d3d12_video_dec_core.cpp）要读队列的
 * 设备、在队列的提交锁内执行、取下一个视频段号、记一次视频提交，以及取各上下文已
 * 等到的初始化点记录序号；这六项实现在 d3d12_queue.c，声明集中在本头，定义方与各
 * 使用方都包含它，签名不一致时编译失败。
 *
 * 不放进公开的 d3d12_queue.h：那里有几十个包含者，而且 d3d12_queue_video_init_seen
 * 的参数要视频队列规则头（d3d12_video_queue_rules.h 的 enum d3d12_video_role），
 * 放进去会让每个包含者都多拖进视频队列规则。
 *
 * 队列自己的内部命令 d3d12_queue_internal_{begin,submit,cancel}_locked（在队列自己的
 * 命令池上录、交、撤一张命令缓冲）声明在 d3d12_reserved.h，不在本头；两者只是名字
 * 相近。
 *
 * 文档：D12-QUE-QUEUE
 */

#ifndef D3D12_QUEUE_INTERNAL_H
#define D3D12_QUEUE_INTERNAL_H

#include <stdint.h>

/* enum d3d12_video_role（d3d12_queue_video_init_seen 的参数）。纯规则头，C 与 C++
 * 都能包含。 */
#include "d3d12_video_queue_rules.h"

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;
struct d3d12_queue;

/* 队列所属的设备。队列为空或没有建出时返回 NULL。只读。 */
struct d3d12_device *
d3d12_queue_device(const struct d3d12_queue *queue);

/* 取与放队列的提交锁（独占）。队列为空时什么也不做。视频执行器在锁内按记录次序
 * 提交，块映射在锁内交它的绑定；锁内不调运行时的回调，也不做 CPU 等待。 */
void
d3d12_queue_lock_submit(struct d3d12_queue *queue);

void
d3d12_queue_unlock_submit(struct d3d12_queue *queue);

/* 下一个视频段号：从 1 起，每调一次加一，跨批递增。调用方持有提交锁。队列为空时
 * 返回 0。 */
uint32_t
d3d12_queue_next_video_segment(struct d3d12_queue *queue);

/* 记一次视频提交：提交次数加一、最后一个信号点写本批最后一段的段号（视频批的
 * "点"就是段号，拆队列的销毁行据此写出这条队列交了多批、最后一段是第几段）。
 * 队列为空时什么也不做。 */
void
d3d12_queue_note_video_submission(struct d3d12_queue *queue, uint64_t point);

/* 视频上下文组的队列在 role 的上下文上已处理到的初始化点记录序号：伴随队列一份
 * （D3D12_VIDEO_ROLE_COMPANION），其余角色一份。调用方持有提交锁。队列为空时返回
 * NULL。 */
uint64_t *
d3d12_queue_video_init_seen(struct d3d12_queue *queue,
                            enum d3d12_video_role role);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_QUEUE_INTERNAL_H */
