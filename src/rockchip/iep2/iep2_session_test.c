/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * IEP2 会话（iep2_session.c）的主机单测。
 *
 * 核对七组：
 *   - 全局运动的四个反馈用例：四组直方图字经会话算出真运动矢量表，逐项等于参考
 *     脚本的四组 list 与 vld。
 *   - 直方图拆分：一个字拆成低、高两个 bin。
 *   - 结果判定：五个中断状态取值。
 *   - 复用判定：常速顶场优先、底场优先、四种不复用的情形、第三次同样调用。
 *   - 作业序号与反馈：序号从 1 起，只有最近一个作业的反馈生效，取不到与不可用各
 *     计数一次。
 *   - 第一个作业的表全 0。
 *   - 会话与会话匹配：尺寸或源行距变了时不匹配，prepare 把尺寸、行距与表填进作业。
 * 文档：VID-D11V-RGA
 */

#include <stdio.h>
#include <string.h>

#include "iep2_session.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 直方图里一个非零的字：下标与取值。其余字为 0。 */
struct word_pair {
   uint32_t index;
   uint32_t value;
};

/* 按给定的非零字建一份可用的读回结果，中断状态只置帧完成位。 */
static void
make_result (struct iep2_result *r, const struct word_pair *words, uint32_t count)
{
   uint32_t i;

   memset(r, 0, sizeof(*r));
   r->int_sts = IEP2_INT_FRM_DONE;
   for (i = 0u; i < count; i++)
      r->mv_hist[words[i].index] = words[i].value;
}

/* 一个反馈用例：建会话、prepare、输入结果，再逐项核对表与有效位。 */
static void
check_gmv (uint32_t width, uint32_t height, const struct word_pair *words,
           uint32_t count, const int8_t *want_list, const uint8_t *want_vld,
           const char *name)
{
   struct iep2_session s;
   struct iep2_job job;
   struct iep2_result r;
   uint64_t seq;
   uint32_t i;

   iep2_session_init(&s, width, height, width, width);
   memset(&job, 0, sizeof(job));
   seq = iep2_session_prepare(&s, &job);
   CHECK(seq == 1u, "%s: first sequence is %llu", name,
         (unsigned long long)seq);

   make_result(&r, words, count);
   iep2_session_feedback(&s, seq, &r);
   CHECK(s.feedback_used == 1u, "%s: %u feedbacks used", name,
         (unsigned)s.feedback_used);
   for (i = 0u; i < IEP2_MV_TRU_COUNT; i++) {
      CHECK(s.mv_list[i] == want_list[i], "%s list[%u]: %d, want %d", name, i,
            (int)s.mv_list[i], (int)want_list[i]);
      CHECK(s.mv_vld[i] == want_vld[i], "%s vld[%u]: %u, want %u", name, i,
            (unsigned)s.mv_vld[i], (unsigned)want_vld[i]);
   }
}

/* 直方图全 0。 */
static void
test_gmv_all_zero (void)
{
   static const int8_t want_list[IEP2_MV_TRU_COUNT] = { 0, 0, 0, 0, 0, 0, 0, 0 };
   static const uint8_t want_vld[IEP2_MV_TRU_COUNT] = { 1, 0, 0, 0, 0, 0, 0, 0 };

   check_gmv(720u, 480u, NULL, 0u, want_list, want_vld, "3a all-zero");
}

/* 720 × 480 的五个非零字，前三项达门限。 */
static void
test_gmv_mixed (void)
{
   static const struct word_pair words[] = {
      { 11u, 0x00FD0000u },
      { 13u, 0x00000190u },
      { 14u, 0x00FC1388u },
      { 15u, 0x03840000u },
      { 17u, 0x001E0000u },
   };
   static const int8_t want_list[IEP2_MV_TRU_COUNT] = { 3, -2, -5, 0, 0, 0, 0, 0 };
   static const uint8_t want_vld[IEP2_MV_TRU_COUNT] = { 1, 1, 1, 0, 0, 0, 0, 0 };

   check_gmv(720u, 480u, words, 5u, want_list, want_vld, "3b mixed");
}

