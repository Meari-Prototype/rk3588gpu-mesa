/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_iep2_runner_test.c -- vcore_iep2_runner.h/.c 的主机单测（C 编译，证明
 * C 与 C++ 都能用这份头）。
 *
 * 回调表是一张记账的替身：记每个回调的调用次数与入参；outputs 回共用向量里的
 * 地址（用例可以改）；submit 拷下私有数据，按用例设定的 submitted 与返回值返回；
 * next_user_seq 从 1 递增；result_read 回用例设定的结果。
 *
 * 用例：
 *   1. 共用向量：720×480 顶场优先一次作业，私有数据的 60 条与向量逐条相同；
 *   2. 复用：同样的地址、输出帧号 1 回 REUSE，四个回调都不调；
 *   3. 底场优先：输出帧号 0 取底场帧；
 *   4. 反馈：按上一个作业的用户序号取结果，新写表的 0x128/0x12C 等于向量的期望；
 *   5. 复用排在核对之前；
 *   6. 核对失败：作废复用状态，之后同样地址、帧号 1 走运行；
 *   7. 输出失败：不消耗作业序号、不分配用户序号；
 *   8. 写表失败：md 为 0 → addr，不分配用户序号，复用状态已作废；
 *   9. 提交回 BOB：submitted 为真时已记账、为假时不记，两种都作废；
 *  10. 提交回 LOST：不作废；
 *  11. init 之后两个 last_* 为 0，下一次不取结果；
 *  12. result_read 为 NULL：feedback_late 加 1；
 *  13. matches：尺寸或源行距不同回假；另核入参为空。
 *
 * 真实输入：vcore_iep2_vectors.h（720×480 顶场优先的 60 条写表取自 D3D12 单测的
 * 原表，直方图取自 D3D11 与 D3D12 单测的同一组字）。
 *
 * 构建：src/rockchip/vcore/meson.build 的 rkvcore_iep2_runner（仅 x64 host）。
 * 文档：VID-D11V-RGA
 */

#include <stdio.h>
#include <string.h>

#include "vcore_iep2_runner.h"
#include "vcore_iep2_vectors.h"

_Static_assert(VCORE_IEP2_VEC_HIST_WORDS == IEP2_HIST_WORDS,
               "vector histogram must be IEP2_HIST_WORDS words");
_Static_assert(VCORE_IEP2_VEC_WTAB_COUNT == IEP2_WTAB_ENTRIES,
               "vector table must be IEP2_WTAB_ENTRIES entries");
_Static_assert(sizeof(vcore_iep2_vec_wtab_720x480_tff) /
                  sizeof(vcore_iep2_vec_wtab_720x480_tff[0]) ==
                  IEP2_WTAB_ENTRIES,
               "vector table length");

static int g_pass;
static int g_fail;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (cond) {                                                              \
         g_pass++;                                                             \
      } else {                                                                 \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         g_fail++;                                                             \
      }                                                                        \
   } while (0)

/* ---- 记账的回调表 ---- */

struct fake {
   /* outputs */
   unsigned outputs_calls;
   bool outputs_ret;
   struct vcore_iep2_outputs outputs;

   /* result_read */
   unsigned result_calls;
   uint64_t result_seq;
   bool result_ret;
   struct iep2_result result;

   /* next_user_seq */
   unsigned seq_calls;
   uint64_t next_seq;

   /* submit */
   unsigned submit_calls;
   uint64_t submit_user_seq;
   bool submit_submitted;
   enum vcore_iep2_result submit_ret;
   RKG_VID_SUB_ENC_PRIV priv;
};

static struct fake g_f;

static bool
fake_outputs(void *ctx, struct vcore_iep2_outputs *out)
{
   struct fake *f = (struct fake *)ctx;

   f->outputs_calls++;
   if (!f->outputs_ret)
      return false;
   *out = f->outputs;
   return true;
}

static bool
fake_result_read(void *ctx, uint64_t user_seq, struct iep2_result *out)
{
   struct fake *f = (struct fake *)ctx;

   f->result_calls++;
   f->result_seq = user_seq;
   if (!f->result_ret)
      return false;
   *out = f->result;
   return true;
}

static uint64_t
fake_next_user_seq(void *ctx)
{
   struct fake *f = (struct fake *)ctx;

   f->seq_calls++;
   return f->next_seq++;
}

