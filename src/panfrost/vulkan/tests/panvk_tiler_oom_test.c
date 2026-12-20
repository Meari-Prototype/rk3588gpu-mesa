/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * tiler OOM 异常处理程序（csf/panvk_vX_exception_handler.c 的
 * cs_emit_tiler_oom_handler，内含 cs_copy_ir_fbd）的单测。用驱动自己的函数在
 * 主机内存里生成处理程序，再用主机上的命令流求值器（tests/panvk_cs_eval.h）逐条
 * 执行，核对：
 *   1. 三十二个变体（有无命令流追踪 × 有无深度模板扩展 × 1～8 个渲染目标）都能
 *      放进一格 PANVK_TILER_OOM_HANDLER_MAX_SIZE，返回的长度之后没有指令（片元
 *      子队列按整格执行，长度之后的部分由驱动填 NOP）；
 *   2. 开发板的输入：无附件通道开 256 层（0 个颜色附件按 1 个渲染目标、无深度
 *      模板扩展），16384x16384，32 个平铺器描述符，每个 8 层。按内存不足出现的
 *      时刻摆三种描述符状态：
 *      - 首次处理，当前绘制分块到第 k 个描述符（k 取 0、20、31），之后的描述符
 *        多边形列表为 0；
 *      - 同一次绘制里的第二次处理：上一次处理在第 20 个描述符，之前的已被清零，
 *        第 20～27 个重新分块，之后为 0；
 *      - 单层通道，唯一的描述符已分块。
 *      每次 RUN_FRAGMENT 时：FBD_POINTER 是暂存描述符地址加指针标记；暂存描述符
 *      的 Tiler 一项在本层的平铺器描述符已分块时是该描述符的地址，未分块时是 0；
 *      含首发顶点的第 11 字与本层的普通描述符相同；其余各字（帧缓冲、深度模板
 *      扩展、各渲染目标）与本轮增量渲染描述符数组里本层的那一份相同（首次处理用
 *      第一轮的数组，之后用中间轮的）。片元作业按描述符数组的次序发出，共 256
 *      次；FINISH_FRAGMENT 共 32 次；处理之后每个描述符的多边形列表与两个完成块
 *      指针为 0，计数加一，处理程序改过的寄存器（含 FBD_POINTER 与 38、39 号）
 *      复原，三组增量渲染描述符与普通描述符没有被改写，返回的长度之后没有指令；
 *   3. 两个渲染目标加深度模板扩展（指针标记 7）的同一组核对：读写基址不带标记。
 *   5. 稀疏的多视图掩码（视图 0、9、15）：描述符数组里只有 3 份，平铺器描述符
 *      按最高视图号有 2 个。片元作业 3 次，第 n 份的 Tiler 是第 n 个启用视图所在
 *      的平铺器描述符，FINISH_FRAGMENT 2 次。
 *   4. 诊断记录（PANVK_DEBUG=tiler_oom_diag，csf/panvk_tiler_oom_diag.h）：带
 *      诊断指令的变体同样放得进一格；开发板的输入下，一轮记录的头、每个描述符
 *      入口处的完成块指针与多边形列表、交还之前的完成块指针与处理之前描述符里
 *      的值相同，可记录的轮数减一、下一轮的地址前进一格；轮数用完时记录区不
 *      变、第二段写进丢弃区；带诊断时第 1～3 项的核对结果不变。汇总函数按同一
 *      输入给出已分块的描述符个数与首尾下标，并数出分过块却没有完成块的描述符。
 *
 *   6. 分块指针表的预算（panvk_csf_tiler_bin_ptr_budget）：开发板层数扫描的 17 组
 *      按"一个描述符的表不跨堆块、按每个分块 16 字节计"推出的
 *      通过与失败、通过各组堆增长到的块数与实测逐组相同；新预算下这 17 组与
 *      256 层 16384x16384 每个描述符的表都放得进一块，全部描述符的表不超过堆的
 *      上限，实测通过的各组层级掩码不变。
 *
 * 渲染与分块本身在主机上执行不了；片元作业取多边形列表为 0 的描述符时硬件读不读
 * 地址 0 时是否不再设备移除，由开发板判据判定。
 */
// 文档：VK-CMD-GFX

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drm-uapi/panthor_drm.h"

/* 这个头里有几个只给驱动源文件用的 static 函数，本测不调用。未用函数的告警在
 * 编译单元末尾报出，按那里的告警设置判定，因此对整个文件关掉。 */
#ifdef __clang__
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include "panvk_cmd_buffer.h"
#include "panvk_tiler_oom_diag.h"

#include "pan_desc.h"

#include "panvk_cs_eval.h"

/* 命令流接口参数。
 * - 寄存器数 96、不保留的寄存器数 4：开发板实测，记在
 *   rk3588gpu-win/docs/external/mali-g610/board.md 的"每 CS 工作寄存器 / scoreboard / 非保留"
 *   一行；d3d12 单测的假内核（src/panfrost/d3d12/tests/d3d12_fake_kmod.c）同样把
 *   cs_reg_count 96 记为开发板实测。
 * - 记分板数 8：按假设值取。board.md 的同一行记为 8，d3d12 单测的假内核把
 *   scoreboard_slot_count 列为假设值。本测里它只决定处理程序里 WAIT 的掩码
 *   （board_all_iters_mask），不影响被核对的描述符、寄存器与作业次序。 */
