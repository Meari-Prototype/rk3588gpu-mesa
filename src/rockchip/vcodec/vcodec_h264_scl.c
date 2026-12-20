/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-H264

/*
 * H.264 的缩放表段。
 *
 * 硬件按光栅次序读八张缩放表：先是 4×4 的六张，每张 16 个字节；再是 8×8 的
 * 两张，每张 64 个字节；段尾 128 字节保留。标准 DXVA 的 bScalingLists4x4 与
 * bScalingLists8x8 按之字形次序给出，本模块逐元素换回光栅次序：源表的第 j 个
 * 元素写到光栅位置 zigzag[j]。之字形次序是 H.264 规范的扫描次序，与 MPP 的
 * ZZ_SCAN、ZZ_SCAN8 相同。
 *
 * DXVA 结构为空时按平坦 16，即八张表全写 16。PPS 格的缩放表使能位由本模块一并
 * 给出：八张表全为 16 时写 0，否则写 1。段尾保留区清 0。
 */

#include <string.h>

#include <windows.h>
#include <dxva.h>

#include "vcodec_h264.h"

/* H.264 的之字形扫描：源表（之字形）第 j 个元素的光栅位置。 */
static const uint8_t scl_zigzag_4x4[VCODEC_H264_SCL_4X4_SIZE] = {
   0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15,
};

static const uint8_t scl_zigzag_8x8[VCODEC_H264_SCL_8X8_SIZE] = {
   0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
   12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
   35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
   58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

static uint32_t
reject (VCODEC_H264_ERROR *Err, uint32_t Code, const char *Field,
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
 * 把一张表从之字形换到光栅次序：Dst[ZigZag[j]] = Src[j]。ZigZag 是扫描次序的
 * 完整置换，Dst 的每个位置恰好写一次。返回 1 表示这张表全为 16，否则返回 0。
 */
static uint32_t
copy_list (uint8_t *Dst, const uint8_t *Src, const uint8_t *ZigZag,
           uint32_t Size)
{
   uint32_t All16 = 1u;
   uint32_t j;

   for (j = 0u; j < Size; j++) {
      Dst[ZigZag[j]] = Src[j];
      if (Src[j] != 16u)
         All16 = 0u;
   }
   return All16;
}

uint32_t
vcodec_h264_scaling_write (const DXVA_Qmatrix_H264 *Qm, uint8_t *Cpu,
                           uint32_t Size, uint32_t *EnableOut,
                           VCODEC_H264_ERROR *Err)
{
   uint32_t All16 = 1u;
   uint32_t Base;
   uint32_t i;

   if (Err != NULL) {
      Err->Code  = VCODEC_H264_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }

   if (Cpu == NULL)
      return reject(Err, VCODEC_H264_REJ_PRIV_NULL, "scaling.cpu", 0u);
   if (Size < VCODEC_LAYOUT_SCALING_SIZE)
      return reject(Err, VCODEC_H264_REJ_PRIV_SIZE, "scaling.size", Size);

   memset(Cpu, 0, VCODEC_LAYOUT_SCALING_SIZE);

   if (Qm == NULL) {
      memset(Cpu, 16,
             (size_t)(VCODEC_H264_SCL_4X4_COUNT * VCODEC_H264_SCL_4X4_SIZE +
                      VCODEC_H264_SCL_8X8_COUNT * VCODEC_H264_SCL_8X8_SIZE));
   } else {
      Base = VCODEC_H264_SCL_4X4_COUNT * VCODEC_H264_SCL_4X4_SIZE;
      for (i = 0u; i < VCODEC_H264_SCL_4X4_COUNT; i++) {
         All16 &= copy_list(Cpu + i * VCODEC_H264_SCL_4X4_SIZE,
                            Qm->bScalingLists4x4[i], scl_zigzag_4x4,
                            VCODEC_H264_SCL_4X4_SIZE);
      }
      for (i = 0u; i < VCODEC_H264_SCL_8X8_COUNT; i++) {
         All16 &= copy_list(Cpu + Base + i * VCODEC_H264_SCL_8X8_SIZE,
                            Qm->bScalingLists8x8[i], scl_zigzag_8x8,
                            VCODEC_H264_SCL_8X8_SIZE);
      }
   }

   if (EnableOut != NULL)
      *EnableOut = All16 != 0u ? 0u : 1u;

   return VCODEC_H264_OK;
}
