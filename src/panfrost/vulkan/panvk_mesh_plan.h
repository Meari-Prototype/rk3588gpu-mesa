/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-MESH

#ifndef PANVK_MESH_PLAN_H
#define PANVK_MESH_PLAN_H

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "poly/geometry.h"
#include "util/macros.h"

/* rk3588gpu-win：网格与任务着色器模拟的控制块、heap 划分、批计划与查找的纯计算。
 *
 * 每条 GPU 队列的 poly heap 起点是控制区，放着网格控制块 struct panvk_mesh_ctrl
 * 与两份前缀和参数 struct poly_geometry_params；控制区之后是网格区：先是每组一个
 * 32 位顶点数的数组（输出压缩用），再是各组的输出槽。有任务段时，控制区与网格区
 * 之间还有任务区：每个任务工作组一条记录，头 16 字节是派生的网格与组数，其后
 * 是 payload。
 *
 * 网格主段、光栅段、任务主段、驱动生成的准备内核与命令录制都只读这里给出的偏移与
 * 算式，没有第二份。控制块的字段由命令流在每一批之前写，着色器用
 * load_global(heap 起点 + offsetof) 读；格数、批数与压缩后的顶点号只在 GPU 上
 * 知道，因此 CPU 侧只算与绘制无关的部分（heap 划分）或在直接绘制时算一次。
 *
 * 全部函数是纯计算：不碰命令缓冲、不读设备、不分配。heap 的字节数在本文件里另行
 * 按数值写出（PANVK_MESH_HEAP_B），同时与 panvk_device.h 的 PANVK_POLY_HEAP_SIZE
 * 互相断言，见该常数的注释。
 */

/* 控制区的字节数：heap 起点到网格区（或任务区）之间。控制块本身只有一百多字节，
 * 其余留给两份前缀和参数，并留出以后加字段的余量；256 字节对齐的偏移与 64 字节
 * 对齐的区起点因此都能满足。 */
#define PANVK_MESH_CTRL_B 4096u

/* 任务区的字节数上限：一批的任务记录合计不超过 16 MiB。heap 是 64 MiB，留出网格区
 * 给至少一千多个输出槽；payload 取规范允许的上限 16384 字节时，16 MiB 恰好放下
 * 1023 条步长 16400 的记录。 */
#define PANVK_MESH_TASK_REGION_B (16u * 1024u * 1024u)

/* 一批的任务工作组数上限。每个任务组派生的网格组数不超过 2^22（Vulkan 的
 * maxTaskWorkGroupTotalCount），1023 × 2^22 < 2^32，任务批内的累计组数与
 * mesh_total 因此不会在 32 位溢出；1023 也是 16 MiB 除以最大记录步长的商。 */
#define PANVK_MESH_TASK_BATCH_MAX 1023u

/* 一批的网格工作组数上限：网格绘制的每维上限是 65535，一批不超过一维。
 * 与 panvk_mesh_layout.h 的 PANVK_MESH_MAX_BATCH_GROUPS 同值，判据是同一个。 */
#define PANVK_MESH_BATCH_MAX 65535u

/* 网格或任务网格每一维的上限。Vulkan 的 maxMeshWorkGroupCount 与
 * maxTaskWorkGroupCount 三个分量都是 65535。 */
#define PANVK_MESH_MAX_DIM 65535u

/* 网格或任务网格三轴之积的上限 2^22，即 Vulkan 的 maxMeshWorkGroupTotalCount 与
 * maxTaskWorkGroupTotalCount。 */
#define PANVK_MESH_MAX_TOTAL (1u << 22)

/* 一条队列的 poly heap 字节数。panvk_device.h 的 PANVK_POLY_HEAP_SIZE 是同一数值，
 * 但那个头依赖 Vulkan 运行时的类型，本文件与它的主机单测不包含它，因此按数值再写
 * 一份；同时包含两者时由下面的断言核对，改了其中一处而漏改另一处编不过。 */
#define PANVK_MESH_HEAP_B (64u * 1024 * 1024)

