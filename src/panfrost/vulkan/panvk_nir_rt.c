/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

/* 软件光线遍历的低层构件：结点号的地址、四叉内部结点的包围盒求交、三角形的
 * 水密求交、实例结点的进入，以及 panvk_build_ray_traversal 的遍历循环与栈。
 *
 * 参考（mesa:src/amd/vulkan/nir/radv_nir_rt_common.c）：
 *   - 四叉包围盒求交：第 75～169 行 intersect_ray_amd_software_box；
 *   - 水密三角形求交：第 172～379 行 radv_build_intersect_edge、
 *     radv_build_intersect_vertex、intersect_ray_amd_software_tri，基于
 *     http://jcgt.org/published/0002/01/05/paper.pdf；
 *   - 三维向量与行主序 3x4 矩阵相乘：第 416～431 行 nir_build_vec3_mat_mult；
 *   - 实例结点的读取与进入：第 971～1025 行；
 *   - 遍历循环：第 827～1128 行 radv_build_ray_traversal 的 GFX10 软件一支（不含
 *     GFX11+ 的 bvh 描述符与 build_bvh_base、GFX12 的 bvh8 一支、硬件栈
 *     ds_bvh_stack_rtn 与 second_iteration）；
 *   - 不透明的判定：第 531～543 行 hit_is_opaque；
 *   - 三角形命中的剔除与回调：第 586～648 行 insert_traversal_triangle_case；
 *   - AABB 命中的剔除与回调：第 713～738 行 insert_traversal_aabb_case；
 *   - 父链接的读取：第 760～766 行 fetch_parent_node，写入见 bvh/encode.comp 的
 *     set_parent（每 64 字节 BVH 一个 32 位号，紧挨 BVH 起点之前、按下标倒放）；
 *   - 编译期已知标志的化简：第 769～780 行 radv_test_flag；
 *   - 实例的退出：第 798～825 行 build_instance_exit。
 * 栈的两种放法照 mesa:src/amd/vulkan/nir/radv_nir_lower_ray_queries.c：第 155～195
 * 行 init_ray_query_vars（放共享内存还是私有内存的判定，本文件的调用方做）、
 * 第 316～330 行（栈指针的初值）、第 490～510 行 store_stack_entry 与
 * load_stack_entry（两种栈的读写）。
 * 纯软件的另一份写法对照
 * mesa:src/gallium/frontends/lavapipe/nir/lvp_nir_ray_tracing.c 第 64～365 行。
 *
 * 与 RADV 不同处：
 *   - 不创建 nir_variable。包围盒的命中排序用 SSA 上的 nir_bcsel 交换，跨分支的
 *     结果用 nir_if_phi 合并，因此这些函数不依赖着色器的临时变量，也不保存状态；
 *   - 三角形求交在函数内除以带符号的 det，直接返回沿方向的距离 t 与两个重心坐标；
 *     RADV 返回未除的 t、v、w 与 det 的符号，由调用方除以 sign(det)，见
 *     insert_traversal_triangle_case 第 596～597、638～639 行；
 *   - 结点地址用 bvh/pan_bvh.h 的 PAN_BVH_NODE_TO_ADDR：结点号清掉低 3 位类型后
 *     左移 3，不做 RADV 的 0xffff << 48 地址空间填充；
 *   - 包围盒求交不接收方向向量（不需要），实例进入只计算变换与字段，入栈、出栈
 *     与掩盖的判定次序由调用方决定；
 *   - 栈的读写不经过回调，按 args->stack 的种类直接生成（栈的种类、基址、
 *     步长与项数放在参数里；RADV 经 stack_store_cb 与 stack_load_cb，由调用方在
 *     radv_nir_lower_ray_queries.c 第 490～510 行提供）；
 *   - 实例结点的 bvh_ptr 进底层结构时清掉高位的 PAN_BLAS_POINTER_* 标志。RADV 的
 *     软件路径同样不读这些标志（剔除与不透明用 sbt_offset_and_flags 与几何标志），
 *     但 RADV 要保留它们给 GFX11+ 的硬件地址（第 998～1006 行的
 *     instance_flag_mask 与 build_bvh_base），本遍历没有硬件一支，直接清掉，使
 *     bvh_base 参与结点号加法与父链接取地址时高位干净；
 *   - 退出实例时 inv_dir 用 panvk_nir_rt_inv_dir（clamp 后的倒数），RADV 用未 clamp
 *     的 frcp（第 822 行）；求交内部对 inv_dir 各 clamp 一次，取值差异不影响命中；
 *   - 回调直接 nir_jump 跳出循环。RADV 的 break_flag 是给硬件栈那一支用的（回调
 *     不能跨 ds_bvh_stack_rtn 跳出），软件一支里回调同样是直接跳出。
 *   - 三角形命中按不透明度微图分类（panvk_rt_omm_state）：RADV 的软件一支不做分类
 *     （它的微贴图由硬件在求交时查），本驱动在读完图元号与几何号之后、不透明判定
 *     之前查微贴图的状态位，透明的微三角形不调回调、继续遍历。
 */

#include <float.h>
#include <math.h>

#include "nir/nir_builder.h"
#include "compiler/spirv/spirv.h"

#include "bvh/pan_bvh.h"
#include "bvh/pan_omm.h"
#include "panvk_nir_rt.h"

/* 结点号转 GPU 地址，输入是结点号，输出是 GPU 地址。按 PAN_BVH_NODE_TO_ADDR 的写法：
 * 结点号先清掉低 3 位类型，再左移 19、算术右移 16，等价于左移 3 得到地址。与 RADV
 * 的 build_node_to_addr（radv_nir_rt_common.c 第 405～414 行）不同，本驱动不填
 * 0xffff << 48。 */
nir_def *
panvk_nir_rt_node_addr(nir_builder *b, nir_def *node)
{
   nir_def *addr = nir_u2u64(b, node);
   addr = nir_iand_imm(b, addr, ~(uint64_t)7);
   addr = nir_ishl_imm(b, addr, 19);
   return nir_ishr_imm(b, addr, 16);
}

/* 逐分量取倒数再 clamp 到 ±FLT_MAX。方向分量为 0 时 frcp 返回无穷，包围盒求交里
 * 的 (bound - origin) * inv_dir 会出现 Inf - Inf = NaN；clamp 后该轴的方向视为
 * 极大，由后的比较决定命中。RADV 在 intersect_ray_amd_software_box 内做同一 clamp
 * （radv_nir_rt_common.c 第 94～97 行）。 */
nir_def *
panvk_nir_rt_inv_dir(nir_builder *b, nir_def *dir)
{
   return nir_fclamp(b, nir_frcp(b, dir), nir_imm_float(b, -FLT_MAX),
                     nir_imm_float(b, FLT_MAX));
}

/* 包围盒排序网络的一次比较交换：进入 t 较小的排到槽 a。距离相同时不交换，两个都
 * 未命中的槽保持 PAN_BVH_INVALID_NODE。与 RADV 的 nir_sort_hit_pair（第 51～72 行）
 * 等价。 */
static void
panvk_nir_rt_sort_pair(nir_builder *b, nir_def **dist, nir_def **child,
                       uint32_t a, uint32_t c)
{
   nir_def *swap = nir_flt(b, dist[c], dist[a]);
   nir_def *dist_a = dist[a];
   nir_def *dist_c = dist[c];
   nir_def *child_a = child[a];
   nir_def *child_c = child[c];

   dist[a] = nir_bcsel(b, swap, dist_c, dist_a);
   dist[c] = nir_bcsel(b, swap, dist_a, dist_c);
   child[a] = nir_bcsel(b, swap, child_c, child_a);
   child[c] = nir_bcsel(b, swap, child_a, child_c);
}

/* 一个儿子的 slab 测试，box32 与 box16 共用。node_coords 是 {最小, 最大} 两个 vec3；
 * 命中时写 *tmin_out 为进入 t 并返回真。x 分量为 NaN 的子结点按规范判为无效图元，不
 * 产生命中。照 RADV 的 intersect_ray_amd_software_box 内同一段（第 74～169 行）。 */
static nir_def *
panvk_nir_rt_box_slab(nir_builder *b, nir_def *node_coords[2], nir_def *origin,
                      nir_def *inv_dir, nir_def *tmax, nir_def **tmin_out)
{
   /* x 为 NaN 时该子结点无效。NaN != NaN 对无序比较为真，取反得到"不是 NaN"。 */
   nir_def *min_x = nir_channel(b, node_coords[0], 0);
   nir_def *min_x_is_not_nan = nir_inot(b, nir_fneu(b, min_x, min_x));

   nir_def *bound0 = nir_fmul(b, nir_fsub(b, node_coords[0], origin), inv_dir);
   nir_def *bound1 = nir_fmul(b, nir_fsub(b, node_coords[1], origin), inv_dir);

   nir_def *tmin =
      nir_fmax(b,
               nir_fmax(b, nir_fmin(b, nir_channel(b, bound0, 0),
                                    nir_channel(b, bound1, 0)),
                        nir_fmin(b, nir_channel(b, bound0, 1),
                                 nir_channel(b, bound1, 1))),
               nir_fmin(b, nir_channel(b, bound0, 2),
                        nir_channel(b, bound1, 2)));
   nir_def *tbox_max =
      nir_fmin(b,
               nir_fmin(b, nir_fmax(b, nir_channel(b, bound0, 0),
                                    nir_channel(b, bound1, 0)),
                        nir_fmax(b, nir_channel(b, bound0, 1),
                                 nir_channel(b, bound1, 1))),
               nir_fmax(b, nir_channel(b, bound0, 2),
                        nir_channel(b, bound1, 2)));

   *tmin_out = tmin;

   return nir_iand(b, min_x_is_not_nan,
                   nir_iand(b, nir_fge(b, tbox_max,
                                      nir_fmax(b, nir_imm_float(b, 0.0f), tmin)),
                            nir_flt(b, tmin, tmax)));
}