#define BOARD_CS_REG_COUNT 96u
#define BOARD_UNPRESERVED_REGS 4u
#define BOARD_SB_COUNT 8u

#define LAYERS_256 256u

/* 求值器的内存：互不重叠。 */
#define CTX_ADDR 0x10000000ull
#define FBD_ADDR 0x20000000ull
#define TD_ADDR 0x30000000ull
#define DUMP_ADDR 0x40000000ull
#define DUMP_SIZE 4096u
#define DIAG_ADDR 0x48000000ull
/* 已分块的描述符的多边形列表与完成块指针取的假地址（不在求值器内存里：处理程序
 * 只把它们交给作业或清零，不读它们指向的内容）。 */
#define POLY_BASE 0x50000000ull
#define CHUNK_BASE 0x60000000ull

/* 三轮增量渲染的描述符数组，每轮一段。 */
#define IR_FBD_ADDR(pass) (0x28000000ull + (uint64_t)(pass) * 0x1000000ull)

/* 增量渲染描述符数组里第 index 份的第 w 字：按轮次、份数与字号可辨认的花样，
 * 与普通描述符的花样（layer_word）不重合。 */
#define IR_WORD(pass, index, w)                                                \
   (0x10000000u * ((pass) + 1) | ((uint32_t)(index) << 12) | (w))

static unsigned failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         failures++;                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
      }                                                                        \
   } while (0)

static uint16_t
board_all_iters_mask(void)
{
   const uint32_t iter_count =
      MIN2(BOARD_SB_COUNT - PANVK_SB_ITER_START, PANVK_SB_ITER_COUNT);

   return BITFIELD_RANGE(PANVK_SB_ITER_START, iter_count);
}

