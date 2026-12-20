/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 片元一侧的诊断记录（kmod 的 PAN_WDDM_COHERENCY_DIAG=frag_sync_log，见
 * pan_wddm_kmod.h）。
 *
 * 用途：判断片元作业是否在本遍分块完成之前就开始了。标志打开时，顶点与分块流
 * 每进入一遍结束分块（panvk_vX_cmd_draw.c 的 flush_tiling）先把 vt_passes 加一；
 * 片元流每等完一遍分块（wait_finish_tiling）记下等待门限、此刻读到的顶点与分块
 * 同步对象序号，把 frag_passes 加一，这一遍有分块时另把 frag_tiled_passes 加一。
 * 只写这一行，不改任何等待与信号；标志关时不生成这几条存取。
 *
 * 判读：片元流第 k 次通过有分块的等待，等的应是顶点与分块流第 k 遍的信号；那一遍
 * 的信号在 vt_passes 加到 k 之后才发出，所以门限正确时 frag_tiled_passes 不会大于
 * vt_passes。只清屏的渲染通道不结束分块，只加 frag_passes，不加另外两个，因此
 * 比较 frag_tiled_passes 与 vt_passes 不用扣除这类通道。
 *
 * 位置：队列的用户态同步对象数组之后的一行，即 syncobjs + PANVK_FRAG_DIAG_OFFSET。
 * 三条子队列的上下文第一个字都是同一个 syncobjs 地址，所以两条流写同一行；KMD 的
 * 命令流转储（driver/submit.c 的 pfdump）不论转储的是哪一条子队列，都从它的上下文
 * 第一个字找到这一行。不放进子队列上下文：每条子队列各有一份上下文，CS 致命错误
 * 的转储只含报错的那一条子队列，片元作业出错时报错的可以是计算子队列，这时读不到
 * 片元与顶点分块子队列的上下文。
 *
 * 这一行由 panvk_vX_gpu_queue.c 的 init_queue 在建队列时清零，在同步对象数组那块
 * 分配之内（三个同步对象只用前 48 字节；分配大小见 PANVK_FRAG_SYNCOBJS_ALLOC，
 * 其后还有片元作业开始时的快照环 panvk_frag_plist_snap_*），不另行分配。
 *
 * 布局一段不依赖架构，各架构共用的文件（panvk_physical_device.c 的日志）也可以
 * 包含；写这一行的两个函数只依赖命令流构造器，只在定义了 PAN_ARCH 时提供。单测
 * 自己建构造器调这两个函数（tests/panvk_frag_diag_test.c）。
 */
// 文档：VK-CMD-GFX

#ifndef PANVK_FRAG_DIAG_H
#define PANVK_FRAG_DIAG_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 一行 64 字节。字段次序与 KMD 转储的读法（driver/pfscene.h 的
 * RkgPfsFragDiagDecode）一致。
 *   vt_passes         顶点与分块流进入结束分块的遍数，在这一遍的结束分块与
 *                     同步对象自增发出之前加一；
 *   frag_passes       片元流通过等待的遍数，含只清屏的渲染通道；
 *   vt_sync_point     片元流最近一次等分块完成的门限：顶点与分块流的进度号加上
 *                     这一遍的相对号（同步对象序号要大于它，等待才通过）；
 *   vt_seqno          最近一次等完之后读到的顶点与分块同步对象序号；
 *   frag_tiled_passes 片元流通过等待的遍数，只数有分块的渲染通道。 */
struct panvk_frag_diag {
   uint32_t vt_passes;
   uint32_t frag_passes;
   uint64_t vt_sync_point;
   uint64_t vt_seqno;
   uint32_t frag_tiled_passes;
   uint32_t pad;
   uint64_t reserved[4];
};

/* 从同步对象数组起点算的字节偏移。三个同步对象各 16 字节（0x00～0x2f），这一行
 * 单独占一个 64 字节的缓存行，不与同步对象共行。driver/pfscene.h 的
 * RKG_PFS_SYNC_FRAG_DIAG 写同一个值，两边改了要一起改。 */
