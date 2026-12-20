/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * 原生布局与原因码短名；寄存器映像的初值。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "vcodec_vdpu121.h"

/* 表面表项与映像的大小是调用方分配表面表与映像时的约定，单测另核。 */
_Static_assert(sizeof(VCODEC_VDPU121_SURFACE) == 8u, "surface entry must be 8 bytes");
_Static_assert(sizeof(VCODEC_VDPU121_IMG) == VDPU121_REG_COUNT * 4u, "register image must hold registers 50 to 158");
_Static_assert(VDPU121_REG_COUNT == VDPU121_REG_LAST - VDPU121_REG_FIRST + 1u, "register count must match the range");

static const char *const vdpu121_reason[] = {
   "OK",
   "SIZE",
};

/* Z 字形扫描表：第 i 项是 Z 字形次序第 i 个系数在 8x8 光栅里的位置，MPEG-1/2
 * 与 MPEG-4 的量化矩阵重排共用（见 vcodec_vdpu121.h 的声明）。取 H.262 图 7-2
 * 的 Z 字形次序，与 MPP m2vd_parser.c 的 scanOrder[0] 同一张表（只取常量作
 * 事实）。 */
const uint8_t vcodec_vdpu121_zigzag[64] = {
   0, 1, 8, 16, 9, 2, 3, 10,
   17, 24, 32, 25, 18, 11, 4, 5,
   12, 19, 26, 33, 40, 48, 41, 34,
   27, 20, 13, 6, 7, 14, 21, 28,
   35, 42, 49, 56, 57, 50, 43, 36,
   29, 22, 15, 23, 30, 37, 44, 51,
   58, 59, 52, 45, 38, 31, 39, 46,
   53, 60, 61, 54, 47, 55, 62, 63,
};

/* 按 Align 向上取整：(Value + Align - 1) / Align * Align。只用于本文件已核过
 * 上限的值（最大 3,133,440，远小于 2^32），不会回绕。 */
static uint32_t
align_up (uint32_t Value, uint32_t Align)
{
   return (Value + Align - 1u) / Align * Align;
}

/* 原因码在短名表内时返回表里的串，未知码返回 "?"。 */
const char *
vcodec_vdpu121_reason_name (uint32_t Code)
{
   if (Code < VCODEC_VDPU121_REJ_TOTAL)
      return vdpu121_reason[Code];
   return "?";
}

/* 由像素宽与帧高算原生布局与两块辅助缓冲的大小：宏块数向上取整到 16，行距
 * 与色度起点随之算出，帧大小按 4 KiB、段图与直接模式缓冲按 64 字节向上取整。
 * 宽高先核上下限再做加法，避免接近 2^32 的值加 15 回绕；L 可以为 NULL，
 * 此时调用方只要尺寸是否合法这一个结论，不填结构。 */
uint32_t
vcodec_vdpu121_layout (uint32_t Width, uint32_t Height, VCODEC_VDPU121_LAYOUT *L)
{
   if (L != NULL)
      memset(L, 0, sizeof(*L));

   if (Width < VCODEC_VDPU121_MIN_DIM)
      return VCODEC_VDPU121_REJ_SIZE;
   if (Width > VCODEC_VDPU121_MAX_WIDTH)
      return VCODEC_VDPU121_REJ_SIZE;
   if (Height < VCODEC_VDPU121_MIN_DIM)
      return VCODEC_VDPU121_REJ_SIZE;
   if (Height > VCODEC_VDPU121_MAX_HEIGHT)
      return VCODEC_VDPU121_REJ_SIZE;

   if (L == NULL)
      return VCODEC_VDPU121_OK;

   L->MbWidth = (Width + 15u) / 16u;
   L->MbHeight = (Height + 15u) / 16u;
   L->Pitch = L->MbWidth * 16u;
   L->ChromaOffset = L->Pitch * L->MbHeight * 16u;
   L->FrameSize = align_up(L->Pitch * L->MbHeight * 24u, 4096u);
   uint32_t Mbs = L->MbWidth * L->MbHeight;
   L->SegmapSize = align_up((Mbs + 3u) / 4u, 64u);
   L->DirectMvSize = align_up(Mbs * 16u, 64u);

   return VCODEC_VDPU121_OK;
}

/* 寄存器映像先整块清 0：VDPU2 的寄存器在作业之间保持，各格式只写自己用到
 * 的子集，本帧把可写区里未用到的寄存器一律写 0，不依赖上一帧留下的值。
 * 寄存器 54 的六个端序位全 1（0x3F）、56 的 dec_max_burst = 16、57 的
 * dec_clk_gate_e 与 dec_timeout_e 置 1（bit0 启动位留 0），这三个固定值与
 * 主线 rockchip_vpu2_hw_mpeg2_dec.c、MPP hal_m2vd_vdpu2.c 的公共段一致；
 * 寄存器 53 只写格式号的低 4 位，120 写宏块宽高。
 * 格式号取低 4 位，宏块宽取低 9 位、高取低 8 位，一律经 VDPU121_FIELD
 * 截断：布局已把尺寸限在 1920x1088，格式号由格式包给出，本函数没有出错
 * 出口，截断让结果只取决于入参、不会越界写到别的字段。VP8 另把宏块数的
 * 高位各取 3 位写进寄存器 120 的低 6 位，判定用 DecMode 的整值比较。
 * Img 为 NULL 时直接返回；L 为 NULL 时只写公共值与格式号，寄存器 120 留
 * 0，调用方不会因漏传布局而崩溃。 */
