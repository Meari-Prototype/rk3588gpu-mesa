/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9PipeLock_test.cpp --
 *   两条线程交叠调用走 u_blitter 内部绘制的 D3D9 入口时，设备的 pipe_lock 能否把
 *   它们串开。
 *
 *   被测的是真实的 D3D9 入口（经 D3D9FillDeviceFuncs 取函数表）与真实的 u_blitter
 *  （libgallium 里的 u_blitter.c，本构建的断言开着）。pipe 是本文件的替身：状态对象
 *   只记指针；clear_render_target、clear_depth_stencil 与 blit 照 panfrost 的写法先
 *   保存当前绑定（pan_blit.c 的 panfrost_blitter_save，四个着色器阶段用同一个
 *   pan_blit_save.h），再调 u_blitter 的同名入口。矩形绘制换成本文件的钩子
 *  （blitter->draw_rectangle 是 u_blitter 留给驱动替换的口），只绑顶点元素与顶点
 *   着色器，不提交。
 *
 *   交叠用事件排定，不靠线程调度的运气：
 *     1. 伙伴线程（对应应用线程）调伙伴入口，进到第一次内部绘制时发出"伙伴在绘制
 *        中"，再等工作线程发出"已保存"，最多等 WAIT_SAVE_MS；
 *     2. 工作线程（对应运行时工作线程）收到"伙伴在绘制中"后调工作入口。进到 u_blitter
 *        之后、入口检查之前（util_blitter_set_running_flag 调的 set_active_query_state
 *        钩子，此时替身已经保存完当前绑定）发出"已保存"，再等伙伴入口返回；
 *     3. 伙伴收到"已保存"或等满之后做完恢复并返回。
 *   入口不进锁时，工作线程在伙伴的保存窗口里保存，伙伴随后的恢复把保存槽重置成占位
 *   值，工作线程的入口检查断在 u_blitter.c 的 blitter_check_saved_vertex_states，文本
 *   与行号同开发板（开发板实测："Assertion failed: ctx->base.saved_vs != INVALID_PTR,
 *   file ../../src/gallium/auxiliary/util/u_blitter.c, line 574"，栈为
 *   D3D9Clear → D3D9ClearColorPipe → panfrost_clear_render_target →
 *   util_blitter_clear_render_target → blitter_check_saved_vertex_states，线程起点在
 *   d3d9.dll）。断言之前本测试先写 FAIL 行说明交叠。入口进锁时，工作线程停在锁上，
 *   伙伴等满 WAIT_SAVE_MS 后做完，工作线程随后进入，两次内部绘制不交叠。
 *
 *   输入取开发板实测（Tropics 的 UMD 日志里的 CreateResource shape 行）：
 *     - 渲染目标：format=21 pool=3 1024x768 flags=0x00001081 pipe_format=105
 *       bind=0x100082；
 *     - 深度模板：format=75 pool=2 1024x768 flags=0x00000082 pipe_format=273 bind=0x1；
 *     - 带 mip 的纹理：format=22 pool=2 16x16 levels=5 flags=0x00010080
 *       pipe_format=282 bind=0x10000a；
 *     - 小渲染目标（Blt 的目的）：format=21 pool=2 128x128 flags=0x00010080
 *       pipe_format=105 bind=0x10000a。
 *   另有一组单线程用例核对同尺寸 Blt 的路线：源是 CPU 映射不了的全屏主表面时走
 *   blit、不走 CPU 拷贝（resource_copy_region），源映射得了时照旧走 CPU 拷贝；
 *   形态取 d3d9probe -fsblack 的开发板实测，见 main 的第 3 组。
 *   屏幕能力按 panfrost v10（pan_screen.c）：几何、外壳与域阶段 max_instructions
 *   16384（开发板实测报告了外壳与域阶段），流输出 4 个缓冲，模板导出、多采样纹理与
 *   采样着色打开。Clear 的标志按 SDK（d3d9types.h 的 D3DCLEAR_*）。
 *
 *   构建：src/gallium/frontends/d3d10umd/meson.build，只在 with_tests 与
 *   with_gallium_panfrost 打开时注册（与同目录其它单测同一条件）。只在本机 x64 档运行。
 * 文档：D9-RES-BLT
 */

#include "D3D9Private.h"
#include "D3D9Video.h"
#include "VideoKmod.h"
#include "../../../../rockchip/vcore/VideoFormat.h"

#include "pan_blit_save.h"
#include "../../../../panfrost/lib/kmod/pan_wddm_kmod_priv.h"
#include "../../../../panfrost/lib/kmod/pan_wddm_xport.h"
#include "util/format/u_format.h"
#include "util/u_blitter.h"
#include "util/u_framebuffer.h"
#include "util/u_inlines.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         fflush(stderr); \
         ++g_failures; \
      } \
   } while (0)

/* u_blitter.c 的 INVALID_PTR（保存槽"没有保存过"的占位值），同一取值 */
#define BLITTER_INVALID_PTR ((void *)~(uintptr_t)0)

/* 伙伴等"已保存"的上限。入口进锁时工作线程到不了保存这一步，伙伴每轮都等满。 */
static const DWORD WAIT_SAVE_MS = 300;
/* 其余等待的上限，只防测试本身停止响应 */
static const DWORD WAIT_LONG_MS = 10000;

/* pipe_screen 带 const 成员，C++ 里不能静态默认构造，用清零分配。 */
static struct pipe_screen *g_screen;

/* ---- 资源替身的 CPU 字节：CPU↔纹理的像素搬运 ---------------------------------
 * 按 pipe_resource 指针记一份字节（resource_create 建的资源自动带，测试用
 * FakeResAttach 给手工建的资源挂上）。texture_subdata / texture_map /
 * resource_copy_region / blit 都在这份字节上做真实的内存搬运，像素内容才能从
 * CPU 备份一路查到目的资源的字节。 */

struct FakeResBuf
{
   struct pipe_resource *resource;
   uint8_t *bytes;
   unsigned stride;
   bool owns_resource;
};

enum { FAKE_RES_BUF_MAX = 64 };

static FakeResBuf g_res_bufs[FAKE_RES_BUF_MAX];
static unsigned g_res_buf_count;
static struct pipe_transfer g_fake_transfer;
static volatile LONG g_fake_res_destroyed;
static volatile LONG g_texture_subdata_calls;
static unsigned g_blit_log_count;
static struct pipe_blit_info g_blit_log[4];

static FakeResBuf *
FakeResFind(struct pipe_resource *res)
{
   for (unsigned i = 0; i < g_res_buf_count; ++i)
      if (g_res_bufs[i].resource == res)
         return &g_res_bufs[i];
   return NULL;
}

static FakeResBuf *
FakeResAdd(struct pipe_resource *res, unsigned width, unsigned height,
           bool owns_resource)
{
   if (!res || g_res_buf_count >= FAKE_RES_BUF_MAX)
      return NULL;
   const unsigned bpp = util_format_get_blocksize(res->format);
   const unsigned stride = bpp * width;
   const size_t size = (size_t)stride * (height ? height : 1);
   uint8_t *bytes = (uint8_t *)malloc(size ? size : 1);
   if (!bytes)
      return NULL;
   /* 没被写到的字节留一个显眼的哨兵值：漏拷的区域一眼能看出 */
   for (size_t i = 0; i < size; ++i)
      bytes[i] = 0xcd;
   FakeResBuf *buf = &g_res_bufs[g_res_buf_count++];
   buf->resource = res;
   buf->bytes = bytes;
   buf->stride = stride;
   buf->owns_resource = owns_resource;
   return buf;
}

static void
FakeResRemove(struct pipe_resource *res)
{
   for (unsigned i = 0; i < g_res_buf_count; ++i) {
      if (g_res_bufs[i].resource != res)
         continue;
      free(g_res_bufs[i].bytes);
      g_res_bufs[i].bytes = NULL;
      g_res_bufs[i].resource = NULL;
      g_res_bufs[i].owns_resource = false;
      return;
   }
}

/* 给测试手工建的资源挂上一份 CPU 字节，初值取 bytes */
static FakeResBuf *
FakeResAttach(struct pipe_resource *res, const uint8_t *bytes, unsigned width,
              unsigned height)
{
   FakeResBuf *buf = FakeResAdd(res, width, height, false);
   if (buf && bytes)
      memcpy(buf->bytes, bytes, (size_t)buf->stride * height);
   return buf;
}

static struct pipe_resource *
FakeResourceCreate(struct pipe_screen *, const struct pipe_resource *templ)
{
   struct pipe_resource *res =
      (struct pipe_resource *)calloc(1, sizeof(*res));
   if (!res)
      return NULL;
   *res = *templ;
   pipe_reference_init(&res->reference, 1);
   res->screen = g_screen;
   FakeResAdd(res, res->width0,
              res->height0 * (res->depth0 ? res->depth0 : 1), true);
   return res;
}

static void
FakeTextureSubdata(struct pipe_context *, struct pipe_resource *res,
                   unsigned level, unsigned usage,
                   const struct pipe_box *box, const void *data,
                   unsigned stride, uintptr_t layer_stride)
{
   (void)level;
   (void)usage;
   (void)layer_stride;
   InterlockedIncrement(&g_texture_subdata_calls);
   FakeResBuf *buf = FakeResFind(res);
   if (!buf || !data || !box)
      return;
   const unsigned bpp = util_format_get_blocksize(res->format);
   for (int y = 0; y < box->height; ++y) {
      uint8_t *dst = buf->bytes + (size_t)(box->y + y) * buf->stride +
         (size_t)box->x * bpp;
      const uint8_t *src = (const uint8_t *)data + (size_t)y * stride;
      memcpy(dst, src, (size_t)box->width * bpp);
   }
}

static void *
FakeTextureMap(struct pipe_context *, struct pipe_resource *res,
               unsigned level, unsigned usage, const struct pipe_box *box,
               struct pipe_transfer **out_transfer)
{
   FakeResBuf *buf = FakeResFind(res);
   if (!buf || !box || !out_transfer)
      return NULL;
   const unsigned bpp = util_format_get_blocksize(res->format);
   memset(&g_fake_transfer, 0, sizeof(g_fake_transfer));
   g_fake_transfer.resource = res;
   g_fake_transfer.usage = (enum pipe_map_flags)usage;
   g_fake_transfer.level = level;
   g_fake_transfer.box = *box;
   g_fake_transfer.stride = buf->stride;
   g_fake_transfer.layer_stride = (uintptr_t)buf->stride * res->height0;
   *out_transfer = &g_fake_transfer;
   return buf->bytes + (size_t)box->y * buf->stride + (size_t)box->x * bpp;
}

static void
FakeTextureUnmap(struct pipe_context *, struct pipe_transfer *)
{
}

/* ---- pipe 替身：绑定状态只记指针，与 panfrost 的 ctx 字段一一对应 ------------- */

struct FakePipe
{
   struct pipe_context base;        /* 必须在第一位：入口拿到的是 &base */
   struct blitter_context *blitter;
   void *vs, *fs, *gs, *tcs, *tes;
   void *rasterizer, *blend, *dsa, *velem;
   struct pipe_framebuffer_state fb;
   struct pipe_viewport_state viewport;
   struct pipe_scissor_state scissor;
   struct pipe_stencil_ref stencil_ref;
   unsigned sample_mask;
   unsigned min_samples;
   struct pipe_constant_buffer fs_cb[1];
   void *fs_samplers[PIPE_MAX_SAMPLERS];
   unsigned fs_sampler_count;
   struct pipe_sampler_view *fs_views[PIPE_MAX_SAMPLERS];
   unsigned fs_view_count;
   struct pipe_vertex_buffer vbs[1];
   struct pipe_stream_output_target *so_targets[PIPE_MAX_SO_BUFFERS];
   unsigned so_count;
};

/* pipe_screen 带 const 成员，C++ 里不能静态默认构造，用清零分配。 */
static FakePipe g_pipe;

/* 最近一次 clear_render_target 的颜色：像素侧的色彩换算在这一步才可见。 */
static union pipe_color_union g_last_clear_color;

/* 进行中的内部绘制（替身的 clear / blit 入口里）。大于 1 即两条线程交叠。 */
static volatile LONG g_inside;
static volatile LONG g_overlaps;
static volatile LONG g_ops;
static volatile LONG g_draws;

static void *
FakeNewObject(void)
{
   return calloc(1, 16);
}

static void *
FakeCreateBlend(struct pipe_context *, const struct pipe_blend_state *)
{
   return FakeNewObject();
}

static void *
FakeCreateSampler(struct pipe_context *, const struct pipe_sampler_state *)
{
   return FakeNewObject();
}

static void *
FakeCreateRasterizer(struct pipe_context *,
                     const struct pipe_rasterizer_state *)
{
   return FakeNewObject();
}

static void *
FakeCreateDsa(struct pipe_context *,
              const struct pipe_depth_stencil_alpha_state *)
{
   return FakeNewObject();
}

static void *
FakeCreateShader(struct pipe_context *, const struct pipe_shader_state *)
{
   return FakeNewObject();
}

static void *
FakeCreateVelem(struct pipe_context *, unsigned,
                const struct pipe_vertex_element *)
{
   return FakeNewObject();
}

static void
FakeDelete(struct pipe_context *, void *)
{
}

static void FakeBindVs(struct pipe_context *, void *s) { g_pipe.vs = s; }
static void FakeBindFs(struct pipe_context *, void *s) { g_pipe.fs = s; }
static void FakeBindGs(struct pipe_context *, void *s) { g_pipe.gs = s; }
static void FakeBindTcs(struct pipe_context *, void *s) { g_pipe.tcs = s; }
static void FakeBindTes(struct pipe_context *, void *s) { g_pipe.tes = s; }
static void FakeBindRs(struct pipe_context *, void *s) { g_pipe.rasterizer = s; }
static void FakeBindBlend(struct pipe_context *, void *s) { g_pipe.blend = s; }
static void FakeBindDsa(struct pipe_context *, void *s) { g_pipe.dsa = s; }
static void FakeBindVelem(struct pipe_context *, void *s) { g_pipe.velem = s; }

