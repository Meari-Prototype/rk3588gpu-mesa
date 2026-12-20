/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-TESS

/*
 * rk3588gpu-win：细分器输出快照（RK_VK_TESS_DIAG=2）的布局与解读。只依赖标准头，主机
 * 单测直接包含本文件。
 *
 * 每笔走细分链的绘制（直接细分绘制，以及细分接几何着色器的绘制）在细分器
 * WITH_COUNTS 段执行完、rast 开始之前，由命令流把下列内容原样拷进命令缓冲内存里的
 * 一块快照：poly heap 描述符、前缀和写的输出绘制参数、每补丁的索引数（已是包含式
 * 前缀和）与坐标分配表、poly_tess_params、heap 起点的一段（索引缓冲与域点都从这里
 * 分）。命令缓冲重置或销毁时，驱动按本文件的函数解读快照并写日志。
 *
 * 用途：把"细分器写出的索引与域点不对"与"细分器写对了、域着色器或 rast 取错了"
 * 分开。快照在 rast 之前拷，所以 rast 页错误、设备丢失的那一次绘制也留得下。
 */

#ifndef PANVK_TESS_DUMP_H
#define PANVK_TESS_DUMP_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* 计数与坐标分配表各留几个字的位置 */
#define PANVK_TESS_DUMP_PATCHES 16

/* poly_tess_params 的字数（src/poly/tessellator.h 的 static_assert；末尾的
 * flip_v 是保留字，降低后的域着色器不再读它，细分器内核也不读，预编译产物不变） */
#define PANVK_TESS_DUMP_PARAMS_WORDS 35

/* heap 起点拷几个字。2 KiB 放得下四边形域级别 6 的 216 个索引与 49 个域点 */
#define PANVK_TESS_DUMP_HEAP_WORDS 512

/* 一个命令缓冲最多留几份快照，超出的绘制不拷 */
#define PANVK_TESS_DUMP_MAX_RECS 4

/* 与 src/poly/geometry.h 的 POLY_TES_PATCH_ID_STRIDE 相同：细分器写的索引 =
 * 补丁号 × 8192 + 补丁内的域点号 */
#define PANVK_TESS_PATCH_ID_STRIDE 8192u

/* 录制时预填的值。命令流没有拷到的字保持这个值，解读时能看出来 */
#define PANVK_TESS_DUMP_UNWRITTEN 0xdeadbeefu

/* 快照里各段的起始字号 */
enum panvk_tess_dump_word {
   /* 4 个字：heap 基址低 32 位、高 32 位、bottom（已用字节）、size */
   PANVK_TESS_DUMP_HEAP_DESC = 0,
   /* 5 个字：索引数、实例数、首个索引、顶点偏移、首个实例 */
   PANVK_TESS_DUMP_OUT_DRAW = 4,
   /* 最多 PANVK_TESS_DUMP_PATCHES 个字：每个补丁的索引数，已是包含式前缀和 */
   PANVK_TESS_DUMP_COUNTS = 12,
   /* 最多 PANVK_TESS_DUMP_PATCHES 个字：坐标分配表，从表头起拷到这段命令缓冲
    * 内存的末尾（输出绘制参数之后）为止。补丁数少时，表后面的计数与输出绘制
    * 参数也拷进来：坏索引的补丁号越过分配表时，域着色器读的就是这些字 */
   PANVK_TESS_DUMP_COORD_ALLOCS = PANVK_TESS_DUMP_COUNTS +
                                  PANVK_TESS_DUMP_PATCHES,
   /* PANVK_TESS_DUMP_PARAMS_WORDS 个字：这次绘制的 poly_tess_params */
   PANVK_TESS_DUMP_PARAMS = PANVK_TESS_DUMP_COORD_ALLOCS +
                            PANVK_TESS_DUMP_PATCHES,
   /* PANVK_TESS_DUMP_HEAP_WORDS 个字：heap 起点的原样内容 */
   PANVK_TESS_DUMP_HEAP = PANVK_TESS_DUMP_PARAMS + PANVK_TESS_DUMP_PARAMS_WORDS,
   PANVK_TESS_DUMP_WORDS = PANVK_TESS_DUMP_HEAP + PANVK_TESS_DUMP_HEAP_WORDS,
};

/* 快照要拷的六段来源：这次绘制细分链的地址与补丁总数。地址为 0 表示这次绘制没有
 * 这一段——细分接几何着色器时几何链要整份从细分链的参数上传带过来，只带一部分
 * 就会留下 0，命令流按 0 去拷会让 GPU 在地址 0 缺页。 */
struct panvk_tess_dump_sources {
   uint64_t heap_desc;
   uint64_t out_draws;
   uint64_t counts;
   uint64_t coord_allocs;
   uint64_t params;
   uint64_t heap_base;

