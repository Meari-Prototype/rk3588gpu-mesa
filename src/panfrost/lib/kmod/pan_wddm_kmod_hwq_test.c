/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UMC-KMOD-HWQ：硬件队列共用部分的 PC 单测（meson test，仅 x64 host）。
 * 用真的 pan_wddm_kmod.c / pan_wddm_kmod_submit.c / pan_kmod.c（链
 * libpankmod_lib），传输层换成下面这张假表：能力查询、建上下文、建拆队列、
 * 经队列提交与队列上的等/信号都记录收到的结构并按用例回值，Escape 什么都不做
 * （DEV_QUERY 的输出区保持 0 = status 0 = 成功）。
 *
 * 覆盖：
 *   1. 建设备时查一次 KMTQAITYPE_WDDM_2_7_CAPS：查成功写结论、每设备只查一次；
 *      HwSchEnabled=1 → 打开，0 → 未打开，查询失败 → 按未打开处理。
 *   2. 未打开时建上下文：结构整块 memcmp 与改动前相同（含 104 字节私有数据
 *      RKG_CTX_PRIV），不建队列。
 *   3. 打开时建上下文：Flags 只多 HwQueueSupported（0x10），其余字节相同；
 *      随后按组建参数的队列数逐条建硬件队列，私有数据是 RKG_HWQ_PRIV，第 i 条
 *      的优先级与环长取 params->queues[i]。
 *   4. 传输没有建队列入口（回调传输本次的形态）：按未打开处理，结构与改动前
 *      逐字节相同。
 *   5. 建队列失败：已建的队列按逆序拆掉，上下文一并拆掉，返回码按失败那一条
 *      的返回码折算；记录表里没有残留。
 *   6. 拆组顺序：按队列序号逆序拆队列、后拆上下文；记录在拆组后查不到。队列
 *      句柄按 64 位保存与传递：假传输回带高 32 位的句柄，建、拆两条路径都断言
 *      原值。
 *   7. 打开时的提交按流的 QueueIndex 选队列，每条队列用自己的进度计数器取号；
 *      队列上的等待广播到组里每一条队列，信号在最后一条队列上先等其余队列的
 *      进度栅栏再到点；汇合等待失败时不再发信号包。输入取开发板组 4107 的
 *      一次提交：5 条流（两条 8 字节、
 *      一条 320 字节的 req_resource 流、VT 1544 字节、fragment 1208 字节）。
 *      系统拒绝一次队列提交（内核实际返回的 0xC0000002，以及 dxgkrnl 自身
 *      参数核对可能返回的 0xC000000D）时该队列的进度计数器不前移，之后的
 *      信号只等已被接受的进度值。次选呈现（带进度值，只用队列 0）被拒时
 *      同样不前移，下一次提交取到同一个号；被接受时才前移。
 *   8. 未打开时提交、GPU 等与 GPU 信号的结构与改动前整块相同（含 336 字节
 *      RKG_SUB_PRIV），指针字段按记录值对齐后 memcmp。
 *
 * 输入按开发板实测值：适配器句柄 0x40000100、设备句柄 0x40000140（kmtsmoke 打开
 * 适配器、建设备后的打印）、上下文句柄 0x40000300（普通链建上下文后的打印）；
 * 能力结构按开发板原值 raw=0x3（HwSchSupported=1、HwSchEnabled=1、
 * HwSchEnabledByDefault=0）。组 4107 第一条硬件队列回填的进度栅栏句柄
 * 1073745280、CPU 地址 0xFFFF8D847D630080、GPU 地址 0x800000000080 是开发板
 * 实测（驱动日志的建队列行）；同一组另两条队列的进度栅栏按同一布局给可区分的
 * 值。队列句柄本身没有在开发板打印，用设想值，带高 32 位仅核对搬运。未打开的两档
 * 能力（raw=0x1、raw=0x0）没有开发板记录，按 SDK 的位定义各输入一遍。
 *
 * 只输出文本，不建窗口，不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：UMC-KMOD-HWQ
 */

#include <errno.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/macros.h"

#include "pan_wddm_fence.h"   /* 未打开时 GPU 等/信号的整结构比对 */
#include "pan_wddm_kmod_priv.h"
#include "pan_wddm_xport.h"

/* 开发板实测的句柄（kmtsmoke 打印） */
#define BOARD_HADAPTER   0x40000100u
#define BOARD_HDEVICE    0x40000140u
#define BOARD_HCONTEXT   0x40000300u
#define BOARD_LUID       0xFB5387u
/* 建组失败用例在调用前给出参填的值：失败返回后出参必须是 0，不能是这个值，
 * 也不能是已拆上下文的句柄 BOARD_HCONTEXT */
#define STALE_HCONTEXT   0xDEADBEEFu

/* 队列回填值：进度栅栏句柄、CPU 地址与 GPU 地址是开发板实测（驱动日志的
 * "create hw queue ... progress fence h 1073745280 cpu FFFF8D847D630080
 * gpu 800000000080"）；队列句柄没有在开发板打印，用设想值。回调侧的队列句柄是
 * 指针宽 HANDLE，假传输交出一个带高 32 位的值，用来证明 64 位保存与传递
 * 不截断（按 32 位截断时 FAKE_HWQUEUE64 的断言会失败） */
#define FAKE_HWQUEUE     0x51u   /* 32 位结构字段（KMT 侧），仅核对搬运 */
#define FAKE_HWQUEUE64   0xFFFF9102F2510051ull
#define FAKE_HFENCE      1073742528u
#define FAKE_FENCE_CPU   ((void *)(uintptr_t)0xFFFF9102F2510040ull)
#define FAKE_FENCE_GPU   0x800000000040ull

/* 组 4107 的三条队列：第一条的进度栅栏是开发板实测值，其余两条按同一布局给
 * 可区分的值；队列句柄用设想值 */
#define FAKE_Q0_HANDLE   0xFFFF8D8400000001ull
#define FAKE_Q1_HANDLE   0xFFFF8D8400000002ull
#define FAKE_Q2_HANDLE   0xFFFF8D8400000003ull
#define BOARD_Q0_FENCE   1073745280u
#define BOARD_Q0_CPU     ((void *)(uintptr_t)0xFFFF8D847D630080ull)
#define BOARD_Q0_GPU     0x800000000080ull
#define FAKE_Q1_FENCE    1073745281u
#define FAKE_Q1_CPU      ((void *)(uintptr_t)0xFFFF8D847D6300C0ull)
#define FAKE_Q1_GPU      0x8000000000C0ull
#define FAKE_Q2_FENCE    1073745282u
#define FAKE_Q2_CPU      ((void *)(uintptr_t)0xFFFF8D847D630100ull)
#define FAKE_Q2_GPU      0x800000000100ull

#define FAKE_MAX_QUEUES  8u
#define FAKE_MAX_CALLS   512u

static struct {
   /* 能力查询 */
   NTSTATUS query_nt;
   uint32_t caps_raw;
   unsigned query_calls;
   D3DKMT_HANDLE query_hadapter;
   UINT query_type;
   UINT query_size;

   /* 建上下文 */
   NTSTATUS create_ctx_nt;
   unsigned create_ctx_calls;
   D3DKMT_CREATECONTEXTVIRTUAL cc;
   uint8_t cc_priv[sizeof(RKG_CTX_PRIV)];
   UINT cc_priv_size;

   /* 建队列：第 idx 次调用的返回码、回填值，以及收到的结构 */
   NTSTATUS create_q_nt[FAKE_MAX_QUEUES];
   unsigned create_q_calls;
   uint64_t q_handle64[FAKE_MAX_QUEUES];
   uint64_t q_fence[FAKE_MAX_QUEUES];
   uint64_t q_cpu[FAKE_MAX_QUEUES];
   uint64_t q_gpu[FAKE_MAX_QUEUES];
   uint64_t cq_hwcontext[FAKE_MAX_QUEUES];
   D3DKMT_CREATEHWQUEUE cq[FAKE_MAX_QUEUES];
   uint8_t cq_priv[FAKE_MAX_QUEUES][sizeof(RKG_HWQ_PRIV)];
   UINT cq_priv_size[FAKE_MAX_QUEUES];
   uint64_t created_q[FAKE_MAX_CALLS];   /* 第 idx 次建队列交出的 64 位句柄 */

   /* 拆队列：按调用顺序记句柄，另记返回码 */
   NTSTATUS destroy_q_nt;
   unsigned destroy_q_calls;
   uint64_t destroyed_q[FAKE_MAX_CALLS];

   /* 拆上下文 */
   unsigned destroy_ctx_calls;
   D3DKMT_HANDLE destroyed_ctx;

   /* 打开时的队列提交：按调用顺序记队列句柄、结构、私有数据 */
   NTSTATUS submit_q_nt;
   unsigned submit_q_calls;
   uint64_t submit_q_hwqueue[FAKE_MAX_CALLS];
   D3DKMT_SUBMITCOMMANDTOHWQUEUE submit_q_args[FAKE_MAX_CALLS];
   uint8_t submit_q_priv[FAKE_MAX_CALLS][sizeof(RKG_SUB_PRIV)];
   UINT submit_q_priv_size[FAKE_MAX_CALLS];

   /* 打开时的队列等待 */
   NTSTATUS wait_q_nt;
   unsigned wait_q_calls;
   uint64_t wait_q_hwqueue[FAKE_MAX_CALLS];
   D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE wait_q_args[FAKE_MAX_CALLS];
   D3DKMT_HANDLE wait_q_objects[FAKE_MAX_CALLS][8];
   uint64_t wait_q_values[FAKE_MAX_CALLS][8];
   UINT wait_q_count[FAKE_MAX_CALLS];

   /* 打开时的队列信号 */
   NTSTATUS signal_q_nt;
   unsigned signal_q_calls;
   uint64_t signal_q_hwqueue[FAKE_MAX_CALLS];
   D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE signal_q_args[FAKE_MAX_CALLS];
   D3DKMT_HANDLE signal_q_object[FAKE_MAX_CALLS];
   uint64_t signal_q_value[FAKE_MAX_CALLS];
   /* 每一次调用收到的完整对象表（倒回重试用例核"重发的表与值不变"） */
   UINT signal_q_count[FAKE_MAX_CALLS];
   D3DKMT_HANDLE signal_q_objects[FAKE_MAX_CALLS][4];
   uint64_t signal_q_values[FAKE_MAX_CALLS][4];
   /* 前 signal_q_fail_calls 次调用回 signal_q_nt，之后回 0（造"第一次被拒、
    * 重发成功"的序列；0 = 从不拒绝） */
   unsigned signal_q_fail_calls;

   /* 调用顺序：Q = 建队列，x = 拆队列，C = 拆上下文，
    * s = 经队列提交，W = 队列等待，S = 队列信号 */
   char order[FAKE_MAX_CALLS];
   unsigned order_len;

   /* 未打开的提交、GPU 等与 GPU 信号：记录收到的完整结构（整块比对用）。
    * GPU 信号是二版结构，上下文经广播数组携带 */
   unsigned submit_calls, wait_gpu_calls, signal_gpu_calls;
   D3DKMT_SUBMITCOMMAND sc;
   uint8_t sc_priv[sizeof(RKG_SUB_PRIV)];
   UINT sc_priv_size;
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wg;
   NTSTATUS wait_gpu_nt;
   unsigned wait_gpu_fail_calls;
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sg;
   /* 未打开时 GPU 信号的逐次记录（倒回重试用例核对象表与值） */
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sg_calls[FAKE_MAX_CALLS];
   D3DKMT_HANDLE sg_objects[FAKE_MAX_CALLS][4];
   uint64_t sg_values[FAKE_MAX_CALLS][4];
   NTSTATUS signal_gpu_nt;
   unsigned signal_gpu_fail_calls;
} fake;

static void
note(const char c)
{
   if (fake.order_len < sizeof(fake.order) - 1)
      fake.order[fake.order_len++] = c;
}

