/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 资源级让出与收回的 PC 单测（meson test，仅 x64 host）。
 *
 * 测的是 pan_resource.h 里的纯逻辑：资源 → BO 的收集、让出的顺序（先提交批次、
 * 再解除 CPU 映射、最后按优先级让出）、优先级越界时的整单拒绝、收回结果的合并
 * （任一 BO 不是 OK 就报丢弃并清有效标记）、以及带 separate_stencil 与 AFBC-P
 * 的资源。BO 级入口全部是假的，真入口见 pan_resource_wddm_offer.c 与 kmod
 * （pan_wddm_offer.c）的 pan_wddm_kmod_bo_offer。
 *
 * 输入里有开发板的原值：让出优先级 1（ 开发板 d3d11probe -offer 的
 * "Priority=1" ），
 * 收回结果 OK（开发板收回回 S_OK、内容完好 ）。
 * 还没上过板的收回结果按 SDK 头文件传入全：D3DDDI_RECLAIM_RESULT 的
 * OK、DISCARDED、NOT_COMMITTED 与 BO 级单列的"收回失败"
 * [SDK: shared/d3dukmdt.h 的 D3DDDI_RECLAIM_RESULT]。
 * 文档：D3D-RES-OFFER
 */

#include "pan_bo.h"
#include "pan_resource.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 事件次序：让出必须是 提交批次 → 解除映射 → 让出。 */
enum fake_event {
   EV_FLUSH = 1,
   EV_UNMAP,
   EV_OFFER,
   EV_RECLAIM,
};

#define FAKE_MAX_EVENTS 64

struct fake_state {
   unsigned flush_cnt;
   unsigned unmap_cnt;
   unsigned offer_cnt;
   unsigned reclaim_cnt;
   unsigned ev_n;
   unsigned ev_kind[FAKE_MAX_EVENTS];
   struct panfrost_bo *ev_bo[FAKE_MAX_EVENTS];
   /* 顺序写反的计数，必须是 0 */
   unsigned offer_while_mapped;
   /* 让出回调收到的优先级 */
   unsigned last_priority;
   /* 让出、收回的返回值 */
   bool offer_ok;
   int reclaim_result;
   /* 逐块的收回结果：先按顺序用这几项，用完后回落到 reclaim_result */
   int reclaim_results[FAKE_MAX_EVENTS];
   unsigned reclaim_result_n;
};

static void
fake_event_add(struct fake_state *st, unsigned kind, struct panfrost_bo *bo)
{
   if (st->ev_n < FAKE_MAX_EVENTS) {
      st->ev_kind[st->ev_n] = kind;
      st->ev_bo[st->ev_n] = bo;
      st->ev_n++;
   }
}

static void
fake_flush(void *opaque)
{
   struct fake_state *st = opaque;

   st->flush_cnt++;
   fake_event_add(st, EV_FLUSH, NULL);
}

static void
fake_unmap(void *opaque, struct panfrost_bo *bo)
{
   struct fake_state *st = opaque;

   st->unmap_cnt++;
   bo->ptr.cpu = NULL;
   fake_event_add(st, EV_UNMAP, bo);
}

static bool
fake_offer(void *opaque, struct panfrost_bo *bo, unsigned priority)
{
   struct fake_state *st = opaque;

   if (bo->ptr.cpu)
      st->offer_while_mapped++;

   st->offer_cnt++;
   st->last_priority = priority;
   fake_event_add(st, EV_OFFER, bo);

   return st->offer_ok;
}

static int
fake_reclaim(void *opaque, struct panfrost_bo *bo)
{
   struct fake_state *st = opaque;
   int result = st->reclaim_result;

   if (st->reclaim_cnt < st->reclaim_result_n)
      result = st->reclaim_results[st->reclaim_cnt];

   st->reclaim_cnt++;
   fake_event_add(st, EV_RECLAIM, bo);

   return result;
}

static const struct pan_resource_offer_ops fake_ops = {
   .flush = fake_flush,
   .unmap = fake_unmap,
   .offer = fake_offer,
   .reclaim = fake_reclaim,
};

/* 一块假 BO：kmod 侧的句柄与大小要有，日志与去重都看它。 */
struct fake_bo {
   struct panfrost_bo bo;
   struct pan_kmod_bo kmod_bo;
};

static void
fake_bo_init(struct fake_bo *fbo, uint32_t handle, uint32_t flags)
{
   memset(fbo, 0, sizeof(*fbo));
   fbo->bo.kmod_bo = &fbo->kmod_bo;
   fbo->bo.flags = flags;
   fbo->bo.refcnt = 1;
   fbo->kmod_bo.handle = handle;
   fbo->kmod_bo.size = 4096;
}