/* 四叉内部结点的包围盒求交，照 RADV 的 intersect_ray_amd_software_box（第 74～169
 * 行）。对四个子结点各做一次 slab 测试，命中的子结点号按进入 t 升序返回，未命中写
 * 无效号。 */
nir_def *
panvk_nir_rt_intersect_box(nir_builder *b, nir_def *node, nir_def *origin,
                           nir_def *inv_dir, nir_def *tmax)
{
   unsigned old_math_ctrl = b->fp_math_ctrl;
   b->fp_math_ctrl |= nir_fp_exact;

   nir_def *node_addr = panvk_nir_rt_node_addr(b, node);

   inv_dir = nir_fclamp(b, inv_dir, nir_imm_float(b, -FLT_MAX),
                        nir_imm_float(b, FLT_MAX));

   nir_def *child[4];
   nir_def *dist[4];
   for (uint32_t i = 0; i < 4; i++) {
      child[i] = nir_imm_int(b, PAN_BVH_INVALID_NODE);
      dist[i] = nir_imm_float(b, INFINITY);
   }

   for (uint32_t i = 0; i < 4; i++) {
      const uint32_t child_offset =
         offsetof(struct pan_bvh_box32_node, children) + i * sizeof(uint32_t);
      const uint32_t coord_base =
         offsetof(struct pan_bvh_box32_node, coords) + i * sizeof(vk_aabb);
      const uint32_t coord_offsets[2] = {
         coord_base + offsetof(vk_aabb, min),
         coord_base + offsetof(vk_aabb, max),
      };

      nir_def *child_index =
         nir_load_global(b, 1, 32, nir_iadd_imm(b, node_addr, child_offset),
                         .align_mul = 64, .align_offset = child_offset % 64);
      nir_def *node_coords[2] = {
         nir_load_global(b, 3, 32, nir_iadd_imm(b, node_addr, coord_offsets[0]),
                         .align_mul = 64, .align_offset = coord_offsets[0] % 64),
         nir_load_global(b, 3, 32, nir_iadd_imm(b, node_addr, coord_offsets[1]),
                         .align_mul = 64, .align_offset = coord_offsets[1] % 64),
      };

      nir_def *tmin;
      nir_def *new_child = child[i];
      nir_def *new_dist = dist[i];
      nir_push_if(b, panvk_nir_rt_box_slab(b, node_coords, origin, inv_dir, tmax,
                                           &tmin));
      {
         new_child = child_index;
         new_dist = tmin;
      }
      nir_pop_if(b, NULL);
      child[i] = nir_if_phi(b, new_child, child[i]);
      dist[i] = nir_if_phi(b, new_dist, dist[i]);
   }

   panvk_nir_rt_sort_pair(b, dist, child, 0, 1);
   panvk_nir_rt_sort_pair(b, dist, child, 2, 3);
   panvk_nir_rt_sort_pair(b, dist, child, 0, 2);
   panvk_nir_rt_sort_pair(b, dist, child, 1, 3);
   panvk_nir_rt_sort_pair(b, dist, child, 1, 2);

   nir_def *result = nir_vec(b, child, 4);
   b->fp_math_ctrl = old_math_ctrl;
   return result;
}

/* box16 内部结点的包围盒求交：与上面同一段 slab 测试，只是每个儿子 12 字节的六个
 * f16 包围盒先读成三个 32 位字，用 unpack_half_2x16 换成 f32。位型次序与
 * struct pan_bvh_aabb16 相同：字 0 是 min_x、min_y，字 1 是 min_z、max_x，字 2 是
 * max_y、max_z。 */
static nir_def *
panvk_nir_rt_intersect_box16(nir_builder *b, nir_def *node, nir_def *origin,
                             nir_def *inv_dir, nir_def *tmax)
{
   unsigned old_math_ctrl = b->fp_math_ctrl;
   b->fp_math_ctrl |= nir_fp_exact;

   nir_def *node_addr = panvk_nir_rt_node_addr(b, node);

   inv_dir = nir_fclamp(b, inv_dir, nir_imm_float(b, -FLT_MAX),
                        nir_imm_float(b, FLT_MAX));

   nir_def *child[4];
   nir_def *dist[4];
   for (uint32_t i = 0; i < 4; i++) {
      child[i] = nir_imm_int(b, PAN_BVH_INVALID_NODE);
      dist[i] = nir_imm_float(b, INFINITY);
   }

   for (uint32_t i = 0; i < 4; i++) {
      const uint32_t child_offset =
         offsetof(struct pan_bvh_box16_node, children) + i * sizeof(uint32_t);
      const uint32_t coord_base =
         offsetof(struct pan_bvh_box16_node, coords) +
         i * sizeof(struct pan_bvh_aabb16);
      const uint32_t word_offsets[3] = {
         coord_base,
         coord_base + sizeof(uint32_t),
         coord_base + 2 * sizeof(uint32_t),
      };

      nir_def *child_index =
         nir_load_global(b, 1, 32, nir_iadd_imm(b, node_addr, child_offset),
                         .align_mul = 64, .align_offset = child_offset % 64);
      nir_def *word[3];
      for (uint32_t j = 0; j < 3; j++) {
         word[j] =
            nir_load_global(b, 1, 32, nir_iadd_imm(b, node_addr, word_offsets[j]),
                            .align_mul = 64, .align_offset = word_offsets[j] % 64);
      }

      nir_def *min_xy = nir_unpack_half_2x16(b, word[0]);
      nir_def *min_z_max_x = nir_unpack_half_2x16(b, word[1]);
      nir_def *max_yz = nir_unpack_half_2x16(b, word[2]);
      nir_def *node_coords[2] = {
         nir_vec3(b, nir_channel(b, min_xy, 0), nir_channel(b, min_xy, 1),
                  nir_channel(b, min_z_max_x, 0)),
         nir_vec3(b, nir_channel(b, min_z_max_x, 1), nir_channel(b, max_yz, 0),
                  nir_channel(b, max_yz, 1)),
      };

      nir_def *tmin;
      nir_def *new_child = child[i];
      nir_def *new_dist = dist[i];
      nir_push_if(b, panvk_nir_rt_box_slab(b, node_coords, origin, inv_dir, tmax,
                                           &tmin));
      {
         new_child = child_index;
         new_dist = tmin;
      }
      nir_pop_if(b, NULL);
      child[i] = nir_if_phi(b, new_child, child[i]);
      dist[i] = nir_if_phi(b, new_dist, dist[i]);
   }

   panvk_nir_rt_sort_pair(b, dist, child, 0, 1);
   panvk_nir_rt_sort_pair(b, dist, child, 2, 3);
   panvk_nir_rt_sort_pair(b, dist, child, 0, 2);
   panvk_nir_rt_sort_pair(b, dist, child, 1, 3);
   panvk_nir_rt_sort_pair(b, dist, child, 1, 2);

   nir_def *result = nir_vec(b, child, 4);
   b->fp_math_ctrl = old_math_ctrl;
   return result;
}

/* 边归属的判定，照 RADV 的 radv_build_intersect_edge（第 171～181 行）。把三角形
 * 变换到光线方向为 (0 0 1) 的空间后，共享边在相邻三角形里方向相反；用 (1 0 0) 与
 * (0 1 0) 两条参考方向比较边的切向，决定由哪个三角形报告这条边上的命中。 */
static nir_def *
panvk_nir_rt_intersect_edge(nir_builder *b, nir_def *v0_x, nir_def *v0_y,
                            nir_def *v1_x, nir_def *v1_y)
{
   nir_def *t_x = nir_fsub(b, v1_x, v0_x);
   nir_def *test_y = nir_feq_imm(b, t_x, 0.0);
   nir_def *t_y = nir_fsub(b, v1_y, v0_y);

   return nir_bcsel(b, test_y, nir_flt_imm(b, t_y, 0.0),
                    nir_flt_imm(b, t_x, 0.0));
}

/* 共享顶点的归属判定，照 RADV 的 radv_build_intersect_vertex（第 183～190 行）。
 * 参考方向取 (1 0 0)，要求另一个顶点在参考方向的两侧，以保证闭合扇形里的共享顶点
 * 只被一个三角形报告。 */
static nir_def *
panvk_nir_rt_intersect_vertex(nir_builder *b, nir_def *v0_x, nir_def *v1_x,
                              nir_def *v2_x)
{
   nir_def *edge0 = nir_fsub(b, v1_x, v0_x);
   nir_def *edge1 = nir_fsub(b, v2_x, v0_x);

   return nir_iand(b, nir_fle_imm(b, edge0, 0.0), nir_fgt_imm(b, edge1, 0.0));
}

/* 三角形的水密求交，照 RADV 的 intersect_ray_amd_software_tri（第 192～379 行）。
 * 按方向绝对值最大的分量选轴把三角形投影到光线的平面，做剪切变换后算三个边函数；
 * 边函数为 0 时按共享边与共享顶点的归属规则只让一个三角形报告命中（DXR 规范的
 * "Watertightness" 与 "Top-left rule" 一节允许实现自选一种等价规则，只要求同一
 * 实现内不重不漏，Raytracing.md 第 2421～2446 行）。命中在起点后方（t 与 det
 * 异号）的丢弃。返回 (t, lambda0, lambda1, 正反面符号)：t 与 lambda0、lambda1 都已
 * 除以带符号的 det，命中时都是真实值，背面也为正，第 4 分量是 det 的符号（+1 正面、
 * -1 背面）。 */
