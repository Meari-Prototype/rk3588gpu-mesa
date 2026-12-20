/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 增量渲染备用帧缓冲描述符的指针（pan_ir_fbd.h）的 x64 主机单测。
 *
 * 填法与 csf_emit_fbds 共用一份。改前的写法把每层的标记或进局部变量，存进
 * OOM 上下文 fbds[] 的只有基址；开发板上 D3D11 Superposition 的 tiler 堆长到
 * 64 块（128 MiB）、内核回复 0 之后，OOM 异常处理程序按这个不带标记的指针
 * 交片元任务，片元任务的分块写回单元写 VA 0（页错误状态 0x24d003c3：写、
 * 来源 0x24d0 = 着色核 18 的 tb1）。这里逐项断言存回的值带标记、每层都带。
 *
 * 标记按 genxml 的 Framebuffer pointer：位 0 类型（恒为 1），位 1 ZS/CRC 扩展
 * 是否存在，位 2～5 渲染目标数减一。描述符字节数按 v10：帧缓冲 128、ZS/CRC
 * 扩展 64、每个渲染目标 64。
 * 文档：D11-OPT-VPRT
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_ir_fbd.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 帧缓冲指针标记：类型 1、是否有 ZS/CRC 扩展、渲染目标数 */
#define TAG(zs, rts) (1u | ((zs) ? 2u : 0u) | ((unsigned)((rts) - 1) << 2))

/* 一份描述符的字节数（v10）：帧缓冲 + ZS/CRC 扩展 + 渲染目标数组 */
#define FBD_SIZE(rts) (128u + 64u + 64u * (unsigned)(rts))

/* 开发板实测：D3D11 Superposition 的命令流在 0x408a0000 一带（内核日志
 * "stream 408a0000+32760"），批内存池的描述符在同一区间、按 64 字节对齐 */
#define BOARD_POOL_VA 0x408a1c40ull

struct fake_emit {
   uint64_t tag;
   unsigned calls;
   unsigned layers[8];
   uint8_t *cpu[8];
};

static uint64_t
fake_emit_layer(void *data, unsigned layer, void *cpu)
{
   struct fake_emit *e = data;

   if (e->calls < 8) {
      e->layers[e->calls] = layer;
      e->cpu[e->calls] = cpu;
   }
   e->calls++;
   memset(cpu, 0xA0 + layer, 4);
   return e->tag;
}

/* 开发板那一类批：1 个渲染目标加深度（Superposition 的深度缓冲是 z32_float
 * 1920×1080，app-out 读回失败行），1 层 */
static void
test_single_layer_board(void)
{
   static uint8_t mem[FBD_SIZE(1)];
   struct fake_emit e = {.tag = TAG(1, 1)};

   uint64_t stored = pan_ir_fbd_emit_layers(mem, BOARD_POOL_VA, 1, FBD_SIZE(1),
                                            fake_emit_layer, &e);

   CHECK(e.calls == 1 && e.layers[0] == 0 && e.cpu[0] == mem);
   CHECK(stored == (BOARD_POOL_VA | 0x3));
   CHECK((stored & PAN_IR_FBD_TAG_MASK) == TAG(1, 1));
   CHECK(pan_ir_fbd_layer(stored, 0, FBD_SIZE(1)) == stored);
}

/* 分层渲染：3 层、8 个渲染目标加深度，每份 704 字节；每层的指针都带标记，
 * 描述符写在基址 + 层号 × 704 */
static void
test_layers_keep_tag(void)
{
   static uint8_t mem[3 * FBD_SIZE(8)];
   struct fake_emit e = {.tag = TAG(1, 8)};
   const size_t size = FBD_SIZE(8);

   CHECK(size == 704 && size % 64 == 0);

   uint64_t stored =
      pan_ir_fbd_emit_layers(mem, BOARD_POOL_VA, 3, size, fake_emit_layer, &e);

   CHECK(e.calls == 3);
   for (unsigned l = 0; l < 3; l++) {
      uint64_t p = pan_ir_fbd_layer(stored, l, size);

      CHECK(e.layers[l] == l && e.cpu[l] == mem + l * size);
      CHECK(mem[l * size] == 0xA0 + l);
      CHECK((p & PAN_IR_FBD_TAG_MASK) == 0x1F);
      CHECK((p & ~(uint64_t)PAN_IR_FBD_TAG_MASK) == BOARD_POOL_VA + l * size);
   }
}