static enum vcore_iep2_result
fake_submit(void *ctx, const RKG_VID_SUB_ENC_PRIV *priv, uint64_t user_seq,
            bool *out_submitted)
{
   struct fake *f = (struct fake *)ctx;

   f->submit_calls++;
   f->submit_user_seq = user_seq;
   f->priv = *priv;
   *out_submitted = f->submit_submitted;
   return f->submit_ret;
}

static const struct vcore_iep2_runner_ops g_ops = {
   fake_outputs,
   fake_result_read,
   fake_next_user_seq,
   fake_submit,
};

static void
fake_reset(void)
{
   memset(&g_f, 0, sizeof g_f);
   g_f.outputs_ret = true;
   g_f.outputs.top_y = VCORE_IEP2_VEC_TOP_Y;
   g_f.outputs.top_c = VCORE_IEP2_VEC_TOP_C;
   g_f.outputs.bot_y = VCORE_IEP2_VEC_BOT_Y;
   g_f.outputs.bot_c = VCORE_IEP2_VEC_BOT_C;
   g_f.outputs.md = VCORE_IEP2_VEC_MD;
   g_f.outputs.mv = VCORE_IEP2_VEC_MV;
   g_f.outputs.roi = VCORE_IEP2_VEC_ROI;
   g_f.outputs.dst_stride = 0u;
   g_f.next_seq = 1u;
   g_f.submit_submitted = true;
   g_f.submit_ret = VCORE_IEP2_DONE;
}

/* 共用向量的三帧；shift 不为 0 时三帧的亮度与色度地址整体平移（换一组输入）。 */
static struct vcore_iep2_frames
vec_frames(uint32_t output_index, uint32_t shift)
{
   struct vcore_iep2_frames f;

   memset(&f, 0, sizeof f);
   f.cur_y = VCORE_IEP2_VEC_CUR_Y + shift;
   f.cur_uv = VCORE_IEP2_VEC_CUR_UV + shift;
   f.nxt_y = VCORE_IEP2_VEC_NXT_Y + shift;
   f.nxt_uv = VCORE_IEP2_VEC_NXT_UV + shift;
   f.pre_y = VCORE_IEP2_VEC_PRE_Y + shift;
   f.pre_uv = VCORE_IEP2_VEC_PRE_UV + shift;
   f.field_order = VCORE_IEP2_VEC_FIELD_ORDER;
   f.output_index = output_index;
   f.inputs_ok = true;
   return f;
}

static void
vec_init(struct vcore_iep2_runner *r)
{
   vcore_iep2_runner_init(r, VCORE_IEP2_VEC_WIDTH, VCORE_IEP2_VEC_HEIGHT,
                          VCORE_IEP2_VEC_SRC_STRIDE, VCORE_IEP2_VEC_DST_STRIDE);
}

static uint32_t
priv_reg(const RKG_VID_SUB_ENC_PRIV *p, uint32_t reg)
{
   for (uint32_t i = 0; i < p->Table.Count && i < IEP2_WTAB_ENTRIES; i++) {
      if (p->Table.Entry[i].Reg == reg)
         return p->Table.Entry[i].Value;
   }
   return 0xDEADBEEFu;
}

static bool
reuse_cancelled(const struct vcore_iep2_runner *r)
{
   return r->iep2.last_run && r->iep2.last_output_index == 1u &&
          r->iep2.last_cur_y == 0u && r->iep2.last_nxt_y == 0u &&
          r->iep2.last_pre_y == 0u && r->iep2.last_field_order == 0u;
}

/* ---- 用例 ---- */