static void
FakeBindSamplers(struct pipe_context *, mesa_shader_stage stage,
                 unsigned start, unsigned count, void **samplers)
{
   if (stage != MESA_SHADER_FRAGMENT)
      return;
   for (unsigned i = 0; i < count && start + i < PIPE_MAX_SAMPLERS; ++i)
      g_pipe.fs_samplers[start + i] = samplers ? samplers[i] : NULL;
   if (start + count > g_pipe.fs_sampler_count)
      g_pipe.fs_sampler_count = start + count;
}

static void
FakeSetSamplerViews(struct pipe_context *, mesa_shader_stage stage,
                    unsigned start, unsigned count, unsigned unbind_trailing,
                    struct pipe_sampler_view **views)
{
   if (stage != MESA_SHADER_FRAGMENT)
      return;
   /* u_blitter 恢复之后释放自己保存的那份引用，驱动必须自己持引用 */
   for (unsigned i = 0; i < count && start + i < PIPE_MAX_SAMPLERS; ++i)
      pipe_sampler_view_reference(&g_pipe.fs_views[start + i],
                                  views ? views[i] : NULL);
   for (unsigned i = 0; i < unbind_trailing &&
        start + count + i < PIPE_MAX_SAMPLERS; ++i)
      pipe_sampler_view_reference(&g_pipe.fs_views[start + count + i], NULL);
   g_pipe.fs_view_count = start + count;
}

static struct pipe_sampler_view *
FakeCreateSamplerView(struct pipe_context *pipe, struct pipe_resource *texture,
                      const struct pipe_sampler_view *templ)
{
   struct pipe_sampler_view *view =
      (struct pipe_sampler_view *)calloc(1, sizeof(*view));
   *view = *templ;
   pipe_reference_init(&view->reference, 1);
   view->texture = NULL;
   pipe_resource_reference(&view->texture, texture);
   view->context = pipe;
   return view;
}

static void
FakeSamplerViewDestroy(struct pipe_context *, struct pipe_sampler_view *view)
{
   pipe_resource_reference(&view->texture, NULL);
   free(view);
}

static void
FakeSetStencilRef(struct pipe_context *, const struct pipe_stencil_ref ref)
{
   g_pipe.stencil_ref = ref;
}

static void
FakeSetSampleMask(struct pipe_context *, unsigned mask)
{
   g_pipe.sample_mask = mask;
}

static void
FakeSetMinSamples(struct pipe_context *, unsigned min_samples)
{
   g_pipe.min_samples = min_samples;
}

static void
FakeSetConstantBuffer(struct pipe_context *, mesa_shader_stage stage,
                      uint index, const struct pipe_constant_buffer *cb)
{
   if (stage != MESA_SHADER_FRAGMENT || index != 0)
      return;
   pipe_resource_reference(&g_pipe.fs_cb[0].buffer, cb ? cb->buffer : NULL);
   g_pipe.fs_cb[0].buffer_offset = cb ? cb->buffer_offset : 0;
   g_pipe.fs_cb[0].buffer_size = cb ? cb->buffer_size : 0;
   /* user_buffer 指向调用方的栈，替身只记不读 */
   g_pipe.fs_cb[0].user_buffer = cb ? cb->user_buffer : NULL;
}

static void
FakeSetFramebuffer(struct pipe_context *,
                   const struct pipe_framebuffer_state *fb)
{
   util_copy_framebuffer_state(&g_pipe.fb, fb);
}

static void
FakeSetScissors(struct pipe_context *, unsigned start, unsigned count,
                const struct pipe_scissor_state *s)
{
   if (start == 0 && count)
      g_pipe.scissor = s[0];
}

static void
FakeSetViewports(struct pipe_context *, unsigned start, unsigned count,
                 const struct pipe_viewport_state *v)
{
   if (start == 0 && count)
      g_pipe.viewport = v[0];
}

static void
FakeSetVertexBuffers(struct pipe_context *, unsigned,
                     const struct pipe_vertex_buffer *)
{
}

static void
FakeSetSoTargets(struct pipe_context *, unsigned count,
                 struct pipe_stream_output_target **, const unsigned *,
                 enum mesa_prim)
{
   g_pipe.so_count = count;
}

static void
FakeRenderCondition(struct pipe_context *, struct pipe_query *, bool,
                    enum pipe_render_cond_flag)
{
}

/* CPU 拷贝的次数：第 3 组核对 CPU 映射不了的源不走这条路 */
static volatile LONG g_copy_regions;

static void
FakeResourceCopyRegion(struct pipe_context *, struct pipe_resource *dst,
                       unsigned dst_level, unsigned dstx, unsigned dsty,
                       unsigned dstz, struct pipe_resource *src,
                       unsigned src_level, const struct pipe_box *box)
{
   InterlockedIncrement(&g_copy_regions);
   (void)dst_level;
   (void)dstz;
   (void)src_level;
   FakeResBuf *dst_buf = FakeResFind(dst);
   FakeResBuf *src_buf = FakeResFind(src);
   if (!dst_buf || !src_buf || !box)
      return;
   const unsigned bpp = util_format_get_blocksize(src->format);
   if (bpp != util_format_get_blocksize(dst->format))
      return;
   for (int y = 0; y < box->height; ++y) {
      uint8_t *d = dst_buf->bytes + (size_t)(dsty + y) * dst_buf->stride +
         (size_t)dstx * bpp;
      const uint8_t *s = src_buf->bytes +
         (size_t)(box->y + y) * src_buf->stride +
         (size_t)box->x * bpp;
      memcpy(d, s, (size_t)box->width * bpp);
   }
}

static bool
FakeIsFormatSupported(struct pipe_screen *, enum pipe_format,
                      enum pipe_texture_target, unsigned, unsigned, unsigned)
{
   return true;
}

static volatile LONG g_resource_destroyed;

static void
FakeResourceDestroy(struct pipe_screen *, struct pipe_resource *res)
{
   /* 主用例的资源由 main 持一份引用到进程结束；释放面用例主动放到 0 时计数。 */
   InterlockedIncrement(&g_resource_destroyed);
   /* 带 CPU 字节的资源：resource_create 建的那些在销毁时释放（测试里按引用计数
    * 放掉读回资源、解算中间纹理时会到这里）；NewResource 直建的只计数，由测试
    * 自己释放。 */
   FakeResBuf *buf = FakeResFind(res);
   if (buf) {
      const bool owns = buf->owns_resource;
      FakeResRemove(res);
      if (owns) {
         InterlockedIncrement(&g_fake_res_destroyed);
         free(res);
      }
   }
}

/* 设备状态门轮询的 pipe 复位状态：默认 0，可按用例设置。 */
static enum pipe_reset_status g_reset_status;

static enum pipe_reset_status
FakeGetDeviceResetStatus(struct pipe_context *)
{
   return g_reset_status;
}

/* ---- 交叠的排定 ------------------------------------------------------------- */

struct Race
{
   HANDLE partner_in_draw;      /* 伙伴进到第一次内部绘制 */
   HANDLE worker_saved;         /* 工作线程保存完、入口检查之前 */
   HANDLE partner_done;         /* 伙伴入口返回 */
   volatile DWORD partner_tid;
   volatile DWORD worker_tid;
   volatile LONG partner_signaled;
   volatile LONG worker_signaled;
   bool armed;
   bool worker_saved_in_window; /* 工作线程在伙伴的保存窗口里保存了 */
   bool worker_slot_reset;      /* 工作线程检查之前保存槽已被伙伴的恢复重置 */
};

static Race g_race;

static void
BlitterOpEnter(void)
{
   InterlockedIncrement(&g_ops);
   if (InterlockedIncrement(&g_inside) > 1) {
      InterlockedIncrement(&g_overlaps);
      fprintf(stderr, "FAIL overlap: thread %lu entered a u_blitter internal "
              "draw while another thread is inside one (shared save slots, "
              "u_blitter.h struct blitter_context)\n",
              (unsigned long)GetCurrentThreadId());
      fflush(stderr);
   }
}

static void
BlitterOpLeave(void)
{
   InterlockedDecrement(&g_inside);
}

/* set_active_query_state：u_blitter 在 util_blitter_set_running_flag 里以 false
 * 调用，位置在入口检查（blitter_check_saved_vertex_states）之前、替身保存之后。 */
static void
FakeSetActiveQueryState(struct pipe_context *, bool enable)
{
   if (enable || !g_race.armed || GetCurrentThreadId() != g_race.worker_tid ||
       InterlockedExchange(&g_race.worker_signaled, 1) != 0)
      return;

   SetEvent(g_race.worker_saved);
   WaitForSingleObject(g_race.partner_done, WAIT_LONG_MS);
   if (g_pipe.blitter->saved_vs == BLITTER_INVALID_PTR) {
      g_race.worker_slot_reset = true;
      fprintf(stderr, "FAIL worker thread %lu: saved_vs was reset to "
              "INVALID_PTR by the other thread's restore after this thread "
              "saved it; u_blitter's entry check "
              "(blitter_check_saved_vertex_states) runs next\n",
              (unsigned long)GetCurrentThreadId());
      fflush(stderr);
      ++g_failures;
   }
}

/* blitter->draw_rectangle 的替身：照 util_blitter_draw_rectangle 绑顶点元素与顶点
 * 着色器（恢复的就是这两项），不上传顶点、不提交。 */
static void
FakeDrawRectangle(struct blitter_context *blitter, void *vertex_elements_cso,
                  blitter_get_vs_func get_vs, int, int, int, int, float,
                  unsigned, enum blitter_attrib_type,
                  const struct blitter_attrib *)
{
   struct pipe_context *pipe = blitter->pipe;

   InterlockedIncrement(&g_draws);
   pipe->bind_vertex_elements_state(pipe, vertex_elements_cso);
   pipe->bind_vs_state(pipe, get_vs(blitter));

   if (g_race.armed && GetCurrentThreadId() == g_race.partner_tid &&
       InterlockedExchange(&g_race.partner_signaled, 1) == 0) {
      SetEvent(g_race.partner_in_draw);
      if (WaitForSingleObject(g_race.worker_saved, WAIT_SAVE_MS) ==
          WAIT_OBJECT_0)
         g_race.worker_saved_in_window = true;
   }
}

/* panfrost_blitter_save 的同一组保存（pan_blit.c）；op 取 pan_resource.h 的位 */
enum
{
   SAVE_TEXTURES = 1,
   SAVE_FRAMEBUFFER = 2,
   SAVE_FRAGMENT_STATE = 4,
   SAVE_FRAGMENT_CONSTANT = 8,
};

static void
FakeBlitterSave(unsigned op)
{
   struct blitter_context *b = g_pipe.blitter;

   util_blitter_save_vertex_buffers(b, g_pipe.vbs, 0);
   util_blitter_save_vertex_elements(b, g_pipe.velem);
   pan_blitter_save_shader_stages(b, g_pipe.vs, g_pipe.tcs, g_pipe.tes,
                                  g_pipe.gs);
   util_blitter_save_rasterizer(b, g_pipe.rasterizer);
   util_blitter_save_viewport(b, &g_pipe.viewport);
   util_blitter_save_so_targets(b, g_pipe.so_count, g_pipe.so_targets,
                                MESA_PRIM_UNKNOWN);
   if (op & SAVE_FRAGMENT_STATE) {
      if (op & SAVE_FRAGMENT_CONSTANT)
         util_blitter_save_fragment_constant_buffer_slot(b, g_pipe.fs_cb);
      util_blitter_save_blend(b, g_pipe.blend);
      util_blitter_save_depth_stencil_alpha(b, g_pipe.dsa);
      util_blitter_save_stencil_ref(b, &g_pipe.stencil_ref);
      util_blitter_save_fragment_shader(b, g_pipe.fs);
      util_blitter_save_sample_mask(b, g_pipe.sample_mask, g_pipe.min_samples);
      util_blitter_save_scissor(b, &g_pipe.scissor);
   }
   if (op & SAVE_FRAMEBUFFER)
      util_blitter_save_framebuffer(b, &g_pipe.fb);
   if (op & SAVE_TEXTURES) {
      util_blitter_save_fragment_sampler_states(b, g_pipe.fs_sampler_count,
                                                g_pipe.fs_samplers);
      util_blitter_save_fragment_sampler_views(b, g_pipe.fs_view_count,
                                               g_pipe.fs_views);
   }
   util_blitter_save_render_condition(b, NULL, false, PIPE_RENDER_COND_WAIT);
}

/* panfrost_clear_render_target / panfrost_clear_depth_stencil / panfrost_blit 的
 * 保存位与 u_blitter 入口（pan_resource.c、pan_blit.c）。 */
static void
FakeClearRenderTarget(struct pipe_context *, struct pipe_surface *dst,
                      const union pipe_color_union *color, unsigned x,
                      unsigned y, unsigned w, unsigned h, bool)
{
   if (color)
      g_last_clear_color = *color;
   BlitterOpEnter();
   FakeBlitterSave(SAVE_FRAMEBUFFER | SAVE_FRAGMENT_STATE |
                   SAVE_FRAGMENT_CONSTANT);
   util_blitter_clear_render_target(g_pipe.blitter, dst, color, x, y, w, h);
   BlitterOpLeave();
}

static void
FakeClearDepthStencil(struct pipe_context *, struct pipe_surface *dst,
                      unsigned flags, double depth, unsigned stencil,
                      unsigned x, unsigned y, unsigned w, unsigned h, bool)
{
   BlitterOpEnter();
   FakeBlitterSave(SAVE_FRAMEBUFFER | SAVE_FRAGMENT_STATE);
   util_blitter_clear_depth_stencil(g_pipe.blitter, dst, flags, depth,
                                    stencil, x, y, w, h);
   BlitterOpLeave();
}

/* 最近一次 blit 的参数：第 3 组核对源、目的与盒子 */
static struct pipe_blit_info g_last_blit;

