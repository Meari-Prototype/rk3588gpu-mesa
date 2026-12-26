/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D9-TEST-APPS

#ifndef PAN_BATCH_TIMING_H
#define PAN_BATCH_TIMING_H

#include <stdbool.h>
#include <stdint.h>

#include "util/os_time.h"
#include "util/u_debug.h"

/* 批次切换的分类计时。开关是 RK_UMD_D3D9_TIMING，与 D3D9 前端的绘制计时同一个
 * 变量（d3d10umd/d3d9/D3D9Timing.h）；缺省关闭，打开后每提交一个批次写一行
 * "panfrost timing: batch ..."。字段与判读见
 * rk3588gpu-win/docs/d3d9/testing/apps/testing.md 的"绘制计时"一节。
 *
 * 时间的归属分两层，一行里的各段互不重叠：
 *   - 前端在两次 set_framebuffer_state 之间做的工作（含运行时自己的每绘制工作）
 *     记在设备上，建批时转入批次，即 front_us；
 *   - 批次自己的取批、建批、提交、等待、回收记在批次上。
 * 因此 front_us 加上其余各段接近两次绘制之间的全部时间，剩下的是绑定之后到
 * 提交之间的绘制准备（D3D9 前端的 prep_us）。front_us 按"上一次绑定到这一次"
 * 计算，前提是前端在两次绘制之间把帧缓冲解绑（D3D9 前端在每次绘制末尾解绑）；
 * 不解绑的前端上这一段会含上一次绘制的绘制时间，只用 D3D9 的读数。
 *
 * 两段是别的段的子集，单列出来看，不参与"最大段"的选取：
 *   - bo_ns 是 pool_ns 里缓冲对象分配与映射的部分；
 *   - cso_ns 是 front_ns 里着色器 CSO 建立（编译）的部分，个数按阶段分成
 *     cso_vs_new 与 cso_fs_new（计时行写 cso_vs、cso_fs）。
 *
 * 累加器在设备上，不加锁：开关只用于 D3D9 前端，同一设备同一时刻只有一个绘制
 * 线程（前端的 pipe 锁）。多线程同时绘制的后端上各段会互相覆盖，读数不可用。
 */

enum pan_batch_timing_segment {
   /* 记在设备上，建批时转入批次 */
   PAN_BATCH_TIMING_FRONT = 0, /* 上一次绑定到本次绑定之间（前端与运行时） */
   PAN_BATCH_TIMING_SETFB,     /* set_framebuffer_state 本体 */
   /* 记在批次上 */
   PAN_BATCH_TIMING_LOOKUP,    /* 取批：查表与选槽 */
   PAN_BATCH_TIMING_INIT,      /* 建批，不含下面两段 */
   PAN_BATCH_TIMING_POOL,      /* 批池与不可见池初始化（含缓冲对象） */
   PAN_BATCH_TIMING_CSF_INIT,  /* 命令流池、命令流缓冲与帧缓冲描述符 */
   PAN_BATCH_TIMING_SUBMIT,    /* 提交，不含等待 */
   PAN_BATCH_TIMING_WAIT,      /* CPU 等本批的栅栏 */
   PAN_BATCH_TIMING_CLEANUP,   /* 回收 */
   PAN_BATCH_TIMING_SEGMENTS,
};

struct pan_batch_timing {
   uint64_t ns[PAN_BATCH_TIMING_SEGMENTS];

   /* 缓冲对象分配与映射：pool_ns 的一部分 */
   uint64_t bo_ns;
   uint64_t bo_map_ns;  /* 其中 CPU 映射（WDDM 的 Lock2） */
   uint64_t bo_wait_ns; /* 其中取缓存（含查栅栏） */
   uint64_t bo_bytes;   /* 新建的字节数 */

   /* 着色器 CSO 建立：front_ns 的一部分 */
   uint64_t cso_ns;

   unsigned bo_new;
   unsigned bo_hit;
   /* 着色器 CSO 建立按阶段分开计数：顶点与像素。几何着色器（D3D9 的点精灵）
    * 走 pan_gs.c 的 create_gs_state，不经过 panfrost_create_shader_state，
    * 不计入。 */
   unsigned cso_vs_new;
   unsigned cso_fs_new;

   /* 设备上：上一次 set_framebuffer_state 的时刻，0 = 还没绑过 */
   uint64_t last_setfb_ns;

   /* 设备上：正在建批，缓冲对象与 CSO 的计时记入本结构 */
   bool in_batch;
};

/* 耗时最长的一段；全为 0 时返回 PAN_BATCH_TIMING_SEGMENTS（"none"）。并列时取
 * 枚举里靠前的一段，顺序固定，同一份读数每次判出同一段。 */
static inline enum pan_batch_timing_segment
pan_batch_timing_dominant(const struct pan_batch_timing *t)
{
   enum pan_batch_timing_segment dominant = PAN_BATCH_TIMING_SEGMENTS;
   uint64_t longest = 0;

   for (unsigned i = 0; i < PAN_BATCH_TIMING_SEGMENTS; i++) {
      if (t->ns[i] > longest) {
         longest = t->ns[i];
         dominant = (enum pan_batch_timing_segment)i;
      }
   }

   return dominant;
}

static inline const char *
pan_batch_timing_segment_name(enum pan_batch_timing_segment segment)
{
   static const char *const names[PAN_BATCH_TIMING_SEGMENTS + 1] = {
      "front", "setfb", "lookup", "init", "pool", "csf_init", "submit", "wait",
      "cleanup", "none",
   };

   return names[segment];
}

/* 开关只在第一次调用读一次：进程内改环境变量不生效，重启进程生效。 */
static inline bool
pan_batch_timing_enabled(void)
{
   static int enabled = -1;

   if (enabled < 0)
      enabled = debug_get_bool_option("RK_UMD_D3D9_TIMING", false) ? 1 : 0;
   return enabled != 0;
}

/* 取时刻。开关关闭时返回 0，调用方据此跳过整段计时，关闭时不读时钟。 */
static inline uint64_t
pan_batch_timing_begin(void)
{
   return pan_batch_timing_enabled() ? (uint64_t)os_time_get_nano() : 0;
}

/* 把 start 到现在的纳秒数加进 field。start 为 0（开关关闭）时什么都不做。 */
static inline void
pan_batch_timing_add(uint64_t *field, uint64_t start)
{
   if (start)
      *field += (uint64_t)os_time_get_nano() - start;
}

#endif /* PAN_BATCH_TIMING_H */
