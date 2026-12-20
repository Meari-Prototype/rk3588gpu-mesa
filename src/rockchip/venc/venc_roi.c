/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC

/*
 * ROI 配置块的大小与生成。
 *
 * 排布照厂商用户态 MPP 的 mpp_enc_roi_utils.c：H.264 的 gen_vepu580_roi_h264、
 * HEVC 的 gen_vepu580_roi_h265、两个 QP 项结构（Vepu580RoiQpCfg、
 * Vepu580RoiH264BsCfg、Vepu580RoiH265BsCfg）、位偏移宏 set_roi_qpadj 一族与两张
 * 光栅到扫描序的换算表。MPP 的输入是"矩形区域取同值"，本层的输入是逐 16×16
 * 可以各不相同的图，因此 HEVC 一侧的 cu16、cu32、cu64 按各自子块的取值是否相等
 * 决定写 QP 项还是置强制分裂，与 MPP 只在整 CTU 全调整时写上层项不同。
 *
 * 位一律按移位写，不用 C 位域：MPP 的位域布局按 GCC 的低位先排，MSVC 对相邻的
 * 不同声明类型另起存储单元，两种编译器的结果可能不同。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "venc_roi.h"

/* H.264 的宏块行距按宏块列数向上取整到 4，行数同样取整到 4；每宏块基础项 8 字节、
 * QP 项 2 字节。HEVC 每 CTU 基础项 64 字节，QP 项按 192 字节排、按 256 字节分配，
 * 大小核对照 MPP 的 hal_h265e_vepu580.c 取 ctu_w × ctu_h × 256。 */
#define ROI_H264_ALIGN        4u
#define ROI_H264_BASE_BYTES   8u
#define ROI_H264_QP_BYTES     2u
#define ROI_HEVC_SIZE         64u
#define ROI_HEVC_BASE_BYTES   64u
#define ROI_HEVC_QP_STRIDE    192u
#define ROI_HEVC_QP_BYTES     256u

/* HEVC 一个 CTU 内的两级扫描序：16×16 块之间、8×8 块之间。 */
static const uint8_t roi_zscan16[16] = {
   0, 1, 4, 5,
   2, 3, 6, 7,
   8, 9, 12, 13,
   10, 11, 14, 15,
};

static const uint8_t roi_scan8[64] = {
   0,  1,  4,  5,  16, 17, 20, 21,
   2,  3,  6,  7,  18, 19, 22, 23,
   8,  9,  12, 13, 24, 25, 28, 29,
   10, 11, 14, 15, 26, 27, 30, 31,
   32, 33, 36, 37, 48, 49, 52, 53,
   34, 35, 38, 39, 50, 51, 54, 55,
   40, 41, 44, 45, 56, 57, 60, 61,
   42, 43, 46, 47, 58, 59, 62, 63,
};

/* 一份 ROI 配置的排布：MapW、MapH 是图块数，GridW、GridH 是基础块的行距与行数
 * （H.264 是宏块，HEVC 是 CTU）。 */
typedef struct ROI_GEOMETRY {
   uint32_t     MapW;
   uint32_t     MapH;
   uint32_t     GridW;
   uint32_t     GridH;
   uint32_t     BaseBytes;
   uint32_t     QpBytes;
   uint32_t     QpStride;
} ROI_GEOMETRY;

/* 原因码的短名，下标是 VENC_ROI_REJ_*。 */
static const char *const roi_reason[] = {
   "OK",
   "POINTER",
   "CODEC",
   "WIDTH_MIN",
   "WIDTH_MAX",
   "HEIGHT_MIN",
   "HEIGHT_MAX",
   "WIDTH_ODD",
   "HEIGHT_ODD",
   "COUNT",
   "BASE_CAP",
   "QP_CAP",
   "ADJUST",
};

static uint32_t
ceil_div (uint32_t Value, uint32_t Div)
{
   return (Value + Div - 1u) / Div;
}

static uint32_t
align_up (uint32_t Value, uint32_t Align)
{
   return ceil_div(Value, Align) * Align;
}

/* 写一条原因并返回它。Index 只在取值越界时用，其他原因写 0。 */
static uint32_t
reject (VENC_ROI_ERROR *Err, uint32_t Code, const char *Field, int32_t Value,
        uint32_t Index)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
      Err->Index = Index;
   }
   return Code;
}

const char *
venc_roi_reason_name (uint32_t Code)
{
   if (Code < VENC_ROI_REJ_TOTAL)
      return roi_reason[Code];
   return "?";
}

