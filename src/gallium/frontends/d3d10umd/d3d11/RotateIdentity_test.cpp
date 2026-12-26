/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * RotateIdentity_test.cpp --
 *    RotateIdentity.h（Rotate 真轮换的纯逻辑）的 PC 单测。
 *    只测"身份循环前移 + 销毁句柄跟着槽走"这一层——视图重指和设备状态刷新要
 *    gallium 上下文，留给上板。
 *
 *    运行时模型：每个槽的运行时资源句柄关联一块内核分配；RotateResourceIdentities
 *    时运行时把这份关联按同一方向前移（身份轮换路径是开发板实测，拷贝式路径是推断：
 *    运行时只见 DDI 调用）；驱动按某个句柄发 Deallocate2 时，运行时销毁该句柄当前
 *    关联的分配，分配的 GPU 地址随之解映射；句柄为空时按分配句柄表销毁这块分配。
 *    运行时在槽的 DestroyResource 返回后回收句柄，新槽优先复用刚回收的句柄。
 *    存活的槽持有的分配被销毁 = 之后用它的作业页错误。
 *
 *    1. 方向：[SDK: um/dxgiddi.h 的 pfnRotateResourceIdentities 注释「0 <= 1, 1 <= 2, etc.」]，
 *       X、Y、Z 轮换一次变 Y、Z、X；轮换 n 次回到原样；列表外的槽原样。
 *    2. 开发板实测的离开独占全屏序列（FLIP_DISCARD 双缓冲，句柄取自开发板日志）：
 *       两块全屏缓冲 0x40000ec0、0x40000e40 → 运行时建临时缓冲 0x40001200、拷贝、
 *       与应用缓冲互换身份、销毁临时缓冲；另一块同样经 0x40001280 → 录
 *       ClearRenderTargetView（目标是应用缓冲）→ Present1 被运行时拒绝（驱动没收到）
 *       → ClearState → ResizeBuffers 销毁两块应用缓冲。期望：录清除时应用缓冲持有
 *       的分配仍活着；每次销毁运行时销毁的分配恰是驱动放掉的那块。不录清除（q）与
 *       呈现后 Flush（f）两种同样成立。对照：轮换前换回出生身份的旧做法在同一序列
 *       下，录清除时应用缓冲持有的分配已被销毁（复现开发板的页错误）。
 *    2b. 开发板实测的再进独占全屏序列：窗口缓冲 0x40001540、0x400015c0（AFBC）→
 *       进全屏时经临时缓冲 0x400016c0、0x40001780 互换身份并销毁临时缓冲 → 全屏下
 *       ResizeBuffers 另建 0x40001800、0x40001880 → 录清除（不提交）→ 失去前台 →
 *       离开全屏时建线性临时缓冲 0x40001940、从应用缓冲拷贝，拷贝前提交录下的清除。
 *       期望：提交时应用缓冲持有的分配活着；对照：旧做法下已被销毁。另核对出错地址
 *       0x129eb200 与 21 页无效记录的算术。
 *    3. dwm 的形态与随机序列：任意子集、任意次序的轮换混着销毁，每一步都没有存活的
 *       槽持有已销毁的分配，每次 Deallocate2 用的句柄属于正在销毁的槽。
 *    4. 视频格式身份：video、平面别名与 hAllocation 跟着 resource 一起前移。
 *    5. 身份轮换做不了时的去向：空槽回错、不退回拷贝式，其余原因退回拷贝式。
 *    6. 拷贝式回退：驱动不换身份，运行时照样前移。离开全屏序列（D / q / f，进全屏后
 *       0～4 次身份轮换）离开全屏的两次轮换走拷贝式时，按运行时的前移改销毁句柄、
 *       槽销毁前忘掉本槽句柄之后，录清除时应用缓冲的分配活着、存活的槽从不持有
 *       已销毁的分配、没有 Deallocate2 打在已回收或已复用的句柄上（模型让新槽复用
 *       刚回收的句柄）、全部销毁之后没有泄漏。对照：只改句柄不忘掉时两次打在已复用
 *       的句柄上、两块分配泄漏；不改句柄时销毁临时缓冲就销毁了应用缓冲的分配。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host）。
 * 文档：D3D-PRES-FLIP
 */

