/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Offer_test.cpp --
 *    D3D9Offer.h 纯逻辑的 PC 单测。资源级让出与收回在单测里
 *    是假的（记录每次调用的资源身份与优先级），测的是 D3D9 的 DDI 入口这一层
 *    的判定：让出优先级的区间、CreateResource2 的 Flags2、按句柄逐个让出与
 *    收回、三种解析结果（空句柄 / 无 GPU 分配 / 有 gallium 资源）的计数与
 *    pDiscarded 回填。
 *
 *    开发板没有收到过 D3D9 的让出与收回调用，优先级按 SDK 头逐值输入。
 *    CreateResource2 的 Flags2 有开发板实测值：TrackMania 每次都是 0，ILSpy
 *    （WPF）有 0x00000002（UserMemory），两者都在第 2 组里（
 *    "单测要使用真实输入"）。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 DxgiOffer_test）。
 * 文档：D9-RES-SHR
 */

#include "D3D9Offer.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9offer;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 假状态：句柄 0～7 是槽号，解析结果是一块"资源身份"（地址取自身份表的项）。
 * resolve_to 的取值：NX = 空句柄，NG = 有效但没有 gallium 资源，其余是身份
 * 表下标。 */
struct FakeResource {
   int id;
   unsigned bos;
};

struct Fake {
   enum { NX = -1, NG = -2, HANDLES = 8 };