/* 编码标准与尺寸的检查，之后算出排布。判定次序与编码库的布局函数相同：编码
 * 标准、宽、高。 */
static uint32_t
compute_geometry (uint32_t Codec, uint32_t Width, uint32_t Height,
                  ROI_GEOMETRY *G, VENC_ROI_ERROR *Err)
{
   uint32_t UnitsW, UnitsH;

   if (Codec != VENC_ROI_CODEC_H264 && Codec != VENC_ROI_CODEC_HEVC)
      return reject(Err, VENC_ROI_REJ_CODEC, "codec", (int32_t)Codec, 0u);

   if (Width < VENC_ROI_MIN_DIM)
      return reject(Err, VENC_ROI_REJ_WIDTH_MIN, "width", (int32_t)Width, 0u);
   if (Width > VENC_ROI_MAX_WIDTH)
      return reject(Err, VENC_ROI_REJ_WIDTH_MAX, "width", (int32_t)Width, 0u);
   if (Height < VENC_ROI_MIN_DIM)
      return reject(Err, VENC_ROI_REJ_HEIGHT_MIN, "height", (int32_t)Height, 0u);
   if (Height > VENC_ROI_MAX_HEIGHT)
      return reject(Err, VENC_ROI_REJ_HEIGHT_MAX, "height", (int32_t)Height, 0u);
   /* 图块是 16×16，宽、高为偶数时图块边界与画面边界才对得齐；4:2:0 的色度平面
    * 也要求偶数。 */
   if ((Width & 1u) != 0u)
      return reject(Err, VENC_ROI_REJ_WIDTH_ODD, "width", (int32_t)Width, 0u);
   if ((Height & 1u) != 0u)
      return reject(Err, VENC_ROI_REJ_HEIGHT_ODD, "height", (int32_t)Height, 0u);

   G->MapW = ceil_div(Width, VENC_ROI_BLOCK_PIXELS);
   G->MapH = ceil_div(Height, VENC_ROI_BLOCK_PIXELS);

   if (Codec == VENC_ROI_CODEC_H264) {
      UnitsW = align_up(G->MapW, ROI_H264_ALIGN);
      UnitsH = align_up(G->MapH, ROI_H264_ALIGN);
      G->GridW = UnitsW;
      G->GridH = UnitsH;
      G->BaseBytes = UnitsW * UnitsH * ROI_H264_BASE_BYTES;
      G->QpBytes = UnitsW * UnitsH * ROI_H264_QP_BYTES;
      G->QpStride = UnitsW * ROI_H264_QP_BYTES;
   } else {
      UnitsW = ceil_div(Width, ROI_HEVC_SIZE);
      UnitsH = ceil_div(Height, ROI_HEVC_SIZE);
      G->GridW = UnitsW;
      G->GridH = UnitsH;
      G->BaseBytes = UnitsW * UnitsH * ROI_HEVC_BASE_BYTES;
      G->QpBytes = UnitsW * UnitsH * ROI_HEVC_QP_BYTES;
      G->QpStride = ROI_HEVC_QP_STRIDE;
   }
   return VENC_ROI_OK;
}

uint32_t
venc_roi_size (uint32_t Codec, uint32_t Width, uint32_t Height,
               VENC_ROI_SIZE *Out, VENC_ROI_ERROR *Err)
{
   ROI_GEOMETRY G;
   uint32_t Code;

   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));
   if (Err != NULL) {
      Err->Code = VENC_ROI_OK;
      Err->Field = NULL;
      Err->Value = 0;
      Err->Index = 0u;
   }

   Code = compute_geometry(Codec, Width, Height, &G, Err);
   if (Code != VENC_ROI_OK)
      return Code;

   if (Out != NULL) {
      Out->MapW = G.MapW;
      Out->MapH = G.MapH;
      Out->BaseBytes = G.BaseBytes;
      Out->QpBytes = G.QpBytes;
      Out->QpStride = G.QpStride;
   }
   return VENC_ROI_OK;
}

/* 一个 QP 项：低 4 位保留，bit4～7 是区号（本层恒 0），bit8～14 是调整量（7 位
 * 补码），bit15 是模式（0 相对、1 绝对）。 */
static uint32_t
qp_entry (int32_t Adjust, uint32_t Absolute)
{
   uint32_t Value = (uint32_t)(Adjust & 0x7F) << 8;

   if (Absolute != 0u)
      Value |= 0x8000u;
   return Value;
}

