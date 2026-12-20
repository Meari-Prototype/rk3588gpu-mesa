/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 片元一侧诊断记录的写入位置（csf/panvk_frag_diag.h）的单测。
 *
 * 诊断记录要放在 KMD 的命令流转储读得到的地方。转储只含报错的那一条子队列，
 * 它从这条子队列的上下文第一个字（同步对象数组的地址）找到记录那一行，读
 * syncobjs + 0x40 起的 64 字节（driver/pfscene.h 的 RKG_PFS_SYNC_FRAG_DIAG 与
 * RkgPfsFragDiagDecode）。本测核对写的一侧与之一致：
 *   1. 布局：偏移 0x40，五个字段在 +0x0、+0x4、+0x8、+0x10、+0x18，一行 64 字节；
 *   2. 开发板的地址与值（见下）：从上下文第一个字取同步对象数组的地址，顶点与分块
 *      流进入两遍结束分块、片元流等完一遍有分块的之后，记录那一行是 vt_passes 2、
 *      frag_passes 1、门限、读到的顶点与分块序号 40、frag_tiled_passes 1；三个同步
 *      对象、同一块分配里其余的字节、子队列上下文都不变（以前写进上下文末尾，转储
 *      读的却是报错的计算子队列的上下文，读到的全是 0）；
 *   3. 只清屏的渲染通道（顶点与分块流不结束分块）：frag_passes 接着加一，
 *      frag_tiled_passes 与 vt_passes 不变，两者照样可以直接相比；
 *   4. 两个函数只改调用方给的暂存寄存器，装地址与门限的寄存器不变。
 *   5. 片元作业开始时的快照（frag_plist_snap，头与 8 槽环）：布局与 KMD 的读法
 *      一致；按  包 P 段出错现场的平铺器上下文与分块指针表原文，
 *      抄下的 32 个字与表头 128 字节逐字相同、序号与 count 加一、state 为 READ；
 *      10 遍之后环转过一圈，各槽序号按写入次序；Polygon List 低 32 位为 0 时不读
 *      表（NO_LIST），高 32 位不是 0x00080000（别的标志或地址不低于 4 GiB）时不读
 *      表（SKIPPED），这两种都不按错的地址去读；头里的 next 越界时仍写在这块分配
 *      之内；头与写到的槽之外的字节与寄存器不变。
 *   6. 平铺器上下文复位（get_tiler_desc 的三条 STORE_MULTIPLE，掩码 {0,1,10..15}）
 *      按开发板实测的掩码语义只写字 0～31：字 16～31 清零，其后的帧缓冲描述符不动；
 *      掩码带空位的 LOAD_MULTIPLE 让求值器停下。
 *   7. 快照的对照空转（frag_start_delay）：读的次数正好是快照一遍的两倍，只读写同步
 *      对象数组那块分配（头的 count 加一，各槽仍是 0），不读平铺器上下文与分块
 *      指针表，寄存器只动给出的暂存寄存器。
 *
 * 用主机上的命令流求值器（tests/panvk_cs_eval.h）逐条执行构造器发出的指令。
 * 寄存器号与驱动相同：子队列上下文在 90 号对，暂存 0 号 = 66。
 */
// 文档：VK-CMD-GFX

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "genxml/cs_builder.h"

#include "csf/panvk_frag_diag.h"

#include "panvk_cs_eval.h"

/* 物理寄存器号：上下文 90 号对；暂存 0、2、4 号对与 6、7 号（66 + n），与
 * wait_finish_tiling 用的相同。 */
#define CTX_REG     90u
#define SYNC_REG    66u
#define WAIT_REG    68u
#define SEQNO_REG   70u
#define PASSES_REG  72u
#define TILED_REG   73u

/* 开发板实测（W 模式出错时的 pfdump #1）：报错的是计算子队列，它的上下文在
 * 0x1fffda500，第一行 00000001fffda000 0000000000000003（同步对象数组的地址与
 * iter_sb 3）；同步对象数组在 0x1fffda000，顶点与分块、片元、计算三个序号是
 * 40、46、46，状态都是 0。 */
#define BOARD_CTX_ADDR      0x1fffda500ull
#define BOARD_SYNCOBJS_ADDR 0x1fffda000ull
#define BOARD_ITER_SB       3u
#define BOARD_VT_SEQNO      40u
#define BOARD_FRAG_SEQNO    46u
#define BOARD_COMP_SEQNO    46u

/* 同步对象数组的分配：每个同步对象按 64 字节对齐，三个共 192 字节
 * （panvk_vX_gpu_queue.c 的 init_queue）。 */
#define SYNCOBJS_ALLOC 192u
/* 上下文只登记前 0x100 字节：报错的上下文在开发板转储里读的就是这一段。 */
#define CTX_BYTES 0x100u

/* 没有写入时应保持的填充值。 */
#define POISON_BYTE 0x5au
#define POISON_REG  0xc0de0000u

#define MAX_OUTPUT_SIZE 256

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

static uint64_t
rd64(const uint8_t *p)
{
   uint64_t v;

   memcpy(&v, p, sizeof(v));
   return v;
}

static uint32_t
rd32(const uint8_t *p)
{
   uint32_t v;

   memcpy(&v, p, sizeof(v));
   return v;
}

static void
wr64(uint8_t *p, uint64_t v)
{
   memcpy(p, &v, sizeof(v));
}

/* 一段要执行的命令流：vt 为顶点与分块流进入结束分块的遍数，frag 为真时片元流
 * 等完一遍，tiled 为这一遍有没有分块。两条流都先从上下文第一个字取同步对象数组
 * 的地址，与 flush_tiling、wait_finish_tiling 相同。 */
