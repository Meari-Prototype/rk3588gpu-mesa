/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 每笔补丁绘制的计划的纯逻辑：把一次绘制（顶点数、实例数）与外壳的输出布局
 * 落成各缓冲的字节数与三段派发的网格。
 *
 * 细分链有四块 CPU 能计算大小的缓冲：外壳输出（每补丁一段，步长由 poly 按补丁
 * 常量与逐顶点输出排出）、每个补丁的坐标分配表、每个补丁的索引计数、输出绘制
 * 参数（五个字，前缀和写前三个）。软件顶点着色器的输出缓冲单独计算：每个顶点的
 * 每个输出占一个 vec4。补丁的域点坐标由细分器在绘制时从 GPU 专用的 heap 分，
 * 不进这里的计划。
 *
 * 补丁按整块取：每实例补丁数 = 顶点数 ÷ 每补丁控制点数，余数丢弃。D3D 的补丁
 * 列表按整块取顶点，最后一个不足一块的补丁不画；被丢弃的顶点仍要经过软件顶点
 * 着色器，所以软件顶点输出缓冲按全部顶点数分配。补丁总数 = 每实例补丁数 × 实例数。
 * 顶点数不足一个补丁或实例数为 0 时没有要画的东西，这不是错误。
 *
 * 计划写成头文件里的纯函数，驱动与主机单测调用同一份：电脑上没有能执行细分的
 * 设备，单测是本机唯一能核尺寸与网格的途径。尺寸先按 64 位计算，每一步超过 32 位
 * 就丢弃这次绘制并写出是哪一块超限：结构里的尺寸都是 32 位，截断后各段会读到
 * 别的缓冲。
 *
 * 文件的末段是细分 heap 的每笔上界与换批（pan_tess_heap_patch_counts、
 * pan_tess_heap_draw_bound、pan_tess_heap_decide、pan_tess_heap_account）：本批
 * 剩余空间不够容纳这一笔的上界时先交出本批，上界超过整块的一笔独占新批次；
 * 上界按细分因子的上限算，比实际用量大得多。取值与理由见
 * rk3588gpu-win/docs/d3d11/tessellation/dispatch-chain/design.md 的"细分 heap"一节。
 */
// 文档：D11-TESS-CHAIN、D11-TESS-PATCH

#ifndef PAN_TESS_PLAN_H
#define PAN_TESS_PLAN_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "compiler/shader_enums.h"
#include "util/bitscan.h"
#include "pan_tess_caps.h"
#include "panfrost/lib/pan_tess_draw.h"

/* 计划的结论。只有 PAN_TESS_PLAN_OK 表示有要画的东西；NO_PATCHES 是合法的空
 * 绘制（顶点数不足一个补丁或实例数为 0），其余是拒绝，调用方丢弃这次绘制并把
 * 原因与失败取值写进日志。 */
enum pan_tess_plan_status {
   PAN_TESS_PLAN_OK = 0,

   /* 顶点数不足一个补丁，或实例数为 0：没有补丁可画。 */
   PAN_TESS_PLAN_NO_PATCHES,

   /* 每补丁控制点数不在 1～32。0 是"非补丁拓扑"的记号，但一次补丁绘制没有可
    * 用的控制点数；33 以上没有对应的补丁大小。 */
   PAN_TESS_PLAN_INPUT_CP_COUNT,

   /* 外壳声明的输出控制点数超过 32（0 合法：D3D11 允许外壳不输出控制点）。它决定
    * 外壳的工作组宽度与输出缓冲的步长，越界没有可夹的合法值。 */
   PAN_TESS_PLAN_OUTPUT_CP_COUNT,

   /* 外壳输出的步长为 0 或不是 4 的倍数。步长在编译外壳的计算变体时从 poly 的
    * 布局决定（poly_tcs_output_stride），至少含六个细分因子的 float，正常路径不会
    * 为 0；为 0 说明调用方还没有编外壳的变体。 */
   PAN_TESS_PLAN_HULL_LAYOUT,

   /* 补丁总数超过 32 位。 */
   PAN_TESS_PLAN_PATCH_COUNT,

