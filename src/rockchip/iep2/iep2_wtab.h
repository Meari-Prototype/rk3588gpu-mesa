/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * IEP2 去隔行的写表库：把一个 I5O2 作业换成一张 RKG_VID_SUB_ENC_PRIV 的寄存器
 * 写表（单元 8、格式 0x600、60 条）。
 *
 * I5O2 一次作业读上一帧、当前帧、下一帧三帧（五场参与判断），写顶场帧与底场帧
 * 两个逐行输出。写表的寄存器次序照厂商的作业写序（配置、OSD 区、运动表、真运动
 * 矢量表、帧合并），不是按偏移升序；参数取 MPP 的缺省值。半平面格式的三个 V
 * 地址写 0 且不标地址，因为这一路缓冲不用。
 *
 * 约束：
 *   - 纯函数：不分配内存、不写日志、不读全局状态、不访问硬件。同一份作业永远得到
 *     同一张写表与同一个状态码。
 *   - 只包含 C 标准头与契约头 rk3588gpu_wddm.h，C 与 C++ 都能包含。
 *   - 库只产出寄存器，不建缓冲、不提交作业：三帧输入、两帧输出与三块缓冲的地址
 *     由调用方分配、映射后填进作业。
 *   - 写表里没有内核自管的四个偏移（启动、工作模式、中断使能、超时配置），它们由
 *     内核每个作业另写；出现的偏移集合与内核共享头 driver/video_wtab.h 的可写表相同。
 *
 * 寄存器偏移与字段位的依据见 iep2_regs.h，写序的依据见
 * rk3588gpu-win/docs/video/d3d11-video/rga-iep/design.md 的"IEP2 写表"一节。
 */
#pragma once

#include <stdint.h>

#include "rk3588gpu_wddm.h"
#include "iep2_regs.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 一次 I5O2 作业的输入。宽、高是画面的显示尺寸（不是对齐之后的尺寸）；两个行距是
 * 字节数，必须是 4 的倍数，不小于按 16 对齐之后的宽，不大于 0xFFFF × 4。场序
 * 0 是顶场优先、1 是底场优先。地址都是 32 位视频地址（映射之后的 GPU 虚拟地址）。
 */
struct iep2_job {
   uint32_t width;
   uint32_t height;
   uint32_t src_stride;      /* 源帧行距，字节 */
   uint32_t dst_stride;      /* 输出帧行距，字节 */
   uint32_t field_order;     /* 0 顶场优先、1 底场优先 */

   /* 三帧输入：当前帧、下一帧、上一帧的 Y 与 UV。半平面时 UV 是交织的色度平面。 */
   uint32_t cur_y;
   uint32_t cur_uv;
   uint32_t nxt_y;
   uint32_t nxt_uv;
   uint32_t pre_y;
   uint32_t pre_uv;

   /* 两帧输出：顶场帧与底场帧的 Y 与 C。 */
   uint32_t top_y;
   uint32_t top_c;
   uint32_t bot_y;
   uint32_t bot_c;

   /* 跨帧保留的三块缓冲：运动检测、运动矢量、ROI（每作业清零一次）。 */
   uint32_t md;
   uint32_t mv;
   uint32_t roi;

   /* 真运动矢量表：8 项的 6 位值（−32～31，负数用补码）与有效位。会话的第一个
    * 作业全 0。 */
   int8_t   mv_list[IEP2_MV_TRU_COUNT];
   uint8_t  mv_vld[IEP2_MV_TRU_COUNT];
};

/* 写出之前核对的结果。核对不过时一个条目都不写，条目数为 0。 */
enum iep2_build_status {
   IEP2_BUILD_OK = 0,        /* 核对通过，写出 IEP2_WTAB_ENTRIES 条 */
   IEP2_BUILD_CAP,           /* 调用方的条目缓冲装不下 60 条 */
   IEP2_BUILD_SIZE,          /* 宽或高为 0，或超过 1920 × 1088 */
   IEP2_BUILD_FIELD,         /* 场序不是 0、1 */
   IEP2_BUILD_STRIDE,        /* 行距不是 4 的倍数、小于对齐之后的宽、或大于 0xFFFF × 4 */
   IEP2_BUILD_ADDR,          /* 13 个地址（写表里 15 条）有 0 */
};

/*
 * 核对作业再写出 60 条写表。Out 是调用方的条目数组，Cap 是它的条目数，*OutCount
 * 是写出的条目数。核对次序固定：cap、尺寸、场序、两个行距、地址。核对不过时返回
 * 原因、*OutCount = 0、Out 一个字节都不动。
 *
 * 调用条件：Out 与 OutCount 非空；Job 只读。返回 IEP2_BUILD_OK 时 Out 的前
 * *OutCount 条有效。
 */
enum iep2_build_status
iep2_build (const struct iep2_job *job, RKG_VID_REG_ENTRY *out,
            uint32_t cap, uint32_t *out_count);

/* 状态码的短词：ok、cap、size、field、stride、addr。未知码返回 "?"。 */
const char *
iep2_build_status_text (enum iep2_build_status status);

/*
 * 填提交私有数据的头与用户序号：magic 'WKGR'、版本 1、单元 8、格式 0x600、条目数、
 * 标志 0，写表之后 8 字节的用户序号。条目由调用方从 iep2_build 的结果拷进
 * Priv->Table.Entry，Count 是本作业的条目数（60）。
 *
 * 用户序号由调用方逐作业分配，从 1 起：0 表示不取结果。内核不核它的取值，只原样
 * 写进结果环；同一序号用了两次时，查结果取最近完成的那一项。
 * 调用条件：Priv 非空；本函数先把整个结构清 0，不保留上一次的条目。
 */
void
iep2_fill_priv (RKG_VID_SUB_ENC_PRIV *priv, uint32_t count, uint64_t user_seq);

#ifdef __cplusplus
}
#endif