/* 相对模式取值非 0 时置调整位；绝对模式恒置，因为绝对 0 也是一个有效的块 QP。 */
static int
adjust_enabled (int32_t Adjust, uint32_t Absolute)
{
   return Absolute != 0u || Adjust != 0;
}

static void
set_bit (uint32_t *Words, uint32_t Bit)
{
   Words[Bit / 32u] |= 1u << (Bit % 32u);
}

/* 写一块的值：基础项按 8 字节、QP 项按 2 字节，都按小端存放。 */
static void
put_u64 (void *Base, uint32_t ByteOffset, uint64_t Value)
{
   uint8_t *p = (uint8_t *)Base + ByteOffset;
   uint32_t i;

   for (i = 0; i < 8u; i++)
      p[i] = (uint8_t)(Value >> (8u * i));
}

static void
put_u16 (void *Qp, uint32_t ByteOffset, uint32_t Value)
{
   uint8_t *p = (uint8_t *)Qp + ByteOffset;

   p[0] = (uint8_t)Value;
   p[1] = (uint8_t)(Value >> 8);
}

/* H.264：按宏块光栅序，下标 y × 行距 + x。图以外的列与行留 0。 */
static void
fill_h264 (const ROI_GEOMETRY *G, const int8_t *Map, uint32_t Absolute,
           void *Base, void *Qp)
{
   uint32_t y, x;

   for (y = 0; y < G->MapH; y++) {
      for (x = 0; x < G->MapW; x++) {
         int32_t Adjust = Map[y * G->MapW + x];
         uint32_t Index = y * G->GridW + x;
         uint64_t Entry = 0u;

         /* 相对模式的 0 不调整：两块都留 0，不必写。 */
         if (!adjust_enabled(Adjust, Absolute))
            continue;
         /* 基础项 bit62 是 qp_adj_en，其余位（强制帧内、强制帧间、运动矢量）为 0。 */
         Entry = 1ull << 62;
         put_u64(Base, Index * ROI_H264_BASE_BYTES, Entry);
         put_u16(Qp, Index * ROI_H264_QP_BYTES, qp_entry(Adjust, Absolute));
      }
   }
}

/* HEVC：按 CTU 排，每 CTU 基础项 16 个字、QP 项 96 项。CTU 内的 cu8、cu16、cu32、
 * cu64 按 z 序排；cu32、cu64 的子块取值全相等时写自己的 QP 项，否则置强制分裂。
 * 图越出画面的 cu16 取同列最后一行或同行最后一列的值：画面宽高不是 64 的倍数时
 * 最后一个 CTU 行或列只有一部分在图内，取邻近值可让相等判定不因裁剪而强制分裂。 */
static void
fill_hevc (const ROI_GEOMETRY *G, const int8_t *Map, uint32_t Absolute,
           void *Base, void *Qp)
{
   uint32_t cy, cx;

   for (cy = 0; cy < G->GridH; cy++) {
      for (cx = 0; cx < G->GridW; cx++) {
         uint32_t Ctu = cy * G->GridW + cx;
         uint32_t Words[16];
         uint16_t Entries[96];
         int32_t Value[16];
         int32_t ZValue[16];
         uint32_t Cnt, i;

         memset(Words, 0, sizeof(Words));
         memset(Entries, 0, sizeof(Entries));

         /* 一个 CTU 的十六个 16×16 取值，按 CTU 内的光栅序。 */
         for (Cnt = 0; Cnt < 16u; Cnt++) {
            uint32_t bx = cx * 4u + Cnt % 4u;
            uint32_t by = cy * 4u + Cnt / 4u;
            uint32_t mx = bx < G->MapW ? bx : G->MapW - 1u;
            uint32_t my = by < G->MapH ? by : G->MapH - 1u;

            Value[Cnt] = Map[my * G->MapW + mx];
         }

         /* z 序的下标 → 取值，供 cu32 与 cu64 判相等。 */
         for (Cnt = 0; Cnt < 16u; Cnt++)
            ZValue[roi_zscan16[Cnt]] = Value[Cnt];

         /* cu8 与 cu16：每个 cu16 的四个 cu8 子块取同一个值。 */
         for (Cnt = 0; Cnt < 16u; Cnt++) {
            uint32_t Z16 = roi_zscan16[Cnt];
            uint32_t Cx = Cnt % 4u;
            uint32_t Cy = Cnt / 4u;
            int32_t Adjust = Value[Cnt];
            uint32_t c8;

            Entries[64u + Z16] = (uint16_t)qp_entry(Adjust, Absolute);
            if (adjust_enabled(Adjust, Absolute))
               set_bit(Words, 425u + 64u + Z16);

            for (c8 = 0; c8 < 4u; c8++) {
               uint32_t Raster = (Cy * 2u + c8 / 2u) * 8u + Cx * 2u + c8 % 2u;
               uint32_t Z8 = roi_scan8[Raster];

               Entries[Z8] = (uint16_t)qp_entry(Adjust, Absolute);
               if (adjust_enabled(Adjust, Absolute))
                  set_bit(Words, 425u + Z8);
            }
         }

         /* cu32 的第 i 项覆盖 z 序的 cu16 4i～4i+3；cu64 覆盖全部十六个。 */
         for (i = 0; i < 4u; i++) {
            int32_t First = ZValue[4u * i];
            uint32_t k;
            int Equal = 1;

            for (k = 1; k < 4u; k++) {
               if (ZValue[4u * i + k] != First) {
                  Equal = 0;
                  break;
               }
            }
            if (Equal) {
               Entries[80u + i] = (uint16_t)qp_entry(First, Absolute);
               if (adjust_enabled(First, Absolute))
                  set_bit(Words, 425u + 80u + i);
            } else {
               set_bit(Words, 340u + 80u + i);
            }
         }

         {
            int Equal = 1;

            for (i = 1; i < 16u; i++) {
               if (Value[i] != Value[0]) {
                  Equal = 0;
                  break;
               }
            }
            if (Equal) {
               Entries[84] = (uint16_t)qp_entry(Value[0], Absolute);
               if (adjust_enabled(Value[0], Absolute))
                  set_bit(Words, 425u + 84u);
            } else {
               set_bit(Words, 340u + 84u);
            }
         }

         memcpy((uint8_t *)Base + Ctu * ROI_HEVC_BASE_BYTES, Words, sizeof(Words));
         memcpy((uint8_t *)Qp + Ctu * ROI_HEVC_QP_STRIDE, Entries,
                ROI_HEVC_QP_STRIDE);
      }
   }
}