#ifdef PANVK_POLY_HEAP_SIZE
static_assert(PANVK_MESH_HEAP_B == PANVK_POLY_HEAP_SIZE,
              "the mesh heap size must match PANVK_POLY_HEAP_SIZE");
#endif

/* 准备内核的两种模式，写在控制块的 mode 字。 */
enum panvk_mesh_setup_mode {
   /* 读控制块的 grid，写 total 与批计划。间接绘制与直接绘制都用它算本次绘制的
    * 网格组数；直接绘制时 CPU 也算同一份。 */
   PANVK_MESH_SETUP_DRAW = 0,

   /* 读控制块的 mesh_total（本任务批派生的网格组数之和），按网格一批的组数写批
    * 计划。任务批之后用。 */
   PANVK_MESH_SETUP_AFTER_TASK = 1,
};

/* 网格控制块。除注明 64 位的三个查询地址之外，字段都是 32 位；着色器与命令流都按
 * offsetof 取偏移，因此字段的次序与对齐由这里唯一定义。字段分四组：本次绘制、heap
 * 划分、当前批、GPU 写的计数与查询地址。
 *
 * 命令流在每一批之前写当前批的字段，写完置 cs_flush_stores 并等写完成，作业才读。
 * 只读不写的划分字段在录制时写一次。 */
struct panvk_mesh_ctrl {
   /* 本次绘制：派发的三轴组数（有任务段时是任务网格，否则是网格）、三轴之积
    * （组数规则算出的值，为 0 表示不派发）、绘制号与视图号。 */
   uint32_t grid[3];
   uint32_t total;
   uint32_t draw_id;
   uint32_t view_index;

   /* heap 划分，取自 panvk_mesh_heap_plan。task_off 与 task_stride 在没有任务段时
    * 为 0。 */
   uint32_t task_off;
   uint32_t task_stride;
   uint32_t task_batch;
   uint32_t vcount_off;
   uint32_t slots_off;
   uint32_t slot_B;
   uint32_t mesh_batch;

   /* 当前批：任务批的起点与组数、网格批的起点与组数，都是批内的线性号。 */
   uint32_t task_first;
   uint32_t task_groups;
   uint32_t mesh_first;
   uint32_t mesh_groups;

   /* 准备内核：模式（enum panvk_mesh_setup_mode）、命令流写进的一批组数、准备内核
    * 写出的批数与末批组数。total 为 0 时 plan_n 与 plan_last 都是 0。 */
   uint32_t mode;
   uint32_t plan_B;
   uint32_t plan_n;
   uint32_t plan_last;

   /* GPU 写的计数：本任务批派生的网格组数之和、本网格批压缩后的顶点数。 */
   uint32_t mesh_total;
   uint32_t rast_vertices;

   /* 查询地址，0 表示不计：任务段与网格段的工作组调用数、网格的图元数。 */
   uint64_t task_inv_addr;
   uint64_t mesh_inv_addr;
   uint64_t mesh_prims_addr;
};

/* 两份前缀和参数的偏移，都按 256 字节对齐。第一份给顶点数数组（每组 4 字节），
 * 第二份给任务记录第 3 字的累计值（步长是任务记录的步长）。两份只写
 * count_buffer、input_primitives、count_buffer_stride 三项，其余字段留 0：
 * panlib_gs_prefix_sum 只读这三项。 */
#define PANVK_MESH_PREFIX_VCOUNT_OFF 256u
#define PANVK_MESH_PREFIX_TASK_OFF                                             \
   ALIGN_POT(PANVK_MESH_PREFIX_VCOUNT_OFF + sizeof(struct poly_geometry_params), \
             256)

/* 控制块与两份参数都在控制区之内，互不重叠。 */
static_assert(sizeof(struct panvk_mesh_ctrl) <= PANVK_MESH_PREFIX_VCOUNT_OFF,
              "the mesh control block must fit before the vertex-count prefix "
              "sum parameters");
static_assert(PANVK_MESH_PREFIX_VCOUNT_OFF +
                    sizeof(struct poly_geometry_params) <=
                 PANVK_MESH_PREFIX_TASK_OFF,
              "the two prefix sum parameter blocks must not overlap");