/* 没有 ZS/CRC 扩展、4 个渲染目标：标记只有类型位与渲染目标数 */
static void
test_no_zs(void)
{
   static uint8_t mem[FBD_SIZE(4)];
   struct fake_emit e = {.tag = TAG(0, 4)};

   uint64_t stored = pan_ir_fbd_emit_layers(mem, BOARD_POOL_VA, 1, FBD_SIZE(4),
                                            fake_emit_layer, &e);

   CHECK(stored == (BOARD_POOL_VA | 0xD));
}

/* 同一批再填一次（基址已带上次的标记）：去掉旧标记再带新标记，不叠加 */
static void
test_refill_replaces_tag(void)
{
   static uint8_t mem[FBD_SIZE(1)];
   struct fake_emit e = {.tag = TAG(0, 1)};

   uint64_t stored = pan_ir_fbd_emit_layers(mem, BOARD_POOL_VA | 0x3, 1,
                                            FBD_SIZE(1), fake_emit_layer, &e);

   CHECK(stored == (BOARD_POOL_VA | 0x1));
}


/* 测试表填法：层数 1、9、16、256，RT 数 1 和 8，基址 0x408a1c40 一带，标记保留 */
static void
test_fill_table(void)
{
   static const unsigned layers[] = {1, 9, 16, 256};
   static const unsigned rts[] = {1, 8};
   static uint64_t table[256];

   for (unsigned i = 0; i < sizeof(layers) / sizeof(layers[0]); i++) {
      unsigned layer_count = layers[i];
      for (unsigned j = 0; j < sizeof(rts) / sizeof(rts[0]); j++) {
         unsigned rt_count = rts[j];
         size_t fbd_size = FBD_SIZE(rt_count);
         uint64_t tagged_base = BOARD_POOL_VA | TAG(1, rt_count);

         memset(table, 0x5a, sizeof(table));
         pan_ir_fbd_fill_table(table, tagged_base, layer_count, fbd_size);

         for (unsigned l = 0; l < layer_count; l++) {
            uint64_t want = pan_ir_fbd_layer(tagged_base, l, fbd_size);
            CHECK(table[l] == want);
            CHECK((table[l] & PAN_IR_FBD_TAG_MASK) == TAG(1, rt_count));
            CHECK((table[l] & ~(uint64_t)PAN_IR_FBD_TAG_MASK) ==
                  BOARD_POOL_VA + (uint64_t)l * fbd_size);
         }
      }
   }
}

/* 正常 FBD 生成后，备用 FBD 必须从批开始的状态生成，不能继承正常 FBD 假设
 * 已经执行后的 CRC 状态。最终状态取两条路径的交集。 */
static void
test_crc_shadow(void)
{
   bool a = false, b = true, c = false;
   bool *valid[3] = { &a, &b, NULL };
   bool initial[3], normal[3], alt[3];

   pan_ir_crc_snapshot(valid, 3, initial);
   CHECK(initial[0] == false && initial[1] == true && initial[2] == false);

   a = true;    /* 正常描述符假设整帧清除后 CRC 有效 */
   b = false;
   pan_ir_crc_snapshot(valid, 3, normal);
   CHECK(normal[0] == true && normal[1] == false);

   pan_ir_crc_restore(initial, valid, 3);
   CHECK(a == false && b == true);
   CHECK(c == false);

   a = true;    /* 备用描述符的 LAST 也假设 CRC 有效 */
   pan_ir_crc_snapshot(valid, 3, alt);
   pan_ir_crc_merge_conservative(normal, alt, valid, 3);
   CHECK(a == true);
   CHECK(b == false);
   CHECK(c == false);

   /* 任一路径无效时保守地置无效，下一次最多多写一遍。 */
   a = true;
   b = true;
   normal[0] = false;
   normal[1] = true;
   alt[0] = true;
   alt[1] = false;
   pan_ir_crc_merge_conservative(normal, alt, valid, 3);
   CHECK(a == false && b == false);
}

/* 待读的增量渲染报告队列：提交路径不等 GPU，记录到点之后才取出。 */
static struct pan_ir_oom_report
report(uint64_t point, uint64_t seqnum)
{
   return (struct pan_ir_oom_report){
      .point = point,
      .seqnum = seqnum,
      .oom_ctx = (const void *)(uintptr_t)(0x1000 + point),
      .owner = (void *)(uintptr_t)(0x2000 + point),
   };
}