/* 有效标记全部置上（内容完好时的样子）。 */
static void
mark_all_valid(struct panfrost_resource *rsrc)
{
   rsrc->valid.crc = true;
   BITSET_SET(rsrc->valid.data, 0);
   BITSET_SET(rsrc->valid.data, 1);
   rsrc->valid_buffer_range.start = 0;
   rsrc->valid_buffer_range.end = 4096;
}

static bool
all_valid_cleared(const struct panfrost_resource *rsrc)
{
   return rsrc->valid.crc == false && BITSET_COUNT(rsrc->valid.data) == 0 &&
          rsrc->valid_buffer_range.start == ~0u &&
          rsrc->valid_buffer_range.end == 0;
}

static bool
all_valid_set(const struct panfrost_resource *rsrc)
{
   return rsrc->valid.crc == true && BITSET_COUNT(rsrc->valid.data) == 2 &&
          rsrc->valid_buffer_range.start == 0 &&
          rsrc->valid_buffer_range.end == 4096;
}

/* 1. 资源 → BO 的收集：单 BO、单独模板、AFBC-P 两个 BO、同一块 BO 只收一次 */
static void
test_collect_bos(void)
{
   struct panfrost_resource r = { 0 };
   struct panfrost_resource stencil = { 0 };
   struct panfrost_resource shadow = { 0 };
   struct panfrost_resource stencil_shadow = { 0 };
   struct pan_afbcp afbcp = { 0 };
   struct fake_bo bo_main, bo_stencil, bo_shadow, bo_layout, bo_packed;
   struct pan_resource_bo_set set;

   fake_bo_init(&bo_main, 0x10, 0);
   fake_bo_init(&bo_stencil, 0x11, 0);
   fake_bo_init(&bo_shadow, 0x12, 0);
   fake_bo_init(&bo_layout, 0x13, 0);
   fake_bo_init(&bo_packed, 0x14, 0);

   /* 1a. 只有主 BO */
   r.bo = &bo_main.bo;
   pan_resource_collect_bos(&r, &set);
   CHECK(set.bo[PAN_RESOURCE_BO_MAIN] == &bo_main.bo);
   for (unsigned i = PAN_RESOURCE_BO_SHADOW; i < PAN_RESOURCE_BO_SLOTS; i++)
      CHECK(set.bo[i] == NULL);

   /* 1b. 带 separate_stencil：主 BO、模板 BO、两边各自的 shadow_image */
   r.separate_stencil = &stencil;
   stencil.bo = &bo_stencil.bo;
   r.shadow_image = &shadow;
   shadow.bo = &bo_shadow.bo;
   stencil.shadow_image = &stencil_shadow;
   stencil_shadow.bo = &bo_layout.bo;
   pan_resource_collect_bos(&r, &set);
   CHECK(set.bo[PAN_RESOURCE_BO_MAIN] == &bo_main.bo);
   CHECK(set.bo[PAN_RESOURCE_BO_SHADOW] == &bo_shadow.bo);
   CHECK(set.bo[PAN_RESOURCE_BO_STENCIL] == &bo_stencil.bo);
   CHECK(set.bo[PAN_RESOURCE_BO_STENCIL_SHADOW] == &bo_layout.bo);
   CHECK(set.bo[PAN_RESOURCE_BO_AFBCP_LAYOUT] == NULL);
   CHECK(set.bo[PAN_RESOURCE_BO_AFBCP_PACKED] == NULL);

   /* 1c. 带 AFBC-P：主 BO 加 layout_bo、packed_bo */
   memset(&r, 0, sizeof(r));
   r.bo = &bo_main.bo;
   afbcp.layout_bo = &bo_layout.bo;
   afbcp.packed_bo = &bo_packed.bo;
   r.afbcp = &afbcp;
   pan_resource_collect_bos(&r, &set);
   CHECK(set.bo[PAN_RESOURCE_BO_MAIN] == &bo_main.bo);
   CHECK(set.bo[PAN_RESOURCE_BO_AFBCP_LAYOUT] == &bo_layout.bo);
   CHECK(set.bo[PAN_RESOURCE_BO_AFBCP_PACKED] == &bo_packed.bo);

   /* 1d. shadow_image 与主 BO 是同一块：只收一次 */
   memset(&r, 0, sizeof(r));
   r.bo = &bo_main.bo;
   r.shadow_image = &shadow;
   shadow.bo = &bo_main.bo;
   pan_resource_collect_bos(&r, &set);
   CHECK(set.bo[PAN_RESOURCE_BO_MAIN] == &bo_main.bo);
   CHECK(set.bo[PAN_RESOURCE_BO_SHADOW] == NULL);
}

