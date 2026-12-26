/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 主机上的命令流求值器，只供 tests/ 下的单测使用（panvk_istat_test.c、
 * panvk_tiler_oom_test.c、panvk_query_copy_test.c 等十个）。
 *
 * 逐条执行命令流构造器发出的指令，维护寄存器堆与一组 GPU 内存，按
 * genxml/decode_csf.c 解释执行的语义（interpret_cs_instr）：MOVE48、MOVE32、
 * ADD_IMMEDIATE32/64、COMPARE_SELECT32（UMIN32）、LOAD_MULTIPLE、STORE_MULTIPLE、
 * BRANCH、STORE_STATE（只认 TIMESTAMP：写 64 位的 timestamp_base + 已执行的步数，
 * 随执行次序单调增加；带等待掩码的延迟写同样当场写）；WAIT、NOP 与 FLUSH_CACHE2 不做事（主机内存没有缓存，
 * sync_events 打开时 WAIT 与 FLUSH_CACHE2 交给 on_event）；LOAD_MULTIPLE 与 STORE_MULTIPLE 当场
 * 读写（不模拟 LS 单元的异步，先读后写的隐患靠 sync_events 核对两者之间有没有等 LS）；RUN_* 与
 * FINISH_FRAGMENT 记一次"发作业"事件，不执行作业本身；其余指令视为不支持
 * （返回 false），以免单测漏看构造器发出的新指令。
 *
 * 掩码带空位时的语义：STORE_MULTIPLE 照开发板实测，掩码选出的寄存器依次写到从
 * 偏移量起的连续字上（rk3588gpu-win/docs/vulkan/raster/fill-mode/design.md：掩码 0xfc0 的 6 个
 * 值写进了第 0～5 个字），与 decode_csf.c 的写法不同；LOAD_MULTIPLE 的这种情形
 * 没有实测，求值器遇到时停下（返回 false），不按猜测的布局执行。掩码从第 0 位起
 * 连续时两种读法相同。
 *
 * 内存按（GPU 地址、字节数组）登记；越界访问返回 false。指令数与步数都有上限，
 * 循环写错时求值不会停不下来。
 *
 * 设了 on_event 时，每个事件在执行到它的那一刻调用一次（此时寄存器与内存是发出
 * 作业时的状态），不记进 events，也不受事件个数的上限；返回 false 时求值停止，
 * 原因取 error。
 *
 * sync_events 为真且设了 on_event 时，LOAD_MULTIPLE（读完之后）、STORE_MULTIPLE
 * （写完之后）、WAIT 与 FLUSH_CACHE2 也各调用一次 on_event（opcode 是它们自己的
 * 取值，不记进 events），回调按 eval->code[ip] 解出指令的字段，用来核对装载、存储、
 * 等待与缓存失效的先后（tests/panvk_tiler_oom_test.c 的交接次序）。缺省为假，行为
 * 与之前相同。
 */
// 文档：VK

#ifndef PANVK_CS_EVAL_H
#define PANVK_CS_EVAL_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "genxml/cs_builder.h"

#define PANVK_CS_EVAL_MAX_MEMS 8
#define PANVK_CS_EVAL_MAX_EVENTS 32
#define PANVK_CS_EVAL_MAX_REGS 256
#define PANVK_CS_EVAL_MAX_STEPS 4096

struct panvk_cs_eval_mem {
   uint64_t addr;
   uint8_t *bytes;
   uint32_t size;
};

/* 一次发作业。opcode 是 RUN_* 的取值，ip 是它在命令流里的下标。 */
struct panvk_cs_eval_event {
   uint32_t opcode;
   uint32_t ip;
};

