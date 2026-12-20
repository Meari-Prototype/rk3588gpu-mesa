/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D11-OPT-VPRT

#ifndef PAN_IR_FBD_H
#define PAN_IR_FBD_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 增量渲染用的备用帧缓冲描述符的指针。
 *
 * tiler 堆用满、内核回复 0 之后，固件调 OOM 异常处理程序（pan_csf.c 的
 * csf_oom_handler_init 生成的命令流）：它从 OOM 上下文（pan_csf.h 的
 * pan_csf_tiler_oom_ctx）的 fbds[] 读出指针交片元任务，先画掉已分箱的部分再
 * 回收堆块。批尾的片元作业在处理程序运行过之后改用 fbds[] 的 LAST 那一格。
 * fbds[] 每格指向按层连续排的一组描述符，每层一份、每份 fbd_size 字节。
 *
 * 帧缓冲指针的低 6 位是标记（genxml 的 Framebuffer pointer：类型、ZS/CRC 扩展
 * 是否存在、渲染目标数减一），硬件按标记找扩展与渲染目标描述符，所以存进
 * fbds[] 的必须是带标记的指针。只存基址时硬件按"类型 0、无扩展、1 个渲染
 * 目标"读描述符（开发板实测：Superposition 的 tiler 堆长到 64 块后，片元任务的
 * 分块写回单元写 VA 0，整卡复位）。
 *
 * 填法与 csf_emit_fbds 共用这一份，x64 主机单测 pan_ir_fbd_test 逐项断言。
 */

#define PAN_IR_FBD_TAG_MASK 0x3fu

/* 填第 layer 层的描述符（写到 cpu），返回它的指针标记，即
 * GENX(pan_emit_fbd) 的返回值 */
typedef uint64_t (*pan_ir_fbd_emit_fn)(void *data, unsigned layer, void *cpu);

/* 按层填一组备用描述符，返回存进 fbds[] 那一格的值：基址带上标记。
 *
 * 各层的标记相同（只取决于渲染目标数与是否有 ZS/CRC 扩展）。每份描述符的
 * 字节数是 64 的倍数，第 layer 层的指针是 pan_ir_fbd_layer(返回值, layer,
 * fbd_size)，标记随基址带到每一层。base_gpu 已带标记（同一批再填一次）时
 * 先去掉旧标记。 */
static inline uint64_t
pan_ir_fbd_emit_layers(void *base_cpu, uint64_t base_gpu, unsigned layer_count,
                       size_t fbd_size, pan_ir_fbd_emit_fn emit, void *data)
{
   uint64_t base = base_gpu & ~(uint64_t)PAN_IR_FBD_TAG_MASK;
   uint64_t tag = 0;

   assert(fbd_size % 64 == 0);

   for (unsigned layer = 0; layer < layer_count; layer++) {
      uint64_t layer_tag =
         emit(data, layer, (uint8_t *)base_cpu + (size_t)layer * fbd_size);

      assert((layer_tag & ~(uint64_t)PAN_IR_FBD_TAG_MASK) == 0);
      assert(layer == 0 || layer_tag == tag);
      tag = layer_tag;
   }

   return base | tag;
}

/* 第 layer 层的描述符指针（带标记） */
static inline uint64_t
pan_ir_fbd_layer(uint64_t tagged_base, unsigned layer, size_t fbd_size)
{
   return tagged_base + (uint64_t)layer * fbd_size;
}


/* 把每层的带标记指针写进表（每层一项） */
static inline void
pan_ir_fbd_fill_table(uint64_t *table_cpu, uint64_t tagged_base,
                      unsigned layer_count, size_t fbd_size)
{
   assert(table_cpu != NULL || layer_count == 0);
   for (unsigned layer = 0; layer < layer_count; layer++) {
      table_cpu[layer] = pan_ir_fbd_layer(tagged_base, layer, fbd_size);
   }
}

/* genxml 的最多渲染目标数；备用描述符的 CRC 状态按这个上限存放。 */
#define PAN_IR_MAX_RTS 8