#include "RotateIdentity.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define N_SLOTS 6
#define N_ALLOCS 64
#define N_HANDLES 64

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 一块分配对应一个 BO；rt 是 BO 最后一次放时交给 Deallocate2 的句柄 */
struct FakeBo {
   unsigned alloc;      /* 分配序号（g_alloc_alive 的下标） */
   unsigned hAllocation;
   void *rt;
   unsigned rt_gen;     /* 设 rt 时那个句柄的代数（g_handle_gen） */
   int birth;           /* 建出它的槽（只给旧做法的对照用） */
};

struct FakeVideo {
   FakeBo *alias0;
   unsigned hAllocation;
};

struct Slot {
   FakeBo *resource;
   unsigned hAllocation;
   FakeVideo *video;
   void *vp_hw;          /* RGA3 映射：跟着身份走 */
   void *hRTResource;
   bool alive;
   /* 运行时一侧：本槽句柄当前关联的分配 */
   unsigned rt_alloc;
};

static FakeBo g_bo[N_ALLOCS];
static FakeVideo g_vid[N_ALLOCS];
static bool g_alloc_alive[N_ALLOCS];
static unsigned g_next_alloc;
/* 运行时资源句柄池：&g_rt_handles[h] 是第 h 个句柄。运行时在槽的 DestroyResource
 * 返回后回收它的句柄，新建的槽优先复用编号最小的空闲句柄（最坏情形：已回收的值
 * 马上交给新资源）。g_handle_gen[h] 每回收一次加一，BO 记下设句柄时的代数，
 * 用来认出"打在已回收或已被复用的句柄上"的 Deallocate2。 */
static char g_rt_handles[N_HANDLES];
static bool g_handle_used[N_HANDLES];
static unsigned g_handle_gen[N_HANDLES];
static unsigned g_recycled;          /* 打在已回收或已复用句柄上的 Deallocate2 次数 */
static unsigned g_by_list;           /* 按分配句柄表销毁的次数 */

static unsigned
handle_index(const void *h)
{
   return (unsigned)((const char *)h - g_rt_handles);
}

static void *
get_rt(FakeBo *bo)
{
   return bo->rt;
}

static bool
set_rt(FakeBo *bo, void *h)
{
   bo->rt = h;
   bo->rt_gen = g_handle_gen[handle_index(h)];
   return true;
}

/* 运行时建一个槽（CreateSharedResource）：新分配，取一个空闲句柄关联它，BO 记
 * 本槽句柄 */
static void
create_slot(Slot *s, unsigned k, unsigned hAllocation, bool with_video)
{
   const unsigned a = g_next_alloc++;
   unsigned h = 0;
   while (g_handle_used[h])
      ++h;
   g_handle_used[h] = true;

   g_alloc_alive[a] = true;
   g_bo[a].alloc = a;
   g_bo[a].hAllocation = hAllocation;
   g_bo[a].birth = (int)k;
   set_rt(&g_bo[a], &g_rt_handles[h]);
   g_vid[a].alias0 = &g_bo[a];
   g_vid[a].hAllocation = hAllocation;

   s[k].resource = &g_bo[a];
   s[k].hAllocation = hAllocation;
   s[k].video = with_video ? &g_vid[a] : NULL;
   s[k].vp_hw = with_video ? NULL : &g_bo[a];   /* 映射属于这块分配 */
   s[k].hRTResource = &g_rt_handles[h];
   s[k].alive = true;
   s[k].rt_alloc = a;
}

static void
reset(void)
{
   memset(g_alloc_alive, 0, sizeof g_alloc_alive);
   memset(g_handle_used, 0, sizeof g_handle_used);
   memset(g_handle_gen, 0, sizeof g_handle_gen);
   g_next_alloc = 0;
   g_recycled = 0;
   g_by_list = 0;
}

/* 运行时的一次轮换：各槽句柄关联的分配前移（槽 i 改关联原来槽 i+1 关联的那块） */
static void
runtime_rotate(Slot *const *list, unsigned n)
{
   unsigned first = list[0]->rt_alloc;
   for (unsigned i = 0; i + 1 < n; ++i)
      list[i]->rt_alloc = list[i + 1]->rt_alloc;
   list[n - 1]->rt_alloc = first;
}

/* 驱动的 RotateIdentitiesTry（身份前移 + 销毁句柄跟着运行时前移）与运行时的同一次
 * 轮换 */
