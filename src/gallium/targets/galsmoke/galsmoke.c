/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * galsmoke——第一个在开发板上运行 gallium panfrost 的工具。
 * 用法：galsmoke [-Mode screen|context|clear|blit|fault] [-Repeat <N>] [-Timeout <ms>]（缺省 context、1 轮、5000 ms）
 *       clear|blit|fault 与 -Repeat（只配 clear|blit：每轮新建 / 销毁资源，走 BO 缓存复用）。
 * 步骤：kmod_dev → driconf → screen_create → screen_info →（context 模式）context_create
 *       → flush → fence_finish → context_destroy → screen_destroy → driconf_cleanup
 *       clear|blit 把 flush 起换成每轮 resource_create → clear →（blit）→ flush → fence_finish → map_read → compare；
 *       fault 同 clear，多一步 inject（RT 基址指到没映射的 VA）、末尾 device_state（读 VM fence 看设备丢失）。
 * 输出：每步 "step <名> ok|fail <详情>"（首轮之后只打失败步）；每轮一行 "round <i> ok|fail …"；
 *       末行 "RESULT PASS [fault_observed]" / "RESULT INFO fault_unconfirmed" / "RESULT FAIL step=<名>"。
 * 退出码：0 通过、1 某步失败、2 看门狗超时（"RESULT FAIL step=<卡住的步> timeout"）、3 INFO。
 * 看门狗：csf_cleanup_context 对上下文 fence 是无限等待，非 TDR 的故障会让点永远不到
 * 而挂死；主流程放工作线程，主线程每 -Timeout 毫秒看一次，一步都没打才报超时。本工具不新增 GPU 等待路径。
 */
// 文档：CMP-RCL-PROBE
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "util/driconf.h"
#include "util/u_inlines.h"
#include "util/xmlconfig.h"
#include "lib/kmod/pan_wddm_kmod.h"
#include "panfrost/drm/panfrost_drm_public.h"
#include "panfrost/pan_resource.h"   /* pan_resource()->plane.base：故障注入改的 GPU 基址 */
#include "panfrost/pan_fence.h"      /* struct pipe_fence_handle：读 VM fence 的当前值 */

/* panfrost 的 driconf：照 drm_helper.h 的 pan_driconf（缺它 driQueryOption* assert 或 core mask 读成 0） */
static const driOptionDescription pan_driconf[] = {
#include "panfrost/driinfo_panfrost.h"
};

static const char *volatile g_step = "init";   /* 看门狗报"卡住的步" */
static const char *volatile g_fail;            /* 第一个失败的步 */
static unsigned g_timeout_ms = 5000, g_repeat = 1;
enum { M_SCREEN, M_CONTEXT, M_CLEAR, M_BLIT, M_FAULT };
static const char *const k_mode[] = {"screen", "context", "clear", "blit", "fault"};
static int g_mode = M_CONTEXT;
static volatile LONG g_progress;               /* 每打一步 +1：看门狗据此判"无进展" */
static bool g_quiet;                           /* 首轮之后不打成功步 */
static const char *g_info, *g_note;            /* RESULT INFO <g_info>（退出码 3） / RESULT PASS<g_note>（带前导空格） */
static char g_why[200];                        /* 本轮像素不符的详情，round 行引用 */
static uint64_t g_va;                          /* 本轮 RT 的 GPU VA，round 行打出来看 BO 缓存复用 */

/* 输出一步的结果；失败时记下步名 */
static bool PRINTFLIKE(2, 3)
report(bool ok, const char *fmt, ...)
{
   va_list ap;

   InterlockedIncrement(&g_progress);
   if (ok && g_quiet)
      return true;
   printf("step %s %s ", g_step, ok ? "ok" : "fail");
   va_start(ap, fmt);
   vprintf(fmt, ap);
   va_end(ap);
   printf("\n");
   fflush(stdout);
   if (!ok && !g_fail)
      g_fail = g_step;
   return ok;
}

#define FAIL(...) do { report(false, __VA_ARGS__); goto out; } while (0)
#define DESTROY(step, call) do { g_step = (step); call; report(true, "ok"); } while (0)

/* 每轮每个 k 一个已知色（B8G8R8A8 字，A=ff）；相邻轮、不同 k 的各通道都差 > 1，旧值（上一轮的色）因此认得出 */
static uint32_t
color(unsigned i, unsigned k)
{
   return 0xff000000u | ((i * 53 + k * 101 + 40) & 255) << 16 | ((i * 97 + k * 59 + 90) & 255) << 8 |
          ((i * 31 + k * 173 + 200) & 255);
}

