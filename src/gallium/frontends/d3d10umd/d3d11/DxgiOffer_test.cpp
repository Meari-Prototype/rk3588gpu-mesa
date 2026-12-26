/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DxgiOffer_test.cpp --
 *    DxgiOffer.h 纯逻辑的 PC 单测。资源级入口在单测里
 *    是假的（记录每次调用的资源身份与优先级），测的是 DXGI 入口这一层：按句柄
 *    逐个让出与收回、pDiscarded 逐个回填、轮换过身份的资源按当前身份处理。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同
 *    RotateIdentity_test.cpp，原因见那里的注释）。
 * 文档：D3D-RES-OFFER
 */

#include "DxgiOffer.h"

#include <stdint.h>
#include <stdio.h>

using namespace d3d10umd_offer;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 假状态：句柄 0～7 是槽号，解析结果是一块"资源身份"（地址取自身份表的项）。 */
struct FakeResource {
   int id;
   unsigned bos;
};

struct Fake {
   enum { NX = -1, HANDLES = 8 };

   FakeResource res[4];
   /* resolve 每个句柄回哪一项；NX = 解析不到 */
   int resolve_to[HANDLES];
   /* 让出之后按 resolve_to 换一个身份：模拟 RotateResourceIdentities */
   int rotate_after_offer;
   unsigned rotate_to[HANDLES];

   bool offer_ok[4];
   bool reclaim_discarded[4];

   /* 观测 */
   unsigned resolve_calls;
   unsigned offer_calls;
   unsigned reclaim_calls;
   const void *offer_seen[8];
   unsigned offer_priority[8];
   const void *reclaim_seen[8];
};

static bool
FakeResolve(void *opaque, const void *handle, Resolved *out)
{
   Fake *f = (Fake *)opaque;
   int slot = (int)(intptr_t)handle;

   f->resolve_calls++;
   if (slot < 0 || slot >= Fake::HANDLES || f->resolve_to[slot] == Fake::NX)
      return false;

   out->resource = &f->res[f->resolve_to[slot]];
   out->bos = f->res[f->resolve_to[slot]].bos;
   return true;
}

static bool
FakeOffer(void *opaque, const void *resource, unsigned priority)
{
   Fake *f = (Fake *)opaque;
   const FakeResource *r = (const FakeResource *)resource;

   if (f->offer_calls < 8) {
      f->offer_seen[f->offer_calls] = resource;
      f->offer_priority[f->offer_calls] = priority;
   }
   f->offer_calls++;

   /* 让出之后轮换身份：下一次解析同一句柄拿到另一块资源 */
   if (f->rotate_after_offer) {
      for (unsigned i = 0; i < Fake::HANDLES; i++) {
         if (f->resolve_to[i] == (int)(r - f->res))
            f->resolve_to[i] = f->rotate_to[i];
      }
      f->rotate_after_offer--;
   }

   return r && f->offer_ok[r->id];
}

static bool
FakeReclaim(void *opaque, const void *resource)
{
   Fake *f = (Fake *)opaque;
   const FakeResource *r = (const FakeResource *)resource;

   if (f->reclaim_calls < 8)
      f->reclaim_seen[f->reclaim_calls] = resource;
   f->reclaim_calls++;

   return r && f->reclaim_discarded[r->id];
}

static const Ops fake_ops = { FakeResolve, FakeOffer, FakeReclaim };

static void
FakeInit(Fake *f)
{
   *f = Fake();

   for (unsigned i = 0; i < 4; i++) {
      f->res[i].id = (int)i;
      f->res[i].bos = 1;
      f->offer_ok[i] = true;
      f->reclaim_discarded[i] = false;
   }

   for (unsigned i = 0; i < Fake::HANDLES; i++) {
      f->resolve_to[i] = Fake::NX;
      f->rotate_to[i] = Fake::NX;
   }
}