static void
fake_reset(void)
{
   memset(&fake, 0, sizeof(fake));
   fake.query_nt = 0;
   fake.create_ctx_nt = 0;
   fake.destroy_q_nt = 0;
   /* 打开：开发板实测原始值 0x3（HwSchSupported、HwSchEnabled 置位，
    * HwSchEnabledByDefault 为 0）；"未打开"用例改这一项 */
   fake.caps_raw = 0x3u;

   /* 单队列用例的默认回填值（开发板实测）；多队列用例用
    * fake_group4107_queues 覆盖前三条 */
   fake.q_handle64[0] = FAKE_HWQUEUE64;
   fake.q_fence[0] = FAKE_HFENCE;
   fake.q_cpu[0] = (uint64_t)(uintptr_t)FAKE_FENCE_CPU;
   fake.q_gpu[0] = FAKE_FENCE_GPU;
   for (unsigned i = 1; i < FAKE_MAX_QUEUES; i++) {
      fake.q_handle64[i] = FAKE_HWQUEUE64 + i;
      fake.q_fence[i] = FAKE_HFENCE + i;
      fake.q_cpu[i] = (uint64_t)(uintptr_t)FAKE_FENCE_CPU + (uint64_t)i * 0x40;
      fake.q_gpu[i] = FAKE_FENCE_GPU + (uint64_t)i * 4;
   }
}

/* 组 4107 的三条队列（开发板实测的进度栅栏与设想句柄） */
static void
fake_group4107_queues(void)
{
   fake.q_handle64[0] = FAKE_Q0_HANDLE;
   fake.q_handle64[1] = FAKE_Q1_HANDLE;
   fake.q_handle64[2] = FAKE_Q2_HANDLE;
   fake.q_fence[0] = BOARD_Q0_FENCE;
   fake.q_fence[1] = FAKE_Q1_FENCE;
   fake.q_fence[2] = FAKE_Q2_FENCE;
   fake.q_cpu[0] = (uint64_t)(uintptr_t)BOARD_Q0_CPU;
   fake.q_cpu[1] = (uint64_t)(uintptr_t)FAKE_Q1_CPU;
   fake.q_cpu[2] = (uint64_t)(uintptr_t)FAKE_Q2_CPU;
   fake.q_gpu[0] = BOARD_Q0_GPU;
   fake.q_gpu[1] = FAKE_Q1_GPU;
   fake.q_gpu[2] = FAKE_Q2_GPU;
}

/* 第 idx 次建队列的回填值：前 FAKE_MAX_QUEUES 次取表，之后按同一布局推导，
 * 让"记录表满"一类用例能建几百条队列 */
static uint64_t
q_handle_at(unsigned idx)
{
   return idx < FAKE_MAX_QUEUES ? fake.q_handle64[idx]
                                : FAKE_HWQUEUE64 + idx;
}

static uint64_t
q_fence_at(unsigned idx)
{
   return idx < FAKE_MAX_QUEUES ? fake.q_fence[idx] : (uint64_t)FAKE_HFENCE + idx;
}

static uint64_t
q_cpu_at(unsigned idx)
{
   return idx < FAKE_MAX_QUEUES ? fake.q_cpu[idx]
                                : (uint64_t)(uintptr_t)FAKE_FENCE_CPU +
                                     (uint64_t)idx * 0x40;
}

static uint64_t
q_gpu_at(unsigned idx)
{
   return idx < FAKE_MAX_QUEUES ? fake.q_gpu[idx]
                                : FAKE_FENCE_GPU + (uint64_t)idx * 4;
}

static NTSTATUS
fake_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   (void)ctx;
   (void)args;
   (void)hcontext;
   /* DEV_QUERY 的信封与输出区保持 0：status 0，props 全 0 */
   return 0;
}

static NTSTATUS
fake_query_adapter_info(void *ctx, D3DKMT_QUERYADAPTERINFO *args)
{
   (void)ctx;

   fake.query_calls++;
   fake.query_hadapter = args->hAdapter;
   fake.query_type = args->Type;
   fake.query_size = args->PrivateDriverDataSize;
   if (fake.query_nt != 0)
      return fake.query_nt;

   if (args->pPrivateDriverData && args->PrivateDriverDataSize >= 4)
      memcpy(args->pPrivateDriverData, &fake.caps_raw, sizeof(uint32_t));
   return 0;
}

static NTSTATUS
fake_create_context_virtual(void *ctx, D3DKMT_CREATECONTEXTVIRTUAL *args,
                            uint64_t *out_hcontext)
{
   (void)ctx;

   fake.create_ctx_calls++;
   if (fake.create_ctx_nt == 0)
      args->hContext = BOARD_HCONTEXT;
   /* 复制在回填 hContext 之后：记录的是调用返回时调用方看到的结构 */
   fake.cc = *args;
   fake.cc_priv_size = args->PrivateDriverDataSize;
   if (args->pPrivateDriverData && args->PrivateDriverDataSize <= sizeof(fake.cc_priv))
      memcpy(fake.cc_priv, args->pPrivateDriverData, args->PrivateDriverDataSize);

   if (fake.create_ctx_nt != 0) {
      *out_hcontext = 0;
      return fake.create_ctx_nt;
   }
   *out_hcontext = BOARD_HCONTEXT;
   return 0;
}

static NTSTATUS
fake_destroy_context(void *ctx, uint64_t hcontext)
{
   (void)ctx;

   fake.destroy_ctx_calls++;
   fake.destroyed_ctx = (D3DKMT_HANDLE)hcontext;
   note('C');
   return 0;
}

static NTSTATUS
fake_create_hw_queue(void *ctx, D3DKMT_CREATEHWQUEUE *args,
                     uint64_t hhwcontext, uint64_t *out_hhwqueue)
{
   (void)ctx;

   unsigned idx = fake.create_q_calls++;

   note('Q');
   /* 传输按参数填 hHwContext（调用方不再写 32 位句柄） */
   args->hHwContext = (D3DKMT_HANDLE)hhwcontext;
   if (idx < FAKE_MAX_QUEUES) {
      fake.cq_hwcontext[idx] = hhwcontext;
      fake.cq[idx] = *args;
      fake.cq_priv_size[idx] = args->PrivateDriverDataSize;
      if (args->pPrivateDriverData &&
          args->PrivateDriverDataSize <= sizeof(fake.cq_priv[idx]))
         memcpy(fake.cq_priv[idx], args->pPrivateDriverData,
                args->PrivateDriverDataSize);
   }

   if (idx < FAKE_MAX_QUEUES && fake.create_q_nt[idx] != 0)
      return fake.create_q_nt[idx];

   args->hHwQueue = (D3DKMT_HANDLE)q_handle_at(idx);
   args->hHwQueueProgressFence = (D3DKMT_HANDLE)q_fence_at(idx);
   args->HwQueueProgressFenceCPUVirtualAddress =
      (void *)(uintptr_t)q_cpu_at(idx);
   args->HwQueueProgressFenceGPUVirtualAddress = q_gpu_at(idx);
   if (idx < FAKE_MAX_CALLS)
      fake.created_q[idx] = q_handle_at(idx);
   /* 回填的队列句柄按 64 位交出：回调侧的 HANDLE 是指针宽 */
   *out_hhwqueue = q_handle_at(idx);
   return 0;
}

static NTSTATUS
fake_destroy_hw_queue(void *ctx, uint64_t hhwqueue)
{
   (void)ctx;

   note('x');
   if (fake.destroy_q_calls < FAKE_MAX_CALLS)
      fake.destroyed_q[fake.destroy_q_calls] = hhwqueue;
   fake.destroy_q_calls++;
   return fake.destroy_q_nt;
}

static NTSTATUS
fake_submit_hwq(void *ctx, D3DKMT_SUBMITCOMMANDTOHWQUEUE *args,
                uint64_t hhwqueue)
{
   (void)ctx;

   unsigned idx = fake.submit_q_calls++;

   note('s');
   args->hHwQueue = (D3DKMT_HANDLE)hhwqueue;
   if (idx < FAKE_MAX_CALLS) {
      fake.submit_q_hwqueue[idx] = hhwqueue;
      fake.submit_q_args[idx] = *args;
      fake.submit_q_priv_size[idx] = args->PrivateDriverDataSize;
      if (args->pPrivateDriverData &&
          args->PrivateDriverDataSize <= sizeof(fake.submit_q_priv[idx]))
         memcpy(fake.submit_q_priv[idx], args->pPrivateDriverData,
                args->PrivateDriverDataSize);
   }
   return fake.submit_q_nt;
}

static NTSTATUS
fake_wait_hwq(void *ctx, D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE *args,
              uint64_t hhwqueue)
{
   (void)ctx;

   unsigned idx = fake.wait_q_calls++;

   note('W');
   args->hHwQueue = (D3DKMT_HANDLE)hhwqueue;
   if (idx < FAKE_MAX_CALLS) {
      fake.wait_q_hwqueue[idx] = hhwqueue;
      fake.wait_q_args[idx] = *args;
      fake.wait_q_count[idx] = args->ObjectCount;
      for (UINT i = 0; i < args->ObjectCount && i < 8; i++) {
         fake.wait_q_objects[idx][i] = args->ObjectHandleArray[i];
         fake.wait_q_values[idx][i] = args->FenceValueArray[i];
      }
   }
   return fake.wait_q_nt;
}

static NTSTATUS
fake_signal_hwq(void *ctx, D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE *args,
                uint64_t hhwqueue)
{
   (void)ctx;

   unsigned idx = fake.signal_q_calls++;

   note('S');
   if (args->BroadcastHwQueueArray != NULL && args->BroadcastHwQueueCount > 0)
      ((D3DKMT_HANDLE *)(uintptr_t)args->BroadcastHwQueueArray)[0] =
         (D3DKMT_HANDLE)hhwqueue;
   if (idx < FAKE_MAX_CALLS) {
      fake.signal_q_hwqueue[idx] = hhwqueue;
      fake.signal_q_args[idx] = *args;
      fake.signal_q_object[idx] =
         args->ObjectCount > 0 ? args->ObjectHandleArray[0] : 0;
      fake.signal_q_value[idx] =
         args->ObjectCount > 0 ? args->FenceValueArray[0] : 0;
      fake.signal_q_count[idx] = args->ObjectCount;
      for (UINT i = 0; i < args->ObjectCount && i < 4; i++) {
         fake.signal_q_objects[idx][i] = args->ObjectHandleArray[i];
         fake.signal_q_values[idx][i] = args->FenceValueArray[i];
      }
   }
   /* 前 N 次按用例给的返回码拒绝，之后受理（"重发一次就过"的序列） */
   if (idx < fake.signal_q_fail_calls)
      return fake.signal_q_nt;
   return 0;
}

/* 未打开时的三个调用：按 KMT 传输的做法填 hContext / 广播上下文后再记录，
 * 后续与按改动前填法重建的结构整块比对 */
static NTSTATUS
fake_submit_command(void *ctx, D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext)
{
   (void)ctx;

   fake.submit_calls++;
   args->BroadcastContextCount = 1;
   args->BroadcastContext[0] = (D3DKMT_HANDLE)hcontext;
   fake.sc = *args;
   fake.sc_priv_size = args->PrivateDriverDataSize;
   if (args->pPrivateDriverData != NULL &&
       args->PrivateDriverDataSize <= sizeof(fake.sc_priv))
      memcpy(fake.sc_priv, args->pPrivateDriverData, args->PrivateDriverDataSize);
   return 0;
}

static NTSTATUS
fake_wait_gpu(void *ctx, D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *args,
              uint64_t hcontext)
{
   (void)ctx;

   unsigned idx = fake.wait_gpu_calls++;

   args->hContext = (D3DKMT_HANDLE)hcontext;
   fake.wg = *args;
   if (idx < fake.wait_gpu_fail_calls)
      return fake.wait_gpu_nt;
   return 0;
}