   /* 软件顶点输出缓冲的字节数超过 32 位。 */
   PAN_TESS_PLAN_VERTEX_OUTPUT_SIZE,

   /* 外壳输出缓冲的字节数超过 32 位。 */
   PAN_TESS_PLAN_TCS_OUTPUT_SIZE,

   /* 坐标分配表或计数缓冲的字节数超过 32 位（两者都是每补丁一个字）。 */
   PAN_TESS_PLAN_PARAM_BUFFERS,

   /* 四块参数缓冲的总字节数超过 32 位。各块都不超限、相加之后超限。 */
   PAN_TESS_PLAN_PARAM_BLOCK_SIZE,

   /* 调用方没有绑外壳着色器。计划拿不到输出控制点数与输出步长，无法分配。 */
   PAN_TESS_PLAN_NO_HULL,
};

/* 每种结论一句英文。日志按 ssh 传回，程序输出的字符串不用中文。 */
static inline const char *
pan_tess_plan_status_str(enum pan_tess_plan_status status)
{
   switch (status) {
   case PAN_TESS_PLAN_OK:
      return "ok";
   case PAN_TESS_PLAN_NO_PATCHES:
      return "no whole patch in the draw (the remainder is dropped)";
   case PAN_TESS_PLAN_INPUT_CP_COUNT:
      return "the patch control point count is out of range";
   case PAN_TESS_PLAN_OUTPUT_CP_COUNT:
      return "the output control point count is out of range";
   case PAN_TESS_PLAN_HULL_LAYOUT:
      return "the hull output layout is unknown (zero or unaligned stride)";
   case PAN_TESS_PLAN_PATCH_COUNT:
      return "the patch count exceeds 32 bits";
   case PAN_TESS_PLAN_VERTEX_OUTPUT_SIZE:
      return "the software vertex output buffer size exceeds 32 bits";
   case PAN_TESS_PLAN_TCS_OUTPUT_SIZE:
      return "the hull output buffer size exceeds 32 bits";
   case PAN_TESS_PLAN_PARAM_BUFFERS:
      return "the coordinate allocation or count buffer size exceeds 32 bits";
   case PAN_TESS_PLAN_PARAM_BLOCK_SIZE:
      return "the tessellation parameter block size exceeds 32 bits";
   case PAN_TESS_PLAN_NO_HULL:
      return "no hull shader is bound";
   default:
      return "unknown reason";
   }
}

/* 一次补丁绘制里由绘制调用与外壳决定的值。
 *
 * vertex_count 是每实例的顶点数（带索引绘制时是索引数），不是补丁数。实例数
 * 来自绘制本身，起始实例只改逐实例数据的取数偏移，不改补丁的个数。
 *
 * input_cp_count 是 pipe 的 set_patch_vertices 记下的每补丁控制点数（上下文里的
 * patch_vertices），output_cp_count 是外壳声明的输出控制点数。两者可以不同：外壳
 * 可以把输入的控制点数量改写成另一数量。
 *
 * output_stride 是每个补丁在外壳输出缓冲里的字节步长，取 poly 的
 * poly_tcs_output_stride。vertex_outputs 是软件顶点着色器写进顶点输出缓冲的输出
 * 掩码（每位的含义见 compiler/shader_enums.h 的 gl_varying_slot），缓冲的字节数
 * 由掩码里置位的个数决定。 */
struct pan_tess_draw_info {
   uint32_t vertex_count;
   uint32_t instance_count;
   uint32_t input_cp_count;
   uint32_t output_cp_count;
   uint32_t output_stride;
   uint64_t vertex_outputs;
};