static unsigned
build_stream(uint64_t *out, unsigned vt, bool frag, bool tiled,
             uint64_t wait_point)
{
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer buffer = {
      .cpu = out,
      .gpu = 0x0,
      .capacity = MAX_OUTPUT_SIZE,
   };

   memset(out, 0, MAX_OUTPUT_SIZE * sizeof(*out));
   cs_builder_init(&b, &conf, buffer);

   cs_move64_to(&b, cs_reg64(&b, CTX_REG), BOARD_CTX_ADDR);
   cs_load64_to(&b, cs_reg64(&b, SYNC_REG), cs_reg64(&b, CTX_REG), 0);
   cs_flush_loads(&b);

   for (unsigned i = 0; i < vt; i++)
      panvk_frag_diag_vt_pass(&b, cs_reg64(&b, SYNC_REG),
                              cs_reg32(&b, PASSES_REG));

   if (frag) {
      cs_move64_to(&b, cs_reg64(&b, WAIT_REG), wait_point);
      panvk_frag_diag_frag_wait(&b, cs_reg64(&b, SYNC_REG),
                                cs_reg64(&b, WAIT_REG),
                                cs_reg64(&b, SEQNO_REG),
                                cs_reg32(&b, PASSES_REG),
                                cs_reg32(&b, TILED_REG), tiled);
   }

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

/* 开发板转储里的内存：同步对象数组整块分配与报错的上下文。记录那一行按建队列时
 * 清零，其余未用的字节填充，用来发现写到别处的存取。 */
struct board_mem {
   uint8_t syncobjs[SYNCOBJS_ALLOC];
   uint8_t ctx[CTX_BYTES];
};

static void
board_mem_init(struct board_mem *m)
{
   memset(m, POISON_BYTE, sizeof(*m));

   memset(m->syncobjs, 0, 48);
   wr64(&m->syncobjs[0x00], BOARD_VT_SEQNO);
   wr64(&m->syncobjs[0x10], BOARD_FRAG_SEQNO);
   wr64(&m->syncobjs[0x20], BOARD_COMP_SEQNO);
   memset(&m->syncobjs[PANVK_FRAG_DIAG_OFFSET], 0,
          sizeof(struct panvk_frag_diag));

   wr64(&m->ctx[0x00], BOARD_SYNCOBJS_ADDR);
   wr64(&m->ctx[0x08], BOARD_ITER_SB);
}

static bool
run_stream(struct panvk_cs_eval *eval, struct board_mem *m,
           const uint64_t *instrs, unsigned count, const char *name)
{
   panvk_cs_eval_init(eval);
   for (unsigned i = 0; i < PANVK_CS_EVAL_MAX_REGS; i++)
      eval->regs[i] = POISON_REG + i;

   if (count == 0) {
      printf("FAIL %s: the builder rejected the stream\n", name);
      failures++;
      return false;
   }
   if (!panvk_cs_eval_add_mem(eval, BOARD_SYNCOBJS_ADDR, m->syncobjs,
                              sizeof(m->syncobjs)) ||
       !panvk_cs_eval_add_mem(eval, BOARD_CTX_ADDR, m->ctx, sizeof(m->ctx)) ||
       !panvk_cs_eval_run(eval, instrs, count)) {
      printf("FAIL %s: the evaluator stopped: %s\n", name,
             eval->error == NULL ? "(no reason)" : eval->error);
      failures++;
      return false;
   }
   return true;
}

/* 记录那一行以外的字节与 ref 逐字节相同。 */
static void
check_untouched(const struct board_mem *m, const struct board_mem *ref,
                const char *name)
{
   for (unsigned i = 0; i < SYNCOBJS_ALLOC; i++) {
      if (i >= PANVK_FRAG_DIAG_OFFSET &&
          i < PANVK_FRAG_DIAG_OFFSET + sizeof(struct panvk_frag_diag))
         continue;
      CHECK(m->syncobjs[i] == ref->syncobjs[i],
            "%s: syncobjs +0x%x changed from 0x%02x to 0x%02x", name, i,
            ref->syncobjs[i], m->syncobjs[i]);
   }
   CHECK(memcmp(m->ctx, ref->ctx, sizeof(m->ctx)) == 0,
         "%s: the subqueue context at 0x%" PRIx64 " was written", name,
         (uint64_t)BOARD_CTX_ADDR);
}

static void
check_line(const struct board_mem *m, uint32_t vt_passes, uint32_t frag_passes,
           uint64_t wait_point, uint64_t vt_seqno, uint32_t frag_tiled_passes,
           const char *name)
{
   const uint8_t *line = &m->syncobjs[PANVK_FRAG_DIAG_OFFSET];

   CHECK(rd32(line + 0x0) == vt_passes, "%s: vt_passes %u, want %u", name,
         rd32(line + 0x0), vt_passes);
   CHECK(rd32(line + 0x4) == frag_passes, "%s: frag_passes %u, want %u", name,
         rd32(line + 0x4), frag_passes);
   CHECK(rd64(line + 0x8) == wait_point,
         "%s: vt_sync_point %" PRIu64 ", want %" PRIu64, name,
         rd64(line + 0x8), wait_point);
   CHECK(rd64(line + 0x10) == vt_seqno,
         "%s: vt_seqno %" PRIu64 ", want %" PRIu64, name, rd64(line + 0x10),
         vt_seqno);
   CHECK(rd32(line + 0x18) == frag_tiled_passes,
         "%s: frag_tiled_passes %u, want %u", name, rd32(line + 0x18),
         frag_tiled_passes);
   for (unsigned i = 0x1c; i < 0x40; i++)
      CHECK(line[i] == 0, "%s: reserved byte +0x%x is 0x%02x", name, i,
            line[i]);
}

/* 1. 布局：与 KMD 的读法逐项相同。 */
static void
test_layout(void)
{
   CHECK(PANVK_FRAG_DIAG_OFFSET == 0x40, "offset 0x%x, want 0x40",
         (unsigned)PANVK_FRAG_DIAG_OFFSET);
   CHECK(sizeof(struct panvk_frag_diag) == 64, "size %u, want 64",
         (unsigned)sizeof(struct panvk_frag_diag));
   CHECK(offsetof(struct panvk_frag_diag, vt_passes) == 0x0 &&
            offsetof(struct panvk_frag_diag, frag_passes) == 0x4 &&
            offsetof(struct panvk_frag_diag, vt_sync_point) == 0x8 &&
            offsetof(struct panvk_frag_diag, vt_seqno) == 0x10 &&
            offsetof(struct panvk_frag_diag, frag_tiled_passes) == 0x18,
         "field offsets %u %u %u %u %u, want 0 4 8 16 24",
         (unsigned)offsetof(struct panvk_frag_diag, vt_passes),
         (unsigned)offsetof(struct panvk_frag_diag, frag_passes),
         (unsigned)offsetof(struct panvk_frag_diag, vt_sync_point),
         (unsigned)offsetof(struct panvk_frag_diag, vt_seqno),
         (unsigned)offsetof(struct panvk_frag_diag, frag_tiled_passes));
   /* 开发板实测的地址：转储从 0x1fffda000 读 48 字节的同步对象，记录那一行在
    * 0x1fffda040。 */
   CHECK(BOARD_SYNCOBJS_ADDR + PANVK_FRAG_DIAG_OFFSET == 0x1fffda040ull,
         "line at 0x%" PRIx64 ", want 0x1fffda040",
         (uint64_t)(BOARD_SYNCOBJS_ADDR + PANVK_FRAG_DIAG_OFFSET));
   CHECK(3 * 16 <= PANVK_FRAG_DIAG_OFFSET &&
            PANVK_FRAG_DIAG_OFFSET + 64 <= SYNCOBJS_ALLOC,
         "the line must sit between the sync objects and the allocation end");
}

/* 2 与 4. 开发板的地址与值：顶点与分块流进入两遍结束分块、片元流等完一遍有分块
 * 的。门限取 39：等待条件是序号大于门限，读到的 40 正好让它通过。 */
static void
test_board(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   struct board_mem m, ref;
   struct panvk_cs_eval eval;
   const unsigned count = build_stream(instrs, 2, true, true, 39);

   board_mem_init(&m);
   ref = m;
   if (!run_stream(&eval, &m, instrs, count, "board"))
      return;

   check_line(&m, 2, 1, 39, BOARD_VT_SEQNO, 1, "board");
   check_untouched(&m, &ref, "board");

   /* 装地址与门限的寄存器不变；暂存 4～7 号之外的寄存器只有本流自己设的
    * 上下文、地址与门限三对变了。 */
   const uint64_t sync =
      eval.regs[SYNC_REG] | ((uint64_t)eval.regs[SYNC_REG + 1] << 32);
   const uint64_t wait =
      eval.regs[WAIT_REG] | ((uint64_t)eval.regs[WAIT_REG + 1] << 32);

   CHECK(sync == BOARD_SYNCOBJS_ADDR, "board: r%u pair is 0x%" PRIx64,
         SYNC_REG, sync);
   CHECK(wait == 39, "board: r%u pair is %" PRIu64, WAIT_REG, wait);
   for (unsigned i = 0; i < PANVK_CS_EVAL_MAX_REGS; i++) {
      if (i == CTX_REG || i == CTX_REG + 1 || i == SYNC_REG ||
          i == SYNC_REG + 1 || i == WAIT_REG || i == WAIT_REG + 1 ||
          i == SEQNO_REG || i == SEQNO_REG + 1 || i == PASSES_REG ||
          i == TILED_REG)
         continue;
      CHECK(eval.regs[i] == POISON_REG + i, "board: r%u changed to 0x%08x", i,
            eval.regs[i]);
   }
}

/* 3. 只清屏的渲染通道：顶点与分块流没有结束分块，片元流照样等一遍，只加
 * frag_passes。接着上一次提交的记录，同步对象另被一个屏障加过一次（序号 41）。 */
static void
test_clear_only(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   struct board_mem m, ref;
   struct panvk_cs_eval eval;
   unsigned count = build_stream(instrs, 2, true, true, 39);

   board_mem_init(&m);
   if (!run_stream(&eval, &m, instrs, count, "first submit"))
      return;

   wr64(&m.syncobjs[0x00], BOARD_VT_SEQNO + 1);
   ref = m;
   count = build_stream(instrs, 0, true, false, 40);
   if (!run_stream(&eval, &m, instrs, count, "clear-only pass"))
      return;

   check_line(&m, 2, 2, 40, BOARD_VT_SEQNO + 1, 1, "clear-only pass");
   check_untouched(&m, &ref, "clear-only pass");
}

/* ---- 5. 片元作业开始时的快照（frag_plist_snap） ---------------------------- */

/* 寄存器与 wait_finish_tiling 相同：同步对象数组地址在暂存 0 号对（66），地址对
 * 2 号（68），数据 4～11 号（70～77），state 12 号（78），tmp 13 号（79），槽地址
 * 14 号对（80）。 */
#define SNAP_ADDR_REG  68u
#define SNAP_DATA_REG  70u
#define SNAP_STATE_REG 78u
#define SNAP_TMP_REG   79u
#define SNAP_SLOT_REG  80u

#define SNAP_SLOT_BYTES ((unsigned)sizeof(struct panvk_frag_plist_snap_slot))

/* 开发板实测（ 包 fill-p-klog.txt 的 pfdump #1）：片元流的平铺器上下文
 * 在 0x1fffc6140，字 0～13 原文（以 64 位写）与 +40 一行；分块指针表在 0x7e4680，
 * +0 与 +40 两行原文。出错地址 0x10463000000 就是表 +0 那个字按掩码取出的值。 */
#define SNAP_BOARD_CTX   0x1fffc6140ull
#define SNAP_BOARD_TABLE 0x7e4680ull
static const uint64_t snap_board_ctx[16] = {
   0x00080000007e4680ull, 0x0437077f000000feull, 0x0000000000000000ull,
   0x00000001fffdf000ull, 0x00000001fffe0010ull, 0x0000000000600200ull,
   0x0000000000600200ull, 0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull, 0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000126ull, 0x0000000000000000ull, 0x0000000000000000ull,
   0x0000000000000000ull,
};
static const uint64_t snap_board_table[16] = {
   0x3f00010463000000ull, 0xe400019a98032da2ull, 0x3f40010463000000ull,
   0xe400019c98032ec6ull, 0x3f80010463000000ull, 0xe400019e98032feaull,
   0x3fc0010463000000ull, 0xe40001a09803310eull, 0x3c00010463400000ull,
   0xe40001a298033232ull, 0x3c40010463400000ull, 0xe40001a498033356ull,
   0x3c80010463400000ull, 0xe40001a69803347aull, 0x3cc0010463400000ull,
   0xe40001a89803359eull,
};

struct snap_mem {
   uint8_t syncobjs[PANVK_FRAG_SYNCOBJS_ALLOC];
   uint8_t ctx[PANVK_FRAG_PLIST_SNAP_CTX_BYTES];
   uint8_t table[PANVK_FRAG_PLIST_SNAP_TABLE_BYTES];
};

static void
wr32(uint8_t *p, uint32_t v)
{
   for (unsigned i = 0; i < 4; i++)
      p[i] = (uint8_t)(v >> (8 * i));
}

static uint8_t *
snap_hdr(struct snap_mem *m)
{
   return &m->syncobjs[PANVK_FRAG_PLIST_SNAP_OFFSET];
}

static const uint8_t *
snap_slot(const struct snap_mem *m, unsigned slot)
{
   return &m->syncobjs[PANVK_FRAG_PLIST_SNAP_SLOT0 + slot * SNAP_SLOT_BYTES];
}

static void
snap_mem_init(struct snap_mem *m, uint64_t polygon_list)
{
   memset(m, POISON_BYTE, sizeof(*m));
   /* 建队列时：同步对象、frag_diag 一行、快照头与各槽清零，头写 magic、槽数与
    * 槽大小（init_queue） */
   memset(m->syncobjs, 0, 48);
   wr64(&m->syncobjs[0x00], BOARD_VT_SEQNO);
   wr64(&m->syncobjs[0x10], BOARD_FRAG_SEQNO);
   wr64(&m->syncobjs[0x20], BOARD_COMP_SEQNO);
   memset(&m->syncobjs[PANVK_FRAG_DIAG_OFFSET], 0,
          sizeof(struct panvk_frag_diag));
   memset(&m->syncobjs[PANVK_FRAG_PLIST_SNAP_OFFSET], 0,
          PANVK_FRAG_SYNCOBJS_ALLOC - PANVK_FRAG_PLIST_SNAP_OFFSET);
   wr32(snap_hdr(m) + 0x0, PANVK_FRAG_PLIST_SNAP_MAGIC);
   wr32(snap_hdr(m) + 0xc, PANVK_FRAG_PLIST_SNAP_SLOTS);
   wr32(snap_hdr(m) + 0x10, SNAP_SLOT_BYTES);
   for (unsigned i = 0; i < 16; i++) {
      wr64(&m->ctx[i * 8], snap_board_ctx[i]);
      wr64(&m->table[i * 8], snap_board_table[i]);
   }
   wr64(&m->ctx[0], polygon_list);
}

static unsigned
build_snap_stream(uint64_t *out)
{
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer buffer = {
      .cpu = out,
      .gpu = 0x0,
      .capacity = MAX_OUTPUT_SIZE,
   };

   memset(out, 0, MAX_OUTPUT_SIZE * sizeof(*out));
   cs_builder_init(&b, &conf, buffer);

   cs_move64_to(&b, cs_reg64(&b, SYNC_REG), BOARD_SYNCOBJS_ADDR);
   panvk_frag_diag_plist_snap(&b, cs_reg64(&b, SYNC_REG), SNAP_BOARD_CTX,
                              cs_reg64(&b, SNAP_SLOT_REG),
                              cs_reg64(&b, SNAP_ADDR_REG),
                              cs_reg_tuple(&b, SNAP_DATA_REG, 8),
                              cs_reg32(&b, SNAP_STATE_REG),
                              cs_reg32(&b, SNAP_TMP_REG));

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

/* 运行一遍快照。只登记同步对象数组（标志打开时的整块分配）、平铺器上下文与（table
 * 为真时）分块指针表：读表条件不满足时不登记表，按错的地址去读、或写出这块分配，
 * 求值器都会停下。 */
static bool
run_snap(struct panvk_cs_eval *eval, struct snap_mem *m, bool table,
         const char *name)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   const unsigned count = build_snap_stream(instrs);

   panvk_cs_eval_init(eval);
   for (unsigned i = 0; i < PANVK_CS_EVAL_MAX_REGS; i++)
      eval->regs[i] = POISON_REG + i;

   if (count == 0) {
      printf("FAIL %s: the builder rejected the stream\n", name);
      failures++;
      return false;
   }
   if (!panvk_cs_eval_add_mem(eval, BOARD_SYNCOBJS_ADDR, m->syncobjs,
                              sizeof(m->syncobjs)) ||
       !panvk_cs_eval_add_mem(eval, SNAP_BOARD_CTX, m->ctx, sizeof(m->ctx)) ||
       (table && !panvk_cs_eval_add_mem(eval, SNAP_BOARD_TABLE, m->table,
                                        sizeof(m->table))) ||
       !panvk_cs_eval_run(eval, instrs, count)) {
      printf("FAIL %s: the evaluator stopped: %s\n", name,
             eval->error == NULL ? "(no reason)" : eval->error);
      failures++;
      return false;
   }
   return true;
}

/* 头：magic、槽数与槽大小不变，count 与 next 为期望值，其余字节为 0。 */
static void
check_snap_hdr(struct snap_mem *m, uint32_t want_count, uint32_t want_next,
               const char *name)
{
   const uint8_t *h = snap_hdr(m);

   CHECK(rd32(h + 0x0) == PANVK_FRAG_PLIST_SNAP_MAGIC, "%s: magic 0x%08x",
         name, rd32(h + 0x0));
   CHECK(rd32(h + 0x4) == want_count, "%s: count %u, want %u", name,
         rd32(h + 0x4), want_count);
   CHECK(rd32(h + 0x8) == want_next, "%s: next %u, want %u", name,
         rd32(h + 0x8), want_next);
   CHECK(rd32(h + 0xc) == PANVK_FRAG_PLIST_SNAP_SLOTS &&
            rd32(h + 0x10) == SNAP_SLOT_BYTES,
         "%s: slots %u slot_bytes 0x%x", name, rd32(h + 0xc), rd32(h + 0x10));
   for (unsigned i = 0x14; i < 0x40; i++)
      CHECK(h[i] == 0, "%s: header byte +0x%x is 0x%02x", name, i, h[i]);
}

/* 一个写过的槽：序号、state、平铺器上下文地址与 32 个字；want_table 为真时表一段
 * 等于开发板原文，否则仍是 0。 */
static void
check_snap_slot(const struct snap_mem *m, unsigned slot, uint32_t want_seq,
                uint32_t want_state, bool want_table, const char *name)
{
   const uint8_t *r = snap_slot(m, slot);

   CHECK(rd32(r + 0x0) == want_seq, "%s: slot %u seq %u, want %u", name, slot,
         rd32(r + 0x0), want_seq);
   CHECK(rd32(r + 0x4) == want_state, "%s: slot %u state %u, want %u", name,
         slot, rd32(r + 0x4), want_state);
   CHECK(rd64(r + 0x8) == SNAP_BOARD_CTX,
         "%s: slot %u tiler_ctx 0x%" PRIx64, name, slot, rd64(r + 0x8));
   for (unsigned i = 0x10; i < 0x40; i++)
      CHECK(r[i] == 0, "%s: slot %u reserved byte +0x%x is 0x%02x", name, slot,
            i, r[i]);
   CHECK(memcmp(r + 0x40, m->ctx, sizeof(m->ctx)) == 0,
         "%s: slot %u tiler context copy differs from the context", name, slot);
   for (unsigned i = 0; i < 16; i++) {
      const uint64_t got = rd64(r + 0xc0 + i * 8);
      const uint64_t want = want_table ? snap_board_table[i] : 0;

      CHECK(got == want, "%s: slot %u table word %u is 0x%016" PRIx64
            ", want 0x%016" PRIx64, name, slot, i, got, want);
   }
}

/* 头与 written 掩码里的槽之外：同步对象数组前 0x80 字节、其余槽、平铺器上下文与表
 * 都不变；只有给出的暂存寄存器变了。 */
static void
check_snap_rest(const struct panvk_cs_eval *eval, const struct snap_mem *m,
                const struct snap_mem *ref, uint32_t written, const char *name)
{
   for (unsigned i = 0; i < PANVK_FRAG_PLIST_SNAP_OFFSET; i++)
      CHECK(m->syncobjs[i] == ref->syncobjs[i],
            "%s: syncobjs +0x%x changed from 0x%02x to 0x%02x", name, i,
            ref->syncobjs[i], m->syncobjs[i]);
   for (unsigned s = 0; s < PANVK_FRAG_PLIST_SNAP_SLOTS; s++) {
      if (written & (1u << s))
         continue;
      CHECK(memcmp(snap_slot(m, s), snap_slot(ref, s), SNAP_SLOT_BYTES) == 0,
            "%s: slot %u was written", name, s);
   }
   CHECK(memcmp(m->ctx, ref->ctx, sizeof(m->ctx)) == 0,
         "%s: the tiler context was written", name);
   CHECK(memcmp(m->table, ref->table, sizeof(m->table)) == 0,
         "%s: the bin pointer table was written", name);

   const uint64_t sync =
      eval->regs[SYNC_REG] | ((uint64_t)eval->regs[SYNC_REG + 1] << 32);

   CHECK(sync == BOARD_SYNCOBJS_ADDR, "%s: r%u pair is 0x%" PRIx64, name,
         SYNC_REG, sync);
   for (unsigned i = 0; i < PANVK_CS_EVAL_MAX_REGS; i++) {
      if (i == SYNC_REG || i == SYNC_REG + 1 ||
          (i >= SNAP_ADDR_REG && i <= SNAP_SLOT_REG + 1))
         continue;
      CHECK(eval->regs[i] == POISON_REG + i, "%s: r%u changed to 0x%08x", name,
            i, eval->regs[i]);
   }
}

static void
test_snap_layout(void)
{
   CHECK(PANVK_FRAG_PLIST_SNAP_OFFSET == 0x80, "snap header 0x%x, want 0x80",
         (unsigned)PANVK_FRAG_PLIST_SNAP_OFFSET);
   CHECK(PANVK_FRAG_PLIST_SNAP_SLOT0 == 0xc0, "slot 0 at 0x%x, want 0xc0",
         (unsigned)PANVK_FRAG_PLIST_SNAP_SLOT0);
   CHECK(SNAP_SLOT_BYTES == 0x140, "slot size 0x%x, want 0x140",
         SNAP_SLOT_BYTES);
   CHECK(PANVK_FRAG_PLIST_SNAP_SLOTS == 8, "%u slots, want 8",
         (unsigned)PANVK_FRAG_PLIST_SNAP_SLOTS);
   CHECK(PANVK_FRAG_SYNCOBJS_ALLOC == 0xac0, "allocation 0x%x, want 0xac0",
         (unsigned)PANVK_FRAG_SYNCOBJS_ALLOC);
   CHECK(PANVK_FRAG_PLIST_SNAP_MAGIC == 0x4e534c50u, "magic 0x%08x",
         (unsigned)PANVK_FRAG_PLIST_SNAP_MAGIC);
   /* 开发板实测的地址：头在 0x1fffda080，第 0 槽在 0x1fffda0c0、表一段在
    * 0x1fffda180，第 7 槽止于 0x1fffdaac0 */
   CHECK(BOARD_SYNCOBJS_ADDR + PANVK_FRAG_PLIST_SNAP_SLOT0 +
            offsetof(struct panvk_frag_plist_snap_slot, table) ==
            0x1fffda180ull,
         "slot 0 table copy at 0x%" PRIx64,
         (uint64_t)(BOARD_SYNCOBJS_ADDR + PANVK_FRAG_PLIST_SNAP_SLOT0 +
                    offsetof(struct panvk_frag_plist_snap_slot, table)));
   CHECK(BOARD_SYNCOBJS_ADDR + PANVK_FRAG_SYNCOBJS_ALLOC == 0x1fffdaac0ull,
         "slot 7 ends at 0x%" PRIx64,
         (uint64_t)(BOARD_SYNCOBJS_ADDR + PANVK_FRAG_SYNCOBJS_ALLOC));
}

/* 开发板 P 段的现场：读表。第一遍写第 0 槽（序号 1）；共 10 遍之后环转过一圈，
 * 第 0、1 槽是第 9、10 遍，第 2～7 槽是第 3～8 遍，next 为 2。 */
static void
test_snap_board(void)
{
   struct snap_mem m, ref;
   struct panvk_cs_eval eval;

   snap_mem_init(&m, snap_board_ctx[0]);
   ref = m;
   if (!run_snap(&eval, &m, true, "snap board"))
      return;
   check_snap_hdr(&m, 1, 1, "snap board");
   check_snap_slot(&m, 0, 1, PANVK_FRAG_PLIST_SNAP_READ, true, "snap board");
   check_snap_rest(&eval, &m, &ref, 0x1u, "snap board");

   for (unsigned pass = 2; pass <= 10; pass++) {
      if (!run_snap(&eval, &m, true, "snap board, ring"))
         return;
   }
   check_snap_hdr(&m, 10, 2, "snap board, 10 passes");
   for (unsigned s = 0; s < PANVK_FRAG_PLIST_SNAP_SLOTS; s++)
      check_snap_slot(&m, s, s < 2 ? 9 + s : 1 + s,
                      PANVK_FRAG_PLIST_SNAP_READ, true, "snap board, 10 passes");
   check_snap_rest(&eval, &m, &ref, 0xffu, "snap board, 10 passes");
}

/* Polygon List 低 32 位为 0（只清屏、或分块器还没分表）：不读表，高 32 位是否
 * 带标志都一样。 */
static void
test_snap_no_list(void)
{
   static const uint64_t lists[] = {
      0x0000000000000000ull, /* 全 0 */
      0x0008000000000000ull, /* 只有标志，地址为 0 */
   };

   for (unsigned i = 0; i < ARRAY_SIZE(lists); i++) {
      struct snap_mem m, ref;
      struct panvk_cs_eval eval;
      char name[64];

      snprintf(name, sizeof(name), "snap no list 0x%016" PRIx64, lists[i]);
      snap_mem_init(&m, lists[i]);
      ref = m;
      if (!run_snap(&eval, &m, false, name))
         continue;
      check_snap_hdr(&m, 1, 1, name);
      check_snap_slot(&m, 0, 1, PANVK_FRAG_PLIST_SNAP_NO_LIST, false, name);
      check_snap_rest(&eval, &m, &ref, 0x1u, name);
   }
}

/* 高 32 位不是 0x00080000：标志不同，或地址不低于 4 GiB。都不读表。 */
static void
test_snap_skipped(void)
{
   static const uint64_t lists[] = {
      0x00090000007e4680ull, /* 标志 0x0009 */
      0x00080001007e4680ull, /* 地址 0x1007e4680，高于 4 GiB */
      0x00000000007e4680ull, /* 没有标志 */
   };

   for (unsigned i = 0; i < ARRAY_SIZE(lists); i++) {
      struct snap_mem m, ref;
      struct panvk_cs_eval eval;
      char name[64];

      snprintf(name, sizeof(name), "snap skipped 0x%016" PRIx64, lists[i]);
      snap_mem_init(&m, lists[i]);
      ref = m;
      if (!run_snap(&eval, &m, false, name))
         continue;
      check_snap_hdr(&m, 1, 1, name);
      check_snap_slot(&m, 0, 1, PANVK_FRAG_PLIST_SNAP_SKIPPED, false, name);
      check_snap_rest(&eval, &m, &ref, 0x1u, name);
   }
}

/* 头里的 next 越界（被别的写坏）：大于 7 时写最后一槽，负数时写第 0 槽，都不出
 * 这块分配；next 回到 0。 */
static void
test_snap_bad_next(void)
{
   static const struct {
      uint32_t next;
      unsigned slot;
   } cases[] = {
      { 0x20u, 7 },
      { 0xffffffffu, 0 },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct snap_mem m, ref;
      struct panvk_cs_eval eval;
      char name[64];

      snprintf(name, sizeof(name), "snap next 0x%x", cases[i].next);
      snap_mem_init(&m, snap_board_ctx[0]);
      wr32(snap_hdr(&m) + 0x8, cases[i].next);
      ref = m;
      if (!run_snap(&eval, &m, true, name))
         continue;
      check_snap_hdr(&m, 1, 0, name);
      check_snap_slot(&m, cases[i].slot, 1, PANVK_FRAG_PLIST_SNAP_READ, true,
                      name);
      check_snap_rest(&eval, &m, &ref, 1u << cases[i].slot, name);
   }
}

/* ---- 6. 平铺器上下文复位的三条存储（get_tiler_desc） ------------------------ */

/* panvk_vX_cmd_draw.c 的 get_tiler_desc 每遍开始时用三条 STORE_MULTIPLE 复位平铺器
 * 上下文（上游原文，注释写"Replace words 0:13 and 24:31"）：16 个暂存寄存器里 0、1
 * 号（Polygon List）与 10～15 号是 0，第二、三条的掩码 {0,1,10..15}、偏移 64 与 96。
 * 那个掩码是 0xfc03、8 个字（不是 9 个）：BITFIELD_RANGE(0, 2) 是第 0、1 两位，
 * 加上第 10～15 位。开发板实测的落字方式是"选出的寄存器依次写到从偏移量起的连续字
 * 上"（求值器照此执行，见 panvk_cs_eval.h），于是三条正好填满 128 字节的上下文：
 * 偏移 0 写字 0～15，偏移 64 写字 16～23，偏移 96 写字 24～31，末字止于字节 127，
 * 一个字节都不越出（开发板现场的帧缓冲描述符仍在上下文 + 0x80，下面两个地址就是那次
 * 现场）。若按"掩码位 i 写到偏移量 + 4i"读，最后 6 个字会落到字节 136～159、压到帧缓冲
 * 描述符的字 2～7；开发板实测排除了这种读法。 */
#define RESET_CTX_ADDR  0x1fffc6140ull
#define RESET_ADDR_REG  40u /* IDVS SR TILER_CTX */
#define RESET_DATA_REG  66u /* 暂存 0 号起 16 个 */
#define RESET_FBD_BYTES 64u

static uint32_t
reset_reg_value(unsigned i)
{
   return (i >= 2 && i <= 9) ? 0xa0000000u + i : 0u;
}

static unsigned
build_reset_stream(uint64_t *out, bool sparse_load)
{
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer buffer = {
      .cpu = out,
      .gpu = 0x0,
      .capacity = MAX_OUTPUT_SIZE,
   };

   memset(out, 0, MAX_OUTPUT_SIZE * sizeof(*out));
   cs_builder_init(&b, &conf, buffer);

   const struct cs_index data = cs_reg_tuple(&b, RESET_DATA_REG, 16);
   const struct cs_index addr = cs_reg64(&b, RESET_ADDR_REG);

   cs_move64_to(&b, addr, RESET_CTX_ADDR);
   if (sparse_load) {
      /* 掩码带空位的读：开发板的布局没有实测，求值器应停下 */
      cs_load_to(&b, data, addr, BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6),
                 0);
   } else {
      for (unsigned i = 0; i < 16; i++)
         cs_move32_to(&b, cs_reg32(&b, RESET_DATA_REG + i), reset_reg_value(i));
      cs_store(&b, data, addr, BITFIELD_MASK(16), 0);
      cs_store(&b, data, addr, BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6),
               64);
      cs_store(&b, data, addr, BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6),
               96);
   }
   cs_flush_stores(&b);

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

