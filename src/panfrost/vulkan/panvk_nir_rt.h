/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

#ifndef PANVK_NIR_RT_H
#define PANVK_NIR_RT_H

#include <stdint.h>

#include "nir/nir_builder.h"

/* 软件光线遍历在 NIR 中生成的构件。函数只接 nir_builder 与 nir_def，不创建着色器
 * 变量，也不保存跨调用的状态；遍历循环与栈由 panvk_build_ray_traversal 生成。
 *
 * 结点号与结点字段的布局见 bvh/pan_bvh.h。坐标与 t 的单位是物体空间的距离，除以
 * 方向向量后与 tmin、tmax 同单位；调用方负责把方向归一化或按同一方向比较。
 */

/* 实例结点的两个不透明度微图标志，占 sbt_offset_and_flags 高 8 位里 PAN_INSTANCE_*
 * 之后的两个空闲位（bvh/pan_bvh.h 的实例标志一段）。Vulkan 的位号是实例标志的第
 * 4、5 位（VK_GEOMETRY_INSTANCE_FORCE_OPACITY_MICROMAP_2_STATE_BIT_EXT 与
 * VK_GEOMETRY_INSTANCE_DISABLE_OPACITY_MICROMAPS_BIT_EXT）；着色器一侧的
 * vk_build_helpers.h 没有这两个常量，bvh/encode.comp 按同样的位号写，两处须一致。 */
#define PANVK_RT_INSTANCE_FORCE_OMM_2_STATE (1u << 27)
#define PANVK_RT_INSTANCE_DISABLE_OMMS      (1u << 26)

/* OMM 分类不成立时遍历用的状态值，见 panvk_rt_omm_state 的说明。 */
#define PANVK_RT_OMM_STATE_NONE 4u

/* 重心坐标到微三角形编号的参照实现，照 Vulkan 微贴图扩展附录的 Reference Code
 * （BarycentricsToSpaceFillingCurveIndex）逐句移植。u、v 是命中的两个重心坐标，
 * 即顶点 1 与顶点 2 的权重：遍历章规定三角形候选交出 b、c 两个顶点的坐标
 * （[参考: ext-src/vulkan-docs/chapters/raytraversal.adoc:203-206]），DXR 的
 * barycentrics.x、.y 同序（[参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5704-5708]）。
 * level 是细分级 0～12，返回 0～4^level-1 的编号。
 *
 * 遍历的 NIR 版本逐句照这一份生成（panvk_nir_rt.c 的 panvk_rt_omm_micro_index_nir），
 * 主机单测按它核对编号，改动时两处一起改。 */
static inline uint32_t
panvk_rt_omm_micro_index(float u, float v, uint32_t level)
{
   const uint32_t n = 1u << level;
   uint32_t iu, iv, iuv, iw;

   if (u < 0.0f)
      u = 0.0f;
   if (u > 1.0f)
      u = 1.0f;
   if (v < 0.0f)
      v = 0.0f;
   if (v > 1.0f)
      v = 1.0f;

   const float fu = u * (float)n;
   const float fv = v * (float)n;

   iu = (uint32_t)fu;
   iv = (uint32_t)fv;

   const float uf = fu - (float)iu;
   const float vf = fv - (float)iv;

   if (iu >= n)
      iu = n - 1u;
   if (iv >= n)
      iv = n - 1u;

   iuv = iu + iv;

   if (iuv >= n)
      iu -= iuv - n + 1u;

   iw = ~(iu + iv);

   if (uf + vf >= 1.0f && iuv < n - 1u)
      --iw;

   uint32_t b0 = ~(iu ^ iw);
   b0 &= n - 1u;
   const uint32_t t = (iu ^ iv) & b0;
   uint32_t f = t;

   f ^= f >> 1u;
   f ^= f >> 2u;
   f ^= f >> 4u;
   f ^= f >> 8u;

   uint32_t b1 = ((f ^ iu) & ~b0) | t;

   b0 = (b0 | (b0 << 8u)) & 0x00ff00ffu;
   b0 = (b0 | (b0 << 4u)) & 0x0f0f0f0fu;
   b0 = (b0 | (b0 << 2u)) & 0x33333333u;
   b0 = (b0 | (b0 << 1u)) & 0x55555555u;
   b1 = (b1 | (b1 << 8u)) & 0x00ff00ffu;
   b1 = (b1 | (b1 << 4u)) & 0x0f0f0f0fu;
   b1 = (b1 | (b1 << 2u)) & 0x33333333u;
   b1 = (b1 | (b1 << 1u)) & 0x55555555u;

   return b0 | (b1 << 1u);
}

