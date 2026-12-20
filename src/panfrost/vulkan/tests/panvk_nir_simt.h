/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 主机单测用的 NIR 子组执行器：在主机上按 NIR 的语义逐条执行一个计算着色器，
 * 一个工作组恰好是一个子组，lanes 个线程同步前进。
 *
 * 用途：协作矩阵的 v10 模拟由洗牌、半字拆包与乘加拼成。NIR 结构计数与离线编译
 * 只能看出指令条数与能否编出机器码，看不出取错了哪个线程或哪个半字；按开发板的
 * 输入执行降低后的 NIR，再与主机的朴素矩阵乘加逐元素比较，才能在电脑上判对错。
 *
 * 与 panvk_nir_exec.c 的分工：那个解释器逐个调用独立执行（支持控制流、暂存区与
 * 描述符），不模拟子组，shuffle 没有定义；本执行器让一个子组的线程逐条指令同步
 * 前进，洗牌读到的是被读线程在同一位置算好的值。
 *
 * 范围（超出范围立即失败，错误串写明指令名与原因）：
 *   - 只执行直线代码：入口函数体只有一个基本块，没有 if 与循环；
 *   - ALU 指令按 nir_eval_const_opcode 求值，与常量折叠同一份语义（例如 ishl、
 *     ushr 只取移位量的低位）；
 *   - 内部指令只认 load_subgroup_invocation、load_local_invocation_index、
 *     load_subgroup_size、shuffle、load_global、load_global_constant 与
 *     store_global；
 *   - 读写按 64 位全局地址落在调用方给的主机缓冲里，落不进任何一个缓冲即失败。
 */
// 文档：VK-CMD-CMAT

#ifndef PANVK_NIR_SIMT_H
#define PANVK_NIR_SIMT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler/nir/nir.h"

/* 着色器经 64 位全局地址访问的一块主机内存。 */
struct panvk_simt_buffer {
   uint64_t addr; /* 着色器看到的基址 */
   uint8_t *data;
   size_t size;
};

/* 以 lanes 个线程执行 nir 的入口函数一次。成功返回 true；失败返回 false，
 * 原因写进 err（英文，写明指令、线程与取值）。 */
bool panvk_simt_run(nir_shader *nir, unsigned lanes,
                    struct panvk_simt_buffer *bufs, unsigned buf_count,
                    char *err, size_t err_size);

#endif