nir_def *
panvk_nir_rt_intersect_triangle(nir_builder *b, nir_def *node, nir_def *origin,
                                nir_def *dir, nir_def *inv_dir)
{
   unsigned old_math_ctrl = b->fp_math_ctrl;
   b->fp_math_ctrl |= nir_fp_exact;

   nir_def *node_addr = panvk_nir_rt_node_addr(b, node);

   const uint32_t coord_offsets[3] = {
      offsetof(struct pan_bvh_triangle_node, coords[0]),
      offsetof(struct pan_bvh_triangle_node, coords[1]),
      offsetof(struct pan_bvh_triangle_node, coords[2]),
   };
   nir_def *node_coords[3];
   for (uint32_t i = 0; i < 3; i++) {
      node_coords[i] =
         nir_load_global(b, 3, 32, nir_iadd_imm(b, node_addr, coord_offsets[i]),
                         .align_mul = 64, .align_offset = coord_offsets[i] % 64);
   }

   /* 未命中时 t 为 +INF，其余分量无意义。 */
   nir_def *result = nir_imm_vec4(b, INFINITY, 0.0f, 0.0f, 0.0f);

   /* 方向绝对值最大的分量作为投影轴 kz，kx、ky 按循环次序取另外两轴；三者的编号
    * 打包在一个整数里，照 RADV 的 packed_k。 */
   nir_def *abs_dir = nir_fabs(b, dir);
   nir_def *abs_dirs[3] = {
      nir_channel(b, abs_dir, 0),
      nir_channel(b, abs_dir, 1),
      nir_channel(b, abs_dir, 2),
   };
   nir_def *packed_k =
      nir_bcsel(b, nir_fge(b, abs_dirs[0], abs_dirs[1]),
                nir_bcsel(b, nir_fge(b, abs_dirs[0], abs_dirs[2]),
                          nir_imm_int(b, (0 << 4) | (2 << 2) | (1 << 0)),
                          nir_imm_int(b, (2 << 4) | (1 << 2) | (0 << 0))),
                nir_bcsel(b, nir_fge(b, abs_dirs[1], abs_dirs[2]),
                          nir_imm_int(b, (1 << 4) | (0 << 2) | (2 << 0)),
                          nir_imm_int(b, (2 << 4) | (1 << 2) | (0 << 0))));
   /* ky 用移位加掩码取第 2～3 位。RADV 这里写 nir_ubfe_imm：AMD 有位段提取指令
    * （has_bfe）。Bifrost/Valhall 没有 ubfe，编译选项不设 has_bfe，后端遇到 ubfe
    * 即断言；nir_opt_algebraic 把移位加掩码合成 ubfe 的规则也都以 has_bfe 为条件，
    * 所以这里不会被重新合成。 */
   nir_def *kx = nir_iand_imm(b, packed_k, 0x3);
   nir_def *ky = nir_iand_imm(b, nir_ushr_imm(b, packed_k, 2), 0x3);
   nir_def *kz = nir_ishr_imm(b, packed_k, 4);
   nir_def *k_indices[3] = {kx, ky, kz};
   nir_def *k = nir_vec(b, k_indices, 3);

   /* 方向在 kz 轴上为负时交换 kx 与 ky，保持三角形的环绕方向。 */
   unsigned swap_xy_swizzle[4] = {1, 0, 2, 3};
   k = nir_bcsel(b, nir_flt_imm(b, nir_vector_extract(b, dir, kz), 0.0f),
                 nir_swizzle(b, k, swap_xy_swizzle, 3), k);
   kx = nir_channel(b, k, 0);
   ky = nir_channel(b, k, 1);
   kz = nir_channel(b, k, 2);

   /* 剪切常数：sz 是 1/dir[kz]，sx、sy 是另两轴的方向比。 */
   nir_def *sz = nir_vector_extract(b, inv_dir, kz);
   nir_def *sx = nir_fmul(b, nir_vector_extract(b, dir, kx), sz);
   nir_def *sy = nir_fmul(b, nir_vector_extract(b, dir, ky), sz);

   nir_def *v_a = nir_fsub(b, node_coords[0], origin);
   nir_def *v_b = nir_fsub(b, node_coords[1], origin);
   nir_def *v_c = nir_fsub(b, node_coords[2], origin);

   /* 剪切与缩放后的二维坐标。 */
   nir_def *ax = nir_fsub(b, nir_vector_extract(b, v_a, kx),
                          nir_fmul(b, sx, nir_vector_extract(b, v_a, kz)));
   nir_def *ay = nir_fsub(b, nir_vector_extract(b, v_a, ky),
                          nir_fmul(b, sy, nir_vector_extract(b, v_a, kz)));
   nir_def *bx = nir_fsub(b, nir_vector_extract(b, v_b, kx),
                          nir_fmul(b, sx, nir_vector_extract(b, v_b, kz)));
   nir_def *by = nir_fsub(b, nir_vector_extract(b, v_b, ky),
                          nir_fmul(b, sy, nir_vector_extract(b, v_b, kz)));
   nir_def *cx = nir_fsub(b, nir_vector_extract(b, v_c, kx),
                          nir_fmul(b, sx, nir_vector_extract(b, v_c, kz)));
   nir_def *cy = nir_fsub(b, nir_vector_extract(b, v_c, ky),
                          nir_fmul(b, sy, nir_vector_extract(b, v_c, kz)));

   nir_def *u = nir_fsub(b, nir_fmul(b, cx, by), nir_fmul(b, cy, bx));
   nir_def *v = nir_fsub(b, nir_fmul(b, ax, cy), nir_fmul(b, ay, cx));
   nir_def *w = nir_fsub(b, nir_fmul(b, bx, ay), nir_fmul(b, by, ax));

   /* 三个边函数必须同号：全负是背面一侧，全正是正面一侧。 */
   nir_def *cond_back =
      nir_ior(b, nir_ior(b, nir_flt_imm(b, u, 0.0f),
                         nir_flt_imm(b, v, 0.0f)),
              nir_flt_imm(b, w, 0.0f));
   nir_def *cond_front =
      nir_ior(b, nir_ior(b, nir_fgt_imm(b, u, 0.0f),
                         nir_fgt_imm(b, v, 0.0f)),
              nir_fgt_imm(b, w, 0.0f));
   nir_def *cond = nir_inot(b, nir_iand(b, cond_back, cond_front));

   /* 命中落在边上时按共享边与共享顶点的归属规则再判一次。 */
   nir_def *is_edge_a = nir_feq_imm(b, u, 0.0f);
   nir_def *is_edge_b = nir_feq_imm(b, v, 0.0f);
   nir_def *is_edge_c = nir_feq_imm(b, w, 0.0f);
   nir_def *cond_edge = nir_ior(b, is_edge_a, nir_ior(b, is_edge_b, is_edge_c));
   nir_def *intersect_edge = cond;
   nir_push_if(b, cond_edge);
   {
      nir_def *edge_a =
         nir_iand(b, is_edge_a,
                  panvk_nir_rt_intersect_edge(b, bx, by, cx, cy));
      nir_def *edge_b =
         nir_iand(b, is_edge_b,
                  panvk_nir_rt_intersect_edge(b, cx, cy, ax, ay));
      nir_def *edge_c =
         nir_iand(b, is_edge_c,
                  panvk_nir_rt_intersect_edge(b, ax, ay, bx, by));
      nir_def *is_vertex_a = nir_iand(b, is_edge_b, is_edge_c);
      nir_def *is_vertex_b = nir_iand(b, is_edge_a, is_edge_c);
      nir_def *is_vertex_c = nir_iand(b, is_edge_a, is_edge_b);
      nir_def *vertex_a =
         nir_iand(b, is_vertex_a,
                  panvk_nir_rt_intersect_vertex(b, ax, bx, cx));
      nir_def *vertex_b =
         nir_iand(b, is_vertex_b,
                  panvk_nir_rt_intersect_vertex(b, bx, cx, ax));
      nir_def *vertex_c =
         nir_iand(b, is_vertex_c,
                  panvk_nir_rt_intersect_vertex(b, cx, ax, bx));
      nir_def *is_vertex = nir_ior(b, nir_ior(b, is_vertex_a, is_vertex_b),
                                   is_vertex_c);
      nir_def *intersect_vertex =
         nir_ior(b, nir_ior(b, vertex_a, vertex_b), vertex_c);

      intersect_edge =
         nir_iand(b, intersect_edge,
                  nir_ior(b, nir_ior(b, edge_a, edge_b), edge_c));
      intersect_vertex = nir_ior(b, nir_inot(b, is_vertex), intersect_vertex);
      intersect_edge = nir_iand(b, intersect_edge, intersect_vertex);
   }
   nir_pop_if(b, NULL);
   cond = nir_if_phi(b, intersect_edge, cond);

   /* 命中：算行列式、t 与三个重心坐标的未归一化值。t 与 det 同号时命中在起点的
    * 前方，取 det 的绝对值做除数使 t 为正。 */
   nir_def *hit_result = result;
   nir_push_if(b, cond);
   {
      nir_def *det = nir_fadd(b, u, nir_fadd(b, v, w));
      nir_def *az = nir_fmul(b, sz, nir_vector_extract(b, v_a, kz));
      nir_def *bz = nir_fmul(b, sz, nir_vector_extract(b, v_b, kz));
      nir_def *cz = nir_fmul(b, sz, nir_vector_extract(b, v_c, kz));
      nir_def *t =
         nir_fadd(b,
                  nir_fadd(b, nir_fmul(b, u, az), nir_fmul(b, v, bz)),
                  nir_fmul(b, w, cz));
      nir_def *t_signed = nir_fmul(b, nir_fsign(b, det), t);
      nir_def *is_forward =
         nir_inot(b, nir_flt_imm(b, t_signed, 0.0f));

      nir_def *inside = hit_result;
      nir_push_if(b, is_forward);
      {
         /* 除以带符号的 det。命中时 t 与 det 同号，除后是正的沿方向距离；v、w
          * 与 t 同比例，除后是两个重心坐标，背面命中同样为正。 */
         nir_def *t_norm = nir_fdiv(b, t, det);
         nir_def *lambda0 = nir_fdiv(b, v, det);
         nir_def *lambda1 = nir_fdiv(b, w, det);
         nir_def *comps[4] = {
            t_norm, lambda0, lambda1, nir_fsign(b, det),
         };

         inside = nir_vec(b, comps, 4);
      }
      nir_pop_if(b, NULL);
      hit_result = nir_if_phi(b, inside, hit_result);
   }
   nir_pop_if(b, NULL);
   result = nir_if_phi(b, hit_result, result);

   b->fp_math_ctrl = old_math_ctrl;
   return result;
}

