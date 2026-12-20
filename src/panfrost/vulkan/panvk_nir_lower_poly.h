/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-RAST-FILL

#pragma once

#include <stdbool.h>

#include "panvk_io16.h"

struct nir_builder;
struct nir_def;
struct nir_shader;

/* 几何各段计算的工作组大小。与 hk 的 64 一致；软件顶点着色器不用这个值
 * （它按 1×1×1 派发，见 panvk_nir_lower_vs_sw）。
 */
#define PANVK_POLY_WG_SIZE 64

/* src/poly 留下的内部指令的通用降低：poly_nir_lower_sysvals、只读汇点取常数、
 * ro_to_rw_poly 原样返回。poly 用的两个参数缓冲地址、统计地址、provoking_last、
 * rasterization_stream 不在这里降，由 panvk_lower_sysvals 取 Vulkan 的动态状态。
 */
void panvk_nir_lower_poly_intrinsics(struct nir_shader *s);

/* 把整段程序包进 if (x < grid[0] && y < grid[1])。vertex 为真时用线程号与实例号
 * 对软件 VS 的 poly_vertex_params::grid，否则用全局线程号对 poly_geometry_params::grid。
 */
void panvk_nir_guard_poly_threads(struct nir_shader *s, bool vertex);

/* 把 poly 建的计算程序改成计算阶段：阶段、workgroup_size、去掉 GS 的 I/O 信息。 */
void panvk_nir_lower_poly_to_compute(struct nir_shader *s, unsigned wg_size);

/* 补齐 rast 程序 store_output 的 base、分量类型与槽数。io16 是几何着色器原来写
 * 16 位的槽（panvk_nir_collect_io16_outputs 在放宽之前收），这些槽收窄回 16 位。 */
void panvk_nir_fixup_rast_outputs(struct nir_shader *s,
                                  struct panvk_io16_slots io16);

/* 收集写 16 位值的 store_output 所在的槽。在 I/O 降低之后、panvk_nir_widen_io16
 * 之前调用。 */
struct panvk_io16_slots panvk_nir_collect_io16_outputs(struct nir_shader *s);

/* 把 route 指明经过 poly 内存的 16 位读写放宽到 32 位：写之前按位零扩展，读按 32 位
 * 读、再取低 16 位（理由见 panvk_io16.h）。在 I/O 降低之后、交给 poly 之前调用。
 * 返回是否改了程序。 */
bool panvk_nir_widen_io16(struct nir_shader *s, struct panvk_io16_route route);

/* 管线统计第 query 个计数器的地址。base 是结果缓冲基址，flags 是启用的计数器位
 * （VkQueryPipelineStatisticFlags），query 是 src/poly 的 PIPE_STAT_QUERY_* 下标。
 * 地址 = base + 8 × 比 query 低的启用位数；query 没启用时返回只读汇点。
 * api_gs 非空时作为几何调用与几何图元两项的额外条件：它为 0 时这两项也返回只读
 * 汇点（内部直通几何着色器不算应用 GS）。驱动（panvk_lower_sysvals）与离线单测
 * 共用这一段的算式。
 */
struct nir_def *panvk_nir_stat_query_address(struct nir_builder *b,
                                             struct nir_def *base,
                                             struct nir_def *flags,
                                             unsigned query,
                                             struct nir_def *api_gs);

/* src/poly 的计数器下标。Vulkan 的位序与之一致；单测用 pipe 的枚举核对。 */
#define PANVK_STAT_QUERY_GS_INVOCATIONS 3
#define PANVK_STAT_QUERY_GS_PRIMITIVES  4
#define PANVK_STAT_QUERY_PS_INVOCATIONS 7

/* 片元调用计数：在片元着色器开头加"不是辅助调用、统计地址不是汇点时，原子加
 * popcount(sample_mask_in)"。只在应用打开 pipelineStatisticsQuery 时调用。
 */
void panvk_nir_lower_fs_stats(struct nir_shader *s);

/* 把 rast 里不写 shader output 的内存写包进位置段的判断，避免 IDVS 两段各执行一遍。
 * 包括流输出的 store_global、几何着色器自己的存储与图像写，以及结果没用到的原子。
 * 结果被用到的写不包：条件外拿到的是未定义值。两段都执行只发生在 bifrost 管不到时。
 * bifrost_nir_lower_vs_atomics 只处理 global_atomic：结果写进某一个段的 shader output
 * 时它限到那一段，没写进任何 output 时默认限到位置段，同时写进 varying 与
 * position/attrib 两段 output 时才放弃降低。图像原子、SSBO 原子与计数器原子不在它
 * 管的范围，两段都会各执行一遍。
 */