#define PANVK_FRAG_DIAG_OFFSET 0x40

static_assert(sizeof(struct panvk_frag_diag) == 64,
              "frag_diag must fill exactly one 64-byte line");
static_assert(offsetof(struct panvk_frag_diag, vt_passes) == 0x0,
              "vt_passes must stay at +0x0 (driver/pfscene.h reads it there)");
static_assert(offsetof(struct panvk_frag_diag, frag_passes) == 0x4,
              "frag_passes must stay at +0x4 (driver/pfscene.h reads it there)");
static_assert(offsetof(struct panvk_frag_diag, vt_sync_point) == 0x8,
              "vt_sync_point must stay at +0x8 (driver/pfscene.h reads it there)");
static_assert(offsetof(struct panvk_frag_diag, vt_seqno) == 0x10,
              "vt_seqno must stay at +0x10 (driver/pfscene.h reads it there)");
static_assert(offsetof(struct panvk_frag_diag, frag_tiled_passes) == 0x18,
              "frag_tiled_passes must stay at +0x18 (driver/pfscene.h reads it "
              "there)");
static_assert(PANVK_FRAG_DIAG_OFFSET % 64 == 0,
              "frag_diag must start on its own 64-byte line");

/*
 * 片元作业开始时的平铺器上下文与分块指针表（kmod 的
 * PAN_WDDM_COHERENCY_DIAG=frag_plist_snap）。
 *
 * 用途：plr 读多边形列表的页错误现场里，分块指针表开头（polygon_list 处）与它附近
 * 是别的渲染遍留下的 16 字节记录（30.0.1207.1212 包：P 段出错地址就是 +0 的那个
 * 字按掩码取出的值）。出错时的内存分不开"片元作业开始时表就已是这样（分块器没有
 * 写到）"与"开始之后才被改写"。片元流在等完分块、发出片元作业之前把这一遍的平铺器
 * 上下文（32 个字）与分块指针表开头 128 字节抄进一个槽，KMD 的 pfdump 把它与出错
 * 时的内存逐字对照。
 *
 * 为什么是环：片元流发出片元作业之后不等它做完就往下走，只在换迭代槽时同步等下一
 * 个槽（PANVK_SB_ITER_COUNT 个，共 5 个），所以片元流写某一遍的快照时，前面最多
 * 还有约 5 遍的片元作业在运行。出错的那一遍的快照要留到出错时，槽数取 8，按写入次序
 * 轮换；KMD 按出错的平铺器上下文地址与序号挑槽。
 *
 * 读表的条件：Polygon List 的低 32 位不为 0，且高 32 位正好是 0x00080000（标志
 * 0x0008、地址低于 4 GiB；开发板实测各次现场的高 16 位都是 0008，分块堆的块在 KMD
 * 的内核对象预留区 [0x200000, 0x10200000) 里）。命令流（v10）没有与运算，读不了
 * 带标志的 64 位地址；不满足时不读表，只记下原因（state），不会按错的地址去读。
 *
 * 位置：同步对象数组同一块分配里 frag_diag 之后：syncobjs + 0x80 是头（一行），
 * syncobjs + 0xc0 起是 8 个槽，每槽 0x140 字节。分配由 panvk_vX_gpu_queue.c 的
 * init_queue 按 PANVK_FRAG_SYNCOBJS_ALLOC 给出；标志打开时 init_queue 把头与各槽
 * 清零并写 magic、槽数与槽大小，KMD 只认这三项都对得上的记录（标志关时分配只有
 * 192 字节，这一段是别的分配）。
 */