/* 实例结点的前三个字段与进入结果。实例结点见 bvh/pan_bvh.h 的
 * struct pan_bvh_instance_node。 */
struct panvk_rt_instance {
   /* 底层结构的根结点号，低 32 位是结点号，高位带 PAN_BLAS_POINTER_* 标志。 */
   nir_def *bvh_ptr;
   /* 低 24 位是应用的实例号，高 8 位是可见性掩码。 */
   nir_def *custom_instance_and_mask;
   /* 低 24 位是 sbt offset，高 8 位是 PAN_INSTANCE_* 实例标志。 */
   nir_def *sbt_offset_and_flags;
};

/* 进入实例后的光线。起点与方向都变换到实例的物体空间，方向不归一化。 */
struct panvk_rt_instance_ray {
   nir_def *origin;
   nir_def *dir;
   /* dir 的逐分量倒数，未做 clamp；包围盒求交会自行 clamp。 */
   nir_def *inv_dir;
};

/* 结点号转 GPU 地址，按 bvh/pan_bvh.h 的 PAN_BVH_NODE_TO_ADDR：结点号清掉低 3 位
 * 类型后左移 3 即地址，高位为 0。 */
nir_def *
panvk_nir_rt_node_addr(nir_builder *b, nir_def *node);

/* 方向的逐分量倒数，clamp 到 ±FLT_MAX。方向分量为 0 时倒数为无穷，clamp 用来避免
 * 包围盒求交里的 Inf - Inf 产生 NaN。 */
nir_def *
panvk_nir_rt_inv_dir(nir_builder *b, nir_def *dir);

/* 四叉内部结点的包围盒求交。node 是内部结点号，origin、inv_dir 在结点所在的空间。
 * 返回 uvec4：四个命中的子结点号按进入 t 升序排列，未命中的写 PAN_BVH_INVALID_NODE。
 * 命中条件是子结点包围盒的离开 t 不小于 max(0, 进入 t)，且进入 t 小于光线的 tmax；
 * x 分量为 NaN 的子结点视为无效。 */
nir_def *
panvk_nir_rt_intersect_box(nir_builder *b, nir_def *node, nir_def *origin,
                           nir_def *inv_dir, nir_def *tmax);

/* 三角形叶结点的水密求交。node 是三角形结点号，origin、dir、inv_dir 在物体空间。
 * 返回 vec4：沿方向的距离 t、两个重心坐标 lambda0 与 lambda1、正反面符号。t 与两个
 * 重心坐标都已除以带符号的 det，所以命中时都是真实值，背面命中也为正；第三个重心
 * 坐标是 1 - lambda0 - lambda1。正反面是 det 的符号，+1 表示从起点看去顶点顺时针
 * （Vulkan 与 D3D12 的正面），-1 表示背面。不命中或命中在起点后方时返回
 * (INF, 0, 0, 0)。 */
nir_def *
panvk_nir_rt_intersect_triangle(nir_builder *b, nir_def *node, nir_def *origin,
                                nir_def *dir, nir_def *inv_dir);

/* 可见性掩码的剔除判定。cull_mask 是应用给光线查询的 8 位掩码（0～255），
 * custom_instance_and_mask 的高 8 位是实例掩码。函数内把 cull_mask 左移 24 位后与
 * 实例掩码相与，相与为 0（小于 1 << 24）时返回真，表示按规范丢弃该实例
 * （[参考: ext-src/vulkan-docs/chapters/raytraversal.adoc:332-333]；
 * RADV 的软件路径 radv_nir_rt_common.c 第 983～989 行、硬件路径第 1259 行，
 * cull_mask 在 radv_nir_lower_ray_queries.c 第 278 行左移 24 位）。返回真 = 跳过该
 * 实例，返回假 = 实例可见。 */
