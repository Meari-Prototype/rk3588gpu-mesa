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
 *   4. 诊断记录（PANVK_DEBUG=tiler_oom_diag，csf/panvk_tiler_oom_diag.h，64 轮的环）：
 *      带诊断指令的变体同样放得进一格；开发板的输入下，一轮记录的头、轮序号、每个
 *      描述符入口处的完成块指针与多边形列表、交还之前的完成块指针与处理之前描述符
 *      里的值相同，四个时间戳都写到且按入口、发出、等完、交还的次序递增；到回绕
 *      还剩的格数减一、下一轮的地址前进一格，剩 0 格时回到环的第 0 格；连写 70 轮
 *      之后环里是最近 64 轮、轮序号连续（7..70）；带诊断时第 1～3 项的核对结果不变。
 *      汇总函数按同一输入给出已分块的描述符个数与首尾下标，并数出分过块却没有完成
 *      块的描述符；排序、取第 k 新与最短发出到等完间隔的纯函数按设想的记录核对。
 *
 *   6. 分块指针表的预算（panvk_csf_tiler_bin_ptr_budget）：开发板层数扫描的 17 组
 *      按"一个描述符的表不跨堆块、按每个分块 16 字节计"推出的
 *      通过与失败、通过各组堆增长到的块数与实测逐组相同；新预算下这 17 组与
 *      256 层 16384x16384 每个描述符的表都放得进一块，全部描述符的表不超过堆的
 *      上限，实测通过的各组层级掩码不变。
 *   7. 交接次序（enum panvk_tiler_oom_order，ISS-VK-CMD-GFX-T560）：
 *      - 三种次序乘第 1 项的六十四个变体（含诊断）都放得进一格；
 *      - 第 2～5 项的各用例三种次序都跑，核对的结果不变；求值器打开 sync_events，
 *        存储、等待与缓存失效按执行的先后交给本测；
 *      - 三种次序：每条 FINISH_FRAGMENT 交还的首尾块（First/Last Heap Chunk 两个
 *        寄存器的值）是处理之前该描述符的完成块首尾指针；交接循环对每个描述符
 *        装载一次字 10～13，装载之后、等 LS 之前不写这个描述符（求值器当场装载，
 *        测不出 LS 单元对同一地址先读后写的先后，所以按指令次序单独核对）；
 *      - b（缺省）：每条 FINISH_FRAGMENT 发出时，它交还的那个描述符的字 0～1、
 *        10～13 已是 0，且对字 0、10、12 写 0 之后依次见到等 LS、失效其它缓存
 *        （OTHER_INVALIDATE）、等 IMM_FLUSH；失效共 td_count + 1 次；
 *      - a 与 b：循环之后那次失效之前，对平铺器描述符的存储都已等过 LS，且紧挨
 *        失效之前的同步指令是等 LS；a 的失效只有循环之后的一次；六十四个变体里
 *        a 去掉循环之后失效紧前的那条等 LS，整格与 old 逐字相同；
 *      - old：循环之后的失效之前不等存储（改前就是这样），失效只有一次；六十四个
 *        变体的指令与改前逐条相同（panvk_tiler_oom_golden.h：字节数与指令字的
 *        散列，开发板的两个变体另比逐条指令字）。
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
#include "panvk_tiler_oom_golden.h"

static const enum panvk_tiler_oom_order all_orders[] = {
   PANVK_TILER_OOM_ORDER_B,
   PANVK_TILER_OOM_ORDER_A,
   PANVK_TILER_OOM_ORDER_OLD,
};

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
             bool diag, enum panvk_tiler_oom_order order, bool *valid)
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
      order, valid, &dump_size);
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
   /* 处理程序带不带诊断指令；带时进入处理程序时到回绕还剩的格数（0 表示下一轮
    * 回到环的第 0 格，与建队列后的初值相同）。 */
   bool diag;
   uint32_t diag_slots_left;
   /* 非 0 时是多视图掩码：描述符数组里每个启用的视图一份，layer_count 不用。 */
   uint32_t view_mask;
   /* 同一上下文连着处理几次（0 按 1）：每次之前把描述符与寄存器摆回原样、计数
    * 复原，诊断环接着写。 */
   uint32_t repeats;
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

   /* 交接次序的核对（sync_events）。 */
   enum panvk_tiler_oom_order order;
   /* 下一条 FINISH_FRAGMENT 要交还的描述符上写过 0 的位置：位 0 是字 0，位 1 是
    * 字 10，位 2 是字 12（各写两个字）。 */
   uint32_t zeroed;
   /* 三处都写 0 之后见到的同步指令：0 还没有，1 等过 LS，2 又失效了其它缓存，
    * 3 又等过 IMM_FLUSH。 */
   uint32_t handover;
   /* b 次序下不合要求的 FINISH_FRAGMENT 的个数与第一个的描述符号、当时的两项。 */
   uint32_t bad_handover;
   uint32_t bad_td, bad_zeroed, bad_step;
   /* 对平铺器描述符的存储之后还没有等过 LS。 */
   bool td_stores_unwaited;
   /* 上一条存储、等待或失效是等 LS 的 WAIT。 */
   bool last_sync_wait_ls;
   /* 失效其它缓存的次数；其中全部 FINISH_FRAGMENT 之后的次数，与最后一次那时
    * 上面两项的值。 */
   uint32_t invalidates;
   uint32_t post_invalidates;
   bool post_unwaited;
   bool post_after_wait_ls;

   /* 装载完成块首尾指针与写 0 的先后（三种次序都核对）：装载了第几个描述符的
    * 字 10～13（UINT32_MAX 表示没有），装载之后还没有等过 LS；装载的次数；在装载
    * 之后、等 LS 之前对平铺器描述符的存储个数与第一个的描述符号、字号。 */
   uint32_t chunks_loaded_td;
   bool chunks_load_pending;
   uint32_t chunk_loads;
   uint32_t store_before_load_wait;
   uint32_t sblw_td, sblw_word;

   /* FINISH_FRAGMENT 交还的首尾块指针（First/Last Heap Chunk 两个寄存器）与处理
    * 之前描述符里的完成块首尾指针不符的个数，与第一个的描述符号、交还的两个值。 */
   uint32_t bad_finish;
   uint32_t bad_finish_td;
   uint64_t bad_finish_first, bad_finish_last;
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