/* 一次补丁绘制的计划。status 为 OK 时其余字段都已填好；NO_PATCHES 与拒绝时
 * 其余字段全为 0（拒绝另填 fail_value），调用方据此跳过分配与派发。
 *
 * 四块参数缓冲（外壳输出、坐标分配表、计数、输出绘制参数）在批内存池里排成
 * 一段，address 由调用方分配后填进 poly_tess_params；软件顶点输出缓冲是另一块。
 *
 * 三段网格：
 *  - 软件顶点着色器：工作组 1×1×1，工作组数（顶点数，实例数，1），因此工作组数
 *    就是线程数，每个（顶点，实例）一个线程。与几何着色器的软件顶点变体同一
 *    派发方式。
 *  - 外壳：工作组宽度（输出控制点数，1，1），工作组数（每实例补丁数，实例数，1），
 *    每个补丁一个工作组。1～32 个控制点的补丁都由同一个计算程序执行，宽度取输出
 *    控制点数，因为 poly 把调用号落在组内线程号上；输出 0 个控制点时宽度取 1。
 *  - 细分器：每补丁一个线程，线程数就是补丁总数；工作组宽度是内核编死的 64
 *    （pan_tess.h 的 PAN_TESS_KERNEL_WG_SIZE），派发入口按这个线程数换算工作组数。
 */
struct pan_tess_draw_plan {
   enum pan_tess_plan_status status;

   /* 拒绝时出问题的那一项的 64 位取值：控制点数、步长、补丁总数或字节数。 */
   uint64_t fail_value;

   /* 每实例补丁数（余数丢弃）与展开实例后的补丁总数。 */
   uint32_t patches_per_instance;
   uint32_t patch_count;

   /* 各缓冲的字节数。vertex_output_bytes 是软件顶点输出缓冲，单独一块；
    * param_block_bytes 是外壳输出、坐标分配表、计数与输出绘制参数四块之和。 */
   uint32_t vertex_output_bytes;
   uint32_t tcs_output_bytes;
   uint32_t coord_alloc_bytes;
   uint32_t count_bytes;
   uint32_t out_draw_bytes;
   uint32_t param_block_bytes;

   /* 三段网格。前两个按工作组数给（组内大小见上），细分器按线程数给。 */
   uint32_t vs_grid[3];
   uint32_t hull_grid[3];
   uint32_t hull_wg[3];
   uint32_t tess_threads;
};

/* 填 *out 的结论与各字段。返回 out->status。
 *
 * 次序：先核由声明定死的取值（控制点数、外壳输出步长），再按与 PanVK 共用的纯函数
 * 算补丁数与四块参数缓冲的字节数，再算软件顶点输出缓冲，最后填网格。每一处超限都丢弃整笔绘制，不截断、不夹到合法值：
 * 截断后各段会按错误的地址与数量读写，画错比不画难查。
 *
 * 调用方不需要先清零 *out：本函数在入口清零，失败时除 status 与 fail_value 外
 * 都是 0。 */
