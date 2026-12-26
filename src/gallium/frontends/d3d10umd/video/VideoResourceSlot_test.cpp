/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoResourceSlot_test.cpp --
 *    VideoResourceSlot.h（视频格式资源的槽与平面别名的引用管理）的电脑单测。
 *
 *    1. 槽的清零：运行时交来的槽内容未定。开发板的日志没有记录槽的原始内容，
 *       所以按未定内容的四种取值各输入一遍：全 0x00、全 0xCD、全 0xFF、上一个
 *       对象销毁后留在同一块内存里的内容（so_target 指向已销毁的对象，views
 *       指向别处，tiled、tile_pool 为真）。挂好之后，销毁的通用路径要读的字段
 *       都必须是空值。
 *    2. 引用成对：按"建资源、另一台设备打开共享表面、建解码输出视图、解码、
 *       拷贝、销毁视图、销毁打开的资源、销毁建方的资源、销毁设备"的次序，
 *       逐步核对每个平面别名的计数；打开方销毁前后建方的计数不变，全部销毁
 *       之后每个别名恰好销毁一次，没有计数减到 -1。
 *    3. 单平面格式（YUY2、AYUV）只有亮度别名；同一块槽内存反复建、毁。
 *    4. 失败收尾时分配由谁收回（UnwindReleaseOf）：建方、Lock 暂存、打开方三种
 *       建法，已导入 0、1、2 个别名与全部导入之后失败，逐格计假的 Deallocate
 *       次数：本进程建的分配恰好一次，借来的分配零次。
 *
 *    销毁的通用路径在这里按 Resource.cpp 的 DestroyResource 的次序模拟：
 *    so_target 非空就减一次引用、views 非空就摘视图、tiled 或 tile_pool 为真
 *    就走平铺的收尾，然后放视频私有区与槽的 resource。销毁放掉的是槽当前持有
 *    的身份（轮换之后不换回）。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（只在 x64 主机上运行）。
 * 文档：VID-D11V-FMT
 */

#include "VideoResourceSlot.h"
#include "RotateIdentity.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks;
static int g_failures;

