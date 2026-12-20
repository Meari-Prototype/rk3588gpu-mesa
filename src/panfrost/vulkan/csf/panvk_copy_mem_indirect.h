/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 间接内存拷贝（VK_KHR_copy_memory_indirect）的工作组数计算。
 *
 * 本头文件只依赖命令流构造器，不依赖命令缓冲的结构：单测可以自己建一个构造器，
 * 直接调用下面的函数（见 tests/panvk_copy_mem_indirect_test.c）。
 *
 * 命令里 64 位的大小由命令流读一次，换算成 JOB_SIZE_X、Y、Z。v10 没有命令流移位
 * 指令，组数取 min(大小的低 32 位, 上限)，高 32 位不为 0 时留上限。组数可能少于
 * 一遍覆盖所需的组数（大小时），也可能多于（小小时）；少时由内核按整条大小循环
 * 补足（libpan_copy.cl 的 panlib_copy_mem_indirect）。
 * 上限 16 个工作组的出处是上游间接拷贝的提交说明里 G610 MC4 的带宽表：16 MiB
 * 一条命令，上限 16 为 19.7 GB/s，上限 256 为 9.1 GB/s。本树的命令流构造器没有
 * 移位与 64 位立即加法的接口，v12、v13 也按同一取法，组数偏少由内核的循环补足。
 *
 * 寄存器参数是一对 64 位寄存器，两个不得重叠。地址寄存器只在读大小之前承载
 * 地址；大小寄存器存读回的 64 位大小。调用方须在允许写计算状态寄存器的上下文
 * 里调用（驱动在 cs_update_compute_ctx 里调）。
 */
// 文档：VK-CMD-COMP

#ifndef PANVK_COPY_MEM_INDIRECT_H
#define PANVK_COPY_MEM_INDIRECT_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include "genxml/cs_builder.h"

/* 一条间接拷贝命令最多派发的工作组数。 */
#define PANVK_COPY_MEM_INDIRECT_MAX_WG 16

/* 把 size_addr 处的 64 位字节数换算成计算作业的组数：X 取
 * min(低 32 位, PANVK_COPY_MEM_INDIRECT_MAX_WG)，高 32 位不为 0 时取上限；Y、Z
 * 为 1。 */
static inline void
panvk_copy_mem_indirect_emit_wg_count(struct cs_builder *b, uint64_t size_addr,
                                      struct cs_index addr_reg,
                                      struct cs_index size_reg)
{
   assert(addr_reg.size == 2 && size_reg.size == 2);

   cs_move64_to(b, addr_reg, size_addr);
   cs_load_to(b, size_reg, addr_reg, BITFIELD_MASK(2), 0);
   cs_flush_loads(b);

   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_X),
                PANVK_COPY_MEM_INDIRECT_MAX_WG);
   cs_umin32(b, cs_extract32(b, size_reg, 0), cs_extract32(b, size_reg, 0),
             cs_sr_reg32(b, COMPUTE, JOB_SIZE_X));
   /* 仅当高 32 位为 0 时写回 min 的结果，否则保留上限。 */
   cs_if(b, MALI_CS_CONDITION_EQUAL, cs_extract32(b, size_reg, 1)) {
      cs_move_reg32(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_X),
                    cs_extract32(b, size_reg, 0));
   }
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Y), 1);
   cs_move32_to(b, cs_sr_reg32(b, COMPUTE, JOB_SIZE_Z), 1);
}

#endif