/* pan_emit_fbd 生成一份描述符时会改写渲染目标的 crc_valid。正常描述符与
 * FIRST/MIDDLE/LAST 三份备用描述符共用这些指针，必须让每份都从正确的起点
 * 生成：正常描述符从批开始的状态出发，备用描述符也从同一状态出发，不能读到
 * 正常描述符假设已经执行后的结果。以下三个函数分别保存、恢复和合并这组状态。
 *
 * 批尾实际使用普通描述符还是 LAST 要到 GPU 执行时才知道，因此最终状态取两条
 * 路径的交集：只有两边都认为有效才保留有效，宁可下一次多写，不能读未生成的
 * CRC。 */
static inline void
pan_ir_crc_snapshot(bool *const *valid, unsigned count, bool *out)
{
   assert(count <= PAN_IR_MAX_RTS);
   for (unsigned i = 0; i < count; i++)
      out[i] = valid[i] ? *valid[i] : false;
}

static inline void
pan_ir_crc_restore(const bool *in, bool *const *valid, unsigned count)
{
   assert(count <= PAN_IR_MAX_RTS);
   for (unsigned i = 0; i < count; i++) {
      if (valid[i])
         *valid[i] = in[i];
   }
}

static inline void
pan_ir_crc_merge_conservative(const bool *normal, const bool *alt,
                              bool *const *valid, unsigned count)
{
   assert(count <= PAN_IR_MAX_RTS);
   for (unsigned i = 0; i < count; i++) {
      if (valid[i])
         *valid[i] = normal[i] && alt[i];
   }
}

/* 待读的增量渲染报告。
 *
 * OOM 上下文里的计数由 GPU 在处理程序里递增，批执行完才是最终值。提交路径
 * 不为读它而等 GPU：提交后把"本批的完成点、批序号、OOM 上下文的 CPU 地址"记
 * 进这个队列，之后每次提交时取出完成点已经到达的记录再读计数。等 GPU 会让
 * CPU 与 GPU 逐批串行（开发板实测：D3D9 的 Unigine Tropics 300 秒的帧数从
 * 3328 降到 2304）。
 *
 * 队列按提交顺序排，完成点不减。owner 是保住 OOM 上下文所在内存的对象，由
 * 调用方在记录出队后释放；队列本身不解引用 oom_ctx 与 owner。 */
#define PAN_IR_OOM_REPORT_SLOTS 256

struct pan_ir_oom_report {
   uint64_t point;      /* 本批的完成点：栅栏的值不小于它时本批已执行完 */
   uint64_t seqnum;     /* 批序号，只用于日志 */
   const void *oom_ctx; /* OOM 上下文的 CPU 地址 */
   void *owner;         /* 保住 oom_ctx 所在内存的对象 */
};

struct pan_ir_oom_report_queue {
   struct pan_ir_oom_report slots[PAN_IR_OOM_REPORT_SLOTS];
   unsigned head;  /* 最旧一条的下标 */
   unsigned count; /* 队列里的条数 */
};

/* 取出最旧的一条，不看完成点。队列为空时返回 false。 */
static inline bool
pan_ir_oom_report_pop(struct pan_ir_oom_report_queue *q,
                      struct pan_ir_oom_report *out)
{
   if (q->count == 0)
      return false;

   *out = q->slots[q->head];
   q->head = (q->head + 1) % PAN_IR_OOM_REPORT_SLOTS;
   q->count--;
   return true;
}

/* 取出最旧的一条，条件是它的完成点已经到达（completed 是栅栏的当前值）。
 * 没有这样的记录时返回 false。记录按提交顺序排，最旧一条没到点时更新的也
 * 没到点。 */
static inline bool
pan_ir_oom_report_pop_completed(struct pan_ir_oom_report_queue *q,
                                uint64_t completed,
                                struct pan_ir_oom_report *out)
{
   if (q->count == 0 || q->slots[q->head].point > completed)
      return false;

   return pan_ir_oom_report_pop(q, out);
}

/* 记一条。队列已满时先把最旧的一条挤出到 *evicted 并返回 true：调用方释放它
 * 的 owner，这一条的计数不再读。未满时返回 false，*evicted 不动。 */
static inline bool
pan_ir_oom_report_push(struct pan_ir_oom_report_queue *q,
                       const struct pan_ir_oom_report *rec,
                       struct pan_ir_oom_report *evicted)
{
   bool full = q->count == PAN_IR_OOM_REPORT_SLOTS;

   if (full)
      pan_ir_oom_report_pop(q, evicted);

   q->slots[(q->head + q->count) % PAN_IR_OOM_REPORT_SLOTS] = *rec;
   q->count++;
   return full;
}

#endif
