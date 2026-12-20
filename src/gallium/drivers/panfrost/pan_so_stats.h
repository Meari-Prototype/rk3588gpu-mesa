/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 流输出两处结果换算的纯逻辑（驱动与主机单测共用一份）：流输出统计与溢出谓词的
 * 查询结果，以及 DrawAuto 的顶点数。
 *
 * 流输出统计只有一处来源：几何链的 pre-GS 在 GPU 上按流累加的三组计数
 *（panfrost_so_counters：写入量、需要量与截断次数）。几何着色器模拟开着时全部流输出
 * 都经几何链（顶点着色器的流输出由内部直通几何着色器承担，细分后面接几何着色器与
 * 域着色器字节码建的只做流输出对象同样经 pre-GS），所以每条流只有这一套计数。查询的
 * Begin / End 由命令流把计数拷进查询的结果缓冲，读结果时等结果缓冲写完再按两份快照
 * 相减；计数是 32 位累计，迟早绕回去，相减按无符号回绕算。
 *
 * 写成头文件里的静态函数与 pan_tess_stats.h 同一理由：电脑上没有能执行几何着色器的
 * 设备，单测是本机唯一能核这段算式的途径。
 */
// 文档：D11-TESS-TGSO

#ifndef PAN_SO_STATS_H
#define PAN_SO_STATS_H

#include <stdbool.h>
#include <stdint.h>

/* 一次查询的开始或结束快照里与被查询那条流有关的 GPU 计数。 */
struct pan_so_stats {
   /* 写出的图元数与生成的图元数 */
   uint32_t gpu_written;
   uint32_t gpu_needed;
   /* 这条流截断过的次数（每次截断加一，不是截掉的图元数） */
   uint32_t gpu_overflow;
   /* 任一条流截断过的次数：溢出谓词的 ANY 一种读它 */
   uint32_t gpu_any_overflow;
};

/* SO_STATISTICS 与按流的 SO_OVERFLOW_PREDICATE 的结果 */
struct pan_so_stats_result {
   /* 写出的图元数与需要量（图元数） */
   uint64_t written;
   uint64_t needed;
   /* 这条流溢出过：写出数追不上需要量，或 pre-GS 记过截断 */
   bool overflow;
};

/* 由开始与结束两份快照算一条流的结果。32 位累计，相减按无符号回绕算。 */
static inline struct pan_so_stats_result
pan_so_stats_convert(const struct pan_so_stats *start,
                     const struct pan_so_stats *end)
{
   const uint64_t written = (uint32_t)(end->gpu_written - start->gpu_written);
   const uint64_t needed = (uint32_t)(end->gpu_needed - start->gpu_needed);

   return (struct pan_so_stats_result){
      .written = written,
      .needed = needed,
      .overflow = written != needed ||
                  (uint32_t)(end->gpu_overflow - start->gpu_overflow) != 0,
   };
}

/* 任一流的溢出谓词：跨流的截断次数（pre-GS 在任一条流截断时都加它）。按流的结果
 * 不看这一格——那一条流没截断时别的流截断不算它溢出。 */
static inline bool
pan_so_stats_any_overflow(const struct pan_so_stats *start,
                          const struct pan_so_stats *end)
{
   return (uint32_t)(end->gpu_any_overflow - start->gpu_any_overflow) != 0;
}

/* DrawAuto 的顶点数：(目标已写到的字节位置 − 0 号顶点缓冲的偏移) ÷ 0 号顶点缓冲
 * 的步长。D3D 的 DrawAuto 只用 0 号槽的目标
 前端按 0 号顶点缓冲的资源取它（d3d10umd 的 InputAssembly.cpp）。
 *
 * 已写到的位置是目标缓冲里的绝对字节位置（目标偏移 + 已写入量），先按目标末尾夹住
 *（SOSetTargets 给的偏移可以越过目标末尾）。步长为 0（0 号槽没有绑顶点缓冲）时
 * 返回 0；不足一个顶点时同样返回 0。余数丢掉：D3D 只画整顶点。
 *
 * 几何着色器模拟开着时偏移在 GPU 上，同一算式由命令流执行（pan_csf.c 的
 * csf_emit_drawauto_args，单测按本函数核对它的逐位除法）；关着时偏移在 CPU 上，
 * 驱动直接调本函数。
 *
 * 减去顶点缓冲的偏移与 WARP、NVIDIA 一致（Intel UHD 770 不减）[推断]：公有的 DrawAuto 文档
 * 不给这个算式，取值来自 d3d11probe 的 so_drawauto 在 WARP、NVIDIA、Intel UHD 770 上画出的顶点数。 */
static inline unsigned
pan_so_drawauto_vertices(uint64_t filled, uint64_t end, uint64_t vb_offset,
                         unsigned stride)
{
   if (filled > end)
      filled = end;

   if (!stride || filled <= vb_offset)
      return 0;

   return (unsigned)((filled - vb_offset) / stride);
}

/* 命令流逐位长除的起始位：stride << k 不超过 2^31 − 1 的最高位 k（最多 30）。
 * csf_emit_drawauto_args 与下面的对照函数共用。 */
static inline int
pan_so_drawauto_top_bit(uint32_t stride)
{
   int top = 30;

   while (top > 0 && ((uint64_t)stride << top) > INT32_MAX)
      top--;

   return top;
}

/* pan_so_drawauto_vertices 在命令流里的写法（pan_csf.c 的 csf_emit_drawauto_args）逐步
 * 照抄成 C：命令流只有 32 位加法与对 0 的有符号比较，没有除法，按位试减。offs 是
 * 偏移槽里的值（相对目标偏移的已写入字节数）。要求 buffer_offset + buffer_size 不超过
 * 2^31 − 1（调用方核，越过时回退到 CPU）。单测按它核对命令流的算法与上面的算式
 * 逐值相同。 */
static inline unsigned
pan_so_drawauto_vertices_cs(uint32_t offs, uint32_t buffer_offset,
                            uint32_t buffer_size, uint32_t vb_offset,
                            uint32_t stride)
{
   if (!stride)
      return 0;

   const int32_t end = (int32_t)(buffer_offset + buffer_size);
   int32_t n = (int32_t)(buffer_offset + offs);
   uint32_t q = 0;

   if (n - end > 0)
      n = end;

   n -= (int32_t)vb_offset;

   if (n > 0) {
      for (int bit = pan_so_drawauto_top_bit(stride); bit >= 0; bit--) {
         const int32_t step = (int32_t)(stride << bit);

         n -= step;
         if (n < 0)
            n += step;
         else
            q += 1u << bit;
      }
   }

   return q;
}

#endif /* PAN_SO_STATS_H */