nir_def *
panvk_nir_rt_instance_cull(nir_builder *b, nir_def *custom_instance_and_mask,
                           nir_def *cull_mask);

/* 进入实例：读实例结点的前 16 字节与 wto_matrix，填 instance，并把世界空间的
 * origin、dir 变换到物体空间。node 是实例结点号（不是地址）。object 的 inv_dir 是
 * 物体空间 dir 的逐分量倒数，未 clamp。 */
void
panvk_nir_rt_enter_instance(nir_builder *b, nir_def *node, nir_def *origin,
                            nir_def *dir, struct panvk_rt_instance *instance,
                            struct panvk_rt_instance_ray *object);

/* 遍历循环。参数与回调结构照 RADV 的 radv_ray_traversal_args（mesa:src/amd/vulkan/nir
 * /radv_nir_rt_common.h 第 127～155 行），循环体照 radv_build_ray_traversal（mesa:
 * src/amd/vulkan/nir/radv_nir_rt_common.c 第 827～1128 行）的 GFX10 软件一支；栈的
 * 两种放法照 mesa:src/amd/vulkan/nir/radv_nir_lower_ray_queries.c 第 155～195 行
 * （放共享内存还是私有内存的判定）与第 490～510 行（两种栈的读写）。
 *
 * 结点号约定：状态变量与栈里存的是相对当前 BVH 基址的结点号（结点偏移除以 8 或上
 * 3 位类型，见 bvh/pan_bvh.h），bvh_base 存 BVH 起点地址右移 3 位；两者相加就是
 * panvk_nir_rt_node_addr 要的绝对编码结点号。与 RADV 把结点号加到 bvh_base 上再取
 * 地址（radv_nir_rt_common.c 第 405～414、942 行）是同一个做法，子结点号与父链接都
 * 按编码时的相对值原样进出，不必换算。
 */

/* 不在实例里时 instance_bottom_node 的取值，照 RADV_BVH_NO_INSTANCE_ROOT
 * （radv_nir_rt_common.h 第 157～159 行）：故意不同于 PAN_BVH_INVALID_NODE 与任何
 * 真实结点号，使"回溯到底层结构的根"这一实例退出条件在实例外永不成立。 */
#define PANVK_RT_NO_INSTANCE_ROOT 0xfffffffeu

struct panvk_ray_traversal_args;

/* 九个光线标志位的判定结果，照 radv_ray_flags（radv_nir_rt_common.h 第 39～49 行）。
 * 输入是 SPIR-V 的 SpvRayFlags*Mask 位；no_* 是各位取反后的形式，与剔除判定的
 * 次序对应。四个剔除与两个强制标志按规范互斥（[参考:
 * ext-src/vulkan-docs/chapters/raytraversal.adoc:492-493]）。
 * force_omm_2_state 是 SpvRayFlagsForceOpacityMicromap2StateEXTMask（第 10 位），
 * 按两态模式解释四态微贴图。 */
struct panvk_rt_ray_flags {
   nir_def *force_opaque;
   nir_def *force_not_opaque;
   nir_def *terminate_on_first_hit;
   nir_def *no_cull_front;
   nir_def *no_cull_back;
   nir_def *no_cull_opaque;
   nir_def *no_cull_no_opaque;
   nir_def *no_skip_triangles;
   nir_def *no_skip_aabbs;
   nir_def *force_omm_2_state;
};

/* 叶结点命中的公共字段，照 radv_leaf_intersection（radv_nir_rt_common.h 第 51～56
 * 行）。geometry_id_and_flags 的低 28 位是几何号、最高位是不透明标志；opaque 是
 * 折算了几何、实例与光线三方标志后的判定。 */