#define PANVK_FRAG_PLIST_SNAP_OFFSET 0x80 /* 头，从数组起点算 */
#define PANVK_FRAG_PLIST_SNAP_MAGIC  0x4e534c50u /* "PLSN" */
/* Polygon List 高 32 位的期望值：位 63:48 是标志 0x0008，位 47:32 是 0。 */
#define PANVK_FRAG_PLIST_SNAP_PLIST_HI    0x00080000u
#define PANVK_FRAG_PLIST_SNAP_CTX_BYTES   128u
#define PANVK_FRAG_PLIST_SNAP_TABLE_BYTES 128u
#define PANVK_FRAG_PLIST_SNAP_SLOTS       8u
#define PANVK_FRAG_PLIST_SNAP_SLOT0       0xc0 /* 第 0 槽，从数组起点算 */

/* 槽的 state 取值 */
#define PANVK_FRAG_PLIST_SNAP_NO_LIST  0u /* Polygon List 低 32 位为 0，没有读表 */
#define PANVK_FRAG_PLIST_SNAP_READ     1u /* 读了表头 128 字节 */
#define PANVK_FRAG_PLIST_SNAP_SKIPPED  2u /* 高 32 位不是 0x00080000，没有读表 */
#define PANVK_FRAG_PLIST_SNAP_WRITING  3u /* 正在写：序号已记，内容未写完 */

/* 头，一行 64 字节。字段次序与 KMD 的读法（driver/pfscene.h 的
 * RkgPfsPlistSnapHdrDecode）一致。
 *   magic       建队列时由 CPU 写，标志关时不是这个值；
 *   count       片元流做过的快照次数；
 *   next        下一次写的槽号（0～slots-1）；
 *   slots       槽数，建队列时写；
 *   slot_bytes  每槽字节数，建队列时写。 */
struct panvk_frag_plist_snap_hdr {
   uint32_t magic;
   uint32_t count;
   uint32_t next;
   uint32_t slots;
   uint32_t slot_bytes;
   uint32_t pad[11];
};

/* 一个槽，0x140 字节。字段次序与 KMD 的读法（RkgPfsPlistSnapSlotDecode）一致。
 *   seq        写这一槽时的 count（从 1 起），0 表示没写过；
 *   state      见上，先写 WRITING，抄完之后写结果；
 *   tiler_ctx  这一遍的平铺器上下文地址（录制时就知道）；
 *   ctx        等完分块之后读到的平铺器上下文 32 个字；
 *   table      同一时刻读到的分块指针表开头 128 字节（state 不是 READ 时不写）。 */
struct panvk_frag_plist_snap_slot {
   uint32_t seq;
   uint32_t state;
   uint64_t tiler_ctx;
   uint64_t reserved[6];
   uint32_t ctx[PANVK_FRAG_PLIST_SNAP_CTX_BYTES / 4];
   uint32_t table[PANVK_FRAG_PLIST_SNAP_TABLE_BYTES / 4];
};

/* 标志打开时同步对象数组那块分配的大小：三个同步对象、frag_diag 一行、快照的头
 * 与 8 个槽。driver/pfscene.h 按同样的布局读。 */
#define PANVK_FRAG_SYNCOBJS_ALLOC                                              \
   (PANVK_FRAG_PLIST_SNAP_SLOT0 +                                              \
    PANVK_FRAG_PLIST_SNAP_SLOTS * sizeof(struct panvk_frag_plist_snap_slot))

static_assert(sizeof(struct panvk_frag_plist_snap_hdr) == 64,
              "the plist_snap header must fill one 64-byte line");
static_assert(offsetof(struct panvk_frag_plist_snap_hdr, count) == 0x4 &&
                 offsetof(struct panvk_frag_plist_snap_hdr, next) == 0x8 &&
                 offsetof(struct panvk_frag_plist_snap_hdr, slots) == 0xc &&
                 offsetof(struct panvk_frag_plist_snap_hdr, slot_bytes) == 0x10,
              "plist_snap header offsets must match driver/pfscene.h");