static NTSTATUS
fake_signal_gpu(void *ctx, D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args,
                uint64_t hcontext)
{
   (void)ctx;

   unsigned idx = fake.signal_gpu_calls++;

   /* 二版结构没有 hContext 字段：照 KMT 传输的填法把上下文写进广播数组第 0 项 */
   if (args->BroadcastContextArray != NULL && args->BroadcastContextCount > 0)
      ((D3DKMT_HANDLE *)(uintptr_t)args->BroadcastContextArray)[0] =
         (D3DKMT_HANDLE)hcontext;
   fake.sg = *args;
   if (idx < FAKE_MAX_CALLS) {
      fake.sg_calls[idx] = *args;
      for (UINT i = 0; i < args->ObjectCount && i < 4; i++)
         fake.sg_objects[idx][i] = args->ObjectHandleArray[i];
      /* 旧式栅栏的信号填 union 的标量 FenceValue，不是数组指针（值很小、
       * 不是可解引用的地址），只有监视栅栏的路径才记账值 */
      if (args->MonitoredFenceValueArray != NULL &&
          (uintptr_t)args->MonitoredFenceValueArray >= 0x10000u) {
         for (UINT i = 0; i < args->ObjectCount && i < 4; i++)
            fake.sg_values[idx][i] = args->MonitoredFenceValueArray[i];
      }
   }
   /* 前 N 次按用例给的返回码拒绝，之后受理 */
   if (idx < fake.signal_gpu_fail_calls)
      return fake.signal_gpu_nt;
   return 0;
}

static struct pan_wddm_xport xp;

static void *
test_zalloc(const struct pan_kmod_allocator *a, size_t size, bool transient)
{
   (void)a;
   (void)transient;
   return calloc(1, size);
}

static void
test_free(const struct pan_kmod_allocator *a, void *ptr)
{
   (void)a;
   free(ptr);
}

static const struct pan_kmod_allocator test_allocator = {
   .zalloc = test_zalloc,
   .free = test_free,
};

/* 直调 D3DKMT 路径的传输形态：能力查询、硬件队列三项、打开时 GPU 等与信号的
 * 两项，以及队列上的等/信号（未打开的用例经上下文入口，另要 submit_command 与
 * 等/信号） */
static void
xp_fill(void)
{
   memset(&xp, 0, sizeof(xp));
   xp.escape = fake_escape;
   xp.query_adapter_info = fake_query_adapter_info;
   xp.create_context_virtual = fake_create_context_virtual;
   xp.destroy_context = fake_destroy_context;
   xp.submit_command = fake_submit_command;
   xp.wait_for_synchronization_object_from_gpu = fake_wait_gpu;
   xp.signal_synchronization_object_from_gpu = fake_signal_gpu;
   xp.create_hw_queue = fake_create_hw_queue;
   xp.destroy_hw_queue = fake_destroy_hw_queue;
   xp.submit_command_to_hw_queue = fake_submit_hwq;
   xp.submit_wait_for_sync_objects_to_hw_queue = fake_wait_hwq;
   xp.submit_signal_sync_objects_to_hw_queue = fake_signal_hwq;
}

static struct pan_kmod_dev *
make_dev(void)
{
   return pan_wddm_kmod_dev_create_with_xport(&xp, NULL, BOARD_HADAPTER,
                                              BOARD_HDEVICE, BOARD_LUID, 0,
                                              &test_allocator);
}

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 日志抓取（mesa 的文件 logger 写 stderr，util/log.c）：把 fd 2 换到临时文件。
 * 诊断挂表的"还在等"补写与失败行只走标准错误，抓下来按字段核对。 */
static FILE *cap_file;
static int cap_saved_fd = -1;
static char cap_buf[16384];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      fprintf(stdout, "log capture setup failed\n");
      exit(1);
   }
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;
   return cap_buf;
}

static bool
cap_has(const char *s)
{
   return strstr(cap_buf, s) != NULL;
}

/* 同一段文本在抓到的日志里出现的次数 */
static unsigned
cap_count(const char *s)
{
   unsigned n = 0;
   const char *p = cap_buf;

   while ((p = strstr(p, s)) != NULL) {
      n++;
      p += strlen(s);
   }
   return n;
}

/* 次选呈现的假回调：记下 kmod 交来的队列句柄与进度值，按用例回 0（系统接受）
 * 或拒绝码 */
struct present_probe {
   int32_t ret;
   unsigned calls;
   uint64_t hwqueue;
   uint64_t progress;
};

static int32_t
probe_present(void *arg, uint64_t hhwqueue, uint64_t progress)
{
   struct present_probe *p = arg;

   p->calls++;
   p->hwqueue = hhwqueue;
   p->progress = progress;
   return p->ret;
}

/* 组建参数：打上能区分传递路径的值 */
static struct pan_wddm_group_params
group_params(void)
{
   struct pan_wddm_group_params p;

   memset(&p, 0, sizeof(p));
   p.group_priority = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;
   p.queue_count = 1;
   p.queues[0].priority = 1;
   p.queues[0].ringbuf_size = 0x10000;
   p.compute_mask = 0x3;
   p.fragment_mask = 0x1;
   p.tiler_mask = 0x1;
   p.max_compute_cores = 2;
   p.max_fragment_cores = 1;
   p.max_tiler_cores = 1;
   return p;
}

/* 改动前的 D3DKMT_CREATECONTEXTVIRTUAL（Flags.Value = 0），用于整结构比对 */
static void
fill_old_cc(D3DKMT_CREATECONTEXTVIRTUAL *cc, const struct pan_wddm_group_params *p,
            void *priv, D3DKMT_HANDLE hcontext)
{
   memset(cc, 0, sizeof(*cc));
   cc->hDevice = BOARD_HDEVICE;
   cc->NodeOrdinal = 0;
   cc->EngineAffinity = 1;
   cc->Flags.Value = 0;
   cc->pPrivateDriverData = priv;
   cc->PrivateDriverDataSize = (UINT)sizeof(RKG_CTX_PRIV);
   cc->ClientHint = D3DKMT_CLIENTHINT_UNKNOWN;
   cc->hContext = hcontext;
   (void)p;
}

static void
fill_old_ctx_priv(RKG_CTX_PRIV *priv, const struct pan_wddm_group_params *p)
{
   memset(priv, 0, sizeof(*priv));
   priv->Magic = RKG_CTX_PRIV_MAGIC;
   priv->Version = (uint16_t)RKG_CTX_PRIV_VERSION;
   priv->GroupPriority = RKG_CTX_PRIO_MEDIUM;
   priv->MaxCompute = (uint8_t)p->max_compute_cores;
   priv->MaxFragment = (uint8_t)p->max_fragment_cores;
   priv->MaxTiler = (uint8_t)p->max_tiler_cores;
   priv->QueueCount = (uint8_t)p->queue_count;
   priv->ComputeMask = p->compute_mask;
   priv->FragmentMask = p->fragment_mask;
   priv->TilerMask = p->tiler_mask;
   for (uint32_t i = 0; i < p->queue_count; i++) {
      priv->Queues[i].Priority = (uint8_t)p->queues[i].priority;
      priv->Queues[i].RingSize = p->queues[i].ringbuf_size;
   }
}

/* 改动前的 RKG_SUB_PRIV（一条子队列），用于未打开提交的整块比对 */
static void
fill_old_sub_priv(RKG_SUB_PRIV *priv, const struct pan_wddm_queue_stream *s)
{
   memset(priv, 0, sizeof(*priv));
   priv->Magic = RKG_SUB_PRIV_MAGIC;
   priv->Version = (uint16_t)RKG_SUB_PRIV_VERSION;
   priv->QueueCount = 1;
   priv->Queues[0].QueueIndex = (uint8_t)s->queue_index;
   priv->Queues[0].LatestFlush = 0;
   priv->Queues[0].StreamAddr = s->stream_addr;
   priv->Queues[0].StreamSize = s->stream_size;
}

/* 未打开：结构与改动前整块相同（指针字段按记录值对齐后 memcmp，私有数据
 * 单独整块比对） */
static void
check_unchanged_create(const struct pan_wddm_group_params *p)
{
   D3DKMT_CREATECONTEXTVIRTUAL want;
   RKG_CTX_PRIV want_priv;

   fill_old_cc(&want, p, fake.cc.pPrivateDriverData, BOARD_HCONTEXT);
   CHECK(memcmp(&want, &fake.cc, sizeof(want)) == 0);
   CHECK(fake.cc_priv_size == sizeof(RKG_CTX_PRIV));
   fill_old_ctx_priv(&want_priv, p);
   CHECK(memcmp(&want_priv, fake.cc_priv, sizeof(want_priv)) == 0);
}