static inline enum pan_tess_plan_status
pan_tess_plan_draw(struct pan_tess_draw_plan *out,
                   const struct pan_tess_draw_info *in)
{
   memset(out, 0, sizeof(*out));

   if (in->input_cp_count < PAN_TESS_MIN_PATCH_VERTICES ||
       in->input_cp_count > PAN_TESS_MAX_PATCH_VERTICES) {
      out->status = PAN_TESS_PLAN_INPUT_CP_COUNT;
      out->fail_value = in->input_cp_count;
      return out->status;
   }

   /* 0～32：0 是 D3D11 允许的"外壳不输出控制点"（pan_tess_caps.h） */
   if (!pan_tess_output_cp_count_ok(in->output_cp_count)) {
      out->status = PAN_TESS_PLAN_OUTPUT_CP_COUNT;
      out->fail_value = in->output_cp_count;
      return out->status;
   }

   /* 步长至少含六个细分因子的 float（二十四个字节）；0 说明外壳的计算变体还没编，
    * 布局尚未产生。不是 4 的倍数时 poly_tess_params 的 tcs_stride_el 会丢余数，
    * 每个补丁的起始地址跟着错。 */
   if (in->output_stride == 0 || (in->output_stride & 3) != 0) {
      out->status = PAN_TESS_PLAN_HULL_LAYOUT;
      out->fail_value = in->output_stride;
      return out->status;
   }

   /* 补丁数与四块参数缓冲（外壳输出、坐标分配表、计数、输出绘制参数）的尺寸用与
    * PanVK 共用的纯函数算（src/panfrost/lib/pan_tess_draw.h）：补丁数、坐标分配表与
    * 计数、外壳输出缓冲、四块总和依次核 32 位。补丁数很大时坐标分配表先超过 32 位，
    * 先报它才说明是哪一块放不下。 */
   struct pan_tess_sizes sizes;

   switch (pan_tess_draw_sizes(&sizes, in->vertex_count, in->instance_count,
                               in->input_cp_count, in->output_stride / 4)) {
   case PAN_TESS_SIZE_OK:
      break;
   case PAN_TESS_SIZE_PATCHES:
      out->status = PAN_TESS_PLAN_PATCH_COUNT;
      out->fail_value = sizes.fail_value;
      return out->status;
   case PAN_TESS_SIZE_BUFFERS:
      out->status = PAN_TESS_PLAN_PARAM_BUFFERS;
      out->fail_value = sizes.fail_value;
      return out->status;
   case PAN_TESS_SIZE_TCS_BUFFER:
      out->status = PAN_TESS_PLAN_TCS_OUTPUT_SIZE;
      out->fail_value = sizes.fail_value;
      return out->status;
   case PAN_TESS_SIZE_TOTAL:
   default:
      out->status = PAN_TESS_PLAN_PARAM_BLOCK_SIZE;
      out->fail_value = sizes.fail_value;
      return out->status;
   }

   /* 余数丢弃：顶点数不足一个补丁时没有补丁；实例数为 0 时展开后也没有补丁。
    * 两者都不是错误，不分配、不派发。 */
   if (sizes.nr_patches == 0) {
      memset(out, 0, sizeof(*out));
      out->status = PAN_TESS_PLAN_NO_PATCHES;
      return out->status;
   }

   /* 软件顶点输出缓冲（gallium 独有：软件顶点着色器把控制点写进这一块）：每个顶点
    * 的每个输出一个 vec4。按全部顶点数分配，被余数丢掉的那几个顶点也经过软件顶点
    * 着色器。 */
   uint64_t vertex_output_bytes = in->vertex_count;
   if (!pan_tess_mul32(&vertex_output_bytes, in->instance_count) ||
       !pan_tess_mul32(&vertex_output_bytes,
                       util_bitcount64(in->vertex_outputs)) ||
       !pan_tess_mul32(&vertex_output_bytes, 16)) {
      out->status = PAN_TESS_PLAN_VERTEX_OUTPUT_SIZE;
      out->fail_value = vertex_output_bytes;
      return out->status;
   }

   out->status = PAN_TESS_PLAN_OK;
   out->patches_per_instance = sizes.patches_per_instance;
   out->patch_count = sizes.nr_patches;
   out->vertex_output_bytes = (uint32_t)vertex_output_bytes;
   out->tcs_output_bytes = sizes.tcs_buffer_size;
   out->coord_alloc_bytes = sizes.coord_allocs_size;
   out->count_bytes = sizes.counts_size;
   out->out_draw_bytes = sizes.out_draws_size;
   out->param_block_bytes = sizes.total_size;
   const uint64_t patch_count = sizes.nr_patches;
   const uint32_t patches_per_instance = sizes.patches_per_instance;

   out->vs_grid[0] = in->vertex_count;
   out->vs_grid[1] = in->instance_count;
   out->vs_grid[2] = 1;

   out->hull_grid[0] = patches_per_instance;
   out->hull_grid[1] = in->instance_count;
   out->hull_grid[2] = 1;

   /* 工作组宽度 = 输出控制点数（poly 把调用号落在组内线程号上）；0 个输出控制点时
    * 每补丁仍要一个线程写细分因子与补丁常量 */
   out->hull_wg[0] = in->output_cp_count ? in->output_cp_count : 1;
   out->hull_wg[1] = 1;
   out->hull_wg[2] = 1;

   out->tess_threads = (uint32_t)patch_count;

   return out->status;
}

/* ---- 细分 heap 的每笔上界与换批 ---- */

/* 细分因子的上界：偶划分与整数划分是 64、奇划分是 63（`src/poly/cl/tessellator.h`
 * 的 `POLY_TESS_MAX_EVEN_TESSELLATION_FACTOR` 与 `POLY_TESS_MAX_ODD_TESSELLATION_FACTOR`，
 * 等值线的密度上限也是 64）。一条边上的点数与划分无关，等于因子加一，所以按 64 算
 * 同时覆盖奇划分。上界因此与本笔实际用到的划分无关：外壳与域声明的划分不必传进来。 */