static_assert(sizeof(struct panvk_frag_plist_snap_slot) == 0x140,
              "a plist_snap slot must be 0x140 bytes (driver/pfscene.h reads "
              "it so)");
static_assert(offsetof(struct panvk_frag_plist_snap_slot, state) == 0x4 &&
                 offsetof(struct panvk_frag_plist_snap_slot, tiler_ctx) == 0x8 &&
                 offsetof(struct panvk_frag_plist_snap_slot, ctx) == 0x40 &&
                 offsetof(struct panvk_frag_plist_snap_slot, table) == 0xc0,
              "plist_snap slot offsets must match driver/pfscene.h");
static_assert(PANVK_FRAG_DIAG_OFFSET + sizeof(struct panvk_frag_diag) <=
                 PANVK_FRAG_PLIST_SNAP_OFFSET,
              "plist_snap must start after the frag_diag line");
static_assert(PANVK_FRAG_PLIST_SNAP_OFFSET % 64 == 0 &&
                 PANVK_FRAG_PLIST_SNAP_SLOT0 ==
                    PANVK_FRAG_PLIST_SNAP_OFFSET +
                       sizeof(struct panvk_frag_plist_snap_hdr),
              "the plist_snap slots must follow the 64-byte header line");
static_assert(PANVK_FRAG_SYNCOBJS_ALLOC == 0xac0,
              "driver/pfscene.h expects the slots to end at +0xac0");

/*
 * 快照的对照空转（kmod 的 PAN_WDDM_COHERENCY_DIAG=frag_start_delay）。
 *
 * 用途：30.0.1207.1657 包上，带 frag_plist_snap 的 FlushIdMode = 1 一段 40 次都
 * 没有页错误，同一包不带它的 FlushIdMode = 1 一段第 1 次就出错。快照在等完分块
 * 与发出片元作业之间做了约 10 次读写往返，读的是平铺器上下文与分块指针表；此前
 * frag_sync_log 在同一处只做约 2 次往返，没有压住。空转在同一处做两倍于快照的往返
 * （PANVK_FRAG_START_DELAY_ROUNDS 轮，每轮的读写次数与快照一遍相同），源与目的都在
 * 同步对象数组那块分配里（第 0 槽读、第 1 槽写），不读平铺器上下文与分块指针表：
 * 空转也压住时，起作用的是片元作业晚开始；压不住时，是读这两段本身。
 *
 * 分配与快照相同（PANVK_FRAG_SYNCOBJS_ALLOC），让内存布局与带快照时一样；头的
 * magic 改为 PANVK_FRAG_START_DELAY_MAGIC，count 是空转的次数，slots 与 slot_bytes
 * 同快照。与 frag_plist_snap 同开时不空转（两者共用这块内存）。
 */
#define PANVK_FRAG_START_DELAY_MAGIC  0x4c444c50u /* "PLDL" */
#define PANVK_FRAG_START_DELAY_ROUNDS 2u

#ifdef PAN_ARCH

#include "genxml/cs_builder.h"

#define PANVK_FRAG_DIAG_FIELD(field)                                           \
   (PANVK_FRAG_DIAG_OFFSET + (int)offsetof(struct panvk_frag_diag, field))

/* 顶点与分块流：进入这一遍的结束分块，vt_passes 加一。在发出结束分块之前调用。
 * syncobjs 是装着同步对象数组地址的寄存器对，passes 是一个此处可用的 32 位暂存
 * 寄存器；不改别的寄存器。 */
static inline void
panvk_frag_diag_vt_pass(struct cs_builder *b, struct cs_index syncobjs,
                        struct cs_index passes)
{
   cs_load32_to(b, passes, syncobjs, PANVK_FRAG_DIAG_FIELD(vt_passes));
   cs_flush_loads(b);
   cs_add32(b, passes, passes, 1);
   cs_store32(b, passes, syncobjs, PANVK_FRAG_DIAG_FIELD(vt_passes));
   cs_flush_stores(b);
}