/* 三维向量与三行行主序 3x4 矩阵相乘，照 RADV 的 nir_build_vec3_mat_mult（第 416～
 * 431 行）。translation 为真时用第四列作平移（变换点），为假时丢掉第四列（变换
 * 方向）。 */
static nir_def *
panvk_nir_rt_vec3_mat_mult(nir_builder *b, nir_def *vec, nir_def *matrix[3],
                           bool translation)
{
   nir_def *result_components[3] = {
      nir_channel(b, matrix[0], 3),
      nir_channel(b, matrix[1], 3),
      nir_channel(b, matrix[2], 3),
   };

   for (unsigned i = 0; i < 3; ++i) {
      for (unsigned j = 0; j < 3; ++j) {
         nir_def *v = nir_fmul(b, nir_channels(b, vec, 1 << j),
                               nir_channels(b, matrix[i], 1 << j));
         result_components[i] =
            (translation || j) ? nir_fadd(b, result_components[i], v) : v;
      }
   }

   return nir_vec(b, result_components, 3);
}

/* 可见性掩码的剔除判定，返回真表示跳过该实例。cull_mask 是 8 位原值（0～255），
 * 函数内左移 24 位到实例掩码所在的高 8 位，再与 custom_instance_and_mask 相与；
 * 相与为 0（小于 1 << 24）时掩码没有交集，按规范丢弃该实例
 * （[参考: ext-src/vulkan-docs/chapters/raytraversal.adoc:332-333]）。
 * RADV 在初始化光线查询时把 cullMask 左移 24 位（radv_nir_lower_ray_queries.c 第
 * 278 行），软件路径与实例掩码相与后按小于 1 << 24 丢弃（radv_nir_rt_common.c 第
 * 983～989 行），硬件路径再右移 24 位交出（同文件第 1259 行）。 */
nir_def *
panvk_nir_rt_instance_cull(nir_builder *b, nir_def *custom_instance_and_mask,
                           nir_def *cull_mask)
{
   nir_def *mask = nir_ishl_imm(b, cull_mask, 24);

   return nir_ult(b, nir_iand(b, custom_instance_and_mask, mask),
                  nir_imm_int(b, 1 << 24));
}

/* 读实例结点并进入，照 RADV 第 963～1025 行。前 16 字节是 bvh_ptr 与两个 32 位
 * 字段，wto_matrix 是偏移 16 起的三行 3x4 世界到物体矩阵。origin 与 dir 用行向量
 * 与矩阵相乘，起点带平移、方向不带。 */
void
panvk_nir_rt_enter_instance(nir_builder *b, nir_def *node, nir_def *origin,
                            nir_def *dir, struct panvk_rt_instance *instance,
                            struct panvk_rt_instance_ray *object)
{
   nir_def *node_addr = panvk_nir_rt_node_addr(b, node);

   nir_def *header =
      nir_load_global(b, 4, 32, node_addr, .align_mul = 64, .align_offset = 0);
   instance->bvh_ptr = nir_pack_64_2x32(b, nir_trim_vector(b, header, 2));
   instance->custom_instance_and_mask = nir_channel(b, header, 2);
   instance->sbt_offset_and_flags = nir_channel(b, header, 3);

   const uint32_t wto_offset = offsetof(struct pan_bvh_instance_node, wto_matrix);
   nir_def *wto[3];
   for (unsigned i = 0; i < 3; i++) {
      wto[i] = nir_load_global(b, 4, 32,
                               nir_iadd_imm(b, node_addr, wto_offset + i * 16),
                               .align_mul = 64,
                               .align_offset = (wto_offset + i * 16) % 64);
   }

   object->origin = panvk_nir_rt_vec3_mat_mult(b, origin, wto, true);
   object->dir = panvk_nir_rt_vec3_mat_mult(b, dir, wto, false);
   object->inv_dir =
      nir_fdiv(b, nir_imm_vec3(b, 1.0f, 1.0f, 1.0f), object->dir);
}

/* 光线标志位的判定，照 RADV 的 radv_test_flag（第 769～780 行）：编译期已知的位
 * 直接给常量，不再生成比较。set 为真返回"标志已设"，为假返回取反。 */
static nir_def *
panvk_rt_test_flag(nir_builder *b, const struct panvk_ray_traversal_args *args,
                   uint32_t flag, bool set)
{
   nir_def *result;
   if (args->set_flags & flag)
      result = nir_imm_true(b);
   else if (args->unset_flags & flag)
      result = nir_imm_false(b);
   else
      result = nir_test_mask(b, args->flags, flag);

   return set ? result : nir_inot(b, result);
}

/* 命中是否按不透明处理，照 RADV 的 hit_is_opaque（第 531～543 行）。不透明 =
 * 几何的不透明位或实例的 PAN_INSTANCE_FORCE_OPAQUE，实例的
 * PAN_INSTANCE_NO_FORCE_NOT_OPAQUE 清掉后半句；实例的 FORCE_OPAQUE 优先于几何
 * 标志，FORCE_NO_OPAQUE 优先于几何的不透明位。光线的 force_opaque 优先于实例
 * 标志、force_not_opaque 最后判定，与 DXR 光线标志一节的优先级相同；两个光线
 * 标志按规范互斥（[参考:
 * ext-src/vulkan-docs/chapters/raytraversal.adoc:463-478、492-493]），
 * 都设时按 force_not_opaque 处理（RADV 同）。 */
static nir_def *
panvk_rt_hit_is_opaque(nir_builder *b, nir_def *sbt_offset_and_flags,
                       const struct panvk_rt_ray_flags *ray_flags,
                       nir_def *geometry_id_and_flags)
{
   nir_def *opaque =
      nir_uge_imm(b, nir_ior(b, geometry_id_and_flags, sbt_offset_and_flags),
                  PAN_INSTANCE_FORCE_OPAQUE | PAN_INSTANCE_NO_FORCE_NOT_OPAQUE);
   opaque = nir_bcsel(b, ray_flags->force_opaque, nir_imm_true(b), opaque);
   opaque = nir_bcsel(b, ray_flags->force_not_opaque, nir_imm_false(b), opaque);
   return opaque;
}

/* 读一个 64 位字段：低 32 位字在前，与 nir_pack_64_2x32 一致。base 按 8 字节对齐
 * 时 offset 也按 8 取模。 */
static nir_def *
panvk_rt_load_u64(nir_builder *b, nir_def *base, uint32_t offset)
{
   nir_def *words =
      nir_load_global(b, 2, 32, nir_iadd_imm(b, base, offset), .align_mul = 8,
                      .align_offset = offset % 8);

   return nir_pack_64_2x32(b, words);
}

/* 把低 16 位的每一位铺到结果的偶数位上，即参考代码的 Interleave bits 一段。 */
static nir_def *
panvk_rt_omm_spread_bits(nir_builder *b, nir_def *v)
{
   v = nir_iand(b, nir_ior(b, v, nir_ishl_imm(b, v, 8)),
                nir_imm_int(b, 0x00ff00ff));
   v = nir_iand(b, nir_ior(b, v, nir_ishl_imm(b, v, 4)),
                nir_imm_int(b, 0x0f0f0f0f));
   v = nir_iand(b, nir_ior(b, v, nir_ishl_imm(b, v, 2)),
                nir_imm_int(b, 0x33333333));

   return nir_iand(b, nir_ior(b, v, nir_ishl_imm(b, v, 1)),
                   nir_imm_int(b, 0x55555555));
}

/* panvk_rt_omm_micro_index 的 NIR 版本，逐句照同一份参考代码（见 panvk_nir_rt.h）。
 * 全部是标量整数与浮点运算，没有分支。level 是描述里的细分级。 */