int
main(void)
{
   /* OfferAll 的解析暂存：本文件一次最多 4 个句柄 */
   Resolved scratch[8];

   /* 1. 优先级：只有 1～4 收。开发板给的是 1（Priority=1）
 */
   CHECK(!PriorityAccepted(0));
   CHECK(PriorityAccepted(1));
   CHECK(PriorityAccepted(2));
   CHECK(PriorityAccepted(3));
   CHECK(PriorityAccepted(4));
   CHECK(!PriorityAccepted(5));
   CHECK(!PriorityAccepted(~0u));
   CHECK(MIN_PRIORITY == 1 && MAX_PRIORITY == 4);

   /* 2. Resources=1、Priority=1（开发板原值）：一块资源、一块 BO，让出成功 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[7] = 0;   /* 句柄 7 指向资源 0 */
      const void *handles[1] = { (const void *)7 };

      OfferOutcome out = OfferAll(handles, 1, 1, &fake_ops, &f, scratch);
      CHECK(out.requested == 1);
      CHECK(out.offered == 1);
      CHECK(out.refused == 0);
      CHECK(out.bos == 1);
      CHECK(out.unresolved == 0);
      CHECK(f.resolve_calls == 1);
      CHECK(f.offer_calls == 1);
      CHECK(f.offer_seen[0] == &f.res[0]);
      CHECK(f.offer_priority[0] == 1);
   }

   /* 3. 多个资源：三个句柄、三块资源，各自的 BO 数相加进 bos */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[0] = 0;
      f.resolve_to[1] = 1;
      f.resolve_to[2] = 2;
      f.res[0].bos = 1;
      f.res[1].bos = 3;   /* 带 separate_stencil 与 shadow_image 的资源 */
      f.res[2].bos = 2;   /* 带 AFBC-P 两个 BO 的资源 */
      const void *handles[3] = { (const void *)0, (const void *)1,
                                 (const void *)2 };

      OfferOutcome out = OfferAll(handles, 3, 2, &fake_ops, &f, scratch);
      CHECK(out.requested == 3);
      CHECK(out.offered == 3);
      CHECK(out.refused == 0);
      CHECK(out.bos == 6);
      CHECK(f.offer_calls == 3);
      CHECK(f.offer_seen[0] == &f.res[0]);
      CHECK(f.offer_seen[1] == &f.res[1]);
      CHECK(f.offer_seen[2] == &f.res[2]);
      CHECK(f.offer_priority[2] == 2);
   }

   /* 4. 一块让出被拒（共享 BO 等）：其余照让，bos 仍按交出去的 BO 记 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[0] = 0;
      f.resolve_to[1] = 1;
      f.offer_ok[1] = false;
      f.res[1].bos = 2;
      const void *handles[2] = { (const void *)0, (const void *)1 };

      OfferOutcome out = OfferAll(handles, 2, 1, &fake_ops, &f, scratch);
      CHECK(out.offered == 1);
      CHECK(out.refused == 1);
      CHECK(out.bos == 3);
   }

   /* 5. 句柄解析不到：记下第一个下标与个数，一个资源都不让出 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[1] = 0;
      f.resolve_to[3] = 1;
      const void *handles[4] = { (const void *)0, (const void *)1,
                                 (const void *)2, (const void *)3 };

      OfferOutcome out = OfferAll(handles, 4, 1, &fake_ops, &f, scratch);
      CHECK(out.requested == 4);
      CHECK(out.offered == 0);
      CHECK(out.refused == 0);
      CHECK(out.unresolved == 2);
      CHECK(out.first_unresolved == 0);
      CHECK(f.offer_calls == 0);
   }

   /* 6. 轮换过身份的资源：同一个句柄连让两次，第二次落在新身份上 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[5] = 0;
      f.rotate_to[5] = 3;   /* 让出之后换成资源 3 */
      f.rotate_after_offer = 1;
      const void *handles[1] = { (const void *)5 };

      OfferOutcome first = OfferAll(handles, 1, 1, &fake_ops, &f, scratch);
      CHECK(first.offered == 1);
      CHECK(f.offer_seen[0] == &f.res[0]);

      OfferOutcome second = OfferAll(handles, 1, 1, &fake_ops, &f, scratch);
      CHECK(second.offered == 1);
      CHECK(f.offer_calls == 2);
      CHECK(f.offer_seen[1] == &f.res[3]);
      CHECK(f.resolve_calls == 2);
   }

   /* 7. 没有资源：不发让出，也不解析 */
   {
      Fake f;
      FakeInit(&f);

      OfferOutcome out = OfferAll(NULL, 0, 1, &fake_ops, &f, scratch);
      CHECK(out.requested == 0);
      CHECK(out.offered == 0);
      CHECK(out.bos == 0);
      CHECK(out.unresolved == 0);
      CHECK(f.resolve_calls == 0);
      CHECK(f.offer_calls == 0);
   }

   /* 8. 收回：pDiscarded 为 NULL，每个资源照样收回，一项都不写 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[0] = 0;
      f.resolve_to[1] = 1;
      f.reclaim_discarded[1] = true;
      const void *handles[2] = { (const void *)0, (const void *)1 };

      ReclaimOutcome out = ReclaimAll(handles, NULL, 2, &fake_ops, &f);
      CHECK(out.requested == 2);
      CHECK(out.discarded == 1);
      CHECK(out.unresolved == 0);
      CHECK(f.reclaim_calls == 2);
      CHECK(f.reclaim_seen[0] == &f.res[0]);
      CHECK(f.reclaim_seen[1] == &f.res[1]);
   }

   /* 9. 收回：pDiscarded 逐项回填，内容完好的写 0、丢弃的写 1 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[0] = 0;
      f.resolve_to[1] = 1;
      f.reclaim_discarded[1] = true;
      const void *handles[2] = { (const void *)0, (const void *)1 };
      int discarded[2] = { -1, -1 };

      ReclaimOutcome out = ReclaimAll(handles, discarded, 2, &fake_ops, &f);
      CHECK(out.discarded == 1);
      CHECK(discarded[0] == 0);
      CHECK(discarded[1] == 1);
   }

   /* 10. 收回：句柄解析不到时那一项写 0（没让出过，内容不会被丢） */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[1] = 0;
      const void *handles[2] = { (const void *)0, (const void *)1 };
      int discarded[2] = { -1, -1 };

      ReclaimOutcome out = ReclaimAll(handles, discarded, 2, &fake_ops, &f);
      CHECK(out.unresolved == 1);
      CHECK(out.first_unresolved == 0);
      CHECK(out.discarded == 0);
      CHECK(discarded[0] == 0);
      CHECK(discarded[1] == 0);
      CHECK(f.reclaim_calls == 1);
   }

   /* 11. 收回的开发板原值：Resources=1、Priority=1 让出之后收回，内容完好
    *     （discarded=0） */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[7] = 0;
      const void *handles[1] = { (const void *)7 };
      int discarded[1] = { -1 };

      ReclaimOutcome out = ReclaimAll(handles, discarded, 1, &fake_ops, &f);
      CHECK(out.requested == 1);
      CHECK(out.discarded == 0);
      CHECK(discarded[0] == 0);
      CHECK(f.reclaim_calls == 1);
   }

   printf("d3d10umd_dxgi_offer_test: %s (%d checks failed)\n",
          g_failures ? "FAIL" : "PASS", g_failures);
   return g_failures ? 1 : 0;
}