static void
test_oom_report_order(void)
{
   static struct pan_ir_oom_report_queue q;
   struct pan_ir_oom_report out = {0}, evicted = {0};

   memset(&q, 0, sizeof(q));
   CHECK(!pan_ir_oom_report_pop(&q, &out));
   CHECK(!pan_ir_oom_report_pop_completed(&q, UINT64_MAX, &out));

   /* 三批依次提交，完成点 5、6、7；批序号取开发板实测日志里出现过的数量级
    *（batch #797501）。 */
   for (unsigned i = 0; i < 3; i++) {
      const struct pan_ir_oom_report rec = report(5 + i, 797501 + i);

      CHECK(!pan_ir_oom_report_push(&q, &rec, &evicted));
   }
   CHECK(q.count == 3 && evicted.owner == NULL);

   /* 栅栏还在 4：最旧一批没执行完，一条都不取。 */
   CHECK(!pan_ir_oom_report_pop_completed(&q, 4, &out));
   CHECK(q.count == 3);

   /* 栅栏到 6：取出 5、6 两条，顺序与提交相同；7 留下。 */
   CHECK(pan_ir_oom_report_pop_completed(&q, 6, &out));
   CHECK(out.point == 5 && out.seqnum == 797501);
   CHECK(out.oom_ctx == (const void *)(uintptr_t)0x1005);
   CHECK(out.owner == (void *)(uintptr_t)0x2005);
   CHECK(pan_ir_oom_report_pop_completed(&q, 6, &out));
   CHECK(out.point == 6 && out.seqnum == 797502);
   CHECK(!pan_ir_oom_report_pop_completed(&q, 6, &out));
   CHECK(q.count == 1);

   /* 清空时不看完成点。 */
   CHECK(pan_ir_oom_report_pop(&q, &out));
   CHECK(out.point == 7);
   CHECK(!pan_ir_oom_report_pop(&q, &out));
   CHECK(q.count == 0);
}

static void
test_oom_report_full(void)
{
   static struct pan_ir_oom_report_queue q;
   struct pan_ir_oom_report out = {0}, evicted = {0};

   memset(&q, 0, sizeof(q));

   /* 先进出几条，让下标绕过数组末尾。 */
   for (unsigned i = 0; i < 10; i++) {
      const struct pan_ir_oom_report rec = report(1 + i, i);

      CHECK(!pan_ir_oom_report_push(&q, &rec, &evicted));
      CHECK(pan_ir_oom_report_pop_completed(&q, 1 + i, &out));
      CHECK(out.point == 1 + i);
   }
   CHECK(q.count == 0 && q.head == 10);

   /* GPU 不前进：填满之前一条都不挤出。 */
   for (unsigned i = 0; i < PAN_IR_OOM_REPORT_SLOTS; i++) {
      const struct pan_ir_oom_report rec = report(100 + i, i);

      CHECK(!pan_ir_oom_report_push(&q, &rec, &evicted));
   }
   CHECK(q.count == PAN_IR_OOM_REPORT_SLOTS && evicted.owner == NULL);

   /* 满了之后每记一条挤出最旧的一条，交给调用方放引用；条数不变。 */
   for (unsigned i = 0; i < 3; i++) {
      const struct pan_ir_oom_report rec =
         report(100 + PAN_IR_OOM_REPORT_SLOTS + i, 0);

      CHECK(pan_ir_oom_report_push(&q, &rec, &evicted));
      CHECK(evicted.point == 100 + i);
      CHECK(evicted.owner == (void *)(uintptr_t)(0x2000 + 100 + i));
      CHECK(q.count == PAN_IR_OOM_REPORT_SLOTS);
   }

   /* 余下的仍按提交顺序取出，一条不多一条不少。 */
   for (unsigned i = 0; i < PAN_IR_OOM_REPORT_SLOTS; i++) {
      CHECK(pan_ir_oom_report_pop_completed(&q, UINT64_MAX, &out));
      CHECK(out.point == 103 + i);
   }
   CHECK(!pan_ir_oom_report_pop(&q, &out));
}

int
main(void)
{
   test_oom_report_order();
   test_oom_report_full();
   test_single_layer_board();
   test_layers_keep_tag();
   test_no_zs();
   test_refill_replaces_tag();
   test_fill_table();
   test_crc_shadow();

   if (g_failures) {
      fprintf(stderr, "pan_ir_fbd_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("pan_ir_fbd_test: all checks passed\n");
   return 0;
}
