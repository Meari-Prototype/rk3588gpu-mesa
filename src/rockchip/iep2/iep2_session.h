/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * IEP2 会话：每路输入一份的作业序号、全局运动反馈与"第二场复用第一次作业的输出"
 * 的判定。
 *
 * IEP2 每完成一个作业，内核读回检测计数与运动矢量直方图（0x400～0x434 与 0x480～
 * 0x4EC）；直方图算出本作业的全局运动，也就是下一个作业写表里的真运动矢量表
 * [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2.c:237-294]。会话保存这份表、
 * 保存上一次作业的复用状态，并逐作业分配作业序号。用户序号由前端按 IEP2 上下文
 * 分配（D3D11/D3D9 每台设备一份、D3D12 每个队列一份），作业的结果按用户序号取回，
 * 用户序号 0 表示不取结果。
 *
 * 约束：
 *   - 纯 C 结构加纯函数：不含缓冲、不调 kmod、不写日志、不访问硬件。三块缓冲、两帧
 *     输出与两帧的取用由调用方负责（D3D11、D3D9 与 D3D12 的缓冲做法不同）。
 *   - 只包含 C 标准头与同目录的两个头，C 与 C++ 都能包含。
 *   - 反馈不等待：取不到上一个作业的结果时沿用上一份表并计数，调用方不阻塞在硬件
 *     作业上。调用方在建第 k + 1 个作业之前，先按第 k 个作业的用户序号取一次结果，
 *     再以作业序号 k 输入 iep2_session_feedback（编排见
 *     src/rockchip/vcore/vcore_iep2_runner.c）。
 *
 * 算法与判定规则的依据见 rk3588gpu-win/docs/video/d3d11-video/rga-iep/design.md 的
 * "IEP2 会话与反馈"一节。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "iep2_regs.h"
#include "iep2_wtab.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 直方图的 bin 数：28 个字，每个字两个 16 位 bin。下标 0～55 对应运动矢量 −28～
 * +27，零运动的下标是 28。 */
#define IEP2_HIST_BINS 56u

/* 一个作业的读回结果：中断状态、检测计数、运动矢量直方图。
 * 三段与内核结果结构 rkgpu_video_iep_result 的 Status、Dect、MvHist 同序同宽
 * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:721-756]。
 * 内核结果里的 ReadOk 为 0 时三段都无效，调用方此时不输入反馈（传 NULL）。 */
struct iep2_result {
   uint32_t int_sts;                        /* 中断状态（INT_STS 原值） */
   uint32_t dect[IEP2_DECT_WORDS];          /* 检测计数，0x400～0x434 */
   uint32_t mv_hist[IEP2_HIST_WORDS];       /* 运动矢量直方图，0x480～0x4EC */
};

/*
 * 结果可用与否：中断状态有 bit0（帧完成），且没有 bit4（总线错）与 bit5（超时）。
 * 其余位（bit1 是 OSD 区超限）不影响直方图，照样可用。R 为空时回假。
 */
bool
iep2_result_ok (const struct iep2_result *r);

/*
 * 把 28 个直方图字拆成 56 个 bin：Bins[2i] = Words[i] 的低 16 位，Bins[2i + 1] =
 * 高 16 位 [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:751-755]。
 * 调用条件：两个数组都非空，Words 至少 IEP2_HIST_WORDS 项。
 */
void
iep2_hist_bins (const uint32_t words[IEP2_HIST_WORDS],
                uint32_t bins[IEP2_HIST_BINS]);

/*
 * 由直方图算真运动矢量表：清零运动的那一格（下标 28）、按 bin 计数从大到小选出前 8
 * 个，计数严格大于 6 × ((tile_rows × tile_cols) >> 7) 的项写入，第一个不满足的项
 * 停止；第 0 项就不满足时写 0 并置有效（表示"整幅画面不动"）。
 *
 * 排序是选择排序，只在严格大于时交换，因此相等的 bin 保持下标小的在前——次序对相等
 * 项的归属有影响，与 MPP 的 iep2_sort 相同
 * [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2_gmv.c:28-126]。
 * 本函数在栈上拷两份 bin（56 项：查计数用的一份与排序用的一份），不改调用方的数组，
 * 也不分配内存。
 *
 * 调用条件：bins 至少 IEP2_HIST_BINS 项；tile_rows = (高 + 3) / 4、tile_cols =
 * (宽 + 15) / 16；list 与 vld 至少 IEP2_MV_TRU_COUNT 项，本函数先清 8 项再写。
 * 表项的 6 位值与有效位的写法由 iep2_wtab 负责。
 */
void
iep2_update_gmv (const uint32_t bins[IEP2_HIST_BINS], uint32_t tile_rows,
                 uint32_t tile_cols,
                 int8_t list[IEP2_MV_TRU_COUNT],
                 uint8_t vld[IEP2_MV_TRU_COUNT]);

/* iep2_session_step 的答复。RUN 要调用方建并提交一个新作业；REUSE 不再提交，取上一次
 * 作业已经写出的另一帧输出。 */
enum iep2_step {
   IEP2_STEP_RUN = 0,
   IEP2_STEP_REUSE = 1,
};