static bool
near_px(uint32_t a, uint32_t b)   /* 每通道容差 ±1 */
{
   for (unsigned s = 0; s < 32; s += 8)
      if (abs((int)(a >> s & 255) - (int)(b >> s & 255)) > 1)
         return false;
   return true;
}

static struct pipe_resource *
make_res(struct pipe_screen *s, unsigned w, unsigned h, unsigned extra_bind)
{
   struct pipe_resource t = {.target = PIPE_TEXTURE_2D, .format = PIPE_FORMAT_B8G8R8A8_UNORM, .width0 = w,
                             .height0 = h, .depth0 = 1, .array_size = 1,
                             .bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW | extra_bind};

   return s->resource_create(s, &t);
}

/* panfrost 的 clear_render_target 走 u_blitter 画矩形（pan_resource.c），是 GPU 作业，不是 CPU 回退 */
static void
clear(struct pipe_context *p, struct pipe_resource *r, uint32_t c)
{
   struct pipe_surface surf = {.format = r->format, .texture = r};
   union pipe_color_union col = {.f = {(c >> 16 & 255) / 255.f, (c >> 8 & 255) / 255.f, (c & 255) / 255.f, 1.f}};

   p->clear_render_target(p, &surf, &col, 0, 0, r->width0, r->height0, false);
}

static bool
sync(struct pipe_screen *s, struct pipe_context *p, struct pipe_fence_handle **f)
{
   g_step = "flush";   /* 空 flush 拿 fence = 最后一批的信号点 */
   p->flush(p, f, 0);
   if (!report(*f != NULL, "%s", *f ? "got fence" : "no fence"))
      return false;
   g_step = "fence_finish";   /* 用 -Timeout 的一半（ns），给下面的销毁留余量 */
   return report(s->fence_finish(s, NULL, *f, (uint64_t)g_timeout_ms * 500000ull), "timeout=%u ms", g_timeout_ms / 2);
}

/* 读回 r 逐像素比 want（±1）：0 全对，1 有错，2 接口失败；alt = 最后一次写没落地时会看到的旧值 */
static int
check(struct pipe_context *p, struct pipe_resource *r, uint32_t want, uint32_t alt)
{
   struct pipe_transfer *xf = NULL;
   unsigned w = r->width0, h = r->height0, bad = 0, zero = 0, nalt = 0, bx = 0, by = 0;
   uint32_t first = 0, v;
   const uint32_t *m;

   g_step = "map_read";   /* texture_map 自己会 flush 写者、等 BO（AFBC 先 GPU blit 到线性 staging），不是本工具加的等待 */
   m = pipe_texture_map(p, r, 0, 0, PIPE_MAP_READ, 0, 0, w, h, &xf);
   if (!report(m != NULL, "texture_map returned %s stride=%u", m ? "ptr" : "NULL", xf ? xf->stride : 0))
      return 2;
   g_step = "compare";
   for (unsigned y = 0; y < h; y++)
      for (unsigned x = 0; x < w; x++) {
         v = ((const uint32_t *)((const uint8_t *)m + (size_t)y * xf->stride))[x];
         if (near_px(v, want))
            continue;
         if (!bad++)
            bx = x, by = y, first = v;
         zero += v == 0;
         nalt += near_px(v, alt);
      }
   snprintf(g_why, sizeof(g_why), "bad=%u/%u first=(%u,%u) got=%08x want=%08x zero=%u alt=%08x(n=%u) px0..3=%08x %08x %08x %08x",
            bad, w * h, bx, by, first, want, zero, alt, nalt, m[0], m[1], m[2], m[3]);
   report(!bad, "%s", bad ? g_why : "all match");
   pipe_texture_unmap(p, xf);
   return bad != 0;
}

/*
 * 一轮。clear：清 B(256²) 读回；blit：B 清 Y、A(128²) 清 X，A 缩放拷到 B，读回应全是 X（B 线性：读回不经 staging）；
 * fault：B 线性，GPU 基址指到 2^46，fence_finish 后读 VM fence，UINT64_MAX 或 < 等待点 = 设备丢失（为什么没人会拿到 2^46：报告 §2）。
 * 返回 0 通过、1 像素不符（继续下一轮）、2 接口失败。
 */