static void
FakeBlit(struct pipe_context *, const struct pipe_blit_info *info)
{
   FakeResBuf *src_buf = FakeResFind(info->src.resource);
   FakeResBuf *dst_buf = FakeResFind(info->dst.resource);
   const unsigned src_bpp = util_format_get_blocksize(info->src.format);
   const unsigned dst_bpp = util_format_get_blocksize(info->dst.format);

   g_last_blit = *info;
   if (g_blit_log_count < ARRAY_SIZE(g_blit_log))
      g_blit_log[g_blit_log_count++] = *info;
   BlitterOpEnter();
   FakeBlitterSave(SAVE_TEXTURES | SAVE_FRAMEBUFFER | SAVE_FRAGMENT_STATE);
   util_blitter_blit(g_pipe.blitter, info, NULL);
   BlitterOpLeave();

   /* 两边都带 CPU 字节时按最近点把源盒搬进目的盒：像素内容于是能从 blit 的
    * 源一路查到目的资源的字节（缩放与换格式后的位置都对得上） */
   if (!src_buf || !dst_buf || !src_bpp || src_bpp != dst_bpp)
      return;
   const struct pipe_box *sb = &info->src.box;
   const struct pipe_box *db = &info->dst.box;
   if (sb->width <= 0 || sb->height <= 0 || db->width <= 0 || db->height <= 0)
      return;
   for (int y = 0; y < db->height; ++y) {
      const int sy = sb->y + (int)((long)y * sb->height / db->height);
      for (int x = 0; x < db->width; ++x) {
         const int sx = sb->x + (int)((long)x * sb->width / db->width);
         memcpy(dst_buf->bytes + (size_t)(db->y + y) * dst_buf->stride +
                   (size_t)(db->x + x) * dst_bpp,
                src_buf->bytes + (size_t)sy * src_buf->stride +
                   (size_t)sx * src_bpp,
                dst_bpp);
      }
   }
}

static void
FakePipeInit(void)
{
   g_screen = (struct pipe_screen *)calloc(1, sizeof(*g_screen));
   struct pipe_caps *caps = (struct pipe_caps *)&g_screen->caps;
   struct pipe_shader_caps *shader_caps =
      (struct pipe_shader_caps *)g_screen->shader_caps;

   shader_caps[MESA_SHADER_VERTEX].max_instructions = 16384;
   shader_caps[MESA_SHADER_FRAGMENT].max_instructions = 16384;
   shader_caps[MESA_SHADER_GEOMETRY].max_instructions = 16384;
   shader_caps[MESA_SHADER_TESS_CTRL].max_instructions = 16384;
   shader_caps[MESA_SHADER_TESS_EVAL].max_instructions = 16384;
   caps->max_stream_output_buffers = PIPE_MAX_SO_BUFFERS;
   caps->shader_stencil_export = true;
   caps->texture_multisample = true;
   caps->sample_shading = true;
   caps->sampler_view_target = true;
   caps->vs_instanceid = true;
   caps->glsl_feature_level = 330;
   g_screen->is_format_supported = FakeIsFormatSupported;
   g_screen->resource_destroy = FakeResourceDestroy;

   struct pipe_context *p = &g_pipe.base;
   p->screen = g_screen;
   p->create_blend_state = FakeCreateBlend;
   p->bind_blend_state = FakeBindBlend;
   p->delete_blend_state = FakeDelete;
   p->create_sampler_state = FakeCreateSampler;
   p->bind_sampler_states = FakeBindSamplers;
   p->delete_sampler_state = FakeDelete;
   p->create_rasterizer_state = FakeCreateRasterizer;
   p->bind_rasterizer_state = FakeBindRs;
   p->delete_rasterizer_state = FakeDelete;
   p->create_depth_stencil_alpha_state = FakeCreateDsa;
   p->bind_depth_stencil_alpha_state = FakeBindDsa;
   p->delete_depth_stencil_alpha_state = FakeDelete;
   p->create_fs_state = FakeCreateShader;
   p->bind_fs_state = FakeBindFs;
   p->delete_fs_state = FakeDelete;
   p->create_vs_state = FakeCreateShader;
   p->bind_vs_state = FakeBindVs;
   p->delete_vs_state = FakeDelete;
   p->create_gs_state = FakeCreateShader;
   p->bind_gs_state = FakeBindGs;
   p->delete_gs_state = FakeDelete;
   p->create_tcs_state = FakeCreateShader;
   p->bind_tcs_state = FakeBindTcs;
   p->delete_tcs_state = FakeDelete;
   p->create_tes_state = FakeCreateShader;
   p->bind_tes_state = FakeBindTes;
   p->delete_tes_state = FakeDelete;
   p->create_vertex_elements_state = FakeCreateVelem;
   p->bind_vertex_elements_state = FakeBindVelem;
   p->delete_vertex_elements_state = FakeDelete;
   p->create_sampler_view = FakeCreateSamplerView;
   p->sampler_view_destroy = FakeSamplerViewDestroy;
   p->sampler_view_release = u_default_sampler_view_release;
   p->set_sampler_views = FakeSetSamplerViews;
   p->set_stencil_ref = FakeSetStencilRef;
   p->set_sample_mask = FakeSetSampleMask;
   p->set_min_samples = FakeSetMinSamples;
   p->set_constant_buffer = FakeSetConstantBuffer;
   p->set_framebuffer_state = FakeSetFramebuffer;
   p->set_scissor_states = FakeSetScissors;
   p->set_viewport_states = FakeSetViewports;
   p->set_vertex_buffers = FakeSetVertexBuffers;
   p->set_stream_output_targets = FakeSetSoTargets;
   p->set_active_query_state = FakeSetActiveQueryState;
   p->render_condition = FakeRenderCondition;
   p->resource_copy_region = FakeResourceCopyRegion;
   p->clear_render_target = FakeClearRenderTarget;
   p->clear_depth_stencil = FakeClearDepthStencil;
   p->blit = FakeBlit;
   p->get_device_reset_status = FakeGetDeviceResetStatus;

   g_pipe.sample_mask = ~0u;
   g_pipe.blitter = util_blitter_create(p);
   g_pipe.blitter->draw_rectangle = FakeDrawRectangle;
}

/* ---- D3D9 设备与资源 -------------------------------------------------------- */

static D3DDDI_DEVICEFUNCS g_funcs;
static D3D9Device *g_device;
static D3D9Resource *g_rt;        /* 1024x768 渲染目标 */
static D3D9Resource *g_depth;     /* 1024x768 深度模板 */
static D3D9Resource *g_mipped;    /* 16x16、5 级的纹理 */
static D3D9Resource *g_small_rt;  /* 128x128 渲染目标（Blt 的目的） */

static D3D9Resource *
NewResource(D3DDDIFORMAT format, D3DDDI_POOL pool, UINT flags,
            enum pipe_format pipe_format, unsigned bind, UINT width,
            UINT height, UINT levels)
{
   D3D9Resource *res = (D3D9Resource *)calloc(1, sizeof(*res));
   struct pipe_resource *pres =
      (struct pipe_resource *)calloc(1, sizeof(*pres));

   pipe_reference_init(&pres->reference, 1);
   pres->screen = g_screen;
   pres->target = PIPE_TEXTURE_2D;
   pres->format = pipe_format;
   pres->bind = bind;
   pres->width0 = width;
   pres->height0 = (uint16_t)height;
   pres->depth0 = 1;
   pres->array_size = 1;
   pres->last_level = (uint8_t)(levels - 1);
   pres->nr_samples = 0;

   res->format = format;
   res->pool = pool;
   res->flags.Value = flags;
   res->surf_count = levels;
   res->mip_levels = levels;
   res->pipe_resource = pres;
   res->surfaces = (D3D9SubResource *)calloc(levels, sizeof(D3D9SubResource));
   for (UINT i = 0; i < levels; ++i) {
      res->surfaces[i].width = u_minify(width, i);
      res->surfaces[i].height = u_minify(height, i);
      res->surfaces[i].depth = 1;
   }
   return res;
}

static void
DeviceInit(void)
{
   g_device = (D3D9Device *)calloc(1, sizeof(*g_device));
   g_device->screen = g_screen;
   g_device->pipe = &g_pipe.base;
   InitializeCriticalSection(&g_device->pipe_lock);
   g_device->pipe_lock_ready = true;

   /* 开发板实测的 pipe 格式号与 mesa 枚举对上（同 D3D9Alloc_test 的口径） */
   CHECK(PIPE_FORMAT_B8G8R8A8_UNORM == 105);
   CHECK(PIPE_FORMAT_B8G8R8X8_UNORM == 282);
   CHECK(PIPE_FORMAT_Z24_UNORM_S8_UINT == 273);

   g_rt = NewResource(D3DDDIFMT_A8R8G8B8, (D3DDDI_POOL)3, 0x00001081,
                      (enum pipe_format)105, 0x100082, 1024, 768, 1);
   g_depth = NewResource(D3DDDIFMT_D24S8, D3DDDIPOOL_VIDEOMEMORY, 0x00000082,
                         (enum pipe_format)273, 0x1, 1024, 768, 1);
   g_mipped = NewResource(D3DDDIFMT_X8R8G8B8, D3DDDIPOOL_VIDEOMEMORY,
                          0x00010080, (enum pipe_format)282, 0x10000a,
                          16, 16, 5);
   g_small_rt = NewResource(D3DDDIFMT_A8R8G8B8, D3DDDIPOOL_VIDEOMEMORY,
                            0x00010080, (enum pipe_format)105, 0x10000a,
                            128, 128, 1);

   g_device->render_targets[0] = (HANDLE)g_rt;
   g_device->render_target_subresources[0] = 0;
   g_device->depth_stencil = (HANDLE)g_depth;

   D3D9FillDeviceFuncs(&g_funcs, 0x4002);
}

enum EntryKind
{
   ENTRY_CLEAR_COLOR,
   ENTRY_CLEAR_DEPTH,
   ENTRY_COLOR_FILL,
   ENTRY_DEPTH_FILL,
   ENTRY_BLT,
   ENTRY_GENERATE_MIPS,
};

static const char *
EntryName(EntryKind kind)
{
   switch (kind) {
   case ENTRY_CLEAR_COLOR:   return "Clear(TARGET)";
   case ENTRY_CLEAR_DEPTH:   return "Clear(ZBUFFER|STENCIL)";
   case ENTRY_COLOR_FILL:    return "ColorFill";
   case ENTRY_DEPTH_FILL:    return "DepthFill";
   case ENTRY_BLT:           return "Blt(stretch)";
   case ENTRY_GENERATE_MIPS: return "GenerateMipSubLevels";
   }
   return "?";
}

static HRESULT
CallEntry(EntryKind kind)
{
   HANDLE dev = (HANDLE)g_device;

   switch (kind) {
   case ENTRY_CLEAR_COLOR:
   case ENTRY_CLEAR_DEPTH: {
      D3DDDIARG_CLEAR clear;
      memset(&clear, 0, sizeof(clear));
      clear.Flags = kind == ENTRY_CLEAR_COLOR ?
         D3DCLEAR_TARGET : (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL);
      clear.FillColor = 0xff204060;
      clear.FillDepth = 1.0f;
      clear.FillStencil = 0;
      return g_funcs.pfnClear(dev, &clear, 0, NULL);
   }
   case ENTRY_COLOR_FILL: {
      D3DDDIARG_COLORFILL fill;
      memset(&fill, 0, sizeof(fill));
      fill.hResource = (HANDLE)g_rt;
      fill.SubResourceIndex = 0;
      fill.DstRect.right = 1024;
      fill.DstRect.bottom = 768;
      fill.Color = 0xff000000;
      return g_funcs.pfnColorFill(dev, &fill);
   }
   case ENTRY_DEPTH_FILL: {
      D3DDDIARG_DEPTHFILL fill;
      memset(&fill, 0, sizeof(fill));
      fill.hResource = (HANDLE)g_depth;
      fill.SubResourceIndex = 0;
      fill.DstRect.right = 1024;
      fill.DstRect.bottom = 768;
      fill.Depth = 0xffffff;
      return g_funcs.pfnDepthFill(dev, &fill);
   }
   case ENTRY_BLT: {
      D3DDDIARG_BLT blt;
      memset(&blt, 0, sizeof(blt));
      blt.hSrcResource = (HANDLE)g_rt;
      blt.SrcRect.right = 1024;
      blt.SrcRect.bottom = 768;
      blt.hDstResource = (HANDLE)g_small_rt;
      blt.DstRect.right = 128;
      blt.DstRect.bottom = 128;
      blt.Flags.Linear = 1;
      return g_funcs.pfnBlt(dev, &blt);
   }
   case ENTRY_GENERATE_MIPS: {
      D3DDDIARG_GENERATEMIPSUBLEVELS gen;
      memset(&gen, 0, sizeof(gen));
      gen.hResource = (HANDLE)g_mipped;
      gen.Filter = D3DDDITEXF_LINEAR;
      return g_funcs.pfnGenerateMipSubLevels(dev, &gen);
   }
   }
   return E_INVALIDARG;
}

/* ---- 两条线程 --------------------------------------------------------------- */

struct ThreadArgs
{
   EntryKind kind;
   HRESULT hr;
   bool started;
};

static DWORD WINAPI
PartnerThread(void *opaque)
{
   ThreadArgs *args = (ThreadArgs *)opaque;

   g_race.partner_tid = GetCurrentThreadId();
   args->started = true;
   args->hr = CallEntry(args->kind);
   SetEvent(g_race.partner_done);
   return 0;
}

static DWORD WINAPI
WorkerThread(void *opaque)
{
   ThreadArgs *args = (ThreadArgs *)opaque;

   g_race.worker_tid = GetCurrentThreadId();
   if (WaitForSingleObject(g_race.partner_in_draw, WAIT_LONG_MS) !=
       WAIT_OBJECT_0)
      return 0;
   args->started = true;
   args->hr = CallEntry(args->kind);
   return 0;
}