/* 片元流：等完分块之后记下门限 wait_point（寄存器对）、此刻读到的顶点与分块同步
 * 对象序号，frag_passes 加一；tiled 为真（这一遍有分块）时 frag_tiled_passes 也
 * 加一。顶点与分块子队列的同步对象是数组的第 0 个（PANVK_SUBQUEUE_VERTEX_TILER），
 * 序号是它的第一个字。seqno（寄存器对）、passes 与 tiled_passes 是此处可用的暂存
 * 寄存器；syncobjs 与 wait_point 只读，不改别的寄存器。 */
static inline void
panvk_frag_diag_frag_wait(struct cs_builder *b, struct cs_index syncobjs,
                          struct cs_index wait_point, struct cs_index seqno,
                          struct cs_index passes, struct cs_index tiled_passes,
                          bool tiled)
{
   cs_load64_to(b, seqno, syncobjs, 0);
   cs_load32_to(b, passes, syncobjs, PANVK_FRAG_DIAG_FIELD(frag_passes));
   if (tiled)
      cs_load32_to(b, tiled_passes, syncobjs,
                   PANVK_FRAG_DIAG_FIELD(frag_tiled_passes));
   cs_flush_loads(b);
   cs_add32(b, passes, passes, 1);
   if (tiled)
      cs_add32(b, tiled_passes, tiled_passes, 1);
   cs_store64(b, wait_point, syncobjs, PANVK_FRAG_DIAG_FIELD(vt_sync_point));
   cs_store64(b, seqno, syncobjs, PANVK_FRAG_DIAG_FIELD(vt_seqno));
   cs_store32(b, passes, syncobjs, PANVK_FRAG_DIAG_FIELD(frag_passes));
   if (tiled)
      cs_store32(b, tiled_passes, syncobjs,
                 PANVK_FRAG_DIAG_FIELD(frag_tiled_passes));
   cs_flush_stores(b);
}

#define PANVK_FRAG_PLIST_SNAP_HDR(field)                                       \
   (PANVK_FRAG_PLIST_SNAP_OFFSET +                                             \
    (int)offsetof(struct panvk_frag_plist_snap_hdr, field))
#define PANVK_FRAG_PLIST_SNAP_SLOT(field)                                      \
   ((int)offsetof(struct panvk_frag_plist_snap_slot, field))

/* 一次抄 32 字节：src + src_off 起 8 个字装进 data（8 个寄存器），再存到
 * dst + dst_off。 */
static inline void
panvk_frag_diag_copy32(struct cs_builder *b, struct cs_index dst, int dst_off,
                       struct cs_index src, int src_off, struct cs_index data)
{
   cs_load_to(b, data, src, BITFIELD_MASK(8), src_off);
   cs_store(b, data, dst, BITFIELD_MASK(8), dst_off);
}

/* 片元流：等完分块之后、发出片元作业之前调用（标志 frag_plist_snap）。按头里的
 * next 选槽，count 与 next 前进；把 tiler_ctx 处的平铺器上下文 128 字节抄进槽，
 * Polygon List 满足读表条件（见上）时再抄分块指针表开头 128 字节。
 * syncobjs 是装着同步对象数组地址的寄存器对，只读。slot 与 addr（寄存器对）、
 * data（8 个寄存器）、state 与 tmp 是此处可用的暂存寄存器，函数不改别的寄存器；
 * 只读平铺器上下文与分块指针表，只写头与选中的槽。 */
static inline void
panvk_frag_diag_plist_snap(struct cs_builder *b, struct cs_index syncobjs,
                           uint64_t tiler_ctx, struct cs_index slot,
                           struct cs_index addr, struct cs_index data,
                           struct cs_index state, struct cs_index tmp)
{
   struct cs_index plist_lo = cs_extract32(b, data, 0);
   struct cs_index plist_hi = cs_extract32(b, data, 1);
   struct cs_index t = cs_extract32(b, data, 2);
   struct cs_index addr_lo = cs_extract32(b, addr, 0);
   struct cs_index addr_hi = cs_extract32(b, addr, 1);