void panvk_nir_guard_rast_writes(struct nir_shader *s);

/* 软件顶点着色器分两步降，阶段都仍是 MESA_SHADER_VERTEX，由 RUN_COMPUTE 派发，
 * 编译时 no_idvs 为真。
 *
 * 第一步 panvk_nir_lower_vs_sw_outputs：输出改写进顶点输出缓冲。必须在
 * pan_postprocess_nir 之前：后处理对 VERTEX 阶段做视口变换，会把 gl_Position 改成
 * 窗口坐标，几何段读到的就不是裁剪坐标（开发板上画不出、流输出写进
 * 窗口坐标）。gallium 的 panfrost_gs_vs_sw_nir 也是先改输出再后处理。
 *
 * 第二步 panvk_nir_lower_vs_sw：顶点号从索引缓冲取，实例号取线程 y 加这一次派发
 * 的实例基数，行号取线程 x，挡越界线程。调用前 load_input 已降成
 * load_attribute_pan（驱动在编译路径里先降）。
 *
 * 实例基数是图形 sysval 里的一个 32 位字，按 sysval_base 与 instance_base_offset
 * 用 load_push_constant 取；instance_base_offset 为负时不加基数（没有分次派发的
 * 架构）。软件变体不读工作组号：它按 VERTEX 阶段编，工作组号的寄存器在这个阶段
 * 不是工作组号。
 */
void panvk_nir_lower_vs_sw_outputs(struct nir_shader *vs);
void panvk_nir_lower_vs_sw(struct nir_shader *vs, unsigned sysval_base,
                           int instance_base_offset);

/* 软件顶点着色器的逐实例属性：每条 load_attribute_pan 的顶点号操作数换成
 * "这个属性取自按实例前进的绑定 ? 实例号操作数 : 原顶点号"。掩码是图形 sysval 里的
 * 一个 32 位字（第 i 位对应第 i 个属性），按 sysval_base 与 mask_offset 用
 * load_push_constant 取，与驱动其余 sysval 同一种取法。软件顶点着色器那一份驱动集
 * 把逐实例属性写成按顶点号取（panvk_cmd_gs_params.h 的 panvk_instance_attrib_get），
 * 两边合起来按实例号取元素。在 panvk_nir_lower_vs_sw 之后调用。返回是否改了程序。
 */
bool panvk_nir_lower_vs_sw_instance_attribs(struct nir_shader *vs,
                                            unsigned sysval_base,
                                            unsigned mask_offset);

/* 片元着色器里应用读的 noperspective 输入，补上"乘片元坐标的 w"。
 *
 * Mali 只有平面与透视校正两种插值。noperspective 输入由顶点端把值乘裁剪坐标的
 * w、片元端再乘片元坐标的 w（即 1/w 的透视校正插值）还原成线性插值
 * （pan_nir_lower_noperspective.c）。后端的片元一半只在入口块里找这类读取，找到
 * 才处理，找不到整段不改；顶点端照乘，插出来的值差一个 w 的比例。驱动在片元着色器
 * 开头插的判断（视口裁剪框、裁剪与剔除距离）带分支，应用的读取都落在后面的块里：
 * CTS dEQP-VK.draw.*.linear_interpolation（interpolateAtOffset 与
 * interpolateAtSample 读 noperspective 输入）最大差约 0.47（开发板实测）。
 *
 * 入口块里没有、别的块里有这类读取时，这里照后端的写法逐个乘；入口块里有时整段
 * 交给后端，两边不会都乘。只改应用的槽（VARYING_SLOT_VAR0 起）：顶点端也只给
 * 这些槽乘 w，驱动的剔除插值量两端都不乘。返回是否改了程序。 */
bool panvk_nir_lower_fs_noperspective(struct nir_shader *fs);

/* 编译前的后处理：软件变体先走第一步；片元着色器补 noperspective 读取的"乘 w"
 * （panvk_nir_lower_fs_noperspective）；最后 pan_postprocess_nir。驱动的
 * panvk_compile_nir 与离线单测都调这一个函数，次序只写在这里。 */
void panvk_nir_postprocess(struct nir_shader *s, unsigned gpu_id, bool sw_vs);
