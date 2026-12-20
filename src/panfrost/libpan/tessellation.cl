/*
 * Copyright 2024 Valve Corporation
 * Copyright 2023 Alyssa Rosenzweig
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-CC-PRE

/*
 * rk3588gpu-win：细分器、细分前缀和与细分间接绘制 setup 的内核（v10 及以上），包装
 * src/poly 的细分器。写法照 src/asahi/libagx/tessellator.cl、libagx/tessellation.cl
 * 与 libagx/geometry.cl；工作组的写法照 libpan 已有的
 * panlib_gs_setup_indirect 与 panlib_gs_prefix_sum（geometry.cl）。
 *
 * 与 libagx 的不同处：
 *
 *  - 前缀和改成 16 宽子组扫描、256 宽工作组。Mali v9+ 的子组固定 16 宽，
 *    poly_work_group_scan_inclusive_add() 的 32 宽子组、1024 宽工作组不能用。
 *
 *  - setup 内核写 CSF 要的工作组数：VS、TCS、细分器各一份
 *    VkDispatchIndirectCommand，不写 libagx 的"线程数加工作组大小"网格。
 *
 *  - 按工作组数派发时最后一个工作组会有多出来的线程（CSF 没有线程数派发），
 *    三个域内核按 p->nr_patches 挡掉越界的线程。libagx 按线程数派发，patch
 *    号天然不会越界。
 *
 *  - 溢出都不 abort：这次绘制的网格、数量与后续各段会读的指针清零，在
 *    heap->bottom 置溢出位。libagx 直接用 poly_heap_alloc_offs()，溢出时
 *    printf 加 abort。TCS 补丁统计只在绘制没被丢弃时累加：丢了绘制时 VS 与
 *    TCS 的工作组数是 0，没有调用可计。
 *
 * 细分器每个补丁的点分配（poly_heap_alloc_points）在 src/poly/cl/tessellator.h
 * 里，三个域内核只做包装，不改它的分配策略。
 */

#include "compiler/libcl/libcl.h"
#include "compiler/libcl/libcl_vk.h"
#include "compiler/shader_enums.h"
#include "poly/cl/tessellator.h"

#if PAN_ARCH >= 10

/* v9+ 的子组固定 16 宽 */
#define PAN_TESS_SUBGROUP_SIZE 16

/* 子组总和的扫描需要每个子组占一条 lane，所以组内子组数等于子组宽度 */
#define PAN_TESS_WG_SIZE (PAN_TESS_SUBGROUP_SIZE * PAN_TESS_SUBGROUP_SIZE)

/* 细分器内核的工作组宽度，与 libagx 的 KERNEL(64) 相同 */
#define PAN_TESS_PATCH_WG_SIZE 64

/* 分配失败时置在 heap->bottom 上的位，与 geometry.cl 的 PAN_GS_HEAP_OVERFLOW
 * 同一个位置。要求 heap->size < 2^31。
 */
#define PAN_TESS_HEAP_OVERFLOW (1u << 31)

/*
 * *out = a * b；乘积超过 32 位时返回 false。只做 32x32 乘法：LLVM 会把溢出检查
 * 变成 umul.with.overflow，SPIR-V 转换器把它加宽成 i128 后拒绝编译。
 */
static inline bool
pan_tess_mul32(uint a, uint b, uint *out)
{
   uint64_t prod = (uint64_t)a * b;
   *out = (uint)prod;
   return (prod >> 32) == 0;
}

/*
 * 从 heap 分 size_B 字节。放不下时返回 false，*offs_B 为 0；失败的尝试会撤回，
 * 反复失败不会把 heap->bottom 绕回去，并在 heap->bottom 置
 * PAN_TESS_HEAP_OVERFLOW，这次绘制后续的分配一律失败。
 */
