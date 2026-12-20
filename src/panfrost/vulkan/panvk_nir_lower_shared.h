/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-SPV

#ifndef PANVK_NIR_LOWER_SHARED_H
#define PANVK_NIR_LOWER_SHARED_H

#include <stdbool.h>

struct glsl_type;
struct nir_shader;

/* 共享变量按向量或标量的基类型换算字节数与对齐，供 nir_lower_vars_to_explicit_types
 * 给共享内存排位置。 */
void panvk_shared_type_info(const struct glsl_type *type, unsigned *size,
                            unsigned *align);

/* 共享变量的降低：降成显式类型、降成 32 位偏移的显式 IO、删掉已无引用的共享变量。
 * 后一步是重入的前提：第二种布局函数都从当前的 shared_size 起排位置，变量留着会
 * 把 shared_size 再加一遍。 */
bool panvk_lower_shared_memory(struct nir_shader *nir);

#endif
