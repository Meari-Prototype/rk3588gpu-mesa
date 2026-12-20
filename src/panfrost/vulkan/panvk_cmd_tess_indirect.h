/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-TESS

#ifndef PANVK_CMD_TESS_INDIRECT_H
#define PANVK_CMD_TESS_INDIRECT_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "panfrost/compiler/pan_compiler.h"
#include "panvk_cmd_tess.h"

struct panvk_cmd_buffer;
struct panvk_draw_info;
struct panvk_shader;
struct poly_gs_info;

/* 间接细分绘制：数量在 GPU 上，各段网格、外壳输出缓冲、坐标分配表、计数与
 * 软件顶点输出缓冲都由 panlib_tess_setup_indirect 从 poly heap 分。驱动这一侧
 * 只准备常数部分，并把三段的工作组数放在同一段命令缓冲内存里：每个
 * VkDispatchIndirectCommand 三个字，依次为 VS、TCS、细分器。
 */
#define PANVK_TESS_WG_COUNT_STRIDE (3 * sizeof(uint32_t))
#define PANVK_TESS_WG_COUNT_COUNT 3

/* 软件顶点着色器自己的网格。setup 内核按 64 宽工作组算 VS 的工作组数，而软件
 * VS 不挡越界线程：按那一份派发会让最后一个工作组多出最多 63 个线程，写出顶点
 * 输出缓冲。这里另备一份三个字，绘制时从命令副本装线程数（数量、实例数、1），
 * 按工作组 1×1×1 派发。 */
#define PANVK_TESS_VS_GRID_INDEX PANVK_TESS_WG_COUNT_COUNT

struct panvk_tess_indirect_addrs {
   /* 参数缓冲与输出绘制参数。tcs_buffer、coord_allocs、counts 由 setup 内核
    * 填进 poly_tess_params，这里不保存。 */
   struct panvk_tess_draw_addrs tess;

   /* 软件顶点着色器、外壳、细分器与域着色器共用的 poly_vertex_params。 */
   uint64_t vertex_params;

   /* 三段的工作组数，由 setup 内核写；紧跟其后一份软件顶点着色器自己的网格，
    * 由命令流从命令副本装。 */
   uint64_t wg_counts;
   uint64_t vs_grid;

   /* 本次绘制的命令副本，setup 内核读它的前三个字。 */
   uint64_t draw_cmd;

   /* 应用绑定的索引缓冲：0 表示这次绘制不带索引。首个索引由命令给出，CPU
    * 不知道，所以范围按整块绑定缓冲算，由内核按命令里的首个索引再缩。 */
   uint32_t index_size_B;
   uint32_t index_buffer_range_el;
};

/* setup 内核的入参，字段与次序同预编译头里的
 * struct panlib_tess_setup_indirect_args；cmd_gs.c 里有 static_assert 核对两边
 * 的大小与偏移，主机单测不包含预生成目录。
 */
struct panvk_tess_setup_args {
   uint64_t index_buffer;
   uint64_t draw;
   uint64_t p;
   uint64_t vp;
   uint64_t vs_wg_count;
   uint64_t tcs_wg_count;
   uint64_t tess_wg_count;
   uint64_t vs_outputs;
   uint32_t index_size_B;
   uint32_t index_buffer_range_el;
   uint64_t tcs_statistic;
};

#define PANVK_TESS_SETUP_ARGS_SIZE 80

static_assert(sizeof(struct panvk_tess_setup_args) == PANVK_TESS_SETUP_ARGS_SIZE,
              "setup 内核的入参大小与 panlib_tess_setup_indirect_args 不同");
static_assert(offsetof(struct panvk_tess_setup_args, draw) == 8, "");
static_assert(offsetof(struct panvk_tess_setup_args, p) == 16, "");
static_assert(offsetof(struct panvk_tess_setup_args, vp) == 24, "");
static_assert(offsetof(struct panvk_tess_setup_args, vs_wg_count) == 32, "");
static_assert(offsetof(struct panvk_tess_setup_args, tcs_wg_count) == 40, "");
static_assert(offsetof(struct panvk_tess_setup_args, tess_wg_count) == 48, "");
static_assert(offsetof(struct panvk_tess_setup_args, vs_outputs) == 56, "");
static_assert(offsetof(struct panvk_tess_setup_args, index_size_B) == 64, "");
static_assert(offsetof(struct panvk_tess_setup_args,
                       index_buffer_range_el) == 68, "");
static_assert(offsetof(struct panvk_tess_setup_args, tcs_statistic) == 72, "");

struct panvk_tess_indirect_setup {
   uint64_t index_buffer;
   uint64_t draw;
   uint64_t p;
   uint64_t vp;
   uint64_t vs_wg_count;
   uint64_t tcs_wg_count;
   uint64_t tess_wg_count;
   uint64_t vs_outputs;
   uint32_t index_size_B;
   uint32_t index_buffer_range_el;
   uint64_t tcs_statistic;
};