struct panvk_rt_leaf_intersection {
   nir_def *node_addr;
   nir_def *primitive_id;
   nir_def *geometry_id_and_flags;
   nir_def *opaque;
};

/* 三角形命中，照 radv_triangle_intersection（radv_nir_rt_common.h 第 61～67 行）。
 * t 是沿方向的距离，barycentrics 是两个重心坐标，frontface 是正反面（真 = 从起点
 * 看去顶点顺时针，实例的翻转位已折算）。 */
struct panvk_rt_triangle_intersection {
   struct panvk_rt_leaf_intersection base;

   nir_def *t;
   nir_def *frontface;
   nir_def *barycentrics;
};

/* 三角形与 AABB 的命中回调，照 radv 的两个 intersection_cb（radv_nir_rt_common.h
 * 第 58～59、69～71 行）。回调要结束或暂停遍历时直接 nir_jump 跳出遍历循环；
 * 跳出后 panvk_build_ray_traversal 返回真，交回着色器。 */
typedef void (*panvk_rt_aabb_intersection_cb)(
   nir_builder *b, struct panvk_rt_leaf_intersection *intersection,
   const struct panvk_ray_traversal_args *args);

typedef void (*panvk_rt_triangle_intersection_cb)(
   nir_builder *b, struct panvk_rt_triangle_intersection *intersection,
   const struct panvk_ray_traversal_args *args,
   const struct panvk_rt_ray_flags *ray_flags);

/* 遍历循环读写的状态变量，照 radv_ray_traversal_vars（radv_nir_rt_common.h 第 78～
 * 125 行），全部由调用方建成 nir_variable、传 deref 进来，使光线查询能在 Proceed
 * 之间保存状态。RADV 里只给 GFX12 硬件一支用的 second_iteration 与 parent_node、
 * 给硬件栈用的 break_flag 和统计用的 iteration_instance_count 没有对应字段。 */
struct panvk_ray_traversal_vars {
   /* 每接受一次命中，调用方把 tmax 更新为该命中的 t，后续求交按它剔除。 */
   nir_deref_instr *tmax;

   /* 进入底层结构时变化的物体空间光线。 */
   nir_deref_instr *origin;
   nir_deref_instr *dir;
   nir_deref_instr *inv_dir;

   /* 当前 TLAS/BLAS 的基址：BVH 起点地址右移 3 位。 */
   nir_deref_instr *bvh_base;

   /* stack 是当前栈指针；top_stack 是进入当前实例时记下的栈指针，不在实例里时是
    * -1；stack_low_watermark 是栈溢出过的最深位置，回到它之上就不能再弹栈，改按
    * 父链接回溯。 */
   nir_deref_instr *stack;
   nir_deref_instr *top_stack;
   nir_deref_instr *stack_low_watermark;

   nir_deref_instr *current_node;

   /* 上一轮访问的结点号：回溯时取它的父结点，再取它的下一个儿子。 */
   nir_deref_instr *previous_node;

   /* 进入实例时记下的两端：实例结点号与底层结构的根结点号。 */
   nir_deref_instr *instance_top_node;
   nir_deref_instr *instance_bottom_node;

   /* 当前实例的信息：实例结点的 GPU 地址（64 位）与 sbt_offset_and_flags 字段。 */
   nir_deref_instr *instance_addr;
   nir_deref_instr *sbt_offset_and_flags;
};

/* 栈的放法，照 radv_nir_lower_ray_queries.c 的 init_ray_query_vars（第 155～195
 * 行）：计算着色器、工作组大小已知且共享内存放得下时放共享内存，否则放私有内存。
 * 共享栈每条光线的项数在缺省（auto）时按光线查询的个数取 16 或 8，RK_VK_RT_STACK
 * 的后一项给出项数时一律取这个项数（定义见 panvk_rt_tuning.h）。 */
enum panvk_rt_stack_kind {
   PANVK_RT_STACK_PRIVATE,
   PANVK_RT_STACK_SHARED,
};