struct panvk_cs_eval {
   uint32_t regs[PANVK_CS_EVAL_MAX_REGS];
   struct panvk_cs_eval_mem mems[PANVK_CS_EVAL_MAX_MEMS];
   unsigned mem_count;
   struct panvk_cs_eval_event events[PANVK_CS_EVAL_MAX_EVENTS];
   unsigned event_count;
   unsigned steps;
   /* 步数上限；0 表示 PANVK_CS_EVAL_MAX_STEPS。 */
   unsigned max_steps;
   /* STORE_STATE TIMESTAMP 写的值的基数（写 timestamp_base + steps）。 */
   uint64_t timestamp_base;
   bool (*on_event)(struct panvk_cs_eval *eval, uint32_t opcode, uint32_t ip,
                    void *data);
   void *event_data;
   /* 为真时装载、存储、等待与缓存失效也交给 on_event（见文件头）。 */
   bool sync_events;
   /* 正在执行的命令流（panvk_cs_eval_run 设置），回调据此解出指令。 */
   const uint64_t *code;
   /* 失败的原因（静态字符串），成功时为空。 */
   const char *error;
};

static inline void
panvk_cs_eval_init(struct panvk_cs_eval *eval)
{
   memset(eval, 0, sizeof(*eval));
}

/* 登记一组内存。地址区间不与其他组重叠由调用方保证。 */
static inline bool
panvk_cs_eval_add_mem(struct panvk_cs_eval *eval, uint64_t addr, void *bytes,
                      uint32_t size)
{
   if (eval->mem_count == PANVK_CS_EVAL_MAX_MEMS) {
      eval->error = "too many memory ranges";
      return false;
   }

   eval->mems[eval->mem_count++] = (struct panvk_cs_eval_mem){
      .addr = addr,
      .bytes = bytes,
      .size = size,
   };
   return true;
}

/* 取一段可读写的内存；不在任何一组里时返回 NULL。 */
static inline uint8_t *
panvk_cs_eval_span(struct panvk_cs_eval *eval, uint64_t addr, uint32_t size)
{
   for (unsigned i = 0; i < eval->mem_count; i++) {
      const struct panvk_cs_eval_mem *mem = &eval->mems[i];

      if (addr >= mem->addr && addr + size <= mem->addr + mem->size)
         return mem->bytes + (addr - mem->addr);
   }

   return NULL;
}

static inline bool
panvk_cs_eval_read32(struct panvk_cs_eval *eval, uint64_t addr, uint32_t *out)
{
   const uint8_t *p = panvk_cs_eval_span(eval, addr, 4);

   if (p == NULL) {
      eval->error = "load outside the registered memory";
      return false;
   }

   memcpy(out, p, 4);
   return true;
}

static inline bool
panvk_cs_eval_write32(struct panvk_cs_eval *eval, uint64_t addr, uint32_t value)
{
   uint8_t *p = panvk_cs_eval_span(eval, addr, 4);

   if (p == NULL) {
      eval->error = "store outside the registered memory";
      return false;
   }

   memcpy(p, &value, 4);
   return true;
}

/* 分支条件：取 32 位寄存器按有符号数与 0 比较（decode_csf.c 的 eval_cond）。 */
static inline bool
panvk_cs_eval_cond(enum mali_cs_condition cond, uint32_t value)
{
   const int32_t val = (int32_t)value;

   switch (cond) {
   case MALI_CS_CONDITION_LEQUAL:
      return val <= 0;
   case MALI_CS_CONDITION_EQUAL:
      return val == 0;
   case MALI_CS_CONDITION_LESS:
      return val < 0;
   case MALI_CS_CONDITION_GREATER:
      return val > 0;
   case MALI_CS_CONDITION_NEQUAL:
      return val != 0;
   case MALI_CS_CONDITION_GEQUAL:
      return val >= 0;
   case MALI_CS_CONDITION_ALWAYS:
      return true;
   }

   return false;
}