static void
rotate(Slot *const *list, unsigned n)
{
   runtime_rotate(list, n);
   d3d10umd_rot::ShiftIdentities(list, n);
   CHECK(d3d10umd_rot::FollowRuntimeRotation(list, n, get_rt, set_rt) == 0);
}

/* 拷贝式轮换（驱动不换身份，只挪内容）。运行时照样前移；follow 为真时驱动按运行时的
 * 前移改销毁句柄（现做法），为假时不改（对照）。 */
static void
copy_rotate(Slot *const *list, unsigned n, bool follow)
{
   runtime_rotate(list, n);
   if (follow)
      CHECK(d3d10umd_rot::FollowRuntimeRotation(list, n, get_rt, set_rt) == 0);
}

/* 运行时处理 BO 最后一次放的 Deallocate2。销毁句柄为空：按分配句柄表销毁这块分配。
 * 否则按句柄销毁它当前关联的分配；句柄已回收或已被新资源复用（代数对不上）时算
 * 一次误用：句柄若已交给存活的新槽，最坏情形是运行时销毁了新槽的分配（照此模拟）。 */
static unsigned
runtime_deallocate(Slot *s, const FakeBo *bo)
{
   if (bo->rt == NULL) {
      ++g_by_list;
      g_alloc_alive[bo->alloc] = false;
      return bo->alloc;
   }
   const unsigned h = handle_index(bo->rt);
   if (!g_handle_used[h] || g_handle_gen[h] != bo->rt_gen)
      ++g_recycled;
   for (unsigned i = 0; i < N_SLOTS; ++i) {
      if (s[i].alive && s[i].hRTResource == bo->rt) {
         g_alloc_alive[s[i].rt_alloc] = false;
         return s[i].rt_alloc;
      }
   }
   return N_ALLOCS;
}

/* 驱动在 DestroyResource 返回前调的"忘掉句柄"（kmod 的
 * pan_wddm_kmod_dev_forget_rt_resource）：仍以 h 为销毁句柄的 BO 改为按句柄表销毁 */
static void
forget_rt(void *h)
{
   for (unsigned a = 0; a < g_next_alloc; ++a) {
      if (g_alloc_alive[a] && g_bo[a].rt == h)
         g_bo[a].rt = NULL;
   }
}

/* 运行时在 DestroyResource 返回后回收槽的句柄 */
static void
runtime_release_slot(Slot *s, unsigned k)
{
   const unsigned h = handle_index(s[k].hRTResource);
   s[k].alive = false;
   g_handle_used[h] = false;
   ++g_handle_gen[h];
}

/* 存活的槽持有的分配都活着（GPU 用它们不会页错误） */
static bool
live_slots_valid(const Slot *s)
{
   for (unsigned i = 0; i < N_SLOTS; ++i) {
      if (s[i].alive && !g_alloc_alive[s[i].resource->alloc])
         return false;
   }
   return true;
}

/* 驱动的 DestroyResource：放掉本槽当前持有的身份（BO 按记的句柄发 Deallocate2），
 * 返回前忘掉本槽句柄；随后运行时回收句柄。身份轮换下 BO 的句柄恰是本槽的。 */
static void
destroy_slot(Slot *s, unsigned k)
{
   FakeBo *bo = s[k].resource;
   CHECK(bo->rt == s[k].hRTResource);
   CHECK(s[k].vp_hw == NULL || s[k].vp_hw == bo);   /* 映射跟着分配 */
   const unsigned destroyed = runtime_deallocate(s, bo);
   CHECK(destroyed == bo->alloc && g_recycled == 0);
   if (s[k].video)
      CHECK(s[k].video->alias0 == bo && s[k].video->hAllocation == bo->hAllocation);
   forget_rt(s[k].hRTResource);
   runtime_release_slot(s, k);
   CHECK(live_slots_valid(s));
}

/* 拷贝式轮换之后的销毁：BO 的销毁句柄可能是别的槽的或已被忘掉。forget 为假时不调
 * "忘掉句柄"（对照：上一版的做法）。运行时销毁的必须正是这块 BO 背后的分配，存活的
 * 槽持有的分配都活着。 */