struct panvk_rt_stack {
   enum panvk_rt_stack_kind kind;
   /* 私有栈：元素是 32 位结点号的数组变量的 deref，由调用方建好；共享栈为 NULL。 */
   nir_deref_instr *storage;
   /* 共享栈：本查询的栈区在共享内存里的字节基址；私有栈不用。 */
   uint32_t base;
   /* 压栈一项栈指针的增量（字节）：共享栈是整个工作组一行的大小（工作组大小
    * 乘 4），私有栈是 1。 */
   uint32_t stride;
   /* 栈的项数：共享栈在缺省（auto）时按光线查询的个数取 16 或 8，RK_VK_RT_STACK
    * 的后一项给出项数时一律取这个项数（定义见 panvk_rt_tuning.h）；私有栈照 RADV
    * 的上限（76 项，radv_nir_lower_ray_queries.c 第 21 行）。 */
   uint32_t entries;
};

/* 遍历循环的参数，照 radv_ray_traversal_args（radv_nir_rt_common.h 第 127～155 行）。 */
struct panvk_ray_traversal_args {
   /* 顶层结构的根：BVH 起点地址右移 3 位（从加速结构头部的 bvh_offset 算出）。
    * 退出实例恢复 bvh_base 时用它。 */
   nir_def *root_bvh_base;
   /* 光线标志，SPIR-V 的 SpvRayFlags*Mask 位。 */
   nir_def *flags;
   /* 可见性掩码的 8 位原值（0～255），未左移。 */
   nir_def *cull_mask;
   /* 世界空间的光线起点、方向与 tmin。 */
   nir_def *origin;
   nir_def *tmin;
   nir_def *dir;

   struct panvk_ray_traversal_vars vars;
   struct panvk_rt_stack stack;

   /* 编译期已知的标志位：set_flags 视为已设、unset_flags 视为未设，不生成比较
    * （照 radv_test_flag，radv_nir_rt_common.c 第 769～780 行）。 */
   uint32_t set_flags;
   uint32_t unset_flags;

   /* 掩码恒为 0xff 时置真，不生成实例掩码的比较（照 args->ignore_cull_mask）。 */
   bool ignore_cull_mask;

   /* 三角形叶命中时是否执行不透明度微图（OMM）分类。只有创建时带
    * VK_PIPELINE_CREATE_2_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT 的光追管线置真
    * （allow_omm_known 也置真）；否则跳过每命中一次的 8 B reserved 读与整段
    * panvk_rt_omm_state IR。光线查询没有管线创建标志，调用方不置这两项，保留旧行为
    * 仍生成 OMM 分类（allow_omm_known 为假时视为允许）。 */
   bool allow_omm;
   bool allow_omm_known;

   panvk_rt_aabb_intersection_cb aabb_cb;
   panvk_rt_triangle_intersection_cb triangle_cb;

   /* 透传给回调的用户数据（照 args->data）。 */
   void *data;
};

/* 遍历循环，照 radv_build_ray_traversal 的 GFX10 软件一支（radv_nir_rt_common.c 第
 * 827～1128 行）。返回光线查询的 incomplete：三个结束条件是
 *   1. 栈空（栈指针小于一步，或父链接回溯回到根、父结点号为
 *      PAN_BVH_INVALID_NODE）：所有可达结点都访问过了，返回假；
 *   2. 回调要求结束（ACCEPT_FIRST_HIT_AND_END_SEARCH 与 Abort 的语义由调用方在
 *      回调里实现）：回调 nir_jump 跳出循环，返回真；
 *   3. 回调要求暂停交回着色器（光线查询遇到非不透明的候选）：与 2 相同的跳出
 *      方式，返回真，候选由调用方在 Proceed 之间保存。
 * 条件 2 与 3 对本函数没有区别，都是回调跳出循环，返回真的 incomplete 由调用方
 * 按自己的状态区分。 */
nir_def *
panvk_build_ray_traversal(nir_builder *b, const struct panvk_ray_traversal_args *args);

#endif /* PANVK_NIR_RT_H */