#define CHECK(cond) \
   do { \
      ++g_checks; \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 带引用计数的对象：平面别名与流输出目标都用它。 */
struct Plane {
   int count;
   int destroyed;
};

/* 计数减到 -1 的次数：驱动里对应 u_inlines.h 的断言 count != -1。 */
static int g_underflows;

/* 语义同 pipe_resource_reference。 */
static void
plane_ref(Plane **dst, Plane *src)
{
   if (*dst == src)
      return;
   if (src)
      src->count++;
   if (*dst) {
      (*dst)->count--;
      if ((*dst)->count == -1)
         g_underflows++;
      if ((*dst)->count == 0)
         (*dst)->destroyed++;
   }
   *dst = src;
}

struct Video {
   Plane *alias[2];
   Plane *packed422;
   unsigned hAllocation;
};

/* 字段与 State.h 的 Resource 中销毁路径要读的字段一一对应。 */
struct Slot {
   unsigned Format;
   unsigned NumSubResources;
   bool buffer;
   Plane *resource;
   void *vp_hw;
   void **transfers;
   Plane *so_target;
   void *hRTResource;
   bool shared;
   unsigned hAllocation;
   void *views;
   bool cpu_invisible;
   bool tiled;
   bool tile_pool;
   void *tiled_state;
   Video *video;
};

/* 导入一个平面别名：回来时带一次引用。 */
static void
plane_import(Plane *p)
{
   p->count = 1;
   p->destroyed = 0;
}

/* 销毁的通用路径读到的字段都是空值。 */
static void
check_slot_clean(const Slot *s)
{
   CHECK(s->so_target == NULL);
   CHECK(s->views == NULL);
   CHECK(!s->tiled);
   CHECK(!s->tile_pool);
   CHECK(s->tiled_state == NULL);
   CHECK(!s->cpu_invisible);
   CHECK(s->hRTResource == NULL);
   CHECK(s->transfers == NULL);
}

/* 销毁，次序同 DestroyResource。返回走到不该走的分支的次数。 */
static int
slot_destroy(Slot *s)
{
   int wrong = 0;

   if (s->so_target) {
      wrong++;
      plane_ref(&s->so_target, NULL);
   }
   if (s->views)
      wrong++;

   Video *v = d3d10umd_vidres::SlotDetach(s, plane_ref);
   (void)v;

   if (s->tiled || s->tile_pool)
      wrong++;

   plane_ref(&s->resource, NULL);
   return wrong;
}

/* 上一个对象销毁后留在槽内存里的内容：so_target 指向已销毁的对象（计数 0），
 * 其余指针指向别处，平铺标志为真。 */
static Plane g_dead_target;
static int g_some_view;

static void
fill_stale(Slot *s)
{
   memset(s, 0, sizeof *s);
   g_dead_target.count = 0;
   g_dead_target.destroyed = 1;
   s->so_target = &g_dead_target;
   s->views = &g_some_view;
   s->tiled = true;
   s->tile_pool = true;
   s->cpu_invisible = true;
   s->tiled_state = &g_some_view;
   s->hRTResource = &g_some_view;
   s->transfers = (void **)&g_some_view;
   s->video = (Video *)&g_some_view;
   s->resource = &g_dead_target;
}

enum Fill { FILL_ZERO, FILL_CD, FILL_FF, FILL_STALE, FILL_COUNT };

static void
fill_slot(Slot *s, enum Fill fill)
{
   switch (fill) {
   case FILL_ZERO: memset(s, 0x00, sizeof *s); break;
   case FILL_CD:   memset(s, 0xCD, sizeof *s); break;
   case FILL_FF:   memset(s, 0xFF, sizeof *s); break;
   default:        fill_stale(s); break;
   }
}

/* 1：四种未定内容上挂两个平面，槽是干净的，销毁不走错分支、不下溢。 */
static void
test_attach_cleans_slot(void)
{
   for (int fill = 0; fill < FILL_COUNT; fill++) {
      Slot s;
      Video v;
      Plane luma, chroma;
      Plane *planes[2] = { &luma, &chroma };

      fill_slot(&s, (enum Fill)fill);
      memset(&v, 0xCD, sizeof v);
      plane_import(&luma);
      plane_import(&chroma);
      g_underflows = 0;

      d3d10umd_vidres::SlotAttach(&s, &v, planes, 2u, plane_ref);

      check_slot_clean(&s);
      CHECK(s.video == &v);
      CHECK(s.resource == &luma);
      CHECK(v.alias[0] == &luma);
      CHECK(v.alias[1] == &chroma);
      CHECK(luma.count == 2);
      CHECK(chroma.count == 1);

      CHECK(slot_destroy(&s) == 0);
      CHECK(g_underflows == 0);
      CHECK(g_dead_target.count == 0);
      CHECK(luma.count == 0 && luma.destroyed == 1);
      CHECK(chroma.count == 0 && chroma.destroyed == 1);
      CHECK(s.video == NULL);
      CHECK(s.resource == NULL);
   }
}

/* 解码输出视图：只记槽与层范围，不加引用。 */
struct OutputView {
   Slot *res;
   unsigned first_slice;
   unsigned slice_count;
};

/* 一个批次引用一份资源的各平面，flush 时放掉。 */
static void
batch_use_and_flush(Video *v)
{
   Plane *held[2] = { NULL, NULL };
   for (int p = 0; p < 2; p++)
      plane_ref(&held[p], v->alias[p]);
   for (int p = 0; p < 2; p++)
      plane_ref(&held[p], NULL);
}

/* 2：两台设备的整个次序。建方与打开方各自导入，pipe 资源是两组不同的对象。 */
static void
test_shared_open_sequence(void)
{
   for (int fill = 0; fill < FILL_COUNT; fill++) {
      Slot created, opened;
      Video cv, ov;
      Plane c_luma, c_chroma, o_luma, o_chroma;
      Plane *c_planes[2] = { &c_luma, &c_chroma };
      Plane *o_planes[2] = { &o_luma, &o_chroma };

      g_underflows = 0;

      /* 解码的设备建资源 */
      fill_slot(&created, (enum Fill)fill);
      plane_import(&c_luma);
      plane_import(&c_chroma);
      d3d10umd_vidres::SlotAttach(&created, &cv, c_planes, 2u, plane_ref);
      CHECK(c_luma.count == 2 && c_chroma.count == 1);

      /* 第二台设备打开共享表面 */
      fill_slot(&opened, (enum Fill)fill);
      plane_import(&o_luma);
      plane_import(&o_chroma);
      d3d10umd_vidres::SlotAttach(&opened, &ov, o_planes, 2u, plane_ref);
      check_slot_clean(&opened);
      CHECK(o_luma.count == 2 && o_chroma.count == 1);
      CHECK(c_luma.count == 2 && c_chroma.count == 1);

      /* 建解码输出视图 */
      OutputView view = { &created, 0u, 1u };
      CHECK(c_luma.count == 2 && c_chroma.count == 1);

      /* 解码一帧，读回 */
      batch_use_and_flush(view.res->video);
      CHECK(c_luma.count == 2 && c_chroma.count == 1);

      /* 第二台设备把打开的表面拷到暂存 */
      batch_use_and_flush(&ov);
      CHECK(o_luma.count == 2 && o_chroma.count == 1);

      /* 第二台设备销毁打开的资源，随后销毁设备 */
      CHECK(slot_destroy(&opened) == 0);
      CHECK(o_luma.count == 0 && o_luma.destroyed == 1);
      CHECK(o_chroma.count == 0 && o_chroma.destroyed == 1);
      CHECK(c_luma.count == 2 && c_chroma.count == 1);
      CHECK(c_luma.destroyed == 0 && c_chroma.destroyed == 0);

      /* 销毁视图，再销毁建方的资源与设备 */
      view.res = NULL;
      CHECK(c_luma.count == 2 && c_chroma.count == 1);
      CHECK(slot_destroy(&created) == 0);
      CHECK(c_luma.count == 0 && c_luma.destroyed == 1);
      CHECK(c_chroma.count == 0 && c_chroma.destroyed == 1);

      CHECK(g_underflows == 0);
   }
}

/* 3：单平面格式，同一块槽内存反复建、毁；每一轮从上一轮留下的内容开始。 */
static void
test_single_plane_reuse(void)
{
   Slot s;
   fill_slot(&s, FILL_STALE);
   g_underflows = 0;

   for (int round = 0; round < 64; round++) {
      Video v;
      Plane packed;
      Plane *planes[1] = { &packed };

      memset(&v, 0xFF, sizeof v);
      plane_import(&packed);
      d3d10umd_vidres::SlotAttach(&s, &v, planes, 1u, plane_ref);

      check_slot_clean(&s);
      CHECK(v.alias[0] == &packed);
      CHECK(v.alias[1] == NULL);
      CHECK(packed.count == 2);

      CHECK(slot_destroy(&s) == 0);
      CHECK(packed.count == 0 && packed.destroyed == 1);

      /* 下一轮之前把上一个对象的遗留写回去 */
      if (round & 1)
         fill_slot(&s, FILL_STALE);
   }
   CHECK(g_underflows == 0);
}

/* 没有视频私有区的槽：SlotDetach 什么都不做。 */
static void
test_detach_without_video(void)
{
   Slot s;
   memset(&s, 0, sizeof s);
   CHECK(d3d10umd_vidres::SlotDetach(&s, plane_ref) == NULL);
   CHECK(s.resource == NULL);
}

/* 4：失败收尾时分配由谁收回（UnwindReleaseOf），按三种建法逐格计销毁次数。
 *
 * 模型：一份分配，要导入 planned 个别名，第 fail_at 个导入失败，之后不再导入。
 * 失败的那一次不持有分配：panfrost 布局核对拒绝时 BO 没有建；BO 已建、GPU VA
 * 映射失败时 gallium 先交还归属再放（由 pan_wddm_kmod_bo_import_test 的放弃归属
 * 一组核），kmod 都不因它销毁。导入成功的自有别名在最后一次放时由
 * kmod 销毁分配一次（假的 Deallocate 计数加 1）；前端按 UnwindReleaseOf 的结论
 * 显式收回时再加 1。建方（带 hRTResource）与 Lock 暂存（按分配句柄）是本进程
 * 建的分配，期望恰好销毁一次；打开方借来的分配期望一次都不销毁。 */
struct UnwindCase {
   bool     owned;
   unsigned planned;     /* 要导入的别名个数（平面、紧凑区、全宽取样） */
   unsigned fail_at;     /* 第几个导入失败（0 起）；等于 planned 表示都成功、之后的一步失败 */
};

static unsigned
unwind_deallocations(const UnwindCase &c)
{
   unsigned imported = c.fail_at < c.planned ? c.fail_at : c.planned;
   unsigned deallocs = 0;

   /* 放已导入的别名：自有导入的最后一次放由 kmod 销毁一次 */
   if (c.owned && imported > 0)
      deallocs++;

   const d3d10umd_vidres::UnwindRelease r =
      d3d10umd_vidres::UnwindReleaseOf(c.owned, imported);
   if (r == d3d10umd_vidres::UNWIND_FRONTEND_RELEASES)
      deallocs++;
   return deallocs;
}

static void
test_unwind_release(void)
{
   using d3d10umd_vidres::UnwindReleaseOf;

   /* 逐格：归属 × 已导入 0、1、2 个 */
   CHECK(UnwindReleaseOf(true, 0) == d3d10umd_vidres::UNWIND_FRONTEND_RELEASES);
   CHECK(UnwindReleaseOf(true, 1) == d3d10umd_vidres::UNWIND_KMOD_RELEASES);
   CHECK(UnwindReleaseOf(true, 2) == d3d10umd_vidres::UNWIND_KMOD_RELEASES);
   CHECK(UnwindReleaseOf(false, 0) == d3d10umd_vidres::UNWIND_NOT_OURS);
   CHECK(UnwindReleaseOf(false, 1) == d3d10umd_vidres::UNWIND_NOT_OURS);
   CHECK(UnwindReleaseOf(false, 2) == d3d10umd_vidres::UNWIND_NOT_OURS);

   /* 三种建法：建方与暂存为 owned，打开方不是；NV12 两个平面加两个紧凑区、
    * YUY2 一个平面加全宽取样别名。失败点取 0、1、2 与全部成功之后。 */
   const bool owners[3] = { true, true, false };   /* 建方、暂存、打开方 */
   const unsigned planned[2] = { 4u, 2u };
   for (unsigned who = 0; who < 3; who++) {
      for (unsigned f = 0; f < 2; f++) {
         for (unsigned fail_at = 0; fail_at <= 2u; fail_at++) {
            UnwindCase c = { owners[who], planned[f], fail_at };
            CHECK(unwind_deallocations(c) == (owners[who] ? 1u : 0u));
         }
         UnwindCase all = { owners[who], planned[f], planned[f] };
         CHECK(unwind_deallocations(all) == (owners[who] ? 1u : 0u));
      }
   }
}

/* 5：双缓冲 YUV 交换链连续轮换（开发板实测句柄 0x400009c0、0x40000a40，overlay=25 帧与偶数
 * 26 帧）。输出视图固定挂在 slot[0] 上，每帧解析 slot[0]->video 的亮度、色度与 packed422
 * 别名：每次轮换后都指向当前要呈现的那块缓冲，绝不固定在同一块；奇偶次轮换后按 DestroyResource
 * 次序直接 SlotDetach 槽当前持有的身份（不换回），每个别名的引用计数成对归零、无下溢。 */
static void
test_yuv_swapchain_rotation(void)
{
   static const unsigned board_allocs[2] = { 0x400009c0u, 0x40000a40u };

   /* NV12 双平面交换链 */
   for (unsigned frames = 25; frames <= 26; ++frames) {
      for (unsigned rev = 0; rev < 2; ++rev) {
         Slot s[2];
         Video v[2];
         Plane luma[2], chroma[2];
         unsigned wrote[2] = { 0u, 0u };

         g_underflows = 0;
         for (unsigned i = 0; i < 2; ++i) {
            Plane *planes[2] = { &luma[i], &chroma[i] };
            fill_slot(&s[i], FILL_STALE);
            memset(&v[i], 0, sizeof v[i]);
            v[i].hAllocation = board_allocs[i];
            plane_import(&luma[i]);
            plane_import(&chroma[i]);
            d3d10umd_vidres::SlotAttach(&s[i], &v[i], planes, 2u, plane_ref);
            s[i].hAllocation = board_allocs[i];
            s[i].shared = true;
         }

         /* 模拟挂在 slot[0] 上的持久视频处理器输出视图（缓存当前两平面的引用） */
         Plane *view_surf[2] = { NULL, NULL };
         Slot *rot_list[2] = { &s[0], &s[1] };

         for (unsigned f = 0; f < frames; ++f) {
            const unsigned cur = f & 1u;

            /* 每次 VideoProcessorBlt 取 slot[0]->video->alias[p] 刷新输出视图 */
            CHECK(s[0].video == &v[cur]);
            CHECK(s[0].hAllocation == board_allocs[cur]);
            CHECK(s[0].video->alias[0] == &luma[cur]);
            CHECK(s[0].video->alias[1] == &chroma[cur]);
            if (view_surf[0] != s[0].video->alias[0] ||
                view_surf[1] != s[0].video->alias[1]) {
               plane_ref(&view_surf[0], s[0].video->alias[0]);
               plane_ref(&view_surf[1], s[0].video->alias[1]);
            }
            CHECK(view_surf[0] == &luma[cur] && view_surf[1] == &chroma[cur]);
            batch_use_and_flush(s[0].video);
            wrote[cur]++;

            /* Present 提交 slot[0].hAllocation 后调 RotateResourceIdentities */
            d3d10umd_rot::ShiftIdentities(rot_list, 2);
         }

         /* 两块缓冲均被写入，不存在第二块缓冲始终未写的情况 */
         CHECK(wrote[0] >= 12u && wrote[1] >= 12u && wrote[0] + wrote[1] == frames);

         /* 先销毁输出视图，再按 {0,1} 或 {1,0} 次序销毁两个交换链槽 */
         plane_ref(&view_surf[0], NULL);
         plane_ref(&view_surf[1], NULL);

         const unsigned order[2] = { rev ? 1u : 0u, rev ? 0u : 1u };
         for (unsigned d = 0; d < 2; ++d) {
            const unsigned k = order[d];
            /* 槽当前持有的身份：frames 次轮换之后槽 i 持有 (i + frames) % 2 */
            const unsigned j = (k + frames) & 1u;
            CHECK(s[k].video == &v[j]);
            CHECK(s[k].hAllocation == board_allocs[j]);
            CHECK(s[k].resource == &luma[j]);
            CHECK(luma[j].count == 2 && chroma[j].count == 1);

            Video *detached = d3d10umd_vidres::SlotDetach(&s[k], plane_ref);
            CHECK(detached == &v[j]);
            CHECK(luma[j].count == 1 && chroma[j].count == 0 && chroma[j].destroyed == 1);
            plane_ref(&s[k].resource, NULL);
            CHECK(luma[j].count == 0 && luma[j].destroyed == 1);
         }
         CHECK(g_underflows == 0);
      }
   }

   /* YUY2 单平面 + packed422 全宽取样别名双缓冲交换链 */
   {
      Slot s[2];
      Video v[2];
      Plane base[2], packed[2];

      g_underflows = 0;
      for (unsigned i = 0; i < 2; ++i) {
         Plane *planes[1] = { &base[i] };
         fill_slot(&s[i], FILL_ZERO);
         memset(&v[i], 0, sizeof v[i]);
         v[i].hAllocation = board_allocs[i];
         plane_import(&base[i]);
         plane_import(&packed[i]);
         v[i].packed422 = &packed[i];
         d3d10umd_vidres::SlotAttach(&s[i], &v[i], planes, 1u, plane_ref);
         s[i].hAllocation = board_allocs[i];
      }

      Slot *rot_list[2] = { &s[0], &s[1] };
      for (unsigned f = 0; f < 10; ++f) {
         const unsigned cur = f & 1u;
         CHECK(s[0].video == &v[cur]);
         CHECK(s[0].video->alias[0] == &base[cur]);
         CHECK(s[0].video->packed422 == &packed[cur]);
         CHECK(s[0].hAllocation == board_allocs[cur]);
         d3d10umd_rot::ShiftIdentities(rot_list, 2);
      }

      for (unsigned k = 0; k < 2; ++k) {
         /* 10 次轮换之后槽 k 持有它自己建出来的身份；放掉的是槽当前持有的那份 */
         const unsigned j = (k + 10u) & 1u;
         CHECK(s[k].video == &v[j]);
         plane_ref(&s[k].video->packed422, NULL);
         (void)d3d10umd_vidres::SlotDetach(&s[k], plane_ref);
         plane_ref(&s[k].resource, NULL);
         CHECK(base[j].count == 0 && base[j].destroyed == 1);
         CHECK(packed[j].count == 0 && packed[j].destroyed == 1);
      }
      CHECK(g_underflows == 0);
   }
}

int
main(void)
{
   test_attach_cleans_slot();
   test_shared_open_sequence();
   test_single_plane_reuse();
   test_detach_without_video();
   test_unwind_release();
   test_yuv_swapchain_rotation();

   printf("VideoResourceSlot_test: %d checks, %d failures\n", g_checks,
          g_failures);
   return g_failures ? 1 : 0;
}
