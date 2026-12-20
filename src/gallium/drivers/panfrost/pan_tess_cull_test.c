/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 画面全被剪掉时的跳过判据（pan_tess_cull.h），主机单测。
 *
 * 判据在细分接几何着色器的三遍（算数一遍、整链重录、没有几何着色器的老路）与不带
 * 细分的几何着色器绘制上共用一份，这里按驱动取值的方式把三项输入传入给同一个纯函数：
 *   - 剪没剪空：按 panfrost_batch::scissor_culls_everything 的置法算（pan_cmdstream.c
 *     的 panfrost_emit_viewport：批的帧缓冲换过尺寸，或视口与剪刀截出来的范围为空）；
 *   - 声明用到的流输出槽位图：panfrost_uncompiled_shader::stream_output 的
 *     output_buffer 位图（pan_gs.c 的 pan_gs_so_used），与几何链计划里的 so_used 同一条；
 *   - 绑了目标的槽位图：ctx->streamout.targets 里非空的那些。
 *
 * 真实输入的出处（本机参照设备 WARP 上这十二项都过；开发板尚未运行过细分）：
 *   - 九项走到"接几何着色器、没有渲染目标"这一路的绑定形态：不绑渲染目标
 *     （OMSetRenderTargets 传 0 个，fl11probe.c 的 8988、11208 行一带），帧缓冲因此是
 *     0×0、批按 1×1 记为替换尺寸；把流输出对象绑在几何着色器槽（GSSetShader 传它），
 *     流输出的目标绑在 SO 槽（SOSetTargets）；域字节码建的那只取
 *     D3D11_SO_NO_RASTERIZED_STREAM（mk_ds_so，8636～8648 行），几何着色器字节码建的
 *     那只有单流与双流两种（mk_gs_so，10419～10441 行）。
 *   - 一条记录四个分量、16 字节，声明的四条都落在 0 号缓冲（g_tess_so_decl，
 *     8603～8608 行）→ 声明用到的槽位图 0x1；单流绑 1 个目标 → 绑定位图 0x1。
 *   - 双流那一组（tess_gs 的两个流）声明落在 0 号与 1 号缓冲（mk_gs_so 的 decl2）→
 *     位图 0x3，两个目标都绑上 → 绑定位图 0x3。
 *   - 不受影响的三项（tess_stats、tess_raster、tess_winding）绑 64×64 的渲染目标并设
 *     同样的视口 → 没有换过尺寸、范围非空，即"画面没被剪掉"。
 *   - 前端从不置光栅化丢弃（d3d10umd 的 Rasterizer.cpp 不写 rasterizer_discard），
 *     rasterizer_discard 为真那一支按 GL 与防御性的取值各测一遍。
 *
 * 断言分三类：开发板会遇到的输入上，改前的写法判"整笔跳过"、改后的判"执行计算段、
 * 只有光栅化没有像素"；没有流输出目标的输入仍判整笔跳过；不带细分的几何着色器那一路
 * 在同样的输入对上，结论与改前的写法逐组相同（那条路的行为不能变）。另有一组核
 * 光栅化之前各级写外部内存或管线统计查询正在计数时（第四个参数）剪空也不整笔跳过
 *（test_stage_side_effects，输入未上板）。
 *
 * test_board_level11_no_viewport 核 11_x 设备上的形态：没有附件的帧缓冲是
 * 16384×16384、不换尺寸，前端没设视口时同样剪空；这一批的剪刀框（pan_fb_size.h 的
 * pan_fb_scissor_box）不能是反向框，写流输出的 IDVS 剔除全部图元
 *（pan_tess_cull_idvs_cull_all）。
 * 文档：D11-TESS
 */

#include <stdio.h>

#include "pan_fb_size.h"
#include "pan_tess_cull.h"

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

/* 改前的写法（改动停在这里的提交上的那两段，作对照断言用）：
 *   - 细分接几何着色器的一遍：!(这一遍是几何链那一遍 && 计划里的 so_used) &&
 *     (光栅化丢弃 || 剪空)。算数一遍没有几何链的计划，so_used 取 0；
 *   - 不带细分的几何着色器绘制：!计划里的 so_used && (光栅化丢弃 || 剪空)。
 * want_skips 传这两个写法各自的结论，断言把改后的判据与它逐项比对。 */