static void
test_tiler_ctx_reset(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   uint8_t mem[PANVK_FRAG_PLIST_SNAP_CTX_BYTES + RESET_FBD_BYTES];
   struct panvk_cs_eval eval;
   unsigned count = build_reset_stream(instrs, false);

   /* 上一遍留下的上下文（取开发板 P 段现场的 16 个字）与其后的帧缓冲描述符 */
   memset(mem, POISON_BYTE, sizeof(mem));
   for (unsigned i = 0; i < 16; i++)
      wr64(&mem[i * 8], snap_board_ctx[i]);

   panvk_cs_eval_init(&eval);
   if (count == 0 ||
       !panvk_cs_eval_add_mem(&eval, RESET_CTX_ADDR, mem, sizeof(mem)) ||
       !panvk_cs_eval_run(&eval, instrs, count)) {
      printf("FAIL tiler ctx reset: %s\n",
             count == 0 ? "the builder rejected the stream"
                        : (eval.error ? eval.error : "(no reason)"));
      failures++;
      return;
   }
   for (unsigned w = 0; w < 16; w++)
      CHECK(rd32(&mem[w * 4]) == reset_reg_value(w),
            "tiler ctx reset: word %u is 0x%08x, want r%u 0x%08x", w,
            rd32(&mem[w * 4]), RESET_DATA_REG + w, reset_reg_value(w));
   for (unsigned w = 16; w < 32; w++)
      CHECK(rd32(&mem[w * 4]) == 0, "tiler ctx reset: word %u is 0x%08x, want 0",
            w, rd32(&mem[w * 4]));
   for (unsigned i = PANVK_FRAG_PLIST_SNAP_CTX_BYTES; i < sizeof(mem); i++)
      CHECK(mem[i] == POISON_BYTE,
            "tiler ctx reset: byte +0x%x after the context (framebuffer "
            "descriptor word %u) was written: 0x%02x",
            i, (i - PANVK_FRAG_PLIST_SNAP_CTX_BYTES) / 4, mem[i]);

   /* 掩码带空位的读不按猜测的布局执行 */
   count = build_reset_stream(instrs, true);
   panvk_cs_eval_init(&eval);
   CHECK(count != 0 &&
            panvk_cs_eval_add_mem(&eval, RESET_CTX_ADDR, mem, sizeof(mem)) &&
            !panvk_cs_eval_run(&eval, instrs, count) && eval.error &&
            strncmp(eval.error, "sparse LOAD_MULTIPLE", 20) == 0,
         "tiler ctx reset: a sparse LOAD_MULTIPLE mask stops the evaluator "
         "(error: %s)", eval.error ? eval.error : "none");
}