static nir_def *
panvk_rt_omm_micro_index_nir(nir_builder *b, nir_def *u, nir_def *v,
                             nir_def *level)
{
   nir_def *n = nir_ishl(b, nir_imm_int(b, 1), level);
   nir_def *n_minus_1 = nir_isub(b, n, nir_imm_int(b, 1));
   nir_def *n_f = nir_u2fN(b, n, 32);
   nir_def *zero = nir_imm_float(b, 0.0f);
   nir_def *one = nir_imm_float(b, 1.0f);

   /* 量化到 2^level 的网格。 */
   nir_def *fu = nir_fmul(b, nir_fclamp(b, u, zero, one), n_f);
   nir_def *fv = nir_fmul(b, nir_fclamp(b, v, zero, one), n_f);

   nir_def *iu_raw = nir_f2uN(b, fu, 32);
   nir_def *iv_raw = nir_f2uN(b, fv, 32);
   nir_def *uf = nir_fsub(b, fu, nir_u2fN(b, iu_raw, 32));
   nir_def *vf = nir_fsub(b, fv, nir_u2fN(b, iv_raw, 32));

   nir_def *iu = nir_umin(b, iu_raw, n_minus_1);
   nir_def *iv = nir_umin(b, iv_raw, n_minus_1);
   nir_def *iuv = nir_iadd(b, iu, iv);

   /* 格号落在三角形的最后一行时把 u 一侧折回来，使两个格号之和不超过 n。 */
   nir_def *excess = nir_iadd_imm(b, nir_isub(b, iuv, n), 1);

   iu = nir_isub(b, iu,
                 nir_bcsel(b, nir_uge(b, iuv, n), excess, nir_imm_int(b, 0)));

   nir_def *iw = nir_inot(b, nir_iadd(b, iu, iv));

   iw = nir_bcsel(b,
                  nir_iand(b, nir_fge_imm(b, nir_fadd(b, uf, vf), 1.0f),
                           nir_ult(b, iuv, n_minus_1)),
                  nir_isub(b, iw, nir_imm_int(b, 1)), iw);

   nir_def *b0 = nir_iand(b, nir_inot(b, nir_ixor(b, iu, iw)), n_minus_1);
   nir_def *t = nir_iand(b, nir_ixor(b, iu, iv), b0);
   nir_def *f = t;

   f = nir_ixor(b, f, nir_ushr_imm(b, f, 1));
   f = nir_ixor(b, f, nir_ushr_imm(b, f, 2));
   f = nir_ixor(b, f, nir_ushr_imm(b, f, 4));
   f = nir_ixor(b, f, nir_ushr_imm(b, f, 8));

   nir_def *b1 =
      nir_ior(b, nir_iand(b, nir_ixor(b, f, iu), nir_inot(b, b0)), t);

   b0 = panvk_rt_omm_spread_bits(b, b0);
   b1 = panvk_rt_omm_spread_bits(b, b1);

   return nir_ior(b, b0, nir_ishl_imm(b, b1, 1));
}

/* 三角形命中的不透明度微图分类。返回 OMM 的状态值 0～3（0 透明、
 * 1 不透明、2 未知透明、3 未知不透明），PANVK_RT_OMM_STATE_NONE 表示这个三角形不按
 * OMM 分类、调用方照旧按几何的不透明位判。
 *
 * 判定的次序：
 *   1. 叶结点的 reserved[1] 为 0（这个三角形不带 OMM 下标）或实例带
 *      DISABLE_OPACITY_MICROMAPS 时不分类；
 *   2. 特殊下标（0xfffffffc～0xffffffff，即 -4～-1）直接得状态 -1 - 下标；
 *   3. 普通下标经 OMM 链接表取 OMM 数组地址（表项由构建写在几何描述表之后，偏移记
 *      在底层结构头部的 instance_offset），读逐项描述与状态位；
 *   4. 两态模式（光线标志第 10 位或实例标志 FORCE_OPACITY_MICROMAP_2_STATE）把
 *      未知透明折成透明、未知不透明折成不透明。
 *
 * 底层结构的起点由实例结点的 bvh_offset（构建时写下的底层结构头部的 bvh_offset）
 * 从当前 BVH 基址减出来。微三角形数据按编号从 LSB 到 MSB 打包（bvh/pan_omm.h）。 */
static nir_def *
panvk_rt_omm_state(nir_builder *b, const struct panvk_ray_traversal_args *args,
                   const struct panvk_rt_ray_flags *ray_flags,
                   nir_def *barycentrics, nir_def *omm_index,
                   nir_def *omm_linked, nir_def *geometry_id_and_flags)
{
   nir_def *sbt_offset_and_flags =
      nir_load_deref(b, args->vars.sbt_offset_and_flags);

   nir_def *use =
      nir_iand(b, nir_ine_imm(b, omm_linked, 0),
               nir_inot(b, nir_test_mask(b, sbt_offset_and_flags,
                                         PANVK_RT_INSTANCE_DISABLE_OMMS)));

   nir_def *state = nir_imm_int(b, PANVK_RT_OMM_STATE_NONE);
   nir_def *new_state = state;

   nir_push_if(b, use);
   {
      nir_def *special = nir_uge_imm(b, omm_index, 0xfffffffcu);
      /* 特殊下标的状态是 -1 - 下标（-1～-4 折成 0～3）；普通下标的分支里覆盖。 */
      nir_def *special_state = nir_inot(b, omm_index);
      nir_def *normal_state = special_state;

      nir_push_if(b, nir_inot(b, special));
      {
         nir_def *geometry =
            nir_iand_imm(b, geometry_id_and_flags, 0x0fffffffu);
         nir_def *instance_addr = nir_load_deref(b, args->vars.instance_addr);
         nir_def *blas_bvh_offset = nir_load_global(
            b, 1, 32,
            nir_iadd_imm(b, instance_addr,
                         offsetof(struct pan_bvh_instance_node, bvh_offset)),
            .align_mul = 4,
            .align_offset = offsetof(struct pan_bvh_instance_node, bvh_offset) % 4);
         nir_def *blas_addr = nir_isub(
            b, nir_ishl_imm(b, nir_load_deref(b, args->vars.bvh_base), 3),
            nir_u2u64(b, blas_bvh_offset));
         nir_def *link_addr = nir_iadd(
            b,
            nir_iadd(b, blas_addr,
                     panvk_rt_load_u64(b, blas_addr,
                                       offsetof(struct pan_accel_struct_header,
                                                instance_offset))),
            nir_u2u64(b, nir_imul_imm(b, geometry,
                                      sizeof(struct pan_accel_struct_omm_link))));
         nir_def *omm_addr = panvk_rt_load_u64(b, link_addr, 0);
         nir_def *link_flags = nir_load_global(
            b, 1, 32,
            nir_iadd_imm(b, link_addr,
                         offsetof(struct pan_accel_struct_omm_link, flags)),
            .align_mul = 4,
            .align_offset = offsetof(struct pan_accel_struct_omm_link, flags) % 4);
         nir_def *value = nir_imm_int(b, PANVK_RT_OMM_STATE_NONE);
         nir_def *new_value = value;

         /* 链接表说这份几何带 OMM 数组时才解引用它：地址为 0 的几何只用特殊下标。 */
         nir_push_if(b, nir_iand(b, nir_ine_imm(b, omm_addr, 0),
                                 nir_test_mask(b, link_flags,
                                               PAN_OMM_LINK_LINKED)));
         {
            nir_def *desc = nir_load_global(
               b, 2, 32,
               nir_iadd(b,
                        nir_iadd(b, omm_addr,
                                 panvk_rt_load_u64(b, omm_addr,
                                                   offsetof(struct pan_omm_header,
                                                            desc_offset))),
                        nir_u2u64(b, nir_imul_imm(b, omm_index,
                                                  PAN_OMM_DESC_SIZE))),
               .align_mul = 8, .align_offset = 0);
            nir_def *level = nir_iand_imm(b, nir_channel(b, desc, 1), 0xffffu);
            /* 每个微三角形的位数等于格式的取值：两态 1 位、四态 2 位
             * （bvh/pan_omm.h 的两种格式与 VkOpacityMicromapFormatEXT 同值）。 */
            nir_def *format =
               nir_ushr_imm(b, nir_channel(b, desc, 1), 16);
            nir_def *micro = panvk_rt_omm_micro_index_nir(
               b, nir_channel(b, barycentrics, 0),
               nir_channel(b, barycentrics, 1), level);
            /* 状态位按编号从 LSB 到 MSB 打包：编号乘位数得位下标。 */
            nir_def *bit = nir_imul(b, micro, format);
            nir_def *byte_addr = nir_iadd(
               b,
               nir_iadd(b, omm_addr,
                        panvk_rt_load_u64(b, omm_addr,
                                          offsetof(struct pan_omm_header,
                                                   data_offset))),
               nir_u2u64(b, nir_iadd(b, nir_channel(b, desc, 0),
                                     nir_ushr_imm(b, bit, 3))));
            nir_def *byte = nir_u2u32(
               b, nir_load_global(b, 1, 8, byte_addr, .align_mul = 1));

            new_value = nir_iand(
               b, nir_ushr(b, byte, nir_iand_imm(b, bit, 7)),
               nir_isub(b, nir_ishl(b, nir_imm_int(b, 1), format),
                        nir_imm_int(b, 1)));
         }
         nir_pop_if(b, NULL);
         normal_state = nir_if_phi(b, new_value, value);
      }
      nir_pop_if(b, NULL);

      new_state = nir_if_phi(b, normal_state, special_state);
   }
   nir_pop_if(b, NULL);
   state = nir_if_phi(b, new_state, state);

   /* 两态模式：状态 2 折成 0、3 折成 1，即取最低位。 */
   nir_def *two_state =
      nir_ior(b, ray_flags->force_omm_2_state,
              nir_test_mask(b, sbt_offset_and_flags,
                            PANVK_RT_INSTANCE_FORCE_OMM_2_STATE));

   return nir_bcsel(b, nir_ine_imm(b, state, PANVK_RT_OMM_STATE_NONE),
                    nir_bcsel(b, two_state, nir_iand_imm(b, state, 1), state),
                    state);
}