static bool
old_skips_tess_pass(bool gs_pass, uint32_t plan_so_used, bool discard,
                    bool culls_everything)
{
   return !(gs_pass && plan_so_used) && (discard || culls_everything);
}

static bool
old_skips_gs_draw(uint32_t plan_so_used, bool discard, bool culls_everything)
{
   return !plan_so_used && (discard || culls_everything);
}

/* 驱动里这一批剪没剪空：与 panfrost_emit_viewport 同一式子（视口与剪刀截出来的
 * 范围为空）。 */
static bool
batch_culls_everything(unsigned fb_width, unsigned fb_height, float vp_minx,
                       float vp_miny, float vp_maxx, float vp_maxy,
                       const struct pan_fb_range *scissor)
{
   struct pan_fb_batch_size fb = pan_fb_batch_size(fb_width, fb_height);
   struct pan_fb_range range =
      pan_fb_clip_range(fb, vp_minx, vp_miny, vp_maxx, vp_maxy, scissor);

   return range.minx >= range.maxx || range.miny >= range.maxy;
}

static const char *
action_name(enum pan_tess_cull_action action)
{
   switch (action) {
   case PAN_TESS_CULL_RUN:
      return "run";
   case PAN_TESS_CULL_RAST:
      return "rast-only-skipped";
   case PAN_TESS_CULL_DRAW:
      return "skip-whole-draw";
   }

   return "unknown";
}

/* 整笔跳过的结论：驱动三处（细分的三遍与几何着色器那一路）都只在
 * PAN_TESS_CULL_DRAW 时不派发这一笔。 */
static bool
skips_whole_draw(bool discard, bool culls_everything, uint32_t declared,
                 uint32_t bound)
{
   return pan_tess_cull_decide(discard, culls_everything,
                               pan_tess_cull_written_so_slots(declared, bound), false)
          == PAN_TESS_CULL_DRAW;
}

/* 开发板会遇到的输入：探针九项的绑定形态——不绑渲染目标（前端在 10_x 上交
 * 8192×8192）、不设视口因而剪空、几何着色器（或域字节码建的流输出对象）声明流输出 0 号槽、绑了 1 个目标、
 * 细分接几何着色器。改前的写法在算数一遍判整笔跳过，改后判"计算段正常、只有光栅化
 * 没有像素"。 */
static void
test_board_no_render_target(void)
{
   const bool culls =
      batch_culls_everything(8192, 8192, 0.0f, 0.0f, 0.0f, 0.0f, NULL);
   const uint32_t declared = 0x1u;
   const uint32_t bound = 0x1u;
   const uint32_t written = pan_tess_cull_written_so_slots(declared, bound);

   CHECK(culls, "framebuffer 8192x8192 with no attachment and no viewport: the "
                "batch is not reported as culling everything");
   CHECK(batch_culls_everything(0, 0, 0.0f, 0.0f, 0.0f, 0.0f, NULL),
         "framebuffer 0x0 from another frontend, no viewport: the batch is not "
         "reported as culling everything");
   CHECK(!batch_culls_everything(8192, 8192, 0.0f, 0.0f, 64.0f, 64.0f, NULL),
         "framebuffer 8192x8192 with no attachment, 64x64 viewport: the batch "
         "culls everything (occlusion queries would count 0)");

   CHECK(written == 0x1u, "slot 0 declared and 1 target bound: written slots "
                          "0x%x, want 0x1", written);

   /* 改前的写法：算数一遍（gs_pass 为假、拿不到 so_used）判跳过——这正是开发板上
    * 流输出 0 条记录的那一处 */
   CHECK(old_skips_tess_pass(false, 0u, false, culls),
         "old test at the counting pass: expected it to skip the whole draw "
         "(that is the bug being fixed)");
   /* 改前的写法对几何链那一遍不跳（计划里的 so_used 就是声明用到的槽位图），两遍因此
    * 分叉：算数一遍跳掉之后，那一遍根本轮不到 */
   CHECK(!old_skips_tess_pass(true, declared, false, culls),
         "old test at the geometry pass with so_used 0x%x: expected it to keep "
         "the pass", declared);

   const enum pan_tess_cull_action action =
      pan_tess_cull_decide(false, culls, written, false);

   CHECK(action == PAN_TESS_CULL_RAST,
         "no render target, stream output declared and bound: action is %s, "
         "want rast-only-skipped (compute segments run, only pixels have "
         "nowhere to go)", action_name(action));

   /* 三遍用同一个判据：算数一遍与整链重录都不整笔跳过（上面那条结论就是它），
    * 老路（没有几何着色器，声明位图为 0）仍整笔跳过 */
   CHECK(skips_whole_draw(false, culls, 0u, bound),
         "the old path (no geometry shader, so no declared slots): skipped as "
         "a whole even with a target bound");
}

