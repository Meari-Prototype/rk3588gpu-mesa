/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-HEVC

/*
 * HEVC 的缩放表段。
 *
 * 标准 DXVA 的量化矩阵按编码次序给出，即 4×4 与 8×8 块的对角线扫描次序。本模块
 * 先用规范 6.5.3 的算法生成两张扫描表（扫描位置到光栅位置），把每张矩阵换回
 * 光栅次序，再按硬件的 scalingFactor_t 布局写 1,360 字节：
 *
 *   scalingfactor0（1,248 字节）：六张 4×4（每张 16）、六张 8×8（每张 64）、
 *     六张 16×16（每张 64）、两张 32×32（每张 64，后跟 128 字节 0），每张矩阵
 *     转置后按行写；
 *   scalingfactor1（96 字节）：六张 4×4，按光栅次序；
 *   scalingdc（12 字节）：16×16 的六个 DC 项，再是两个 32×32 的 DC 项（每项后
 *     跟两个 0）；
 *   reserved（4 字节）：0。
 *
 * 只在 scaling_list_enabled_flag 为 1 时写；为 1 而没有量化矩阵时拒绝，因为缺省
 * 与预测已由主机推好，库不再自己算。调用方按出参 Present 写 reg180 并把 reg012 的
 * scanlist_addr_valid_en 置 1。
 */

#include <string.h>

#include <windows.h>
#include <dxva.h>

#include "vcodec_hevc.h"

