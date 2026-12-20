/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ETW 标记（命令列表一侧）的对外接口（模块文档
 * rk3588gpu-win/docs/d3d12/integration/etw-markers/）。
 *
 * 带 ENABLE_MARKERS 的命令列表在适配器判定为开时，按需建自己的时间戳查询池与
 * 一块历史缓冲；pfnSetMarker 记下标记的低 32 位并写一个时间戳，关闭时把本次
 * 录制写过的全部时间戳一次拷进历史缓冲。历史缓冲是内核驱动按
 * RKG_ALLOC_PRIV_F_HISTORY_BUFFER 报成 WDDM 历史缓冲的分配，dxgkrnl 在 DMA 包
 * 完成时读它，把时间戳写进 ETW。
 *
 * 本文件分两部分：
 *   - 纯函数（static inline）：标记的状态记录、重试时刻的判定与历史缓冲头的
 *     16 字节。不做系统调用、不读模块状态、不写日志，单测逐个输入边界取值；
 *   - 状态结构：列表一侧的资源与计数（struct d3d12_marker_list_state，列表对象
 *     只持指针），设备一侧的"不可用"与重试时刻、驱动自有的分页队列
 *     （struct d3d12_marker_device，嵌在设备对象里）。
 *
 * 时间戳的布局：查询池下标 k 对应历史缓冲的第 k 个时间戳。0 是开始（列表进入
 * 录制时写），1 是结束（关闭时写），2 起依次是各个标记。容量 1024 个下标，
 * 因此一张列表最多记 1022 个标记，超出的只计数并写一行原因。
 *
 * 本头不引 Vulkan 与 kmod 的内部头：列表一侧的缓冲、查询池与内存对象都是后端
 * 表交回的不透明指针（void *），分配句柄是核心层的 D3DKMT_HANDLE。
 *
 * 文档：D12-INTG-ETW
 */

#ifndef D3D12_MARKER_H
#define D3D12_MARKER_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;

/* 时间戳下标个数（开始、结束与 1022 个标记）。容量按 PanVK 时间戳查询池的内存
 * 定下：每个下标按子队列各存一份报告并带一个同步对象，1024 个下标在一张列表上
 * 是几十 KiB 量级。 */
#define D3D12_MARKER_TIMESTAMP_SLOTS 1024u

/* 一张列表一次录制最多记下的标记个数（时间戳下标 0、1 留给开始与结束）。 */
#define D3D12_MARKER_CAPACITY (D3D12_MARKER_TIMESTAMP_SLOTS - 2u)

/* 历史缓冲头 16 字节：RenderCbSequence、NumTimestamps、PrivateDataSize 与
 * Reserved 各 4 字节，由 CPU 在提交前写进映射。 */
#define D3D12_MARKER_HEADER_BYTES 16u

/* 每个时间戳在历史缓冲里占 8 字节（内核按 64 位精度格式化）。 */
#define D3D12_MARKER_TIMESTAMP_BYTES 8u

/* 历史缓冲的大小：16 + 8 × 1024 = 8208 字节。走内嵌堆一路时按 64 KiB 取整，
 * 实际分配 65536 字节。 */
#define D3D12_MARKER_BUFFER_BYTES                                            \
   (D3D12_MARKER_HEADER_BYTES +                                              \
    (D3D12_MARKER_TIMESTAMP_BYTES * D3D12_MARKER_TIMESTAMP_SLOTS))

/* 时间戳下标：开始与结束各一个，标记从第一个标记下标起。 */
#define D3D12_MARKER_START_INDEX 0u
#define D3D12_MARKER_END_INDEX 1u
#define D3D12_MARKER_FIRST_MARKER_INDEX 2u

/* 历史缓冲建失败之后多久再试一次（毫秒）。没有 ETW 会话时系统在建分配后回滚，
 * 维护者开始采集之后 1 秒内用上标记；一次失败系统多写一行 triage，1 秒一次把
 * 开销压到可忽略。 */
#define D3D12_MARKER_RETRY_MS 1000u

/* ---- 纯函数 ---------------------------------------------------------------- */

/* 一个标记序列的状态：第一个记下标记的高 32 位、已记下的个数与各项低 32 位。
 * 第一个标记定下高 32 位；同一次录制里高 32 位不同的标记只计数（"无参考"第 10
 * 条）。 */
struct d3d12_marker_state {
   UINT64 high;    /* 第一个记下标记的高 32 位，high_known 为假时无意义 */
   uint32_t count; /* 已记下的标记个数 */
   bool high_known;
   uint32_t low[D3D12_MARKER_CAPACITY]; /* 各项的标记低 32 位 */
};