/* 声明了流输出但一个目标都没绑：没绑目标的槽按已满的缓冲处理，这一笔没有写得出去
 * 的记录，剪空时整笔跳过。 */
static void
test_declared_without_target(void)
{
   const bool culls = batch_culls_everything(0, 0, 0.0f, 0.0f, 0.0f, 0.0f, NULL);
   const uint32_t declared = 0x1u;
   const uint32_t written = pan_tess_cull_written_so_slots(declared, 0u);

   CHECK(written == 0u, "slot 0 declared, no target bound: written slots 0x%x, "
                        "want 0", written);

   CHECK(pan_tess_cull_decide(false, culls, written, false) == PAN_TESS_CULL_DRAW,
         "declared slot without a target: action is %s, want skip-whole-draw",
         action_name(pan_tess_cull_decide(false, culls, written, false)));

   CHECK(skips_whole_draw(false, culls, declared, 0u),
         "declared slot without a target: the draw runs anyway");

   /* 没剪空时这一形态正常绘制与光栅化（D3D11 功能规范 14.6 节：没绑目标的槽按已满的
    * 缓冲处理），计划上传给这个槽填 0 字节的缓冲；旧的整笔丢弃已删除 */
   CHECK(old_skips_tess_pass(true, declared, false, culls) == false,
         "old test at the geometry pass with so_used 0x%x and no target: it "
         "would have dispatched the chain into a slot with no target",
         declared);
}

/* 双流那一组（探针 tess_gs 的两个流）：两个槽都绑着目标时正常写；只绑 0 号槽时
 * 1 号槽按已满的缓冲处理，0 号槽照写，剪空时计算段正常。 */
static void
test_two_streams(void)
{
   const bool culls = batch_culls_everything(0, 0, 0.0f, 0.0f, 0.0f, 0.0f, NULL);
   const uint32_t declared = 0x3u;

   CHECK(pan_tess_cull_written_so_slots(declared, 0x3u) == 0x3u,
         "two streams, both slots bound: written slots 0x%x, want 0x3",
         pan_tess_cull_written_so_slots(declared, 0x3u));

   CHECK(pan_tess_cull_decide(false, culls,
                              pan_tess_cull_written_so_slots(declared, 0x3u), false) ==
            PAN_TESS_CULL_RAST,
         "two streams, both slots bound: the draw is skipped as a whole");

   CHECK(pan_tess_cull_written_so_slots(declared, 0x1u) == 0x1u,
         "two streams, slot 1 without a target: written slots 0x%x, want 0x1",
         pan_tess_cull_written_so_slots(declared, 0x1u));

   CHECK(!skips_whole_draw(false, culls, declared, 0x1u),
         "two streams, slot 1 without a target: the draw is skipped although "
         "slot 0 is written");
}

/* 光栅化丢弃（rasterizer_discard）：与剪空同一条处置——写流输出时计算段正常，
 * 不写时整笔跳过。前端从不置这一项，两条各按取值测一遍。 */