static void
destroy_slot_after_copy(Slot *s, unsigned k, bool forget)
{
   FakeBo *bo = s[k].resource;
   const unsigned destroyed = runtime_deallocate(s, bo);
   if (forget)
      CHECK(destroyed == bo->alloc);
   if (forget)
      forget_rt(s[k].hRTResource);
   runtime_release_slot(s, k);
   if (forget)
      CHECK(live_slots_valid(s));
}

/* 对照：旧做法——轮换不改销毁句柄（BO 记出生槽的句柄），销毁前与持有本槽出生
 * 身份的槽互换，再放掉换回来的身份。 */
static void
old_rotate(Slot *const *list, unsigned n)
{
   runtime_rotate(list, n);
   d3d10umd_rot::ShiftIdentities(list, n);
}

static void
old_destroy_slot(Slot *s, unsigned k)
{
   for (unsigned m = 0; m < N_SLOTS; ++m) {
      if (m != k && s[m].alive && s[m].resource->birth == (int)k) {
         Slot *pair[2] = { &s[k], &s[m] };
         d3d10umd_rot::ShiftIdentities(pair, 2);
         break;
      }
   }
   (void)runtime_deallocate(s, s[k].resource);
   runtime_release_slot(s, k);
}

static void
test_direction(void)
{
   Slot s[N_SLOTS];
   reset();
   for (unsigned i = 0; i < N_SLOTS; ++i)
      create_slot(s, i, 100 + i, false);

   /* X、Y、Z -> Y、Z、X */
   Slot *list[3] = { &s[0], &s[1], &s[2] };
   rotate(list, 3);
   CHECK(s[0].resource == &g_bo[1] && s[0].hAllocation == 101);
   CHECK(s[1].resource == &g_bo[2] && s[1].hAllocation == 102);
   CHECK(s[2].resource == &g_bo[0] && s[2].hAllocation == 100);
   CHECK(s[3].resource == &g_bo[3] && s[3].hAllocation == 103);   /* 列表外不动 */
   /* 销毁句柄 = 身份所在槽的句柄 */
   CHECK(g_bo[1].rt == &g_rt_handles[0]);
   CHECK(g_bo[2].rt == &g_rt_handles[1]);
   CHECK(g_bo[0].rt == &g_rt_handles[2]);
   CHECK(g_bo[3].rt == &g_rt_handles[3]);

   /* 再两次回到原样 */
   rotate(list, 3);
   rotate(list, 3);
   for (unsigned i = 0; i < 3; ++i) {
      CHECK(s[i].resource == &g_bo[i] && s[i].hAllocation == 100 + i);
      CHECK(g_bo[i].rt == &g_rt_handles[i]);
   }

   /* n < 2 什么都不做 */
   d3d10umd_rot::ShiftIdentities(list, 1);
   d3d10umd_rot::ShiftIdentities(list, 0);
   CHECK(s[0].resource == &g_bo[0]);

   /* 没改成的槽按位回给调用方：set 失败、句柄不在本组里 */
   CHECK(d3d10umd_rot::FollowRuntimeRotation(
            list, 3, get_rt, [](FakeBo *, void *) { return false; }) == 0x7u);
   /* 读出空句柄（句柄已被忘掉、按句柄表销毁）的不改、也不算没改成 */
   CHECK(d3d10umd_rot::FollowRuntimeRotation(
            list, 3, [](FakeBo *) { return (void *)NULL; }, set_rt) == 0);
   s[1].resource->rt = &g_rt_handles[5];       /* 句柄属于组外的槽 5 */
   CHECK(d3d10umd_rot::FollowRuntimeRotation(list, 3, get_rt, set_rt) == 0x2u);
   CHECK(s[1].resource->rt == &g_rt_handles[5]);   /* 组外的句柄不改 */
   /* 槽数不在 2..32 时什么都不做 */
   CHECK(d3d10umd_rot::FollowRuntimeRotation(list, 1, get_rt, set_rt) == 0);
}

/* 拷贝式回退下的离开独占全屏序列（与 run_leave_fullscreen 相同；全屏帧正常走身份
 * 轮换，离开全屏的两次轮换退回拷贝式：驱动不换身份，运行时照样前移）。
 * follow：驱动按运行时的前移改销毁句柄；forget：槽销毁返回前忘掉本槽句柄。
 * 返回录清除时应用缓冲 A 持有的分配是否活着；*recycled 写打在已回收或已复用句柄
 * 上的 Deallocate2 次数，*leaked 写全部销毁之后还活着的分配数。 */