   FakeResource res[4];
   int resolve_to[HANDLES];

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

static ResolveKind
FakeResolve(void *opaque, const void *handle, Resolved *out)
{
   Fake *f = (Fake *)opaque;
   int slot = (int)(intptr_t)handle;

   f->resolve_calls++;
   if (slot < 0 || slot >= Fake::HANDLES || f->resolve_to[slot] == Fake::NX)
      return RESOLVE_INVALID;
   if (f->resolve_to[slot] == Fake::NG)
      return RESOLVE_NO_GPU;

   out->resource = &f->res[f->resolve_to[slot]];
   out->bos = f->res[f->resolve_to[slot]].bos;
   return RESOLVE_GPU;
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

   for (unsigned i = 0; i < Fake::HANDLES; i++)
      f->resolve_to[i] = Fake::NX;
}

int
main(void)
{
   /* 1. 优先级：SDK 的 0..4 逐值 + 枚举外（5、全 1）。只有 1～4 收，0
    *    （NONE，表示不让出）与 5 起按越界拒（VidMm 对越界回 0xC000000D，
    *    与 D3D10/11 前端同一区间）[SDK: shared/d3dukmdt.h 的 D3DDDI_OFFER_PRIORITY]。 */
   CHECK(MIN_PRIORITY == 1u);
   CHECK(MAX_PRIORITY == 4u);
   CHECK(!PriorityAccepted(0u));
   CHECK(PriorityAccepted(1u));
   CHECK(PriorityAccepted(2u));
   CHECK(PriorityAccepted(3u));
   CHECK(PriorityAccepted(4u));
   CHECK(!PriorityAccepted(5u));
   CHECK(!PriorityAccepted(6u));
   CHECK(!PriorityAccepted(0xffffffffu));

   /* 2. CreateResource2 的 Flags2 逐值：0 与 UserMemory 收；VideoEncoder、
    *    CrossAdapter 各自拒；IsDisplayable（0x8，本档是保留位）与更高位按
    *    保留位拒 [SDK: shared/d3dukmdt.h 的 D3DDDI_RESOURCEFLAGS2]。组合位按判定次序取第一
    *    条原因。开发板实测 ILSpy（WPF）交来的 Flags2 = 0x00000002 收下，
    *    形态由 D3D9UserMem.h 另判。 */
   CHECK(Flags2ReasonFor(0x0u) == FLAGS2_OK);
   CHECK(Flags2ReasonFor(FLAGS2_VIDEO_ENCODER) == FLAGS2_VIDEO_ENCODER_BIT);
   CHECK(Flags2ReasonFor(FLAGS2_USER_MEMORY) == FLAGS2_OK);
   CHECK(Flags2ReasonFor(0x00000002u) == FLAGS2_OK);
   CHECK(Flags2ReasonFor(FLAGS2_CROSS_ADAPTER) == FLAGS2_CROSS_ADAPTER_BIT);
   CHECK(Flags2ReasonFor(0x8u) == FLAGS2_RESERVED_BIT);
   CHECK(Flags2ReasonFor(0x10u) == FLAGS2_RESERVED_BIT);
   CHECK(Flags2ReasonFor(0x80000000u) == FLAGS2_RESERVED_BIT);
   /* 组合：1|2|4 取 VideoEncoder（判定次序第一），2|4 取 CrossAdapter，
    * 2|8 取保留位——UserMemory 不掩盖其余位。 */
   CHECK(Flags2ReasonFor(FLAGS2_VIDEO_ENCODER | FLAGS2_USER_MEMORY |
                         FLAGS2_CROSS_ADAPTER) == FLAGS2_VIDEO_ENCODER_BIT);
   CHECK(Flags2ReasonFor(FLAGS2_USER_MEMORY | FLAGS2_CROSS_ADAPTER) ==
         FLAGS2_CROSS_ADAPTER_BIT);
   CHECK(Flags2ReasonFor(FLAGS2_USER_MEMORY | 0x8u) == FLAGS2_RESERVED_BIT);
   CHECK(Flags2ReasonFor(FLAGS2_CROSS_ADAPTER | 0x8u) ==
         FLAGS2_CROSS_ADAPTER_BIT);
   /* 全 1 与只带保留高位。 */
   CHECK(Flags2ReasonFor(0xffffffffu) == FLAGS2_VIDEO_ENCODER_BIT);
   CHECK(Flags2ReasonFor(0xfffffff8u) == FLAGS2_RESERVED_BIT);
   /* 位值本身。 */
   CHECK(FLAGS2_VIDEO_ENCODER == 0x1u);
   CHECK(FLAGS2_USER_MEMORY == 0x2u);
   CHECK(FLAGS2_CROSS_ADAPTER == 0x4u);

   /* 原因名：每个原因一句英文、名字互不相同、非空。 */
   {
      const char *names[FLAGS2_REASON_COUNT];
      for (unsigned i = 0; i < FLAGS2_REASON_COUNT; i++) {
         names[i] = Flags2ReasonName((Flags2Reason)i);
         CHECK(names[i] && names[i][0]);
      }
      for (unsigned i = 0; i < FLAGS2_REASON_COUNT; i++) {
         for (unsigned j = i + 1; j < FLAGS2_REASON_COUNT; j++)
            CHECK(strcmp(names[i], names[j]) != 0);
      }
      CHECK(strcmp(Flags2ReasonName(FLAGS2_OK), "ok") == 0);
      CHECK(strcmp(Flags2ReasonName(FLAGS2_VIDEO_ENCODER_BIT),
                   "video-encoder") == 0);
      CHECK(strcmp(Flags2ReasonName(FLAGS2_CROSS_ADAPTER_BIT),
                   "cross-adapter") == 0);
      CHECK(strcmp(Flags2ReasonName(FLAGS2_RESERVED_BIT),
                   "reserved-bit") == 0);
   }

   /* 3. 一块资源、一条 BO、优先级 1（SDK 的 LOW）：让出成功。 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[7] = 0;
      const void *handles[1] = { (const void *)7 };

      OfferOutcome out = OfferAll(handles, 1, 1, &fake_ops, &f);
      CHECK(out.requested == 1);
      CHECK(out.offered == 1);
      CHECK(out.no_gpu == 0);
      CHECK(out.refused == 0);
      CHECK(out.bos == 1);
      CHECK(out.unresolved == 0);
      CHECK(f.resolve_calls == 1);
      CHECK(f.offer_calls == 1);
      CHECK(f.offer_seen[0] == &f.res[0]);
      CHECK(f.offer_priority[0] == 1);
   }

   /* 4. 多个资源：BO 数相加进 bos，优先级原样传下去。 */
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

      OfferOutcome out = OfferAll(handles, 3, 2, &fake_ops, &f);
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

   /* 5. 一块让出被拒（共享 BO 等）：其余照让，bos 仍按交出去的记。 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[0] = 0;
      f.resolve_to[1] = 1;
      f.offer_ok[1] = false;
      f.res[1].bos = 2;
      const void *handles[2] = { (const void *)0, (const void *)1 };

      OfferOutcome out = OfferAll(handles, 2, 1, &fake_ops, &f);
      CHECK(out.offered == 1);
      CHECK(out.refused == 1);
      CHECK(out.bos == 3);
   }

   /* 6. 纯 CPU 资源（没有 gallium 资源）：不算错误、不进资源级让出，单独
    *    计数；空句柄另计，第一个空句柄的下标记下来。 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[1] = Fake::NG;   /* 纯 CPU 资源 */
      f.resolve_to[2] = 0;          /* 有 GPU 分配 */
      f.resolve_to[3] = 0;          /* 有 GPU 分配（身份 0，同下标 2） */
      const void *handles[4] = { (const void *)0, (const void *)1,
                                 (const void *)2, (const void *)3 };

      OfferOutcome out = OfferAll(handles, 4, 1, &fake_ops, &f);
      CHECK(out.requested == 4);
      CHECK(out.no_gpu == 1);
      CHECK(out.offered == 2);
      CHECK(out.unresolved == 1);
      CHECK(out.first_unresolved == 0);
      CHECK(f.offer_calls == 2);   /* 纯 CPU 与空句柄都不调资源级让出 */
      CHECK(f.offer_seen[0] == &f.res[0]);
      CHECK(f.offer_seen[1] == &f.res[0]);
   }