   /* 选槽：slot = syncobjs + SLOT0 + next * 0x140。没有乘法，next 不小于 i 时
    * 加一槽；next 越界（大于 7 或负）时落在最后一槽或第 0 槽，不出这块分配。 */
   cs_load32_to(b, tmp, syncobjs, PANVK_FRAG_PLIST_SNAP_HDR(next));
   cs_load32_to(b, state, syncobjs, PANVK_FRAG_PLIST_SNAP_HDR(count));
   cs_add64(b, slot, syncobjs, PANVK_FRAG_PLIST_SNAP_SLOT0);
   for (unsigned i = 1; i < PANVK_FRAG_PLIST_SNAP_SLOTS; i++) {
      cs_add32(b, t, tmp, -(int32_t)i);
      cs_if(b, MALI_CS_CONDITION_GEQUAL, t)
         cs_add64(b, slot, slot,
                  sizeof(struct panvk_frag_plist_snap_slot));
   }

   /* 头：count 加一，next 加一，到 8 回 0 */
   cs_add32(b, state, state, 1);
   cs_add32(b, tmp, tmp, 1);
   cs_add32(b, t, tmp, -(int32_t)PANVK_FRAG_PLIST_SNAP_SLOTS);
   cs_if(b, MALI_CS_CONDITION_GEQUAL, t)
      cs_move32_to(b, tmp, 0);
   cs_store32(b, state, syncobjs, PANVK_FRAG_PLIST_SNAP_HDR(count));
   cs_store32(b, tmp, syncobjs, PANVK_FRAG_PLIST_SNAP_HDR(next));

   /* 槽：先记序号与 WRITING，再抄上下文 */
   cs_store32(b, state, slot, PANVK_FRAG_PLIST_SNAP_SLOT(seq));
   cs_move32_to(b, state, PANVK_FRAG_PLIST_SNAP_WRITING);
   cs_store32(b, state, slot, PANVK_FRAG_PLIST_SNAP_SLOT(state));
   cs_move64_to(b, addr, tiler_ctx);
   cs_store64(b, addr, slot, PANVK_FRAG_PLIST_SNAP_SLOT(tiler_ctx));
   for (unsigned i = 0; i < PANVK_FRAG_PLIST_SNAP_CTX_BYTES / 32; i++)
      panvk_frag_diag_copy32(b, slot, PANVK_FRAG_PLIST_SNAP_SLOT(ctx) + i * 32,
                             addr, i * 32, data);

   /* Polygon List 的两个 32 位字 */
   cs_load64_to(b, cs_extract64(b, data, 0), addr, 0);

   /* 三段并列的 if，不嵌套：cs_builder 不支持内层 if 紧贴外层 if 结尾。
    * tmp 为 0 才读表：高 32 位须等于 PLIST_HI，低 32 位为 0（无列表）时置 1。 */
   cs_move32_to(b, state, PANVK_FRAG_PLIST_SNAP_NO_LIST);
   cs_if(b, MALI_CS_CONDITION_NEQUAL, plist_lo)
      cs_move32_to(b, state, PANVK_FRAG_PLIST_SNAP_SKIPPED);
   cs_add32(b, tmp, plist_hi, -(int32_t)PANVK_FRAG_PLIST_SNAP_PLIST_HI);
   cs_if(b, MALI_CS_CONDITION_EQUAL, plist_lo)
      cs_move32_to(b, tmp, 1);
   cs_if(b, MALI_CS_CONDITION_EQUAL, tmp) {
      /* 地址 = 低 32 位，高 32 位清零（去掉标志） */
      cs_add32(b, addr_lo, plist_lo, 0);
      cs_move32_to(b, addr_hi, 0);
      for (unsigned i = 0; i < PANVK_FRAG_PLIST_SNAP_TABLE_BYTES / 32; i++)
         panvk_frag_diag_copy32(b, slot,
                                PANVK_FRAG_PLIST_SNAP_SLOT(table) + i * 32,
                                addr, i * 32, data);
      cs_move32_to(b, state, PANVK_FRAG_PLIST_SNAP_READ);
   }
   cs_store32(b, state, slot, PANVK_FRAG_PLIST_SNAP_SLOT(state));
   cs_flush_stores(b);
}