static bool
run_leave_fullscreen_copy(char mode, unsigned fs_presents, bool follow, bool forget,
                          unsigned *recycled, unsigned *leaked)
{
   enum { A = 0, B = 1, T = 2 };
   Slot s[N_SLOTS];
   memset(s, 0, sizeof s);
   reset();

   create_slot(s, A, 0x40000ec0u, false);
   create_slot(s, B, 0x40000e40u, false);
   Slot *chain[2] = { &s[A], &s[B] };
   for (unsigned f = 0; f < fs_presents; ++f)
      rotate(chain, 2);

   const unsigned temp_alloc[2] = { 0x40001200u, 0x40001280u };
   for (unsigned b = 0; b < 2; ++b) {
      /* 第二块临时缓冲复用第一块已回收的句柄（模型的最坏情形） */
      create_slot(s, T, temp_alloc[b], false);
      Slot *pair[2] = { b == 0 ? &s[A] : &s[B], &s[T] };
      copy_rotate(pair, 2, follow);
      destroy_slot_after_copy(s, T, forget);
   }

   bool clear_target_alive = true;
   if (mode != 'q')
      clear_target_alive = g_alloc_alive[s[A].resource->alloc];

   destroy_slot_after_copy(s, A, forget);
   destroy_slot_after_copy(s, B, forget);

   *recycled = g_recycled;
   *leaked = 0;
   for (unsigned a = 0; a < g_next_alloc; ++a)
      *leaked += g_alloc_alive[a] ? 1u : 0u;
   return clear_target_alive;
}

static void
test_copy_fallback(void)
{
   static const char modes[3] = { 'D', 'q', 'f' };
   unsigned recycled = 0, leaked = 0;

   /* 现做法：跟着前移改句柄、销毁前忘掉本槽句柄。录清除时应用缓冲的分配活着，
    * 没有 Deallocate2 打在已回收或已复用的句柄上，全部销毁之后没有泄漏的分配；
    * 应用缓冲两块按句柄表销毁 */
   for (unsigned m = 0; m < 3; ++m) {
      for (unsigned presents = 0; presents <= 4; ++presents) {
         CHECK(run_leave_fullscreen_copy(modes[m], presents, true, true, &recycled,
                                         &leaked));
         CHECK(recycled == 0 && leaked == 0 && g_by_list == 2);
      }
   }

   /* 对照一（上一版）：改句柄但不忘掉，应用缓冲最后按已回收、已被新临时缓冲复用的
    * 句柄发 Deallocate2 */
   (void)run_leave_fullscreen_copy('D', 0, true, false, &recycled, &leaked);
   CHECK(recycled == 2 && leaked == 2);

   /* 对照二：拷贝式不改销毁句柄时，销毁临时缓冲就销毁了应用缓冲持有的分配 */
   CHECK(!run_leave_fullscreen_copy('D', 0, false, false, &recycled, &leaked));
   CHECK(!run_leave_fullscreen_copy('f', 0, false, false, &recycled, &leaked));
}

/* 开发板实测的离开独占全屏序列。mode：'D' 录清除；'q' 不录；'f' 录清除并在被拒绝的
 * 呈现之后 Flush（Flush 不改变分配的生死，只让作业更早排队）。
 * fs_presents：进全屏之后的呈现次数（每次呈现之后运行时轮换一次）。
 * use_old：用旧做法（对照）。返回录清除时应用缓冲持有的分配是否活着。 */