/* 一轮：伙伴入口先进到内部绘制，工作入口随后进来。 */
static void
RunPair(EntryKind partner, EntryKind worker)
{
   ThreadArgs pargs = { partner, E_FAIL, false };
   ThreadArgs wargs = { worker, E_FAIL, false };
   const LONG overlaps_before = g_overlaps;

   ResetEvent(g_race.partner_in_draw);
   ResetEvent(g_race.worker_saved);
   ResetEvent(g_race.partner_done);
   g_race.partner_tid = 0;
   g_race.worker_tid = 0;
   g_race.partner_signaled = 0;
   g_race.worker_signaled = 0;
   g_race.worker_saved_in_window = false;
   g_race.worker_slot_reset = false;
   g_race.armed = true;

   HANDLE threads[2];
   threads[0] = CreateThread(NULL, 0, PartnerThread, &pargs, 0, NULL);
   threads[1] = CreateThread(NULL, 0, WorkerThread, &wargs, 0, NULL);
   CHECK(threads[0] && threads[1]);
   if (!threads[0] || !threads[1])
      return;
   CHECK(WaitForMultipleObjects(2, threads, TRUE, 2 * WAIT_LONG_MS) ==
         WAIT_OBJECT_0);
   CloseHandle(threads[0]);
   CloseHandle(threads[1]);
   g_race.armed = false;

   const bool overlapped = g_overlaps != overlaps_before;
   CHECK(pargs.started && wargs.started);
   CHECK(pargs.hr == S_OK);
   CHECK(wargs.hr == S_OK);
   CHECK(!overlapped);
   CHECK(!g_race.worker_saved_in_window);
   CHECK(!g_race.worker_slot_reset);
   /* 不进锁时伙伴的恢复会把占位值当作着色器绑回去（断言关闭的构建里就是这样） */
   CHECK(g_pipe.vs != BLITTER_INVALID_PTR);
   CHECK(g_pipe.rasterizer != BLITTER_INVALID_PTR);
   CHECK(!g_pipe.blitter->running);

   printf("%s %-22s (partner thread) vs %-22s (worker thread): %s\n",
          overlapped || g_race.worker_saved_in_window ? "FAIL" : "ok  ",
          EntryName(partner), EntryName(worker),
          overlapped || g_race.worker_saved_in_window ?
             "internal draws overlapped" :
             "serialized, the worker entry waited for the pipe lock");
   fflush(stdout);
}

/* ---- 设备状态门与失败返回码（D3D9DeviceFailureResult） --------------------- */

static void
test_device_failure_result(void)
{
   using namespace d3d10umd_d9lost;

   /* 成功码原样交回，不轮询复位状态、不改设备状态。 */
   g_device->device_state = DEVICE_OK;
   g_device->device_state_hr = 0;
   g_device->device_state_hits = 0;
   g_reset_status = PIPE_GUILTY_CONTEXT_RESET;
   CHECK(D3D9DeviceFailureResult(g_device, S_OK, "ok") == S_OK);
   CHECK(D3D9DeviceFailureResult(g_device, S_FALSE, "ok") == S_FALSE);
   CHECK(g_device->device_state == DEVICE_OK);
   CHECK(g_device->device_state_hits == 0u);
   g_reset_status = PIPE_NO_RESET;

   /* 设备正常、普通错误：原样交回，状态不变、不累计被挡次数。 */
   CHECK(D3D9DeviceFailureResult(g_device, E_FAIL, "fail") == E_FAIL);
   CHECK(D3D9DeviceFailureResult(g_device, E_INVALIDARG, "fail") ==
         E_INVALIDARG);
   CHECK(D3D9DeviceFailureResult(g_device, E_NOTIMPL, "fail") == E_NOTIMPL);
   CHECK(g_device->device_state == DEVICE_OK);
   CHECK(g_device->device_state_hits == 0u);

   /* 设备已处于可恢复丢失：换成 D3DDDIERR_DEVICEREMOVED (0x88760870)，被挡计一次。 */
   g_device->device_state = DEVICE_LOST;
   g_device->device_state_hr = D3DERR_DEVICELOST_VALUE;
   g_device->device_state_hits = 0;
   CHECK((uint32_t)D3D9DeviceFailureResult(g_device, E_FAIL, "lost") ==
         D3DDDIERR_DEVICEREMOVED_VALUE);
   CHECK(g_device->device_state == DEVICE_LOST);
   CHECK(g_device->device_state_hits == 1u);
   CHECK((uint32_t)D3D9DeviceFailureResult(g_device, E_NOTIMPL, "lost") ==
         D3DDDIERR_DEVICEREMOVED_VALUE);
   CHECK(g_device->device_state_hits == 2u);

   /* 已移除（终态）：同样换成设备移除码。 */
   g_device->device_state = DEVICE_REMOVED;
   g_device->device_state_hits = 0;
   CHECK((uint32_t)D3D9DeviceFailureResult(g_device, E_FAIL, "removed") ==
         D3DDDIERR_DEVICEREMOVED_VALUE);
   CHECK(g_device->device_state == DEVICE_REMOVED);
   CHECK(g_device->device_state_hits == 1u);

   /* 设备正常但 pipe 复位状态非 0：先经状态门推进到 REMOVED，再把错误码换成
    * 设备移除码；被挡次数计一次。 */
   g_device->device_state = DEVICE_OK;
   g_device->device_state_hr = 0;
   g_device->device_state_hits = 0;
   g_reset_status = PIPE_INNOCENT_CONTEXT_RESET;
   CHECK((uint32_t)D3D9DeviceFailureResult(g_device, E_FAIL, "reset") ==
         D3DDDIERR_DEVICEREMOVED_VALUE);
   CHECK(g_device->device_state == DEVICE_REMOVED);
   CHECK(g_device->device_state_hr == D3DDDIERR_DEVICEREMOVED_VALUE);
   CHECK(g_device->device_state_hits == 1u);
   g_reset_status = PIPE_NO_RESET;

   /* 空设备：状态门回 E_INVALIDARG（FAILED），FailureResult 交回 E_INVALIDARG。 */
   CHECK(D3D9DeviceFailureResult(NULL, E_FAIL, "null") == E_INVALIDARG);

   /* 恢复设备状态，后续 3D 入口继续可用。 */
   g_device->device_state = DEVICE_OK;
   g_device->device_state_hr = 0;
   g_device->device_state_hits = 0;
   g_reset_status = PIPE_NO_RESET;
}

/* ---- D3D9ReleasePipeSurface：临时 pipe_surface 的引用释放 ------------------
 * D3D9InitPipeSurface 经 pipe_surface_init 持有资源的一份引用，入口收尾的
 * D3D9ReleasePipeSurface 经 pipe_resource_reference(&surface->texture, NULL)
 * 放纵并把指针置空。静态函数不可直接调用，这里从真实入口（Clear 的渲染目标与
 * 深度模板、ColorFill、DepthFill）观测：每次调用后引用计数回到 1，不泄漏；
 * 重复调用不重复递减、不崩溃；最后放掉测试自己的一份引用，引用计数归 0 触发
 * 一次 resource_destroy。释放面函数被删空时每次入口泄漏一份引用，计数与销毁
 * 断言都会变红。 */

static void
test_release_pipe_surface(void)
{
   D3D9Resource *rt = NewResource(
      D3DDDIFMT_A8R8G8B8, D3DDDIPOOL_VIDEOMEMORY, 0x00000081,
      (enum pipe_format)105, 0x100082, 64, 64, 1);
   D3D9Resource *depth = NewResource(
      D3DDDIFMT_D24S8, D3DDDIPOOL_VIDEOMEMORY, 0x00000082,
      (enum pipe_format)273, 0x1, 64, 64, 1);
   HANDLE old_rt = g_device->render_targets[0];
   UINT old_sub = g_device->render_target_subresources[0];
   HANDLE old_depth = g_device->depth_stencil;
   g_device->render_targets[0] = (HANDLE)rt;
   g_device->render_target_subresources[0] = 0;
   g_device->depth_stencil = (HANDLE)depth;

   CHECK(rt->pipe_resource != NULL && depth->pipe_resource != NULL);
   CHECK(rt->pipe_resource->reference.count == 1);
   CHECK(depth->pipe_resource->reference.count == 1);

   /* 渲染目标：Clear(TARGET) 与 ColorFill 每条路径各建一次临时面并释放。 */
   D3DDDIARG_CLEAR clear;
   memset(&clear, 0, sizeof(clear));
   clear.Flags = D3DCLEAR_TARGET;
   clear.FillColor = 0xff204060;
   for (int i = 0; i < 3; ++i) {
      CHECK(g_funcs.pfnClear((HANDLE)g_device, &clear, 0, NULL) == S_OK);
      CHECK(rt->pipe_resource->reference.count == 1);
   }
   D3DDDIARG_COLORFILL fill;
   memset(&fill, 0, sizeof(fill));
   fill.hResource = (HANDLE)rt;
   fill.SubResourceIndex = 0;
   fill.DstRect.right = 64;
   fill.DstRect.bottom = 64;
   fill.Color = 0xff112233;
   for (int i = 0; i < 2; ++i) {
      CHECK(g_funcs.pfnColorFill((HANDLE)g_device, &fill) == S_OK);
      CHECK(rt->pipe_resource->reference.count == 1);
   }

   /* 深度模板：Clear(ZBUFFER|STENCIL) 与 DepthFill。 */
   memset(&clear, 0, sizeof(clear));
   clear.Flags = D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL;
   clear.FillDepth = 1.0f;
   clear.FillStencil = 0;
   for (int i = 0; i < 2; ++i) {
      CHECK(g_funcs.pfnClear((HANDLE)g_device, &clear, 0, NULL) == S_OK);
      CHECK(depth->pipe_resource->reference.count == 1);
   }
   D3DDDIARG_DEPTHFILL dfill;
   memset(&dfill, 0, sizeof(dfill));
   dfill.hResource = (HANDLE)depth;
   dfill.SubResourceIndex = 0;
   dfill.DstRect.right = 64;
   dfill.DstRect.bottom = 64;
   dfill.Depth = 0xffff;
   CHECK(g_funcs.pfnDepthFill((HANDLE)g_device, &dfill) == S_OK);
   CHECK(depth->pipe_resource->reference.count == 1);

   /* 放掉测试自己的引用：引用计数必须真正归零并销毁各自一次。 */
   const LONG destroyed_before = g_resource_destroyed;
   pipe_resource_reference(&rt->pipe_resource, NULL);
   CHECK(rt->pipe_resource == NULL);
   CHECK(g_resource_destroyed == destroyed_before + 1);
   pipe_resource_reference(&depth->pipe_resource, NULL);
   CHECK(depth->pipe_resource == NULL);
   CHECK(g_resource_destroyed == destroyed_before + 2);

   g_device->render_targets[0] = old_rt;
   g_device->render_target_subresources[0] = old_sub;
   g_device->depth_stencil = old_depth;
   free(rt->surfaces);
   free(rt);
   free(depth->surfaces);
   free(depth);
}

/* ---- D3D9VideoWaitBefore3DRead：3D 读取解码/视频处理表面之前的 GPU 等待 ----
 * D3D9VideoDecode.cpp 的实现通过 panfrost_wddm_video_context_sync 取 3D 组句柄、
 * 通过 pan_wddm_fence_wait_from_gpu 在组上排 GPU 等待。测试用伪造的 panfrost
 * context/screen（arch=10、组句柄 7）让 context_sync 真正成功，用伪造的
 * pan_wddm_kmod_dev + xport 记账回调让 wait_from_gpu 走真实路径而不进内核；
 * 触发条件与状态从 D3D9 视频资源与设备结构观测（read_wait_value、设备状态、
 * 丢失上报计数与 VIDEO_LOST 路径位）。 */

struct FakeVideoNodeCtx
{
   struct pan_kmod_dev *dev;
   uint64_t hcontext;
   struct pan_wddm_kmod_video_cmdbuf cmdbuf;
   struct pan_wddm_fence fence;
   uint64_t fence_value;
};
static_assert(sizeof(FakeVideoNodeCtx) == sizeof(struct pan_wddm_kmod_video_core_ctx),
              "FakeVideoNodeCtx mirrors VideoNodeCtx");
static_assert(offsetof(FakeVideoNodeCtx, hcontext) ==
                 offsetof(struct pan_wddm_kmod_video_core_ctx, hcontext) &&
                 offsetof(FakeVideoNodeCtx, fence) ==
                 offsetof(struct pan_wddm_kmod_video_core_ctx, fence),
              "FakeVideoNodeCtx field offsets mirror VideoNodeCtx");

/* D3D9DecodeNode 在 D3D9VideoDecode.cpp 内私有：结构前缀是 VideoNodeCtx 加
 * ordinal/refs/built/decoders，D3D9VideoWaitBefore3DRead 只看 ctx 与 built。 */
struct FakeDecodeNode
{
   FakeVideoNodeCtx ctx;
   uint32_t ordinal;
   unsigned refs;
   bool built;
   void *decoders;
};

/* VideoVpHwUse（VideoCoreVp.h 的布局）：ctx、fence、va、va_size、alloc。 */
struct FakeVpHwUse
{
   FakeVideoNodeCtx *ctx;
   uint64_t fence;
   uint64_t va;
   uint64_t va_size;
   uint32_t alloc;
};

/* 伪造的 panfrost_screen（3552 字节）与 panfrost_context（101264 字节）：
 * pan_context.h 是纯 C 头，不能直接进 C++ 测试，这里按本构建头文件实测的布局
 * 用字节缓冲填 D3D9VideoWaitBefore3DRead 经 panfrost_wddm_video_context_sync
 * 读的三个字段：panfrost_screen.dev 偏移 2200，panfrost_device.kmod.dev 偏移
 * +8、kmod.vm 偏移 +16、arch 偏移 +32；panfrost_context.csf 偏移 92832，
 * panfrost_csf_context.group_handle 在 csf 内偏移 4（共 92836）。 */
enum {
   FAKE_PAN_SCREEN_BYTES = 3552,
   FAKE_PAN_SCREEN_DEV = 2200,
   FAKE_PAN_DEV_KMOD_DEV = 8,
   FAKE_PAN_DEV_KMOD_VM = 16,
   FAKE_PAN_DEV_ARCH = 32,
   FAKE_PAN_CTX_BYTES = 101264,
   FAKE_PAN_CTX_CSF_GROUP_HANDLE = 92832 + 4,
};

#define VIDEO_LOST_VIDEO_FENCE_VALUE (1u << 2)
#define VIDEO_LOST_VIDEO_FENCE_WAIT_VALUE (1u << 3)

static struct pan_wddm_kmod_dev g_wait_wdev;
static struct pan_wddm_xport g_wait_xport;
static unsigned char *g_wait_screen;
static unsigned char *g_wait_ctx;
static struct pan_kmod_vm *g_wait_vm;
static FakeDecodeNode g_wait_nodes[8];
static uint64_t g_wait_fence_now;
static uint64_t g_wait_hw_fence_now;
static NTSTATUS g_wait_nt;
static int g_wait_calls;
static uint64_t g_wait_call_group;
static uint32_t g_wait_call_count;
static uint32_t g_wait_call_handle;
static uint64_t g_wait_call_value;