static inline bool
panvk_cs_eval_is_run(uint32_t opcode)
{
   switch (opcode) {
   case MALI_CS_OPCODE_RUN_COMPUTE:
#if PAN_ARCH == 10
   case MALI_CS_OPCODE_RUN_TILING:
#endif
#if PAN_ARCH >= 12
   case MALI_CS_OPCODE_RUN_IDVS2:
#else
   case MALI_CS_OPCODE_RUN_IDVS:
#endif
   case MALI_CS_OPCODE_RUN_FRAGMENT:
   case MALI_CS_OPCODE_RUN_FULLSCREEN:
   case MALI_CS_OPCODE_RUN_COMPUTE_INDIRECT:
   case MALI_CS_OPCODE_FINISH_FRAGMENT:
      return true;
   default:
      return false;
   }
}

/* sync_events 打开时把一条装载、存储、等待或缓存失效交给 on_event。 */
static inline bool
panvk_cs_eval_sync_event(struct panvk_cs_eval *eval, uint32_t opcode,
                         uint32_t ip)
{
   if (!eval->sync_events || eval->on_event == NULL)
      return true;
   if (eval->on_event(eval, opcode, ip, eval->event_data))
      return true;
   if (eval->error == NULL)
      eval->error = "event callback failed";
   return false;
}