   /* 补丁总数（已乘实例数）与 heap 起点要拷的字数 */
   uint32_t nr_patches;
};

/* 一段拷贝：从 src 拷 words 个字到快照的第 dst_word 个字。 */
struct panvk_tess_dump_copy {
   uint64_t src;
   uint32_t dst_word;
   uint32_t words;
};

/* 拷贝的段，次序就是命令流发的次序 */
enum panvk_tess_dump_copy_kind {
   PANVK_TESS_DUMP_COPY_HEAP_DESC = 0,
   PANVK_TESS_DUMP_COPY_OUT_DRAW,
   PANVK_TESS_DUMP_COPY_COUNTS,
   PANVK_TESS_DUMP_COPY_COORD_ALLOCS,
   PANVK_TESS_DUMP_COPY_PARAMS,
   PANVK_TESS_DUMP_COPY_HEAP,
   PANVK_TESS_DUMP_COPY_KIND_COUNT,
};

/* 按来源算出这段命令流要发的六段拷贝（copies 按段序号填满），返回是否齐全。
 * 有一段来源地址为 0 时返回 false，*missing 指向那一段的英文名字，一段拷贝都
 * 不发：快照不完整也解读不了，按 0 去拷只会页错误。*missing 为 NULL 表示齐全。
 */
static inline bool
panvk_tess_dump_copy_plan(const struct panvk_tess_dump_sources *s,
                          struct panvk_tess_dump_copy *copies,
                          const char **missing)
{
   if (!s->heap_desc) {
      *missing = "poly heap descriptor";
      return false;
   }

   if (!s->out_draws) {
      *missing = "output draw parameters";
      return false;
   }

   if (!s->counts) {
      *missing = "patch counts";
      return false;
   }

   if (!s->coord_allocs) {
      *missing = "coordinate allocations";
      return false;
   }

   if (!s->params) {
      *missing = "poly_tess_params";
      return false;
   }

   if (!s->heap_base) {
      *missing = "poly heap start";
      return false;
   }

   /* 分配表从表头拷到这段命令缓冲内存的末尾（输出绘制参数之后）：补丁数少时多
    * 拷的是紧跟其后的计数与输出绘制参数，正是坏索引会让域着色器读到的字；再往后
    * 是另一次分配，不越界去读。分配表不在输出绘制参数之前时（不该出现）不拷。 */
   uint32_t coord_words = 0;

   if (s->out_draws > s->coord_allocs) {
      const uint64_t words = (s->out_draws + 5 * sizeof(uint32_t) -
                              s->coord_allocs) / sizeof(uint32_t);

      coord_words = (uint32_t)(words < PANVK_TESS_DUMP_PATCHES
                                  ? words
                                  : PANVK_TESS_DUMP_PATCHES);
   }

   const uint32_t count_words = s->nr_patches < PANVK_TESS_DUMP_PATCHES
                                   ? s->nr_patches
                                   : PANVK_TESS_DUMP_PATCHES;

   copies[PANVK_TESS_DUMP_COPY_HEAP_DESC] = (struct panvk_tess_dump_copy){
      .src = s->heap_desc,
      .dst_word = PANVK_TESS_DUMP_HEAP_DESC,
      .words = 4,
   };
   copies[PANVK_TESS_DUMP_COPY_OUT_DRAW] = (struct panvk_tess_dump_copy){
      .src = s->out_draws,
      .dst_word = PANVK_TESS_DUMP_OUT_DRAW,
      .words = 5,
   };
   copies[PANVK_TESS_DUMP_COPY_COUNTS] = (struct panvk_tess_dump_copy){
      .src = s->counts,
      .dst_word = PANVK_TESS_DUMP_COUNTS,
      .words = count_words,
   };
   copies[PANVK_TESS_DUMP_COPY_COORD_ALLOCS] = (struct panvk_tess_dump_copy){
      .src = s->coord_allocs,
      .dst_word = PANVK_TESS_DUMP_COORD_ALLOCS,
      .words = coord_words,
   };
   copies[PANVK_TESS_DUMP_COPY_PARAMS] = (struct panvk_tess_dump_copy){
      .src = s->params,
      .dst_word = PANVK_TESS_DUMP_PARAMS,
      .words = PANVK_TESS_DUMP_PARAMS_WORDS,
   };
   copies[PANVK_TESS_DUMP_COPY_HEAP] = (struct panvk_tess_dump_copy){
      .src = s->heap_base,
      .dst_word = PANVK_TESS_DUMP_HEAP,
      .words = PANVK_TESS_DUMP_HEAP_WORDS,
   };

   *missing = NULL;

   return true;
}

