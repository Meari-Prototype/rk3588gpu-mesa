/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * RGA3 写表库的内部接口：窗口的寄存器换算与一层请求的核对、色彩转换的判定、
 * 叠加段的寄存器与 alpha 的核对、写出段的寄存器与输出矩形的核对。
 *
 * 这里的函数由库的各源文件与主机单测使用，不是对外接口；对外接口见 rga3.h。
 * 单独一份头是因为 rga3.h 只放调用方用得到的东西，而这些函数要在多个源文件与
 * 单测之间共用一份声明。约束与 rga3.h 相同：纯函数，不分配内存，不写日志。
 */
#pragma once

#include "rga3.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 一个窗口的 12 个寄存器值的个数与顺序：下标 0 是读控制，之后按偏移升序
 * （基址、行距、块偏移、四个尺寸、缩放系数、色度行距）。窗口 1 的同名寄存器
 * 比窗口 0 大 0x40，换算相同。 */
#define RGA3_WIN_REG_COUNT 12u

/* 朝向：顺时针 90 度步数 0～3 与旋转之后在输出方向的两个翻转，换成硬件的
 * 旋转、水平镜像、垂直镜像三个位。三个出参都可省。 */
void rga3_orient_bits (uint32_t rotation, uint32_t hflip, uint32_t vflip,
                       uint32_t *rot, uint32_t *xmirror, uint32_t *ymirror);

/* 一个轴的缩放：源长与目标长换成 16 位系数与直通、放大两个模式位。两个出参
 * 都可省。长度按旋转之后的源方向给，0 视为无效并不出系数。 */
uint32_t rga3_scale_axis (uint32_t src_len, uint32_t dst_len,
                          uint32_t *bypass, uint32_t *up);

/* 倍数界：缩小与放大都不超过 8 倍时回 1，否则回 0。 */
uint32_t rga3_scale_ratio_ok (uint32_t src_len, uint32_t dst_len);

/* 写一个窗口的 12 个寄存器值，顺序见 RGA3_WIN_REG_COUNT。色彩转换的三项由
 * 色彩转换的判定给出，没有色彩转换时 csc_mode 传 0。格式不在表内时全部写 0。 */
void rga3_window_regs (const struct rga3_layer *layer, uint32_t y2r, uint32_t r2y,
                       uint32_t csc_mode, uint32_t *values);

/* 一层请求的核对：表面、裁剪框、朝向、目标矩形与倍数，第一个不符即返回。
 * index 是层的下标，取 0 或 1。色彩转换与第 0 层的 alpha 不在本函数内。 */
uint32_t rga3_layer_check (const struct rga3_job *job, uint32_t index,
                           struct rga3_reject *why);

/* 一个窗口的色彩转换：窗口的格式与色彩空间、输出的格式与色彩空间，换成 Y2R、
 * R2Y 两个使能位与模式字段。通过回 RGA3_OK；不通过回原因码（格式不在表内时
 * RGA3_REJ_FORMAT、RGA3_REJ_RGB_RANGE、RGA3_REJ_CSC_MODE、
 * RGA3_REJ_CSC_SAME_DOMAIN），三个出参全为 0。出参都可省。 */
uint32_t rga3_csc_bits (uint32_t win_format, uint32_t win_cs,
                        uint32_t out_format, uint32_t out_cs,
                        uint32_t *y2r, uint32_t *r2y, uint32_t *mode);

/* 一层请求的色彩转换核对：原因码的字段名取 layer0.cs、layer1.cs，取值取这一层
 * 的色彩空间。 */
uint32_t rga3_layer_csc_check (const struct rga3_job *job, uint32_t index,
                               struct rga3_reject *why);

/* 叠加段的 8 个寄存器值的个数与顺序：下标 0 是叠加控制，之后按偏移升序（叠加
 * 偏移、色键下限与上限、顶层与底层控制、顶层与底层 alpha）。 */
#define RGA3_OVLP_REG_COUNT 8u

/* 写叠加段的 8 个寄存器值，顺序见 RGA3_OVLP_REG_COUNT。单层时按 out_alpha 的
 * 取法分两种，两层时按源覆盖混合。格式不在表内时全部写 0。 */
void rga3_ovlp_regs (const struct rga3_job *job, uint32_t *values);

/* out_alpha 的核对：取值须是枚举里的两个；取输入的逐像素 alpha 时要求单层、
 * 第 0 层的输入与输出格式都带 alpha。 */
uint32_t rga3_out_alpha_check (const struct rga3_job *job,
                               struct rga3_reject *why);

/* 一层 alpha 的核对：第 0 层的逐像素 alpha 须为 0、全局 alpha 须为 255；
 * 第 1 层的全局 alpha 须在 0～255（8 位字段）。 */
uint32_t rga3_layer_alpha_check (const struct rga3_job *job, uint32_t index,
                                 struct rga3_reject *why);

/* 写出段的 7 个寄存器值的个数与顺序：下标 0 是写出控制，之后按偏移升序（FBCE
 * 控制、行距、平面行距、亮度与色度的基址、V 平面基址）。 */
#define RGA3_WR_REG_COUNT 7u

/* 写写出段的 7 个寄存器值，顺序见 RGA3_WR_REG_COUNT。输出格式不在表内或写侧
 * 不收时全部写 0。基址按输出矩形的起点平移。 */
void rga3_wr_regs (const struct rga3_job *job, uint32_t *values);

/* 输出矩形的核对：越界与空矩形（rect，out.rect）、尺寸（size，out.rect）、输出
 * 为 4:2:0 时的奇偶（parity，out.rect）、起点按每像素字节数折算的字节偏移 16
 * 对齐（align，out.rect.x）。输出格式不在表内或写侧不收时回 format。 */
uint32_t rga3_out_rect_check (const struct rga3_job *job,
                              struct rga3_reject *why);

#ifdef __cplusplus
}
#endif
