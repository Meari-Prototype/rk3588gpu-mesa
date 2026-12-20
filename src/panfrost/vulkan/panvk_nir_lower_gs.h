/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-GEOM

#pragma once

#include <stdbool.h>

#include "poly/nir/poly_nir.h"

/* rk3588gpu-win：poly 拆出来的四段与它们共用的信息。main 是调用者传进来的
 * 几何着色器本身；count 为 NULL 表示数量是静态的、不需要 count 段。其余两段
 * 由 poly 新建，调用者用完负责 ralloc_free。
 */
struct panvk_gs_nir {
   struct poly_gs_info info;

   struct nir_shader *main;
   struct nir_shader *count;
   struct nir_shader *rast;
   struct nir_shader *pre;

   /* poly 数出的计数布局（poly_gs_debug 的 count_layout_out）。多边形模式变体的
    * rast 按应用几何着色器的这一份读计数缓冲。 */
   struct poly_gs_count_layout count_layout;
};

/* 把几何着色器的顶点 I/O 降成 poly 要的形态：输入是 load_per_vertex_input，
 * 输出是 store_output。描述符与推常量的显式 I/O 由 panvk_lower_nir 在这之前
 * 降一次，四段共用。
 */
void panvk_nir_lower_gs_io(struct nir_shader *gs);

/* 在 nir_lower_gs_io 的基础上把几何着色器拆成四段，并改成编译前的形态：
 * 主 GS 与 count 改成计算阶段、挡越界线程、降 *_poly 内部指令；pre-GS 补工作组
 * 大小；rast 修输出、流输出写只在位置段执行。不碰描述符与 sysval 地址。
 *
 * rast 由 poly 新建了临时变量与循环，调用方在编译前要对它再运行一遍
 * pan_preprocess_nir（gallium 的 panfrost_gs_lower_nir 同样这样做）。
 */
bool panvk_nir_lower_gs(struct nir_shader *gs, struct panvk_gs_nir *out);

/* 同 panvk_nir_lower_gs，流输出写记录的开关由调用方给。panvk_nir_lower_gs 按
 * panvk_gs_xfb_trace_enabled 的取值调它；离线单测直接调它，核对打开开关时四段仍
 * 编得出来。 */
bool panvk_nir_lower_gs_traced(struct nir_shader *gs, struct panvk_gs_nir *out,
                               bool xfb_trace);

struct panvk_polygon_mode_app_gs_options;
struct panvk_polygon_mode_app_gs_refusal;

/* 拆段时的选项：两个诊断开关与多边形模式的换法。全为 false 与 NULL 时拆出的四段
 * 与没有这些选项时相同。 */
struct panvk_gs_lower_debug {
   /* 流输出的写记录（RK_GS_XFB_TRACE）。 */
   bool xfb_trace;

   /* 光栅化段把位置输出另写一份到记录缓冲（panvk_nir_trace_rast_positions）。
    * 只给多边形模式几何着色器用，见 panvk_polygon_mode_gs.h 的"位置记录"。 */
   bool rast_positions;

   /* 这是内部多边形模式几何着色器（panvk_nir_polygon_mode_gs 生成的）。它带流输出
    * 时，流输出按换法之前的三角形记账与写，原值槽只给流输出，与应用几何着色器的
    * 带流输出变体同一组 poly 选项。 */
   bool polygon_mode_gs;

   /* 不为 NULL 时，拆段之前把多边形模式的换法并进几何着色器
    * （panvk_nir_lower_gs_polygon_mode），编出应用几何着色器的多边形模式变体，
    * 并按换出的条带收紧每个输入图元的索引槽数
    * （panvk_polygon_mode_app_gs_strip_vertices）。换法并不进去时
    * panvk_nir_lower_gs_debug 返回 false。 */
   const struct panvk_polygon_mode_app_gs_options *polygon_mode;

   /* polygon_mode 不为 NULL 时必须给：写换法的结果（并不进去的原因、字段与取值；
    * 并进去时 reason 是 PANVK_PM_APP_GS_LOWER_OK）。panvk_nir_lower_gs_debug 返回
    * false 而这里是 OK 时，是 poly_nir_lower_gs 失败。 */
   struct panvk_polygon_mode_app_gs_refusal *polygon_mode_refusal;

   /* polygon_mode 不为 NULL 时必须给：应用几何着色器拆段时数出的计数布局
    * （panvk_gs_nir 的 count_layout）。变体的 count 与 pre-GS 两段取应用几何着色器
    * 的，带流输出时变体的 rast 按这份布局读计数缓冲。 */
   const struct poly_gs_count_layout *count_layout;

   /* rk3588gpu-win：重心坐标与按顶点读的输入（poly_gs_debug 的 barycentric、
    * per_vertex_slots、bary_slots）。三项都为缺省时拆出的四段与没有这些选项时
    * 逐字相同。两项里任一不为缺省时 bary_slots 必须给出：rast 段按它写重心坐标
    * 槽与副本槽，槽表与片元段的降低（panvk_nir_lower_fs_bary）是同一份。 */
   bool barycentric;
   uint64_t per_vertex_slots;
   const struct poly_bary_slots *bary_slots;
};

/* 同 panvk_nir_lower_gs，两个诊断开关都由调用方给。 */
bool panvk_nir_lower_gs_debug(struct nir_shader *gs, struct panvk_gs_nir *out,
                              const struct panvk_gs_lower_debug *debug);

/* 在光栅化段写位置输出之前，把同一个值写进记录缓冲里按顶点号定的槽（布局与
 * 地址的来源见 panvk_polygon_mode_gs.h 的"位置记录"）。顶点号不小于几何参数
 * 缓冲里的槽数时不写；槽数为 0 的绘制一个字都不写。
 *
 * 要排在降 *_poly 内部指令之前（它读几何参数缓冲的地址），也要排在
 * panvk_nir_guard_rast_writes 之前（记录写与其他内存写一样只在位置段执行）。
 * 没有找到位置输出时返回 false，着色器不变。 */
bool panvk_nir_trace_rast_positions(struct nir_shader *rast);

/* 环境变量 RK_GS_XFB_TRACE 是否打开（设了且不是 "0"）。进程内读一次，打开时写一行
 * 确认。打开后编出的 rast 段每次尝试写流输出都往
 * poly_geometry_params::xfb_trace 指的缓冲里留一条记录（布局见 poly_nir.h 的
 * POLY_XFB_TRACE_*），所以这时每个带流输出的几何着色器的绘制都要给这个字段一个
 * 可读的地址：不记录的绘制填只读汇点、记录条数填 0。 */
bool panvk_gs_xfb_trace_enabled(void);