/* 平铺器描述符第 t 个的字。 */
static const uint32_t *
td_words(const struct oom_state *s, uint32_t t)
{
   return (const uint32_t *)(s->tds + (size_t)t * td_size());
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

/* 装载、存储、等待与缓存失效（求值器的 sync_events）：记下交接次序要核对的先后。 */
static void
on_sync_event(struct panvk_cs_eval *eval, struct oom_state *s, uint32_t opcode,
              uint32_t ip)
{
   const uint64_t *instr = &eval->code[ip];
   const uint64_t td_end = TD_ADDR + (uint64_t)s->td_count * td_size();

   switch (opcode) {
   case MALI_CS_OPCODE_LOAD_MULTIPLE: {
      pan_cast_and_unpack(instr, CS_LOAD_MULTIPLE, ld);

      const uint64_t addr =
         (((uint64_t)eval->regs[ld.address + 1] << 32) |
          eval->regs[ld.address]) +
         (int64_t)ld.offset;

      /* 交接循环（全部片元作业发出之后；诊断记录的第一段在片元作业之前也读字
       * 10～13，不算）装载一个描述符的完成块首尾指针（字 10～13）。求值器当场
       * 读，开发板上 LS 单元异步装载，等 LS 之前寄存器的值还没有落地。 */
      if (s->frag_runs != s->fbd_count || addr < TD_ADDR || addr >= td_end ||
          (addr - TD_ADDR) % td_size() != 10 * 4 || ld.mask != BITFIELD_MASK(4))
         break;
      s->chunks_loaded_td = (uint32_t)((addr - TD_ADDR) / td_size());
      s->chunks_load_pending = true;
      s->chunk_loads++;
      break;
   }

   case MALI_CS_OPCODE_STORE_MULTIPLE: {
      pan_cast_and_unpack(instr, CS_STORE_MULTIPLE, st);

      const uint64_t addr =
         (((uint64_t)eval->regs[st.address + 1] << 32) |
          eval->regs[st.address]) +
         (int64_t)st.offset;

      s->last_sync_wait_ls = false;
      if (addr < TD_ADDR || addr >= td_end)
         break;

      s->td_stores_unwaited = true;

      /* 下一条 FINISH_FRAGMENT 要交还的描述符上写 0（两个字，写完之后读回）。 */
      const uint32_t t = (uint32_t)((addr - TD_ADDR) / td_size());
      const uint32_t w = (uint32_t)((addr - TD_ADDR) % td_size()) / 4;
      const uint32_t *words = td_words(s, t);

      /* 装载完成块首尾指针之后、等 LS 之前不能写这个描述符：LS 单元对同一
       * 地址先读后写是否保序没有说明，写 0 可能先落地，FINISH_FRAGMENT 交还
       * 0/0。 */
      if (s->chunks_load_pending && t == s->chunks_loaded_td &&
          s->store_before_load_wait++ == 0) {
         s->sblw_td = t;
         s->sblw_word = w;
      }

      if (t != s->finish_runs || st.mask != BITFIELD_MASK(2) || w > 12 ||
          words[w] != 0 || words[w + 1] != 0)
         break;
      if (w == 0)
         s->zeroed |= 1;
      else if (w == 10)
         s->zeroed |= 2;
      else if (w == 12)
         s->zeroed |= 4;
      /* 写 0 之后重新数等待与失效。 */
      s->handover = 0;
      break;
   }

   case MALI_CS_OPCODE_WAIT: {
      pan_cast_and_unpack(instr, CS_WAIT, wait);

      const bool ls = (wait.wait_mask & SB_MASK(LS)) != 0;

      if (ls) {
         s->td_stores_unwaited = false;
         s->chunks_load_pending = false;
      }
      if (s->handover == 0 && s->zeroed == 7 && ls)
         s->handover = 1;
      else if (s->handover == 2 && (wait.wait_mask & SB_MASK(IMM_FLUSH)))
         s->handover = 3;
      s->last_sync_wait_ls = ls;
      break;
   }

   case MALI_CS_OPCODE_FLUSH_CACHE2: {
      pan_cast_and_unpack(instr, CS_FLUSH_CACHE2, flush);

      if (flush.other_flush_mode == MALI_CS_OTHER_FLUSH_MODE_INVALIDATE) {
         s->invalidates++;
         if (s->handover == 1)
            s->handover = 2;
         if (s->finish_runs == s->td_count) {
            s->post_invalidates++;
            s->post_unwaited = s->td_stores_unwaited;
            s->post_after_wait_ls = s->last_sync_wait_ls;
         }
      }
      s->last_sync_wait_ls = false;
      break;
   }
   }
}

static bool
on_event(struct panvk_cs_eval *eval, uint32_t opcode, uint32_t ip, void *data)
{
   struct oom_state *s = data;
   const struct oom_case *c = s->c;
   const uint32_t pass = c->counter ? PANVK_IR_MIDDLE_PASS : PANVK_IR_FIRST_PASS;

   if (opcode == MALI_CS_OPCODE_LOAD_MULTIPLE ||
       opcode == MALI_CS_OPCODE_STORE_MULTIPLE ||
       opcode == MALI_CS_OPCODE_WAIT || opcode == MALI_CS_OPCODE_FLUSH_CACHE2) {
      on_sync_event(eval, s, opcode, ip);
      return true;
   }

   if (opcode == MALI_CS_OPCODE_FINISH_FRAGMENT) {
      const uint32_t t = s->finish_runs;

      /* 三种次序：交还的首尾块是处理之前描述符里的完成块首尾指针（写 0 之前装进
       * 寄存器的值）。写 0 挪到装载之前时这里是 0/0。 */
      {
         pan_cast_and_unpack(&eval->code[ip], CS_FINISH_FRAGMENT, ff);

         const uint64_t first =
            eval->regs[ff.first_heap_chunk] |
            ((uint64_t)eval->regs[ff.first_heap_chunk + 1] << 32);
         const uint64_t last =
            eval->regs[ff.last_heap_chunk] |
            ((uint64_t)eval->regs[ff.last_heap_chunk + 1] << 32);
         uint64_t top, bottom, poly;

         td_values_before(c, t, &top, &bottom, &poly);
         if ((first != top || last != bottom) && s->bad_finish++ == 0) {
            s->bad_finish_td = t;
            s->bad_finish_first = first;
            s->bad_finish_last = last;
         }
      }

      /* b：交还之前这个描述符已写 0，写 0 之后依次等 LS、失效、等 IMM_FLUSH。 */
      if (s->order == PANVK_TILER_OOM_ORDER_B && t < s->td_count) {
         const uint32_t *w = td_words(s, t);
         const bool cleared = w[0] == 0 && w[1] == 0 && w[10] == 0 &&
                              w[11] == 0 && w[12] == 0 && w[13] == 0;

         if (!cleared || s->zeroed != 7 || s->handover != 3) {
            if (s->bad_handover++ == 0) {
               s->bad_td = t;
               s->bad_zeroed = cleared ? s->zeroed : s->zeroed | 0x100;
               s->bad_step = s->handover;
            }
         }
      }
      s->zeroed = 0;
      s->handover = 0;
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

/* 诊断环的初值：到回绕还剩 c->diag_slots_left 格，已写过的格数与写指针与之对应
 * （剩 0 格时写指针在环的第 0 格，与建队列后的初值相同）。 */
#define DIAG_SEQ0 1u

static uint32_t
diag_first_index(const struct oom_case *c)
{
   return c->diag_slots_left ? PANVK_TILER_OOM_DIAG_ROUNDS - c->diag_slots_left
                             : 0;
}

/* 诊断记录的核对：按环的规则推出每次处理写哪一格，核最后一次处理的记录与上下文
 * 的五项、没写过的格保持 0、环里各轮按轮序号连续。 */
static void
check_diag(const struct oom_case *c, const struct oom_state *s,
           const struct panvk_tiler_oom_diag_round *diag)
{
   const uint32_t repeats = c->repeats ? c->repeats : 1;
   const size_t rsz = sizeof(diag[0]);
   bool written[PANVK_TILER_OOM_DIAG_ROUNDS] = {false};
   uint32_t left = c->diag_slots_left;
   uint32_t next = diag_first_index(c);
   uint32_t idx = 0;

   for (uint32_t r = 0; r < repeats; r++) {
      if (left == 0) {
         next = 0;
         left = PANVK_TILER_OOM_DIAG_ROUNDS;
      }
      idx = next;
      left--;
      next = idx + 1;
      written[idx] = true;
   }

   const struct panvk_tiler_oom_diag_round *rec = &diag[idx];

   CHECK(s->ctx->tiler_oom_ctx.diag_slots_left == left,
         "%s: diag_slots_left %u, expected %u", c->name,
         s->ctx->tiler_oom_ctx.diag_slots_left, left);
   CHECK(s->ctx->tiler_oom_ctx.diag_seq == DIAG_SEQ0 + repeats,
         "%s: diag_seq %u, expected %u", c->name, s->ctx->tiler_oom_ctx.diag_seq,
         DIAG_SEQ0 + repeats);
   CHECK(s->ctx->tiler_oom_ctx.diag_next == DIAG_ADDR + next * rsz,
         "%s: diag_next 0x%" PRIx64, c->name, s->ctx->tiler_oom_ctx.diag_next);
   CHECK(s->ctx->tiler_oom_ctx.diag_release ==
            DIAG_ADDR + idx * rsz +
               offsetof(struct panvk_tiler_oom_diag_round, release),
         "%s: diag_release 0x%" PRIx64, c->name,
         s->ctx->tiler_oom_ctx.diag_release);
   CHECK(s->ctx->tiler_oom_ctx.diag_base == DIAG_ADDR,
         "%s: diag_base 0x%" PRIx64, c->name, s->ctx->tiler_oom_ctx.diag_base);

   CHECK(rec->counter == c->counter && rec->td_count == s->td_count &&
            rec->td_base == TD_ADDR && rec->seq == DIAG_SEQ0 + repeats - 1,
         "%s: diag header counter %u td_count %u td_base 0x%" PRIx64 " seq %u",
         c->name, rec->counter, rec->td_count, rec->td_base, rec->seq);
   CHECK(rec->t_entry != 0 && rec->t_entry < rec->t_ir_issue &&
            rec->t_ir_issue < rec->t_ir_done && rec->t_ir_done < rec->t_release,
         "%s: diag timestamps entry %" PRIu64 " ir_issue %" PRIu64
         " ir_done %" PRIu64 " release %" PRIu64 " (want all written, in order)",
         c->name, rec->t_entry, rec->t_ir_issue, rec->t_ir_done, rec->t_release);

   for (uint32_t t = 0; t < s->td_count; t++) {
      uint64_t top, bottom, poly;

      td_values_before(c, t, &top, &bottom, &poly);
      CHECK(rec->entry[t].completed_top == top &&
               rec->entry[t].completed_bottom == bottom &&
               rec->entry[t].polygon_list == poly,
            "%s: diag entry td %u: top 0x%" PRIx64 " bottom 0x%" PRIx64
            " polygon_list 0x%" PRIx64, c->name, t, rec->entry[t].completed_top,
            rec->entry[t].completed_bottom, rec->entry[t].polygon_list);
      CHECK(rec->release[t].completed_top == top &&
               rec->release[t].completed_bottom == bottom,
            "%s: diag release td %u: top 0x%" PRIx64 " bottom 0x%" PRIx64,
            c->name, t, rec->release[t].completed_top,
            rec->release[t].completed_bottom);
   }

   /* 没有轮到的格与通道末尾的小环保持建立时的 0。 */
   size_t dirty = 0;
   for (uint32_t i = 0; i < PANVK_TILER_OOM_DIAG_ROUNDS; i++) {
      const uint8_t *bytes = (const uint8_t *)&diag[i];

      if (written[i])
         continue;
      for (size_t k = 0; k < rsz; k++)
         dirty += bytes[k] != 0;
   }
   const uint8_t *tail = (const uint8_t *)diag + PANVK_TILER_OOM_DIAG_LAST_HDR_OFFSET;
   for (size_t k = 0;
        k < PANVK_TILER_OOM_DIAG_SIZE - PANVK_TILER_OOM_DIAG_LAST_HDR_OFFSET; k++)
      dirty += tail[k] != 0;
   CHECK(dirty == 0, "%s: %zu byte(s) written outside the recorded rounds",
         c->name, dirty);

   /* 环里各轮按轮序号从旧到新连续，最新的是最后一次处理。 */
   uint32_t order[PANVK_TILER_OOM_DIAG_ROUNDS];
   const uint32_t n = panvk_tiler_oom_diag_order(diag, order);
   const uint32_t want_n = MIN2(repeats, PANVK_TILER_OOM_DIAG_ROUNDS);
   bool consecutive = n == want_n;
   for (uint32_t k = 0; consecutive && k < n; k++)
      consecutive = diag[order[k]].seq == DIAG_SEQ0 + repeats - n + k;
   CHECK(consecutive && panvk_tiler_oom_diag_kth_newest(diag, 0) == (int32_t)idx,
         "%s: ring holds %u round(s) (want %u) with consecutive seq ending at %u, "
         "newest at slot %d (want %u)", c->name, n, want_n,
         DIAG_SEQ0 + repeats - 1, panvk_tiler_oom_diag_kth_newest(diag, 0), idx);

   struct panvk_tiler_oom_diag_summary sum;
   const uint32_t tiled = c->tiled_last - c->tiled_first + 1;

   panvk_tiler_oom_diag_summarize(rec, &sum);
   CHECK(sum.tiled == tiled && sum.first_tiled == (int32_t)c->tiled_first &&
            sum.last_tiled == (int32_t)c->tiled_last &&
            sum.entry_completed == tiled && sum.tiled_without_completed == 0 &&
            sum.release_completed == tiled,
         "%s: diag summary tiled %u first %d last %d entry_completed %u "
         "tiled_without_completed %u release_completed %u", c->name, sum.tiled,
         sum.first_tiled, sum.last_tiled, sum.entry_completed,
         sum.tiled_without_completed, sum.release_completed);
}

/* 排序、取第 k 新与最短发出到等完间隔（纯函数）：设想的四轮写在第 3、0、9、5 格，
 * 轮序号 12、13、10、11；时间戳频率取开发板的 24 MHz（GpuCntFrq）。 */
static void
test_diag_order(void)
{
   const unsigned failures_before = failures;
   struct panvk_tiler_oom_diag_round *r =
      calloc(PANVK_TILER_OOM_DIAG_ROUNDS, sizeof(*r));
   static const uint32_t slot[4] = {3, 0, 9, 5};
   static const uint32_t seq[4] = {12, 13, 10, 11};
   /* 发出到等完的间隔：2400、1200、48000 与倒退（不计）个 tick */
   static const uint64_t wait[4] = {2400, 1200, 48000, 0};
   uint32_t order[PANVK_TILER_OOM_DIAG_ROUNDS];
   uint32_t timed = 0;

   for (uint32_t i = 0; i < 4; i++) {
      r[slot[i]].td_count = 1;
      r[slot[i]].seq = seq[i];
      r[slot[i]].t_ir_issue = 1000000u + i;
      r[slot[i]].t_ir_done = wait[i] ? r[slot[i]].t_ir_issue + wait[i] : 5;
   }
   r[7].seq = 99; /* td_count 为 0：没写过，不计 */

   const uint32_t n = panvk_tiler_oom_diag_order(r, order);
   CHECK(n == 4 && order[0] == 9 && order[1] == 5 && order[2] == 3 &&
            order[3] == 0,
         "diag order: %u round(s), %u %u %u %u (want 9 5 3 0)", n, order[0],
         order[1], order[2], order[3]);
   CHECK(panvk_tiler_oom_diag_kth_newest(r, 0) == 0 &&
            panvk_tiler_oom_diag_kth_newest(r, 3) == 9 &&
            panvk_tiler_oom_diag_kth_newest(r, 4) == -1,
         "diag kth newest");
   const double us = panvk_tiler_oom_diag_min_ir_wait_us(r, 24000000u, &timed);
   CHECK(timed == 3 && us > 49.99 && us < 50.01,
         "diag min_ir_wait_us %.3f over %u round(s) (want 50 us over 3)", us,
         timed);
   CHECK(panvk_tiler_oom_diag_min_ir_wait_us(r, 0, &timed) < 0 && timed == 3,
         "diag min_ir_wait_us without a frequency");
   memset(r, 0, PANVK_TILER_OOM_DIAG_ROUNDS * sizeof(*r));
   CHECK(panvk_tiler_oom_diag_min_ir_wait_us(r, 24000000u, &timed) < 0 &&
            timed == 0 && panvk_tiler_oom_diag_order(r, order) == 0,
         "diag of an empty ring");

   /* 通道末尾小环的排序 */
   struct panvk_tiler_oom_diag_last last[PANVK_TILER_OOM_DIAG_LAST_SLOTS];
   uint32_t last_order[PANVK_TILER_OOM_DIAG_LAST_SLOTS];
   memset(last, 0, sizeof(last));
   last[2].seq = 8;
   last[1].seq = 6;
   last[63].seq = 7;
   CHECK(panvk_tiler_oom_diag_last_order(last, last_order) == 3 &&
            last_order[0] == 1 && last_order[1] == 63 && last_order[2] == 2,
         "diag last order");
   /* 布局：时间戳的负偏移放得进 STORE_STATE 的 16 位有符号偏移；上下文里的五项
    * 合计 32 字节 */
   CHECK(PANVK_TILER_OOM_DIAG_REL(t_entry) >= INT16_MIN &&
            PANVK_TILER_OOM_DIAG_REL(t_release) < 0,
         "diag relative offsets");
   CHECK(offsetof(struct panvk_cs_subqueue_context, debug) -
               offsetof(struct panvk_cs_subqueue_context,
                        tiler_oom_ctx.diag_slots_left) ==
            32,
         "diag context fields are 32 bytes");

   free(r);
   printf("TEST diag-order %s\n", failures != failures_before ? "fail" : "ok");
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

/* 摆平铺器描述符：已分块的写多边形列表、层级掩码与完成块首尾指针，其余为 0。 */
static void
fill_tds(const struct oom_case *c, struct oom_state *st)
{
   memset(st->tds, 0, (size_t)st->td_count * td_size());
   for (uint32_t t = 0; t < st->td_count; t++) {
      uint32_t *w = (uint32_t *)(st->tds + (size_t)t * td_size());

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
}

static void
run_case(const struct oom_case *case_in, enum panvk_tiler_oom_order order)
{
   const unsigned failures_before = failures;
   uint64_t *code = calloc(1, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   bool valid;
   const size_t len = emit_handler(code, case_in->has_zs_ext, case_in->rt_count,
                                   false, case_in->diag, order, &valid);
   /* 用例名后面加上次序，各处报错里的 c->name 即带次序。 */
   char name[96];
   struct oom_case named = *case_in;
   const struct oom_case *c = &named;

   snprintf(name, sizeof(name), "%s/%s", case_in->name,
            panvk_tiler_oom_order_name(order));
   named.name = name;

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
      .order = order,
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

   fill_tds(c, &s);

   /* 诊断缓冲与上下文里的五项：照 init_subqueue 的取值，到回绕还剩的格数与写指针
    * 按用例取、轮序号从 DIAG_SEQ0 起。不带诊断的用例五项都是 0，缓冲不交给求值器：
    * 处理程序读写它即判失败。 */
   struct panvk_tiler_oom_diag_round *diag =
      calloc(1, PANVK_TILER_OOM_DIAG_SIZE);
   if (c->diag) {
      s.ctx->tiler_oom_ctx.diag_slots_left = c->diag_slots_left;
      s.ctx->tiler_oom_ctx.diag_seq = DIAG_SEQ0;
      s.ctx->tiler_oom_ctx.diag_next =
         DIAG_ADDR + diag_first_index(c) * sizeof(*diag);
      s.ctx->tiler_oom_ctx.diag_release =
         DIAG_ADDR + offsetof(struct panvk_tiler_oom_diag_round, release);
      s.ctx->tiler_oom_ctx.diag_base = DIAG_ADDR;
   }

   const uint32_t repeats = c->repeats ? c->repeats : 1;
   uint64_t ts_base = 1000;
   for (uint32_t rep = 0; rep < repeats; rep++) {
      if (rep > 0) {
         /* 下一次处理：描述符与计数摆回原样，诊断环接着写 */
         fill_tds(c, &s);
         s.ctx->tiler_oom_ctx.counter = c->counter;
         s.frag_runs = 0;
         s.finish_runs = 0;
      }
      s.zeroed = 0;
      s.handover = 0;
      s.bad_handover = 0;
      s.td_stores_unwaited = false;
      s.last_sync_wait_ls = false;
      s.invalidates = 0;
      s.post_invalidates = 0;
      s.post_unwaited = false;
      s.post_after_wait_ls = false;
      s.chunks_loaded_td = UINT32_MAX;
      s.chunks_load_pending = false;
      s.chunk_loads = 0;
      s.store_before_load_wait = 0;
      s.bad_finish = 0;
      struct panvk_cs_eval eval;
      panvk_cs_eval_init(&eval);
      eval.max_steps = 200000;
      /* 时间戳随处理的次数往后排，环里各轮的时间不重叠 */
      eval.timestamp_base = ts_base;
      ts_base += 1000000;
      eval.on_event = on_event;
      eval.event_data = &s;
      eval.sync_events = true;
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

      /* 交接次序（第 7 项）。 */
      CHECK(s.bad_handover == 0,
            "%s: %u FINISH_FRAGMENT(s) not preceded by the zero stores, WAIT "
            "LS, OTHER_INVALIDATE and WAIT IMM_FLUSH; first at td %u (zeroed "
            "0x%x%s, step %u of 3)", c->name, s.bad_handover, s.bad_td,
            s.bad_zeroed & 7, (s.bad_zeroed & 0x100) ? ", words not zero" : "",
            s.bad_step);
      const uint32_t want_invalidates =
         order == PANVK_TILER_OOM_ORDER_B ? s.td_count + 1 : 1;
      CHECK(s.invalidates == want_invalidates && s.post_invalidates == 1,
            "%s: %u OTHER_INVALIDATE(s), %u after the hand-over loop "
            "(expected %u and 1)", c->name, s.invalidates, s.post_invalidates,
            want_invalidates);
      if (order == PANVK_TILER_OOM_ORDER_OLD) {
         CHECK(s.post_unwaited && !s.post_after_wait_ls,
               "%s: old order waits for the zero stores before the invalidate "
               "after the loop (unwaited %u, right after WAIT LS %u)", c->name,
               s.post_unwaited, s.post_after_wait_ls);
      } else {
         CHECK(!s.post_unwaited && s.post_after_wait_ls,
               "%s: the invalidate after the loop does not follow a WAIT LS "
               "for the zero stores (unwaited %u, right after WAIT LS %u)",
               c->name, s.post_unwaited, s.post_after_wait_ls);
      }

      /* 交还的块与写 0 之前装载的先后（三种次序）。 */
      if (s.bad_finish) {
         uint64_t top, bottom, poly;

         td_values_before(c, s.bad_finish_td, &top, &bottom, &poly);
         CHECK(false,
               "%s: %u FINISH_FRAGMENT(s) hand back other chunks than the "
               "descriptor held before the handler; first at td %u: first "
               "0x%" PRIx64 " last 0x%" PRIx64 ", expected 0x%" PRIx64
               " and 0x%" PRIx64, c->name, s.bad_finish, s.bad_finish_td,
               s.bad_finish_first, s.bad_finish_last, top, bottom);
      }
      CHECK(s.chunk_loads == s.td_count,
            "%s: %u load(s) of the completed chunk pointers (words 10-13), "
            "expected %u", c->name, s.chunk_loads, s.td_count);
      CHECK(s.store_before_load_wait == 0,
            "%s: %u store(s) to a tiler descriptor between the load of its "
            "completed chunk pointers and the next WAIT LS; first at td %u "
            "word %u", c->name, s.store_before_load_wait, s.sblw_td,
            s.sblw_word);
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
   const unsigned failures_before = failures;
   uint64_t *code = calloc(1, PANVK_TILER_OOM_HANDLER_MAX_SIZE);

   /* 三种次序 × 诊断 × 命令流追踪 × 深度模板扩展 × 1～8 个渲染目标。 */
   for (unsigned o = 0; o < ARRAY_SIZE(all_orders); o++) {
      const enum panvk_tiler_oom_order order = all_orders[o];
      const char *oname = panvk_tiler_oom_order_name(order);
      size_t max_len[2] = {0, 0};
      size_t max_diag_len = 0;

      for (uint32_t diag = 0; diag <= 1; diag++) {
         for (uint32_t tracing = 0; tracing <= 1; tracing++) {
            for (uint32_t zs = 0; zs <= 1; zs++) {
               for (uint32_t rt = 1; rt <= MAX_RTS; rt++) {
                  bool valid;
                  const size_t len =
                     emit_handler(code, zs, rt, tracing, diag, order, &valid);

                  CHECK(valid && len <= PANVK_TILER_OOM_HANDLER_MAX_SIZE,
                        "variant order %s diag %u tracing %u zs %u rt %u: %zu "
                        "bytes, capacity %u", oname, diag, tracing, zs, rt,
                        len, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
                  for (size_t i = len / sizeof(uint64_t);
                       i < PANVK_TILER_OOM_HANDLER_MAX_SIZE / sizeof(uint64_t);
                       i++)
                     CHECK(code[i] == 0,
                           "variant order %s diag %u tracing %u zs %u rt %u: "
                           "instruction %zu past the handler length %zu",
                           oname, diag, tracing, zs, rt, i, len);
                  if (diag)
                     max_diag_len = MAX2(max_diag_len, len);
                  else
                     max_len[tracing] = MAX2(max_len[tracing], len);
               }
            }
         }
      }

      printf("TEST variant-sizes/%s %s (largest %zu, with tracing %zu, with "
             "diag %zu, of %u bytes)\n",
             oname, failures != failures_before ? "fail" : "ok", max_len[0],
             max_len[1], max_diag_len, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   }
   free(code);
}

/* old 次序与改前逐条相同（panvk_tiler_oom_golden.h）。 */
static uint64_t
golden_fnv1a64(const uint64_t *code, size_t count)
{
   uint64_t h = 0xcbf29ce484222325ull;

   for (size_t i = 0; i < count; i++) {
      for (unsigned k = 0; k < 8; k++) {
         h ^= (code[i] >> (8 * k)) & 0xff;
         h *= 0x100000001b3ull;
      }
   }
   return h;
}

/* 逐条比一个变体的指令字，报第一条不同的。 */
static void
golden_compare_words(const char *what, const uint64_t *got, size_t got_count,
                     const uint64_t *want, size_t want_count)
{
   const size_t n = MIN2(got_count, want_count);

   for (size_t i = 0; i < n; i++) {
      if (got[i] != want[i]) {
         CHECK(false, "old golden %s: instruction %zu is 0x%016" PRIx64
               ", before the change 0x%016" PRIx64, what, i, got[i], want[i]);
         return;
      }
   }
   CHECK(got_count == want_count, "old golden %s: %zu instructions, before "
         "the change %zu", what, got_count, want_count);
}

static void
test_old_golden(void)
{
   const unsigned failures_before = failures;
   uint64_t *code = calloc(1, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   uint32_t mismatched = 0;
   bool valid;
   size_t len;

   CHECK(ARRAY_SIZE(tiler_oom_golden) == 2 * 2 * 2 * MAX_RTS,
         "old golden: %zu variants, expected %u",
         (size_t)ARRAY_SIZE(tiler_oom_golden), 2 * 2 * 2 * MAX_RTS);
   for (unsigned i = 0; i < ARRAY_SIZE(tiler_oom_golden); i++) {
      const struct tiler_oom_golden *g = &tiler_oom_golden[i];

      len = emit_handler(code, g->zs, g->rt, g->tracing, g->diag,
                         PANVK_TILER_OOM_ORDER_OLD, &valid);
      const uint64_t h = golden_fnv1a64(code, len / sizeof(uint64_t));
      if (valid && len == g->bytes && h == g->fnv1a64)
         continue;
      mismatched++;
      CHECK(false, "old golden diag %u tracing %u zs %u rt %u: %zu bytes hash "
            "0x%016" PRIx64 ", before the change %u bytes hash 0x%016" PRIx64,
            g->diag, g->tracing, g->zs, g->rt, len, h, g->bytes, g->fnv1a64);
   }

   len = emit_handler(code, false, 1, false, false, PANVK_TILER_OOM_ORDER_OLD,
                      &valid);
   golden_compare_words("board", code, len / sizeof(uint64_t),
                        tiler_oom_golden_board,
                        ARRAY_SIZE(tiler_oom_golden_board));
   len = emit_handler(code, false, 1, false, true, PANVK_TILER_OOM_ORDER_OLD,
                      &valid);
   golden_compare_words("board diag", code, len / sizeof(uint64_t),
                        tiler_oom_golden_board_diag,
                        ARRAY_SIZE(tiler_oom_golden_board_diag));

   /* 次序的名字（日志与 coherency diag 一行用）。 */
   CHECK(strcmp(panvk_tiler_oom_order_name(PANVK_TILER_OOM_ORDER_B), "b") == 0 &&
            strcmp(panvk_tiler_oom_order_name(PANVK_TILER_OOM_ORDER_A), "a") == 0 &&
            strcmp(panvk_tiler_oom_order_name(PANVK_TILER_OOM_ORDER_OLD),
                   "old") == 0,
         "order names");

   printf("TEST old-golden %s (%zu variants, %u differ)\n",
          failures != failures_before ? "fail" : "ok",
          (size_t)ARRAY_SIZE(tiler_oom_golden), mismatched);
   free(code);
}

/* a 次序是 old 加一条等 LS：六十四个变体里，a 的最后一条 FLUSH_CACHE2（循环之后的
 * 失效）紧前是只等 LS 的 WAIT，去掉这一条之后整格（含返回的长度之后的 0）与 old
 * 逐字相同。 */
static void
test_a_is_old_plus_wait(void)
{
   const unsigned failures_before = failures;
   const size_t cap = PANVK_TILER_OOM_HANDLER_MAX_SIZE / sizeof(uint64_t);
   uint64_t *code_a = calloc(1, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   uint64_t *code_old = calloc(1, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   uint32_t variants = 0, differ = 0;

   for (uint32_t diag = 0; diag <= 1; diag++) {
      for (uint32_t tracing = 0; tracing <= 1; tracing++) {
         for (uint32_t zs = 0; zs <= 1; zs++) {
            for (uint32_t rt = 1; rt <= MAX_RTS; rt++) {
               bool valid_a, valid_old;
               const size_t len_a = emit_handler(code_a, zs, rt, tracing, diag,
                                                 PANVK_TILER_OOM_ORDER_A,
                                                 &valid_a);
               const size_t len_old = emit_handler(
                  code_old, zs, rt, tracing, diag, PANVK_TILER_OOM_ORDER_OLD,
                  &valid_old);
               size_t flush = SIZE_MAX;
               bool same;

               variants++;
               for (size_t i = 0; i < len_a / sizeof(uint64_t); i++) {
                  pan_cast_and_unpack(&code_a[i], CS_BASE, base);
                  if (base.opcode == MALI_CS_OPCODE_FLUSH_CACHE2)
                     flush = i;
               }

               bool wait_ls = false;
               if (flush != SIZE_MAX && flush > 0) {
                  pan_cast_and_unpack(&code_a[flush - 1], CS_BASE, prev);
                  if (prev.opcode == MALI_CS_OPCODE_WAIT) {
                     pan_cast_and_unpack(&code_a[flush - 1], CS_WAIT, wait);
                     wait_ls = wait.wait_mask == SB_MASK(LS);
                  }
               }

               same = valid_a && valid_old && wait_ls;
               /* 去掉那条 WAIT，后面的指令前移一格，末格补 0。 */
               for (size_t i = 0; same && i < cap; i++) {
                  const size_t src = i < flush - 1 ? i : i + 1;
                  const uint64_t want = src < cap ? code_a[src] : 0;

                  same = want == code_old[i];
               }
               if (same)
                  continue;
               if (differ++ == 0)
                  CHECK(false,
                        "a vs old diag %u tracing %u zs %u rt %u: a (%zu "
                        "bytes) without the WAIT LS before its last "
                        "FLUSH_CACHE2 (at %lld, %s) differs from old (%zu "
                        "bytes)", diag, tracing, zs, rt, len_a,
                        flush == SIZE_MAX ? -1ll : (long long)flush,
                        wait_ls ? "preceded by WAIT LS" : "not preceded by "
                                                          "WAIT LS",
                        len_old);
            }
         }
      }
   }
   CHECK(differ == 0, "a vs old: %u of %u variant(s) differ", differ, variants);

   printf("TEST a-is-old-plus-wait %s (%u variants, %u differ)\n",
          failures != failures_before ? "fail" : "ok", variants, differ);
   free(code_a);
   free(code_old);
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

/* --dump-old-golden：按 old 次序打印 panvk_tiler_oom_golden.h 的表（文件头与
 * 结构定义不打）。 */
static void
golden_dump_words(const char *name, const uint64_t *code, size_t count)
{
   printf("static const uint64_t %s[%zu] = {\n", name, count);
   for (size_t i = 0; i < count; i++)
      printf("%s0x%016" PRIx64 "ull,%s", i % 3 == 0 ? "   " : " ", code[i],
             i % 3 == 2 || i + 1 == count ? "\n" : "");
   printf("};\n");
}

static int
dump_old_golden(void)
{
   uint64_t *code = calloc(1, PANVK_TILER_OOM_HANDLER_MAX_SIZE);
   bool valid;
   size_t len;

   printf("static const struct tiler_oom_golden tiler_oom_golden[] = {\n");
   for (uint32_t diag = 0; diag <= 1; diag++) {
      for (uint32_t tracing = 0; tracing <= 1; tracing++) {
         for (uint32_t zs = 0; zs <= 1; zs++) {
            for (uint32_t rt = 1; rt <= MAX_RTS; rt++) {
               len = emit_handler(code, zs, rt, tracing, diag,
                                  PANVK_TILER_OOM_ORDER_OLD, &valid);
               printf("   {%u, %u, %u, %u, %zu, 0x%016" PRIx64 "ull},\n", diag,
                      tracing, zs, rt, len,
                      golden_fnv1a64(code, len / sizeof(uint64_t)));
            }
         }
      }
   }
   printf("};\n\n");
   len = emit_handler(code, false, 1, false, false, PANVK_TILER_OOM_ORDER_OLD,
                      &valid);
   golden_dump_words("tiler_oom_golden_board", code, len / sizeof(uint64_t));
   printf("\n");
   len = emit_handler(code, false, 1, false, true, PANVK_TILER_OOM_ORDER_OLD,
                      &valid);
   golden_dump_words("tiler_oom_golden_board_diag", code,
                     len / sizeof(uint64_t));
   free(code);
   return 0;
}

int
main(int argc, char **argv)
{
   if (argc > 1 && strcmp(argv[1], "--dump-old-golden") == 0)
      return dump_old_golden();

   const struct oom_case cases[] = {
      {"board-256-first-td0", false, 1, LAYERS_256, 0, 0, 0},
      {"board-256-first-td20", false, 1, LAYERS_256, 0, 0, 20},
      {"board-256-first-td31", false, 1, LAYERS_256, 0, 0, 31},
      {"board-256-second-td20-27", false, 1, LAYERS_256, 1, 20, 27},
      {"single-layer-tiled", false, 1, 1, 0, 0, 0},
      {"zs-2rt-256-first-td20", true, 2, LAYERS_256, 0, 0, 20},
      /* 带诊断指令：开发板的输入，首次处理（环的初值，写第 0 格）与之后的处理
       * （环的最后一格、环中间）；单层；两个渲染目标加深度模板扩展；连写 70 轮
       * （回绕之后环里是最近 64 轮）。 */
      {"diag-board-256-first-td20", false, 1, LAYERS_256, 0, 0, 20, true, 0},
      {"diag-board-256-second-td20-27", false, 1, LAYERS_256, 1, 20, 27, true,
       1},
      {"diag-board-256-mid-ring", false, 1, LAYERS_256, 1, 20, 27, true, 30},
      {"diag-single-layer-tiled", false, 1, 1, 0, 0, 0, true, 3},
      {"diag-zs-2rt-256-first-td20", true, 2, LAYERS_256, 0, 0, 20, true, 2},
      {"diag-board-256-70-rounds", false, 1, LAYERS_256, 1, 20, 27, true, 0, 0,
       70},
      /* 稀疏的多视图掩码：视图 0、9、15，两个平铺器描述符都已分块；首次处理与
       * 之后的处理各一轮，后一轮只有第二个描述符分过块（视图 0 的 Tiler 为 0）。 */
      {"multiview-0x8201-first", true, 1, 0, 0, 0, 1, false, 0, 0x8201},
      {"multiview-0x8201-second-td1", true, 1, 0, 1, 1, 1, false, 0, 0x8201},
   };

   test_variant_sizes();
   test_old_golden();
   test_a_is_old_plus_wait();
   test_diag_summary();
   test_diag_order();
   test_bin_ptr_budget();
   for (unsigned o = 0; o < ARRAY_SIZE(all_orders); o++) {
      for (unsigned i = 0; i < ARRAY_SIZE(cases); i++)
         run_case(&cases[i], all_orders[o]);
   }

   printf("RESULT %s (%u failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
