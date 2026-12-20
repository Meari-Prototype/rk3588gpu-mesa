/*
 * Copyright © 2026 Google LLC.
 * Copyright © 2025 Red Hat, Inc.
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-CMAT

#ifndef PANVK_NIR_H
#define PANVK_NIR_H

#include "nir.h"

/* 协作矩阵：先把通用的 4×4 分块做掉（矩阵类型换成每线程一个向量），再把 cmat_*
 * 内部指令换成对向量的读写与乘加。subgroup_size 决定每线程持几个元素。 */
bool panvk_nir_lower_cooperative_matrix(nir_shader *nir,
                                        unsigned subgroup_size);

/* v11 以前没有 MMUL 指令。本降低把上游降低之后留下的每条 cmat_muladd_pan 换成
 * 子组洗牌取操作数加标量乘加；v11 起不运行，保留 MMUL。arch 与 subgroup_size 由
 * 调用方给出，主机单测据此用同一份代码分别运行 v10 与 v11。 */
bool panvk_nir_lower_cmat_emul(nir_shader *nir, unsigned arch,
                               unsigned subgroup_size);

#endif