/* 1. 共用向量：一次作业的写表与私有数据。 */
static void
test_vector(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f = vec_frames(0u, 0u);

   fake_reset();
   vec_init(&r);
   CHECK(r.last_submitted_seq == 0u && r.last_user_seq == 0u, "init clears last_*");

   CHECK(vcore_iep2_runner_run(&r, &f, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "vector run should be DONE");
   CHECK(info.stage == VCORE_IEP2_STAGE_NONE, "stage %u", (unsigned)info.stage);
   CHECK(info.use_dst == 0u, "use_dst %u", (unsigned)info.use_dst);
   CHECK(info.build == IEP2_BUILD_OK && info.count == IEP2_WTAB_ENTRIES,
         "build %u count %u", (unsigned)info.build, (unsigned)info.count);
   CHECK(info.seq == 1u && info.user_seq == 1u, "seq %llu user %llu",
         (unsigned long long)info.seq, (unsigned long long)info.user_seq);
   CHECK(g_f.outputs_calls == 1u && g_f.seq_calls == 1u && g_f.submit_calls == 1u,
         "callbacks %u %u %u", g_f.outputs_calls, g_f.seq_calls, g_f.submit_calls);
   CHECK(g_f.result_calls == 0u, "first job reads no result");
   CHECK(g_f.submit_user_seq == 1u, "submit user_seq");

   CHECK(g_f.priv.UserSeq == 1u, "UserSeq %llu", (unsigned long long)g_f.priv.UserSeq);
   CHECK(g_f.priv.Table.Magic == RKG_VID_SUB_PRIV_MAGIC, "magic");
   CHECK(g_f.priv.Table.Version == RKG_VID_SUB_PRIV_VERSION, "version");
   CHECK(g_f.priv.Table.Unit == RKG_VID_SUB_UNIT_IEP2, "unit %u",
         (unsigned)g_f.priv.Table.Unit);
   CHECK(g_f.priv.Table.Format == RKG_VID_SUB_FMT_IEP2, "format 0x%x",
         (unsigned)g_f.priv.Table.Format);
   CHECK(g_f.priv.Table.Count == IEP2_WTAB_ENTRIES, "count %u",
         (unsigned)g_f.priv.Table.Count);
   for (uint32_t i = 0; i < IEP2_WTAB_ENTRIES; i++) {
      CHECK(g_f.priv.Table.Entry[i].Reg == vcore_iep2_vec_wtab_720x480_tff[i].reg &&
               g_f.priv.Table.Entry[i].Value ==
                  vcore_iep2_vec_wtab_720x480_tff[i].val,
            "entry %u: 0x%03X=0x%08X, want 0x%03X=0x%08X", i,
            (unsigned)g_f.priv.Table.Entry[i].Reg,
            (unsigned)g_f.priv.Table.Entry[i].Value,
            (unsigned)vcore_iep2_vec_wtab_720x480_tff[i].reg,
            (unsigned)vcore_iep2_vec_wtab_720x480_tff[i].val);
   }
   CHECK(r.last_submitted_seq == 1u && r.last_user_seq == 1u,
         "last_* %llu %llu", (unsigned long long)r.last_submitted_seq,
         (unsigned long long)r.last_user_seq);
   CHECK(r.iep2.runs == 1u, "runs %u", r.iep2.runs);
}

/* 2. 复用：第二场不提交、不调任何回调。 */
static void
test_reuse(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);
   struct vcore_iep2_frames f1 = vec_frames(1u, 0u);

   fake_reset();
   vec_init(&r);
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "first field DONE");
   CHECK(vcore_iep2_runner_run(&r, &f1, &g_ops, &g_f, &info) == VCORE_IEP2_REUSE,
         "second field REUSE");
   CHECK(info.use_dst == 1u, "use_dst %u", (unsigned)info.use_dst);
   CHECK(info.stage == VCORE_IEP2_STAGE_NONE && info.seq == 0u && info.user_seq == 0u,
         "reuse info clear");
   CHECK(g_f.outputs_calls == 1u && g_f.result_calls == 0u && g_f.seq_calls == 1u &&
            g_f.submit_calls == 1u,
         "reuse must not call back: %u %u %u %u", g_f.outputs_calls,
         g_f.result_calls, g_f.seq_calls, g_f.submit_calls);
   CHECK(r.iep2.reuse == 1u && r.iep2.runs == 1u, "reuse %u runs %u", r.iep2.reuse,
         r.iep2.runs);
}