static bool
pan_tess_heap_alloc_offs(global struct poly_heap *heap, uint size_B,
                         uint *offs_B)
{
   volatile atomic_uint *bottom = (volatile atomic_uint *)(&heap->bottom);
   uint heap_size = heap->size;

   *offs_B = 0;

   /* 超大请求永远放不下；也避免 align() 绕回去 */
   if (size_B <= heap_size) {
      size_B = align(size_B, 16);

      uint offs = atomic_fetch_add(bottom, size_B);
      if (offs <= heap_size && size_B <= heap_size - offs) {
         *offs_B = offs;
         return true;
      }

      atomic_fetch_sub(bottom, size_B);
   }

   atomic_fetch_or(bottom, PAN_TESS_HEAP_OVERFLOW);
   return false;
}

/* 不绕回去的除法取整 */
static inline uint
pan_tess_div_round_up(uint n, uint d)
{
   return n / d + (n % d != 0);
}

/* x、y、z 是线程数，wg_* 是工作组大小（非 0） */
static void
pan_tess_write_wg_count(global VkDispatchIndirectCommand *out, uint x, uint y,
                        uint z, uint wg_x, uint wg_y, uint wg_z)
{
   out->x = pan_tess_div_round_up(x, wg_x);
   out->y = pan_tess_div_round_up(y, wg_y);
   out->z = pan_tess_div_round_up(z, wg_z);
}

/*
 * 把这次绘制变成空操作：网格与数量清零，细分各段之后会读的指针指到 heap
 * 基址（可写、读出来是数据，不会触发页错误）。做法同 geometry.cl 的
 * pan_gs_drop_draw。
 */
static void
pan_tess_drop_draw(global struct poly_tess_params *p,
                   global struct poly_vertex_params *vp,
                   global VkDispatchIndirectCommand *vs_wg_count,
                   global VkDispatchIndirectCommand *tcs_wg_count,
                   global VkDispatchIndirectCommand *tess_wg_count)
{
   uintptr_t sink = (uintptr_t)p->heap->base;

   vp->verts_per_instance = 0;
   vp->grid[0] = 0;
   vp->grid[1] = 0;
   vp->output_buffer = sink;

   p->tcs_buffer = (global float *)sink;
   p->coord_allocs = (global uint *)sink;
   p->counts = (global uint *)sink;
   p->index_buffer = (global uint *)sink;
   p->nr_patches = 0;
   p->patches_per_instance = 0;

   vs_wg_count->x = 0;
   vs_wg_count->y = 0;
   vs_wg_count->z = 0;

   tcs_wg_count->x = 0;
   tcs_wg_count->y = 0;
   tcs_wg_count->z = 0;

   tess_wg_count->x = 0;
   tess_wg_count->y = 0;
   tess_wg_count->z = 0;

   /* 告诉 CPU，与分配失败一样 */
   atomic_fetch_or((volatile atomic_uint *)(&p->heap->bottom),
                   PAN_TESS_HEAP_OVERFLOW);
}

/*
 * libagx_tess_setup_indirect() 的 CSF 版：从 heap 分 TCS 输出、补丁坐标、
 * 计数与顶点输出缓冲，写索引缓冲偏移，算出 VS、TCS、细分器三段的工作组数。
 * 三份 VkDispatchIndirectCommand 由调用方在绘制时用 cs_load_to 装进
 * JOB_SIZE_*。
 */