/* 压栈一项：index 是栈指针对项数取模后的环形下标。私有栈写调用方交来的数组变量，
 * 共享栈按字节下标写共享内存，照 RADV 的 store_stack_entry（radv_nir_lower_ray_
 * queries.c 第 490～499 行，两个分支与这里的 if/else 相同）。 */
static void
panvk_rt_stack_store(nir_builder *b, const struct panvk_ray_traversal_args *args,
                     nir_def *index, nir_def *value)
{
   if (args->stack.kind == PANVK_RT_STACK_SHARED) {
      nir_store_shared(b, value, index, .base = args->stack.base, .align_mul = 4);
   } else if (glsl_get_vector_elements(
                 glsl_get_array_element(args->stack.storage->type)) == 4) {
      /* 紧排 uvec4 私有栈：每项 4 个 32 位结点占满一个 16 字节 Valhall TLS 槽 */
      nir_def *slot = nir_ushr_imm(b, index, 2);
      nir_def *comp = nir_iand_imm(b, index, 3);
      nir_deref_instr *elem = nir_build_deref_array(b, args->stack.storage, slot);
      nir_def *vec = nir_load_deref(b, elem);
      nir_def *comps[4];

      for (unsigned i = 0; i < 4; i++)
         comps[i] = nir_bcsel(b, nir_ieq_imm(b, comp, i), value,
                              nir_channel(b, vec, i));

      nir_store_deref(b, elem, nir_vec(b, comps, 4), 0xf);
   } else {
      nir_store_deref(b, nir_build_deref_array(b, args->stack.storage, index),
                      value, 0x1);
   }
}

/* 弹栈一项，与压栈相对，照 RADV 的 load_stack_entry（radv_nir_lower_ray_queries.c
 * 第 501～510 行）。 */
static nir_def *
panvk_rt_stack_load(nir_builder *b, const struct panvk_ray_traversal_args *args,
                    nir_def *index)
{
   if (args->stack.kind == PANVK_RT_STACK_SHARED) {
      return nir_load_shared(b, 1, 32, index, .base = args->stack.base,
                             .align_mul = 4);
   } else if (glsl_get_vector_elements(
                 glsl_get_array_element(args->stack.storage->type)) == 4) {
      nir_def *slot = nir_ushr_imm(b, index, 2);
      nir_def *comp = nir_iand_imm(b, index, 3);
      nir_def *vec =
         nir_load_deref(b, nir_build_deref_array(b, args->stack.storage, slot));
      nir_def *val = nir_channel(b, vec, 0);

      for (unsigned i = 1; i < 4; i++)
         val = nir_bcsel(b, nir_ieq_imm(b, comp, i), nir_channel(b, vec, i), val);

      return val;
   } else {
      return nir_load_deref(
         b, nir_build_deref_array(b, args->stack.storage, index));
   }
}

/* 读父链接。父链接每 64 字节 BVH 一个 32 位号，紧挨 BVH 起点之前、按下标倒着放
 * （encode.comp 的 set_parent 写入：地址 = bvh 起点 - 结点号/8*4 - 4）。结点号除以
 * 8 时 3 位类型位消失，结点偏移又是 64 字节对齐的，商正好是 64 字节槽的下标。
 * bvh_base_addr 是当前 BVH 起点的地址（bvh_base 左移 3 位）。照 RADV 的
 * fetch_parent_node（第 760～766 行）。 */
static nir_def *
panvk_rt_fetch_parent_node(nir_builder *b, nir_def *bvh_base_addr, nir_def *node)
{
   nir_def *offset = nir_iadd_imm(b, nir_imul_imm(b, nir_udiv_imm(b, node, 8), 4), 4);
   return nir_load_global(b, 1, 32,
                          nir_isub(b, bvh_base_addr, nir_u2u64(b, offset)),
                          .align_mul = 4);
}

/* 退出实例，照 RADV 的 build_instance_exit（第 798～825 行，GFX10 一支）。两种情形
 * 都表示当前底层结构已经遍历完：exit_cond 是栈指针回到了进入实例时的位置
 * （top_stack >= stack，栈里的待访问结点只剩进入本实例前压下的顶层结点）；
 * root_instance_exit 是父链接回溯回到了底层结构的根（上一轮访问的结点是根且当前
 * 结点无效）。恢复顶层的光线与基址，previous_node 记下实例结点号，使回溯与弹栈
 * 都能接着顶层走。 */
static void
panvk_rt_instance_exit(nir_builder *b, const struct panvk_ray_traversal_args *args,
                       nir_def *exit_cond)
{
   nir_def *root_instance_exit =
      nir_iand(b,
               nir_ieq_imm(b, nir_load_deref(b, args->vars.current_node),
                           PAN_BVH_INVALID_NODE),
               nir_ieq(b, nir_load_deref(b, args->vars.previous_node),
                       nir_load_deref(b, args->vars.instance_bottom_node)));
   nir_if *instance_exit = nir_push_if(b, nir_ior(b, exit_cond, root_instance_exit));
   instance_exit->control = nir_selection_control_dont_flatten;
   {
      nir_store_deref(b, args->vars.top_stack, nir_imm_int(b, -1), 1);
      nir_store_deref(b, args->vars.previous_node,
                      nir_load_deref(b, args->vars.instance_top_node), 1);
      nir_store_deref(b, args->vars.instance_bottom_node,
                      nir_imm_int(b, PANVK_RT_NO_INSTANCE_ROOT), 1);

      nir_store_deref(b, args->vars.bvh_base, args->root_bvh_base, 0x1);
      nir_store_deref(b, args->vars.origin, args->origin, 7);
      nir_store_deref(b, args->vars.dir, args->dir, 7);
      nir_store_deref(b, args->vars.inv_dir, panvk_nir_rt_inv_dir(b, args->dir), 7);
   }
   nir_pop_if(b, NULL);
}

/* 三角形叶结点的命中判定与回调，照 RADV 的 insert_traversal_triangle_case（第
 * 586～648 行）。剔除按 RADV 的次序：先按 tmax 剔除，正反面折算实例的翻转位后按
 * no_skip_triangles、正反面剔除（实例的 FACING_CULL_DISABLE 可豁免）与 tmin 剔除，
 * 再按不透明剔除，最后才调回调。 */
static void
panvk_rt_traversal_triangle_case(nir_builder *b,
                                 const struct panvk_ray_traversal_args *args,
                                 const struct panvk_rt_ray_flags *ray_flags,
                                 nir_def *result, nir_def *bvh_node)
{
   if (!args->triangle_cb)
      return;

   /* T11 的求交已除以带符号的 det：第 1 分量是沿方向的距离 t，第 4 分量是正反面
    * 符号（+1 正面、-1 背面），第 2、3 分量是两个重心坐标。 */
   struct panvk_rt_triangle_intersection intersection;
   intersection.t = nir_channel(b, result, 0);

   nir_def *tmax = nir_load_deref(b, args->vars.tmax);

   nir_push_if(b, nir_flt(b, intersection.t, tmax));
   {
      intersection.frontface = nir_fgt_imm(b, nir_channel(b, result, 3), 0.0f);
      nir_def *switch_ccw =
         nir_test_mask(b, nir_load_deref(b, args->vars.sbt_offset_and_flags),
                       PAN_INSTANCE_TRIANGLE_FLIP_FACING);
      intersection.frontface = nir_ixor(b, intersection.frontface, switch_ccw);

      nir_def *not_cull = ray_flags->no_skip_triangles;
      nir_def *not_facing_cull =
         nir_bcsel(b, intersection.frontface, ray_flags->no_cull_front,
                   ray_flags->no_cull_back);

      not_cull = nir_iand(
         b, not_cull,
         nir_ior(b, not_facing_cull,
                 nir_test_mask(b, nir_load_deref(b, args->vars.sbt_offset_and_flags),
                               PAN_INSTANCE_TRIANGLE_FACING_CULL_DISABLE)));

      nir_push_if(b, nir_iand(b, nir_flt(b, args->tmin, intersection.t), not_cull));
      {
         intersection.base.node_addr = panvk_nir_rt_node_addr(b, bvh_node);
         nir_def *triangle_info = nir_load_global(
            b, 2, 32,
            nir_iadd_imm(b, intersection.base.node_addr,
                         offsetof(struct pan_bvh_triangle_node, triangle_id)),
            .align_mul = 64,
            .align_offset = offsetof(struct pan_bvh_triangle_node, triangle_id) % 64);
         intersection.base.primitive_id = nir_channel(b, triangle_info, 0);
         intersection.base.geometry_id_and_flags = nir_channel(b, triangle_info, 1);
         /* T11 返回的第 2、3 分量是两个重心坐标（RADV 在第 638～639 行把第 2、
          * 3 分量除以 div，它的第 2、3 分量未除以 det）。 */
         intersection.barycentrics = nir_channels(b, result, 0x6);

         const bool allow_omm = args->allow_omm || !args->allow_omm_known;
         nir_def *not_opaque_cull;

         if (allow_omm) {
            /* 叶结点的 reserved[0] 是 OMM 下标、reserved[1] 为 1 表示这个三角形带
             * OMM 下标（bvh/pan_bvh.h 的 struct pan_bvh_triangle_node）。分类放在读完
             * 图元号与几何号之后、不透明判定之前。 */
            nir_def *omm_info = nir_load_global(
               b, 2, 32,
               nir_iadd_imm(b, intersection.base.node_addr,
                            offsetof(struct pan_bvh_triangle_node, reserved)),
               .align_mul = 64,
               .align_offset = offsetof(struct pan_bvh_triangle_node, reserved) % 64);
            nir_def *omm_state = panvk_rt_omm_state(
               b, args, ray_flags, intersection.barycentrics,
               nir_channel(b, omm_info, 0), nir_channel(b, omm_info, 1),
               intersection.base.geometry_id_and_flags);
            nir_def *omm_used =
               nir_ine_imm(b, omm_state, PANVK_RT_OMM_STATE_NONE);

            /* 不透明或未知的微三角形用"状态是不透明"代替几何的不透明位，交给
             * panvk_rt_hit_is_opaque 合成实例与光线的强制位：强制位在微贴图分类之后才
             * 生效（DXR 规范：分类出透明的微三角形之后强制不透明也不能把它变成命中）。 */
            intersection.base.opaque = panvk_rt_hit_is_opaque(
               b, nir_load_deref(b, args->vars.sbt_offset_and_flags), ray_flags,
               nir_bcsel(b, omm_used,
                         nir_ior(b,
                                 nir_iand_imm(b,
                                              intersection.base.geometry_id_and_flags,
                                              0x0fffffffu),
                                 nir_bcsel(b, nir_ieq_imm(b, omm_state, 1),
                                           nir_imm_int(b, (int)VK_GEOMETRY_OPAQUE),
                                           nir_imm_int(b, 0))),
                         intersection.base.geometry_id_and_flags));

            not_opaque_cull =
               nir_bcsel(b, intersection.base.opaque, ray_flags->no_cull_opaque,
                         ray_flags->no_cull_no_opaque);

            /* 判为透明的微三角形按规范忽略这个候选、继续遍历，与剔除标志无关。 */
            not_opaque_cull = nir_iand(
               b, not_opaque_cull,
               nir_inot(b, nir_iand(b, omm_used, nir_ieq_imm(b, omm_state, 0))));
         } else {
            /* 非 OMM 管线：不读叶结点的 reserved 两字、不生成 OMM 分类 IR。 */
            intersection.base.opaque = panvk_rt_hit_is_opaque(
               b, nir_load_deref(b, args->vars.sbt_offset_and_flags), ray_flags,
               intersection.base.geometry_id_and_flags);
            not_opaque_cull =
               nir_bcsel(b, intersection.base.opaque, ray_flags->no_cull_opaque,
                         ray_flags->no_cull_no_opaque);
         }

         nir_push_if(b, not_opaque_cull);
         {
            args->triangle_cb(b, &intersection, args, ray_flags);
         }
         nir_pop_if(b, NULL);
      }
      nir_pop_if(b, NULL);
   }
   nir_pop_if(b, NULL);
}