/* 3. 底场优先：输出帧号 0 取底场帧。 */
static void
test_bff(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f = vec_frames(0u, 0u);

   fake_reset();
   vec_init(&r);
   f.field_order = IEP2_FIELD_BFF;
   CHECK(vcore_iep2_runner_run(&r, &f, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "bff DONE");
   CHECK(info.use_dst == 1u, "bff use_dst %u", (unsigned)info.use_dst);
   f.output_index = 1u;
   CHECK(vcore_iep2_runner_run(&r, &f, &g_ops, &g_f, &info) == VCORE_IEP2_REUSE,
         "bff second field REUSE");
   CHECK(info.use_dst == 0u, "bff second use_dst %u", (unsigned)info.use_dst);
}

/* 4. 反馈：按上一个作业的用户序号取结果，新写表的真运动矢量表等于向量的期望。 */
static void
test_feedback(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);
   struct vcore_iep2_frames f1 = vec_frames(0u, 0x1000u);

   fake_reset();
   g_f.next_seq = 7u;   /* 用户序号与会话序号不同，核对取数用的是用户序号 */
   vec_init(&r);
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "first job DONE");
   CHECK(priv_reg(&g_f.priv, 0x128u) == 0u && priv_reg(&g_f.priv, 0x12Cu) == 0u,
         "first job mv table zero");

   memset(&g_f.result, 0, sizeof g_f.result);
   g_f.result.int_sts = VCORE_IEP2_VEC_HIST_INT_STS;
   memcpy(g_f.result.mv_hist, vcore_iep2_vec_hist, sizeof g_f.result.mv_hist);
   g_f.result_ret = true;

   CHECK(vcore_iep2_runner_run(&r, &f1, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "second job DONE");
   CHECK(g_f.result_calls == 1u && g_f.result_seq == 7u, "result_read seq %llu",
         (unsigned long long)g_f.result_seq);
   CHECK(info.seq == 2u && info.user_seq == 8u, "seq %llu user %llu",
         (unsigned long long)info.seq, (unsigned long long)info.user_seq);
   CHECK(g_f.priv.UserSeq == 8u, "UserSeq");
   CHECK(priv_reg(&g_f.priv, 0x128u) == VCORE_IEP2_VEC_HIST_MV_TRU0,
         "0x128 = 0x%08X", (unsigned)priv_reg(&g_f.priv, 0x128u));
   CHECK(priv_reg(&g_f.priv, 0x12Cu) == VCORE_IEP2_VEC_HIST_MV_TRU1,
         "0x12C = 0x%08X", (unsigned)priv_reg(&g_f.priv, 0x12Cu));
   CHECK(r.iep2.feedback_used == 1u && r.iep2.fed_seq == 1u, "feedback used %u fed %llu",
         r.iep2.feedback_used, (unsigned long long)r.iep2.fed_seq);
   CHECK(r.last_submitted_seq == 2u && r.last_user_seq == 8u, "last_*");
}

/* 5. 复用排在核对之前：第二场即使核对不过也复用。 */
static void
test_reuse_before_check(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);
   struct vcore_iep2_frames f1 = vec_frames(1u, 0u);

   fake_reset();
   vec_init(&r);
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "first field DONE");
   f1.inputs_ok = false;
   CHECK(vcore_iep2_runner_run(&r, &f1, &g_ops, &g_f, &info) == VCORE_IEP2_REUSE,
         "reuse ahead of the input check");
   CHECK(info.stage == VCORE_IEP2_STAGE_NONE && info.use_dst == 1u, "reuse info");
}

/* 6. 核对失败：作废复用状态，回调一个都不调。 */
static void
test_input_fail(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);
   struct vcore_iep2_frames f1 = vec_frames(1u, 0u);

   fake_reset();
   vec_init(&r);
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "first DONE");

   /* 同样地址、帧号 0（不满足复用）且核对不过：BOB。 */
   f0.inputs_ok = false;
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_BOB,
         "input fail BOB");
   CHECK(info.stage == VCORE_IEP2_STAGE_INPUT, "stage %u", (unsigned)info.stage);
   CHECK(g_f.outputs_calls == 1u && g_f.seq_calls == 1u && g_f.submit_calls == 1u &&
            g_f.result_calls == 0u,
         "no callbacks on input fail");
   CHECK(reuse_cancelled(&r), "reuse state cancelled (out=%u cur=0x%x)",
         (unsigned)r.iep2.last_output_index, (unsigned)r.iep2.last_cur_y);
   CHECK(r.iep2.runs == 1u && r.iep2.next_seq == 2u, "job seq kept");
   CHECK(r.last_submitted_seq == 1u && r.last_user_seq == 1u, "last_* kept");

   /* 之后同样地址、帧号 1：运行而不是复用。 */
   CHECK(vcore_iep2_runner_run(&r, &f1, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "after cancel the second field runs");
   CHECK(g_f.submit_calls == 2u && r.iep2.reuse == 0u, "submitted again");
}