KERNEL(1)
panlib_tess_setup_indirect(
   uint64_t index_buffer, constant uint *draw /* VkDrawIndirectCommand */,
   global struct poly_tess_params *p /* output */,
   global struct poly_vertex_params *vp /* output */,
   global VkDispatchIndirectCommand *vs_wg_count /* output */,
   global VkDispatchIndirectCommand *tcs_wg_count /* output */,
   global VkDispatchIndirectCommand *tess_wg_count /* output */,
   uint64_t vs_outputs /* Vertex 输出掩码 */,
   uint32_t index_size_B /* 0 表示不带索引 */,
   uint32_t index_buffer_range_el,
   global uint32_t *tcs_statistic /* 没有统计时为 NULL */)
{
   uint count = draw[0];
   uint instance_count = draw[1];
   uint input_patch_size = p->input_patch_size;
   uint output_patch_size = p->output_patch_size;

   /* TCS 的工作组宽度是输出控制点数（poly 把调用号落在组内线程号上）。D3D11 的
    * 外壳可以声明 0 个输出控制点（功能规范 22.3.19：控制点阶段不运行，补丁常量
    * 阶段仍然每补丁运行一次），这时每补丁仍派一个线程写细分因子与补丁常量，
    * 与直接绘制的取法相同（gallium 的 pan_tess_plan.h、hull_wg）。Vulkan 的
    * 输出补丁顶点数不为 0，不受影响。 */
   uint tcs_wg_width = output_patch_size > 0 ? output_patch_size : 1;

   bool ok = input_patch_size > 0;

   uint in_patches = 0;
   if (ok)
      in_patches = count / input_patch_size;

   uint unrolled_patches = 0;
   if (ok)
      ok = pan_tess_mul32(in_patches, instance_count, &unrolled_patches);

   /* 各块的大小一起算，任何一项超过 32 位都丢弃这次绘制 */
   uint tcs_el = 0, tcs_B = 0, coords_B = 0, counts_B = 0, vb_B = 0;
   if (ok) {
      ok = pan_tess_mul32(unrolled_patches, p->tcs_stride_el, &tcs_el);
      ok &= pan_tess_mul32(tcs_el, 4, &tcs_B);
      ok &= pan_tess_mul32(unrolled_patches, 4, &coords_B);
      ok &= pan_tess_mul32(unrolled_patches, 4, &counts_B);
   }

   /* poly_tcs_in_size()：每个输出每个顶点一个 vec4 */
   if (ok) {
      uint verts;
      ok = pan_tess_mul32(count, instance_count, &verts);
      ok &= pan_tess_mul32(verts, util_bitcount64(vs_outputs) * 16, &vb_B);
   }

   uint total_B = 0;
   if (ok) {
      uint64_t total = (uint64_t)tcs_B + coords_B + counts_B + vb_B;
      ok = (total >> 32) == 0;
      total_B = (uint)total;
   }

   uint offs_B = 0;
   if (ok)
      ok = pan_tess_heap_alloc_offs(p->heap, total_B, &offs_B);

   /* TCS 的网格是 in_patches * tcs_wg_width，乘积也不能绕回去 */
   uint tcs_threads = 0;
   if (ok)
      ok = pan_tess_mul32(in_patches, tcs_wg_width, &tcs_threads);

   if (!ok) {
      pan_tess_drop_draw(p, vp, vs_wg_count, tcs_wg_count, tess_wg_count);
      return;
   }

   global uchar *blob = p->heap->base + offs_B;
   uint32_t tcs_out_offs = 0;
   uint32_t patch_coord_offs = tcs_out_offs + tcs_B;
   uint32_t count_offs = patch_coord_offs + coords_B;
   uint32_t vb_offs = count_offs + counts_B;

   p->tcs_buffer = (global float *)(blob + tcs_out_offs);
   p->patches_per_instance = in_patches;
   p->coord_allocs = (global uint *)(blob + patch_coord_offs);
   p->nr_patches = unrolled_patches;

   vp->output_buffer = (uintptr_t)(blob + vb_offs);
   vp->outputs = vs_outputs;
   vp->verts_per_instance = count;
   p->counts = (global uint32_t *)(blob + count_offs);

   /* 索引偏移是索引缓冲里的元素数。硬件间接绘制会自己做这件事，软件取索引
    * 要自己做。
    */
   if (index_size_B) {
      vp->index_buffer = poly_index_buffer(index_buffer,
                                           index_buffer_range_el, draw[2],
                                           index_size_B);
      vp->index_buffer_range_el =
         poly_index_buffer_range_el(index_buffer_range_el, draw[2]);
   }

   /* 外壳补丁数按展开后的补丁算：每个实例的补丁都要过一次 TCS，统计值是每实例
    * 补丁数乘实例数。VS 与 TCS 会按下面的工作组数派发。
    */
   if (tcs_statistic)
      *tcs_statistic += unrolled_patches;

   /* VS、TCS、细分器三段的工作组数。libagx 写的是线程数与工作组大小，CSF 按
    * 工作组数派发，这里直接写工作组数。
    */
   pan_tess_write_wg_count(vs_wg_count, count, instance_count, 1,
                           PAN_TESS_PATCH_WG_SIZE, 1, 1);
   pan_tess_write_wg_count(tcs_wg_count, tcs_threads, instance_count, 1,
                           tcs_wg_width, 1, 1);
   pan_tess_write_wg_count(tess_wg_count, unrolled_patches, 1, 1,
                           PAN_TESS_PATCH_WG_SIZE, 1, 1);
}