void
vcodec_vdpu121_img_init (VCODEC_VDPU121_IMG *Img, uint32_t DecMode, const VCODEC_VDPU121_LAYOUT *L)
{
   if (Img == NULL)
      return;

   memset(Img, 0, sizeof(*Img));

   Img->R[VCODEC_VDPU121_IMG_INDEX(53)] =
      VDPU121_FIELD(VDPU121_R53_DEC_MODE, DecMode);

   Img->R[VCODEC_VDPU121_IMG_INDEX(54)] =
      VDPU121_FIELD(VDPU121_R54_IN_ENDIAN, 1u) |
      VDPU121_FIELD(VDPU121_R54_OUT_ENDIAN, 1u) |
      VDPU121_FIELD(VDPU121_R54_IN_SWAP32_E, 1u) |
      VDPU121_FIELD(VDPU121_R54_OUT_SWAP32_E, 1u) |
      VDPU121_FIELD(VDPU121_R54_STR_SWAP32_E, 1u) |
      VDPU121_FIELD(VDPU121_R54_STR_ENDIAN_E, 1u);

   Img->R[VCODEC_VDPU121_IMG_INDEX(56)] =
      VDPU121_FIELD(VDPU121_R56_MAX_BURST, 16u);

   Img->R[VCODEC_VDPU121_IMG_INDEX(57)] =
      VDPU121_FIELD(VDPU121_R57_CLK_GATE_E, 1u) |
      VDPU121_FIELD(VDPU121_R57_TIMEOUT_E, 1u);

   if (L == NULL)
      return;

   uint32_t V = VDPU121_FIELD(VDPU121_R120_PIC_MB_WIDTH, L->MbWidth) |
                VDPU121_FIELD(VDPU121_R120_PIC_MB_HEIGHT_P, L->MbHeight);
   if (DecMode == VDPU121_DEC_MODE_VP8)
      V |= VDPU121_FIELD(VDPU121_R120_VP8_MB_W_EXT, L->MbWidth >> 9) |
           VDPU121_FIELD(VDPU121_R120_VP8_MB_H_EXT, L->MbHeight >> 8);

   Img->R[VCODEC_VDPU121_IMG_INDEX(120)] = V;
}

/* 空指针的出参：原因码取 MAGIC（没有可发的映像，或没有写表），字段名写空的
 * 那个参数，其余字段按"原因不在条目上"填。 */
static uint32_t
emit_pointer_reject (const char *Field, VCODEC_WTAB_ERROR *WErr)
{
   if (WErr != NULL) {
      memset(WErr, 0, sizeof(*WErr));
      WErr->Code = VCODEC_WTAB_REJ_MAGIC;
      WErr->Entry = VCODEC_WTAB_NO_ENTRY;
      WErr->Entry2 = VCODEC_WTAB_NO_ENTRY;
      WErr->Field = Field;
   }
   return VCODEC_WTAB_REJ_MAGIC;
}

/* 见 vcodec_vdpu121.h 的声明。地址标志只加在"值非 0、且这一偏移在本格式的地址
 * 表里"的条目上：地址表里的寄存器写 0 表示这一路缓冲不用，标普通值即可；共享头
 * 对没标地址、值非 0 的地址表条目同样判地址范围，两种写法它的结论相同。 */
uint32_t
vcodec_vdpu121_emit (const VCODEC_VDPU121_IMG *Img, uint16_t Format,
                     RKG_VID_SUB_PRIV *Priv, uint64_t ResvStart,
                     uint64_t ResvSize, VCODEC_WTAB_ERROR *WErr)
{
   VCODEC_WTAB_ERROR E;
   uint32_t          Reg;
   uint32_t          Value;
   uint32_t          Ret;

   if (Img == NULL)
      return emit_pointer_reject("img", WErr);
   if (Priv == NULL)
      return emit_pointer_reject("priv", WErr);

   vcodec_wtab_init(Priv, Format);

   for (Reg = VDPU121_REG_FIRST; Reg <= VDPU121_REG_LAST; Reg++) {
      uint32_t Off = Reg * 4u;

      if (Reg == VCODEC_VDPU121_REG_INTERRUPT ||
          Reg == VCODEC_VDPU121_REG_SOFT_RESET)
         continue;

      Value = Img->R[VCODEC_VDPU121_IMG_INDEX(Reg)];
      Ret = (Value != 0u && vcodec_wtab_is_addr(Format, (uint16_t)Off) != 0u)
               ? vcodec_wtab_add_addr(Priv, (uint16_t)Off, Value, &E)
               : vcodec_wtab_add(Priv, (uint16_t)Off, Value, &E);
      if (Ret != VCODEC_WTAB_OK) {
         /* 只有表满会到这里（107 条远小于 384），照追加的出参返回。 */
         if (WErr != NULL)
            *WErr = E;
         return Ret;
      }
   }

   return vcodec_wtab_finish(Priv, ResvStart, ResvSize, WErr);
}