/* 7. 输出失败：不消耗作业序号、不分配用户序号。 */
static void
test_outputs_fail(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);

   fake_reset();
   vec_init(&r);
   g_f.outputs_ret = false;
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_BOB,
         "outputs fail BOB");
   CHECK(info.stage == VCORE_IEP2_STAGE_OUTPUTS, "stage %u", (unsigned)info.stage);
   CHECK(r.iep2.runs == 0u && r.iep2.next_seq == 1u, "runs %u next %llu",
         r.iep2.runs, (unsigned long long)r.iep2.next_seq);
   CHECK(g_f.outputs_calls == 1u && g_f.seq_calls == 0u && g_f.submit_calls == 0u,
         "no user seq, no submit");
   CHECK(info.seq == 0u && info.user_seq == 0u, "info seq clear");
   CHECK(reuse_cancelled(&r), "cancelled");

   /* 输出行距：非 0 时写进会话。 */
   fake_reset();
   g_f.outputs.dst_stride = 1024u;
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "dst_stride run");
   CHECK(r.iep2.dst_stride == 1024u, "dst_stride %u", r.iep2.dst_stride);
}

/* 8. 写表失败：md 为 0 → addr。 */
static void
test_build_fail(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);
   struct vcore_iep2_frames f1 = vec_frames(1u, 0u);

   fake_reset();
   vec_init(&r);
   g_f.outputs.md = 0u;
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_BOB,
         "build fail BOB");
   CHECK(info.stage == VCORE_IEP2_STAGE_BUILD, "stage %u", (unsigned)info.stage);
   CHECK(info.build == IEP2_BUILD_ADDR && info.count == 0u, "build %u count %u",
         (unsigned)info.build, (unsigned)info.count);
   CHECK(info.seq == 1u && info.user_seq == 0u, "seq %llu user %llu",
         (unsigned long long)info.seq, (unsigned long long)info.user_seq);
   CHECK(g_f.seq_calls == 0u && g_f.submit_calls == 0u, "no user seq, no submit");
   CHECK(r.last_submitted_seq == 0u && r.last_user_seq == 0u, "nothing submitted");
   CHECK(reuse_cancelled(&r), "cancelled");

   g_f.outputs.md = VCORE_IEP2_VEC_MD;
   CHECK(vcore_iep2_runner_run(&r, &f1, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "next field runs");
   CHECK(info.user_seq == 1u, "first allocated user seq is 1");
}

/* 9. 提交回 BOB：submitted 决定记不记账，两种都作废。 */
static void
test_submit_bob(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);

   /* 作业已经交给内核，之后的等待失败。 */
   fake_reset();
   vec_init(&r);
   g_f.submit_ret = VCORE_IEP2_BOB;
   g_f.submit_submitted = true;
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_BOB,
         "submit BOB (submitted)");
   CHECK(info.stage == VCORE_IEP2_STAGE_SUBMIT, "stage");
   CHECK(r.last_submitted_seq == 1u && r.last_user_seq == 1u, "recorded");
   CHECK(reuse_cancelled(&r), "cancelled");

   /* 作业没交给内核。 */
   fake_reset();
   vec_init(&r);
   g_f.submit_ret = VCORE_IEP2_BOB;
   g_f.submit_submitted = false;
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_BOB,
         "submit BOB (not submitted)");
   CHECK(info.stage == VCORE_IEP2_STAGE_SUBMIT, "stage");
   CHECK(r.last_submitted_seq == 0u && r.last_user_seq == 0u, "not recorded");
   CHECK(reuse_cancelled(&r), "cancelled");
   CHECK(info.user_seq == 1u && g_f.next_seq == 2u, "user seq consumed");
}

/* 10. 提交回 LOST：不作废。 */
static void
test_submit_lost(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);

   fake_reset();
   vec_init(&r);
   g_f.submit_ret = VCORE_IEP2_LOST;
   g_f.submit_submitted = false;
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_LOST,
         "submit LOST");
   CHECK(info.stage == VCORE_IEP2_STAGE_SUBMIT, "stage");
   CHECK(r.iep2.last_output_index == 0u && r.iep2.last_cur_y == VCORE_IEP2_VEC_CUR_Y,
         "lost keeps the reuse state");
   CHECK(r.last_submitted_seq == 0u && r.last_user_seq == 0u, "not recorded");
}

