/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 动态组数的预编译内核派发：把命令流上的组数补写进内核的推常量。
 *
 * 预编译内核（libpan 的 .cl）的推常量以 bifrost_precompiled_kernel_sysvals 开头，
 * 内核读 cl_num_groups 时读的是其中 num_workgroups 的三个字（clc/pan_compile.c 的
 * lower_sysvals 把 load_num_workgroups 换成推常量偏移 0 处的读）。动态组数的派发
 * （panlib_dynamic_csf）在录制时不知道组数，CPU 打包推常量时这三个字是
 * grid.count 的 0；JOB_SIZE_X、Y、Z 由调用方在命令流上写好，这里在 GPU 上把它们
 * 原样存进这三个字。
 *
 * 不补写时，按组数算步长的内核（libpan_copy.cl 的 panlib_copy_mem_indirect）步长
 * 为 0，大小不为 0 的命令永远搬不完，计算作业不结束，调度组挂起超时后被复位。
 *
 * 三个字一律补写，不看内核读不读：预编译内核的推常量都带这一段，写进去的就是
 * 静态派发时 CPU 会填的值。上游按编译器记下的读取掩码只补读到的分量
 * （pan_shader_info.cs.precomp_num_workgroups_mask）；本树的预编译产物是预生成的
 * （mesa/pregen），产物里的 pan_shader_info 没有这个掩码，因此一律补写，与 gallium
 * 的 pan_precomp.c 动态网格一支的做法相同。不能按 shader_uses_sysval 判断：预编译
 * 内核的 fau.used_sysvals 为空（create_shader_from_binary 不填），而且 PanVK 的
 * sysval 偏移与预编译内核的推常量布局不是一回事。
 *
 * 本头文件只依赖命令流构造器，单测直接调用（tests/panvk_copy_mem_indirect_test.c）。
 */
// 文档：VK-CMD-COMP

#ifndef PANVK_PRECOMP_NUM_WG_H
#define PANVK_PRECOMP_NUM_WG_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stddef.h>

#include "bifrost/bifrost_compile.h"
#include "genxml/cs_builder.h"

/* 推常量里组数 X、Y、Z 三个字的起点（字节）。 */
#define PANVK_PRECOMP_NUM_WG_OFFSET                                            \
   (BIFROST_PRECOMPILED_KERNEL_SYSVALS_OFFSET +                                \
    offsetof(struct bifrost_precompiled_kernel_sysvals, num_workgroups))

/* 一条 STORE_MULTIPLE 存三个字：推常量里的三个字与三个状态寄存器都必须相邻。 */
static_assert(offsetof(struct bifrost_precompiled_kernel_sysvals,
                       num_workgroups.y) ==
                 offsetof(struct bifrost_precompiled_kernel_sysvals,
                          num_workgroups.x) + 4,
              "num_workgroups.y must follow num_workgroups.x");
static_assert(offsetof(struct bifrost_precompiled_kernel_sysvals,
                       num_workgroups.z) ==
                 offsetof(struct bifrost_precompiled_kernel_sysvals,
                          num_workgroups.x) + 8,
              "num_workgroups.z must follow num_workgroups.y");
static_assert(MALI_COMPUTE_SR_JOB_SIZE_Y == MALI_COMPUTE_SR_JOB_SIZE_X + 1 &&
                 MALI_COMPUTE_SR_JOB_SIZE_Z == MALI_COMPUTE_SR_JOB_SIZE_X + 2,
              "JOB_SIZE_X/Y/Z must be consecutive registers");

/* 把 JOB_SIZE_X、Y、Z 存进 push_uniforms 处推常量的组数三个字，并等存储完成，之后
 * 发出的作业读到的就是这三个值。addr_reg 是一对 64 位暂存寄存器，调用后内容作废。 */
static inline void
panvk_precomp_emit_dyn_num_workgroups(struct cs_builder *b,
                                      uint64_t push_uniforms,
                                      struct cs_index addr_reg)
{
   assert(addr_reg.size == 2);

   cs_move64_to(b, addr_reg, push_uniforms);
   cs_store(b, cs_sr_reg_tuple(b, COMPUTE, JOB_SIZE_X, 3), addr_reg,
            BITFIELD_MASK(3), PANVK_PRECOMP_NUM_WG_OFFSET);
   cs_flush_stores(b);
}

#endif