static void
test_rasterizer_discard(void)
{
   CHECK(pan_tess_cull_decide(true, false, 0x1u, false) == PAN_TESS_CULL_RAST,
         "rasterizer discard with stream output: action is %s, want "
         "rast-only-skipped",
         action_name(pan_tess_cull_decide(true, false, 0x1u, false)));

   CHECK(pan_tess_cull_decide(true, false, 0u, false) == PAN_TESS_CULL_DRAW,
         "rasterizer discard without stream output: action is %s, want "
         "skip-whole-draw",
         action_name(pan_tess_cull_decide(true, false, 0u, false)));

   CHECK(old_skips_gs_draw(0x1u, true, false) ==
            (pan_tess_cull_decide(true, false, 0x1u, false) == PAN_TESS_CULL_DRAW),
         "rasterizer discard with stream output: the geometry shader path's "
         "old conclusion and the new test differ");
}

/* 绑了渲染目标的三项（tess_stats、tess_raster、tess_winding）：64×64 的目标与同样的
 * 视口，没有换过尺寸、范围非空 → 画面没被剪掉，各段正常派发，带不带流输出都一样。 */
static void
test_not_culled(void)
{
   const struct pan_fb_range scissor = {.minx = 0,
                                        .miny = 0,
                                        .maxx = 64,
                                        .maxy = 64};

   CHECK(!batch_culls_everything(64, 64, 0.0f, 0.0f, 64.0f, 64.0f, &scissor),
         "64x64 render target with a matching viewport and scissor: the batch "
         "is reported as culling everything");

   CHECK(pan_tess_cull_decide(false, false, 0x1u, false) == PAN_TESS_CULL_RUN,
         "nothing culled, stream output written: action is %s, want run",
         action_name(pan_tess_cull_decide(false, false, 0x1u, false)));

   CHECK(pan_tess_cull_decide(false, false, 0u, false) == PAN_TESS_CULL_RUN,
         "nothing culled, no stream output: action is %s, want run",
         action_name(pan_tess_cull_decide(false, false, 0u, false)));
}

/* 有附件但视口与帧缓冲无交（视口整张在左边界之外）：范围为空，也是剪空。
 * 这一支同样只看写不写流输出。 */
static void
test_empty_scissor_range(void)
{
   const bool culls = batch_culls_everything(800, 600, -100.0f, 0.0f, -50.0f,
                                             600.0f, NULL);

   CHECK(culls, "viewport left of the 800x600 framebuffer: the batch is not "
                "reported as culling everything");

   CHECK(pan_tess_cull_decide(false, culls, 0x1u, false) == PAN_TESS_CULL_RAST,
         "empty range with stream output: action is %s, want rast-only-skipped",
         action_name(pan_tess_cull_decide(false, culls, 0x1u, false)));

   CHECK(pan_tess_cull_decide(false, culls, 0u, false) == PAN_TESS_CULL_DRAW,
         "empty range without stream output: action is %s, want "
         "skip-whole-draw",
         action_name(pan_tess_cull_decide(false, culls, 0u, false)));
}

/* 不带细分的几何着色器那一路（panfrost_gs_single_draw）改用同一个判据之后，
 * 结论与改前的写法逐组相同：两项目光栅化丢弃与剪空 × 计划里带不带流输出。 */
static void
test_same_as_old_geometry_path(void)
{
   const uint32_t cases_so_used[] = {0u, 0x1u, 0xfu};
   const bool cases_discard[] = {false, true};
   const bool cases_culls[] = {false, true};

   for (unsigned s = 0; s < 3; s++) {
      for (unsigned d = 0; d < 2; d++) {
         for (unsigned c = 0; c < 2; c++) {
            const uint32_t so_used = cases_so_used[s];
            const bool discard = cases_discard[d];
            const bool culls = cases_culls[c];

            const bool old_skips =
               old_skips_gs_draw(so_used, discard, culls);
            const bool new_skips =
               pan_tess_cull_decide(discard, culls, so_used, false) ==
               PAN_TESS_CULL_DRAW;

            CHECK(old_skips == new_skips,
                  "geometry shader path: so_used 0x%x, rasterizer discard %d, "
                  "culls everything %d: old says %s, new says %s", so_used,
                  discard, culls, old_skips ? "skip" : "dispatch",
                  new_skips ? "skip" : "dispatch");
         }
      }
   }
}

/* 不处理空范围的剪刀框打包：上界直接减 1，空范围得到
 * 反向框。作对照断言用。 */
static struct pan_fb_range
old_scissor_box(struct pan_fb_range range)
{
   range.maxx--;
   range.maxy--;
   return range;
}