static int
round_once(struct pipe_screen *s, struct pipe_context *p, unsigned i)
{
   bool blit = g_mode == M_BLIT, fault = g_mode == M_FAULT, lost;
   struct pipe_resource *a = NULL, *b;
   struct pipe_fence_handle *f = NULL;
   uint64_t val;
   int rc = 2;

   g_step = "resource_create";
   b = make_res(s, 256, 256, blit || fault ? PIPE_BIND_LINEAR : 0);
   a = blit ? make_res(s, 128, 128, 0) : NULL;
   g_va = b ? pan_resource(b)->plane.base : 0;
   if (!report(b && (a || !blit), "dst va=0x%llx", g_va))
      goto out;
   if (fault) {
      g_step = "inject";
      pan_resource(b)->plane.base = 1ull << 46;
      report(true, "plane.base 0x%llx -> 0x%llx (never mapped)", g_va, 1ull << 46);
   }
   g_step = "clear";
   clear(p, b, color(i, blit));
   if (a) {
      struct pipe_blit_info bi = {
         .src = {.resource = a, .format = a->format, .box = {.width = 128, .height = 128, .depth = 1}},
         .dst = {.resource = b, .format = b->format, .box = {.width = 256, .height = 256, .depth = 1}},
         .mask = PIPE_MASK_RGBA, .filter = PIPE_TEX_FILTER_NEAREST,
      };

      clear(p, a, color(i, 0));
      g_step = "blit";   /* 尺寸不同：走 u_blitter 画矩形；panfrost_blit 前后各 flush_all_batches */
      p->blit(p, &bi);
   }
   report(true, "queued");
   if (!sync(s, p, &f))
      goto out;
   if (fault) {
      g_step = "device_state";   /* 读 VM fence（不等）：UINT64_MAX = TDR 饱和，< 等待点 = fence_finish 走了 -ENODEV（pan_fence.c） */
      val = pan_wddm_fence_read(&f->fence);
      lost = val == UINT64_MAX || val < f->point;
      report(true, "vm fence value=0x%llx point=0x%llx lost=%d", val, f->point, lost);
      g_note = lost ? " fault_observed" : NULL;
      g_info = lost ? NULL : "fault_unconfirmed";
      rc = 0;
   } else {
      rc = check(p, b, color(i, 0), blit ? color(i, 1) : i ? color(i - 1, 0) : 0);
   }
out:
   if (fault && b)
      pan_resource(b)->plane.base = g_va;   /* 还原基址再销毁 */
   if (f)
      s->fence_reference(s, &f, NULL);
   pipe_resource_reference(&a, NULL);
   pipe_resource_reference(&b, NULL);
   return rc;
}

static void
rounds(struct pipe_screen *s, struct pipe_context *p)
{
   unsigned i = 0, failed = 0;
   int rc;

   do {
      DWORD t0 = GetTickCount();

      g_quiet = i > 0;
      g_why[0] = 0;
      rc = round_once(s, p, i);
      g_quiet = false;
      printf("round %u %s (%lu ms) va=0x%llx %s\n", i++, rc ? "fail" : "ok", GetTickCount() - t0, g_va, rc ? g_why : "");
      fflush(stdout);
      failed += rc != 0;
   } while (i < g_repeat && rc != 2);   /* 接口层失败（无法创建 / 等不到 / 映射不了）后面的轮只会重复同一个错 */
   printf("summary rounds=%u failed=%u\n", i, failed);
}