static size_t
emit_handler(uint64_t *code, bool has_zs_ext, uint32_t rt_count, bool tracing,
             bool diag, bool *valid)
{
   const struct drm_panthor_csif_info csif = {
      .cs_reg_count = BOARD_CS_REG_COUNT,
      .unpreserved_cs_reg_count = BOARD_UNPRESERVED_REGS,
   };
   const struct cs_buffer mem = {
      .cpu = code,
      .gpu = 0x70000000ull,
      .capacity = PANVK_TILER_OOM_HANDLER_MAX_SIZE / sizeof(uint64_t),
   };
   uint32_t dump_size;

   memset(code, 0, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   return panvk_per_arch(cs_emit_tiler_oom_handler)(
      &csif, board_all_iters_mask(), mem, has_zs_ext, rt_count, tracing, diag,
      valid, &dump_size);
}

/* 一次处理的输入与核对状态。 */
struct oom_case {
   const char *name;
   bool has_zs_ext;
   uint32_t rt_count;
   uint32_t layer_count;
   /* 0 表示首次处理（第一轮配置），1 表示之后的处理（中间轮配置）。 */
   uint32_t counter;
   /* 已分块的描述符区间 [tiled_first, tiled_last]。 */
   uint32_t tiled_first, tiled_last;
   /* 处理程序带不带诊断指令；带时进入处理程序时还能记录的轮数。 */
   bool diag;
   uint32_t diag_rounds_left;
   /* 非 0 时是多视图掩码：描述符数组里每个启用的视图一份，layer_count 不用。 */
   uint32_t view_mask;
};

struct oom_state {
   const struct oom_case *c;
   struct panvk_cs_subqueue_context *ctx;
   uint8_t *fbds;
   uint8_t *ir_fbds[PANVK_IR_PASS_COUNT];
   uint8_t *tds;
   uint32_t fbd_size;
   /* 描述符数组里的份数（启用的层数）。 */
   uint32_t fbd_count;
   uint32_t td_count;
   uint32_t tag;
   uint32_t frag_runs;
   uint32_t finish_runs;
};

static uint32_t
td_size(void)
{
   return pan_size(TILER_CONTEXT);
}

static bool
td_is_tiled(const struct oom_case *c, uint32_t td)
{
   return td >= c->tiled_first && td <= c->tiled_last;
}

static uint32_t *
fbd_words(struct oom_state *s, uint32_t index)
{
   return (uint32_t *)(s->fbds + (size_t)index * s->fbd_size);
}

/* 描述符数组里第 index 份对应的层号：多视图时是第 index 个启用的视图。 */
static uint32_t
layer_of(const struct oom_case *c, uint32_t index)
{
   if (!c->view_mask)
      return index;

   uint32_t mask = c->view_mask;
   for (uint32_t i = 0; i < index; i++)
      u_bit_scan(&mask);
   return (uint32_t)u_bit_scan(&mask);
}

/* 普通描述符数组里第 index 份第 w 字的原值：Tiler 一项指向该层的平铺器描述符，
 * 其余字是可辨认的花样。 */
static uint32_t
layer_word(struct oom_state *s, uint32_t index, uint32_t w)
{
   const uint32_t layer = layer_of(s->c, index);
   const uint64_t td = TD_ADDR + (uint64_t)(layer / MAX_LAYERS_PER_TILER_DESC) *
                                    td_size();

   if (w == PANVK_FBD_TILER_OFFSET / 4)
      return (uint32_t)td;
   if (w == PANVK_FBD_TILER_OFFSET / 4 + 1)
      return (uint32_t)(td >> 32);
   return 0xa0000000u | (index << 12) | w;
}

static bool
on_event(struct panvk_cs_eval *eval, uint32_t opcode, uint32_t ip, void *data)
{
   struct oom_state *s = data;
   const struct oom_case *c = s->c;
   const uint32_t pass = c->counter ? PANVK_IR_MIDDLE_PASS : PANVK_IR_FIRST_PASS;
   (void)ip;

   if (opcode == MALI_CS_OPCODE_FINISH_FRAGMENT) {
      s->finish_runs++;
      return true;
   }

   if (opcode != MALI_CS_OPCODE_RUN_FRAGMENT) {
      eval->error = "unexpected job";
      return false;
   }

   /* index：描述符数组里的第几份；layer：它对应的层号。 */
   const uint32_t index = s->frag_runs++;
   if (index >= s->fbd_count) {
      eval->error = "more fragment jobs than framebuffer descriptors";
      return false;
   }
   const uint32_t layer = layer_of(c, index);
   const uint64_t scratch = FBD_ADDR + (uint64_t)s->fbd_count * s->fbd_size;
   const uint64_t fbd_ptr =
      eval->regs[MALI_FRAGMENT_SR_FBD_POINTER] |
      ((uint64_t)eval->regs[MALI_FRAGMENT_SR_FBD_POINTER + 1] << 32);

   CHECK(fbd_ptr == scratch + s->tag,
         "%s layer %u: FBD_POINTER 0x%" PRIx64 ", expected 0x%" PRIx64,
         c->name, layer, fbd_ptr, scratch + s->tag);

   const uint32_t *got = fbd_words(s, s->fbd_count);
   const uint32_t td = layer / MAX_LAYERS_PER_TILER_DESC;
   const uint64_t td_addr = TD_ADDR + (uint64_t)td * td_size();
   const uint64_t tiler =
      got[PANVK_FBD_TILER_OFFSET / 4] |
      ((uint64_t)got[PANVK_FBD_TILER_OFFSET / 4 + 1] << 32);
   const uint64_t want_tiler = td_is_tiled(c, td) ? td_addr : 0;

   CHECK(tiler == want_tiler,
         "%s layer %u (td %u, %s): Tiler 0x%" PRIx64 ", expected 0x%" PRIx64,
         c->name, layer, td, td_is_tiled(c, td) ? "tiled" : "not tiled", tiler,
         want_tiler);

   /* 整份描述符（帧缓冲、深度模板扩展、各渲染目标）：Tiler 已核对；含首发顶点
    * 的字取普通描述符的；其余各字取本轮增量渲染描述符数组里的同一份。 */
   const uint32_t pv_word = PANVK_FBD_PROVOKING_VERTEX_WORD_OFFSET / 4;
   uint32_t mismatches = 0;

   for (uint32_t w = 0; w < s->fbd_size / 4; w++) {
      uint32_t want;

      if (w == PANVK_FBD_TILER_OFFSET / 4 || w == PANVK_FBD_TILER_OFFSET / 4 + 1)
         continue;
      want = w == pv_word ? layer_word(s, index, w) : IR_WORD(pass, index, w);
      if (got[w] == want)
         continue;
      /* 每次作业只报前几个不符的字。 */
      if (mismatches++ < 4)
         CHECK(false, "%s desc %u (layer %u): word %u 0x%08x, expected 0x%08x",
               c->name, index, layer, w, got[w], want);
   }

   return true;
}

/* 处理之前第 t 个描述符里的完成块首尾指针与多边形列表（run_case 摆的值）。 */
static void
td_values_before(const struct oom_case *c, uint32_t t, uint64_t *top,
                 uint64_t *bottom, uint64_t *poly)
{
   const bool tiled = td_is_tiled(c, t);

   *top = tiled ? CHUNK_BASE + (uint64_t)t * 0x200000 : 0;
   *bottom = tiled ? *top + 0x200000 : 0;
   *poly = tiled ? POLY_BASE + (uint64_t)t * 0x1000 : 0;
}

/* 诊断记录的核对。还有可记录的轮数时：第一格是这一轮的记录，其后的格没有写过；
 * 轮数用完时：记录区没有写过，第二段在丢弃区。 */
static void
check_diag(const struct oom_case *c, const struct oom_state *s,
           const struct panvk_tiler_oom_diag_round *diag)
{
   const bool recorded = c->diag_rounds_left > 0;
   const struct panvk_tiler_oom_diag_release *release =
      recorded ? diag[0].release
               : (const struct panvk_tiler_oom_diag_release *)
                    ((const uint8_t *)diag + PANVK_TILER_OOM_DIAG_TRASH_OFFSET);
   const uint32_t first_unwritten = recorded ? 1 : 0;

   CHECK(s->ctx->tiler_oom_ctx.diag_rounds_left ==
            (recorded ? c->diag_rounds_left - 1 : 0),
         "%s: diag_rounds_left %u", c->name,
         s->ctx->tiler_oom_ctx.diag_rounds_left);
   CHECK(s->ctx->tiler_oom_ctx.diag_next ==
            DIAG_ADDR + (recorded ? sizeof(diag[0]) : 0),
         "%s: diag_next 0x%" PRIx64, c->name, s->ctx->tiler_oom_ctx.diag_next);
   CHECK(s->ctx->tiler_oom_ctx.diag_trash ==
            DIAG_ADDR + PANVK_TILER_OOM_DIAG_TRASH_OFFSET,
         "%s: diag_trash 0x%" PRIx64, c->name,
         s->ctx->tiler_oom_ctx.diag_trash);

   if (recorded) {
      CHECK(diag[0].counter == c->counter && diag[0].td_count == s->td_count &&
               diag[0].td_base == TD_ADDR,
            "%s: diag header counter %u td_count %u td_base 0x%" PRIx64,
            c->name, diag[0].counter, diag[0].td_count, diag[0].td_base);
   }

   for (uint32_t t = 0; t < s->td_count; t++) {
      uint64_t top, bottom, poly;

      td_values_before(c, t, &top, &bottom, &poly);
      if (recorded) {
         CHECK(diag[0].entry[t].completed_top == top &&
                  diag[0].entry[t].completed_bottom == bottom &&
                  diag[0].entry[t].polygon_list == poly,
               "%s: diag entry td %u: top 0x%" PRIx64 " bottom 0x%" PRIx64
               " polygon_list 0x%" PRIx64, c->name, t,
               diag[0].entry[t].completed_top,
               diag[0].entry[t].completed_bottom,
               diag[0].entry[t].polygon_list);
      }
      CHECK(release[t].completed_top == top &&
               release[t].completed_bottom == bottom,
            "%s: diag release td %u: top 0x%" PRIx64 " bottom 0x%" PRIx64,
            c->name, t, release[t].completed_top, release[t].completed_bottom);
   }

   /* 没有轮到的格保持建立时的 0。 */
   const uint8_t *bytes = (const uint8_t *)&diag[first_unwritten];
   const size_t unwritten_size =
      PANVK_TILER_OOM_DIAG_TRASH_OFFSET - first_unwritten * sizeof(diag[0]);
   size_t dirty = 0;
   for (size_t i = 0; i < unwritten_size; i++)
      dirty += bytes[i] != 0;
   CHECK(dirty == 0, "%s: %zu byte(s) written past the recorded round", c->name,
         dirty);

   if (recorded) {
      struct panvk_tiler_oom_diag_summary sum;
      const uint32_t tiled = c->tiled_last - c->tiled_first + 1;

      panvk_tiler_oom_diag_summarize(&diag[0], &sum);
      CHECK(sum.tiled == tiled && sum.first_tiled == (int32_t)c->tiled_first &&
               sum.last_tiled == (int32_t)c->tiled_last &&
               sum.entry_completed == tiled &&
               sum.tiled_without_completed == 0 &&
               sum.release_completed == tiled,
            "%s: diag summary tiled %u first %d last %d entry_completed %u "
            "tiled_without_completed %u release_completed %u", c->name,
            sum.tiled, sum.first_tiled, sum.last_tiled, sum.entry_completed,
            sum.tiled_without_completed, sum.release_completed);
   }
}

/* 汇总函数对"分过块却没有完成块"的记录：开发板的 32 个描述符，第 0～7 个有多边形
 * 列表，其中只有第 7 个有完成块；交还之前同样只有第 7 个。 */
static void
test_diag_summary(void)
{
   const unsigned failures_before = failures;
   struct panvk_tiler_oom_diag_round round = {
      .counter = 1,
      .td_count = LAYERS_256 / MAX_LAYERS_PER_TILER_DESC,
      .td_base = TD_ADDR,
   };
   struct panvk_tiler_oom_diag_summary sum;

   for (uint32_t t = 0; t < 8; t++)
      round.entry[t].polygon_list = POLY_BASE + (uint64_t)t * 0x1000;
   round.entry[7].completed_top = CHUNK_BASE;
   round.entry[7].completed_bottom = CHUNK_BASE + 0x200000;
   round.release[7] = (struct panvk_tiler_oom_diag_release){
      .completed_top = CHUNK_BASE,
      .completed_bottom = CHUNK_BASE + 0x200000,
   };

   panvk_tiler_oom_diag_summarize(&round, &sum);
   CHECK(sum.tiled == 8 && sum.first_tiled == 0 && sum.last_tiled == 7 &&
            sum.entry_completed == 1 && sum.tiled_without_completed == 7 &&
            sum.release_completed == 1,
         "diag summary: tiled %u first %d last %d entry_completed %u "
         "tiled_without_completed %u release_completed %u", sum.tiled,
         sum.first_tiled, sum.last_tiled, sum.entry_completed,
         sum.tiled_without_completed, sum.release_completed);
   CHECK(panvk_tiler_oom_diag_td_used(&round, 0) &&
            panvk_tiler_oom_diag_td_used(&round, 7) &&
            !panvk_tiler_oom_diag_td_used(&round, 8),
         "diag summary: td_used");

   /* 没有写过的一格：没有已分块的描述符，下标为 -1。 */
   memset(&round, 0, sizeof(round));
   panvk_tiler_oom_diag_summarize(&round, &sum);
   CHECK(sum.tiled == 0 && sum.first_tiled == -1 && sum.last_tiled == -1,
         "diag summary of an empty round: tiled %u first %d last %d", sum.tiled,
         sum.first_tiled, sum.last_tiled);

   printf("TEST diag-summary %s\n", failures != failures_before ? "fail" : "ok");
}

static void
run_case(const struct oom_case *c)
{
   const unsigned failures_before = failures;
   uint64_t *code = calloc(1, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   bool valid;
   const size_t len =
      emit_handler(code, c->has_zs_ext, c->rt_count, false, c->diag, &valid);

   CHECK(valid, "%s: handler does not fit", c->name);
   /* 返回的长度之外不能再有指令：片元子队列只执行这么长，后一个变体从这里开始。 */
   for (size_t i = len / sizeof(uint64_t);
        i < PANVK_TILER_OOM_HANDLER_MAX_SIZE / sizeof(uint64_t); i++)
      CHECK(code[i] == 0, "%s: instruction %zu past the handler length %zu",
            c->name, i, len);

   /* 照 setup_tiler_oom_ctx：描述符数组里的份数是启用的层数（多视图时是启用的
    * 视图个数），平铺器描述符的个数按最高层号算。 */
   const uint32_t fbd_count =
      c->view_mask ? util_bitcount(c->view_mask) : c->layer_count;
   const uint32_t top_layer_count =
      c->view_mask ? util_last_bit(c->view_mask) : c->layer_count;
   struct oom_state s = {
      .c = c,
      .fbd_size = get_fbd_size(c->has_zs_ext, c->rt_count),
      .fbd_count = fbd_count,
      .td_count = DIV_ROUND_UP(top_layer_count, MAX_LAYERS_PER_TILER_DESC),
      .tag = panvk_fbd_pointer_tag(c->has_zs_ext, c->rt_count),
   };
   const uint32_t fbds_size = s.fbd_size * (fbd_count + 1);
   const uint32_t ir_fbds_size = s.fbd_size * fbd_count;

   s.ctx = calloc(1, sizeof(*s.ctx));
   s.fbds = calloc(1, fbds_size);
   s.tds = calloc(s.td_count, td_size());
   uint8_t *dump = calloc(1, DUMP_SIZE);

   /* 上下文：照 setup_tiler_oom_ctx 与 get_fb_descs 的取值，描述符地址不带标记。 */
   s.ctx->reg_dump_addr = DUMP_ADDR;
   s.ctx->tiler_oom_ctx.counter = c->counter;
   s.ctx->tiler_oom_ctx.layer_fbd_ptr = FBD_ADDR;
   s.ctx->tiler_oom_ctx.ir_scratch_fbd_ptr =
      FBD_ADDR + (uint64_t)fbd_count * s.fbd_size;
   s.ctx->tiler_oom_ctx.td_count = s.td_count;
   s.ctx->tiler_oom_ctx.layer_count = fbd_count;
   for (uint32_t p = 0; p < PANVK_IR_PASS_COUNT; p++) {
      uint32_t *w = calloc(1, ir_fbds_size);

      for (uint32_t i = 0; i < fbd_count; i++) {
         for (uint32_t k = 0; k < s.fbd_size / 4; k++)
            w[(size_t)i * (s.fbd_size / 4) + k] = IR_WORD(p, i, k);
      }
      s.ir_fbds[p] = (uint8_t *)w;
      s.ctx->tiler_oom_ctx.ir_descs[p] = IR_FBD_ADDR(p);
   }

   for (uint32_t l = 0; l < fbd_count; l++) {
      uint32_t *w = fbd_words(&s, l);

      for (uint32_t i = 0; i < s.fbd_size / 4; i++)
         w[i] = layer_word(&s, l, i);
   }

   for (uint32_t t = 0; t < s.td_count; t++) {
      uint32_t *w = (uint32_t *)(s.tds + (size_t)t * td_size());

      if (!td_is_tiled(c, t))
         continue;
      const uint64_t poly = POLY_BASE + (uint64_t)t * 0x1000;
      const uint64_t top = CHUNK_BASE + (uint64_t)t * 0x200000;
      w[0] = (uint32_t)poly;
      w[1] = (uint32_t)(poly >> 32);
      w[2] = 0x7f8; /* 层级掩码，开发板输入算出的取值 */
      w[10] = (uint32_t)top;
      w[11] = (uint32_t)(top >> 32);
      w[12] = (uint32_t)(top + 0x200000);
      w[13] = (uint32_t)((top + 0x200000) >> 32);
   }

   /* 诊断缓冲与上下文里的四项：照 init_subqueue 的取值，只有可记录的轮数按用例
    * 取。不带诊断的用例四项都是 0，缓冲不交给求值器：处理程序读写它即判失败。 */
   struct panvk_tiler_oom_diag_round *diag =
      calloc(1, PANVK_TILER_OOM_DIAG_SIZE);
   if (c->diag) {
      s.ctx->tiler_oom_ctx.diag_rounds_left = c->diag_rounds_left;
      s.ctx->tiler_oom_ctx.diag_next = DIAG_ADDR;
      s.ctx->tiler_oom_ctx.diag_release =
         DIAG_ADDR + PANVK_TILER_OOM_DIAG_TRASH_OFFSET;
      s.ctx->tiler_oom_ctx.diag_trash =
         DIAG_ADDR + PANVK_TILER_OOM_DIAG_TRASH_OFFSET;
   }

   struct panvk_cs_eval eval;
   panvk_cs_eval_init(&eval);
   eval.max_steps = 200000;
   eval.on_event = on_event;
   eval.event_data = &s;
   panvk_cs_eval_add_mem(&eval, CTX_ADDR, s.ctx, sizeof(*s.ctx));
   panvk_cs_eval_add_mem(&eval, FBD_ADDR, s.fbds, fbds_size);
   for (uint32_t p = 0; p < PANVK_IR_PASS_COUNT; p++)
      panvk_cs_eval_add_mem(&eval, IR_FBD_ADDR(p), s.ir_fbds[p], ir_fbds_size);
   panvk_cs_eval_add_mem(&eval, TD_ADDR, s.tds, s.td_count * td_size());
   panvk_cs_eval_add_mem(&eval, DUMP_ADDR, dump, DUMP_SIZE);
   if (c->diag)
      panvk_cs_eval_add_mem(&eval, DIAG_ADDR, diag, PANVK_TILER_OOM_DIAG_SIZE);

   /* 处理程序会用到、须复原的寄存器先填上可辨认的值。 */
   uint32_t before[PANVK_CS_EVAL_MAX_REGS];
   for (uint32_t r = 0; r < BOARD_CS_REG_COUNT; r++)
      eval.regs[r] = 0xc0de0000u | r;
   eval.regs[PANVK_CS_REG_SUBQUEUE_CTX_START] = (uint32_t)CTX_ADDR;
   eval.regs[PANVK_CS_REG_SUBQUEUE_CTX_START + 1] = (uint32_t)(CTX_ADDR >> 32);
   /* 38、39 号：第一个平铺器描述符的地址（片元子队列预先放好）。 */
   eval.regs[38] = (uint32_t)TD_ADDR;
   eval.regs[39] = (uint32_t)(TD_ADDR >> 32);
   memcpy(before, eval.regs, sizeof(before));

   const bool ok = panvk_cs_eval_run(&eval, code, len / sizeof(uint64_t));
   CHECK(ok, "%s: eval failed: %s", c->name, eval.error ? eval.error : "?");

   CHECK(s.frag_runs == fbd_count, "%s: %u fragment jobs, expected %u",
         c->name, s.frag_runs, fbd_count);

   /* 处理程序只读三组增量渲染描述符与普通描述符。 */
   for (uint32_t p = 0; p < PANVK_IR_PASS_COUNT; p++) {
      const uint32_t *w = (const uint32_t *)s.ir_fbds[p];
      uint32_t changed = 0;

      for (uint32_t i = 0; i < fbd_count; i++) {
         for (uint32_t k = 0; k < s.fbd_size / 4; k++)
            changed += w[(size_t)i * (s.fbd_size / 4) + k] != IR_WORD(p, i, k);
      }
      CHECK(changed == 0, "%s: %u word(s) of the pass %u descriptors changed",
            c->name, changed, p);
   }
   {
      uint32_t changed = 0;

      for (uint32_t l = 0; l < fbd_count; l++) {
         const uint32_t *w = fbd_words(&s, l);

         for (uint32_t i = 0; i < s.fbd_size / 4; i++)
            changed += w[i] != layer_word(&s, l, i);
      }
      CHECK(changed == 0, "%s: %u word(s) of the regular descriptors changed",
            c->name, changed);
   }
   CHECK(s.finish_runs == s.td_count, "%s: %u FINISH_FRAGMENT, expected %u",
         c->name, s.finish_runs, s.td_count);
   CHECK(s.ctx->tiler_oom_ctx.counter == c->counter + 1,
         "%s: counter %u, expected %u", c->name, s.ctx->tiler_oom_ctx.counter,
         c->counter + 1);

   for (uint32_t t = 0; t < s.td_count; t++) {
      const uint32_t *w = (const uint32_t *)(s.tds + (size_t)t * td_size());

      CHECK(w[0] == 0 && w[1] == 0 && w[10] == 0 && w[11] == 0 && w[12] == 0 &&
               w[13] == 0,
            "%s: td %u not cleared", c->name, t);
   }

   /* 末尾的几个寄存器归内核与固件（不保留），处理程序用它们放保存区地址。 */
   for (uint32_t r = 0; r < BOARD_CS_REG_COUNT - BOARD_UNPRESERVED_REGS; r++) {
      CHECK(eval.regs[r] == before[r], "%s: r%u 0x%08x, expected 0x%08x",
            c->name, r, eval.regs[r], before[r]);
   }

   if (c->diag)
      check_diag(c, &s, diag);

   printf("TEST %s %s (handler %zu bytes, %u fragment jobs, %u finish)\n",
          c->name, failures != failures_before ? "fail" : "ok", len,
          s.frag_runs, s.finish_runs);

   free(diag);
   free(code);
   free(s.ctx);
   free(s.fbds);
   for (uint32_t p = 0; p < PANVK_IR_PASS_COUNT; p++)
      free(s.ir_fbds[p]);
   free(s.tds);
   free(dump);
}

static void
test_variant_sizes(void)
{
   uint64_t *code = calloc(1, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   size_t max_len[2] = {0, 0};
   size_t max_diag_len = 0;

   for (uint32_t diag = 0; diag <= 1; diag++) {
      for (uint32_t tracing = 0; tracing <= 1; tracing++) {
         for (uint32_t zs = 0; zs <= 1; zs++) {
            for (uint32_t rt = 1; rt <= MAX_RTS; rt++) {
               bool valid;
               const size_t len =
                  emit_handler(code, zs, rt, tracing, diag, &valid);

               CHECK(valid && len <= PANVK_TILER_OOM_HANDLER_MAX_SIZE,
                     "variant diag %u tracing %u zs %u rt %u: %zu bytes, "
                     "capacity %u", diag, tracing, zs, rt, len,
                     PANVK_TILER_OOM_HANDLER_MAX_SIZE);
               for (size_t i = len / sizeof(uint64_t);
                    i < PANVK_TILER_OOM_HANDLER_MAX_SIZE / sizeof(uint64_t); i++)
                  CHECK(code[i] == 0,
                        "variant diag %u tracing %u zs %u rt %u: instruction "
                        "%zu past the handler length %zu", diag, tracing, zs,
                        rt, i, len);
               if (diag)
                  max_diag_len = MAX2(max_diag_len, len);
               else
                  max_len[tracing] = MAX2(max_len[tracing], len);
            }
         }
      }
   }

   printf("TEST variant-sizes %s (largest %zu, with tracing %zu, with diag "
          "%zu, of %u bytes)\n",
          failures ? "fail" : "ok", max_len[0], max_len[1], max_diag_len,
          PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   free(code);
}

/* ---- 分块指针表的预算（panvk_csf_tiler_bin_ptr_budget） ----
 *
 * 开发板的层数扫描：无附件通道，每层一个全屏三角形，有效瓦片 32×32，层级数 8
 * （GPU_TILER_FEATURES 0x809），堆块 2 MiB、上限 64 块。每组记实测结果；通过的
 * 组另记堆增长到的块数。 */
#define BOARD_CHUNK_SIZE (2u * 1024u * 1024u)
#define BOARD_MAX_CHUNKS 64u
#define BOARD_MAX_LEVELS 8u
#define BOARD_TILE_SIZE (32u * 32u)

struct na_scan {
   uint32_t layers, size;
   bool board_pass;
   /* 实测堆增长到的块数（初始 2 块，不增长时记 2）；失败的组不用。 */
   uint32_t board_chunks;
};

/* 一层的分块指针表占的字节数，每个分块 bytes_per_bin 字节。与 pan_desc.c 的
 * pan_calc_bins_pointer_size 各自实现：层级 0 的分块是 16×16 像素，逐级边长
 * 减半（向上取整），分块数按 8 的倍数向上取整。 */
static uint32_t
bin_table_size(uint32_t width, uint32_t height, uint32_t mask,
               uint32_t bytes_per_bin)
{
   uint32_t bx = DIV_ROUND_UP(width, 16), by = DIV_ROUND_UP(height, 16);
   uint32_t bins = 0;

   for (uint32_t level = 0; level < 16; level++) {
      if (mask & (1u << level))
         bins += bx * by;
      bx = DIV_ROUND_UP(bx, 2);
      by = DIV_ROUND_UP(by, 2);
   }
   return DIV_ROUND_UP(bins, 8) * 8 * bytes_per_bin;
}

/* 一个描述符的表占的字节数（按每个分块 16 字节计），与全部描述符的表要占的
 * 堆块数：表不跨块，一块里放整数个描述符的表。放不进一块时块数记 0。读成
 * "每个分块 8 字节、一块里只有一半可以放表"时结果相同。 */
static void
td_table_layout(const struct na_scan *g, uint32_t mask, uint32_t *td_bytes,
                uint32_t *chunks)
{
   const uint32_t usable = BOARD_CHUNK_SIZE - 64;
   const uint32_t layers_in_td = MIN2(g->layers, MAX_LAYERS_PER_TILER_DESC);
   const uint32_t td_count = DIV_ROUND_UP(g->layers, MAX_LAYERS_PER_TILER_DESC);

   *td_bytes = layers_in_td * bin_table_size(g->size, g->size, mask, 16);
   *chunks = *td_bytes <= usable ? DIV_ROUND_UP(td_count, usable / *td_bytes)
                                 : 0;
}

static void
test_bin_ptr_budget(void)
{
   const unsigned failures_before = failures;
   static const struct na_scan scan[] = {
      {1, 16384, true, 2},   {2, 16384, true, 2}, {3, 16384, true, 2},
      {4, 16384, true, 2},   {5, 16384, true, 2}, {6, 16384, false, 0},
      {7, 16384, false, 0},  {8, 16384, false, 0}, {8, 8192, false, 0},
      {8, 4096, false, 0},   {8, 2048, true, 2},  {8, 1024, true, 2},
      {16, 16384, false, 0}, {256, 1024, true, 3}, {256, 2048, true, 16},
      {256, 4096, false, 0}, {256, 8192, false, 0},
   };
   /* 扫描之外：开发板判据的输入。 */
   static const struct na_scan board_256 = {256, 16384, false, 0};
   const uint32_t usable = BOARD_CHUNK_SIZE - 64;

   for (unsigned i = 0; i <= ARRAY_SIZE(scan); i++) {
      const struct na_scan *g = i < ARRAY_SIZE(scan) ? &scan[i] : &board_256;
      const uint32_t layers_in_td = MIN2(g->layers, MAX_LAYERS_PER_TILER_DESC);
      uint32_t td_bytes, chunks;

      /* 改动之前的预算：整个堆块给一层的表。按"每个分块 16 字节、一个描述符
       * 的表不跨块"推出的结果要与实测逐组相同：放不放得进一块对应通过与
       * 失败；通过的组里，表占的块数超过初始 2 块时等于实测增长到的块数。 */
      const uint32_t old_mask = GENX(pan_select_tiler_hierarchy_mask)(
         g->size, g->size, BOARD_MAX_LEVELS, BOARD_TILE_SIZE, usable);

      td_table_layout(g, old_mask, &td_bytes, &chunks);
      CHECK((chunks != 0) == g->board_pass,
            "budget: %ux%u old mask 0x%x: td table %u bytes, model says %s, "
            "board says %s", g->layers, g->size, old_mask, td_bytes,
            chunks ? "fits" : "does not fit", g->board_pass ? "PASS" : "FAIL");
      if (g->board_pass)
         CHECK(MAX2(chunks, 2) == g->board_chunks,
               "budget: %ux%u old mask 0x%x: model says %u chunk(s), board "
               "grew to %u", g->layers, g->size, old_mask, chunks,
               g->board_chunks);

      /* 改动之后的预算：每一组的表都放得进一块，全部描述符的表不超过堆的
       * 上限；实测通过的组掩码不变。 */
      const uint32_t new_mask = GENX(pan_select_tiler_hierarchy_mask)(
         g->size, g->size, BOARD_MAX_LEVELS, BOARD_TILE_SIZE,
         panvk_csf_tiler_bin_ptr_budget(BOARD_CHUNK_SIZE, layers_in_td));

      td_table_layout(g, new_mask, &td_bytes, &chunks);
      CHECK(new_mask != 0 && chunks != 0 && chunks <= BOARD_MAX_CHUNKS,
            "budget: %ux%u new mask 0x%x: td table %u bytes, %u chunk(s)",
            g->layers, g->size, new_mask, td_bytes, chunks);
      if (g->board_pass)
         CHECK(new_mask == old_mask,
               "budget: %ux%u passed on the board with mask 0x%x, new mask "
               "0x%x", g->layers, g->size, old_mask, new_mask);
      printf("budget %ux%u: mask 0x%x -> 0x%x, td table %u bytes, %u chunk(s) "
             "for the tables\n", g->layers, g->size, old_mask, new_mask,
             td_bytes, chunks);
   }

   /* 两处边界的取值（见 panvk_csf_tiler_bin_ptr_budget 的注释）。 */
   CHECK(bin_table_size(16384, 16384, 0x7f8, 16) == 349568 &&
            5 * 349568 <= usable && 6 * 349568 - usable == 320,
         "budget: 16384 boundary");
   CHECK(8 * bin_table_size(2048, 2048, 0xfe, 16) == 699392 &&
            8 * bin_table_size(4096, 4096, 0x1fe, 16) == 2796544,
         "budget: 8-layer boundary");
   CHECK(panvk_csf_tiler_bin_ptr_budget(BOARD_CHUNK_SIZE, 1) == 1048544 &&
            panvk_csf_tiler_bin_ptr_budget(BOARD_CHUNK_SIZE, 5) == 209708 &&
            panvk_csf_tiler_bin_ptr_budget(BOARD_CHUNK_SIZE, 6) == 174757 &&
            panvk_csf_tiler_bin_ptr_budget(BOARD_CHUNK_SIZE, 8) == 131068,
         "budget: values");

   printf("TEST bin-ptr-budget %s\n", failures != failures_before ? "fail" : "ok");
}

int
main(void)
{
   const struct oom_case cases[] = {
      {"board-256-first-td0", false, 1, LAYERS_256, 0, 0, 0},
      {"board-256-first-td20", false, 1, LAYERS_256, 0, 0, 20},
      {"board-256-first-td31", false, 1, LAYERS_256, 0, 0, 31},
      {"board-256-second-td20-27", false, 1, LAYERS_256, 1, 20, 27},
      {"single-layer-tiled", false, 1, 1, 0, 0, 0},
      {"zs-2rt-256-first-td20", true, 2, LAYERS_256, 0, 0, 20},
      /* 带诊断指令：开发板的输入，首次处理与之后的处理各一轮；轮数用完；单层；
       * 两个渲染目标加深度模板扩展。 */
      {"diag-board-256-first-td20", false, 1, LAYERS_256, 0, 0, 20, true,
       PANVK_TILER_OOM_DIAG_ROUNDS},
      {"diag-board-256-second-td20-27", false, 1, LAYERS_256, 1, 20, 27, true,
       1},
      {"diag-board-256-rounds-exhausted", false, 1, LAYERS_256, 1, 20, 27, true,
       0},
      {"diag-single-layer-tiled", false, 1, 1, 0, 0, 0, true, 3},
      {"diag-zs-2rt-256-first-td20", true, 2, LAYERS_256, 0, 0, 20, true, 2},
      /* 稀疏的多视图掩码：视图 0、9、15，两个平铺器描述符都已分块；首次处理与
       * 之后的处理各一轮，后一轮只有第二个描述符分过块（视图 0 的 Tiler 为 0）。 */
      {"multiview-0x8201-first", true, 1, 0, 0, 0, 1, false, 0, 0x8201},
      {"multiview-0x8201-second-td1", true, 1, 0, 1, 1, 1, false, 0, 0x8201},
   };

   test_variant_sizes();
   test_diag_summary();
   test_bin_ptr_budget();
   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++)
      run_case(&cases[i]);

   printf("RESULT %s (%u failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