/*
 * 返回 (work_group_scan_inclusive_add(x), work_group_sum(x))，工作组
 * PAN_TESS_WG_SIZE 宽、子组 16 宽：先在子组内扫描，再让一个子组的各条 lane
 * 扫描各子组的和。与 panlib_gs_prefix_sum 的扫描同一结构。
 */
static inline uint2
pan_tess_work_group_scan_inclusive_add(uint x, local uint *scratch)
{
   uint sg_id = get_sub_group_id();
   uint lane = get_sub_group_local_id();

   /* 子组内的部分和，最后一条 lane 上是子组的和 */
   uint sg = sub_group_scan_inclusive_add(x);
   uint sg_sum = sub_group_broadcast(sg, PAN_TESS_SUBGROUP_SIZE - 1);

   /* 先把上一次调用留下的读做完，再写各子组的和 */
   barrier(CLK_LOCAL_MEM_FENCE);
   scratch[sg_id] = sg_sum;
   barrier(CLK_LOCAL_MEM_FENCE);

   /* lane L 读子组 L 的和；子组数正好等于子组宽度 */
   uint other_sum = scratch[lane];

   /* 各子组和的排他扫描 = 本子组之前的所有值 */
   uint other_sums = sub_group_scan_exclusive_add(other_sum);
   uint base = sub_group_broadcast(other_sums, sg_id);

   /* 全组的和 */
   uint reduction =
      sub_group_broadcast(other_sums + other_sum, PAN_TESS_SUBGROUP_SIZE - 1);

   return (uint2)(base + sg, reduction);
}

/* poly_prefix_sum() 换成本文件的 16 宽扫描，工作组 PAN_TESS_WG_SIZE 宽 */
static inline void
pan_tess_prefix_sum(local uint *scratch, global uint *buffer, uint len,
                    uint words, uint word)
{
   uint tid = cl_local_id.x;

   /* 主循环：整组处理，一次多个值 */
   uint i, count = 0;
   uint len_remainder = len % PAN_TESS_WG_SIZE;
   uint len_rounded_down = len - len_remainder;

   for (i = tid; i < len_rounded_down; i += PAN_TESS_WG_SIZE) {
      global uint *ptr = &buffer[(i * words) + word];
      uint value = *ptr;
      uint2 sums = pan_tess_work_group_scan_inclusive_add(value, scratch);

      *ptr = count + sums[0];
      count += sums[1];
   }

   /* 最后一次可能不满一组，且不推进 count */
   global uint *ptr = &buffer[(i * words) + word];
   uint value = (tid < len_remainder) ? *ptr : 0;
   uint scan = pan_tess_work_group_scan_inclusive_add(value, scratch)[0];

   if (tid < len_remainder)
      *ptr = count + scan;
}