/* 11. init 之后：两个 last_* 为 0，下一次不取结果。 */
static void
test_init_clears(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);
   struct vcore_iep2_frames f1 = vec_frames(0u, 0x1000u);

   fake_reset();
   vec_init(&r);
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "first DONE");
   vec_init(&r);
   CHECK(r.last_submitted_seq == 0u && r.last_user_seq == 0u, "init clears");
   CHECK(vcore_iep2_runner_run(&r, &f1, &g_ops, &g_f, &info) == VCORE_IEP2_DONE,
         "run after init");
   CHECK(g_f.result_calls == 0u, "no result read after init");
   CHECK(info.seq == 1u && info.user_seq == 2u, "session seq restarts, user seq does not");
   CHECK(r.iep2.feedback_late == 0u, "no feedback after init");
}

/* 12. result_read 为 NULL：按取不到。 */
static void
test_no_result_read(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);
   struct vcore_iep2_frames f1 = vec_frames(0u, 0x1000u);
   struct vcore_iep2_runner_ops ops = g_ops;

   ops.result_read = NULL;
   fake_reset();
   vec_init(&r);
   CHECK(vcore_iep2_runner_run(&r, &f0, &ops, &g_f, &info) == VCORE_IEP2_DONE,
         "first DONE");
   CHECK(vcore_iep2_runner_run(&r, &f1, &ops, &g_f, &info) == VCORE_IEP2_DONE,
         "second DONE");
   CHECK(r.iep2.feedback_late == 1u && r.iep2.feedback_used == 0u, "late %u used %u",
         r.iep2.feedback_late, r.iep2.feedback_used);
}

/* 13. matches 与空入参。 */
static void
test_matches_and_args(void)
{
   struct vcore_iep2_runner r;
   struct vcore_iep2_run_info info;
   struct vcore_iep2_frames f0 = vec_frames(0u, 0u);
   struct vcore_iep2_runner_ops ops = g_ops;

   vec_init(&r);
   CHECK(vcore_iep2_runner_matches(&r, 720u, 480u, 768u), "same matches");
   CHECK(!vcore_iep2_runner_matches(&r, 704u, 480u, 768u), "width differs");
   CHECK(!vcore_iep2_runner_matches(&r, 720u, 576u, 768u), "height differs");
   CHECK(!vcore_iep2_runner_matches(&r, 720u, 480u, 1024u), "src stride differs");
   CHECK(!vcore_iep2_runner_matches(NULL, 720u, 480u, 768u), "NULL never matches");

   fake_reset();
   CHECK(vcore_iep2_runner_run(&r, &f0, &g_ops, &g_f, NULL) == VCORE_IEP2_BOB,
         "NULL info BOB");
   CHECK(vcore_iep2_runner_run(NULL, &f0, &g_ops, &g_f, &info) == VCORE_IEP2_BOB &&
            info.stage == VCORE_IEP2_STAGE_NONE,
         "NULL runner BOB");
   CHECK(vcore_iep2_runner_run(&r, NULL, &g_ops, &g_f, &info) == VCORE_IEP2_BOB,
         "NULL frames BOB");
   CHECK(vcore_iep2_runner_run(&r, &f0, NULL, &g_f, &info) == VCORE_IEP2_BOB,
         "NULL ops BOB");
   ops.submit = NULL;
   CHECK(vcore_iep2_runner_run(&r, &f0, &ops, &g_f, &info) == VCORE_IEP2_BOB &&
            info.stage == VCORE_IEP2_STAGE_NONE,
         "NULL submit BOB");
   CHECK(g_f.outputs_calls == 0u && r.iep2.last_run == false && r.iep2.runs == 0u,
         "bad args do not touch the session");
}

int
main(void)
{
   test_vector();
   test_reuse();
   test_bff();
   test_feedback();
   test_reuse_before_check();
   test_input_fail();
   test_outputs_fail();
   test_build_fail();
   test_submit_bob();
   test_submit_lost();
   test_init_clears();
   test_no_result_read();
   test_matches_and_args();

   if (g_fail) {
      printf("vcore_iep2_runner: %d check(s) failed (%d passed)\n", g_fail, g_pass);
      return 1;
   }
   printf("vcore_iep2_runner: all %d checks passed\n", g_pass);
   return 0;
}
