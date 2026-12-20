/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * MPEG-1/2 量化表：跨帧状态的初值、按 DXVA bNewQmatrix 规则的更新与 256 字节
 * 辅助缓冲的写出，入口原因码的短名。
 *
 * 本层不分配内存、不写日志、没有全局可写状态（缺省表是只读的）。DXVA 只在矩
 * 阵变化时下发量化矩阵缓冲：bNewQmatrix[i] 为 1 才有新表，为 0 的沿用上一份
 * [SDK: um/dxva.h DXVA_QmatrixData]；加速器不得在从未收到时假设缺省值，本库
 * 的缺省表只是宿主违规时作为最后的处理的确定结果，状态初值直接放缺省表，写出就不分支于
 * HaveQm。四张表一律光栅次序：硬件按 8x8 行优先读量化表，DXVA 的矩阵按 Z 字
 * 形次序给出，入状态前用公共的 vcodec_vdpu121_zigzag 重排；交替扫描不改此次
 * 序，硬件按寄存器 120 的 alt_scan 位自己选扫描。
 */

#include <string.h>

#include "vcodec_mpeg2.h"

/* MPEG-2 缺省帧内量化矩阵，光栅次序，取 H.262 第 6.3.11 节的表，与 MPP
 * m2vd_parser.c 的 intraDefaultQMatrix 同一张（只取常量作事实）。缺省帧间矩
 * 阵按 H.262 同节全为 16，不列表。 */
static const uint8_t mpeg2_default_intra[64] = {
   8, 16, 19, 22, 26, 27, 29, 34,
   16, 16, 22, 24, 27, 29, 34, 37,
   19, 22, 26, 27, 29, 34, 34, 38,
   22, 22, 26, 27, 29, 34, 37, 40,
   22, 26, 27, 29, 32, 35, 40, 48,
   26, 27, 29, 32, 35, 40, 48, 58,
   26, 27, 29, 34, 38, 46, 56, 69,
   27, 29, 35, 38, 46, 56, 69, 83,
};

/* 短名表按下标对齐原因码：POINTER 对 REJ_POINTER，余同。 */
static const char *const mpeg2_reason[] = {
   "OK",
   "POINTER",
   "MODE",
   "CHROMA",
   "STRUCTURE",
   "SIZE",
   "SLICE_COUNT",
   "SLICE_RANGE",
   "SLICE_CHOP",
   "START_BIT",
   "ALIGN",
   "SURFACE",
   "WTAB",
};

/* 初值：帧内亮度与帧内色度放缺省帧内矩阵、帧间两张全 16，HaveQm 清 0。缺省
 * 表只是宿主从未交过矩阵时作为最后的处理（DXVA 规定加速器不得假设缺省值），
 * 放初值让 qm_write 不分支。State 为 NULL 时什么也不做。 */
void
vcodec_mpeg2_state_init (VCODEC_MPEG2_STATE *State)
{
   if (State == NULL)
      return;

   memcpy(State->Qm[0], mpeg2_default_intra, 64u);
   memset(State->Qm[1], 16, 64u);
   memcpy(State->Qm[2], mpeg2_default_intra, 64u);
   memset(State->Qm[3], 16, 64u);
   State->HaveQm = 0;
}

/* 把 DXVA 的第 k 张矩阵按 Z 字形重排进状态：矩阵的第 i 项（Z 字形次序）进光
 * 栅的 zigzag[i] 位，只取低 8 位（DXVA：反量化矩阵的字只低 8 位有效）。 */
static void
qm_load_zz (uint8_t Dst[64], const DXVA_QmatrixData *Qm, uint32_t K)
{
   for (uint32_t i = 0; i < 64u; i++)
      Dst[vcodec_vdpu121_zigzag[i]] = (uint8_t)Qm->Qmatrix[K][i];
}

/* 按 DXVA 的规则把本帧的量化矩阵并入状态。亮度两张只认自己的标志；色度两张
 * 的标志为 0 时按规范随亮度：亮度两张本帧有新表就取同一张（刚更新的），否则
 * 沿用。任一标志非 0 都表示本帧收到过矩阵缓冲，HaveQm 记 1；四个标志全 0
 * （DXVA 禁止亮度两张同为 0）时按规则什么都不改，也不算收到过。State 或 Qm
 * 为 NULL 时不做任何事。 */
void
vcodec_mpeg2_qm_update (VCODEC_MPEG2_STATE *State, const DXVA_QmatrixData *Qm)
{
   if (State == NULL || Qm == NULL)
      return;

   for (uint32_t k = 0; k < 2u; k++) {
      if (Qm->bNewQmatrix[k])
         qm_load_zz(State->Qm[k], Qm, k);
   }
   for (uint32_t k = 2; k < 4u; k++) {
      if (Qm->bNewQmatrix[k])
         qm_load_zz(State->Qm[k], Qm, k);
      else if (Qm->bNewQmatrix[k - 2u])
         memcpy(State->Qm[k], State->Qm[k - 2u], 64u);
   }
   if (Qm->bNewQmatrix[0] || Qm->bNewQmatrix[1] ||
       Qm->bNewQmatrix[2] || Qm->bNewQmatrix[3])
      State->HaveQm = 1;
}

/* 复制出 256 字节：状态里的次序就是辅助缓冲的次序（帧内亮度、帧间亮度、帧内色
 * 度、帧间色度各 64 字节），不分支于 HaveQm。State 或 Out 为 NULL 时什么也
 * 不做。 */
void
vcodec_mpeg2_qm_write (const VCODEC_MPEG2_STATE *State, uint8_t Out[VCODEC_MPEG2_QTABLE_SIZE])
{
   if (State == NULL || Out == NULL)
      return;

   memcpy(Out, State->Qm, VCODEC_MPEG2_QTABLE_SIZE);
}

/* 原因码在短名表内时返回表里的串，未知码返回 "?"。 */
const char *
vcodec_mpeg2_reason_name (uint32_t Code)
{
   if (Code < VCODEC_MPEG2_REJ_TOTAL)
      return mpeg2_reason[Code];
   return "?";
}