static_assert(PANVK_MESH_PREFIX_TASK_OFF +
                    sizeof(struct poly_geometry_params) <=
                 PANVK_MESH_CTRL_B,
              "both prefix sum parameter blocks must fit in the control area");

/* 任务记录的头与 payload 的偏移：头 16 字节是三个派生的网格（x、y、z，各
 * 32 位）与累计组数（第 3 个字，前缀和之后改成累计值），payload 从头的末尾起。
 * 任务段写记录头、网格段读记录头与 payload 都用这两个偏移。 */
#define PANVK_MESH_TASK_PAYLOAD_OFF 16u
#define PANVK_MESH_TASK_COUNT_OFF (PANVK_MESH_TASK_PAYLOAD_OFF - sizeof(uint32_t))

static_assert(PANVK_MESH_TASK_COUNT_OFF + sizeof(uint32_t) <=
                 PANVK_MESH_TASK_PAYLOAD_OFF,
              "the task record group count must fit in the record header");

/* 一个任务工作组的记录步长：头（派生的 x、y、z 与组数）加上按 16 字节取整的
 * payload。payload 超过规范上限 16384 字节时由调用方拒绝，不在此处折算。 */
static inline uint32_t
panvk_mesh_task_stride(uint32_t payload_B)
{
   return PANVK_MESH_TASK_PAYLOAD_OFF + ALIGN_POT(payload_B, 16);
}

/* 一批的任务工作组数：记录合计不超过任务区，且不超过 1023。步长为 0 时没有任务
 * 段，返回 0。 */
static inline uint32_t
panvk_mesh_task_batch(uint32_t task_stride)
{
   if (task_stride == 0)
      return 0;

   const uint32_t fit = PANVK_MESH_TASK_REGION_B / task_stride;

   return MIN2(fit, PANVK_MESH_TASK_BATCH_MAX);
}

/* 一条队列 heap 的划分。字节数都从 heap 起点算起。 */
struct panvk_mesh_heap_plan {
   /* 任务区起点与一批的任务组数。没有任务段时两个都是 0。 */
   uint32_t task_off;
   uint32_t task_batch;

   /* 顶点数数组起点、输出槽区起点与一批的网格组数。 */
   uint32_t vcount_off;
   uint32_t slots_off;
   uint32_t mesh_batch;
};

/* 一批放得下多少个输出槽：网格区起点之后先是顶点数数组（每组 4 字节，按 64 字节
 * 取整），再是这么多个槽，合计不超过 heap。槽大小为 0 时返回 0。 */
static inline uint32_t
panvk_mesh_batch_capacity(uint32_t mesh_base, uint32_t slot_B)
{
   if (slot_B == 0)
      return 0;

   /* 找满足条件的最大组数：条件的左边随组数单调增，二分与逐项试的结果相同。 */
   uint32_t lo = 0, hi = PANVK_MESH_BATCH_MAX;

   while (lo < hi) {
      const uint32_t mid = (lo + hi + 1) / 2;
      const uint64_t end = (uint64_t)mesh_base + ALIGN_POT(4ull * mid, 64) +
                           (uint64_t)mid * slot_B;

      if (end <= PANVK_MESH_HEAP_B)
         lo = mid;
      else
         hi = mid - 1;
   }

   return lo;
}

/* 由输出槽大小与任务记录步长算 heap 划分。task_stride 为 0 表示没有任务段：网格区
 * 从控制区之后起，顶点数数组在 4096。有任务段时任务区占控制区之后的
 * align(task_batch × task_stride, 64) 字节，网格区紧随其后。 */
static inline struct panvk_mesh_heap_plan
panvk_mesh_heap_plan(uint32_t slot_B, uint32_t task_stride)
{
   struct panvk_mesh_heap_plan plan = {0};
   uint32_t mesh_base = PANVK_MESH_CTRL_B;

   if (task_stride != 0) {
      plan.task_off = PANVK_MESH_CTRL_B;
      plan.task_batch = panvk_mesh_task_batch(task_stride);
      mesh_base += (uint32_t)ALIGN_POT(
         (uint64_t)plan.task_batch * task_stride, 64);
   }

   plan.vcount_off = mesh_base;
   plan.mesh_batch = panvk_mesh_batch_capacity(mesh_base, slot_B);
   plan.slots_off =
      mesh_base + (uint32_t)ALIGN_POT(4ull * plan.mesh_batch, 64);

   return plan;
}

