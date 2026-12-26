/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_iep2_runner.c -- IEP2 去隔行一次运行的编排。
 *
 * 次序（vcore_iep2_runner_run）：
 *   1. 复用判定；回 REUSE 时直接返回，四个回调一个都不调；
 *   2. 调用方的三帧核对结论；
 *   3. 按上一个已提交作业的用户序号取结果，以它的会话序号交给会话；
 *   4. 取会话自有的输出与缓冲地址；
 *   5. 备作业、建写表并核对（状态码与条数）；
 *   6. 分配用户序号、填提交私有数据；
 *   7. 交给调用方提交，作业交给内核之后记账。
 *
 * 任何一步退回 bob 都作废复用状态，设备丢失时不动。不访问设备、不写日志、
 * 不分配内存（提交私有数据 16408 字节放在栈上）。理由见
 * rk3588gpu-win/docs/video/d3d11-video/rga-iep/design.md 的
 * "VID-D11V-RGA-IEP2EXEC"一节。
 */
// 文档：VID-D11V-RGA

#include <string.h>

#include "vcore_iep2_runner.h"

void
vcore_iep2_runner_init(struct vcore_iep2_runner *r, uint32_t width, uint32_t height,
                       uint32_t src_stride, uint32_t dst_stride)
{
   iep2_session_init(&r->iep2, width, height, src_stride, dst_stride);
   r->last_submitted_seq = 0u;
   r->last_user_seq = 0u;
}

bool
vcore_iep2_runner_matches(const struct vcore_iep2_runner *r, uint32_t width,
                          uint32_t height, uint32_t src_stride)
{
   return iep2_session_matches(r != NULL ? &r->iep2 : NULL, width, height,
                               src_stride);
}

/* 一次退回 bob 之后作废会话的复用状态。那一次的判定回"运行"却没有把输出交给
 * 调用方（没有提交，或提交后读不到），下一个输出帧号 0、1 都不该复用那一次的
 * 结果。复用状态只由会话的复用判定改写，这里用一次不会命中的调用覆盖：输出帧号
 * 写 1，使 last_output_index 为 1（复用的前提是它为 0），三帧地址与场序写 0
 * （有效的输入帧地址不会是 0，调用方的核对已经挡住）。 */
void
vcore_iep2_runner_cancel(struct vcore_iep2_runner *r)
{
   uint32_t use_dst = 0u;

   iep2_session_step(&r->iep2, 0u, 0u, 0u, 0u, 1u, &use_dst);
}

enum vcore_iep2_result
vcore_iep2_runner_run(struct vcore_iep2_runner *r,
                      const struct vcore_iep2_frames *f,
                      const struct vcore_iep2_runner_ops *ops, void *ctx,
                      struct vcore_iep2_run_info *info)
{
   struct vcore_iep2_outputs out;
   struct iep2_job job;
   RKG_VID_REG_ENTRY entries[IEP2_WTAB_ENTRIES];
   RKG_VID_SUB_ENC_PRIV priv;
   enum vcore_iep2_result res;
   bool submitted;

   if (info == NULL)
      return VCORE_IEP2_BOB;
   memset(info, 0, sizeof *info);
   if (r == NULL || f == NULL || ops == NULL || ops->outputs == NULL ||
       ops->next_user_seq == NULL || ops->submit == NULL)
      return VCORE_IEP2_BOB;

   /* 1. 复用判定：第二场读上一次作业已经写出的另一帧，不读输入、不提交。 */
   if (iep2_session_step(&r->iep2, f->cur_y, f->nxt_y, f->pre_y, f->field_order,
                         f->output_index, &info->use_dst) == IEP2_STEP_REUSE)
      return VCORE_IEP2_REUSE;

   /* 2. 调用方的三帧核对结论。 */
   if (!f->inputs_ok) {
      vcore_iep2_runner_cancel(r);
      info->stage = VCORE_IEP2_STAGE_INPUT;
      return VCORE_IEP2_BOB;
   }

   /* 3. 反馈：按上一个已提交作业的用户序号非阻塞地取一次结果。取不到时传空结果，
    * 会话沿用上一份运动矢量表并计 feedback_late。 */
   if (r->last_submitted_seq != 0u && r->last_user_seq != 0u) {
      struct iep2_result rr;
      bool got = false;

      if (ops->result_read != NULL)
         got = ops->result_read(ctx, r->last_user_seq, &rr);
      iep2_session_feedback(&r->iep2, r->last_submitted_seq, got ? &rr : NULL);
   }

   /* 4. 会话自有的输出与缓冲。取不到时还没备作业，不消耗作业序号。 */
   memset(&out, 0, sizeof out);
   if (!ops->outputs(ctx, &out)) {
      vcore_iep2_runner_cancel(r);
      info->stage = VCORE_IEP2_STAGE_OUTPUTS;
      return VCORE_IEP2_BOB;
   }
   if (out.dst_stride != 0u)
      r->iep2.dst_stride = out.dst_stride;

   /* 5. 备作业、建写表并核对。 */
   memset(&job, 0, sizeof job);
   info->seq = iep2_session_prepare(&r->iep2, &job);
   job.field_order = f->field_order;
   job.cur_y = f->cur_y;
   job.cur_uv = f->cur_uv;
   job.nxt_y = f->nxt_y;
   job.nxt_uv = f->nxt_uv;
   job.pre_y = f->pre_y;
   job.pre_uv = f->pre_uv;
   job.top_y = out.top_y;
   job.top_c = out.top_c;
   job.bot_y = out.bot_y;
   job.bot_c = out.bot_c;
   job.md = out.md;
   job.mv = out.mv;
   job.roi = out.roi;

   info->build = iep2_build(&job, entries, IEP2_WTAB_ENTRIES, &info->count);
   if (info->build != IEP2_BUILD_OK || info->count != IEP2_WTAB_ENTRIES) {
      vcore_iep2_runner_cancel(r);
      info->stage = VCORE_IEP2_STAGE_BUILD;
      return VCORE_IEP2_BOB;
   }

   /* 6. 用户序号与提交私有数据。 */
   info->user_seq = ops->next_user_seq(ctx);
   iep2_fill_priv(&priv, info->count, info->user_seq);
   memcpy(priv.Table.Entry, entries, (size_t)info->count * sizeof entries[0]);

   /* 7. 提交。作业一旦交给内核就记账（不论之后的等待成不成）：下一个作业要按
    * 它的用户序号取结果，拆会话也要等它。 */
   submitted = false;
   res = ops->submit(ctx, &priv, info->user_seq, &submitted);
   if (submitted) {
      r->last_submitted_seq = info->seq;
      r->last_user_seq = info->user_seq;
   }

   if (res == VCORE_IEP2_DONE)
      return VCORE_IEP2_DONE;
   info->stage = VCORE_IEP2_STAGE_SUBMIT;
   if (res == VCORE_IEP2_LOST)
      return VCORE_IEP2_LOST;
   vcore_iep2_runner_cancel(r);
   return VCORE_IEP2_BOB;
}