/* 1920 × 1080 的九个字，相等项与超过 8 项的次序。 */
static void
test_gmv_ties (void)
{
   static const struct word_pair words[] = {
      { 0u, 0x000007D0u },
      { 9u, 0x05EE0000u },
      { 12u, 0x09C40000u },
      { 13u, 0x06400000u },
      { 15u, 0x00000BB8u },
      { 16u, 0x09600640u },
      { 17u, 0x000008FCu },
      { 19u, 0x000005EFu },
      { 27u, 0x07D00000u },
   };
   static const int8_t want_list[IEP2_MV_TRU_COUNT] = { 2, -3, 5, 6, -28, 27, -1, 4 };
   static const uint8_t want_vld[IEP2_MV_TRU_COUNT] = { 1, 1, 1, 1, 1, 1, 1, 1 };

   check_gmv(1920u, 1080u, words, 9u, want_list, want_vld, "3c ties");
}

/* 只有零运动那一格，计数等于门限时不算达门限。 */
static void
test_gmv_zero_only (void)
{
   static const struct word_pair words[] = {
      { 14u, 0x00FC7530u },
   };
   static const int8_t want_list[IEP2_MV_TRU_COUNT] = { 0, 0, 0, 0, 0, 0, 0, 0 };
   static const uint8_t want_vld[IEP2_MV_TRU_COUNT] = { 1, 0, 0, 0, 0, 0, 0, 0 };

   check_gmv(720u, 480u, words, 1u, want_list, want_vld, "3d zero only");
}

/* 28 个字拆成 56 个 bin：第 14 个字拆出第 28、29 个 bin。 */
static void
test_hist_bins (void)
{
   uint32_t words[IEP2_HIST_WORDS];
   uint32_t bins[IEP2_HIST_BINS];
   uint32_t i;

   memset(words, 0, sizeof(words));
   memset(bins, 0xA5, sizeof(bins));
   words[14] = 0x00FC1388u;
   iep2_hist_bins(words, bins);
   CHECK(bins[28] == 0x1388u, "bins[28] = 0x%08X, want 0x1388",
         (unsigned)bins[28]);
   CHECK(bins[29] == 0x00FCu, "bins[29] = 0x%08X, want 0x00FC",
         (unsigned)bins[29]);
   for (i = 0u; i < IEP2_HIST_BINS; i++) {
      if (i == 28u || i == 29u)
         continue;
      CHECK(bins[i] == 0u, "bins[%u] = 0x%08X, want 0", i, (unsigned)bins[i]);
   }
}

/* 结果判定：帧完成位要有，总线错与超时位不能有，OSD 区超限位不影响。 */
static void
test_result_ok (void)
{
   struct iep2_result r;

   memset(&r, 0, sizeof(r));
   r.int_sts = IEP2_INT_FRM_DONE;
   CHECK(iep2_result_ok(&r), "int_sts 0x1 is usable");

   r.int_sts = IEP2_INT_FRM_DONE | IEP2_INT_BUS_ERROR;
   CHECK(!iep2_result_ok(&r), "int_sts 0x11 is not usable");

   r.int_sts = IEP2_INT_FRM_DONE | IEP2_INT_TIMEOUT;
   CHECK(!iep2_result_ok(&r), "int_sts 0x21 is not usable");

   r.int_sts = 0u;
   CHECK(!iep2_result_ok(&r), "int_sts 0 is not usable");

   r.int_sts = IEP2_INT_FRM_DONE | IEP2_INT_OSD_MAX;
   CHECK(iep2_result_ok(&r), "int_sts 0x3 is usable");

   CHECK(!iep2_result_ok(NULL), "a null result is not usable");
}

/* 三帧亮度地址：当前帧、下一帧、上一帧。下一帧另一个地址用来构造"内容换了"的
 * 情形。 */
#define CUR_Y 0x01000000u
#define NXT_Y 0x01100000u
#define NXT_Y2 0x01300000u
#define PRE_Y 0x01200000u

/* 常速顶场优先：同一三帧依次调输出帧号 0、1，再换下一帧地址调 0、1。 */
static void
test_reuse_tff (void)
{
   struct iep2_session s;
   struct iep2_job job;
   uint32_t dst = 99u;
   enum iep2_step step;

   iep2_session_init(&s, 720u, 480u, 768u, 720u);

   step = iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 0u, &dst);
   CHECK(step == IEP2_STEP_RUN && dst == 0u, "TFF 0: step %d, dst %u", (int)step,
         (unsigned)dst);
   CHECK(iep2_session_prepare(&s, &job) == 1u, "TFF: first sequence");

   step = iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 1u, &dst);
   CHECK(step == IEP2_STEP_REUSE && dst == 1u, "TFF 1: step %d, dst %u",
         (int)step, (unsigned)dst);

   step = iep2_session_step(&s, CUR_Y, NXT_Y2, PRE_Y, IEP2_FIELD_TFF, 0u, &dst);
   CHECK(step == IEP2_STEP_RUN && dst == 0u, "TFF 0 new frame: step %d, dst %u",
         (int)step, (unsigned)dst);
   CHECK(iep2_session_prepare(&s, &job) == 2u, "TFF: second sequence");

   step = iep2_session_step(&s, CUR_Y, NXT_Y2, PRE_Y, IEP2_FIELD_TFF, 1u, &dst);
   CHECK(step == IEP2_STEP_REUSE && dst == 1u, "TFF 1 new frame: step %d, dst %u",
         (int)step, (unsigned)dst);

   CHECK(s.runs == 2u && s.reuse == 2u, "TFF: runs %u reuse %u", (unsigned)s.runs,
         (unsigned)s.reuse);
}