/* 总组数按一批的组数分成的批数与末批的组数。总数为 0 或一批为 0 时两个都是 0；
 * 末批的组数在 1 到一批的组数之间。命令流的循环只有"减 1 判 0"与"末批换组数"，
 * 因此批计划只留这两个数。 */
static inline void
panvk_mesh_batch_plan(uint32_t total, uint32_t batch, uint32_t *n,
                      uint32_t *last)
{
   if (total == 0 || batch == 0) {
      *n = 0;
      *last = 0;
      return;
   }

   *n = total / batch + (total % batch != 0);
   *last = total - (*n - 1) * batch;
}

/* 应用派发的三轴组数（EmitMeshTasksEXT 的三个数，或网格绘制的三轴组数）之积。
 * 任一维为 0、任一维超过 65535 或之积（按 64 位乘）超过 2^22 时为 0，表示不
 * 派发；判定的次序不影响结果。 */
static inline uint32_t
panvk_mesh_emit_count(uint32_t x, uint32_t y, uint32_t z)
{
   if (x == 0 || y == 0 || z == 0)
      return 0;

   if (x > PANVK_MESH_MAX_DIM || y > PANVK_MESH_MAX_DIM || z > PANVK_MESH_MAX_DIM)
      return 0;

   const uint64_t product = (uint64_t)x * y * z;

   return product > PANVK_MESH_MAX_TOTAL ? 0 : (uint32_t)product;
}

/* 在 n 项包含本项的累计值里，二分查找累计值大于 v 的第一项，返回它的下标。
 * 判定与着色器里的循环相同：中项的累计值大于 v 时把上界移到中项，否则把下界移到
 * 中项之后；最多 10 轮（n 不超过 1024）。调用方保证 v 小于末项的累计值，因此返回
 * 的下标总在 [0, n)。 */
static inline uint32_t
panvk_mesh_find_first_greater(const uint32_t *incl, uint32_t n, uint32_t v)
{
   assert(n > 0);
   assert(incl[n - 1] > v);

   uint32_t lo = 0, hi = n - 1;

   while (lo < hi) {
      const uint32_t mid = (lo + hi) / 2;

      if (incl[mid] > v)
         hi = mid;
      else
         lo = mid + 1;
   }

   return lo;
}

/* 压缩后的顶点号 v 拆成组、图元与角：先查累计值大于 v 的第一组 g，本地号 = v −
 * 前一组的累计值，图元 = 本地号 ÷ 每图元的顶点数，角 = 本地号 mod 每图元的顶点数。
 * 组号是这一批内的组号，加 mesh_first 才是应用线性组号。 */
static inline void
panvk_mesh_decode_compact(const uint32_t *incl, uint32_t n, uint32_t v,
                          uint32_t prim_verts, uint32_t *group, uint32_t *prim,
                          uint32_t *corner)
{
   assert(prim_verts > 0);

   const uint32_t g = panvk_mesh_find_first_greater(incl, n, v);
   const uint32_t local = v - (g > 0 ? incl[g - 1] : 0);

   *group = g;
   *prim = local / prim_verts;
   *corner = local % prim_verts;
}

/* 网格线性号 L 在任务记录里的归属：查累计值大于 L 的第一条记录 t，本地号 =
 * L − 前一条的累计值。L 是这一批内的网格组号，加 mesh_first 才是本任务批内的
 * 线性号。三轴组号由调用方按记录 t 的 x、y 还原（panvk_mesh_lin_to_xyz）。 */
static inline void
panvk_mesh_task_map(const uint32_t *incl, uint32_t n, uint32_t L, uint32_t *task,
                    uint32_t *local)
{
   const uint32_t t = panvk_mesh_find_first_greater(incl, n, L);

   *task = t;
   *local = L - (t > 0 ? incl[t - 1] : 0);
}

#endif /* PANVK_MESH_PLAN_H */