/* 2. 让出：顺序、优先级、越界拒绝、让出失败 */
static void
test_offer(void)
{
   struct panfrost_resource r = { 0 };
   struct fake_bo bo_main;
   struct pan_resource_bo_set set;
   struct pan_resource_offer_outcome out;
   struct fake_state st;

   fake_bo_init(&bo_main, 0x20, 0);
   r.bo = &bo_main.bo;
   pan_resource_collect_bos(&r, &set);

   /* 2a. 优先级 1 = 开发板 d3d11probe -offer 送的 Priority=1。事件次序是
    *     提交批次 → 解除映射 → 让出。 */
   memset(&st, 0, sizeof(st));
   st.offer_ok = true;
   bo_main.bo.ptr.cpu = (void *)(uintptr_t)0x1000;
   out = pan_resource_offer_bos(&set, &fake_ops, &st, 1);
   CHECK(out.accepted);
   CHECK(out.offered == 1 && out.failed == 0);
   CHECK(st.flush_cnt == 1 && st.unmap_cnt == 1 && st.offer_cnt == 1);
   CHECK(st.last_priority == 1);
   CHECK(st.offer_while_mapped == 0);
   CHECK(st.ev_n == 3 && st.ev_kind[0] == EV_FLUSH && st.ev_kind[1] == EV_UNMAP &&
         st.ev_kind[2] == EV_OFFER);
   CHECK(st.ev_bo[1] == &bo_main.bo && st.ev_bo[2] == &bo_main.bo);
   CHECK(bo_main.bo.ptr.cpu == NULL);

   /* 2b. 其余合法优先级原样传下去 */
   for (unsigned p = 2; p <= 4; p++) {
      memset(&st, 0, sizeof(st));
      st.offer_ok = true;
      out = pan_resource_offer_bos(&set, &fake_ops, &st, p);
      CHECK(out.accepted && out.offered == 1);
      CHECK(st.last_priority == p);
   }

   /* 2c. 优先级 0 与 5 越界：整单拒绝，不提交批次、不解除映射、不调让出。
    *     开发板 VidMm 对越界值回 0xC000000D（ 第 5 节），在这里
    *     提前挡下。 */
   memset(&st, 0, sizeof(st));
   st.offer_ok = true;
   bo_main.bo.ptr.cpu = (void *)(uintptr_t)0x1000;
   out = pan_resource_offer_bos(&set, &fake_ops, &st, 0);
   CHECK(!out.accepted && out.offered == 0 && out.failed == 0);
   CHECK(st.flush_cnt == 0 && st.unmap_cnt == 0 && st.offer_cnt == 0);
   CHECK(bo_main.bo.ptr.cpu != NULL);   /* 映射也没动 */

   memset(&st, 0, sizeof(st));
   st.offer_ok = true;
   out = pan_resource_offer_bos(&set, &fake_ops, &st, 5);
   CHECK(!out.accepted && out.offered == 0 && out.failed == 0);
   CHECK(st.flush_cnt == 0 && st.unmap_cnt == 0 && st.offer_cnt == 0);
   CHECK(bo_main.bo.ptr.cpu != NULL);

   /* 2d. 让出被拒：仍算"提交过、解除过映射"，资源侧记下是一块 BO 没让出 */
   bo_main.bo.ptr.cpu = NULL;
   memset(&st, 0, sizeof(st));
   st.offer_ok = false;
   out = pan_resource_offer_bos(&set, &fake_ops, &st, 1);
   CHECK(out.accepted && out.offered == 0 && out.failed == 1);
   CHECK(out.first_failed == &bo_main.bo);
   CHECK(out.first_failed_slot == PAN_RESOURCE_BO_MAIN);
   CHECK(st.flush_cnt == 1 && st.unmap_cnt == 1 && st.offer_cnt == 1);
}