/* 逐条执行 code 的 count 条指令。返回 true 表示执行到命令流末尾。 */
static inline bool
panvk_cs_eval_run(struct panvk_cs_eval *eval, const uint64_t *code,
                  unsigned count)
{
   uint32_t ip = 0;
   const unsigned max_steps =
      eval->max_steps ? eval->max_steps : PANVK_CS_EVAL_MAX_STEPS;

   eval->error = NULL;
   eval->steps = 0;
   eval->code = code;

   while (ip < count) {
      if (++eval->steps > max_steps) {
         eval->error = "step limit reached";
         return false;
      }

      pan_cast_and_unpack(&code[ip], CS_BASE, base);

      switch (base.opcode) {
      case MALI_CS_OPCODE_NOP:
         ip++;
         break;

      case MALI_CS_OPCODE_WAIT:
      case MALI_CS_OPCODE_FLUSH_CACHE2:
         if (!panvk_cs_eval_sync_event(eval, base.opcode, ip))
            return false;
         ip++;
         break;

      case MALI_CS_OPCODE_MOVE48: {
         pan_cast_and_unpack(&code[ip], CS_MOVE48, instr);

         eval->regs[instr.destination + 0] = (uint32_t)instr.immediate;
         eval->regs[instr.destination + 1] = (uint32_t)(instr.immediate >> 32);
         ip++;
         break;
      }

      case MALI_CS_OPCODE_MOVE32: {
         pan_cast_and_unpack(&code[ip], CS_MOVE32, instr);

         eval->regs[instr.destination] = instr.immediate;
         ip++;
         break;
      }

      case MALI_CS_OPCODE_ADD_IMMEDIATE32: {
         pan_cast_and_unpack(&code[ip], CS_ADD_IMM32, instr);

         eval->regs[instr.destination] = eval->regs[instr.source] + instr.immediate;
         ip++;
         break;
      }

      case MALI_CS_OPCODE_ADD_IMMEDIATE64: {
         pan_cast_and_unpack(&code[ip], CS_ADD_IMM64, instr);

         const int64_t value =
            (eval->regs[instr.source] |
             ((uint64_t)eval->regs[instr.source + 1] << 32)) +
            instr.immediate;

         eval->regs[instr.destination] = (uint32_t)value;
         eval->regs[instr.destination + 1] = (uint32_t)(value >> 32);
         ip++;
         break;
      }

      case MALI_CS_OPCODE_COMPARE_SELECT32: {
         pan_cast_and_unpack(&code[ip], CS_UMIN32, instr);

         const uint32_t src0 = eval->regs[instr.source_0];
         const uint32_t src1 = eval->regs[instr.source_1];

         eval->regs[instr.destination] = MIN2(src0, src1);
         ip++;
         break;
      }

      case MALI_CS_OPCODE_LOAD_MULTIPLE: {
         pan_cast_and_unpack(&code[ip], CS_LOAD_MULTIPLE, instr);

         const uint64_t addr =
            ((uint64_t)eval->regs[instr.address + 1] << 32) |
            eval->regs[instr.address];

         /* 掩码带空位：开发板的布局没有实测，不执行 */
         if (instr.mask & (instr.mask + 1)) {
            eval->error = "sparse LOAD_MULTIPLE mask (layout not measured on "
                          "the board)";
            return false;
         }

         for (uint32_t i = 0; i < 16; i++) {
            uint32_t value;

            if ((instr.mask & BITFIELD_BIT(i)) == 0)
               continue;

            if (!panvk_cs_eval_read32(eval, addr + instr.offset + 4 * i,
                                      &value))
               return false;

            eval->regs[instr.base_register + i] = value;
         }
         if (!panvk_cs_eval_sync_event(eval, base.opcode, ip))
            return false;
         ip++;
         break;
      }

      case MALI_CS_OPCODE_STORE_MULTIPLE: {
         pan_cast_and_unpack(&code[ip], CS_STORE_MULTIPLE, instr);

         const uint64_t addr =
            ((uint64_t)eval->regs[instr.address + 1] << 32) |
            eval->regs[instr.address];

         /* 开发板实测：选出的寄存器依次写到从偏移量起的连续字上 */
         uint32_t slot = 0;

         for (uint32_t i = 0; i < 16; i++) {
            if ((instr.mask & BITFIELD_BIT(i)) == 0)
               continue;

            if (!panvk_cs_eval_write32(eval, addr + instr.offset + 4 * slot,
                                       eval->regs[instr.base_register + i]))
               return false;
            slot++;
         }
         if (!panvk_cs_eval_sync_event(eval, base.opcode, ip))
            return false;
         ip++;
         break;
      }

      case MALI_CS_OPCODE_STORE_STATE: {
         pan_cast_and_unpack(&code[ip], CS_STORE_STATE, instr);

         if (instr.state != MALI_CS_STATE_TIMESTAMP) {
            eval->error = "unsupported STORE_STATE state";
            return false;
         }

         const uint64_t addr =
            (((uint64_t)eval->regs[instr.address + 1] << 32) |
             eval->regs[instr.address]) +
            (int64_t)instr.offset;
         const uint64_t ts = eval->timestamp_base + eval->steps;

         if (!panvk_cs_eval_write32(eval, addr, (uint32_t)ts) ||
             !panvk_cs_eval_write32(eval, addr + 4, (uint32_t)(ts >> 32)))
            return false;
         ip++;
         break;
      }

      case MALI_CS_OPCODE_BRANCH: {
         pan_cast_and_unpack(&code[ip], CS_BRANCH, instr);

         const int32_t target = (int32_t)ip + 1 + instr.offset;

         if (panvk_cs_eval_cond(instr.condition, eval->regs[instr.value])) {
            if (target < 0) {
               eval->error = "branch below the command stream";
               return false;
            }
            ip = (uint32_t)target;
         } else {
            ip++;
         }
         break;
      }

      default:
         if (panvk_cs_eval_is_run(base.opcode)) {
            if (eval->on_event != NULL) {
               if (!eval->on_event(eval, base.opcode, ip, eval->event_data)) {
                  if (eval->error == NULL)
                     eval->error = "event callback failed";
                  return false;
               }
               ip++;
               break;
            }

            if (eval->event_count == PANVK_CS_EVAL_MAX_EVENTS) {
               eval->error = "too many job events";
               return false;
            }

            eval->events[eval->event_count++] = (struct panvk_cs_eval_event){
               .opcode = base.opcode,
               .ip = ip,
            };
            ip++;
            break;
         }

         eval->error = "unsupported opcode";
         return false;
      }
   }

   return true;
}

#endif /* PANVK_CS_EVAL_H */