static bool
run_leave_fullscreen(char mode, unsigned fs_presents, bool use_old)
{
   enum { A = 0, B = 1, T = 2 };   /* A、B 是交换链缓冲；T 是运行时的临时缓冲 */
   Slot s[N_SLOTS];
   memset(s, 0, sizeof s);
   reset();

   /* 进全屏之后 ResizeBuffers 建的两块 AFBC 全屏缓冲（开发板日志 hAllocation） */
   create_slot(s, A, 0x40000ec0u, false);
   create_slot(s, B, 0x40000e40u, false);
   Slot *chain[2] = { &s[A], &s[B] };
   for (unsigned f = 0; f < fs_presents; ++f) {
      if (use_old)
         old_rotate(chain, 2);
      else
         rotate(chain, 2);
   }

   /* SetFullscreenState(FALSE)：每块缓冲建一块线性临时缓冲、拷贝、互换身份、销毁
    * 临时缓冲（开发板日志 0x40001200、0x40001280） */
   const unsigned temp_alloc[2] = { 0x40001200u, 0x40001280u };
   for (unsigned b = 0; b < 2; ++b) {
      const unsigned app = b == 0 ? A : B;
      create_slot(s, T, temp_alloc[b], false);
      Slot *pair[2] = { &s[app], &s[T] };
      if (use_old) {
         old_rotate(pair, 2);
         old_destroy_slot(s, T);
      } else {
         rotate(pair, 2);
         destroy_slot(s, T);
      }
   }

   /* 录 ClearRenderTargetView（目标是 GetBuffer(0) = A）；Present1 回 0x887a0001，
    * 驱动没收到；f 时随后 Flush。录清除时 A 的分配必须活着。 */
   bool clear_target_alive = true;
   if (mode != 'q')
      clear_target_alive = g_alloc_alive[s[A].resource->alloc];

   /* ClearState，ResizeBuffers 销毁两块应用缓冲 */
   if (use_old) {
      old_destroy_slot(s, A);
      old_destroy_slot(s, B);
   } else {
      destroy_slot(s, A);
      destroy_slot(s, B);
      /* 全部销毁之后没有活着的分配：每块恰好销毁一次 */
      for (unsigned a = 0; a < g_next_alloc; ++a)
         CHECK(!g_alloc_alive[a]);
   }
   return clear_target_alive;
}

static void
test_board_leave_fullscreen(void)
{
   static const char modes[3] = { 'D', 'q', 'f' };

   for (unsigned m = 0; m < 3; ++m) {
      for (unsigned presents = 0; presents <= 4; ++presents)
         CHECK(run_leave_fullscreen(modes[m], presents, false));
   }

   /* 对照：旧做法在录清除的两种序列下，录清除时应用缓冲持有的分配已被销毁 */
   CHECK(!run_leave_fullscreen('D', 0, true));
   CHECK(!run_leave_fullscreen('f', 0, true));
   CHECK(!run_leave_fullscreen('D', 1, true));
}

/* 开发板实测的再进独占全屏、失去前台、离开全屏序列（FLIP_DISCARD 双缓冲，句柄取自
 * 开发板日志）。win_presents：进全屏之前窗口帧的轮换次数。use_old：旧做法（对照）。
 * 返回离开全屏的拷贝提交时应用缓冲 A 持有的分配是否活着。 */
static bool
run_reenter_fullscreen(unsigned win_presents, bool use_old)
{
   enum { A = 0, B = 1, T = 2, C = 3, D = 4 };
   Slot s[N_SLOTS];
   memset(s, 0, sizeof s);
   reset();

   /* 窗口下 ResizeBuffers 建的两块 AFBC 缓冲（0x818000 字节） */
   create_slot(s, A, 0x40001540u, false);
   create_slot(s, B, 0x400015c0u, false);
   Slot *chain[2] = { &s[A], &s[B] };
   for (unsigned f = 0; f < win_presents; ++f) {
      if (use_old)
         old_rotate(chain, 2);
      else
         rotate(chain, 2);
   }

   /* SetFullscreenState(TRUE)：每块缓冲建一块线性临时缓冲（0x7e9000 字节）、拷贝、
    * 互换身份、销毁临时缓冲 */
   const unsigned enter_temp[2] = { 0x400016c0u, 0x40001780u };
   for (unsigned b = 0; b < 2; ++b) {
      create_slot(s, T, enter_temp[b], false);
      Slot *pair[2] = { b == 0 ? &s[A] : &s[B], &s[T] };
      if (use_old) {
         old_rotate(pair, 2);
         old_destroy_slot(s, T);
      } else {
         rotate(pair, 2);
         destroy_slot(s, T);
      }
   }

   /* 全屏下 ResizeBuffers 另建两块 AFBC 缓冲，A、B 不销毁（开发板实测：两块线性
    * 缓冲一直活到进程结束）。之后的全屏帧与失去前台后的帧只录清除（目标 A），驱动
    * 没有收到呈现，应用上下文 3 秒内没有提交。 */
   create_slot(s, C, 0x40001800u, false);
   create_slot(s, D, 0x40001880u, false);

   /* SetFullscreenState(FALSE)：建线性临时缓冲 0x40001940、从 A 拷贝。拷贝之前
    * 驱动把录下的清除连同拷贝一起提交，此时 A 的分配必须活着。 */
   create_slot(s, T, 0x40001940u, false);
   const bool alive_at_submit = g_alloc_alive[s[A].resource->alloc];
   Slot *pair[2] = { &s[A], &s[T] };
   if (use_old) {
      old_rotate(pair, 2);
      old_destroy_slot(s, T);
      return alive_at_submit;
   }
   rotate(pair, 2);
   destroy_slot(s, T);

   /* 进程结束：其余槽逐个销毁，每块分配恰好销毁一次 */
   destroy_slot(s, B);
   destroy_slot(s, C);
   destroy_slot(s, D);
   destroy_slot(s, A);
   for (unsigned a = 0; a < g_next_alloc; ++a)
      CHECK(!g_alloc_alive[a]);
   return alive_at_submit;
}