uint32_t
venc_roi_build (uint32_t Codec, uint32_t Width, uint32_t Height,
                const int8_t *Map, uint32_t MapCount, uint32_t Absolute,
                void *Base, uint32_t BaseCap, void *Qp, uint32_t QpCap,
                VENC_ROI_ERROR *Err)
{
   ROI_GEOMETRY G;
   uint32_t Code;
   uint32_t Count;

   if (Err != NULL) {
      Err->Code = VENC_ROI_OK;
      Err->Field = NULL;
      Err->Value = 0;
      Err->Index = 0u;
   }

   if (Map == NULL)
      return reject(Err, VENC_ROI_REJ_POINTER, "map", 0, 0u);
   if (Base == NULL)
      return reject(Err, VENC_ROI_REJ_POINTER, "base", 0, 0u);
   if (Qp == NULL)
      return reject(Err, VENC_ROI_REJ_POINTER, "qp", 0, 0u);

   Code = compute_geometry(Codec, Width, Height, &G, Err);
   if (Code != VENC_ROI_OK)
      return Code;

   Count = G.MapW * G.MapH;
   if (MapCount != Count)
      return reject(Err, VENC_ROI_REJ_COUNT, "count", (int32_t)MapCount, 0u);
   if (BaseCap < G.BaseBytes)
      return reject(Err, VENC_ROI_REJ_BASE_CAP, "base", (int32_t)BaseCap, 0u);
   if (QpCap < G.QpBytes)
      return reject(Err, VENC_ROI_REJ_QP_CAP, "qp", (int32_t)QpCap, 0u);

   /* 逐项检查取值，写出第一个越界项就返回；此时两块尚未改动。 */
   {
      uint32_t i;
      int32_t Low = Absolute != 0u ? VENC_ROI_ABSOLUTE_MIN
                                   : VENC_ROI_RELATIVE_MIN;
      int32_t High = Absolute != 0u ? VENC_ROI_ABSOLUTE_MAX
                                    : VENC_ROI_RELATIVE_MAX;

      for (i = 0; i < Count; i++) {
         int32_t Adjust = Map[i];

         if (Adjust < Low || Adjust > High)
            return reject(Err, VENC_ROI_REJ_ADJUST, "map", Adjust, i);
      }
   }

   memset(Base, 0, G.BaseBytes);
   memset(Qp, 0, G.QpBytes);

   if (Codec == VENC_ROI_CODEC_H264)
      fill_h264(&G, Map, Absolute, Base, Qp);
   else
      fill_hevc(&G, Map, Absolute, Base, Qp);

   return VENC_ROI_OK;
}