#define PAN_TESS_HEAP_MAX_FACTOR 64u

/* 一个补丁在细分 heap 里的点数与索引数，按因子 factor 与整数划分的奇偶算
 *（factor 为奇时按奇划分的算式，为偶时按偶划分）。算式逐项照
 * `src/poly/cl/tessellator.h`：四边形在第 1305～1330 行与第 1446～1465 行，三角形在
 * 第 944～970 行与第 1071～1081 行，等值线在第 763～801 行。factor 超出 1～64 时按
 * 上限 64 算：上界只能偏大，不能偏小。
 *
 * 域不是等值线也不是三角形时按四边形算（未指定的域在参数换算处已被拒绝，这里只是
 * 不让上界偏小：四边形是点数最多的一种）。 */
struct pan_tess_heap_patch {
   uint32_t points;
   uint32_t indices;
};

static inline struct pan_tess_heap_patch
pan_tess_heap_patch_counts(enum tess_primitive_mode domain, bool point_mode,
                           uint32_t factor)
{
   const uint32_t f = factor < 1 ? 1 : (factor > PAN_TESS_HEAP_MAX_FACTOR
                                           ? PAN_TESS_HEAP_MAX_FACTOR
                                           : factor);
   /* 整数划分下因子为奇时按奇划分：奇划分每次少一个点（63 级一条边 64 个点，
    * 64 级 65 个点），索引数也跟着少 */
   const bool odd = (f & 1) != 0;
   const uint32_t edge = f + 1;

   switch (domain) {
   case TESS_PRIMITIVE_ISOLINES: {
      /* 每条线 edge 个点，线数是密度那条边上点数减一 */
      const uint32_t lines = edge - 1;
      const uint32_t points = edge * lines;

      return (struct pan_tess_heap_patch){
         .points = points,
         .indices = point_mode ? points : lines * (edge - 1) * 2,
      };
   }

   case TESS_PRIMITIVE_TRIANGLES: {
      /* 因子 1 时三条外环边各一个点、没有内环，细分器写一个三角形 */
      if (f == 1)
         return (struct pan_tess_heap_patch){.points = 3, .indices = 3};

      /* 三条外环边的点减去三个重合的顶点，加内环各环的点。内环因子同为上限，环数
       * 取 (内环边点数 ÷ 2) - 1；偶划分多算中心点一个 */
      const uint32_t outside = 3 * edge;
      const uint32_t inside = edge;
      const uint32_t rings = (inside >> 1) - 1;
      const uint32_t even = odd ? 0 : 1;
      const uint32_t points = outside - 3 + 3 * rings * (rings + even) + even;

      if (point_mode)
         return (struct pan_tess_heap_patch){.points = points, .indices = points};

      /* 索引数：每个环按它那一圈的点写三角形，奇划分多三个 */
      const uint32_t nr = (inside + 1) >> 1;
      const uint32_t nr18 = nr * 18;
      const uint32_t indices = (nr18 - 27) * inside + 3 * outside -
                               nr18 * (nr - 1) + (odd ? 3 : 0);

      return (struct pan_tess_heap_patch){.points = points, .indices = indices};
   }

   case TESS_PRIMITIVE_QUADS:
   default: {
      /* 两条外环边各 edge 个点：外圈 4 × edge 减四个角，内部 (edge - 2)^2 */
      const uint32_t points = edge * edge;

      if (point_mode)
         return (struct pan_tess_heap_patch){.points = points, .indices = points};

      /* 索引数：三角形按圈写，两条内环各 edge 个点；奇划分在两环同奇偶时多六个 */
      const uint32_t rings = (edge + 1) >> 1;
      const uint32_t outer_pts = 4 * edge;
      const uint32_t inner_pts = 2 * edge;
      uint32_t indices = outer_pts * 3 + 12 * rings * inner_pts -
                         inner_pts * 18 - 24 * rings * (rings - 1);

      if (odd)
         indices += 6;

      return (struct pan_tess_heap_patch){.points = points, .indices = indices};
   }
   }
}