static struct pan_kmod_dev **
WaitScreenKmodDev(void)
{
   return (struct pan_kmod_dev **)(g_wait_screen + FAKE_PAN_SCREEN_DEV +
                                   FAKE_PAN_DEV_KMOD_DEV);
}

static struct pan_kmod_vm **
WaitScreenKmodVm(void)
{
   return (struct pan_kmod_vm **)(g_wait_screen + FAKE_PAN_SCREEN_DEV +
                                  FAKE_PAN_DEV_KMOD_VM);
}

static unsigned *
WaitScreenArch(void)
{
   return (unsigned *)(g_wait_screen + FAKE_PAN_SCREEN_DEV +
                       FAKE_PAN_DEV_ARCH);
}

static uint32_t *
WaitCtxGroupHandle(void)
{
   return (uint32_t *)(g_wait_ctx + FAKE_PAN_CTX_CSF_GROUP_HANDLE);
}

static struct pipe_context *
WaitCtxPipe(void)
{
   return (struct pipe_context *)(void *)g_wait_ctx;
}

static NTSTATUS
FakePanWaitFromGpu(void *ctx,
                   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args,
                   uint64_t hcontext)
{
   (void)ctx;
   g_wait_calls++;
   g_wait_call_group = hcontext;
   g_wait_call_count = args ? args->ObjectCount : 0u;
   if (args && args->ObjectCount && args->ObjectHandleArray)
      g_wait_call_handle = args->ObjectHandleArray[0];
   if (args && args->ObjectCount && args->MonitoredFenceValueArray)
      g_wait_call_value = args->MonitoredFenceValueArray[0];
   return g_wait_nt;
}

static void
WaitEnvInit(void)
{
   memset(&g_wait_wdev, 0, sizeof(g_wait_wdev));
   memset(&g_wait_xport, 0, sizeof(g_wait_xport));
   g_wait_wdev.xport = &g_wait_xport;
   g_wait_wdev.hw_sch = PAN_WDDM_HW_SCH_UNDETERMINED;
   g_wait_xport.wait_for_synchronization_object_from_gpu = FakePanWaitFromGpu;

   if (!g_wait_screen)
      g_wait_screen = (unsigned char *)calloc(1, FAKE_PAN_SCREEN_BYTES);
   if (!g_wait_ctx)
      g_wait_ctx = (unsigned char *)calloc(1, FAKE_PAN_CTX_BYTES);
   if (!g_wait_vm)
      g_wait_vm = (struct pan_kmod_vm *)calloc(
         1, sizeof(struct pan_kmod_vm) + 256u);
   CHECK(g_wait_screen && g_wait_ctx && g_wait_vm);
   if (!g_wait_screen || !g_wait_ctx || !g_wait_vm)
      return;
   memset(g_wait_screen, 0, FAKE_PAN_SCREEN_BYTES);
   memset(g_wait_ctx, 0, FAKE_PAN_CTX_BYTES);
   memset(g_wait_vm, 0, sizeof(struct pan_kmod_vm) + 256u);

   *WaitScreenArch() = 10u;
   *WaitScreenKmodDev() = &g_wait_wdev.base;
   *WaitScreenKmodVm() = g_wait_vm;
   ((struct pipe_context *)(void *)g_wait_ctx)->screen =
      (struct pipe_screen *)(void *)g_wait_screen;
   *WaitCtxGroupHandle() = 7u;

   memset(g_wait_nodes, 0, sizeof(g_wait_nodes));
   g_wait_nodes[0].ctx.dev = &g_wait_wdev.base;
   g_wait_nodes[0].ctx.hcontext = 1u;
   g_wait_nodes[0].ctx.fence.handle = 0x77u;
   g_wait_nodes[0].ctx.fence.cpu_va = &g_wait_fence_now;
   g_wait_nodes[0].ordinal = 1u;
   g_wait_nodes[0].built = true;

   g_wait_fence_now = 0u;
   g_wait_hw_fence_now = 0u;
   g_wait_nt = 0;
   g_wait_calls = 0;
   g_wait_call_group = 0;
   g_wait_call_count = 0;
   g_wait_call_handle = 0;
   g_wait_call_value = 0;
}

static void
WaitDeviceInit(D3D9Device *dev)
{
   memset(dev, 0, sizeof(*dev));
   dev->screen = (struct pipe_screen *)(void *)g_wait_screen;
   dev->pipe = WaitCtxPipe();
   dev->video_decode_nodes = g_wait_nodes;
   dev->device_state = d3d10umd_d9lost::DEVICE_OK;
}

static void *
WaitVideoResourceNew(D3D9Resource *res, uint64_t fence)
{
   memset(res, 0, sizeof(*res));
   /* D3D9VideoSurface 是本文件外的私有结构：只经公开存取函数写它需要的字段
    * （fence_value、read_wait_value、vp_hw），留足空间。 */
   void *blob = calloc(1, 512);
   res->video = (struct D3D9VideoSurface *)blob;
   D3D9VideoResourceRecordFence(res, fence);
   return blob;
}

static void
WaitVideoResourceReset(D3D9Resource *res, void *blob, uint64_t fence)
{
   memset(blob, 0, 512);
   res->video = (struct D3D9VideoSurface *)blob;
   D3D9VideoResourceRecordFence(res, fence);
}

static FakeVpHwUse *
WaitResourceHw(D3D9Resource *res, FakeVideoNodeCtx *ctx, uint64_t fence)
{
   struct VideoVpHwUse *use = D3D9VideoResourceVpHwUse(res);
   FakeVpHwUse *hw = (FakeVpHwUse *)(void *)use;
   hw->ctx = ctx;
   hw->fence = fence;
   hw->va = 0;
   hw->va_size = 0;
   hw->alloc = 0;
   return hw;
}

static void
test_video_wait_before_3d_read(void)
{
   using namespace d3d10umd_d9lost;

   WaitEnvInit();
   if (!g_wait_screen || !g_wait_ctx || !g_wait_vm)
      return;

   D3D9Device dev;
   D3D9Resource res;
   void *blob = WaitVideoResourceNew(&res, 0u);

   /* 1. 表面没有挂起栅栏、视频处理跟踪槽也没记：直接跳过，不取 3D 上下文、
    *    不调任何等待回调。 */
   WaitEnvInit();
   WaitDeviceInit(&dev);
   WaitVideoResourceReset(&res, blob, 0u);
   D3D9VideoWaitBefore3DRead(&dev, &res, "skip");
   CHECK(g_wait_calls == 0);
   CHECK(g_wait_call_count == 0u);
   CHECK(dev.device_state == DEVICE_OK);
   CHECK(dev.video_lost_hits == 0u);
   CHECK(D3D9VideoResourceReadWaitValue(&res) == 0u);

   /* 空设备/空资源/空视频表面/空 pipe：安全返回，不触碰回调。 */
   D3D9VideoWaitBefore3DRead(NULL, &res, "null-device");
   D3D9VideoWaitBefore3DRead(&dev, NULL, "null-resource");
   D3D9Resource no_video;
   memset(&no_video, 0, sizeof(no_video));
   D3D9VideoWaitBefore3DRead(&dev, &no_video, "no-video");
   dev.pipe = NULL;
   D3D9VideoWaitBefore3DRead(&dev, &res, "null-pipe");
   dev.pipe = WaitCtxPipe();
   CHECK(g_wait_calls == 0);

   /* 2. 解码栅栏需要 GPU 等：挂起值 16、视频栅栏当前 4、尚未排过等待。GPS
    *    等待回调收到组句柄 7、1 个对象、句柄 0x77、值 16；成功后 read_wait
    *    记为 16，再读同一表面（同值）短路不再等待。 */
   WaitEnvInit();
   WaitDeviceInit(&dev);
   WaitVideoResourceReset(&res, blob, 16u);
   g_wait_fence_now = 4u;
   D3D9VideoWaitBefore3DRead(&dev, &res, "wait");
   CHECK(g_wait_calls == 1);
   CHECK(g_wait_call_group == 7u);
   CHECK(g_wait_call_count == 1u);
   CHECK(g_wait_call_handle == 0x77u);
   CHECK(g_wait_call_value == 16u);
   CHECK(D3D9VideoResourceReadWaitValue(&res) == 16u);
   CHECK(dev.device_state == DEVICE_OK && dev.video_lost_hits == 0u);
   /* 已经等过同一个值：判定短路，不再调等待回调。 */
   D3D9VideoWaitBefore3DRead(&dev, &res, "wait-again");
   CHECK(g_wait_calls == 1);
   CHECK(D3D9VideoResourceReadWaitValue(&res) == 16u);

   /* 3. GPU 等待失败（非设备丢失，回调返回 STATUS_TIMEOUT -> -ETIMEDOUT）：
    *    只写一次失败原因，不记成已等过（read_wait 保持原值），设备状态仍 OK，
    *    下一次读取还会再排等待。注：当前基线在 GPU 等待失败时不再降级到 CPU
    *    等待（只写原因；-ENODEV 另走设备丢失上报），按基线行为核对。 */
   WaitEnvInit();
   WaitDeviceInit(&dev);
   WaitVideoResourceReset(&res, blob, 16u);
   g_wait_fence_now = 4u;
   g_wait_nt = (NTSTATUS)0x00000102u; /* STATUS_TIMEOUT */
   D3D9VideoWaitBefore3DRead(&dev, &res, "wait-fail");
   CHECK(g_wait_calls == 1);
   CHECK(g_wait_call_value == 16u);
   CHECK(D3D9VideoResourceReadWaitValue(&res) == 0u);
   CHECK(dev.device_state == DEVICE_OK);
   CHECK(dev.video_lost_hits == 0u && dev.video_lost_mask == 0u);
   /* 再读同值：没有记成已排等待，仍会尝试等待。 */
   D3D9VideoWaitBefore3DRead(&dev, &res, "wait-fail-again");
   CHECK(g_wait_calls == 2);
   CHECK(D3D9VideoResourceReadWaitValue(&res) == 0u);

   /* 4. 设备丢失传播（等待返回 -ENODEV）：回调返回 STATUS_DEVICE_REMOVED ->
    *    -ENODEV，写设备丢失路径位 video-fence-wait（0x8）、计一次丢失命中并把
    *    设备状态推进到 REMOVED；read_wait 不记。 */
   WaitEnvInit();
   WaitDeviceInit(&dev);
   WaitVideoResourceReset(&res, blob, 16u);
   g_wait_fence_now = 4u;
   g_wait_nt = (NTSTATUS)0xC00002B6u; /* STATUS_DEVICE_REMOVED */
   D3D9VideoWaitBefore3DRead(&dev, &res, "wait-lost");
   CHECK(g_wait_calls == 1);
   CHECK(dev.device_state == DEVICE_REMOVED);
   CHECK(dev.device_state_hr == D3DDDIERR_DEVICEREMOVED_VALUE);
   CHECK(dev.video_lost_hits == 1u);
   CHECK(dev.video_lost_mask == VIDEO_LOST_VIDEO_FENCE_WAIT_VALUE);
   CHECK(D3D9VideoResourceReadWaitValue(&res) == 0u);
   CHECK(dev.device_state_hits == 0u);
   /* 设备已丢失后再读：状态门短路，不再排等待。 */
   D3D9VideoWaitBefore3DRead(&dev, &res, "wait-lost-again");
   CHECK(g_wait_calls == 1);
   CHECK(dev.video_lost_hits == 1u);

   /* 5. 视频栅栏当前值或表面挂起值是 TDR 饱和值（UINT64_MAX）：判定为设备丢失，
    *    不上 GPU 等待，走 video-fence 路径位（0x4）上报并把状态推进到 REMOVED。 */
   WaitEnvInit();
   WaitDeviceInit(&dev);
   WaitVideoResourceReset(&res, blob, 4u);
   g_wait_fence_now = UINT64_MAX;
   D3D9VideoWaitBefore3DRead(&dev, &res, "fence-tdr");
   CHECK(g_wait_calls == 0);
   CHECK(dev.device_state == DEVICE_REMOVED);
   CHECK(dev.video_lost_hits == 1u);
   CHECK(dev.video_lost_mask == VIDEO_LOST_VIDEO_FENCE_VALUE);
   CHECK(D3D9VideoResourceReadWaitValue(&res) == 0u);

   WaitEnvInit();
   WaitDeviceInit(&dev);
   WaitVideoResourceReset(&res, blob, UINT64_MAX);
   g_wait_fence_now = 4u;
   D3D9VideoWaitBefore3DRead(&dev, &res, "surface-tdr");
   CHECK(g_wait_calls == 0);
   CHECK(dev.device_state == DEVICE_REMOVED);
   CHECK(dev.video_lost_hits == 1u);
   CHECK(dev.video_lost_mask == VIDEO_LOST_VIDEO_FENCE_VALUE);

   /* 6. 取不到 3D 上下文（组句柄为 0 -> context_sync 回 -ENOSYS）：只写原因，
    *    不调等待回调、不改设备状态与 read_wait。 */
   WaitEnvInit();
   WaitDeviceInit(&dev);
   *WaitCtxGroupHandle() = 0u;
   WaitVideoResourceReset(&res, blob, 16u);
   g_wait_fence_now = 4u;
   D3D9VideoWaitBefore3DRead(&dev, &res, "no-ctx");
   CHECK(g_wait_calls == 0);
   CHECK(dev.device_state == DEVICE_OK);
   CHECK(dev.video_lost_hits == 0u);
   CHECK(D3D9VideoResourceReadWaitValue(&res) == 0u);

   /* 7. 视频处理（RGA3）表面：没有解码栅栏，仅跟踪槽记了另一份上下文上的作业。
    *    复用同一个 3D 组句柄，回调在 RGA3 的栅栏句柄（0x55）上等它的值 5；
    *    该路径不记 read_wait（那是解码栅栏的短路状态）。 */
   WaitEnvInit();
   WaitDeviceInit(&dev);
   D3D9Resource vp_res;
   void *vp_blob = WaitVideoResourceNew(&vp_res, 0u);
   FakeVideoNodeCtx vp_ctx;
   memset(&vp_ctx, 0, sizeof(vp_ctx));
   vp_ctx.dev = &g_wait_wdev.base;
   vp_ctx.hcontext = 2u;
   vp_ctx.fence.handle = 0x55u;
   vp_ctx.fence.cpu_va = &g_wait_hw_fence_now;
   WaitResourceHw(&vp_res, &vp_ctx, 5u);
   g_wait_hw_fence_now = 1u;
   D3D9VideoWaitBefore3DRead(&dev, &vp_res, "vp-wait");
   CHECK(g_wait_calls == 1);
   CHECK(g_wait_call_group == 7u);
   CHECK(g_wait_call_count == 1u);
   CHECK(g_wait_call_handle == 0x55u);
   CHECK(g_wait_call_value == 5u);
   CHECK(D3D9VideoResourceReadWaitValue(&vp_res) == 0u);
   CHECK(dev.device_state == DEVICE_OK);
   /* 已到点（当前值 9 >= 5）：不再排等待。 */
   g_wait_hw_fence_now = 9u;
   D3D9VideoWaitBefore3DRead(&dev, &vp_res, "vp-done");
   CHECK(g_wait_calls == 1);

   free(blob);
   free(vp_blob);
   free(g_wait_screen);
   free(g_wait_ctx);
   free(g_wait_vm);
   g_wait_screen = NULL;
   g_wait_ctx = NULL;
   g_wait_vm = NULL;
}