/* 一份快照在命令缓冲里的记录。cpu 指向命令缓冲内存里的快照，重置或销毁前有效；
 * coord_allocs 与 params 是 GPU 地址，coord_words 是分配表那一段实际拷了几个字 */
struct panvk_tess_dump_rec {
   const uint32_t *cpu;
   uint64_t coord_allocs;
   uint64_t params;
   uint32_t coord_words;
   uint32_t seq;
   uint32_t nr_patches;
   uint32_t domain;
};

/* 域着色器读一个域点坐标的地址：heap 基址 + (坐标分配表的值 + 补丁内域点号) × 8。
 * 下标在 32 位里相加（与 src/poly/cl/tessellation.cl 的 poly_load_tess_coord 相同），
 * 再扩成 64 位乘 8。排障时用它把页错误地址倒推回分配表的值。 */
static inline uint64_t
panvk_tess_coord_addr(uint64_t heap_base, uint32_t coord_alloc, uint32_t vertex)
{
   return heap_base + (uint64_t)(uint32_t)(coord_alloc + vertex) * 8u;
}

/* 域着色器为补丁号 patch 读坐标分配表时读到的值：地址是表头 + patch × 4，落在
 * 快照的分配表段或 poly_tess_params 段里时返回 true */
static inline bool
panvk_tess_dump_coord_alloc(const struct panvk_tess_dump_rec *rec,
                            uint32_t patch, uint32_t *value)
{
   const uint64_t addr = rec->coord_allocs + (uint64_t)patch * 4;

   if (patch < rec->coord_words && patch < PANVK_TESS_DUMP_PATCHES) {
      *value = rec->cpu[PANVK_TESS_DUMP_COORD_ALLOCS + patch];
      return true;
   }

   if (addr >= rec->params &&
       addr < rec->params + PANVK_TESS_DUMP_PARAMS_WORDS * 4u) {
      *value = rec->cpu[PANVK_TESS_DUMP_PARAMS + (addr - rec->params) / 4];
      return true;
   }

   return false;
}

/* 一个索引的解读结果 */
struct panvk_tess_dump_vertex {
   /* 索引缓冲里的原值 */
   uint32_t index;
   /* index / PANVK_TESS_PATCH_ID_STRIDE 与 index % PANVK_TESS_PATCH_ID_STRIDE */
   uint32_t patch;
   uint32_t vertex;
   /* 这个补丁号的分配表值在快照里时为 true，coord_el 才有意义 */
   bool has_alloc;
   /* 坐标分配表的值 + 补丁内域点号（32 位） */
   uint32_t coord_el;
   /* 域点落在快照的 heap 段里时为 true，u、v 才有意义 */
   bool has_point;
   /* 16.16 定点的域坐标 */
   uint32_t u;
   uint32_t v;
};

/* 解读从首个索引算起的第 i 个索引。索引本身不在快照的 heap 段里时返回 false。
 * 坐标缓冲的基址就是 heap 基址（驱动把 patch_coord_buffer 设成堆起点），所以第
 * coord_el 个域点在 heap 段的第 coord_el × 2 个字。 */
static inline bool
panvk_tess_dump_vertex(const struct panvk_tess_dump_rec *rec, uint32_t i,
                       struct panvk_tess_dump_vertex *out)
{
   const uint32_t *snap = rec->cpu;
   const uint32_t *heap = snap + PANVK_TESS_DUMP_HEAP;
   uint64_t word = (uint64_t)snap[PANVK_TESS_DUMP_OUT_DRAW + 2] + i;

   memset(out, 0, sizeof(*out));

   if (word >= PANVK_TESS_DUMP_HEAP_WORDS)
      return false;

   out->index = heap[word];
   out->patch = out->index / PANVK_TESS_PATCH_ID_STRIDE;
   out->vertex = out->index % PANVK_TESS_PATCH_ID_STRIDE;

   uint32_t alloc;
   if (!panvk_tess_dump_coord_alloc(rec, out->patch, &alloc))
      return true;

   out->has_alloc = true;
   out->coord_el = alloc + out->vertex;

   uint64_t point = (uint64_t)out->coord_el * 2;
   if (point + 1 < PANVK_TESS_DUMP_HEAP_WORDS) {
      out->has_point = true;
      out->u = heap[point];
      out->v = heap[point + 1];
   }

   return true;
}

/* 快照 [first, first + count) 里还留着预填值的字数。拷贝没有执行（命令流没执行到
 * 这里）时，heap 描述符与输出绘制参数这 9 个字全是预填值 */
static inline uint32_t
panvk_tess_dump_unwritten(const uint32_t *snap, uint32_t first, uint32_t count)
{
   uint32_t n = 0;

   for (uint32_t i = 0; i < count; i++) {
      if (snap[first + i] == PANVK_TESS_DUMP_UNWRITTEN)
         n++;
   }

   return n;
}

#endif
