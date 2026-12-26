/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * "画面全被剪掉"时一笔绘制的处置（纯逻辑，驱动与主机单测共用一份）。补丁绘制绑着
 * 流输出目标而几何槽里没有含声明的对象时没有写入口，按 D3D11 功能规范 14.6 节忽略
 * 那些目标仍然画，不另作判断。
 *
 * 画面全被剪掉有两种来路，两项都在批次上：光栅化状态置了 rasterizer_discard，或这一
 * 批的视口与剪刀把整张帧缓冲剪空（panfrost_batch::scissor_culls_everything，
 * panfrost_emit_viewport 置它）。没有附件的帧缓冲不另作判断：前端交来非零宽高
 * （pan_fb_size.h），视口落在里面时仍然光栅化；前端没设视口（translate 与 scale
 * 全 0）时绘制范围为空，算剪空。
 *
 * 剪空时能不能把整笔跳过，看这一笔有没有要写出去的结果，先是流输出记录。D3D 的
 * RasterizedStream 与光栅化无关，只绑了流输出目标、没绑渲染目标的绘制仍然执行整条
 * 管线并写流输出，只是没有可画的像素（参照设备 WARP 上这一类绘制都出记录）。几何
 * 着色器模拟的那一路（pan_cmdstream_gs.c 的 panfrost_gs_single_draw）早就按这一条豁免，
 * 补丁绘制（pan_cmdstream_tess.c 的 panfrost_tess_single_draw）按同一个判据：
 *
 *   - 几何着色器声明了流输出（用到的缓冲槽位图非 0）；
 *   - 声明用到的槽里至少一个绑着目标。没绑目标的槽按已满的缓冲处理（D3D11 功能规范
 *     14.6 节），那一条流什么也不写（pan_gs.c 的 panfrost_gs_plan_upload）。
 *
 * 声明用到且绑着目标的槽不为空才算"这一笔要写流输出"。成立时计算段仍然派发，只有像素没有去处；几何链
 * 写流输出的那一次 IDVS 属于仍然派发的范围（流输出的写就在这一段里，
 * pan_csf.c 的 csf_launch_gs_rast），不因为剪空而不发。光栅化之前的各级写外部内存
 * 或管线统计查询正在计数时同样仍然派发（见 pan_tess_cull_decide）。都不成立时这一笔
 * 没有应用可见的结果，整笔不派发——本来该跳过的光栅化不能因此重新运行起来。
 *
 * 写成头文件里的纯函数、驱动与单测共用一份的理由同 pan_tess_plan.h：电脑上没有能
 * 执行细分与几何着色器链的被测设备，这一条判据在本机只能由单测核。本头只依赖
 * stdbool.h 与 stdint.h，主机单测直接包含，不需要创建屏幕。
 */
// 文档：D11-TESS、D11-TESS-TGSO

#ifndef PAN_TESS_CULL_H
#define PAN_TESS_CULL_H

#include <stdbool.h>
#include <stdint.h>

/* 剪空时的三种处置 */
enum pan_tess_cull_action {
   /* 画面没有被剪掉：各段仍然派发，与这一条判据无关 */
   PAN_TESS_CULL_RUN,

   /* 剪掉了，但这一笔要写流输出或有别的计算段结果（写外部内存、管线统计）：
    * 计算段仍然派发，流输出的写也仍然发生，只有光栅化的产物没有去处（没有附件，
    * 不产生像素） */
   PAN_TESS_CULL_RAST,

   /* 剪掉了，也没有任何要写出去的结果：计算段与光栅化段都不派发，整笔跳过 */
   PAN_TESS_CULL_DRAW,
};

/* 这一笔真写得出去的流输出缓冲槽位图：声明用到且绑着目标的槽。没绑目标的槽按已满
 * 的缓冲处理，不算写得出去。
 *
 * 两个入图都从驱动的状态上取：声明用到的槽位图取自未编译的几何着色器 CSO
 *（pan_gs.c 的 panfrost_gs_so_declared_slots，与几何链计划里的 so_used 同一口径），
 * 绑了目标的槽位图取自 ctx->streamout（同文件的 panfrost_gs_so_bound_slots）。
 * 两个数不依赖几何链的计划，算数一遍因此也拿得到。 */