static uint32_t
reject (VCODEC_HEVC_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code  = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/*
 * 生成一张 Size × Size 块的对角线扫描表：Scan[j] 是扫描位置 j 的光栅位置
 * （行 × Size + 列）。次序按规范 6.5.3 的算法：x 从左下向右上走，y 从右上向
 * 左下减，每走过一条对角线后从下一条的右上角重新开始。
 */
static void
build_diag_scan (uint8_t *Scan, uint32_t Size)
{
   int32_t  x = 0;
   int32_t  y = 0;
   uint32_t i = 0u;

   while (1) {
      while (y >= 0) {
         if ((uint32_t)x < Size && (uint32_t)y < Size)
            Scan[i++] = (uint8_t)((uint32_t)y * Size + (uint32_t)x);
         y--;
         x++;
      }
      y = x;
      x = 0;
      if (i >= Size * Size)
         break;
   }
}

/*
 * 写一张矩阵：源表按扫描次序，先换回光栅次序，再转置后按行写。转置后的
 * 位置是 (列 × Size + 行)，即硬件把矩阵绕对角线转了一次。
 */
static void
put_transposed (uint8_t *Dst, const uint8_t *Src, const uint8_t *Scan,
                uint32_t Size)
{
   uint32_t j;

   for (j = 0u; j < Size * Size; j++) {
      uint32_t Pos = Scan[j];
      uint32_t Row = Pos / Size;
      uint32_t Col = Pos % Size;

      Dst[Col * Size + Row] = Src[j];
   }
}

/* 写一张矩阵：只换回光栅次序，不转置。 */
static void
put_raster (uint8_t *Dst, const uint8_t *Src, const uint8_t *Scan,
            uint32_t Size)
{
   uint32_t j;

   for (j = 0u; j < Size * Size; j++)
      Dst[Scan[j]] = Src[j];
}

/* 按 scalingFactor_t 的布局写 1,360 字节，源表已是主机推好的最终矩阵。 */
static void
write_scaling (const DXVA_Qmatrix_HEVC *Qm, uint8_t *Cpu)
{
   uint8_t Scan4[VCODEC_HEVC_SCL_4X4_ELEMENTS];
   uint8_t Scan8[VCODEC_HEVC_SCL_8X8_ELEMENTS];
   uint32_t i;

   build_diag_scan(Scan4, 4u);
   build_diag_scan(Scan8, 8u);

   memset(Cpu, 0, VCODEC_HEVC_SCL_SIZE);

   /* scalingfactor0：4×4、8×8、16×16 各六张，32×32 两张，都转置后写。 */
   for (i = 0u; i < VCODEC_HEVC_SCL_4X4_COUNT; i++)
      put_transposed(Cpu + VCODEC_HEVC_SCL_4X4_OFFSET +
                     i * VCODEC_HEVC_SCL_4X4_ELEMENTS,
                     Qm->ucScalingLists0[i], Scan4, 4u);
   for (i = 0u; i < VCODEC_HEVC_SCL_8X8_COUNT; i++)
      put_transposed(Cpu + VCODEC_HEVC_SCL_8X8_OFFSET +
                     i * VCODEC_HEVC_SCL_8X8_ELEMENTS,
                     Qm->ucScalingLists1[i], Scan8, 8u);
   for (i = 0u; i < VCODEC_HEVC_SCL_16X16_COUNT; i++)
      put_transposed(Cpu + VCODEC_HEVC_SCL_16X16_OFFSET +
                     i * VCODEC_HEVC_SCL_8X8_ELEMENTS,
                     Qm->ucScalingLists2[i], Scan8, 8u);
   for (i = 0u; i < VCODEC_HEVC_SCL_32X32_COUNT; i++)
      put_transposed(Cpu + VCODEC_HEVC_SCL_32X32_OFFSET +
                     i * VCODEC_HEVC_SCL_32X32_STRIDE,
                     Qm->ucScalingLists3[i], Scan8, 8u);

   /* scalingfactor1：六张 4×4 再按光栅次序写一遍。 */
   for (i = 0u; i < VCODEC_HEVC_SCL_4X4_COUNT; i++)
      put_raster(Cpu + VCODEC_HEVC_SCL_FACTOR1_OFFSET +
                 i * VCODEC_HEVC_SCL_4X4_ELEMENTS,
                 Qm->ucScalingLists0[i], Scan4, 4u);

   /* scalingdc：16×16 的六个 DC 项，再是两个 32×32 的 DC 项，各后跟两个 0。 */
   memcpy(Cpu + VCODEC_HEVC_SCL_DC_OFFSET, Qm->ucScalingListDCCoefSizeID2,
          VCODEC_HEVC_SCL_16X16_COUNT);
   Cpu[VCODEC_HEVC_SCL_DC_OFFSET + 6u]  =
      Qm->ucScalingListDCCoefSizeID3[0];
   Cpu[VCODEC_HEVC_SCL_DC_OFFSET + 9u]  =
      Qm->ucScalingListDCCoefSizeID3[1];
}

uint32_t
vcodec_hevc_scaling_write (const DXVA_PicParams_HEVC *Pic,
                           const DXVA_Qmatrix_HEVC *Qm,
                           uint8_t *Cpu, uint32_t Size,
                           uint32_t *PresentOut,
                           VCODEC_HEVC_ERROR *Err)
{
   if (Err != NULL) {
      Err->Code  = VCODEC_HEVC_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (PresentOut != NULL)
      *PresentOut = 0u;

   if (Pic == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PIC_NULL, "pic", 0u);

   /* 缩放表关着时整段不写，调用方也不写 reg180 与地址标志。 */
   if (Pic->scaling_list_enabled_flag == 0u)
      return VCODEC_HEVC_OK;

   if (Qm == NULL)
      return reject(Err, VCODEC_HEVC_REJ_SCALING, "scaling.qm", 0u);
   if (Cpu == NULL)
      return reject(Err, VCODEC_HEVC_REJ_PRIV_NULL, "scaling.cpu", 0u);
   if (Size < VCODEC_HEVC_SCL_SIZE)
      return reject(Err, VCODEC_HEVC_REJ_PRIV_SIZE, "scaling.size", Size);

   write_scaling(Qm, Cpu);

   if (PresentOut != NULL)
      *PresentOut = 1u;

   return VCODEC_HEVC_OK;
}