/* 片元流：等完分块之后、发出片元作业之前调用（标志 frag_start_delay，且没有开
 * frag_plist_snap）。同快照读头里的两个字、count 加一，再做
 * PANVK_FRAG_START_DELAY_ROUNDS 轮读写：每轮与快照一遍相同，先读一个字并用掉，
 * 抄 128 字节，读两个字并用掉，再抄 128 字节；源是第 0 槽，目的是第 1 槽（建
 * 队列时都清零，抄来抄去仍是 0）。读的次数正好是快照一遍的两倍。
 * syncobjs 是装着同步对象数组地址的寄存器对，只读；src、dst（寄存器对）、data（8
 * 个寄存器）与 tmp 是此处可用的暂存寄存器，函数不改别的寄存器；只读写这块分配的
 * 头与第 0、1 槽。 */
static inline void
panvk_frag_diag_start_delay(struct cs_builder *b, struct cs_index syncobjs,
                            struct cs_index src, struct cs_index dst,
                            struct cs_index data, struct cs_index tmp)
{
   /* 头：同快照读 count 与 next 两个字，count 加一 */
   cs_load32_to(b, tmp, syncobjs, PANVK_FRAG_PLIST_SNAP_HDR(count));
   cs_load32_to(b, cs_extract32(b, data, 0), syncobjs,
                PANVK_FRAG_PLIST_SNAP_HDR(next));
   cs_add32(b, tmp, tmp, 1);
   cs_store32(b, tmp, syncobjs, PANVK_FRAG_PLIST_SNAP_HDR(count));
   cs_add64(b, src, syncobjs, PANVK_FRAG_PLIST_SNAP_SLOT0);
   cs_add64(b, dst, syncobjs,
            PANVK_FRAG_PLIST_SNAP_SLOT0 +
               sizeof(struct panvk_frag_plist_snap_slot));

   for (unsigned r = 0; r < PANVK_FRAG_START_DELAY_ROUNDS; r++) {
      /* 对应快照读头里的 next 与 count：读一个字，用掉它（等这次读完） */
      cs_load32_to(b, tmp, src, PANVK_FRAG_PLIST_SNAP_SLOT(seq));
      cs_add32(b, tmp, tmp, 0);
      for (unsigned i = 0; i < PANVK_FRAG_PLIST_SNAP_CTX_BYTES / 32; i++)
         panvk_frag_diag_copy32(b, dst, PANVK_FRAG_PLIST_SNAP_SLOT(ctx) + i * 32,
                                src, PANVK_FRAG_PLIST_SNAP_SLOT(ctx) + i * 32,
                                data);
      /* 对应快照读 Polygon List：读两个字，用掉它们 */
      cs_load64_to(b, cs_extract64(b, data, 0), src,
                   PANVK_FRAG_PLIST_SNAP_SLOT(ctx));
      cs_add32(b, tmp, cs_extract32(b, data, 1), 0);
      for (unsigned i = 0; i < PANVK_FRAG_PLIST_SNAP_TABLE_BYTES / 32; i++)
         panvk_frag_diag_copy32(b, dst,
                                PANVK_FRAG_PLIST_SNAP_SLOT(table) + i * 32, src,
                                PANVK_FRAG_PLIST_SNAP_SLOT(table) + i * 32,
                                data);
   }
   cs_flush_stores(b);
}

#endif /* PAN_ARCH */

#endif /* PANVK_FRAG_DIAG_H */