/* ---- 7. 快照的对照空转（frag_start_delay） --------------------------------- */

/* 寄存器与 wait_finish_tiling 相同：源 2 号对（68），目的 14 号对（80），数据 4～11
 * 号（70～77），tmp 13 号（79）。 */
static unsigned
build_delay_stream(uint64_t *out)
{
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer buffer = {
      .cpu = out,
      .gpu = 0x0,
      .capacity = MAX_OUTPUT_SIZE,
   };

   memset(out, 0, MAX_OUTPUT_SIZE * sizeof(*out));
   cs_builder_init(&b, &conf, buffer);

   cs_move64_to(&b, cs_reg64(&b, SYNC_REG), BOARD_SYNCOBJS_ADDR);
   panvk_frag_diag_start_delay(&b, cs_reg64(&b, SYNC_REG),
                               cs_reg64(&b, SNAP_ADDR_REG),
                               cs_reg64(&b, SNAP_SLOT_REG),
                               cs_reg_tuple(&b, SNAP_DATA_REG, 8),
                               cs_reg32(&b, SNAP_TMP_REG));

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

static unsigned
count_opcode(const uint64_t *instrs, unsigned count, unsigned opcode)
{
   unsigned n = 0;

   for (unsigned i = 0; i < count; i++)
      n += (instrs[i] >> 56) == opcode;
   return n;
}

static void
test_start_delay(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   static uint64_t snap_instrs[MAX_OUTPUT_SIZE];
   struct snap_mem m, ref;
   struct panvk_cs_eval eval;
   const unsigned count = build_delay_stream(instrs);
   const unsigned snap_count = build_snap_stream(snap_instrs);
   const unsigned loads =
      count_opcode(instrs, count, MALI_CS_OPCODE_LOAD_MULTIPLE);
   const unsigned snap_loads =
      count_opcode(snap_instrs, snap_count, MALI_CS_OPCODE_LOAD_MULTIPLE);

   /* 读的次数正好是快照一遍（读表的那一支也算上）的两倍 */
   CHECK(snap_loads == 11 && loads == 2 * snap_loads,
         "start delay: %u LOAD_MULTIPLE, the snapshot has %u (want 22 and 11)",
         loads, snap_loads);

   /* 建队列时的头：magic 换成空转的，槽数与槽大小同快照 */
   snap_mem_init(&m, snap_board_ctx[0]);
   wr32(snap_hdr(&m) + 0x0, PANVK_FRAG_START_DELAY_MAGIC);
   ref = m;

   for (unsigned pass = 1; pass <= 2; pass++) {
      panvk_cs_eval_init(&eval);
      for (unsigned i = 0; i < PANVK_CS_EVAL_MAX_REGS; i++)
         eval.regs[i] = POISON_REG + i;
      /* 只登记同步对象数组那块分配：读平铺器上下文或分块指针表时求值器停下 */
      if (count == 0 ||
          !panvk_cs_eval_add_mem(&eval, BOARD_SYNCOBJS_ADDR, m.syncobjs,
                                 sizeof(m.syncobjs)) ||
          !panvk_cs_eval_run(&eval, instrs, count)) {
         printf("FAIL start delay pass %u: %s\n", pass,
                count == 0 ? "the builder rejected the stream"
                           : (eval.error ? eval.error : "(no reason)"));
         failures++;
         return;
      }
      CHECK(rd32(snap_hdr(&m) + 0x0) == PANVK_FRAG_START_DELAY_MAGIC &&
               rd32(snap_hdr(&m) + 0x4) == pass &&
               rd32(snap_hdr(&m) + 0x8) == 0 &&
               rd32(snap_hdr(&m) + 0xc) == PANVK_FRAG_PLIST_SNAP_SLOTS &&
               rd32(snap_hdr(&m) + 0x10) == SNAP_SLOT_BYTES,
            "start delay pass %u: header magic 0x%08x count %u next %u", pass,
            rd32(snap_hdr(&m) + 0x0), rd32(snap_hdr(&m) + 0x4),
            rd32(snap_hdr(&m) + 0x8));
   }
   /* 头的 count 之外：同步对象、frag_diag 一行与各槽都不变（第 1 槽写的是第 0 槽
    * 的 0），平铺器上下文与表没有登记，也就没有读写 */
   check_snap_rest(&eval, &m, &ref, 0u, "start delay");
   for (unsigned i = 0x14; i < 0x40; i++)
      CHECK(snap_hdr(&m)[i] == 0, "start delay: header byte +0x%x is 0x%02x", i,
            snap_hdr(&m)[i]);
}

int
main(void)
{
   test_layout();
   fflush(stdout);
   test_board();
   fflush(stdout);
   test_clear_only();
   fflush(stdout);
   test_snap_layout();
   fflush(stdout);
   test_snap_board();
   fflush(stdout);
   test_snap_no_list();
   fflush(stdout);
   test_snap_skipped();
   fflush(stdout);
   test_snap_bad_next();
   fflush(stdout);
   test_tiler_ctx_reset();
   fflush(stdout);
   test_start_delay();
   fflush(stdout);

   if (failures) {
      printf("%d failure(s)\n", failures);
      return 1;
   }
   printf("panvk_frag_diag: all checks passed\n");
   return 0;
}
