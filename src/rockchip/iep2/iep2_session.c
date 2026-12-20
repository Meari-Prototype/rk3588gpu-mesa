/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * IEP2 会话的实现：结果判定、直方图拆分、全局运动的真运动矢量表、作业序号与复用
 * 判定。
 *
 * 全局运动的算法按 MPP 的 iep2_update_gmv 原样采用（Apache-2.0）：MPP 的 OSD 分析
 * 编译期关闭，mv_ls 为空，因此候选项只看计数门限，不看"邻近已选矢量"的那一项
 * [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2_gmv.c:69-126]。
 */

#include <string.h>

#include "iep2_session.h"

/* 零运动在直方图里的下标：bin 下标 0～55 对应运动矢量 −28～+27，下标 28 是零运动。
 * 这一格每作业清零，因为画面不动时它的计数总是最大，留着会让表永远是全 0
 * [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2_gmv.c:88]。 */
#define IEP2_BIN_ZERO_MV 28u

/* 候选的门限系数：mp 每块的平均计数乘 6。块数按 (行 × 列) / 128 算，是整数运算
 * [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2_gmv.c:79]。
 * [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2_gmv.c:108] */
#define IEP2_GMV_FACTOR 6u

bool
iep2_result_ok (const struct iep2_result *r)
{
   if (r == NULL)
      return false;
   if ((r->int_sts & IEP2_INT_FRM_DONE) == 0u)
      return false;
   if ((r->int_sts & (IEP2_INT_BUS_ERROR | IEP2_INT_TIMEOUT)) != 0u)
      return false;
   return true;
}

void
iep2_hist_bins (const uint32_t words[IEP2_HIST_WORDS],
                uint32_t bins[IEP2_HIST_BINS])
{
   uint32_t i;

   for (i = 0u; i < IEP2_HIST_WORDS; i++) {
      bins[2u * i] = words[i] & 0xFFFFu;
      bins[2u * i + 1u] = words[i] >> 16;
   }
}

void
iep2_update_gmv (const uint32_t bins[IEP2_HIST_BINS], uint32_t tile_rows,
                 uint32_t tile_cols,
                 int8_t list[IEP2_MV_TRU_COUNT],
                 uint8_t vld[IEP2_MV_TRU_COUNT])
{
   uint32_t count[IEP2_HIST_BINS];
   uint32_t sorted[IEP2_HIST_BINS];
   uint32_t map[IEP2_HIST_BINS];
   uint32_t thr;
   uint32_t i;
   uint32_t m;
   uint32_t n;

   /* count 按下标存计数（查门槛用），sorted 是排序用的副本，map 跟着 sorted 换位。
    * 两者分开是因为排序会打乱计数与下标的对应：门槛那一关要按 map 回查该下标的计数。 */
   memcpy(count, bins, sizeof(count));
   count[IEP2_BIN_ZERO_MV] = 0u;
   memcpy(sorted, count, sizeof(sorted));

   /* 选择排序，只在严格大于时换：相等的 bin 保持下标小的在前，前 8 个的次序因此与
    * MPP 一致。下标表与计数一起交换。 */
   for (i = 0u; i < IEP2_HIST_BINS; i++)
      map[i] = i;
   for (m = 0u; m < IEP2_HIST_BINS; m++) {
      uint32_t max = m;
      uint32_t value;
      uint32_t index;

      for (n = m + 1u; n < IEP2_HIST_BINS; n++) {
         if (sorted[n] > sorted[max])
            max = n;
      }
      value = sorted[m];
      index = map[m];
      sorted[m] = sorted[max];
      map[m] = map[max];
      sorted[max] = value;
      map[max] = index;
   }

   thr = IEP2_GMV_FACTOR * ((tile_rows * tile_cols) >> 7);

   memset(list, 0, sizeof(int8_t) * IEP2_MV_TRU_COUNT);
   memset(vld, 0, sizeof(uint8_t) * IEP2_MV_TRU_COUNT);
   for (i = 0u; i < IEP2_MV_TRU_COUNT; i++) {
      if (count[map[i]] > thr) {
         list[i] = (int8_t)((int32_t)map[i] - (int32_t)IEP2_BIN_ZERO_MV);
         vld[i] = 1u;
         continue;
      }
      /* 第一个不达门限的项之后都放弃；第 0 项就不达门限时写 0 并置有效，表示整幅
       * 画面没有显著运动。 */
      if (i == 0u) {
         list[0] = 0;
         vld[0] = 1u;
      }
      break;
   }
}