/* 底场优先：输出帧号 0 取底场帧、1 取顶场帧。 */
static void
test_reuse_bff (void)
{
   struct iep2_session s;
   uint32_t dst = 99u;
   enum iep2_step step;

   iep2_session_init(&s, 720u, 480u, 768u, 720u);

   step = iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_BFF, 0u, &dst);
   CHECK(step == IEP2_STEP_RUN && dst == 1u, "BFF 0: step %d, dst %u", (int)step,
         (unsigned)dst);

   step = iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_BFF, 1u, &dst);
   CHECK(step == IEP2_STEP_REUSE && dst == 0u, "BFF 1: step %d, dst %u",
         (int)step, (unsigned)dst);
}

/* 四种不复用的情形：输出帧号 1 先来、两个 0、0 之后的 1 换了下一帧地址、0 之后的
 * 1 换了场序。 */
static void
test_reuse_denied (void)
{
   struct iep2_session s;
   uint32_t dst = 99u;

   /* 输出帧号 1 先来：上一次不是"运行"，没有可复用的输出。 */
   iep2_session_init(&s, 720u, 480u, 768u, 720u);
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 1u, &dst) ==
         IEP2_STEP_RUN, "1 first: run");
   CHECK(s.reuse == 0u, "1 first: reuse %u", (unsigned)s.reuse);

   /* 0 之后再来 0：只认 0 之后的 1。 */
   iep2_session_init(&s, 720u, 480u, 768u, 720u);
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 0u, &dst) ==
         IEP2_STEP_RUN, "0 then 0: first run");
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 0u, &dst) ==
         IEP2_STEP_RUN, "0 then 0: second run");
   CHECK(s.reuse == 0u, "0 then 0: reuse %u", (unsigned)s.reuse);

   /* 0 之后的 1 换了下一帧地址：三帧不是同一组输入。 */
   iep2_session_init(&s, 720u, 480u, 768u, 720u);
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 0u, &dst) ==
         IEP2_STEP_RUN, "new frame: first run");
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y2, PRE_Y, IEP2_FIELD_TFF, 1u, &dst) ==
         IEP2_STEP_RUN, "new frame: second run");
   CHECK(s.reuse == 0u, "new frame: reuse %u", (unsigned)s.reuse);

   /* 0 之后的 1 换了场序：上一次作业的输出对不上本次的取场次序。 */
   iep2_session_init(&s, 720u, 480u, 768u, 720u);
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 0u, &dst) ==
         IEP2_STEP_RUN, "new field: first run");
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_BFF, 1u, &dst) ==
         IEP2_STEP_RUN, "new field: second run");
   CHECK(s.reuse == 0u, "new field: reuse %u", (unsigned)s.reuse);
}

/* 第三次同样调用：0、1、1 回 RUN、REUSE、RUN——复用状态每次调用都改写。 */
static void
test_reuse_third (void)
{
   struct iep2_session s;
   uint32_t dst = 99u;

   iep2_session_init(&s, 720u, 480u, 768u, 720u);
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 0u, &dst) ==
         IEP2_STEP_RUN, "third: first run");
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 1u, &dst) ==
         IEP2_STEP_REUSE, "third: reuse");
   CHECK(iep2_session_step(&s, CUR_Y, NXT_Y, PRE_Y, IEP2_FIELD_TFF, 1u, &dst) ==
         IEP2_STEP_RUN, "third: third run");
}

