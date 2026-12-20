/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-GEOM

#ifndef PANVK_CMD_GS_INDIRECT_H
#define PANVK_CMD_GS_INDIRECT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "panfrost/compiler/pan_compiler.h"
#include "poly/geometry.h"

/* rk3588gpu-win：间接绘制与图元重启时由 GPU 填参数缓冲，setup 内核的入参。
 *
 * 间接绘制的顶点数、实例数与各缓冲大小只有 GPU 知道，所以两个参数缓冲与
 * 工作组数都由 libpan 的 panlib_gs_setup_indirect 在 GPU 上填。这里只拼内核
 * 的参数结构，便于主机单测按索引大小逐个核对。字段与次序与预编译头里的
 * struct panlib_gs_setup_indirect_args 相同；panvk_vX_cmd_gs.c 里有 static_assert
 * 核对两边的大小与偏移，单测不包含预生成目录。
 */
struct panvk_gs_setup_args {
   uint64_t index_buffer;
   uint64_t draw;
   uint64_t vp;
   uint64_t p;
   uint64_t heap;
   uint64_t vs_wg_count;
   uint64_t gs_wg_count;
   uint64_t vs_outputs;
   uint32_t index_size_B;
   uint32_t index_buffer_range_el;
   uint32_t prim;
   int32_t is_prefix_summing;
   uint32_t max_indices;
   uint32_t shape;
   uint32_t verts_per_patch;
};

/* 内核入参的字节数。预编译头里的结构是 PACKED，到最后一个字段为止共 92 字节；
 * 这里的结构按 uint64_t 对齐，sizeof 是 96，末尾 4 字节是填充。推常量按本大小
 * 拷，不拷填充。 */
#define PANVK_GS_SETUP_ARGS_SIZE 92

static_assert(offsetof(struct panvk_gs_setup_args, verts_per_patch) +
                    sizeof(uint32_t) ==
                 PANVK_GS_SETUP_ARGS_SIZE,
              "setup 内核的入参大小与 panlib_gs_setup_indirect_args 不同");
static_assert(offsetof(struct panvk_gs_setup_args, draw) == 8, "");
static_assert(offsetof(struct panvk_gs_setup_args, heap) == 32, "");
static_assert(offsetof(struct panvk_gs_setup_args, vs_outputs) == 56, "");
static_assert(offsetof(struct panvk_gs_setup_args, index_size_B) == 64, "");
static_assert(offsetof(struct panvk_gs_setup_args, is_prefix_summing) == 76, "");
static_assert(offsetof(struct panvk_gs_setup_args, shape) == 84, "");
static_assert(offsetof(struct panvk_gs_setup_args, verts_per_patch) == 88, "");

/* rast 的绘制参数在 poly_geometry_params 里的偏移。间接绘制与图元重启时
 * 命令流从这里装 IDVS 的 INDEX_COUNT 起的寄存器，与 gallium 的
 * csf_launch_gs_rast 相同。
 */
#define PANVK_GS_DRAW_PARAMS_OFFSET                                            \
   ((uint32_t)offsetof(struct poly_geometry_params, draw))

struct panvk_gs_indirect_setup {
   /* 应用绑定的索引缓冲基址；非索引绘制不用，填只读汇点。 */
   uint64_t index_buffer;

   /* 内核读的 5 字绘制命令：间接绘制是命令流拷进来的副本，图元重启时是
    * unroll 内核写的解档结果。 */
   uint64_t draw;

   uint64_t vp;
   uint64_t p;
   uint64_t heap;
   uint64_t vs_wg_count;
   uint64_t gs_wg_count;
   uint64_t vs_outputs;

   /* 0 表示非索引绘制，否则是 VkIndexType 的字节数。 */
   uint32_t index_size_B;

   /* 首个索引之后还能读的元素数。图元重启时是整块 heap 的元素数。 */
   uint32_t index_buffer_range_el;

   enum mesa_prim prim;
   bool is_prefix_summing;
   uint32_t max_indices;
   enum poly_gs_shape shape;

   /* prim 是 MESA_PRIM_PATCHES（未细分的补丁）时每个补丁的控制点数，内核按它
    * 算图元数；其余拓扑填 0，内核不读。 */
   uint32_t verts_per_patch;
};

/* 拼 setup 内核的入参。非索引绘制的索引地址填只读汇点，不填 0：开发板遇到过
 * 读地址 0 的页错误（rk3588gpu-win/docs/d3d-umd/gs-so/gs-compile/troubleshooting.md）。
 */
static inline void
panvk_gs_fill_setup_args(struct panvk_gs_setup_args *out,
                         const struct panvk_gs_indirect_setup *in)
{
   *out = (struct panvk_gs_setup_args){
      .index_buffer = in->index_size_B ? in->index_buffer
                                       : PAN_SHADER_OOB_ADDRESS,
      .draw = in->draw,
      .vp = in->vp,
      .p = in->p,
      .heap = in->heap,
      .vs_wg_count = in->vs_wg_count,
      .gs_wg_count = in->gs_wg_count,
      .vs_outputs = in->vs_outputs,
      .index_size_B = in->index_size_B,
      .index_buffer_range_el = in->index_size_B ? in->index_buffer_range_el : 0,
      .prim = (uint32_t)in->prim,
      .is_prefix_summing = in->is_prefix_summing ? 1 : 0,
      .max_indices = in->max_indices,
      .shape = (uint32_t)in->shape,
      .verts_per_patch =
         in->prim == MESA_PRIM_PATCHES ? in->verts_per_patch : 0,
   };
}

#endif /* PANVK_CMD_GS_INDIRECT_H */