/* ---- d3d9common.cpp：对象构造、常量范围与矩阵乘法 --------------------------- */

/* 这三项都是 d3d10umd 里的非静态函数，经真实的 DDI 入口调到：
 *   D3D9CreateObject      ← pfnCreateVertexShaderDecl
 *   D3D9CheckConstantRange ← pfnSetPixelShaderConst / pfnSetVertexShaderConst
 *   D3D9MatrixMultiply    ← pfnMultiplyTransform
 * D3D9SetIdentityMatrix 也就 D3D9Private.h 导出、D3D9Adapter.cpp 的建设备路径
 * 调用（给 512 个变换槽置初值），不是只给单测用的孤儿函数：本测试的设备是
 * 手工 calloc 的、没有建设备路径，但可以直接调这个函数逐元素核单位阵。 */

/* 4×4 矩阵是不是单位阵（对角 1、非对角 0）。返回第一个不符元素的线性下标，
 * 全对时 ~0。未清的非对角元素按位填 0xdeadbeef 时是 NaN，与 0 比较判不等，
 * 所以"只写对角线、不清非对角"的写法一定被抓到。 */
static unsigned
IdentityMatrixBad(const D3DMATRIX *m)
{
   for (unsigned r = 0; r < 4; ++r) {
      for (unsigned c = 0; c < 4; ++c) {
         const float want = r == c ? 1.0f : 0.0f;
         if (!(m->m[r][c] == want))
            return r * 4 + c;
      }
   }
   return ~0u;
}

static void
test_common_object_and_math(void)
{
   /* 1. CreateObject：两项顶点元素，存下逐项、末尾补一条 D3DDECLTYPE_UNUSED
    * 的终止项，变体槽的键是 VS_KEY_EMPTY。空对象比 0 键不同，空槽必须不是 0
    * （0 是合法的着色器键）。 */
   D3DDDIVERTEXELEMENT elements[2];
   memset(elements, 0, sizeof(elements));
   elements[0].Stream = 0;
   elements[0].Offset = 0;
   elements[0].Type = D3DDECLTYPE_FLOAT3;
   elements[0].Method = 0; /* D3DDECLMETHOD_DEFAULT */
   elements[0].Usage = D3DDECLUSAGE_POSITION;
   elements[0].UsageIndex = 0;
   elements[1].Stream = 0;
   elements[1].Offset = 12;
   elements[1].Type = D3DDECLTYPE_FLOAT2;
   elements[1].Method = 0;
   elements[1].Usage = D3DDECLUSAGE_TEXCOORD;
   elements[1].UsageIndex = 1;

   D3DDDIARG_CREATEVERTEXSHADERDECL decl;
   memset(&decl, 0, sizeof(decl));
   decl.NumVertexElements = 2;
   CHECK(g_funcs.pfnCreateVertexShaderDecl((HANDLE)g_device, &decl,
                                          elements) == S_OK);
   CHECK(decl.ShaderHandle != NULL);
   D3D9Object *object = (D3D9Object *)decl.ShaderHandle;
   CHECK(object->kind == D3D9_OBJECT_VERTEX_DECL);
   CHECK(object->size == 3 * sizeof(D3DDDIVERTEXELEMENT));
   const D3DDDIVERTEXELEMENT *stored =
      (const D3DDDIVERTEXELEMENT *)(const void *)object->data;
   CHECK(stored[0].Stream == 0 && stored[0].Offset == 0 &&
         stored[0].Type == D3DDECLTYPE_FLOAT3 &&
         stored[0].Usage == D3DDECLUSAGE_POSITION &&
         stored[0].UsageIndex == 0);
   CHECK(stored[1].Stream == 0 && stored[1].Offset == 12 &&
         stored[1].Type == D3DDECLTYPE_FLOAT2 &&
         stored[1].Usage == D3DDECLUSAGE_TEXCOORD &&
         stored[1].UsageIndex == 1);
   CHECK(stored[2].Type == D3DDECLTYPE_UNUSED && stored[2].Stream == 0xff &&
         stored[2].Usage == 0 && stored[2].UsageIndex == 0);
   for (unsigned i = 0; i < d3d10umd_d9state::VS_KEY_SLOTS; ++i)
      CHECK(object->vs_variant_keys[i] == d3d10umd_d9state::VS_KEY_EMPTY);
   CHECK(memcmp(&stored[0], &elements[0], sizeof(elements[0])) == 0 &&
         memcmp(&stored[1], &elements[1], sizeof(elements[1])) == 0);
   free(object);

   /* 空参数拒绝：设备为空、元素个数非 0 但指针为空。 */
   memset(&decl, 0, sizeof(decl));
   decl.NumVertexElements = 2;
   CHECK(g_funcs.pfnCreateVertexShaderDecl(NULL, &decl, elements) ==
         E_INVALIDARG);
   CHECK(g_funcs.pfnCreateVertexShaderDecl((HANDLE)g_device, &decl, NULL) ==
         E_INVALIDARG);
   printf("common  CreateVertexShaderDecl: object+terminator+empty slots ok\n");

   /* 2. CheckConstantRange：像素侧 224 个浮点常量、顶点侧 256 个，末项与
    * 越界各有边界。寄存器正好是上限且个数 0 是合法的（Count 可以为 0）。 */
   CHECK(ARRAY_SIZE(g_device->ps_float_constants) == 224);
   CHECK(ARRAY_SIZE(g_device->vs_float_constants) == 256);
   FLOAT values[4] = { 1.5f, 2.5f, 3.5f, 4.5f };
   D3DDDIARG_SETPIXELSHADERCONST psc;
   memset(&psc, 0, sizeof(psc));
   psc.Register = 0;
   psc.Count = 1;
   CHECK(g_funcs.pfnSetPixelShaderConst((HANDLE)g_device, &psc,
                                        values) == S_OK);
   for (unsigned c = 0; c < 4; ++c)
      CHECK(g_device->ps_float_constants[0][c] == values[c]);
   psc.Register = 223; /* 最后一个 */
   CHECK(g_funcs.pfnSetPixelShaderConst((HANDLE)g_device, &psc,
                                        values) == S_OK);
   for (unsigned c = 0; c < 4; ++c)
      CHECK(g_device->ps_float_constants[223][c] == values[c]);
   psc.Register = 224; /* 越界一个 */
   CHECK(g_funcs.pfnSetPixelShaderConst((HANDLE)g_device, &psc, values) ==
         E_INVALIDARG);
   psc.Count = 2; /* 末项起两个也越界 */
   psc.Register = 223;
   CHECK(g_funcs.pfnSetPixelShaderConst((HANDLE)g_device, &psc, values) ==
         E_INVALIDARG);
   psc.Count = 0; /* 上限处个数 0：Range 检查通过 */
   psc.Register = 224;
   CHECK(g_funcs.pfnSetPixelShaderConst((HANDLE)g_device, &psc, values) ==
         S_OK);
   psc.Register = 225;
   CHECK(g_funcs.pfnSetPixelShaderConst((HANDLE)g_device, &psc, values) ==
         E_INVALIDARG);

   D3DDDIARG_SETVERTEXSHADERCONST vsc;
   memset(&vsc, 0, sizeof(vsc));
   vsc.Register = 255;
   vsc.Count = 1;
   CHECK(g_funcs.pfnSetVertexShaderConst((HANDLE)g_device, &vsc,
                                         values) == S_OK);
   for (unsigned c = 0; c < 4; ++c)
      CHECK(g_device->vs_float_constants[255][c] == values[c]);
   vsc.Count = 2;
   CHECK(g_funcs.pfnSetVertexShaderConst((HANDLE)g_device, &vsc, values) ==
         E_INVALIDARG);
   vsc.Register = 256;
   vsc.Count = 1;
   CHECK(g_funcs.pfnSetVertexShaderConst((HANDLE)g_device, &vsc, values) ==
         E_INVALIDARG);
   printf("common  CheckConstantRange: ps 224 / vs 256 boundaries ok\n");

   /* 3. MatrixMultiply：经 pfnMultiplyTransform 就地乘（dst 与 a 是同一份
    * device->transforms[i]）。取整数值，乘积与求和都可精确表示，与参考算式
    * 逐元素相等。 */
   enum { MAT = D3DTS_VIEW };
   D3DMATRIX *dst = &g_device->transforms[MAT];
   for (unsigned r = 0; r < 4; ++r)
      for (unsigned c = 0; c < 4; ++c)
         dst->m[r][c] = (float)(r * 4 + c + 1); /* 1 .. 16 */
   D3DDDIARG_MULTIPLYTRANSFORM mul;
   memset(&mul, 0, sizeof(mul));
   mul.TransformType = (D3DTRANSFORMSTATETYPE)MAT;
   for (unsigned r = 0; r < 4; ++r)
      for (unsigned c = 0; c < 4; ++c)
         mul.Matrix.m[r][c] = (float)(16 - (r * 4 + c)); /* 16 .. 1 */
   CHECK(g_funcs.pfnMultiplyTransform((HANDLE)g_device, &mul) == S_OK);
   for (unsigned r = 0; r < 4; ++r) {
      for (unsigned c = 0; c < 4; ++c) {
         float want = 0.0f;
         for (unsigned k = 0; k < 4; ++k)
            want += (float)(r * 4 + k + 1) * (float)(16 - (k * 4 + c));
         CHECK(dst->m[r][c] == want);
      }
   }
   printf("common  MultiplyTransform: in-place product checked\n");

   /* 变换类型越界（transforms 数组 512 项）、空参数。 */
   mul.TransformType = (D3DTRANSFORMSTATETYPE)ARRAY_SIZE(g_device->transforms);
   CHECK(g_funcs.pfnMultiplyTransform((HANDLE)g_device, &mul) == E_INVALIDARG);
   CHECK(g_funcs.pfnMultiplyTransform(NULL, &mul) == E_INVALIDARG);
   CHECK(g_funcs.pfnMultiplyTransform((HANDLE)g_device, NULL) == E_INVALIDARG);

   /* 4. SetIdentityMatrix：直接调 D3D9Private.h 导出的函数，三组输入先把 16 个
    * 元素都填成非单位值，再逐元素核对角 1、非对角 0。全 0 一组核对角线确实
    * 被写；全 0xdeadbeef 一组核 16 个元素都被覆盖（只写对角线时其余元素仍是
    * NaN，判不等）；0xaa 一组核 0 以外的旧值都被清掉。 */
   {
      static const struct {
         const char *name;
         uint32_t fill;
      } fills[] = {
         { "all zero", 0x00000000u },
         { "all 0xdeadbeef", 0xdeadbeefu },
         { "all 0xaa", 0xaaaaaaaa }
      };
      D3DMATRIX m;
      unsigned i, w;

      for (i = 0; i < ARRAY_SIZE(fills); ++i) {
         uint32_t *bits = (uint32_t *)(void *)&m;
         for (w = 0; w < 16; ++w)
            bits[w] = fills[i].fill;
         D3D9SetIdentityMatrix(&m);
         const unsigned bad = IdentityMatrixBad(&m);
         CHECK(bad == ~0u);
         if (bad != ~0u) {
            fprintf(stderr, "  SetIdentityMatrix(%s): element [%u][%u] = "
                            "0x%08x, want %g\n", fills[i].name, bad / 4, bad % 4,
                    (unsigned)bits[bad], bad / 4 == bad % 4 ? 1.0f : 0.0f);
            fflush(stderr);
         }
      }
      printf("common  SetIdentityMatrix: identity over 16 elements in %u "
             "fills\n", (unsigned)ARRAY_SIZE(fills));
   }
}

/* ---- d3d9resource.cpp：色彩换算与 CPU↔纹理的像素内容 ---------------------- */

/* 8x8 的 32 位像素图案：像素 (x, y) = 0xff000000 | (y * 0x10 + x)，行、列都
 * 不同，拷贝错行、错列或漏拷都能看出来。 */
static unsigned
PixelPattern(unsigned x, unsigned y)
{
   return 0xff000000u | (y * 0x10u + x);
}

static uint8_t *
BuildPattern(unsigned origin_x, unsigned origin_y, unsigned width,
             unsigned height)
{
   uint8_t *bytes = (uint8_t *)malloc((size_t)width * height * 4);
   for (unsigned y = 0; y < height; ++y)
      for (unsigned x = 0; x < width; ++x)
         *(unsigned *)(void *)(bytes + ((size_t)y * width + x) * 4) =
            PixelPattern(origin_x + x, origin_y + y);
   return bytes;
}

/* 目的资源的字节里，从 (x0, y0) 起 width×height 的像素是否与期望一致 */
static bool
PixelsMatch(const uint8_t *got, unsigned pitch, unsigned x0, unsigned y0,
            const uint8_t *want, unsigned width, unsigned height)
{
   for (unsigned y = 0; y < height; ++y) {
      const uint8_t *g = got + (size_t)(y0 + y) * pitch + (size_t)x0 * 4;
      const uint8_t *w = want + (size_t)y * width * 4;
      if (memcmp(g, w, (size_t)width * 4) != 0)
         return false;
   }
   return true;
}