void
iep2_session_init (struct iep2_session *s, uint32_t width, uint32_t height,
                   uint32_t src_stride, uint32_t dst_stride)
{
   memset(s, 0, sizeof(*s));
   s->width = width;
   s->height = height;
   s->src_stride = src_stride;
   s->dst_stride = dst_stride;
   s->next_seq = 1u;
}

bool
iep2_session_matches (const struct iep2_session *s, uint32_t width,
                      uint32_t height, uint32_t src_stride)
{
   if (s == NULL)
      return false;
   return s->width == width && s->height == height &&
          s->src_stride == src_stride;
}

enum iep2_step
iep2_session_step (struct iep2_session *s, uint32_t cur_y, uint32_t nxt_y,
                   uint32_t pre_y, uint32_t field_order,
                   uint32_t output_index, uint32_t *use_dst)
{
   uint32_t index;
   bool reuse;
   enum iep2_step step;

   if (s == NULL || use_dst == NULL)
      return IEP2_STEP_RUN;

   /* 判定层只给 0、1 两个输出帧号。更大的值按 0 号输出且不复用：宁可多提交一次
    * 作业，也不读错一帧。 */
   index = output_index <= 1u ? output_index : 0u;

   reuse = s->last_run && s->last_output_index == 0u && index == 1u &&
           s->last_cur_y == cur_y && s->last_nxt_y == nxt_y &&
           s->last_pre_y == pre_y && s->last_field_order == field_order;
   step = reuse ? IEP2_STEP_REUSE : IEP2_STEP_RUN;

   if (field_order == IEP2_FIELD_BFF)
      *use_dst = index ^ 1u;
   else
      *use_dst = index;

   s->last_run = step == IEP2_STEP_RUN;
   s->last_output_index = index;
   s->last_cur_y = cur_y;
   s->last_nxt_y = nxt_y;
   s->last_pre_y = pre_y;
   s->last_field_order = field_order;
   if (step == IEP2_STEP_REUSE)
      s->reuse++;
   return step;
}

uint64_t
iep2_session_prepare (struct iep2_session *s, struct iep2_job *job)
{
   uint64_t seq;

   if (s == NULL || job == NULL)
      return 0u;

   job->width = s->width;
   job->height = s->height;
   job->src_stride = s->src_stride;
   job->dst_stride = s->dst_stride;
   memcpy(job->mv_list, s->mv_list, sizeof(job->mv_list));
   memcpy(job->mv_vld, s->mv_vld, sizeof(job->mv_vld));

   seq = s->next_seq;
   s->next_seq = seq + 1u;
   s->last_seq = seq;
   s->runs++;
   return seq;
}

void
iep2_session_feedback (struct iep2_session *s, uint64_t seq,
                       const struct iep2_result *r)
{
   uint32_t bins[IEP2_HIST_BINS];
   uint32_t tile_rows;
   uint32_t tile_cols;

   if (s == NULL)
      return;
   /* 只有最近一个作业的结果能改进下一个作业的表；同一个序号用过一次就不再算第二
    * 次，先到的空结果也不推进 fed_seq。 */
   if (seq != s->last_seq || seq <= s->fed_seq)
      return;
   if (r == NULL) {
      s->feedback_late++;
      return;
   }
   if (!iep2_result_ok(r)) {
      s->feedback_bad++;
      return;
   }

   iep2_hist_bins(r->mv_hist, bins);
   tile_rows = (s->height + IEP2_TILE_H - 1u) / IEP2_TILE_H;
   tile_cols = (s->width + IEP2_TILE_W - 1u) / IEP2_TILE_W;
   iep2_update_gmv(bins, tile_rows, tile_cols, s->mv_list, s->mv_vld);

   s->fed_seq = seq;
   s->feedback_used++;
}