/*
 * 一路 IEP2 输入的会话。尺寸、两个行距随会话固定；表与序号随作业推进；复用状态与
 * 五个计数供日志与单测查。
 *
 * 复用判定的状态（last_*）由 iep2_session_step 每次调用都改写，调用方不要读写。
 * 计数：runs 是 prepare 的次数（提交的作业数），reuse 是复用次数，feedback_used 是
 * 用上的反馈次数，feedback_late 是取不到结果的次数，feedback_bad 是结果不可用的
 * 次数。
 */
struct iep2_session {
   uint32_t width;
   uint32_t height;
   uint32_t src_stride;      /* 源帧行距，字节 */
   uint32_t dst_stride;      /* 输出帧行距，字节 */

   /* 下一个作业写表用的真运动矢量表：由上一个作业的反馈算出。 */
   int8_t   mv_list[IEP2_MV_TRU_COUNT];
   uint8_t  mv_vld[IEP2_MV_TRU_COUNT];

   /* 作业序号：从 1 起，0 表示不取结果。last_seq 是最近一个作业，fed_seq 是用过反馈
    * 的那一个。 */
   uint64_t next_seq;
   uint64_t last_seq;
   uint64_t fed_seq;

   /* 上一次的判定与那次的输入：上一次是否"运行"、那次的输出帧号、三帧亮度地址与
    * 场序。 */
   bool     last_run;
   uint32_t last_output_index;
   uint32_t last_cur_y;
   uint32_t last_nxt_y;
   uint32_t last_pre_y;
   uint32_t last_field_order;

   uint32_t runs;
   uint32_t reuse;
   uint32_t feedback_used;
   uint32_t feedback_late;
   uint32_t feedback_bad;
};

/*
 * 建立一个会话：整个结构清 0，填尺寸与两个行距，表全 0。第一个作业的表全 0，与 MPP
 * 初始化之后的状态相同。调用条件：S 非空。尺寸与行距换了时调用方重建会话（输出
 * 缓冲随尺寸）。
 */
void
iep2_session_init (struct iep2_session *s, uint32_t width, uint32_t height,
                   uint32_t src_stride, uint32_t dst_stride);

/*
 * 会话能不能接这一路输入：尺寸与源行距都不变时回真。输出行距随尺寸一起变，因此不
 * 单查。S 为空时回假。
 */
bool
iep2_session_matches (const struct iep2_session *s, uint32_t width,
                      uint32_t height, uint32_t src_stride);

/*
 * 判本帧要提交新作业还是复用上一次的输出。三帧亮度地址与场序是本次作业的输入，
 * OutputIndex 是本次要取的输出帧号（判定层只给 0、1）。
 *
 * 复用条件（同时成立才复用）：上一次判定是同一会话的"运行"、那次的输出帧号是 0、
 * 本次输出帧号是 1、三帧亮度地址与场序都没变。只认紧接着的第二场：解码表面按环
 * 复用，三帧地址相同不代表内容相同。
 *
 * *UseDst 是本次该取哪一帧输出：0 是顶场帧、1 是底场帧。顶场优先的 0、1 号输出依次
 * 取顶场帧与底场帧，底场优先的次序相反（与 bob 的取场规则、MPP 的输出次序相同）。
 * 输出帧号大于 1 时按 0 号输出、不复用：宁可多提交一次作业，也不取错一帧。
 *
 * 每次调用都改写复用状态，因此回 REUSE 之后再同样调一次回 RUN。
 * 调用条件：S 与 UseDst 非空。
 */
enum iep2_step
iep2_session_step (struct iep2_session *s, uint32_t cur_y, uint32_t nxt_y,
                   uint32_t pre_y, uint32_t field_order,
                   uint32_t output_index, uint32_t *use_dst);

/*
 * 为一次新作业准备入参：把会话的尺寸、两个行距与真运动矢量表填进 Job，分配本作业的
 * 序号并回它，同时记 last_seq 并把 runs 加 1。序号从 1 起递增，不重复。
 *
 * 地址、场序、两帧输出与三块缓冲的地址由调用方按本次作业填：它们每帧都可能不同。
 * 调用条件：S 与 Job 非空。
 */
uint64_t
iep2_session_prepare (struct iep2_session *s, struct iep2_job *job);

/*
 * 输入一个作业的读回结果。Seq 是本作业的序号：它不是最近一个作业（更早的作业，或已经
 * 被下一个作业顶替），或者已经用过反馈（Seq 不大于 fed_seq）时什么都不做。
 * R 为空（结果还没完成或读回无效）时只把 feedback_late 加 1，沿用上一份表；结果
 * 不可用（iep2_result_ok 为假）时只把 feedback_bad 加 1。其余情况按直方图算出新的
 * 真运动矢量表，记 fed_seq = Seq，feedback_used 加 1。
 *
 * 先输入同序号的空结果、后输入同序号的有效结果时，后一次仍然生效：fed_seq 只在用上反馈
 * 时推进。调用条件：S 非空；R 为空表示取不到结果。
 */
void
iep2_session_feedback (struct iep2_session *s, uint64_t seq,
                       const struct iep2_result *r);

#ifdef __cplusplus
}
#endif