/* d3d12_marker_record 的三种结果。记下时 *out_index 是这次的时间戳下标。 */
enum d3d12_marker_record_result {
   D3D12_MARKER_RECORDED = 0,      /* 记下：低 32 位进数组，下标 2 + 已记个数 */
   D3D12_MARKER_RECORD_FULL,       /* 已满：已记个数到了容量 */
   D3D12_MARKER_RECORD_HIGH_CHANGED, /* 高位不同：与第一个标记的高 32 位不同 */
};

/* 记一个标记：已满时返回 FULL 且不改状态；第一个标记定下高位并记下；之后的标记
 * 高位与第一个不同时返回 HIGH_CHANGED 且不改状态；否则记下低 32 位、个数加一，
 * 经 *out_index 交出时间戳下标（2 + 记之前已记的个数）。out_index 不得为空。 */
static inline enum d3d12_marker_record_result
d3d12_marker_record(struct d3d12_marker_state *state, UINT64 marker,
                    uint32_t *out_index)
{
   uint32_t high = (uint32_t)(marker >> 32);

   if (state->count >= D3D12_MARKER_CAPACITY)
      return D3D12_MARKER_RECORD_FULL;
   if (state->high_known) {
      if (high != (uint32_t)state->high)
         return D3D12_MARKER_RECORD_HIGH_CHANGED;
   } else {
      state->high = (UINT64)high;
      state->high_known = true;
   }
   *out_index = D3D12_MARKER_FIRST_MARKER_INDEX + state->count;
   state->low[state->count] = (uint32_t)marker;
   state->count++;
   return D3D12_MARKER_RECORDED;
}

/* 到了重试时刻没有：现在不小于不可用截止时刻即为到（相等也算到）。 */
static inline bool
d3d12_marker_retry_due(UINT64 now_ms, UINT64 unavailable_until_ms)
{
   return now_ms >= unavailable_until_ms;
}

/* 历史缓冲头的 16 字节：RenderCbSequence、NumTimestamps（开始、结束与标记的
 * 总数 2 + marker_count）、PrivateDataSize 0、Reserved 0，各 4 字节小端。 */
static inline void
d3d12_marker_header(uint32_t render_cb_sequence, uint32_t marker_count,
                    unsigned char out[D3D12_MARKER_HEADER_BYTES])
{
   uint32_t words[4];

   words[0] = render_cb_sequence;
   words[1] = 2u + marker_count;
   words[2] = 0u;
   words[3] = 0u;
   memcpy(out, words, sizeof(words));
}

/* ---- 列表一侧的资源与计数 -------------------------------------------------- */

/* 一张带 ENABLE_MARKERS 的列表的标记状态。列表对象只持指针，第一次以
 * ENABLE_MARKERS 进入录制时由 d3d12_marker_begin 在堆上分配，销毁时释放。
 *
 * 资源在第一次进入录制时按需建出，之后跟着列表直到销毁；复位只清计数，不重建
 * （模块文档 etw-markers/reference.md"历史缓冲的个数、大小与生命周期"）。
 * active 表示本次录制记标记（带 ENABLE_MARKERS 且适配器判定为开）；history
 * 表示本次录制带历史缓冲（有查询池与缓冲，提交时要交出去）。设备因建分配失败
 * 进入"不可用"期间 active 为真、history 为假，标记只计数、不写时间戳。 */
struct d3d12_marker_list_state {
   struct d3d12_marker_state record; /* 本次录制的标记计数与低位数组 */
   void *query_pool;  /* 后端交回的时间戳查询池；没有时为 NULL */
   void *buffer;      /* 建在历史缓冲分配上的后端缓冲；没有时为 NULL */
   void *heap_mem;    /* 内嵌堆对象的私有内存（d3d12_heap_private_size 个字节） */
   void *map;         /* 历史缓冲分配的 CPU 映射，头的 16 字节写在这里 */
   D3DKMT_HANDLE allocation; /* 核心层分配句柄，提交时交 HistoryBufferArray */
   bool resident;     /* 经核心层回调向运行时驻留过一次（销毁时对称地驱逐） */
   bool active;       /* 本次录制记标记 */
   bool history;      /* 本次录制带历史缓冲 */
   bool full_logged;  /* 这张列表的"已满"原因行写过（每张只写第一次） */
   bool high_logged;  /* 这张列表的"高位不同"原因行写过 */
};

/* ---- 设备一侧的状态 -------------------------------------------------------- */