static DWORD WINAPI
run(LPVOID unused)
{
   driOptionCache info = {0}, cache = {0};
   struct pipe_screen_config cfg = {0};
   struct pipe_screen *screen = NULL;
   struct pipe_context *pipe = NULL;
   struct pipe_fence_handle *fence = NULL;
   struct pan_kmod_dev *kdev;
   const char *name, *vendor, *dvendor;

   /* luid=0 自枚举，取第一个本驱动适配器（开发板单适配器）；allocator=NULL 走缺省 */
   g_step = "kmod_dev";
   kdev = pan_wddm_kmod_dev_create(0, 0, NULL);
   if (!kdev)
      FAIL("no usable WDDM adapter (see stderr)");
   report(true, "luid=0x%llx gpu_id=0x%x",
          (unsigned long long)pan_wddm_kmod_dev_get_luid64(kdev), kdev->props.gpu_id);

   /* info 描述选项、cache 由建屏里的 driParseConfigFiles 填；都归本工具，screen 毁后才释放 */
   g_step = "driconf";
   driParseOptionInfo(&info, pan_driconf, ARRAY_SIZE(pan_driconf));
   cfg.options = &cache;
   cfg.options_info = &info;
   if (!report(info.info != NULL, "options=%u", (unsigned)ARRAY_SIZE(pan_driconf))) {
      pan_kmod_dev_destroy(kdev);   /* 还没交给 screen，自己毁 */
      goto out;
   }

   /* kdev 一经传入即归 screen，成败都由 gallium 处理，之后不再碰 */
   g_step = "screen_create";
   screen = panfrost_wddm_screen_create(kdev, &cfg);
   if (!screen)
      FAIL("returned NULL (kmod dev already destroyed by gallium)");
   report(true, "kmod dev now owned by the screen");

   g_step = "screen_info";
   name = screen->get_name(screen);
   vendor = screen->get_vendor(screen);
   dvendor = screen->get_device_vendor(screen);
   if (!report(name && vendor && dvendor, "name=\"%s\" vendor=\"%s\" device_vendor=\"%s\"",
               name ? name : "(null)", vendor ? vendor : "(null)", dvendor ? dvendor : "(null)"))
      goto out;

   if (g_mode >= M_CONTEXT) {
      /* CSF 上下文初始化批在 context_create 里第一次真提交（GPU 等 → 提交 → GPU 信号） */
      g_step = "context_create";
      pipe = screen->context_create(screen, NULL, 0);
      if (!pipe)
         FAIL("context_create returned NULL");
      report(true, "ok");

      if (g_mode != M_CONTEXT) {
         rounds(screen, pipe);
         goto out;
      }
      g_step = "flush";   /* 空 flush 拿 fence = init 批的信号点 */
      pipe->flush(pipe, &fence, 0);
      if (!fence)
         FAIL("no fence");
      report(true, "got fence");

      g_step = "fence_finish";   /* 用 -Timeout 的一半（ns），给下面的销毁留余量 */
      report(screen->fence_finish(screen, NULL, fence, (uint64_t)g_timeout_ms * 500000ull),
             "timeout=%u ms", g_timeout_ms / 2);
   }

out:
   if (fence)
      screen->fence_reference(screen, &fence, NULL);
   if (pipe)
      DESTROY("context_destroy", pipe->destroy(pipe));
   if (screen)
      DESTROY("screen_destroy", screen->destroy(screen));
   if (info.info)   /* screen 已毁，选项缓存才能释放 */
      DESTROY("driconf_cleanup", (driDestroyOptionCache(&cache), driDestroyOptionInfo(&info)));
   return g_fail ? 1 : g_info ? 3 : 0;
}

static int
mode_of(const char *v)
{
   for (int m = 0; m < (int)ARRAY_SIZE(k_mode); m++)
      if (!_stricmp(v, k_mode[m]))
         return m;
   return -1;
}

int
main(int argc, char **argv)
{
   const char *bad = NULL;
   HANDLE thread;
   DWORD rc = 1;
   LONG seen;

   for (int i = 1; i < argc && !bad; i++) {
      if (i + 1 < argc && !_stricmp(argv[i], "-Mode") && mode_of(argv[i + 1]) >= 0) {
         g_mode = mode_of(argv[++i]);
      } else if (i + 1 < argc && !_stricmp(argv[i], "-Timeout") && atoi(argv[i + 1]) > 0) {
         g_timeout_ms = (unsigned)atoi(argv[++i]);
      } else if (i + 1 < argc && !_stricmp(argv[i], "-Repeat") && atoi(argv[i + 1]) > 0) {
         g_repeat = (unsigned)atoi(argv[++i]);
      } else {
         bad = argv[i];
      }
   }
   if (!bad && g_repeat > 1 && g_mode != M_CLEAR && g_mode != M_BLIT)
      bad = "-Repeat";
   if (bad) {
      printf("step args fail usage: galsmoke [-Mode screen|context|clear|blit|fault] [-Repeat <N> (clear|blit)] "
             "[-Timeout <ms>] (bad: %s)\nRESULT FAIL step=args\n", bad);
      return 1;
   }
   printf("galsmoke mode=%s timeout=%u ms repeat=%u\n", k_mode[g_mode], g_timeout_ms, g_repeat);

   /* 工作线程栈 8 MiB：着色器编译等递归深，不靠 exe 缺省的 1 MiB */
   thread = CreateThread(NULL, 8u << 20, run, NULL, 0, NULL);
   if (!thread) {
      printf("step thread fail CreateThread (%lu)\nRESULT FAIL step=thread\n", GetLastError());
      return 1;
   }
   for (seen = g_progress; WaitForSingleObject(thread, g_timeout_ms) != WAIT_OBJECT_0; seen = g_progress) {
      if (seen == g_progress) {   /* 一个 -Timeout 里一步都没打：卡在 g_step */
         printf("RESULT FAIL step=%s timeout\n", g_step);
         fflush(stdout);
         ExitProcess(2);
      }
   }
   GetExitCodeThread(thread, &rc);
   if (rc == 3)
      printf("RESULT INFO %s\n", g_info);
   else if (rc)
      printf("RESULT FAIL step=%s\n", g_fail);
   else
      printf("RESULT PASS%s\n", g_note ? g_note : "");
   fflush(stdout);
   return rc;
}