int
main(void)
{
   struct pan_wddm_group_params params = group_params();
   struct pan_kmod_dev *dev;
   struct pan_wddm_kmod_dev *wdev;
   struct pan_wddm_hwq_rec *rec;
   uint32_t hctx = 0;

   /* 诊断日志的门槛在第一次 fence 调用时缓存（fence_trace_on），这里在第一次
    * fence 调用之前打开；只多写日志，不改选路与调用。 */
   _putenv_s("PAN_WDDM_SYNC_TRACE", "1");

   /* ---- 1. 能力查询：打开（HwSchSupported|HwSchEnabled|
    *    HwSchEnabledByDefault = 0x7），每设备查一次 ---- */
   fake_reset();
   xp_fill();
   dev = make_dev();
   CHECK(dev != NULL);
   if (!dev)
      return 1;
   wdev = to_wddm_dev(dev);
   CHECK(fake.query_calls == 1);
   CHECK(fake.query_hadapter == BOARD_HADAPTER);
   CHECK(fake.query_type == KMTQAITYPE_WDDM_2_7_CAPS);
   CHECK(fake.query_size == sizeof(D3DKMT_WDDM_2_7_CAPS));
   CHECK(pan_wddm_kmod_hw_sch_state(wdev) == PAN_WDDM_HW_SCH_ENABLED);

   /* ---- 2. 打开时建上下文：只多 HwQueueSupported，其余字节与改动前相同；
    *    随后按队列数建一条队列 ---- */
   CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);
   CHECK(fake.create_ctx_calls == 1);
   CHECK(fake.cc.Flags.Value == 0x10);
   {
      D3DKMT_CREATECONTEXTVIRTUAL want;
      RKG_CTX_PRIV want_priv;

      fill_old_cc(&want, &params, fake.cc.pPrivateDriverData, BOARD_HCONTEXT);
      want.Flags.Value = 0x10;
      CHECK(memcmp(&want, &fake.cc, sizeof(want)) == 0);
      fill_old_ctx_priv(&want_priv, &params);
      CHECK(fake.cc_priv_size == sizeof(RKG_CTX_PRIV));
      CHECK(memcmp(&want_priv, fake.cc_priv, sizeof(want_priv)) == 0);
   }
   CHECK(hctx == (uint32_t)BOARD_HCONTEXT);
   CHECK(fake.create_q_calls == 1);
   CHECK(fake.cq_hwcontext[0] == (uint64_t)BOARD_HCONTEXT);
   CHECK(fake.cq[0].hHwContext == (D3DKMT_HANDLE)BOARD_HCONTEXT);
   CHECK(fake.cq[0].Flags.Value == 0);
   CHECK(fake.cq[0].PrivateDriverDataSize == sizeof(RKG_HWQ_PRIV));
   CHECK(fake.cq_priv_size[0] == sizeof(RKG_HWQ_PRIV));
   {
      RKG_HWQ_PRIV qp;

      memcpy(&qp, fake.cq_priv[0], sizeof(qp));
      CHECK(qp.Magic == RKG_HWQ_PRIV_MAGIC);
      CHECK(qp.Version == (uint16_t)RKG_HWQ_PRIV_VERSION);
      CHECK(qp.Flags == 0);
      CHECK(qp.Priority == (uint8_t)params.queues[0].priority);
      CHECK(qp.RingSize == params.queues[0].ringbuf_size);
   }

   /* 记录：队列、栅栏、两个地址都按建队列的回填保存 */
   rec = pan_wddm_kmod_hwq_lookup(wdev, hctx);
   CHECK(rec != NULL);
   if (rec) {
      CHECK(rec->created);
      CHECK(rec->queue_count == 1);
      /* 假传输交出的 64 位句柄原样进记录：按 32 位截断时这一条失败 */
      CHECK(rec->queues[0].hwqueue == FAKE_HWQUEUE64);
      CHECK(rec->queues[0].progress_fence == FAKE_HFENCE);
      CHECK(rec->queues[0].fence_cpu_va == (uint64_t)(uintptr_t)FAKE_FENCE_CPU);
      CHECK(rec->queues[0].fence_gpu_va == FAKE_FENCE_GPU);
      CHECK(rec->queues[0].progress == 0);
   }
   CHECK(!pan_wddm_kmod_hwq_lookup(wdev, hctx + 1));
   CHECK(!pan_wddm_kmod_hwq_lookup(wdev, 0));

   /* ---- 3. 拆组：先拆队列、后拆上下文 ---- */
   pan_wddm_kmod_group_destroy(dev, hctx);
   CHECK(fake.destroy_q_calls == 1);
   /* 拆队列收到的句柄也是 64 位原值：按 32 位截断时这一条失败 */
   CHECK(fake.destroyed_q[0] == FAKE_HWQUEUE64);
   CHECK(fake.destroy_ctx_calls == 1);
   CHECK(fake.destroyed_ctx == (D3DKMT_HANDLE)BOARD_HCONTEXT);
   CHECK(fake.order_len == 3 && fake.order[0] == 'Q' && fake.order[1] == 'x' &&
         fake.order[2] == 'C');
   /* 一轮建拆之后没有拆失败：拆队列走成功路径的传输不增加 destroy 失败计数
    * （D3D12 核心层建出的队列“不销毁”同样返回成功，见 d12_destroy_hw_queue） */
   CHECK(wdev->hwq_destroy_fail_calls == 0);
   CHECK(!pan_wddm_kmod_hwq_lookup(wdev, hctx));
   pan_kmod_dev_destroy(dev);

   /* ---- 3b. 传输真的拒绝拆队列时仍然计数：旧式回落路径（或 KMT 传输）的
    *    拆失败不是“生命周期归运行时”那一类，照旧计入 destroy 失败 ---- */
   fake_reset();
   dev = make_dev();
   CHECK(dev != NULL);
   if (dev) {
      wdev = to_wddm_dev(dev);
      hctx = 0;
      CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);
      fake.destroy_q_nt = (NTSTATUS)0xC000000DL;
      pan_wddm_kmod_group_destroy(dev, hctx);
      CHECK(fake.destroy_q_calls == 1);
      CHECK(wdev->hwq_destroy_fail_calls == 1);
      pan_kmod_dev_destroy(dev);
   }

   /* ---- 4. 能力查询失败：按未打开处理，建上下文不带标志、不建队列 ---- */
   fake_reset();
   fake.query_nt = (NTSTATUS)0xC0000001L;
   dev = make_dev();
   CHECK(dev && pan_wddm_kmod_hw_sch_state(to_wddm_dev(dev)) ==
                  PAN_WDDM_HW_SCH_DISABLED);
   fake.create_ctx_calls = 0;
   hctx = 0;
   CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);
   CHECK(fake.create_ctx_calls == 1 && fake.create_q_calls == 0);
   check_unchanged_create(&params);
   pan_wddm_kmod_group_destroy(dev, hctx);
   CHECK(fake.destroy_q_calls == 0 && fake.destroy_ctx_calls == 1);
   pan_kmod_dev_destroy(dev);

   /* ---- 5. 系统没有打开：能力两档（HwSchSupported=1、HwSchEnabled=0 与
    *    两位都为 0）都按未打开处理 ---- */
   static const uint32_t disabled_raw[] = { 0x1u, 0x0u };

   for (unsigned i = 0; i < ARRAY_SIZE(disabled_raw); i++) {
      fake_reset();
      fake.caps_raw = disabled_raw[i];
      dev = make_dev();
      CHECK(dev && pan_wddm_kmod_hw_sch_state(to_wddm_dev(dev)) ==
                     PAN_WDDM_HW_SCH_DISABLED);
      if (!dev)
         continue;
      fake.create_ctx_calls = 0;
      hctx = 0;
      CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);
      CHECK(fake.create_ctx_calls == 1 && fake.create_q_calls == 0);
      check_unchanged_create(&params);
      pan_wddm_kmod_group_destroy(dev, hctx);
      CHECK(fake.destroy_q_calls == 0 && fake.destroy_ctx_calls == 1);
      pan_kmod_dev_destroy(dev);
   }

   /* ---- 6. 传输没有建队列入口（回调传输本次的形态）：设备结论即使是打开，
    *    也按未打开处理 ---- */
   fake_reset();
   dev = make_dev();
   CHECK(dev && pan_wddm_kmod_hw_sch_state(to_wddm_dev(dev)) ==
                  PAN_WDDM_HW_SCH_ENABLED);
   xp.create_hw_queue = NULL;   /* dev 持有 &xp，改这一项即改它的传输 */
   fake.create_ctx_calls = 0;
   hctx = 0;
   CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);
   CHECK(fake.create_ctx_calls == 1 && fake.create_q_calls == 0);
   check_unchanged_create(&params);
   pan_wddm_kmod_group_destroy(dev, hctx);
   CHECK(fake.destroy_q_calls == 0 && fake.destroy_ctx_calls == 1);
   pan_kmod_dev_destroy(dev);
   xp_fill();

   /* ---- 7. 建队列失败：上下文一并拆掉，返回码按建队列的返回码折算 ---- */
   fake_reset();
   dev = make_dev();
   CHECK(dev != NULL);
   fake.create_q_nt[0] = (NTSTATUS)0xC0000022L;   /* STATUS_ACCESS_DENIED */
   fake.create_ctx_calls = 0;
   hctx = STALE_HCONTEXT;
   CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == -EACCES);
   CHECK(hctx == 0);   /* 失败时出参清零，不留已拆上下文的句柄 */
   CHECK(fake.create_ctx_calls == 1 && fake.create_q_calls == 1);
   CHECK(fake.destroy_ctx_calls == 1);
   CHECK(fake.destroyed_ctx == (D3DKMT_HANDLE)BOARD_HCONTEXT);
   CHECK(fake.order_len == 2 && fake.order[0] == 'Q' && fake.order[1] == 'C');
   CHECK(!pan_wddm_kmod_hwq_lookup(to_wddm_dev(dev), (uint32_t)BOARD_HCONTEXT));
   pan_kmod_dev_destroy(dev);

   /* ---- 8. 建队列回 STATUS_DEVICE_REMOVED → -ENODEV，同样拆上下文 ---- */
   fake_reset();
   dev = make_dev();
   CHECK(dev != NULL);
   fake.create_q_nt[0] = (NTSTATUS)0xC00002B6L;
   hctx = STALE_HCONTEXT;
   CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == -ENODEV);
   CHECK(hctx == 0);
   CHECK(fake.destroy_ctx_calls == 1);
   CHECK(!pan_wddm_kmod_hwq_lookup(to_wddm_dev(dev), (uint32_t)BOARD_HCONTEXT));
   pan_kmod_dev_destroy(dev);

   /* ---- 9. 记录表满（单队列）：第 65 个组的队列建成后因表满被拆，先队列
    *    后上下文 ---- */
   fake_reset();
   dev = make_dev();
   CHECK(dev != NULL);
   if (dev) {
      for (unsigned i = 0; i < PAN_WDDM_MAX_HW_QUEUES; i++)
         CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);

      fake.order_len = 0;
      fake.destroy_q_calls = 0;
      hctx = STALE_HCONTEXT;
      CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == -1);
      CHECK(hctx == 0);
      CHECK(fake.order_len == 3 && fake.order[0] == 'Q' &&
            fake.order[1] == 'x' && fake.order[2] == 'C');
      CHECK(fake.destroy_q_calls == 1);
      CHECK(fake.destroyed_q[0] == q_handle_at(PAN_WDDM_MAX_HW_QUEUES));

      /* 前 64 个组仍在；全部拆除后记录表为空 */
      for (unsigned i = 0; i < PAN_WDDM_MAX_HW_QUEUES; i++)
         pan_wddm_kmod_group_destroy(dev, (uint32_t)BOARD_HCONTEXT);
      CHECK(!pan_wddm_kmod_hwq_lookup(to_wddm_dev(dev),
                                      (uint32_t)BOARD_HCONTEXT));
      pan_kmod_dev_destroy(dev);
   }

   /* ---- 10. 组 4107 的三条硬件队列：建三条、逐条私有数据、三条记录 ---- */
   {
      struct pan_wddm_group_params gp3 = group_params();

      gp3.queue_count = 3;
      for (unsigned i = 0; i < 3; i++) {
         gp3.queues[i].priority = 1;
         gp3.queues[i].ringbuf_size = 0x10000;
      }

      fake_reset();
      fake_group4107_queues();
      dev = make_dev();
      CHECK(dev != NULL);
      if (dev) {
         wdev = to_wddm_dev(dev);
         hctx = 0;
         CHECK(pan_wddm_kmod_group_create(dev, &gp3, &hctx) == 0);
         CHECK(fake.create_q_calls == 3);
         for (unsigned i = 0; i < 3; i++) {
            RKG_HWQ_PRIV qp;

            CHECK(fake.cq_hwcontext[i] == (uint64_t)BOARD_HCONTEXT);
            CHECK(fake.cq[i].hHwContext == (D3DKMT_HANDLE)BOARD_HCONTEXT);
            CHECK(fake.cq[i].Flags.Value == 0);
            CHECK(fake.cq[i].PrivateDriverDataSize == sizeof(RKG_HWQ_PRIV));
            CHECK(fake.cq_priv_size[i] == sizeof(RKG_HWQ_PRIV));
            memcpy(&qp, fake.cq_priv[i], sizeof(qp));
            CHECK(qp.Magic == RKG_HWQ_PRIV_MAGIC);
            CHECK(qp.Version == (uint16_t)RKG_HWQ_PRIV_VERSION);
            CHECK(qp.Flags == 0);
            CHECK(qp.Priority == (uint8_t)gp3.queues[i].priority);
            CHECK(qp.RingSize == gp3.queues[i].ringbuf_size);
         }

         rec = pan_wddm_kmod_hwq_lookup(wdev, hctx);
         CHECK(rec != NULL);
         if (rec) {
            CHECK(rec->created && rec->queue_count == 3);
            CHECK(rec->queues[0].hwqueue == FAKE_Q0_HANDLE);
            CHECK(rec->queues[1].hwqueue == FAKE_Q1_HANDLE);
            CHECK(rec->queues[2].hwqueue == FAKE_Q2_HANDLE);
            CHECK(rec->queues[0].progress_fence == BOARD_Q0_FENCE);
            CHECK(rec->queues[0].fence_cpu_va ==
                  (uint64_t)(uintptr_t)BOARD_Q0_CPU);
            CHECK(rec->queues[0].fence_gpu_va == BOARD_Q0_GPU);
            CHECK(rec->queues[1].progress_fence == FAKE_Q1_FENCE);
            CHECK(rec->queues[2].progress_fence == FAKE_Q2_FENCE);
            CHECK(rec->queues[0].progress == 0);
            CHECK(rec->queues[1].progress == 0);
            CHECK(rec->queues[2].progress == 0);
         }

         /* 10a. 还没有提交过：信号不等别的队列，直接排到最后一条队列 */
         {
            struct pan_wddm_fence f = { .handle = 0x779 };

            CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &f, 4) == 0);
            CHECK(fake.wait_q_calls == 0);
            CHECK(fake.signal_q_calls == 1);
            CHECK(fake.signal_q_hwqueue[0] == FAKE_Q2_HANDLE);
            CHECK(fake.signal_q_object[0] == 0x779 &&
                  fake.signal_q_value[0] == 4);
         }

         /* 10b. 开发板组 4107 的一次组提交：5 条流按 req_resource（队列
          *     0/1/2）、VT（队列 0）、fragment（队列 1）的顺序提交。每条流
          *     走自己队列，进度值按队列各自从 1 起 */
         {
            static const struct pan_wddm_queue_stream streams[5] = {
               { .queue_index = 0, .stream_addr = 0x1fffdf380ull,
                 .stream_size = 8 },
               { .queue_index = 1, .stream_addr = 0x1fffdf540ull,
                 .stream_size = 8 },
               { .queue_index = 2, .stream_addr = 0x1fff98000ull,
                 .stream_size = 320 },
               { .queue_index = 0, .stream_addr = 0x1fffa8000ull,
                 .stream_size = 1544 },
               { .queue_index = 1, .stream_addr = 0x1fff88000ull,
                 .stream_size = 1208 },
            };
            static const uint64_t want_handle[5] = {
               FAKE_Q0_HANDLE, FAKE_Q1_HANDLE, FAKE_Q2_HANDLE,
               FAKE_Q0_HANDLE, FAKE_Q1_HANDLE,
            };
            static const uint64_t want_progress[5] = { 1, 1, 1, 2, 2 };

            /* 带两块可显示分配：不知道哪条流写了它们，
             * 每条流的队列提交都带同一张表（调用方的数组原样传） */
            static const uint32_t prim[2] = { 0x40005F00u, 0x40005F40u };

            CHECK(pan_wddm_kmod_group_submit_primaries(dev, hctx, 5, streams,
                                                       NULL, prim, 2) == 0);
            CHECK(fake.submit_q_calls == 5);
            for (unsigned i = 0; i < 5; i++) {
               RKG_SUB_PRIV sp;

               CHECK(fake.submit_q_hwqueue[i] == want_handle[i]);
               CHECK(fake.submit_q_args[i].hHwQueue ==
                     (D3DKMT_HANDLE)want_handle[i]);
               CHECK(fake.submit_q_args[i].HwQueueProgressFenceId ==
                     want_progress[i]);
               CHECK(fake.submit_q_args[i].CommandBuffer ==
                     streams[i].stream_addr);
               CHECK(fake.submit_q_args[i].CommandLength ==
                     streams[i].stream_size);
               CHECK(fake.submit_q_args[i].NumPrimaries == 2);
               CHECK(fake.submit_q_args[i].WrittenPrimaries ==
                     (const D3DKMT_HANDLE *)prim);
               CHECK(fake.submit_q_priv_size[i] == sizeof(RKG_SUB_PRIV));
               memcpy(&sp, fake.submit_q_priv[i], sizeof(sp));
               CHECK(sp.Magic == RKG_SUB_PRIV_MAGIC);
               CHECK(sp.Version == (uint16_t)RKG_SUB_PRIV_VERSION);
               CHECK(sp.QueueCount == 1 && sp.Flags == 0);
               CHECK(sp.Queues[0].QueueIndex == streams[i].queue_index);
               CHECK(sp.Queues[0].LatestFlush == 0);
               CHECK(sp.Queues[0].StreamAddr == streams[i].stream_addr);
               CHECK(sp.Queues[0].StreamSize == streams[i].stream_size);
            }

            /* 每条队列的进度值独立记账：队列 0 到 2、队列 1 到 2、队列 2 到 1 */
            rec = pan_wddm_kmod_hwq_lookup(wdev, hctx);
            CHECK(rec != NULL);
            if (rec) {
               CHECK(rec->queues[0].progress == 2);
               CHECK(rec->queues[1].progress == 2);
               CHECK(rec->queues[2].progress == 1);
            }
         }

         /* 10c. GPU 侧等待：同一个等待包广播到三条队列 */
         {
            struct pan_wddm_fence w[2] = {
               { .handle = 0x777 }, { .handle = 0x778 },
            };
            uint64_t vals[2] = { 5, 9 };

            fake.wait_q_calls = 0;
            CHECK(pan_wddm_fence_wait_from_gpu(dev, hctx, 2, w, vals) == 0);
            CHECK(fake.wait_q_calls == 3);
            for (unsigned i = 0; i < 3; i++) {
               static const uint64_t want_q[3] = {
                  FAKE_Q0_HANDLE, FAKE_Q1_HANDLE, FAKE_Q2_HANDLE,
               };

               CHECK(fake.wait_q_hwqueue[i] == want_q[i]);
               CHECK(fake.wait_q_args[i].hHwQueue == (D3DKMT_HANDLE)want_q[i]);
               CHECK(fake.wait_q_count[i] == 2);
               CHECK(fake.wait_q_objects[i][0] == 0x777 &&
                     fake.wait_q_values[i][0] == 5);
               CHECK(fake.wait_q_objects[i][1] == 0x778 &&
                     fake.wait_q_values[i][1] == 9);
            }
         }

         /* 10d. GPU 侧信号：在最后一条队列上先等队列 0/1 的进度栅栏到 2，
          *      再发用户栅栏的信号 */
         {
            struct pan_wddm_fence f = { .handle = 0x777 };

            fake.wait_q_calls = 0;
            fake.signal_q_calls = 0;
            fake.order_len = 0;
            CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &f, 7) == 0);
            CHECK(fake.wait_q_calls == 1);
            CHECK(fake.wait_q_hwqueue[0] == FAKE_Q2_HANDLE);
            CHECK(fake.wait_q_count[0] == 2);
            CHECK(fake.wait_q_objects[0][0] == (D3DKMT_HANDLE)BOARD_Q0_FENCE);
            CHECK(fake.wait_q_values[0][0] == 2);
            CHECK(fake.wait_q_objects[0][1] == (D3DKMT_HANDLE)FAKE_Q1_FENCE);
            CHECK(fake.wait_q_values[0][1] == 2);
            CHECK(fake.signal_q_calls == 1);
            CHECK(fake.signal_q_hwqueue[0] == FAKE_Q2_HANDLE);
            CHECK(fake.signal_q_args[0].BroadcastHwQueueCount == 1);
            CHECK(fake.signal_q_object[0] == 0x777 &&
                  fake.signal_q_value[0] == 7);
            CHECK(fake.order_len == 2 && fake.order[0] == 'W' &&
                  fake.order[1] == 'S');
         }

         /* 10e. 信号前汇合等待失败：广播等待先成功，随后汇合等待返回
          *      0xC000000D（STATUS_INVALID_PARAMETER）。信号必须不再发出。
          *      失败行的内容（组句柄、最后队列序号与句柄、对象与值）由
          *      pan_wddm_fence.c 按固定格式写出；测试只运行文本输出、不捕获
          *      stderr，这里只核对返回码与调用序列。 */
         {
            struct pan_wddm_fence w = { .handle = 0x776 };
            struct pan_wddm_fence f = { .handle = 0x775 };
            uint64_t wval = 9;

            fake.wait_q_nt = 0;
            fake.wait_q_calls = 0;
            CHECK(pan_wddm_fence_wait_from_gpu(dev, hctx, 1, &w, &wval) == 0);
            CHECK(fake.wait_q_calls == 3);   /* 广播到三条队列都成功 */

            fake.wait_q_nt = 0xC000000Du;
            fake.wait_q_calls = 0;
            fake.signal_q_calls = 0;
            fake.order_len = 0;
            CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &f, 8) == -1);
            CHECK(fake.wait_q_calls == 1);
            CHECK(fake.wait_q_hwqueue[0] == FAKE_Q2_HANDLE);
            CHECK(fake.wait_q_count[0] == 2);
            CHECK(fake.wait_q_objects[0][0] ==
                  (D3DKMT_HANDLE)BOARD_Q0_FENCE);
            CHECK(fake.wait_q_values[0][0] == 2);
            CHECK(fake.wait_q_objects[0][1] == (D3DKMT_HANDLE)FAKE_Q1_FENCE);
            CHECK(fake.wait_q_values[0][1] == 2);
            CHECK(fake.signal_q_calls == 0);
            CHECK(fake.order_len == 1 && fake.order[0] == 'W');
            fake.wait_q_nt = 0;
         }

         /* 10e2. 系统拒绝一次队列提交：队列 1 的计数器不前移。拒绝码两个：
          *      0xC0000002（STATUS_NOT_IMPLEMENTED）是内核实际返回的码，内核
          *      DDI 入口 RkgDxgkSubmitCommandToHwQueue（driver/hwq.c）经
          *      RkgHwqDdiReturn（driver/hwq_calc.c）把所有拒绝都折成这一个码
          *      交给 dxgkrnl；0xC000000D（STATUS_INVALID_PARAMETER）是 dxgkrnl
          *      自身核对参数失败时可能返回的码 [推断]。开发板上没有拒绝记录。
          *      提交取到的号是 3（队列 1 已到 2），失败后计数器仍为 2，
          *      随后的信号在最后一条队列上等队列 1 到 2，不等到不了的 3；
          *      之后的成功提交仍取 3，计数器到 3，信号改等 3 */
         {
            static const NTSTATUS refused[2] = { (NTSTATUS)0xC0000002L,
                                                 (NTSTATUS)0xC000000DL };
            static const struct pan_wddm_queue_stream s1 = {
               .queue_index = 1, .stream_addr = 0x1fff88000ull,
               .stream_size = 1208,
            };
            struct pan_wddm_fence f = { .handle = 0x774 };

            for (unsigned r = 0; r < ARRAY_SIZE(refused); r++) {
               fake.submit_q_nt = refused[r];
               fake.submit_q_calls = 0;
               CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &s1) != 0);
               CHECK(fake.submit_q_calls == 1);
               CHECK(fake.submit_q_hwqueue[0] == FAKE_Q1_HANDLE);
               CHECK(fake.submit_q_args[0].HwQueueProgressFenceId == 3);
               rec = pan_wddm_kmod_hwq_lookup(wdev, hctx);
               CHECK(rec != NULL);
               if (rec) {
                  if (rec->queues[1].progress != 2)
                     printf("refused nt=0x%08lX: queue 1 progress counter is "
                            "%llu, want 2\n", (unsigned long)refused[r],
                            (unsigned long long)rec->queues[1].progress);
                  CHECK(rec->queues[1].progress == 2);
                  CHECK(rec->queues[0].progress == 2);
                  CHECK(rec->queues[2].progress == 1);
               }
            }
            fake.submit_q_nt = 0;

            fake.wait_q_calls = 0;
            fake.signal_q_calls = 0;
            CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &f, 10) == 0);
            CHECK(fake.wait_q_calls == 1);
            CHECK(fake.wait_q_hwqueue[0] == FAKE_Q2_HANDLE);
            CHECK(fake.wait_q_objects[0][1] == (D3DKMT_HANDLE)FAKE_Q1_FENCE);
            CHECK(fake.wait_q_values[0][1] == 2);
            CHECK(fake.signal_q_calls == 1);

            fake.submit_q_calls = 0;
            CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &s1) == 0);
            CHECK(fake.submit_q_args[0].HwQueueProgressFenceId == 3);
            rec = pan_wddm_kmod_hwq_lookup(wdev, hctx);
            CHECK(rec != NULL && rec->queues[1].progress == 3);

            fake.wait_q_calls = 0;
            fake.signal_q_calls = 0;
            CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &f, 11) == 0);
            CHECK(fake.wait_q_calls == 1);
            CHECK(fake.wait_q_values[0][1] == 3);
            CHECK(fake.signal_q_calls == 1);
         }

         /* 10e3. 次选呈现被拒：呈现只用队列 0（已到 2）。present 在取号的临界区
          *      里被调用，收到队列 0 的句柄与 3；回 0xC0000002（开发板上次选回调
          *      的底层入口 DxgkSubmitPresentBltToHwQueue 恒回这个码，开发板实测）
          *      时计数器保持 2，连续两帧都取 3，不每帧前移。随后的信号在最后一条
          *      队列上等队列 0 到 2，不等到不了的 3；下一次队列 0 的提交取到 3。
          *      被接受的呈现取 4、计数器到 4，信号改等 4 */
         {
            static const struct pan_wddm_queue_stream s0 = {
               .queue_index = 0, .stream_addr = 0x1fffa8000ull,
               .stream_size = 1544,
            };
            struct pan_wddm_fence f = { .handle = 0x773 };
            uint64_t q = 0;

            for (unsigned frame = 0; frame < 2; frame++) {
               struct present_probe pp = { .ret = (int32_t)0xC0000002 };

               CHECK(pan_wddm_kmod_group_hw_queue_present(dev, hctx,
                                                          probe_present, &pp));
               CHECK(pp.calls == 1 && pp.hwqueue == FAKE_Q0_HANDLE);
               CHECK(pp.progress == 3);
               rec = pan_wddm_kmod_hwq_lookup(wdev, hctx);
               CHECK(rec != NULL);
               if (rec) {
                  if (rec->queues[0].progress != 2)
                     printf("refused present, frame %u: queue 0 progress "
                            "counter is %llu, want 2\n", frame,
                            (unsigned long long)rec->queues[0].progress);
                  CHECK(rec->queues[0].progress == 2);
                  CHECK(rec->queues[1].progress == 3);
                  CHECK(rec->queues[2].progress == 1);
               }
            }

            /* 只读取队列句柄不取号 */
            CHECK(pan_wddm_kmod_group_hw_queue(dev, hctx, &q));
            CHECK(q == FAKE_Q0_HANDLE);
            rec = pan_wddm_kmod_hwq_lookup(wdev, hctx);
            CHECK(rec != NULL && rec->queues[0].progress == 2);

            fake.wait_q_calls = 0;
            fake.signal_q_calls = 0;
            CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &f, 12) == 0);
            CHECK(fake.wait_q_calls == 1);
            CHECK(fake.wait_q_hwqueue[0] == FAKE_Q2_HANDLE);
            CHECK(fake.wait_q_objects[0][0] == (D3DKMT_HANDLE)BOARD_Q0_FENCE);
            CHECK(fake.wait_q_values[0][0] == 2);
            CHECK(fake.signal_q_calls == 1);

            fake.submit_q_calls = 0;
            CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &s0) == 0);
            CHECK(fake.submit_q_calls == 1);
            CHECK(fake.submit_q_hwqueue[0] == FAKE_Q0_HANDLE);
            CHECK(fake.submit_q_args[0].HwQueueProgressFenceId == 3);
            rec = pan_wddm_kmod_hwq_lookup(wdev, hctx);
            CHECK(rec != NULL && rec->queues[0].progress == 3);

            {
               struct present_probe pp = { .ret = 0 };

               CHECK(pan_wddm_kmod_group_hw_queue_present(dev, hctx,
                                                          probe_present, &pp));
               CHECK(pp.calls == 1 && pp.progress == 4);
               rec = pan_wddm_kmod_hwq_lookup(wdev, hctx);
               CHECK(rec != NULL && rec->queues[0].progress == 4);
            }

            fake.wait_q_calls = 0;
            fake.signal_q_calls = 0;
            CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &f, 13) == 0);
            CHECK(fake.wait_q_calls == 1);
            CHECK(fake.wait_q_values[0][0] == 4);
            CHECK(fake.signal_q_calls == 1);

            /* 参数无效时不调 present */
            {
               struct present_probe pp = { .ret = 0 };

               CHECK(!pan_wddm_kmod_group_hw_queue_present(dev, 0,
                                                           probe_present, &pp));
               CHECK(!pan_wddm_kmod_group_hw_queue_present(dev, hctx, NULL,
                                                           &pp));
               CHECK(!pan_wddm_kmod_group_hw_queue_present(NULL, hctx,
                                                           probe_present, &pp));
               CHECK(pp.calls == 0);
            }
         }

         /* 10f. 拆组：队列按 2、1、0 逆序拆，再拆上下文 */
         fake.destroy_q_calls = 0;
         fake.destroy_ctx_calls = 0;
         pan_wddm_kmod_group_destroy(dev, hctx);
         CHECK(fake.destroy_q_calls == 3);
         CHECK(fake.destroyed_q[0] == FAKE_Q2_HANDLE);
         CHECK(fake.destroyed_q[1] == FAKE_Q1_HANDLE);
         CHECK(fake.destroyed_q[2] == FAKE_Q0_HANDLE);
         CHECK(fake.destroy_ctx_calls == 1);
         CHECK(!pan_wddm_kmod_hwq_lookup(wdev, hctx));
         pan_kmod_dev_destroy(dev);
      }
   }

   /* ---- 11. 逐条队列的优先级与环长：参数不同，私有数据逐条不同 ---- */
   {
      struct pan_wddm_group_params gp3 = group_params();
      static const uint8_t prio[3] = { 1, 2, 3 };
      static const uint32_t ring[3] = { 0x10000, 0x20000, 0x4000 };

      gp3.queue_count = 3;
      for (unsigned i = 0; i < 3; i++) {
         gp3.queues[i].priority = prio[i];
         gp3.queues[i].ringbuf_size = ring[i];
      }

      fake_reset();
      dev = make_dev();
      CHECK(dev != NULL);
      if (dev) {
         hctx = 0;
         CHECK(pan_wddm_kmod_group_create(dev, &gp3, &hctx) == 0);
         CHECK(fake.create_q_calls == 3);
         for (unsigned i = 0; i < 3; i++) {
            RKG_HWQ_PRIV qp;

            memcpy(&qp, fake.cq_priv[i], sizeof(qp));
            CHECK(qp.Priority == prio[i]);
            CHECK(qp.RingSize == ring[i]);
         }
         pan_wddm_kmod_group_destroy(dev, hctx);
         pan_kmod_dev_destroy(dev);
      }
   }

   /* ---- 12. 第 3 条队列建失败：已建的 2 条逆序拆掉，再拆上下文 ---- */
   {
      struct pan_wddm_group_params gp3 = group_params();

      gp3.queue_count = 3;
      fake_reset();
      fake_group4107_queues();
      dev = make_dev();
      CHECK(dev != NULL);
      if (dev) {
         fake.create_q_nt[2] = (NTSTATUS)0xC0000022L;
         hctx = STALE_HCONTEXT;
         CHECK(pan_wddm_kmod_group_create(dev, &gp3, &hctx) == -EACCES);
         CHECK(hctx == 0);
         CHECK(fake.create_q_calls == 3);
         CHECK(fake.destroy_q_calls == 2);
         CHECK(fake.destroyed_q[0] == FAKE_Q1_HANDLE);
         CHECK(fake.destroyed_q[1] == FAKE_Q0_HANDLE);
         CHECK(fake.destroy_ctx_calls == 1);
         CHECK(!pan_wddm_kmod_hwq_lookup(to_wddm_dev(dev),
                                         (uint32_t)BOARD_HCONTEXT));
         pan_kmod_dev_destroy(dev);
      }
   }

   /* ---- 13. 记录表满（三队列）：第 65 个组的 3 条队列逆序拆掉，再拆上下文 ---- */
   {
      struct pan_wddm_group_params gp3 = group_params();

      gp3.queue_count = 3;
      fake_reset();
      dev = make_dev();
      CHECK(dev != NULL);
      if (dev) {
         for (unsigned i = 0; i < PAN_WDDM_MAX_HW_QUEUES; i++)
            CHECK(pan_wddm_kmod_group_create(dev, &gp3, &hctx) == 0);
         CHECK(fake.create_q_calls == PAN_WDDM_MAX_HW_QUEUES * 3);

         fake.create_q_calls = 0;
         fake.destroy_q_calls = 0;
         fake.destroy_ctx_calls = 0;
         hctx = STALE_HCONTEXT;
         CHECK(pan_wddm_kmod_group_create(dev, &gp3, &hctx) == -1);
         CHECK(hctx == 0);
         CHECK(fake.create_q_calls == 3);
         CHECK(fake.destroy_q_calls == 3);
         /* 第 65 个组的三条队列按 2、1、0 逆序拆 */
         CHECK(fake.destroyed_q[0] == q_handle_at(2));
         CHECK(fake.destroyed_q[1] == q_handle_at(1));
         CHECK(fake.destroyed_q[2] == q_handle_at(0));
         CHECK(fake.destroy_ctx_calls == 1);

         for (unsigned i = 0; i < PAN_WDDM_MAX_HW_QUEUES; i++)
            pan_wddm_kmod_group_destroy(dev, (uint32_t)BOARD_HCONTEXT);
         CHECK(!pan_wddm_kmod_hwq_lookup(to_wddm_dev(dev),
                                         (uint32_t)BOARD_HCONTEXT));
         pan_kmod_dev_destroy(dev);
      }
   }

   /* ---- 14. 未打开时的提交、GPU 等与 GPU 信号：结构、字段与私有数据整块
    *    比对，与改动前逐字节相同。指针字段按记录值对齐后 memcmp，私有数据
    *    （336 字节 RKG_SUB_PRIV）与指针目标另行整块比对 ---- */
   fake_reset();
   fake.caps_raw = 0x1u;   /* 系统没有打开硬件调度 */
   dev = make_dev();
   CHECK(dev && pan_wddm_kmod_hw_sch_state(to_wddm_dev(dev)) ==
                  PAN_WDDM_HW_SCH_DISABLED);
   if (dev != NULL) {
      struct pan_wddm_queue_stream stream = {
         .stream_addr = 0x10000,   /* 开发板实测：队列提交的 dma 0x10000+24 */
         .queue_index = 0,
         .stream_size = 24,
      };
      struct pan_wddm_fence f = { .handle = 0x777 };
      uint64_t v = 5;
      D3DKMT_SUBMITCOMMAND want_sc;
      D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU want_wg;
      D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 want_sg;
      RKG_SUB_PRIV want_priv;

      hctx = 0;
      CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);

      /* 提交：一次 SubmitCommand，广播上下文一个、私有数据整块 */
      CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &stream) == 0);
      CHECK(fake.submit_calls == 1 && fake.create_q_calls == 0);
      CHECK(fake.submit_q_calls == 0);
      memset(&want_sc, 0, sizeof(want_sc));
      want_sc.Commands = stream.stream_addr;
      want_sc.CommandLength = stream.stream_size;
      want_sc.BroadcastContextCount = 1;
      want_sc.BroadcastContext[0] = (D3DKMT_HANDLE)BOARD_HCONTEXT;
      want_sc.pPrivateDriverData = fake.sc.pPrivateDriverData;
      want_sc.PrivateDriverDataSize = (UINT)sizeof(RKG_SUB_PRIV);
      CHECK(memcmp(&want_sc, &fake.sc, sizeof(want_sc)) == 0);
      fill_old_sub_priv(&want_priv, &stream);
      CHECK(fake.sc_priv_size == sizeof(RKG_SUB_PRIV));
      CHECK(memcmp(&want_priv, fake.sc_priv, sizeof(want_priv)) == 0);

      /* GPU 等：一次 WaitFromGpu，hContext 是组句柄；不走队列 */
      CHECK(pan_wddm_fence_wait_from_gpu(dev, hctx, 1, &f, &v) == 0);
      CHECK(fake.wait_gpu_calls == 1);
      CHECK(fake.wait_q_calls == 0);
      memset(&want_wg, 0, sizeof(want_wg));
      want_wg.hContext = (D3DKMT_HANDLE)BOARD_HCONTEXT;
      want_wg.ObjectCount = 1;
      want_wg.ObjectHandleArray = fake.wg.ObjectHandleArray;
      want_wg.MonitoredFenceValueArray = fake.wg.MonitoredFenceValueArray;
      CHECK(memcmp(&want_wg, &fake.wg, sizeof(want_wg)) == 0);
      CHECK(fake.wg.ObjectHandleArray != NULL &&
            fake.wg.ObjectHandleArray[0] == 0x777);
      CHECK(fake.wg.MonitoredFenceValueArray != NULL &&
            fake.wg.MonitoredFenceValueArray[0] == 5);

      /* GPU 信号：单对象；二版结构，上下文经广播数组携带，
       * Flags 为 0——这根栅栏（无 CPU 映射，记账空）没有排过更大的值 */
      CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &f, 3) == 0);
      CHECK(fake.signal_gpu_calls == 1);
      CHECK(fake.signal_q_calls == 0);
      memset(&want_sg, 0, sizeof(want_sg));
      want_sg.ObjectCount = 1;
      want_sg.ObjectHandleArray = fake.sg.ObjectHandleArray;
      want_sg.Flags.Value = 0;
      want_sg.BroadcastContextCount = 1;
      want_sg.BroadcastContextArray = fake.sg.BroadcastContextArray;
      want_sg.MonitoredFenceValueArray = fake.sg.MonitoredFenceValueArray;
      CHECK(memcmp(&want_sg, &fake.sg, sizeof(want_sg)) == 0);
      CHECK(fake.sg.BroadcastContextArray != NULL &&
            fake.sg.BroadcastContextArray[0] == (D3DKMT_HANDLE)BOARD_HCONTEXT);
      CHECK(fake.sg.ObjectHandleArray != NULL &&
            fake.sg.ObjectHandleArray[0] == 0x777);
      CHECK(fake.sg.MonitoredFenceValueArray != NULL &&
            fake.sg.MonitoredFenceValueArray[0] == 3);

      pan_wddm_kmod_group_destroy(dev, hctx);
      CHECK(fake.destroy_q_calls == 0 && fake.destroy_ctx_calls == 1);
      pan_kmod_dev_destroy(dev);
   }

   /* ---- 15. pan_wddm_fence_hw_sch_enabled 的两侧：只翻这一位，同一设备、同一
    *    组记录（记录还在）上 GPU 等/信号与旧式栅栏的选路随之互换 ---- */
   {
      struct pan_wddm_group_params gp3 = group_params();
      struct pan_wddm_fence f = { .handle = 0x780 };
      uint64_t v = 6;

      gp3.queue_count = 3;
      for (unsigned i = 0; i < 3; i++) {
         gp3.queues[i].priority = 1;
         gp3.queues[i].ringbuf_size = 0x10000;
      }

      fake_reset();
      fake_group4107_queues();
      dev = make_dev();
      CHECK(dev != NULL);
      if (dev) {
         wdev = to_wddm_dev(dev);
         hctx = 0;
         CHECK(pan_wddm_kmod_group_create(dev, &gp3, &hctx) == 0);

         /* true 侧：等排在组的三条队列上，上下文入口一次不调 */
         CHECK(pan_wddm_fence_hw_sch_enabled(dev));
         fake.wait_q_calls = 0;
         fake.wait_gpu_calls = 0;
         CHECK(pan_wddm_fence_wait_from_gpu(dev, hctx, 1, &f, &v) == 0);
         CHECK(fake.wait_q_calls == 3 && fake.wait_gpu_calls == 0);

         /* true 侧：旧式栅栏排不进硬件队列，两个入口都不调，回 -1 */
         fake.wait_gpu_calls = 0;
         fake.signal_q_calls = 0;
         fake.signal_gpu_calls = 0;
         CHECK(pan_wddm_fence_wait_legacy_from_gpu(dev, hctx, 0x781, 5) == -1);
         CHECK(pan_wddm_fence_signal_legacy_from_gpu(dev, hctx, 0x781, 5) == -1);
         CHECK(fake.wait_gpu_calls == 0 && fake.signal_q_calls == 0 &&
               fake.signal_gpu_calls == 0);

         /* 切到关闭：记录仍在，等与信号整批改走上下文 */
         pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_DISABLED);
         CHECK(!pan_wddm_fence_hw_sch_enabled(dev));
         CHECK(pan_wddm_kmod_hwq_lookup(wdev, hctx) != NULL);
         fake.wait_q_calls = 0;
         fake.wait_gpu_calls = 0;
         CHECK(pan_wddm_fence_wait_from_gpu(dev, hctx, 1, &f, &v) == 0);
         CHECK(fake.wait_q_calls == 0 && fake.wait_gpu_calls == 1);
         CHECK(fake.wg.hContext == (D3DKMT_HANDLE)hctx);
         CHECK(fake.wg.ObjectCount == 1 &&
               fake.wg.MonitoredFenceValueArray != NULL &&
               fake.wg.MonitoredFenceValueArray[0] == v);

         fake.signal_q_calls = 0;
         fake.signal_gpu_calls = 0;
         CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &f, 7) == 0);
         CHECK(fake.signal_q_calls == 0 && fake.signal_gpu_calls == 1);
         /* 这根栅栏无 CPU 映射、记账空：当前值 0 小于 7 也不带标志 */
         CHECK(fake.sg_calls[0].Flags.Value == 0);
         CHECK(fake.sg_calls[0].BroadcastContextArray != NULL &&
               fake.sg_calls[0].BroadcastContextArray[0] ==
                  (D3DKMT_HANDLE)hctx);

         /* 关闭时旧式栅栏走上下文：结构里是标量 FenceValue */
         fake.wait_gpu_calls = 0;
         fake.signal_gpu_calls = 0;
         CHECK(pan_wddm_fence_wait_legacy_from_gpu(dev, hctx, 0x781, 5) == 0);
         CHECK(fake.wait_gpu_calls == 1 && fake.wg.ObjectCount == 1 &&
               fake.wg.FenceValue == 5);
         CHECK(pan_wddm_fence_signal_legacy_from_gpu(dev, hctx, 0x781, 5) == 0);
         CHECK(fake.signal_gpu_calls == 1 &&
               fake.sg_calls[0].FenceValue == 5 &&
               fake.sg_calls[0].Flags.Value == 0);
         /* 等 0 = no-op，不进内核 */
         fake.wait_gpu_calls = 0;
         CHECK(pan_wddm_fence_wait_legacy_from_gpu(dev, hctx, 0x781, 0) == 0);
         CHECK(fake.wait_gpu_calls == 0);

         /* 切回打开：记录仍可用，回到队列 */
         pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_ENABLED);
         CHECK(pan_wddm_fence_hw_sch_enabled(dev));
         fake.wait_q_calls = 0;
         fake.wait_gpu_calls = 0;
         CHECK(pan_wddm_fence_wait_from_gpu(dev, hctx, 1, &f, &v) == 0);
         CHECK(fake.wait_q_calls == 3 && fake.wait_gpu_calls == 0);

         pan_wddm_kmod_group_destroy(dev, hctx);
         pan_kmod_dev_destroy(dev);
      }
   }

   /* ---- 16. 批量信号的倒回重试（fence_rewind_retry_objects 的真值表）：被系统
    *    按"已排队的值"拒绝（STATUS_INVALID_PARAMETER）时，重读仍有对象当前值
    *    小于要发的值就整批带 AllowFenceRewind 重发一次，对象表与值不变；已到点
    *    的、已带标志的、别的状态码的都不重发 ---- */
   {
      struct pan_wddm_group_params gp3 = group_params();
      static uint64_t cur[2];
      static uint64_t queued[2];
      struct pan_wddm_fence w2[2];
      uint64_t vals2[2] = { 4, 6 };

      gp3.queue_count = 3;
      fake_reset();
      fake_group4107_queues();
      dev = make_dev();
      CHECK(dev != NULL);
      if (dev) {
         wdev = to_wddm_dev(dev);
         hctx = 0;
         CHECK(pan_wddm_kmod_group_create(dev, &gp3, &hctx) == 0);

         cur[0] = 0;
         cur[1] = 0;
         w2[0] = (struct pan_wddm_fence){ .handle = 0x782, .cpu_va = &cur[0] };
         w2[1] = (struct pan_wddm_fence){ .handle = 0x783, .cpu_va = &cur[1] };

         /* 16a. 第一次拒绝、两个对象都还没到点：带标志整批重发一次 */
         fake.signal_q_calls = 0;
         fake.signal_q_nt = (NTSTATUS)0xC000000DL;
         fake.signal_q_fail_calls = 1;
         CHECK(pan_wddm_fence_signal_many_from_gpu(dev, hctx, 2, w2, vals2) == 0);
         CHECK(fake.signal_q_calls == 2);
         CHECK(fake.signal_q_args[0].Flags.Value == 0);
         CHECK(fake.signal_q_args[1].Flags.Value == 0x4);
         for (unsigned k = 0; k < 2; k++) {
            CHECK(fake.signal_q_hwqueue[k] == FAKE_Q2_HANDLE);
            CHECK(fake.signal_q_count[k] == 2);
            CHECK(fake.signal_q_objects[k][0] == 0x782 &&
                  fake.signal_q_objects[k][1] == 0x783);
            CHECK(fake.signal_q_values[k][0] == 4 &&
                  fake.signal_q_values[k][1] == 6);
         }
         fake.signal_q_nt = 0;
         fake.signal_q_fail_calls = 0;

         /* 16b. 两个对象都已到点（当前值等于要发的值）：拒绝后不重发，回 -1 */
         cur[0] = 4;
         cur[1] = 6;
         fake.signal_q_calls = 0;
         fake.signal_q_nt = (NTSTATUS)0xC000000DL;
         fake.signal_q_fail_calls = 1;
         CHECK(pan_wddm_fence_signal_many_from_gpu(dev, hctx, 2, w2, vals2) == -1);
         CHECK(fake.signal_q_calls == 1);
         CHECK(fake.signal_q_args[0].Flags.Value == 0);

         /* 16c. 别的状态码（设备移除）不触发重发：回 -ENODEV，只调一次 */
         cur[0] = 0;
         fake.signal_q_calls = 0;
         fake.signal_q_nt = (NTSTATUS)0xC00002B6L;
         fake.signal_q_fail_calls = 1;
         CHECK(pan_wddm_fence_signal_many_from_gpu(dev, hctx, 2, w2, vals2) ==
               -ENODEV);
         CHECK(fake.signal_q_calls == 1);
         fake.signal_q_nt = 0;
         fake.signal_q_fail_calls = 0;

         /* 16d. 第一次就带标志（要发的值不大于记账的已排队值）：被拒后不再重发 */
         queued[0] = 4;
         queued[1] = 6;
         w2[0].queued_max = &queued[0];
         w2[1].queued_max = &queued[1];
         cur[0] = 0;
         cur[1] = 0;
         fake.signal_q_calls = 0;
         fake.signal_q_nt = (NTSTATUS)0xC000000DL;
         fake.signal_q_fail_calls = 1;
         CHECK(pan_wddm_fence_signal_many_from_gpu(dev, hctx, 2, w2, vals2) == -1);
         CHECK(fake.signal_q_calls == 1);
         CHECK(fake.signal_q_args[0].Flags.Value == 0x4);
         CHECK(pan_wddm_fence_submitted_max(&w2[0]) == 4 &&
               pan_wddm_fence_submitted_max(&w2[1]) == 6);
         w2[0].queued_max = NULL;
         w2[1].queued_max = NULL;

         /* 16e. 关闭硬件调度后同一条规则在上下文路径上：拒绝后带标志重发一次，
          *     对象表与值不变，上下文仍按广播数组第 0 项携带 */
         pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_DISABLED);
         cur[0] = 0;
         cur[1] = 0;
         fake.signal_q_calls = 0;
         fake.signal_gpu_calls = 0;
         fake.signal_gpu_nt = (NTSTATUS)0xC000000DL;
         fake.signal_gpu_fail_calls = 1;
         CHECK(pan_wddm_fence_signal_many_from_gpu(dev, hctx, 2, w2, vals2) == 0);
         CHECK(fake.signal_q_calls == 0 && fake.signal_gpu_calls == 2);
         CHECK(fake.sg_calls[0].Flags.Value == 0 &&
               fake.sg_calls[1].Flags.Value == 0x4);
         for (unsigned k = 0; k < 2; k++) {
            CHECK(fake.sg_calls[k].ObjectCount == 2);
            CHECK(fake.sg_objects[k][0] == 0x782 &&
                  fake.sg_objects[k][1] == 0x783);
            CHECK(fake.sg_values[k][0] == 4 && fake.sg_values[k][1] == 6);
            CHECK(fake.sg_calls[k].BroadcastContextArray != NULL &&
                  fake.sg_calls[k].BroadcastContextArray[0] ==
                     (D3DKMT_HANDLE)hctx);
         }
         fake.signal_gpu_nt = 0;
         fake.signal_gpu_fail_calls = 0;

         /* 16f. 上下文路径上全部到点：拒绝后不重发，回 -1 */
         cur[0] = 4;
         cur[1] = 6;
         fake.signal_gpu_calls = 0;
         fake.signal_gpu_nt = (NTSTATUS)0xC000000DL;
         fake.signal_gpu_fail_calls = 1;
         CHECK(pan_wddm_fence_signal_many_from_gpu(dev, hctx, 2, w2, vals2) == -1);
         CHECK(fake.signal_gpu_calls == 1);
         fake.signal_gpu_nt = 0;
         fake.signal_gpu_fail_calls = 0;

         pan_wddm_kmod_hw_sch_set(wdev, PAN_WDDM_HW_SCH_ENABLED);
         pan_wddm_kmod_group_destroy(dev, hctx);
         pan_kmod_dev_destroy(dev);
      }
   }

   /* ---- 17. 诊断挂表（fence_trace_pending_add / fence_trace_pending_check）：
    *    GPU 等到点前挂进小表，超过 5 s 仍未到点时在下次信号进来时补写一行（带
    *    wait_ms）；已到点的对象不补。
    *
    *    【红线 3 的显式例外】本节与第 18 节断言的是 pan_wddm_fence.c 四个纯诊断
    *    函数的产物：fence_trace_pending_add / fence_trace_pending_check 只在
    *    "wddm_sync: gpu_wait … wait_ms=" 这一行上留痕；fence_fmt_append /
    *    fence_fmt_objs 只在失败行的 "ObjectCount=… ObjectHandleArray=[…]
    *    (+N more)" 与 "current=[…]" 片段上留痕。四个函数都是 static、无返回值、
    *    无计数器或状态可查（挂表本身是进程级静态数据，也不对外暴露），除了日志
    *    没有任何观察点，因此只能按日志核对；核的是字段值（fence 句柄、value 与
    *    current 的取值、对象表项、(+N more) 的计数），不是整句文本——行首前缀与
    *    措辞不核。这四个函数的日志措辞一改，本节与第 18 节的匹配串要跟着改，这
    *    是唯一的耦合点，写在这里备查。
    *
    *    静态小表的稳定化：fence_trace_pending[8]（pan_wddm_fence.c:86-95）是
    *    进程级的，打开 trace 后永不清空；进入本节时前面的用例已经留下若干槽
    *    （本进程此前挂过 0x776/0x777/0x778/0x780 等句柄），8 个槽可能已被占满。
    *    add 的选槽规则是"先找空槽，没有就复用同句柄的槽，都没有才覆盖 0 号槽"，
    *    所以本用例只挂一个自己的句柄（0x790），挂上之后到补写检查之间不再执行
    *    任何 add：这一次 add 一定落到某个槽（空槽或 0 号槽），之后没有第二个 add
    *    能把它顶掉，补写检查按句柄匹配就一定能查到。两条分支都用同一条目：第一段
    *    CPU 映射还是 0（未到点）→ 补写一行；第二段把 CPU 映射抬到 13（已过挂上
    *    的点 9）→ 同一条目命中后因 current >= value 跳过，不补写。这样"补"与
    *    "不补"两半都与"前面留了几个槽"无关，只剩"单次 add"这一个前提。实测：先
    *    用 8 个别的句柄把 8 槽全占满，本用例仍绿；在挂上之后再插一个别的句柄的
    *    add 就立刻红（0x790 的槽被顶掉）——这就是把"第二个 add"去掉的原因。 */
   {
      static uint64_t lo;
      struct pan_wddm_fence f = { .handle = 0x790, .cpu_va = &lo };
      uint64_t wait_value = 9;
      uint64_t signal_value = 13;

      fake_reset();
      dev = make_dev();
      CHECK(dev != NULL);
      if (dev) {
         hctx = 0;
         CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);

         lo = 0;    /* 未到点 */
         fake.wait_q_calls = 0;
         CHECK(pan_wddm_fence_wait_from_gpu(dev, hctx, 1, &f, &wait_value) == 0);
         /* 挂表时不写"还在等" */
         CHECK(fake.wait_q_calls == 1);

         /* 计时依赖：门槛 FENCE_TRACE_SLICE_MS = 5000 是 pan_wddm_fence.c 里的
          * 编译期常量，没有环境变量或参数可调，仓库里也没有可注入的时间源（挂表
          * 时刻与检查时刻都在生产代码里用 os_time_get_nano() 取），所以只能让真实
          * 时间走完这一片再触发检查。这是 kmod/d3d12-pres 两套里唯一以生产代码
          * 门槛为长度的墙钟等待（别的 Sleep 都是 300 ms 以内的线程让路），也几乎
          * 是整套里最长的一项；Sleep 只保证"不早于"，给 200 ms 余量应付并行任务
          * 下的调度抖动，机器变慢只会让它更晚到点，门槛不会变得不成立。 */
         Sleep(5200);

         /* 第一段：超过 5 s 仍未到点 → 信号时补写一行，字段是挂上的点与 CPU 值 */
         fake.signal_q_calls = 0;
         cap_begin();
         CHECK(pan_wddm_fence_signal_many_from_gpu(dev, hctx, 1, &f,
                                                   &signal_value) == 0);
         cap_end();
         CHECK(fake.signal_q_calls == 1);
         CHECK(cap_has("wddm_sync: gpu_wait") &&
               cap_has("fence=0x790 value=9 current=0 wait_ms="));
         CHECK(cap_count("wait_ms=") == 1u);

         /* 第二段：同一条目、CPU 映射抬到 13 >= 挂上的点 9 → 不再补写；信号自己的
          * 那行仍在（trace 还开着，证明"没补写"不是因为没开日志） */
         lo = 13;
         signal_value = 14;
         cap_begin();
         CHECK(pan_wddm_fence_signal_many_from_gpu(dev, hctx, 1, &f,
                                                   &signal_value) == 0);
         cap_end();
         CHECK(cap_count("wait_ms=") == 0u);
         CHECK(!cap_has("fence=0x790 value=9"));
         CHECK(cap_has("fence=0x790 value=14"));

         pan_wddm_kmod_group_destroy(dev, hctx);
         pan_kmod_dev_destroy(dev);
      }
   }

   /* ---- 18. 失败行的对象表（fence_fmt_append / fence_fmt_objs）：5 个对象只写
    *    前 4 项并带 "(+1 more)"，current 是写日志时从 CPU 映射读到的值。这两个
    *    函数与第 17 节同为纯诊断函数（口径与静态表的理由见第 17 节的注释：唯一
    *    观察点是日志，核字段值与计数、不核整句文本） ---- */
   {
      static uint64_t mem[5];
      struct pan_wddm_fence ff[5];
      uint64_t vv[5] = { 1, 2, 3, 4, 5 };

      fake_reset();
      fake.caps_raw = 0x1u;   /* 未打开：GPU 等走上下文入口 */
      dev = make_dev();
      CHECK(dev != NULL);
      if (dev) {
         hctx = 0;
         CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);
         for (unsigned i = 0; i < 5; i++) {
            mem[i] = 100ull + i * 10ull;
            ff[i] = (struct pan_wddm_fence){ .handle = 0x7A0 + i,
                                             .cpu_va = &mem[i] };
         }

         fake.wait_gpu_calls = 0;
         fake.wait_gpu_nt = (NTSTATUS)0xC000000DL;   /* 参数无效 → -1 */
         fake.wait_gpu_fail_calls = 1;
         cap_begin();
         CHECK(pan_wddm_fence_wait_from_gpu(dev, hctx, 5, ff, vv) == -1);
         cap_end();
         CHECK(fake.wait_gpu_calls == 1 && fake.wait_q_calls == 0);
         CHECK(cap_has("ObjectCount=5 ObjectHandleArray=[0x7A0,0x7A1,0x7A2,0x7A3]"));
         CHECK(cap_has("MonitoredFenceValueArray=[1,2,3,4]"));
         CHECK(cap_has("current=[100,110,120,130]"));
         CHECK(cap_has(" (+1 more)"));
         fake.wait_gpu_nt = 0;
         fake.wait_gpu_fail_calls = 0;

         pan_wddm_kmod_group_destroy(dev, hctx);
         pan_kmod_dev_destroy(dev);
      }
   }

   /* ---- 19. pan_wddm_fence_fail_first 的结果与状态：第一次遇到某状态码回
    *    true 并占一槽，之后同一码回 false 且只计数；槽按状态码分开；
    *    状态码 0 也能占槽（槽值不是 0）；种类超过槽数时一律回 true ---- */
   {
      struct pan_wddm_fence_fail_site site;
      static const int32_t codes[6] = {
         (int32_t)0xC000000DL, (int32_t)0xC000000DL, (int32_t)0xC0000022L,
         0, (int32_t)0xC000009AL, (int32_t)0xC00002B6L,
      };

      memset(&site, 0, sizeof(site));
      CHECK(pan_wddm_fence_fail_first(&site, "T1", codes[0]));
      CHECK(site.count[0] == 1u);
      CHECK(site.code[0] == ((1ull << 32) | (uint32_t)codes[0]));
      CHECK(!pan_wddm_fence_fail_first(&site, "T1", codes[1]));
      CHECK(site.count[0] == 2u && site.code[0] == ((1ull << 32) | (uint32_t)codes[0]));

      /* 第二个不同的状态码占第二个槽，第一次回 true */
      CHECK(pan_wddm_fence_fail_first(&site, "T1", codes[2]));
      CHECK(site.count[1] == 1u && site.code[1] == ((1ull << 32) | (uint32_t)codes[2]));
      CHECK(site.code[0] == ((1ull << 32) | (uint32_t)codes[0]));

      /* 状态码 0：照样占槽（键 = 1<<32），第一次回 true、第二次回 false */
      CHECK(pan_wddm_fence_fail_first(&site, "T1", codes[3]));
      CHECK(site.code[2] == (1ull << 32) && site.count[2] == 1u);
      CHECK(!pan_wddm_fence_fail_first(&site, "T1", codes[3]));
      CHECK(site.count[2] == 2u);

      /* 第四个不同的码占最后一槽 */
      CHECK(pan_wddm_fence_fail_first(&site, "T1", codes[4]));
      CHECK(site.count[3] == 1u && site.code[3] == ((1ull << 32) | (uint32_t)codes[4]));

      /* 第五个不同的码：槽满，照写（回 true），不动任何槽 */
      CHECK(pan_wddm_fence_fail_first(&site, "T1", codes[5]));
      CHECK(site.count[3] == 1u && site.code[3] == ((1ull << 32) | (uint32_t)codes[4]));

      /* 别的调用点各有一份 site：互不影响 */
      {
         struct pan_wddm_fence_fail_site other;

         memset(&other, 0, sizeof(other));
         CHECK(pan_wddm_fence_fail_first(&other, "T2", codes[0]));
         CHECK(other.count[0] == 1u && other.count[1] == 0u);
         CHECK(site.count[0] == 2u);
      }
   }

   printf("pan_wddm_kmod_hwq_test: %u check(s) failed\n", fails);
   printf("RESULT %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