/* 3. 收回：四种结果、有效标记、带模板的资源 */
static void
test_reclaim(void)
{
   struct panfrost_resource r = { 0 };
   struct panfrost_resource stencil = { 0 };
   struct fake_bo bo_main, bo_stencil;
   struct pan_resource_reclaim_outcome out;
   struct fake_state st;

   fake_bo_init(&bo_main, 0x30, 0);
   fake_bo_init(&bo_stencil, 0x31, 0);
   r.bo = &bo_main.bo;
   r.separate_stencil = &stencil;
   stencil.bo = &bo_stencil.bo;

   /* 3a. 收回 OK（开发板收回回 S_OK、内容完好）：内容保留，标记不动 */
   mark_all_valid(&r);
   mark_all_valid(&stencil);
   memset(&st, 0, sizeof(st));
   st.reclaim_result = PAN_RESOURCE_RECLAIM_OK;
   out = pan_resource_reclaim_rsrc(&r, &fake_ops, &st);
   CHECK(!out.discarded && out.reclaimed == 2 && out.failed == 0);
   CHECK(st.reclaim_cnt == 2);
   CHECK(all_valid_set(&r) && all_valid_set(&stencil));

   /* 3b. 收回 DISCARDED：资源报丢弃，主资源与模板的有效标记都清掉 */
   memset(&st, 0, sizeof(st));
   st.reclaim_result = PAN_RESOURCE_RECLAIM_DISCARDED;
   out = pan_resource_reclaim_rsrc(&r, &fake_ops, &st);
   CHECK(out.discarded && out.reclaimed == 0 && out.failed == 0);
   CHECK(all_valid_cleared(&r));
   CHECK(all_valid_cleared(&stencil));

   /* 3c. 收回 NOT_COMMITTED：同上（1.2 表只有两态，未提交也报丢弃） */
   mark_all_valid(&r);
   mark_all_valid(&stencil);
   memset(&st, 0, sizeof(st));
   st.reclaim_result = PAN_RESOURCE_RECLAIM_NOT_COMMITTED;
   out = pan_resource_reclaim_rsrc(&r, &fake_ops, &st);
   CHECK(out.discarded && out.failed == 0);
   CHECK(all_valid_cleared(&r) && all_valid_cleared(&stencil));

   /* 3d. 收回失败：按丢弃处理（内容可能与 VidMm 的换入赛运行），记下第一块失败
    *     的 BO 与槽位 */
   mark_all_valid(&r);
   mark_all_valid(&stencil);
   memset(&st, 0, sizeof(st));
   st.reclaim_result = PAN_RESOURCE_RECLAIM_FAILED;
   out = pan_resource_reclaim_rsrc(&r, &fake_ops, &st);
   CHECK(out.discarded && out.reclaimed == 0 && out.failed == 2);
   CHECK(out.first_failed == &bo_main.bo);
   CHECK(out.first_failed_slot == PAN_RESOURCE_BO_MAIN);
   CHECK(all_valid_cleared(&r) && all_valid_cleared(&stencil));

   /* 3e. 多块 BO 混合：一块 OK、一块丢弃，整个资源报丢弃、标记全清 */
   mark_all_valid(&r);
   mark_all_valid(&stencil);
   memset(&st, 0, sizeof(st));
   st.reclaim_results[0] = PAN_RESOURCE_RECLAIM_OK;
   st.reclaim_results[1] = PAN_RESOURCE_RECLAIM_DISCARDED;
   st.reclaim_result_n = 2;
   out = pan_resource_reclaim_rsrc(&r, &fake_ops, &st);
   CHECK(out.discarded && out.reclaimed == 1 && out.failed == 0);
   CHECK(all_valid_cleared(&r) && all_valid_cleared(&stencil));

   /* 3f. 没有 BO 的资源：没有可收回的，报内容完好 */
   {
      struct panfrost_resource empty = { 0 };

      mark_all_valid(&empty);
      memset(&st, 0, sizeof(st));
      out = pan_resource_reclaim_rsrc(&empty, &fake_ops, &st);
      CHECK(!out.discarded && out.reclaimed == 0 && st.reclaim_cnt == 0);
      CHECK(all_valid_set(&empty));
   }
}

/* 4. AFBC-P 两个 BO 一起让出与收回 */
static void
test_afbcp(void)
{
   struct panfrost_resource r = { 0 };
   struct pan_afbcp afbcp = { 0 };
   struct fake_bo bo_main, bo_layout, bo_packed;
   struct pan_resource_bo_set set;
   struct pan_resource_offer_outcome offer;
   struct pan_resource_reclaim_outcome reclaim;
   struct fake_state st;

   fake_bo_init(&bo_main, 0x40, 0);
   fake_bo_init(&bo_layout, 0x41, 0);
   fake_bo_init(&bo_packed, 0x42, 0);
   r.bo = &bo_main.bo;
   afbcp.layout_bo = &bo_layout.bo;
   afbcp.packed_bo = &bo_packed.bo;
   r.afbcp = &afbcp;
   pan_resource_collect_bos(&r, &set);

   memset(&st, 0, sizeof(st));
   st.offer_ok = true;
   offer = pan_resource_offer_bos(&set, &fake_ops, &st, 1);
   CHECK(offer.accepted && offer.offered == 3 && offer.failed == 0);
   CHECK(st.flush_cnt == 1 && st.unmap_cnt == 3 && st.offer_cnt == 3);

   mark_all_valid(&r);
   memset(&st, 0, sizeof(st));
   st.reclaim_result = PAN_RESOURCE_RECLAIM_DISCARDED;
   reclaim = pan_resource_reclaim_rsrc(&r, &fake_ops, &st);
   CHECK(reclaim.discarded && st.reclaim_cnt == 3);
   CHECK(all_valid_cleared(&r));
}

int
main(void)
{
   test_collect_bos();
   test_offer();
   test_reclaim();
   test_afbcp();

   if (g_failures) {
      fprintf(stderr, "%d check(s) failed\n", g_failures);
      return 1;
   }

   printf("pan_resource_offer: all checks passed\n");
   return 0;
}