/* 序号与反馈：只有最近一个作业的结果生效，取不到与不可用各计数一次。 */
static void
test_sequence_feedback (void)
{
   struct iep2_session s;
   struct iep2_job job;
   struct iep2_result r;
   static const struct word_pair words[] = {
      { 11u, 0x00FD0000u },
      { 13u, 0x00000190u },
      { 14u, 0x00FC1388u },
      { 15u, 0x03840000u },
      { 17u, 0x001E0000u },
   };
   uint32_t i;
   uint64_t seq1;
   uint64_t seq2;

   iep2_session_init(&s, 720u, 480u, 768u, 720u);
   memset(&job, 0, sizeof(job));
   seq1 = iep2_session_prepare(&s, &job);
   seq2 = iep2_session_prepare(&s, &job);
   CHECK(seq1 == 1u && seq2 == 2u, "sequences %llu, %llu",
         (unsigned long long)seq1, (unsigned long long)seq2);
   CHECK(s.last_seq == 2u, "last sequence %llu", (unsigned long long)s.last_seq);

   /* 序号 1 已被序号 2 顶替：它的结果不再改表。 */
   make_result(&r, words, 5u);
   iep2_session_feedback(&s, seq1, &r);
   CHECK(s.feedback_used == 0u, "old feedback used: %u", (unsigned)s.feedback_used);

   /* 序号 2 的结果取不到：计 late，沿用上一份表。 */
   iep2_session_feedback(&s, seq2, NULL);
   CHECK(s.feedback_late == 1u, "late %u", (unsigned)s.feedback_late);

   /* 序号 2 的结果有总线错：计 bad，改用上一份表。 */
   make_result(&r, words, 5u);
   r.int_sts = IEP2_INT_FRM_DONE | IEP2_INT_BUS_ERROR;
   iep2_session_feedback(&s, seq2, &r);
   CHECK(s.feedback_bad == 1u, "bad %u", (unsigned)s.feedback_bad);

   CHECK(s.feedback_used == 0u && s.fed_seq == 0u,
         "used %u fed_seq %llu", (unsigned)s.feedback_used,
         (unsigned long long)s.fed_seq);
   for (i = 0u; i < IEP2_MV_TRU_COUNT; i++) {
      CHECK(s.mv_list[i] == 0 && s.mv_vld[i] == 0u,
            "table[%u] = (%d, %u), want (0, 0)", i, (int)s.mv_list[i],
            (unsigned)s.mv_vld[i]);
   }
}

/* 第一个作业的表全 0，prepare 把尺寸、行距与表填进作业。 */
static void
test_first_job (void)
{
   struct iep2_session s;
   struct iep2_job job;
   uint32_t i;

   iep2_session_init(&s, 720u, 480u, 768u, 720u);
   memset(&job, 0xFF, sizeof(job));
   CHECK(iep2_session_prepare(&s, &job) == 1u, "first job sequence");
   CHECK(job.width == 720u && job.height == 480u, "job size %ux%u",
         (unsigned)job.width, (unsigned)job.height);
   CHECK(job.src_stride == 768u && job.dst_stride == 720u,
         "job strides %u, %u", (unsigned)job.src_stride, (unsigned)job.dst_stride);
   for (i = 0u; i < IEP2_MV_TRU_COUNT; i++) {
      CHECK(job.mv_list[i] == 0 && job.mv_vld[i] == 0u,
            "job table[%u] = (%d, %u), want (0, 0)", i, (int)job.mv_list[i],
            (unsigned)job.mv_vld[i]);
   }
}

/* 会话匹配：尺寸或源行距变了时不匹配。 */
static void
test_matches (void)
{
   struct iep2_session s;

   iep2_session_init(&s, 720u, 480u, 768u, 720u);
   CHECK(iep2_session_matches(&s, 720u, 480u, 768u), "same size matches");
   CHECK(!iep2_session_matches(&s, 1920u, 480u, 768u), "width change");
   CHECK(!iep2_session_matches(&s, 720u, 1080u, 768u), "height change");
   CHECK(!iep2_session_matches(&s, 720u, 480u, 736u), "stride change");
   CHECK(!iep2_session_matches(NULL, 720u, 480u, 768u), "null session");
}

int
main (void)
{
   test_gmv_all_zero();
   test_gmv_mixed();
   test_gmv_ties();
   test_gmv_zero_only();
   test_hist_bins();
   test_result_ok();
   test_reuse_tff();
   test_reuse_bff();
   test_reuse_denied();
   test_reuse_third();
   test_sequence_feedback();
   test_first_job();
   test_matches();

   if (failures != 0) {
      printf("rkiep2_session: %d check(s) failed\n", failures);
      return 1;
   }
   printf("rkiep2_session: all checks passed\n");
   return 0;
}