/* 开发板 11_0 设备上流输出零记录的那一批的真实输入：fl11probe 的 tess_domain_so 与
 * tess_cull 不绑渲染目标、不调 RSSetViewports，在只运行 -tess 的一轮里排在第一个设视口
 * 的 tess_stats 之前。前端在 11_x 上把没有附件的帧缓冲换成 16384×16384
 *（OutputMerger.cpp），视口状态保持初值（translate 与 scale 全 0），不开剪刀测试。
 *
 *   - 这一批剪空，写流输出的这一笔判 PAN_TESS_CULL_RAST（正常派发 IDVS）；
 *   - 改前的打包得到下界 1、上界 0 的反向框，开发板上这些绘制的流输出全是零记录
 *    （当时驱动的流输出写记录读到 "XFB trace draw #1: 0 records, 0 blocked"，rast 的
 *     间接参数 {3, 1, 0} 已正确读到；这项写记录现已从驱动删除）；
 *   - 改后的剪刀框上界不小于下界，并且把正反两面都剔除；RK_GS_DEBUG 位 3 只取消剔除。 */
static void
test_board_level11_no_viewport(void)
{
   const struct pan_fb_batch_size fb = pan_fb_batch_size(16384, 16384);
   const struct pan_fb_range range =
      pan_fb_clip_range(fb, 0.0f, 0.0f, 0.0f, 0.0f, NULL);
   const bool culls = batch_culls_everything(16384, 16384, 0.0f, 0.0f, 0.0f,
                                             0.0f, NULL);
   const struct pan_fb_range old_box = old_scissor_box(range);
   const struct pan_fb_range box = pan_fb_scissor_box(range);

   CHECK(culls, "16384 square, viewport never set: the batch is not reported as "
                "culling everything");
   CHECK(pan_tess_cull_decide(false, culls, 0x1u, false) == PAN_TESS_CULL_RAST,
         "16384 square, viewport never set, slot 0 written: action %s, want "
         "rast-only-skipped",
         action_name(pan_tess_cull_decide(false, culls, 0x1u, false)));

   /* 对照：改前的打包是反向框 */
   CHECK(old_box.minx > old_box.maxx && old_box.miny > old_box.maxy,
         "16384 square, viewport never set: the old packing gives (%u, %u)-(%u, "
         "%u), expected an inverted box",
         old_box.minx, old_box.miny, old_box.maxx, old_box.maxy);

   CHECK(box.maxx >= box.minx && box.maxy >= box.miny,
         "16384 square, viewport never set: scissor box (%u, %u)-(%u, %u) is "
         "inverted",
         box.minx, box.miny, box.maxx, box.maxy);
   CHECK(pan_tess_cull_idvs_cull_all(false, culls, 0u),
         "16384 square, viewport never set: the stream output IDVS does not "
         "cull every primitive");
   CHECK(!pan_tess_cull_idvs_cull_all(false, culls,
                                      PAN_TESS_CULL_DEBUG_KEEP_FACES),
         "16384 square, viewport never set, RK_GS_DEBUG 8: faces still culled");

   /* 设过视口（tess_stats 起的 64×64）之后：不剪空，不剔除，剪刀框与改前相同 */
   {
      const struct pan_fb_range set =
         pan_fb_clip_range(fb, 0.0f, 0.0f, 64.0f, 64.0f, NULL);
      const struct pan_fb_range a = pan_fb_scissor_box(set);
      const struct pan_fb_range b = old_scissor_box(set);

      CHECK(!batch_culls_everything(16384, 16384, 0.0f, 0.0f, 64.0f, 64.0f,
                                    NULL),
            "16384 square, 64x64 viewport: the batch culls everything");
      CHECK(!pan_tess_cull_idvs_cull_all(false, false, 0u),
            "not culled: every primitive is culled");
      CHECK(a.minx == b.minx && a.miny == b.miny && a.maxx == b.maxx &&
               a.maxy == b.maxy && a.maxx == 63 && a.maxy == 63,
            "16384 square, 64x64 viewport: scissor box (%u, %u)-(%u, %u), want "
            "(0, 0)-(63, 63) as before",
            a.minx, a.miny, a.maxx, a.maxy);
   }

   /* 别的前端的 0×0（尺寸 1×1）、没有设视口：范围为空 [1, 1)，剪刀框收成
    * (1, 1)-(1, 1) 一格，不反向 */
   {
      const struct pan_fb_range small = pan_fb_clip_range(
         pan_fb_batch_size(0, 0), 0.0f, 0.0f, 0.0f, 0.0f, NULL);
      const struct pan_fb_range a = pan_fb_scissor_box(small);

      CHECK(a.minx == 1 && a.miny == 1 && a.maxx == 1 && a.maxy == 1,
            "0x0, no viewport: scissor box (%u, %u)-(%u, %u), want (1, 1)-(1, 1)",
            a.minx, a.miny, a.maxx, a.maxy);
   }

   /* 剪刀与视口无交、下界大于上界的空范围：同样不打反向框 */
   {
      const struct pan_fb_range scissor = {.minx = 100, .miny = 100,
                                           .maxx = 200, .maxy = 200};
      const struct pan_fb_range r =
         pan_fb_clip_range(fb, 0.0f, 0.0f, 64.0f, 64.0f, &scissor);
      const struct pan_fb_range a = pan_fb_scissor_box(r);

      CHECK(a.maxx >= a.minx && a.maxy >= a.miny,
            "scissor right of the viewport: scissor box (%u, %u)-(%u, %u) is "
            "inverted",
            a.minx, a.miny, a.maxx, a.maxy);
   }
}