/* 返回 AFBC 稀疏布局中第一个起点不低于 mapped_end 的超级块起点 */
static uint64_t
first_block_at_or_after(uint64_t base, uint64_t body_offset, uint64_t block_size,
                        uint64_t mapped_end)
{
   const uint64_t body = base + body_offset;
   if (mapped_end <= body)
      return body;
   return body + (mapped_end - body + block_size - 1) / block_size * block_size;
}

static void
test_board_reenter_fullscreen(void)
{
   for (unsigned presents = 0; presents <= 4; ++presents)
      CHECK(run_reenter_fullscreen(presents, false));

   /* 对照：旧做法下拷贝提交时 A 持有的分配已被销毁（复现开发板的页错误） */
   CHECK(!run_reenter_fullscreen(0, true));
   CHECK(!run_reenter_fullscreen(1, true));

   /* 开发板实测的出错地址与分页记录。A 的旧分配（1920x1080 BGRA AFBC，头 0x1fe00
    * 字节，每个 16x16 超级块 0x400 字节）原在 0x12260000；它销毁之后，新建的线性
    * 临时缓冲映射到 [0x12202000, +0x7e9000)，盖住旧地址的前段。写旧分配的第一个
    * 落在新映射之外的超级块，起点恰是出错地址 0x129eb200。所谓"84 KiB 分配"是同一
    * 次映射把页表剩余 21 项置为无效的记录，不是一块分配。 */
   const uint64_t new_base = 0x12202000u, new_size = 0x7e9000u;
   CHECK(first_block_at_or_after(0x12260000u, 0x1fe00u, 0x400u,
                                 new_base + new_size) == 0x129eb200u);
   CHECK(0x12a00000u - (new_base + new_size) == 0x15000u);
   CHECK(new_size == 7680u * 1080u);
}

static uint32_t g_rng = 0x1234567u;
static uint32_t
rnd(uint32_t bound)
{
   g_rng ^= g_rng << 13;
   g_rng ^= g_rng >> 17;
   g_rng ^= g_rng << 5;
   return g_rng % bound;
}

/* dwm 的形态（3 块缓冲每帧轮换，按各种次序销毁）与随机序列 */
static void
test_random(bool with_video)
{
   static const unsigned orders[6][3] = {
      {0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0},
   };

   for (unsigned frames = 0; frames < 8; ++frames) {
      for (unsigned o = 0; o < 6; ++o) {
         Slot s[N_SLOTS];
         memset(s, 0, sizeof s);
         reset();
         for (unsigned i = 0; i < 3; ++i)
            create_slot(s, i, 0x100 + i, with_video);
         Slot *list[3] = { &s[0], &s[1], &s[2] };
         for (unsigned f = 0; f < frames; ++f)
            rotate(list, 3);
         for (unsigned i = 0; i < 3; ++i)
            destroy_slot(s, orders[o][i]);
      }
   }

   for (unsigned round = 0; round < 2000; ++round) {
      Slot s[N_SLOTS];
      memset(s, 0, sizeof s);
      reset();
      for (unsigned i = 0; i < N_SLOTS; ++i)
         create_slot(s, i, 0x200 + i, with_video);
      unsigned alive = N_SLOTS;

      while (alive) {
         if (rnd(4) == 0) {
            unsigned pick = rnd(alive);
            for (unsigned k = 0; k < N_SLOTS; ++k) {
               if (!s[k].alive)
                  continue;
               if (pick-- == 0) {
                  destroy_slot(s, k);
                  --alive;
                  break;
               }
            }
         } else if (alive >= 2) {
            Slot *cand[N_SLOTS];
            unsigned nc = 0;
            for (unsigned k = 0; k < N_SLOTS; ++k)
               if (s[k].alive)
                  cand[nc++] = &s[k];
            for (unsigned i = nc; i > 1; --i) {   /* Fisher-Yates */
               unsigned j = rnd(i);
               Slot *t = cand[i - 1];
               cand[i - 1] = cand[j];
               cand[j] = t;
            }
            rotate(cand, 2 + rnd(nc - 1));
            CHECK(live_slots_valid(s));
            for (unsigned k = 0; k < N_SLOTS; ++k) {
               if (!s[k].alive)
                  continue;
               CHECK(s[k].resource->rt == s[k].hRTResource);
               CHECK(s[k].hAllocation == s[k].resource->hAllocation);
               CHECK(s[k].rt_alloc == s[k].resource->alloc);
               if (with_video)
                  CHECK(s[k].video && s[k].video->alias0 == s[k].resource);
            }
         }
      }
   }
}