/* 程序化图元的叶结点命中判定与回调，照 RADV 的 insert_traversal_aabb_case（第
 * 713～738 行）。AABB 叶能被访问到说明它在父结点里的包围盒已被求交命中，这里
 * 不再按 tmin/tmax 剔除，只按跳过程序化与不透明两类标志剔除。 */
static void
panvk_rt_traversal_aabb_case(nir_builder *b,
                             const struct panvk_ray_traversal_args *args,
                             const struct panvk_rt_ray_flags *ray_flags,
                             nir_def *bvh_node)
{
   if (!args->aabb_cb)
      return;

   nir_push_if(b, ray_flags->no_skip_aabbs);
   {
      struct panvk_rt_leaf_intersection intersection;
      intersection.node_addr = panvk_nir_rt_node_addr(b, bvh_node);
      nir_def *aabb_info = nir_load_global(
         b, 2, 32,
         nir_iadd_imm(b, intersection.node_addr,
                      offsetof(struct pan_bvh_aabb_node, primitive_id)),
         .align_mul = 64,
         .align_offset = offsetof(struct pan_bvh_aabb_node, primitive_id) % 64);
      intersection.primitive_id = nir_channel(b, aabb_info, 0);
      intersection.geometry_id_and_flags = nir_channel(b, aabb_info, 1);
      intersection.opaque =
         panvk_rt_hit_is_opaque(b, nir_load_deref(b, args->vars.sbt_offset_and_flags),
                                ray_flags, intersection.geometry_id_and_flags);

      nir_push_if(b, nir_bcsel(b, intersection.opaque, ray_flags->no_cull_opaque,
                               ray_flags->no_cull_no_opaque));
      {
         args->aabb_cb(b, &intersection, args);
      }
      nir_pop_if(b, NULL);
   }
   nir_pop_if(b, NULL);
}