/* 拼 setup 内核的入参。不带索引的绘制把索引地址填只读汇点，不填 0：开发板的
 * 页错误记录了读出地址 0 的情形（见 rk3588gpu-win/docs/d3d-umd/gs-so/gs-compile/
 * troubleshooting.md）。tcs_statistic 为 0 表示本次不累加外壳补丁统计。
 */
static inline void
panvk_tess_fill_setup_args(struct panvk_tess_setup_args *out,
                           const struct panvk_tess_indirect_setup *in)
{
   *out = (struct panvk_tess_setup_args){
      .index_buffer =
         in->index_size_B ? in->index_buffer : PAN_SHADER_OOB_ADDRESS,
      .draw = in->draw,
      .p = in->p,
      .vp = in->vp,
      .vs_wg_count = in->vs_wg_count,
      .tcs_wg_count = in->tcs_wg_count,
      .tess_wg_count = in->tess_wg_count,
      .vs_outputs = in->vs_outputs,
      .index_size_B = in->index_size_B,
      .index_buffer_range_el =
         in->index_size_B ? in->index_buffer_range_el : 0,
      .tcs_statistic = in->tcs_statistic,
   };
}

/* 间接细分的常数部分：填 poly_tess_params 的静态字段、poly_vertex_params 的
 * 取数信息、输出绘制参数与三段的工作组数。外壳输出缓冲与各段缓冲由 setup 内核
 * 在绘制时分；CPU 只知道它们的尺寸上界，所以这里不按顶点数分配任何东西。
 *
 * tcs 可以为 NULL，但输出补丁顶点数为 0 时丢弃这次绘制并写原因；tes 必须非空。
 * 返回 false 表示这次绘制不发派发链与 rast。
 */
bool panvk_per_arch(cmd_tess_upload_indirect_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *tcs, const struct panvk_shader *tes,
   const struct panvk_shader *sw_vs, struct panvk_tess_indirect_addrs *out);

/* 间接细分的派发链：setup 内核从 heap 分块并写三段的工作组数，随后按 hk 的
 * 次序发软件顶点着色器、外壳着色器、细分器 COUNT、前缀和、细分器
 * WITH_COUNTS。之后没有几何着色器时 rast 由绘制入口在计算之后发，按细分器写的
 * 输出绘制参数间接画；绑了几何着色器时由 cmd_tess_gs_launch_chain_indirect 接
 * 几何链。
 *
 * 每调用一次就是一次间接绘制：调用前命令流已把这一笔的五个字拷进
 * addrs->draw_cmd。返回 false 表示 heap 无法创建、或内部程序发不出去，调用方
 * 丢弃这次绘制（原因已限次写日志）。
 */
bool panvk_per_arch(cmd_tess_launch_chain_indirect)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *tcs,
   const struct panvk_shader *tes, const struct panvk_shader *sw_vs,
   const struct panvk_draw_info *draw,
   const struct panvk_tess_indirect_addrs *addrs);

struct panvk_gs_draw_addrs;

/* 间接细分接几何链的参数准备。细分侧的参数缓冲、共用的顶点参数缓冲、输出绘制
 * 参数与命令副本已由调用方的 cmd_tess_upload_indirect_params 备好（地址在绘制
 * 循环里复用），这里补几何链的两个参数缓冲、两个工作组数与计数槽。返回 false
 * 表示分配失败，调用方丢弃这次绘制。
 */
bool panvk_per_arch(cmd_tess_gs_prepare_indirect_params)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_draw_info *draw,
   const struct panvk_shader *sw_vs, const struct poly_gs_info *gsi,
   enum mesa_prim input_prim,
   const struct panvk_tess_indirect_addrs *tess_indirect,
   struct panvk_gs_draw_addrs *out);

/* 间接细分之后的几何链：细分派发链已由调用方发完，输出绘制参数（五个字）写在
 * addrs->tess.out_draws。几何链的 setup 内核按间接路径从它取数量，索引缓冲取
 * heap 里的 u32 索引，第一段是域着色器的软件变体；次序与直接绘制的细分接几何链
 * 相同（照 Asahi 的 hk_draw：细分链的输出是一笔间接带索引绘制，几何链的 setup
 * 从它取数量）。addrs 由 cmd_tess_gs_prepare_indirect_params 备好（细分的那份
 * 地址在 addrs->tess）。
 *
 * 返回 false 表示动态形状的主 GS 编不出二进制（内部程序缺失，已限次写日志），
 * 调用方丢弃这次绘制。
 */
bool panvk_per_arch(cmd_tess_gs_launch_chain_indirect)(
   struct panvk_cmd_buffer *cmdbuf, const struct panvk_shader *gs,
   const struct panvk_draw_info *draw, const struct panvk_gs_draw_addrs *addrs);

#endif /* PANVK_CMD_TESS_INDIRECT_H */
