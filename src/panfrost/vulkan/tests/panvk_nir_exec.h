/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-CMAT

#ifndef PANVK_NIR_EXEC_H
#define PANVK_NIR_EXEC_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler/nir/nir.h"

/* 主机上逐条执行一份计算着色器 NIR 的解释器，供单测在电脑上运行驱动生成的光追管线
 * 着色器、核对结果。
 *
 * 输入是驱动预处理之后、送编译器之前的 NIR（preprocess_nir 之后）：此时暂存区已经按
 * 编译器的布局重排（Valhall 上每个字占 16 字节），scratch_size 就是编出的每线程 TLS
 * 里着色器自己声明的那一段。解释器按这个大小给每个调用一块暂存区，越界的读写记一次
 * 错误并仍然继续（读回 0、写丢弃），据此发现"访问落在声明范围之外"一类在硬件上会
 * 写坏邻近数据的问题。
 *
 * 支持的范围以光追管线着色器在这一步用到的为准：
 *   - 结构化控制流（if、loop，块末的 break、continue、return、halt）与 phi；
 *   - 全部 ALU 指令，按 nir_eval_const_opcode 求值（与常量折叠同一份实现）；
 *   - load_const、undef（取 0）；
 *   - 暂存区：load_scratch、store_scratch；
 *   - 共享内存：load_shared、store_shared（base 加偏移），大小取着色器的 shared_size；
 *   - 全局内存：load_global、load_global_constant、store_global，地址落在调用方给的
 *     几段内存里，落在外面记一次错误；
 *   - 推常量：load_push_constant（base 加偏移），以及 push_const 变量的 load_deref；
 *   - 描述符：vulkan_resource_index 与 load_vulkan_descriptor（加速结构给调用方登记
 *     的地址，存储缓冲给"集、绑定、下标"三元组），存储缓冲与全局地址上的
 *     load_deref、store_deref（按显式布局的结构偏移与数组步长算地址；cast 的父值是
 *     另一个解引用时按链求地址，全局地址落在每一段内存之外时记一次错误）；
 *   - 调用号：load_workgroup_id、load_base_workgroup_id、load_num_workgroups、
 *     load_local_invocation_id、load_local_invocation_index（按着色器的工作组大小
 *     由三维调用号算出）。
 *   - 循环：块末的 break、continue、return、halt，以及最外层循环的迭代计数
 *     （panvk_nir_exec::loop_trips，光追的调度循环趟数）。
 * 其余指令记一次错误并结束当前调用。
 *
 * 调用逐个执行，不模拟子组与屏障。共享内存在每个调用开始时整块填 scratch_fill、调用
 * 之间不保留，只适用于每个调用只读写自己那一份的用法：光追管线的共享遍历栈（基址是
 * 调用者号 × 4、步长是工作组大小 × 4，见 panvk_nir_rt_pipeline.c 的
 * panvk_rt_build_traversal）。读到别的调用写的位置时读回的是填充字节，结果随之出错。
 */

/* 一段全局内存：[base, base + size) 映射到主机的 data。 */
struct panvk_nir_exec_region {
   uint64_t base;
   uint64_t size;
   uint8_t *data;
   const char *name;
};

/* 一个描述符绑定。存储缓冲给主机内存 data 与大小；加速结构给 address（GPU 地址）。 */
struct panvk_nir_exec_binding {
   uint32_t set;
   uint32_t binding;
   uint8_t *data;
   uint64_t size;
   uint64_t address;
};

#define PANVK_NIR_EXEC_MAX_REGIONS  8
#define PANVK_NIR_EXEC_MAX_BINDINGS 8
#define PANVK_NIR_EXEC_PUSH_SIZE    512

struct panvk_nir_exec {
   /* 输入 */
   nir_shader *shader;
   struct panvk_nir_exec_region regions[PANVK_NIR_EXEC_MAX_REGIONS];
   unsigned region_count;
   struct panvk_nir_exec_binding bindings[PANVK_NIR_EXEC_MAX_BINDINGS];
   unsigned binding_count;
   /* 推常量区：load_push_constant 按 base + 偏移读，push_const 变量从 0 起读 */
   uint8_t push[PANVK_NIR_EXEC_PUSH_SIZE];
   uint32_t num_workgroups[3];
   uint32_t base_workgroup_id[3];
   /* 每个调用最多执行的指令条数，超过时按错误结束（防止生成的循环不终止） */
   uint64_t max_steps;
   /* 只统计落在 [0, stack_hi) 里的暂存区访问的高水位（光追的循环调度路径把栈放在
    * 暂存区开头、自己的静态变量排在它之后，见 panvk_rt_stack.h 的文件头）。0 表示
    * 不统计，只看整块暂存区的 scratch_high。 */
   uint32_t stack_hi;
   /* 每个调用开始时暂存区填的字节：没写过就读的值据此显出来 */
   uint8_t scratch_fill;

   /* 输出（累计） */
   uint32_t errors;
   uint32_t scratch_oob;
   /* 共享内存越界的读写次数（同样记进 errors） */
   uint32_t shared_oob;
   char first_error[256];
   /* 暂存区里被访问过的最大字节偏移加一 */
   uint32_t scratch_high;
   /* [0, stack_hi) 里被访问过的最大字节偏移加一，即光追栈的高水位。整块窗口一次都
    * 没被访问过时为 0。 */
   uint32_t stack_high;
   uint64_t steps;
   uint64_t scratch_loads;
   uint64_t scratch_stores;
   /* 最外层循环（不在别的循环里的循环）的迭代次数，累计与单次调用的最大值。
    *
    * 光追的循环调度路径整份着色器只有一个最外层循环（调度循环），遍历自身的循环嵌在
    * 它里面、不按最外层计，因此这两项就是"调度循环跑了几趟"：一次 trace_ray 的下降与
    * 展开合起来占几趟、整条光线共几趟，都直接读这两个数，不再靠模型推算。 */
   uint64_t loop_trips;
   uint32_t max_loop_trips;

   /* 内部状态 */
   void *priv;
};

/* 准备执行：分配 SSA 值表与暂存区。shader 必须只有入口一个函数。 */
bool
panvk_nir_exec_init(struct panvk_nir_exec *exec);

/* 执行一个调用。返回假表示这个调用里出了错误（错误计数已加，第一条写在
 * first_error）。 */
bool
panvk_nir_exec_invocation(struct panvk_nir_exec *exec,
                          const uint32_t workgroup_id[3],
                          const uint32_t local_id[3]);

void
panvk_nir_exec_finish(struct panvk_nir_exec *exec);

#endif /* PANVK_NIR_EXEC_H */