nir_def *
panvk_build_ray_traversal(nir_builder *b, const struct panvk_ray_traversal_args *args)
{
   /* 遍历循环，照 radv_build_ray_traversal（radv_nir_rt_common.c 第 827～1128 行）
    * 的 GFX10 软件一支。循环结束的三个条件见 panvk_build_ray_traversal 的头文件
    * 注释：栈空（栈指针小于一步，或父链接回溯回到根）返回假；回调要求结束与
    * 回调要求暂停都是回调里 nir_jump 跳出循环，返回保持为真的 incomplete。
    *
    * 每轮的次序：当前结点无效时先看栈（空则结束；回到进入实例的位置则退出实例；
    * 栈指针回到低水位说明栈溢出过、待访问结点已被覆盖，按父链接回溯，否则弹栈），
    * 有效则清掉 previous_node；然后取当前结点，按低 3 位类型分派。
    */
   nir_variable *incomplete =
      nir_local_variable_create(b->impl, glsl_bool_type(), "incomplete");
   nir_store_var(b, incomplete, nir_imm_true(b), 0x1);

   struct panvk_rt_ray_flags ray_flags = {
      .force_opaque = panvk_rt_test_flag(b, args, SpvRayFlagsOpaqueKHRMask, true),
      .force_not_opaque =
         panvk_rt_test_flag(b, args, SpvRayFlagsNoOpaqueKHRMask, true),
      .terminate_on_first_hit =
         panvk_rt_test_flag(b, args, SpvRayFlagsTerminateOnFirstHitKHRMask, true),
      .no_cull_front =
         panvk_rt_test_flag(b, args, SpvRayFlagsCullFrontFacingTrianglesKHRMask, false),
      .no_cull_back =
         panvk_rt_test_flag(b, args, SpvRayFlagsCullBackFacingTrianglesKHRMask, false),
      .no_cull_opaque =
         panvk_rt_test_flag(b, args, SpvRayFlagsCullOpaqueKHRMask, false),
      .no_cull_no_opaque =
         panvk_rt_test_flag(b, args, SpvRayFlagsCullNoOpaqueKHRMask, false),
      .no_skip_triangles =
         panvk_rt_test_flag(b, args, SpvRayFlagsSkipTrianglesKHRMask, false),
      .no_skip_aabbs = panvk_rt_test_flag(b, args, SpvRayFlagsSkipAABBsKHRMask, false),
      .force_omm_2_state = panvk_rt_test_flag(
         b, args, SpvRayFlagsForceOpacityMicromap2StateEXTMask, true),
   };

   nir_push_loop(b);
   {
      nir_push_if(b, nir_ieq_imm(b, nir_load_deref(b, args->vars.current_node),
                                 PAN_BVH_INVALID_NODE));
      {
         /* 栈空（本条光线从未压栈）：所有可达结点都访问过了。 */
         nir_push_if(b, nir_ilt_imm(b, nir_load_deref(b, args->vars.stack),
                                    args->stack.stride));
         {
            nir_store_var(b, incomplete, nir_imm_false(b), 0x1);
            nir_jump(b, nir_jump_break);
         }
         nir_pop_if(b, NULL);

         panvk_rt_instance_exit(
            b, args,
            nir_ige(b, nir_load_deref(b, args->vars.top_stack),
                    nir_load_deref(b, args->vars.stack)));

         /* 栈指针回到低水位：栈溢出过，低位的待访问结点已被覆盖，不能弹栈，按
          * previous_node 的父链接回溯。previous_node 是上一轮访问的结点，回到
          * 它的父结点后由内部结点一节"从上一轮访问的儿子之后继续"接上；父结点
          * 号无效说明回溯到了根，整棵树访问完。 */
         nir_push_if(b, nir_ige(b, nir_load_deref(b, args->vars.stack_low_watermark),
                                nir_load_deref(b, args->vars.stack)));
         {
            nir_def *prev = nir_load_deref(b, args->vars.previous_node);
            nir_def *bvh_base_addr =
               nir_ishl_imm(b, nir_load_deref(b, args->vars.bvh_base), 3);
            nir_def *parent = panvk_rt_fetch_parent_node(b, bvh_base_addr, prev);
            nir_push_if(b, nir_ieq_imm(b, parent, PAN_BVH_INVALID_NODE));
            {
               nir_store_var(b, incomplete, nir_imm_false(b), 0x1);
               nir_jump(b, nir_jump_break);
            }
            nir_pop_if(b, NULL);
            nir_store_deref(b, args->vars.current_node, parent, 0x1);
         }
         nir_push_else(b, NULL);
         {
            nir_store_deref(b, args->vars.stack,
                            nir_iadd_imm(b, nir_load_deref(b, args->vars.stack),
                                         -args->stack.stride),
                            1);

            nir_def *stack_ptr =
               nir_umod_imm(b, nir_load_deref(b, args->vars.stack),
                            args->stack.entries * args->stack.stride);
            nir_store_deref(b, args->vars.current_node,
                            panvk_rt_stack_load(b, args, stack_ptr), 0x1);
            nir_store_deref(b, args->vars.previous_node,
                            nir_imm_int(b, PAN_BVH_INVALID_NODE), 0x1);
         }
         nir_pop_if(b, NULL);
      }
      nir_push_else(b, NULL);
      {
         nir_store_deref(b, args->vars.previous_node,
                         nir_imm_int(b, PAN_BVH_INVALID_NODE), 0x1);
      }
      nir_pop_if(b, NULL);

      nir_def *bvh_node = nir_load_deref(b, args->vars.current_node);
      nir_store_deref(b, args->vars.current_node, nir_imm_int(b, PAN_BVH_INVALID_NODE),
                      0x1);

      nir_def *prev_node = nir_load_deref(b, args->vars.previous_node);
      nir_store_deref(b, args->vars.previous_node, bvh_node, 0x1);

      /* 相对结点号加上基址得到绝对编码的结点号（见头文件的结点号约定）。 */
      nir_def *global_bvh_node =
         nir_iadd(b, nir_load_deref(b, args->vars.bvh_base), nir_u2u64(b, bvh_node));

      /* 按结点号低 3 位的类型分派，四层判定的结构照 RADV 第 955～1102 行。三个位与
       * 嵌套次序取 bvh/pan_bvh.h 的 PAN_BVH_TEST_* 与 PAN_BVH_TRAVERSAL_CASE（主机
       * 单测按同一份定义核对）：
       *   第 2 位：box16（4）、box32（5）、实例（6）、AABB（7）有，三角形（0）没有；
       *   第 1 位：实例与 AABB 有，box16、box32 没有；
       *   第 0 位：不满足第 1 位的一组里分 box32（有）与 box16（没有），满足的一组里
       *           分 AABB（有）与实例（没有）。 */
      nir_push_if(b, nir_test_mask(b, bvh_node, PAN_BVH_TEST_NOT_TRIANGLE));
      {
         nir_push_if(b, nir_test_mask(b, bvh_node, PAN_BVH_TEST_LEAF));
         {
            nir_push_if(b, nir_test_mask(b, bvh_node, PAN_BVH_TEST_AABB));
            {
               panvk_rt_traversal_aabb_case(b, args, &ray_flags, global_bvh_node);
            }
            nir_push_else(b, NULL);
            {
               /* 实例结点：按掩码与标志进入底层结构，记下返回点，照 RADV 第
                * 963～1028 行（去掉统计用的 iteration_instance_count 与只给
                * 硬件一支用的强制不透明指针标志）。 */
               nir_def *instance_node_addr = panvk_nir_rt_node_addr(b, global_bvh_node);
               nir_store_deref(b, args->vars.instance_addr, instance_node_addr, 1);

               struct panvk_rt_instance instance;
               struct panvk_rt_instance_ray object;
               panvk_nir_rt_enter_instance(b, global_bvh_node, args->origin,
                                           args->dir, &instance, &object);

               nir_store_deref(b, args->vars.sbt_offset_and_flags,
                               instance.sbt_offset_and_flags, 1);

               if (!args->ignore_cull_mask) {
                  nir_push_if(b, panvk_nir_rt_instance_cull(
                                     b, instance.custom_instance_and_mask,
                                     args->cull_mask));
                  {
                     nir_jump(b, nir_jump_continue);
                  }
                  nir_push_else(b, NULL);
               }

               nir_store_deref(b, args->vars.top_stack,
                               nir_load_deref(b, args->vars.stack), 1);

               /* bvh_ptr 的低位是底层结构根的地址右移 3 位（PAN_BVH_ADDR_TO_NODE
                * 的 45 位掩码），高位是 PAN_BLAS_POINTER_* 标志。本遍历不读这些
                * 标志（见文件头注释），清掉后存进 bvh_base。 */
               nir_def *bvh_ptr = nir_iand_imm(b, instance.bvh_ptr,
                                               (uint64_t)(1ull << 45) - 1);
               nir_store_deref(b, args->vars.bvh_base, bvh_ptr, 0x1);

               /* 压入底层结构的根结点（相对结点号，偏移 0 的 box32），记下进出
                * 两端：instance_top_node 是顶层里的实例结点号，instance_bottom_
                * node 是底层结构的根结点号。 */
               nir_store_deref(b, args->vars.current_node,
                               nir_imm_int(b, PAN_BVH_ROOT_NODE), 0x1);
               nir_store_deref(b, args->vars.instance_bottom_node,
                               nir_imm_int(b, PAN_BVH_ROOT_NODE), 1);
               nir_store_deref(b, args->vars.instance_top_node, bvh_node, 1);

               /* 变换到物体空间。 */
               nir_store_deref(b, args->vars.origin, object.origin, 7);
               nir_store_deref(b, args->vars.dir, object.dir, 7);
               nir_store_deref(b, args->vars.inv_dir, object.inv_dir, 7);

               if (!args->ignore_cull_mask)
                  nir_pop_if(b, NULL);
            }
            nir_pop_if(b, NULL);
         }
         nir_push_else(b, NULL);
         {
            /* box32 与 box16 内部结点：先按第 0 位选出包围盒的读法（不满足第 1 位的
             * 一组里，第 0 位为 1 是 box32、为 0 是 box16），再走同一段按进入 t 升序
             * 压栈的逻辑，照 RADV 第 1039～1084 行。 */
            nir_def *result_box32;
            nir_def *result_box16;
            nir_push_if(b, nir_test_mask(b, bvh_node, PAN_BVH_TEST_BOX32));
            {
               result_box32 = panvk_nir_rt_intersect_box(
                  b, global_bvh_node, nir_load_deref(b, args->vars.origin),
                  nir_load_deref(b, args->vars.inv_dir),
                  nir_load_deref(b, args->vars.tmax));
            }
            nir_push_else(b, NULL);
            {
               result_box16 = panvk_nir_rt_intersect_box16(
                  b, global_bvh_node, nir_load_deref(b, args->vars.origin),
                  nir_load_deref(b, args->vars.inv_dir),
                  nir_load_deref(b, args->vars.tmax));
            }
            nir_pop_if(b, NULL);

            nir_def *result = nir_if_phi(b, result_box32, result_box16);

            nir_push_if(b, nir_ieq_imm(b, prev_node, PAN_BVH_INVALID_NODE));
            {
               /* 新访问的结点：0 号儿子接着访问，1～3 号压栈。压栈次序是 3、2、
                * 1，使弹出次序与 0 号相接、按进入 t 升序访问；1～3 号无效的不压。
                * 三个 if 依次嵌套（照 RADV 第 1050～1071 行），使 3 号在 1、2 号
                * 都有效时才压。 */
               nir_def *new_nodes[4];
               for (unsigned i = 0; i < 4; ++i)
                  new_nodes[i] = nir_channel(b, result, i);

               for (unsigned i = 1; i < 4; ++i)
                  nir_push_if(b, nir_ine_imm(b, new_nodes[i], PAN_BVH_INVALID_NODE));

               for (unsigned i = 4; i-- > 1;) {
                  nir_def *stack = nir_load_deref(b, args->vars.stack);
                  nir_def *stack_ptr =
                     nir_umod_imm(b, stack, args->stack.entries * args->stack.stride);
                  panvk_rt_stack_store(b, args, stack_ptr, new_nodes[i]);
                  nir_store_deref(b, args->vars.stack,
                                  nir_iadd_imm(b, stack, args->stack.stride), 1);

                  if (i == 1) {
                     /* 记低水位：栈指针超过项数后，被覆盖的待访问结点从
                      * 栈指针 - 项数 处起不再有效，弹栈回到它就得改回溯。 */
                     nir_def *new_watermark =
                        nir_iadd_imm(b, nir_load_deref(b, args->vars.stack),
                                     -args->stack.entries * args->stack.stride);
                     new_watermark =
                        nir_imax(b, nir_load_deref(b, args->vars.stack_low_watermark),
                                 new_watermark);
                     nir_store_deref(b, args->vars.stack_low_watermark,
                                     new_watermark, 0x1);
                  }

                  nir_pop_if(b, NULL);
               }
               nir_store_deref(b, args->vars.current_node, new_nodes[0], 0x1);
            }
            nir_push_else(b, NULL);
            {
               /* 回溯后回到父结点：从上一轮访问的儿子（prev_node）之后继续，
                * 照 RADV 第 1074～1083 行。prev_node 不在四个儿子里（比如它就是
                * 本结点的上层）时没有下一个，当前结点无效，下一轮接着回溯。 */
               nir_def *next = nir_imm_int(b, PAN_BVH_INVALID_NODE);
               for (unsigned i = 0; i < 3; ++i)
                  next = nir_bcsel(b, nir_ieq(b, prev_node, nir_channel(b, result, i)),
                                   nir_channel(b, result, i + 1), next);
               nir_store_deref(b, args->vars.current_node, next, 0x1);
            }
            nir_pop_if(b, NULL);
         }
         nir_pop_if(b, NULL);
      }
      nir_push_else(b, NULL);
      {
         /* 三角形叶结点，照 RADV 第 1088～1101 行。 */
         nir_def *result = panvk_nir_rt_intersect_triangle(
            b, global_bvh_node, nir_load_deref(b, args->vars.origin),
            nir_load_deref(b, args->vars.dir), nir_load_deref(b, args->vars.inv_dir));
         panvk_rt_traversal_triangle_case(b, args, &ray_flags, result,
                                          global_bvh_node);
      }
      nir_pop_if(b, NULL);
   }
   nir_pop_loop(b, NULL);

   return nir_load_var(b, incomplete);
}
