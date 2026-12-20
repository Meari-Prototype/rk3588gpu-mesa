/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 一个批次里线程栈块（scratchpad）与工作组共享内存块按多大建、什么时候换（纯逻辑，
 * 驱动与主机单测共用一份）。
 *
 * 两种块都是每批一块，由同批的各个作业共用。作业的线程存储描述符（LOCAL_STORAGE）
 * 写块的地址与本作业的每线程（或每工作组实例）字节数，硬件按这个字节数在块里给每个
 * 线程（或实例）分一段：块不小于本作业的需求即可，比需求大不影响结果。块在本批
 * 第一次有作业要它时建，之后的作业沿用：
 *
 *   - 线程栈有两种取法。派发时就要块地址的作业（预编译内核的派发、计算派发）按程序
 *     自己的 tls_size 取；其余作业共用批次的线程存储描述符，批提交时按批次累计的每
 *     线程字节数（panfrost_batch::stack_size）取。第一次取块时若只按这一步的请求建，
 *     同批稍后按更大的 stack_size 取时块就不够：曲面细分的第一笔绘制里，三角形域的
 *     细分器内核按自己的 3600 字节先建了每线程 4 KiB 的块，批提交再按细分链计入的
 *     8 KiB 取。因此建块按"这一步的请求"与"批次已累计的 stack_size"中大的一个
 *     （pan_batch_stack_request）；调用方在派发之前把本批已知的线程栈都计入
 *     stack_size，第一次建的块就是本批最终要的大小。
 *   - 共享内存只有派发时取这一种，整块大小随这一次派发的工作组数变（每核实例数取
 *     工作组数上取 2 的幂，见 src/panfrost/lib/pan_desc.h 的 pan_calc_wls_instances），
 *     批次上不累计。同批先派发 1 个工作组、后派发 2 个工作组时，后一次要的块更大。
 *
 * 已有块小于这一步的需求时，另建一块按这一步的需求换上（PAN_BATCH_MEM_REPLACE）。
 * 旧块不释放：它已登记在批次的 BO 表里，随批次一起释放；先派发的作业的描述符仍指向
 * 它，它对那些作业够用。批次的线程存储描述符到批提交才填，指向的是最后换上的那一块。
 * 换块只多占一块内存，不影响结果；按上一条把已知需求先计入 stack_size 时，线程栈在
 * 正常路径上不换块。
 *
 * 本头只依赖 stdbool.h 与 stdint.h。整块字节数的换算（src/panfrost/lib 的
 * pan_get_total_stack_size、pan_calc_total_wls_size）由调用方做，主机单测链接
 * libpanfrost 调用同两个函数。
 */
// 文档：D11-TESS-CHAIN

#ifndef PAN_BATCH_MEM_H
#define PAN_BATCH_MEM_H

#include <stdbool.h>
#include <stdint.h>

/* 取一块临时内存时的三种处置 */
enum pan_batch_mem_action {
   /* 已有块不小于这一步的需求，或这一步不要块：沿用已有的 */
   PAN_BATCH_MEM_REUSE,

   /* 本批还没有块：按这一步的需求建 */
   PAN_BATCH_MEM_CREATE,

   /* 已有块小于这一步的需求：按需求另建一块换上，旧块留在批次上随批次释放 */
   PAN_BATCH_MEM_REPLACE,
};

/* 线程栈这一步按多少每线程字节换算整块：这一步的请求（派发时取块的作业传程序自己的
 * tls_size，批提交传 stack_size）与批次已累计的 stack_size 中大的一个。 */
static inline unsigned
pan_batch_stack_request(unsigned request, unsigned batch_stack_size)
{
   return request > batch_stack_size ? request : batch_stack_size;
}

/* 大线程栈块的下限。线程栈块每批取一块，批提交之后放回 BO 缓存，GPU 执行完那一批
 * 之前它一直是忙的；提交积压时在途的每一批各占一块。不小于这个下限的块在 Windows
 * 上按"有上限的复用"取（pan_bo.h 的 PAN_BO_BOUNDED_REUSE）：缓存里忙的同类块达到
 * 上限时等最早的一块空闲，不再新建。更小的块照普通 BO 取。
 *
 * 下限取 BO 缓存最大一个桶的起点（pan_device.h 的 MAX_BO_CACHE_BUCKET，2^22 字节）：
 * 上游把不小于它的分配都归进这一个桶，按"巨大的分配"对待；WDDM 上这样一块的建立
 * 至少两条页表更新的分页包，销毁同样。开发板 thread_tls_alloc 2048、核号范围 19 时，
 * 每线程栈不小于 65 字节（上取到 128）的块达到这个下限；每线程 1025～2048 字节的
 * 块是 79691776 字节。 */
#define PAN_BATCH_STACK_LARGE_BYTES (1ull << 22)

static inline bool
pan_batch_stack_block_is_large(uint64_t block_bytes)
{
   return block_bytes >= PAN_BATCH_STACK_LARGE_BYTES;
}

/* 这一步的处置。have_bytes 是已有块的实际字节数（BO 的大小，可能因页对齐或 BO 缓存
 * 大于建块时的请求），0 表示本批还没有块；need_bytes 是这一步要的整块字节数。
 * need_bytes 为 0 表示这一步不要块（调用方只在每线程字节数或共享内存字节数非 0 时
 * 才取，这一支是防御），沿用已有的，没有块时也不建。 */
static inline enum pan_batch_mem_action
pan_batch_mem_decide(uint64_t have_bytes, uint64_t need_bytes)
{
   if (need_bytes == 0)
      return PAN_BATCH_MEM_REUSE;

   if (have_bytes == 0)
      return PAN_BATCH_MEM_CREATE;

   return have_bytes >= need_bytes ? PAN_BATCH_MEM_REUSE
                                   : PAN_BATCH_MEM_REPLACE;
}

/* 已有块够不够这一步用：处置不是 REPLACE 即够（没有块时由这一步新建）。 */
static inline bool
pan_batch_mem_fits(uint64_t have_bytes, uint64_t need_bytes)
{
   return pan_batch_mem_decide(have_bytes, need_bytes) != PAN_BATCH_MEM_REPLACE;
}

#endif /* PAN_BATCH_MEM_H */