/* 设备一侧的标记状态：历史缓冲建失败之后设备进入"不可用"，retry_at_ms 之前不再
 * 尝试建（失败一次系统要建一次分配再回滚，并写一行 triage）；重试时刻与不可用
 * 位由几个录制线程同时读写，用原子操作。render_cb_sequence 是下一个要发出的
 * RenderCBSequence（每台设备一个计数，从 1 起、回绕时跳过 0），由提交一侧在提交
 * 锁内取；零值（设备对象刚建出）按 1 起。paging_queue 是驱动自有的分页队列
 * （第一次要为历史缓冲驻留时经核心层的 D3DDDI 回调建，拆设备时销毁），
 * queue_lock 只串行化它的建与拆。设备对象建立时整份清零，零值即未建。 */
struct d3d12_marker_device {
   volatile LONG unavailable;
   UINT64 retry_at_ms; /* 不可用截止时刻，unavailable 为真时有意义 */
   volatile LONG render_cb_sequence; /* 下一个 RenderCBSequence */
   SRWLOCK queue_lock;
   D3DKMT_HANDLE paging_queue;
};

/* 现在（毫秒，自开机起算）。驱动取 GetTickCount64；单测可换成自己的一路，
 * 拨钟验重试时刻。 */
UINT64
d3d12_marker_now_ms(void);

/* 下一个 RenderCBSequence：每台设备一个计数，从 1 起，每次带标记的提交取一个，
 * 回绕（0xFFFFFFFF 之后）跳过 0 直接回到 1；同一次提交的这个值同时写进本次每块
 * 历史缓冲的头与提交数据。几个队列的提交可以并行，取下一次用原子比较交换。
 * 零值（设备对象刚建出）按 1 起。 */
UINT32
d3d12_marker_next_render_cb_sequence(struct d3d12_device *dev);

/* 单测用：换掉时钟函数，传 NULL 恢复 GetTickCount64。 */
void
d3d12_marker_set_clock_for_test(UINT64 (*fn)(void));

/* 列表进入录制（建列表、复位）时调用。statep 是列表对象里那个指针槽。flags 带
 * ENABLE_MARKERS（只有 0x2 不算带）时：
 *   1. 适配器判定为关：写一行原因（只写第一次），不建资源、不记标记；
 *   2. 已有资源：清计数、清高位，cmdbuf 非空时在后端命令缓冲上写开始时间戳；
 *   3. 还没有资源且设备"不可用"、未到重试时刻：不建，本次录制只计数标记；
 *   4. 否则建查询池、内嵌堆（带历史缓冲私有标志）、缓冲并驻留一次；任一步失败
 *      按相反次序拆掉已建的部分、设备进入"不可用"并记下截止时刻，写一行原因
 *      （只写第一次）。
 * 返回本次录制是否记标记（active）。cmdbuf 为空（建列表时还没有命令缓冲）时
 * 不写开始时间戳。调用方在返回时会拿到非空的 *statep（适配器判定为关、内存
 * 不足或尚未带 ENABLE_MARKERS 时可以为空）。 */
bool
d3d12_marker_begin(struct d3d12_marker_list_state **statep,
                   struct d3d12_device *dev, void *list, const char *entry,
                   D3D12DDI_COMMAND_LIST_FLAGS flags, void *cmdbuf);

/* pfnSetMarker：按 d3d12_marker_record 记下标记，有历史缓冲时在后端命令缓冲上
 * 写下标为 2 + 已记个数的时间戳；已满或高位不同时只计数，每张列表第一次写一行
 * 原因。没有历史缓冲（设备"不可用"）时只计数、不写时间戳。写时间戳失败时按
 * 后端失败处理（经 d3d12_cmd_list_backend_failed 报一次）。list 是列表对象指针，
 * 只用于日志与错误回报。 */
void
d3d12_marker_list_marker(struct d3d12_device *dev, void *list,
                         struct d3d12_marker_list_state *state, void *cmdbuf,
                         UINT64 marker);

/* 关闭列表时调用：本次录制带历史缓冲时写下标 1 的结束时间戳、一次复制
 * [0, 2 + 标记数) 到缓冲偏移 16、步长 8，再录一条传输屏障（照 D3D12 时间戳查询
 * 结束的先例）。失败时写一行原因并回后端或后端的缺失码；调用方按后端失败处理。 */
HRESULT
d3d12_marker_list_end(struct d3d12_device *dev, void *list,
                      struct d3d12_marker_list_state *state, void *cmdbuf);

/* 销毁列表时调用：有资源时依次驱逐一次、销毁缓冲、拆内嵌堆、拆查询池，最后
 * 释放状态本身。state 为空时什么也不做。 */
void
d3d12_marker_list_destroy(struct d3d12_device *dev, void *list,
                          struct d3d12_marker_list_state *state);

/* 拆设备时调用：销毁驱动自有的分页队列（建过才有）。 */
void
d3d12_marker_device_finish(struct d3d12_device *dev);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_MARKER_H */
