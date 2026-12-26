/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-GFX

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "poly/nir/poly_nir.h"

struct nir_shader;

/* rk3588gpu-win：分配重心坐标与按顶点读的 varying 槽，结果交给 poly_gs_debug 的
 * bary_slots（rast 段写槽）与本文件的降低函数（片元段读槽），两段因此用同一份。
 *
 * prev_outputs 与 fs_inputs 是前一阶段写的槽与片元段读的槽（varying 槽的位掩码）：
 * 新槽不能落在其中，否则会覆盖应用的值。从 VARYING_SLOT_VAR31 往下取。
 * per_vertex_slots 是片元段按顶点读的槽（panvk_nir_fs_per_vertex_slots 的结果），
 * 每个槽要两个副本槽；barycentric 为真时要两个重心坐标槽（透视、线性各一个）。
 *
 * 槽不够时返回假，*missing 写还缺几个槽；建管线的一侧按它写出原因并拒绝。
 * 两项都为缺省时不分配，返回真，表里全是 -1。
 */
bool panvk_bary_assign_slots(uint64_t prev_outputs, uint64_t fs_inputs,
                             uint64_t per_vertex_slots, bool barycentric,
                             struct poly_bary_slots *out, unsigned *missing);

/* rk3588gpu-win：片元着色器按顶点读的 varying 槽（位号即槽号），与是否读重心坐标。
 * 调用方按它填 per_vertex_slots、barycentric 两项并分配槽表。
 *
 * 按顶点读的槽在 nir_lower_io 之前只能由带 data.per_vertex 的输入变量认出来，
 * 之后由 nir_lower_io 生成的 load_input_vertex（非平直的输入）或
 * load_per_vertex_input（平直的输入）认出来；本函数两处都看，在下面调用次序的
 * 任一步之后调用都可以。 */
uint64_t panvk_nir_fs_per_vertex_slots(const struct nir_shader *fs);
bool panvk_nir_fs_reads_bary(const struct nir_shader *fs);

/* rk3588gpu-win：片元段的两步降低，调用次序固定如下（与驱动的 I/O 降低次序对应，
 * panvk_vX_shader_variants.c 的片元一支）：
 *
 *   1. panvk_nir_fs_per_vertex_slots / panvk_nir_fs_reads_bary：取两项输入。
 *   2. panvk_bary_assign_slots：分配槽表（主机侧）。
 *   3. panvk_bary_declare_inputs(fs, slots)：新建重心坐标槽与副本槽的输入变量
 *      （副本槽按平直声明）。应用的按顶点槽不动：保留它原有的插值方式，nir_lower_io
 *      才对非平直的 data.per_vertex 输入生成 load_input_vertex（平直的会生成
 *      load_per_vertex_input，而 nir_validate 只允许片元阶段的 strict 读是
 *      load_input_vertex）。必须排在 nir_assign_io_var_locations 之前：varying 的
 *      描述符序号由那条按变量份数、按槽号顺序编号。
 *   4. 驱动：nir_assign_io_var_locations(fs, nir_var_shader_in)；
 *      panvk_lower_nir_io(fs)（含 nir_lower_io）。
 *   5. panvk_nir_lower_fs_bary(fs, slots)：把两条（三条）intrinsic 换成 varying 读。
 *      必须排在 nir_lower_io 之后：按顶点读的 load_input_vertex /
 *      load_per_vertex_input 只有 nir_lower_io 才会由 data.per_vertex 的输入变量
 *      生成（src/compiler/nir/nir_lower_io.c），两种都处理（src[0] 都是顶点号）。
 *      换出来的读按平直（load_input），槽的读方式由本遍生成的读决定，与应用变量上
 *      声明的插值方式无关。重心坐标的 load_barycentric_coord_* 在这时仍在（没有别的
 *      遍降它们）。读的时候取各变量的 driver_location 当描述符序号，与 rast 段按槽号
 *      顺序编号的写对上。
 *
 * 调完片元着色器里不再有这两类 intrinsic。片元着色器不读这两类输入时第 5 步返回假。
 */
void panvk_bary_declare_inputs(nir_shader *fs, const struct poly_bary_slots *slots);

bool panvk_nir_lower_fs_bary(nir_shader *fs, const struct poly_bary_slots *slots);