/* 视频格式交换链：双缓冲（开发板实测句柄 0x400009c0、0x40000a40，连续 25 次与 26 次
 * 轮换）。每次轮换后 slot[0] 的 video、亮度别名与 hAllocation 指向同一块缓冲。 */
static void
test_video_identity(void)
{
   static const unsigned board_allocs[2] = { 0x400009c0u, 0x40000a40u };

   for (unsigned total_rot = 25; total_rot <= 26; ++total_rot) {
      for (unsigned rev = 0; rev < 2; ++rev) {
         Slot s[N_SLOTS];
         memset(s, 0, sizeof s);
         reset();
         create_slot(s, 0, board_allocs[0], true);
         create_slot(s, 1, board_allocs[1], true);

         Slot *list[2] = { &s[0], &s[1] };
         for (unsigned f = 0; f < total_rot; ++f) {
            const unsigned cur = f & 1u;
            CHECK(s[0].hAllocation == board_allocs[cur]);
            CHECK(s[0].video == &g_vid[cur]);
            CHECK(s[0].video->alias0 == &g_bo[cur]);
            rotate(list, 2);
         }

         const unsigned order[2] = { rev ? 1u : 0u, rev ? 0u : 1u };
         for (unsigned d = 0; d < 2; ++d)
            destroy_slot(s, order[d]);
      }
   }
}

/* 身份轮换做不了时的去向：空槽不退回拷贝式轮换（拷贝式同样拷不了），其余原因
 * 都退回；每个原因都有不同的日志名。原因按 Rotate.cpp 的判定次序逐个输入。 */
static void
test_refusal(void)
{
   using namespace d3d10umd_rot;

   CHECK(!RotateRefusalAllowsCopy(ROT_OK));
   CHECK(!RotateRefusalAllowsCopy(ROT_NULL_RESOURCE));
   for (unsigned r = ROT_SOFTWARE_SCREEN; r < ROT_REFUSAL_COUNT; ++r) {
      if (r == ROT_NULL_RESOURCE)
         continue;
      CHECK(RotateRefusalAllowsCopy((RotateRefusal)r));
   }
   for (unsigned r = ROT_OK; r < ROT_REFUSAL_COUNT; ++r) {
      const char *name = RotateRefusalName((RotateRefusal)r);
      CHECK(name != NULL && strcmp(name, "?") != 0);
      for (unsigned q = ROT_OK; q < r; ++q)
         CHECK(strcmp(name, RotateRefusalName((RotateRefusal)q)) != 0);
   }
   CHECK(strcmp(RotateRefusalName(ROT_NULL_RESOURCE), "null resource") == 0);
   CHECK(strcmp(RotateRefusalName(ROT_REFUSAL_COUNT), "?") == 0);
}

int
main(void)
{
   test_direction();
   test_board_leave_fullscreen();
   test_copy_fallback();
   test_board_reenter_fullscreen();
   test_random(false);
   test_random(true);
   test_video_identity();
   test_refusal();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_rotate_identity: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("d3d10umd_rotate_identity: all passed\n");
   return 0;
}