   /* 7. 没有资源：不解析、不调资源级入口。 */
   {
      Fake f;
      FakeInit(&f);

      OfferOutcome out = OfferAll(NULL, 0, 1, &fake_ops, &f);
      CHECK(out.requested == 0);
      CHECK(out.offered == 0);
      CHECK(out.no_gpu == 0);
      CHECK(out.bos == 0);
      CHECK(out.unresolved == 0);
      CHECK(f.resolve_calls == 0);
      CHECK(f.offer_calls == 0);
   }

   /* 8. 收回：pDiscarded 为 NULL，每块有 GPU 分配的资源照样收回，一项不写。 */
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

   /* 9. 收回：pDiscarded 逐项回填——丢弃写 1、完好写 0、纯 CPU 写 0。 */
   {
      Fake f;
      FakeInit(&f);
      f.resolve_to[0] = 0;
      f.resolve_to[1] = 1;
      f.resolve_to[2] = Fake::NG;
      f.reclaim_discarded[1] = true;
      const void *handles[3] = { (const void *)0, (const void *)1,
                                 (const void *)2 };
      int discarded[3] = { -1, -1, -1 };

      ReclaimOutcome out = ReclaimAll(handles, discarded, 3, &fake_ops, &f);
      CHECK(out.requested == 3);
      CHECK(out.discarded == 1);
      CHECK(out.no_gpu == 1);
      CHECK(discarded[0] == 0);
      CHECK(discarded[1] == 1);
      CHECK(discarded[2] == 0);
      CHECK(f.reclaim_calls == 2);   /* 纯 CPU 资源不调资源级收回 */
   }

   /* 10. 收回：空句柄那一项写 0、记下标，其余照收回。 */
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

   if (g_failures) {
      fprintf(stderr, "d3d9offer_test: %d check(s) failed\n", g_failures);
      return 1;
   }
   printf("d3d9offer_test: PASS\n");
   return 0;
}