/* 光栅化之前各级的其他结果：几何或顶点着色器写 UAV（D3D11 的 UAV 在各级都可绑），
 * 或管线统计查询正在计数。剪空时这一笔没有流输出也不能整笔跳过——计算段正常派发，
 * 内存写与 VS、GS、HS、DS 各级的计数才会发生；没剪空时正常绘制；三样都没有时仍整笔
 * 跳过。剪空的输入取上面两种来路：视口在帧缓冲之外（剪刀范围为空）与光栅化丢弃。 */
static void
test_stage_side_effects(void)
{
   const bool culls = batch_culls_everything(800, 600, -100.0f, 0.0f, -50.0f,
                                             600.0f, NULL);

   CHECK(culls, "viewport left of the 800x600 framebuffer: the batch is not "
                "reported as culling everything");

   CHECK(pan_tess_cull_decide(false, culls, 0u, true) == PAN_TESS_CULL_RAST,
         "empty range, no stream output, a stage writes memory or statistics "
         "are counted: action is %s, want rast-only-skipped",
         action_name(pan_tess_cull_decide(false, culls, 0u, true)));
   CHECK(pan_tess_cull_decide(true, false, 0u, true) == PAN_TESS_CULL_RAST,
         "rasterizer discard, no stream output, a stage writes memory or "
         "statistics are counted: action is %s, want rast-only-skipped",
         action_name(pan_tess_cull_decide(true, false, 0u, true)));
   CHECK(pan_tess_cull_decide(false, culls, 0x1u, true) == PAN_TESS_CULL_RAST,
         "empty range, stream output and other results: action is %s, want "
         "rast-only-skipped",
         action_name(pan_tess_cull_decide(false, culls, 0x1u, true)));
   CHECK(pan_tess_cull_decide(false, false, 0u, true) == PAN_TESS_CULL_RUN,
         "nothing culled, a stage writes memory: action is %s, want run",
         action_name(pan_tess_cull_decide(false, false, 0u, true)));
   CHECK(pan_tess_cull_decide(false, culls, 0u, false) == PAN_TESS_CULL_DRAW,
         "empty range, nothing written out: action is %s, want "
         "skip-whole-draw",
         action_name(pan_tess_cull_decide(false, culls, 0u, false)));
}

int
main(void)
{
   test_board_no_render_target();
   test_board_level11_no_viewport();
   test_declared_without_target();
   test_two_streams();
   test_rasterizer_discard();
   test_not_culled();
   test_empty_scissor_range();
   test_same_as_old_geometry_path();
   test_stage_side_effects();

   if (failures) {
      printf("pan_tess_cull: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_tess_cull: all passed\n");
   return 0;
}