/*
 * libagx_prefix_sum_tess() 的 CSF 版：把每个补丁的索引数就地改成包含式前缀
 * 和，再由 0 号线程按总数从 heap 分索引缓冲、写输出绘制参数、累加细分输出
 * 图元统计。每次调用派发一个工作组（grid x = 1）。
 */
KERNEL(PAN_TESS_WG_SIZE)
panlib_tess_prefix_sum(global struct poly_tess_params *p,
                       global uint *c_prims, global uint *c_invs,
                       uint32_t increment_stats)
{
   assert(get_sub_group_size() == PAN_TESS_SUBGROUP_SIZE);

   local uint scratch[PAN_TESS_SUBGROUP_SIZE];
   pan_tess_prefix_sum(scratch, p->counts, p->nr_patches, 1 /* words */,
                       0 /* word */);

   /* 前缀和做完才知道索引总数，选一个线程去分配 */
   barrier(CLK_LOCAL_MEM_FENCE);
   if (cl_local_id.x != 0)
      return;

   /* 包含式前缀和的最后一个元素是总和 */
   uint total = p->nr_patches > 0 ? p->counts[p->nr_patches - 1] : 0;

   /* 分配 4 字节索引 */
   uint size_B = 0;
   uint offs_B = 0;
   bool ok = pan_tess_mul32(total, 4, &size_B) &&
             pan_tess_heap_alloc_offs(p->heap, size_B, &offs_B);

   global uint32_t *desc = p->out_draws;

   if (!ok) {
      /* 丢这次绘制：绘制数量清零，索引缓冲指到 heap 基址（可写） */
      p->index_buffer = (global uint32_t *)(uintptr_t)p->heap->base;

      for (uint i = 0; i < 5; ++i)
         desc[i] = 0;

      atomic_fetch_or((volatile atomic_uint *)(&p->heap->bottom),
                      PAN_TESS_HEAP_OVERFLOW);
      return;
   }

   p->index_buffer =
      (global uint32_t *)(((uintptr_t)p->heap->base) + offs_B);

   /* ...接着写 API 索引绘制参数 */
   desc[0] = total;              /* count */
   desc[1] = 1;                  /* instance_count */
   desc[2] = offs_B / sizeof(uint32_t); /* start */
   desc[3] = 0;                  /* index_bias */
   desc[4] = 0;                  /* start_instance */

   /* 后面没有几何着色器时要累加裁剪统计：数一遍切出来的图元。之后的几何
    * 着色器自己会数，那时 increment_stats 为 0。
    */
   if (increment_stats) {
      uint prims = p->points_mode ? total
                   : p->isolines  ? (total / 2)
                                  : (total / 3);

      poly_increment_counters(c_prims, c_invs, NULL, prims);
   }
}

/*
 * 三个域内核：每个线程一个补丁，调 src/poly 的细分器。按工作组数派发，最后
 * 一个工作组里超过 nr_patches 的线程直接返回。
 */
KERNEL(PAN_TESS_PATCH_WG_SIZE)
panlib_tess_isoline(constant struct poly_tess_params *p, uint32_t mode)
{
   uint patch = cl_global_id.x;

   if (patch >= p->nr_patches)
      return;

   poly_tess_isoline_process(p, patch, (enum poly_tess_mode)mode);
}

KERNEL(PAN_TESS_PATCH_WG_SIZE)
panlib_tess_tri(constant struct poly_tess_params *p, uint32_t mode)
{
   uint patch = cl_global_id.x;

   if (patch >= p->nr_patches)
      return;

   poly_tess_tri_process(p, patch, (enum poly_tess_mode)mode);
}

KERNEL(PAN_TESS_PATCH_WG_SIZE)
panlib_tess_quad(constant struct poly_tess_params *p, uint32_t mode)
{
   uint patch = cl_global_id.x;

   if (patch >= p->nr_patches)
      return;

   poly_tess_quad_process(p, patch, (enum poly_tess_mode)mode);
}

#endif