/* 色彩换算的浮点比较：8 位通道换出的浮点与参考值差不超过 1 个 8 位台阶 */
static bool
NearColor(float got, float want)
{
   float diff = got - want;
   if (diff < 0.0f)
      diff = -diff;
   return diff <= 1.0f / 255.0f + 1e-7f;
}

static void
test_color_to_pipe(void)
{
   /* 1. 整面 ColorFill（D3D9ColorToPipe 的线性分支）：0xff204060 换成
    * (0x20/255, 0x40/255, 0x60/255, 0xff/255)。 */
   D3DDDIARG_COLORFILL fill;
   memset(&fill, 0, sizeof(fill));
   fill.hResource = (HANDLE)g_rt;
   fill.SubResourceIndex = 0;
   fill.DstRect.right = 1024;
   fill.DstRect.bottom = 768;
   fill.Color = 0xff204060u;
   CHECK(g_funcs.pfnColorFill((HANDLE)g_device, &fill) == S_OK);
   CHECK(g_last_clear_color.f[0] == 0x20 / 255.0f);
   CHECK(g_last_clear_color.f[1] == 0x40 / 255.0f);
   CHECK(g_last_clear_color.f[2] == 0x60 / 255.0f);
   CHECK(g_last_clear_color.f[3] == 0xff / 255.0f);
   printf("color  ColorFill 0xff204060 -> %f %f %f %f (linear)\n",
          g_last_clear_color.f[0], g_last_clear_color.f[1],
          g_last_clear_color.f[2], g_last_clear_color.f[3]);

   /* 2. Clear(TARGET) 的 sRGB 分支：SRGBWRITEENABLE 打开后同一个颜色按
    * 线性→sRGB 8 位换算（D3D9ColorToPipe 的 srgb_write）。独立算式
    * 1.055*c^(1/2.4)-0.055 给 0x20/0x40/0x60 → 99/137/165（8 位；实现是查表，
    * 允许 1 个台阶）。 */
   D3DDDIARG_RENDERSTATE rs;
   rs.State = D3DDDIRS_SRGBWRITEENABLE;
   rs.Value = TRUE;
   CHECK(g_funcs.pfnSetRenderState((HANDLE)g_device, &rs) == S_OK);
   D3DDDIARG_CLEAR clear;
   memset(&clear, 0, sizeof(clear));
   clear.Flags = D3DCLEAR_TARGET;
   clear.FillColor = 0xff204060u;
   CHECK(g_funcs.pfnClear((HANDLE)g_device, &clear, 0, NULL) == S_OK);
   CHECK(NearColor(g_last_clear_color.f[0], 99 / 255.0f));
   CHECK(NearColor(g_last_clear_color.f[1], 137 / 255.0f));
   CHECK(NearColor(g_last_clear_color.f[2], 165 / 255.0f));
   CHECK(NearColor(g_last_clear_color.f[3], 255 / 255.0f));
   printf("color  Clear(sRGB) 0xff204060 -> %f %f %f %f (srgb 99/137/165)\n",
          g_last_clear_color.f[0], g_last_clear_color.f[1],
          g_last_clear_color.f[2], g_last_clear_color.f[3]);

   /* 3. 关掉 sRGB 再清一次：回到线性值。 */
   rs.Value = FALSE;
   CHECK(g_funcs.pfnSetRenderState((HANDLE)g_device, &rs) == S_OK);
   CHECK(g_funcs.pfnClear((HANDLE)g_device, &clear, 0, NULL) == S_OK);
   CHECK(g_last_clear_color.f[0] == 0x20 / 255.0f);
   CHECK(g_last_clear_color.f[2] == 0x60 / 255.0f);
}

static void
test_resource_pixel_copies(void)
{
   /* texture_map / texture_subdata / resource_create 只在本节装上：既有的同
    * 尺寸 CPU 拷贝用例依赖 texture_map 为空时走 resource_copy_region。 */
   g_pipe.base.texture_subdata = FakeTextureSubdata;
   g_pipe.base.texture_map = FakeTextureMap;
   g_pipe.base.texture_unmap = FakeTextureUnmap;
   g_screen->resource_create = FakeResourceCreate;

   D3DDDIARG_BLT blt;

   /* 1. D3D9CopyTextureToCpuDestination：视频内存纹理 → 系统内存纹理（同
    * 尺寸），读回资源的 CPU 字节原样落到目的资源的 CPU 备份。8x8 源像素逐
    * 行逐列不同，按字节核对。 */
   {
      D3D9Resource *src = NewResource(D3DDDIFMT_A8R8G8B8,
                                      D3DDDIPOOL_VIDEOMEMORY, 0x00000080,
                                      (enum pipe_format)105, 0x10000a, 8, 8, 1);
      D3D9Resource *dst = NewResource(D3DDDIFMT_A8R8G8B8,
                                      D3DDDIPOOL_SYSTEMMEM, 0x00000080,
                                      (enum pipe_format)105, 0x10000a, 8, 8, 1);
      uint8_t *src_bytes = BuildPattern(100, 200, 8, 8);
      CHECK(FakeResAttach(src->pipe_resource, src_bytes, 8, 8) != NULL);
      D3D9SubResource *dst_sub = &dst->surfaces[0];
      dst_sub->pitch = 8 * 4;
      dst_sub->size = (size_t)dst_sub->pitch * 8;
      dst_sub->cpu_dirty = true;

      memset(&blt, 0, sizeof(blt));
      blt.hSrcResource = (HANDLE)src;
      blt.SrcRect.right = 8;
      blt.SrcRect.bottom = 8;
      blt.hDstResource = (HANDLE)dst;
      blt.DstRect.right = 8;
      blt.DstRect.bottom = 8;
      const LONG destroyed_before = g_fake_res_destroyed;
      CHECK(g_funcs.pfnBlt((HANDLE)g_device, &blt) == S_OK);
      CHECK(dst_sub->data != NULL);
      CHECK(dst_sub->data_capacity >= dst_sub->size);
      CHECK(PixelsMatch(dst_sub->data, dst_sub->pitch, 0, 0, src_bytes, 8, 8));
      CHECK(!dst_sub->cpu_dirty);
      CHECK(src->surfaces[0].transfer == NULL &&
            !src->surfaces[0].transfer_on_readback);
      /* 读回资源由这次读回建、读回结束只留引用：测试放掉它，资源销毁计数 +1 */
      CHECK(src->surfaces[0].readback_resource != NULL);
      pipe_resource_reference(&src->surfaces[0].readback_resource, NULL);
      CHECK(g_fake_res_destroyed == destroyed_before + 1);
      printf("copy  texture->CPU 8x8 pixels: %s\n",
             PixelsMatch(dst_sub->data, dst_sub->pitch, 0, 0, src_bytes, 8, 8)
                ? "ok" : "FAIL");

      /* 1b. 偏移的源盒拷到偏移的目的盒：源 (2,2)-(6,6) → 目的 (1,1)-(5,5)，
       * 目的备份里只有这一块的像素被改写，且逐像素对得上。 */
      uint8_t *src_bytes2 = BuildPattern(100, 200, 8, 8);
      memcpy(FakeResFind(src->pipe_resource)->bytes, src_bytes2, 8 * 8 * 4);
      memset(dst_sub->data, 0x00, dst_sub->size);
      dst_sub->cpu_dirty = true;
      memset(&blt, 0, sizeof(blt));
      blt.hSrcResource = (HANDLE)src;
      blt.SrcRect.left = 2;
      blt.SrcRect.top = 2;
      blt.SrcRect.right = 6;
      blt.SrcRect.bottom = 6;
      blt.hDstResource = (HANDLE)dst;
      blt.DstRect.left = 1;
      blt.DstRect.top = 1;
      blt.DstRect.right = 5;
      blt.DstRect.bottom = 5;
      CHECK(g_funcs.pfnBlt((HANDLE)g_device, &blt) == S_OK);
      uint8_t *want4 = (uint8_t *)malloc(4 * 4 * 4);
      for (unsigned y = 0; y < 4; ++y)
         for (unsigned x = 0; x < 4; ++x)
            *(unsigned *)(void *)(want4 + (y * 4 + x) * 4) =
               PixelPattern(100 + 2 + x, 200 + 2 + y);
      CHECK(PixelsMatch(dst_sub->data, dst_sub->pitch, 1, 1, want4, 4, 4));
      CHECK(*(unsigned *)(void *)dst_sub->data == 0);
      free(want4);
      pipe_resource_reference(&src->surfaces[0].readback_resource, NULL);

      free(src_bytes);
      free(src_bytes2);
      free(dst_sub->data); /* owns_data 由 D3D9EnsureCpuBacking 置位 */
      dst_sub->data = NULL;
      FakeResRemove(src->pipe_resource);
      free(src->pipe_resource);
      free(src->surfaces);
      free(src);
      free(dst->surfaces);
      FakeResRemove(dst->pipe_resource);
      free(dst->pipe_resource);
      free(dst);
   }

   /* 2. D3D9CopyCpuSourceToTexture：系统内存的 CPU 备份与目的纹理同格式同
    * 尺寸，直接 texture_subdata 上传；不建 blit、不看回读。目的资源的字节
    * 等于源 CPU 备份。 */
   {
      D3D9Resource *dst = NewResource(D3DDDIFMT_A8R8G8B8,
                                      D3DDDIPOOL_VIDEOMEMORY, 0x00000080,
                                      (enum pipe_format)105, 0x10000a, 8, 8, 1);
      D3D9Resource *src = NewResource(D3DDDIFMT_A8R8G8B8,
                                      D3DDDIPOOL_SYSTEMMEM, 0x00000080,
                                      (enum pipe_format)105, 0x10000a, 8, 8, 1);
      uint8_t *src_bytes = BuildPattern(7, 9, 8, 8);
      D3D9SubResource *src_sub = &src->surfaces[0];
      src_sub->data = src_bytes;
      src_sub->data_capacity = 8 * 8 * 4;
      src_sub->pitch = 8 * 4;
      src_sub->slice_pitch = 8 * 8 * 4;
      src_sub->size = src_sub->data_capacity;
      src_sub->owns_data = false;
      src_sub->cpu_dirty = false;
      FakeResBuf *dst_bytes = FakeResAttach(dst->pipe_resource, NULL, 8, 8);
      CHECK(dst_bytes != NULL);

      const LONG ops_before = g_ops;
      const LONG copies_before = g_copy_regions;
      const LONG subdata_before = g_texture_subdata_calls;
      memset(&blt, 0, sizeof(blt));
      blt.hSrcResource = (HANDLE)src;
      blt.SrcRect.right = 8;
      blt.SrcRect.bottom = 8;
      blt.hDstResource = (HANDLE)dst;
      blt.DstRect.right = 8;
      blt.DstRect.bottom = 8;
      CHECK(g_funcs.pfnBlt((HANDLE)g_device, &blt) == S_OK);
      CHECK(g_ops == ops_before);
      CHECK(g_copy_regions == copies_before);
      CHECK(g_texture_subdata_calls == subdata_before + 1);
      CHECK(PixelsMatch(dst_bytes->bytes, dst_bytes->stride, 0, 0, src_bytes,
                        8, 8));
      CHECK(!dst->surfaces[0].cpu_dirty);
      printf("copy  CPU->texture 8x8 upload: %s\n",
             PixelsMatch(dst_bytes->bytes, dst_bytes->stride, 0, 0, src_bytes,
                         8, 8) ? "ok" : "FAIL");

      free(src_bytes);
      src_sub->data = NULL;
      free(src->surfaces);
      FakeResRemove(src->pipe_resource);
      free(src->pipe_resource);
      free(src);
      free(dst->surfaces);
      FakeResRemove(dst->pipe_resource);
      free(dst->pipe_resource);
      free(dst);
   }

   /* 3. D3D9BlitCpuOnlySourceToTexture：源没有 pipe 资源（纯 CPU），矩形尺寸
    * 不同（4x4 → 8x8）：建一张 4x4 的上传纹理、上传 CPU 字节，再 blit 到目的
    * 纹理。blit 的源盒/目的盒/格式与最近点过滤要对上，目的字节是最近点放大
    * 的 2×2 复制。 */
   {
      D3D9Resource *dst = NewResource(D3DDDIFMT_A8R8G8B8,
                                      D3DDDIPOOL_VIDEOMEMORY, 0x00000080,
                                      (enum pipe_format)105, 0x10000a, 8, 8, 1);
      D3D9Resource *src = (D3D9Resource *)calloc(1, sizeof(*src));
      src->format = D3DDDIFMT_A8R8G8B8;
      src->pool = D3DDDIPOOL_SYSTEMMEM;
      src->surf_count = 1;
      src->mip_levels = 1;
      src->surfaces = (D3D9SubResource *)calloc(1, sizeof(D3D9SubResource));
      src->surfaces[0].width = 4;
      src->surfaces[0].height = 4;
      src->surfaces[0].depth = 1;
      uint8_t *src_bytes = BuildPattern(3, 5, 4, 4);
      src->surfaces[0].data = src_bytes;
      src->surfaces[0].data_capacity = 4 * 4 * 4;
      src->surfaces[0].pitch = 4 * 4;
      src->surfaces[0].slice_pitch = 4 * 4 * 4;
      src->surfaces[0].size = src->surfaces[0].data_capacity;
      FakeResBuf *dst_bytes = FakeResAttach(dst->pipe_resource, NULL, 8, 8);
      CHECK(src->pipe_resource == NULL && dst_bytes != NULL);

      const LONG ops_before = g_ops;
      const LONG subdata_before = g_texture_subdata_calls;
      g_blit_log_count = 0;
      memset(&blt, 0, sizeof(blt));
      blt.hSrcResource = (HANDLE)src;
      blt.SrcRect.right = 4;
      blt.SrcRect.bottom = 4;
      blt.hDstResource = (HANDLE)dst;
      blt.DstRect.right = 8;
      blt.DstRect.bottom = 8;
      CHECK(g_funcs.pfnBlt((HANDLE)g_device, &blt) == S_OK);
      CHECK(g_ops == ops_before + 1);
      CHECK(g_texture_subdata_calls == subdata_before + 1);
      CHECK(g_blit_log_count == 1);
      CHECK(g_last_blit.src.resource != NULL &&
            g_last_blit.src.resource != dst->pipe_resource);
      CHECK(g_last_blit.dst.resource == dst->pipe_resource);
      CHECK(g_last_blit.src.box.x == 0 && g_last_blit.src.box.y == 0 &&
            g_last_blit.src.box.width == 4 && g_last_blit.src.box.height == 4);
      CHECK(g_last_blit.dst.box.x == 0 && g_last_blit.dst.box.y == 0 &&
            g_last_blit.dst.box.width == 8 && g_last_blit.dst.box.height == 8);
      CHECK(g_last_blit.src.format == (enum pipe_format)105 &&
            g_last_blit.dst.format == (enum pipe_format)105);
      CHECK(g_last_blit.filter == PIPE_TEX_FILTER_NEAREST);
      /* 最近点放大 2 倍：目的 (x, y) 是源 (x/2, y/2) */
      uint8_t *want8 = (uint8_t *)malloc(8 * 8 * 4);
      for (unsigned y = 0; y < 8; ++y)
         for (unsigned x = 0; x < 8; ++x)
            *(unsigned *)(void *)(want8 + (y * 8 + x) * 4) =
               PixelPattern(3 + x / 2, 5 + y / 2);
      CHECK(PixelsMatch(dst_bytes->bytes, dst_bytes->stride, 0, 0, want8, 8, 8));
      printf("copy  CPU-only 4x4 -> 8x8 blit: %s\n",
             PixelsMatch(dst_bytes->bytes, dst_bytes->stride, 0, 0, want8, 8, 8)
                ? "ok" : "FAIL");
      CHECK(!dst->surfaces[0].cpu_dirty);
      free(want8);
      free(src_bytes);
      free(src->surfaces);
      free(src);
      free(dst->surfaces);
      FakeResRemove(dst->pipe_resource);
      free(dst->pipe_resource);
      free(dst);
   }

   /* 4. D3D9ResolveThenConvertPipe：源是 4 采样的 X8R8G8B8，目的是单采样的
    * A8R8G8B8（格式不同、同尺寸）：先 blit 到中间的单采样纹理（解算），再
    * blit 到目的（换格式）。两次 blit 的源/目的/格式要对上，目的字节是解算
    * 后照拷的源像素。 */
   {
      D3D9Resource *src = NewResource(D3DDDIFMT_X8R8G8B8,
                                      D3DDDIPOOL_VIDEOMEMORY, 0x00000080,
                                      (enum pipe_format)282, 0x10000a, 4, 4, 1);
      D3D9Resource *dst = NewResource(D3DDDIFMT_A8R8G8B8,
                                      D3DDDIPOOL_VIDEOMEMORY, 0x00000080,
                                      (enum pipe_format)105, 0x10000a, 4, 4, 1);
      src->pipe_resource->nr_samples = 4;
      dst->pipe_resource->nr_samples = 1;
      uint8_t *src_bytes = BuildPattern(40, 60, 4, 4);
      CHECK(FakeResAttach(src->pipe_resource, src_bytes, 4, 4) != NULL);
      FakeResBuf *dst_bytes = FakeResAttach(dst->pipe_resource, NULL, 4, 4);
      CHECK(dst_bytes != NULL);

      const LONG ops_before = g_ops;
      const LONG destroyed_before = g_fake_res_destroyed;
      g_blit_log_count = 0;
      memset(&blt, 0, sizeof(blt));
      blt.hSrcResource = (HANDLE)src;
      blt.SrcRect.right = 4;
      blt.SrcRect.bottom = 4;
      blt.hDstResource = (HANDLE)dst;
      blt.DstRect.right = 4;
      blt.DstRect.bottom = 4;
      CHECK(g_funcs.pfnBlt((HANDLE)g_device, &blt) == S_OK);
      CHECK(g_ops == ops_before + 2);
      CHECK(g_blit_log_count == 2);
      CHECK(g_blit_log[0].src.resource == src->pipe_resource);
      CHECK(g_blit_log[0].dst.resource != dst->pipe_resource);
      CHECK(g_blit_log[0].src.format == (enum pipe_format)282 &&
            g_blit_log[0].dst.format == (enum pipe_format)282);
      CHECK(g_blit_log[1].src.resource == g_blit_log[0].dst.resource);
      CHECK(g_blit_log[1].dst.resource == dst->pipe_resource);
      CHECK(g_blit_log[1].src.format == (enum pipe_format)282 &&
            g_blit_log[1].dst.format == (enum pipe_format)105);
      CHECK(g_blit_log[1].dst.box.x == 0 && g_blit_log[1].dst.box.y == 0 &&
            g_blit_log[1].dst.box.width == 4 &&
            g_blit_log[1].dst.box.height == 4);
      CHECK(PixelsMatch(dst_bytes->bytes, dst_bytes->stride, 0, 0, src_bytes,
                        4, 4));
      printf("copy  resolve+convert 4x4: %s\n",
             PixelsMatch(dst_bytes->bytes, dst_bytes->stride, 0, 0, src_bytes,
                         4, 4) ? "ok" : "FAIL");
      /* 中间纹理在函数收尾放掉引用：销毁计数 +1 */
      CHECK(g_fake_res_destroyed == destroyed_before + 1);
      free(src_bytes);
      free(src->surfaces);
      FakeResRemove(src->pipe_resource);
      free(src->pipe_resource);
      free(src);
      free(dst->surfaces);
      FakeResRemove(dst->pipe_resource);
      free(dst->pipe_resource);
      free(dst);
   }

   /* 收掉本节装上的能力，后面的用例保持改动前的形状。 */
   g_pipe.base.texture_subdata = NULL;
   g_pipe.base.texture_map = NULL;
   g_pipe.base.texture_unmap = NULL;
   g_screen->resource_create = NULL;
}