static inline uint32_t
pan_tess_cull_written_so_slots(uint32_t declared_slots, uint32_t bound_slots)
{
   return declared_slots & bound_slots;
}

/* 剪空的处置：rasterizer_discard 与 scissor_culls_everything 两项之一成立才谈跳过，
 * 成立时按这一笔在光栅化之外有没有应用可见的结果分开处置。so_written_slots 取
 * pan_tess_cull_written_so_slots 的返回值（0 = 这一笔不写流输出）。stage_side_effects
 * 为真表示光栅化之前的某一级（顶点、外壳、域、几何着色器）写外部内存（UAV、存储
 * 缓冲、图像与原子），或管线统计查询正在计数（顶点、外壳、域、几何各级的调用数
 * 与图元数由计算段累加）：这两样由计算段产生，与有没有像素无关，剪空时同样不能
 * 整笔跳过。
 *
 * 结论与几何着色器那一路的判法等价（没有这些结果时剪空就整笔跳过，有时仍然派发），
 * 算数一遍也按这一条判：整笔跳过的只有什么都不写出去的绘制。 */
static inline enum pan_tess_cull_action
pan_tess_cull_decide(bool rasterizer_discard, bool scissor_culls_everything,
                     uint32_t so_written_slots, bool stage_side_effects)
{
   if (!rasterizer_discard && !scissor_culls_everything)
      return PAN_TESS_CULL_RUN;

   return so_written_slots || stage_side_effects ? PAN_TESS_CULL_RAST
                                                 : PAN_TESS_CULL_DRAW;
}

/* RK_GS_DEBUG 的位 3（值 8），排障用，缺省不设：剪空的批里写流输出的 IDVS 不把正反
 * 两面都剔除，面剔除按光栅化状态；像素着色器仍关、剪刀框仍取 pan_fb_scissor_box 的
 * 那一格。用于在开发板上区分"两面剔除时位置段是否仍然执行"。RK_GS_DEBUG 的其余位
 * 见 pan_gs.c。 */
#define PAN_TESS_CULL_DEBUG_KEEP_FACES (1u << 3)

/* 剪空的批里还派发的 IDVS 要不要把所有图元都剔除（pan_csf.c 的 csf_emit_draw_state）。
 *
 * 剪空时还会走到 IDVS 的只有结论为 PAN_TESS_CULL_RAST 的那一笔（写流输出或有别的
 * 计算段结果，其余绘制在派发前已整笔跳过）。流输出写在位置段里，位置段必须执行；而光栅化不应产生任何像素。
 * 剪刀框为了让位置段执行收成了一格（pan_fb_size.h 的 pan_fb_scissor_box），这一格里
 * 仍可能有覆盖，所以正反两面都剔除，并关掉像素着色器。硬件的面剔除不区分图元类型
 *（csf_emit_draw_state 里普通绘制为此只对多边形开剔除），两面都剔除时点与线也被剔除，
 * 正是这里要的结果。判正反面要用位置段算出的屏幕坐标，所以面剔除排在位置段之后，
 * 不妨碍流输出的写；若开发板上两面剔除时仍没有记录，设 RK_GS_DEBUG 位 3 排除这一项。
 *
 * 返回真表示两面都剔除。gs_debug 取 panfrost_screen::gs_debug。 */
static inline bool
pan_tess_cull_idvs_cull_all(bool rasterizer_discard,
                            bool scissor_culls_everything, unsigned gs_debug)
{
   if (!rasterizer_discard && !scissor_culls_everything)
      return false;

   return !(gs_debug & PAN_TESS_CULL_DEBUG_KEEP_FACES);
}

#endif /* PAN_TESS_CULL_H */