/* 一个补丁在细分 heap 里的字节数上界，因子取上界（`PAN_TESS_HEAP_MAX_FACTOR`）：
 * 域点每个 8 字节、整个分配按 16 字节对齐（`poly_heap_alloc_points` 与
 * `poly_heap_alloc_offs`），索引每个 4 字节。因子按上限取，所以每个补丁都按本笔
 * 可能出现的最大细分级别算。
 *
 * 上界比实际用量大得多（16 级的四边形补丁实际只用 8,464 字节，上界是它的 15.6 倍）：
 * 补丁的细分因子在 GPU 上按外壳的输出算，CPU 读不到，只能按上限估。放宽上界的办法
 * 是日后按 `RK_TESS_DEBUG` 位 0 的用量行收紧，见
 * `rk3588gpu-win/docs/d3d11/tessellation/dispatch-chain/design.md`。 */
static inline uint32_t
pan_tess_heap_patch_bound(enum tess_primitive_mode domain, bool point_mode)
{
   const struct pan_tess_heap_patch c =
      pan_tess_heap_patch_counts(domain, point_mode, PAN_TESS_HEAP_MAX_FACTOR);

   return ((8 * c.points + 15) & ~15u) + 4 * c.indices;
}

/* 一笔补丁绘制在细分 heap 里的字节数上界：补丁总数 × 每补丁上界，再加 12 字节。
 * 多出的 12 字节是整笔的索引缓冲：前缀和按总数一次分出来、按 16 字节对齐，最多多
 * 出 12 字节；每个补丁的域点各自对齐，已在每补丁上界里。
 *
 * 按 64 位算：32768 个四边形三角形输出的补丁是 4,329,046,028 字节，32 位会绕回成
 * 不到 34 MB，换批判定随之当成装得下。补丁总数为 0 时上界为 0（没有要分的东西）。 */
static inline uint64_t
pan_tess_heap_draw_bound(enum tess_primitive_mode domain, bool point_mode,
                         uint32_t patch_count)
{
   if (patch_count == 0)
      return 0;

   return (uint64_t)patch_count *
             pan_tess_heap_patch_bound(domain, point_mode) +
          12;
}

/* 换批判定：这一笔要不要先交出本批。
 *
 *  - 本批还没有细分用量（bound_used 为 0）时不移交：空批也放不下这一笔，再交一次
 *    只多一次批次切换，这一笔照样要独占新批。调用方随后用
 *    pan_tess_heap_account 把整块记满，本批之后不再放细分绘制。
 *  - 上界超过整块的一笔放进新批次独占，不拆、不跳过：拆笔或跳过会丢掉本可画出的
 *    绘制，而整块是上限，独占最坏也只丢这一笔，与不换批时相同。
 *  - 其余情形按剩余空间判：剩余不够容纳这一笔就先交出本批。 */
enum pan_tess_heap_action {
   /* 本批能容纳这一笔，接着在本批里画 */
   PAN_TESS_HEAP_KEEP = 0,

   /* 先交出本批，在新批次里画这一笔 */
   PAN_TESS_HEAP_HANDOVER,
};

static inline enum pan_tess_heap_action
pan_tess_heap_decide(uint64_t bound_used, uint64_t draw_bound,
                     uint64_t heap_size)
{
   if (bound_used == 0)
      return PAN_TESS_HEAP_KEEP;

   /* 先判已用是否已到整块，再减：两者都小于 2^31，相减不会绕回 */
   if (bound_used >= heap_size || draw_bound > heap_size - bound_used)
      return PAN_TESS_HEAP_HANDOVER;

   return PAN_TESS_HEAP_KEEP;
}

/* 把这一笔的上界记进本批的累计值，返回新的累计值。超过整块的一笔记满整块（不记
 * 真实上界：累计值的用途只是判本批还能不能放下一笔，记满使之后的每一笔都先交出）。 */
static inline uint64_t
pan_tess_heap_account(uint64_t bound_used, uint64_t draw_bound,
                      uint64_t heap_size)
{
   const uint64_t add = draw_bound < heap_size ? draw_bound : heap_size;
   const uint64_t sum = bound_used + add;

   return sum < heap_size ? sum : heap_size;
}

#endif /* PAN_TESS_PLAN_H */