int
main(void)
{
   g_race.partner_in_draw = CreateEventW(NULL, TRUE, FALSE, NULL);
   g_race.worker_saved = CreateEventW(NULL, TRUE, FALSE, NULL);
   g_race.partner_done = CreateEventW(NULL, TRUE, FALSE, NULL);

   FakePipeInit();
   DeviceInit();
   CHECK(g_pipe.blitter != NULL);
   if (!g_pipe.blitter || g_failures)
      return 1;

   /* 1. 单线程：每个入口都真的走到 u_blitter 的内部绘制（排除走了 CPU 路径而
    *    测不到的情况），返回 S_OK，收尾后保存槽回到占位值、绑定不是占位值。 */
   static const EntryKind all[] = {
      ENTRY_CLEAR_COLOR, ENTRY_CLEAR_DEPTH, ENTRY_COLOR_FILL,
      ENTRY_DEPTH_FILL, ENTRY_BLT, ENTRY_GENERATE_MIPS,
   };
   for (EntryKind kind : all) {
      const LONG ops = g_ops, draws = g_draws;
      const HRESULT hr = CallEntry(kind);
      printf("single %-22s hr=0x%08lx internal-ops=%ld draws=%ld\n",
             EntryName(kind), (unsigned long)hr, g_ops - ops, g_draws - draws);
      /* 后面的交叠一旦断言，abort 不刷 stdout 的缓冲 */
      fflush(stdout);
      CHECK(hr == S_OK);
      CHECK(g_ops > ops);
      CHECK(g_draws > draws);
      CHECK(g_pipe.blitter->saved_vs == BLITTER_INVALID_PTR);
      CHECK(g_pipe.vs != BLITTER_INVALID_PTR);
   }
   /* 带 mip 的纹理 5 级：生成 4 级，每级一次 blit */
   {
      const LONG ops = g_ops;
      CHECK(CallEntry(ENTRY_GENERATE_MIPS) == S_OK);
      CHECK(g_ops - ops == 4);
   }

   /* 2. 两条线程。开发板断言的形态：工作线程的 Clear 在另一条线程的内部
    *    绘制进行中进来。伙伴取已经进锁的生成 mip，以及本次补锁的 ColorFill、Blt；
    *    工作入口取所有走 u_blitter 的入口。 */
   static const EntryKind partners[] = {
      ENTRY_GENERATE_MIPS, ENTRY_COLOR_FILL, ENTRY_BLT,
   };
   static const EntryKind workers[] = {
      ENTRY_CLEAR_COLOR, ENTRY_CLEAR_DEPTH, ENTRY_COLOR_FILL,
      ENTRY_DEPTH_FILL, ENTRY_BLT,
   };
   for (EntryKind partner : partners) {
      for (EntryKind worker : workers)
         RunPair(partner, worker);
   }

   /* 3. 同尺寸 Blt 的路线（真实的 pfnBlt 入口）。形态取开发板实测
    *    （d3d9probe -fsblack 的 CreateResource shape 行）：全屏共享主表面
    *    format=21 pool=3 1920x1080 flags=0x00018881 pipe_format=105
    *    bind=0x10008a，内核把它建成第 2 段、不报 CpuVisible；64x64 离屏渲染目标
    *    format=21 pool=2 flags=0x00000081 pipe_format=105 bind=0x100082。
    *    StretchRect 读后备缓冲正中 64x64（源盒 928,508 起，开发板实测的 map
    *    失败行 box=928,508,0 64x64x1）：源映射不了，要走 blit，不走 CPU 拷贝。
    *    窗口后备缓冲（0x00001081，映射得了）的同尺寸拷贝照旧走 CPU。 */
   {
      D3D9Resource *primary =
         NewResource(D3DDDIFMT_A8R8G8B8, (D3DDDI_POOL)3, 0x00018881,
                     (enum pipe_format)105, 0x10008a, 1920, 1080, 1);
      primary->own_allocation = true;
      primary->cpu_invisible = true;
      D3D9Resource *rt64 = NewResource(D3DDDIFMT_A8R8G8B8,
                                       D3DDDIPOOL_VIDEOMEMORY, 0x00000081,
                                       (enum pipe_format)105, 0x100082, 64,
                                       64, 1);
      rt64->own_allocation = true;

      D3DDDIARG_BLT blt;
      memset(&blt, 0, sizeof(blt));
      blt.hSrcResource = (HANDLE)primary;
      blt.SrcRect.left = 928;
      blt.SrcRect.top = 508;
      blt.SrcRect.right = 992;
      blt.SrcRect.bottom = 572;
      blt.hDstResource = (HANDLE)rt64;
      blt.DstRect.right = 64;
      blt.DstRect.bottom = 64;
      LONG ops = g_ops, copies = g_copy_regions;
      HRESULT hr = g_funcs.pfnBlt((HANDLE)g_device, &blt);
      printf("route  Blt(same size) from the CPU-invisible primary: hr=0x%08lx "
             "blits=%ld cpu-copies=%ld\n", (unsigned long)hr, g_ops - ops,
             g_copy_regions - copies);
      CHECK(hr == S_OK);
      CHECK(g_ops - ops == 1);
      CHECK(g_copy_regions == copies);
      CHECK(g_last_blit.src.resource == primary->pipe_resource);
      CHECK(g_last_blit.dst.resource == rt64->pipe_resource);
      CHECK(g_last_blit.src.box.x == 928 && g_last_blit.src.box.y == 508);
      CHECK(g_last_blit.src.box.width == 64 &&
            g_last_blit.src.box.height == 64);
      CHECK(g_last_blit.dst.box.x == 0 && g_last_blit.dst.box.y == 0);
      CHECK(g_last_blit.dst.box.width == 64 &&
            g_last_blit.dst.box.height == 64);
      CHECK(g_last_blit.filter == PIPE_TEX_FILTER_NEAREST);

      /* GetFrontBufferData 的形态：前缓冲（主表面）整面拷进运行时的暂存面
       * （flags=0x00000000 pool=3 1920x1080 bind=0x100002）。 */
      D3D9Resource *front_tmp =
         NewResource(D3DDDIFMT_A8R8G8B8, (D3DDDI_POOL)3, 0x00000000,
                     (enum pipe_format)105, 0x100002, 1920, 1080, 1);
      memset(&blt, 0, sizeof(blt));
      blt.hSrcResource = (HANDLE)primary;
      blt.SrcRect.right = 1920;
      blt.SrcRect.bottom = 1080;
      blt.hDstResource = (HANDLE)front_tmp;
      blt.DstRect.right = 1920;
      blt.DstRect.bottom = 1080;
      ops = g_ops;
      copies = g_copy_regions;
      hr = g_funcs.pfnBlt((HANDLE)g_device, &blt);
      printf("route  Blt(front buffer to the runtime staging surface): "
             "hr=0x%08lx blits=%ld cpu-copies=%ld\n", (unsigned long)hr,
             g_ops - ops, g_copy_regions - copies);
      CHECK(hr == S_OK);
      CHECK(g_ops - ops == 1);
      CHECK(g_copy_regions == copies);
      CHECK(g_last_blit.dst.resource == front_tmp->pipe_resource);

      /* 窗口后备缓冲（映射得了）同尺寸拷到离屏渲染目标：照旧 CPU。 */
      memset(&blt, 0, sizeof(blt));
      blt.hSrcResource = (HANDLE)g_rt;
      blt.SrcRect.right = 64;
      blt.SrcRect.bottom = 64;
      blt.hDstResource = (HANDLE)rt64;
      blt.DstRect.right = 64;
      blt.DstRect.bottom = 64;
      ops = g_ops;
      copies = g_copy_regions;
      hr = g_funcs.pfnBlt((HANDLE)g_device, &blt);
      printf("route  Blt(same size) from the CPU-visible window back buffer: "
             "hr=0x%08lx blits=%ld cpu-copies=%ld\n", (unsigned long)hr,
             g_ops - ops, g_copy_regions - copies);
      fflush(stdout);
      CHECK(hr == S_OK);
      CHECK(g_ops == ops);
      CHECK(g_copy_regions - copies == 1);
   }

   /* 4. 设备状态门的失败返回码、临时 pipe_surface 的引用释放，以及 3D 读取
    *    解码/视频处理表面之前的 GPU 等待（D3D9VideoWaitBefore3DRead）。 */
   test_device_failure_result();
   test_release_pipe_surface();
   test_video_wait_before_3d_read();

   /* 5. d3d9common.cpp 的对象构造/常量范围/矩阵乘法，d3d9resource.cpp 的色彩
    *    换算数值与 CPU↔纹理的像素内容。 */
   test_common_object_and_math();
   test_color_to_pipe();
   test_resource_pixel_copies();

   if (g_failures) {
      fprintf(stderr, "D3D9PipeLock_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("D3D9PipeLock_test: all passed\n");
   return 0;
}
