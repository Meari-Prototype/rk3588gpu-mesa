/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 的 tile 段（VDPU981）。
 *
 * 硬件从码流缓冲的指定位置自己解析 tile，库只准备它查表要用的部分：一块 tile
 * 信息（每个 tile 的宽、高、起点与终点）、tile 的寄存器字段、码流起点与
 * start_bit。标准 DXVA 的 DXVA_Tile_AV1 只给每个 tile 的数据在缓冲里的偏移与
 * 长度；tile 的宽高取 DXVA_PicParams_AV1 的 tiles.widths 与 tiles.heights；
 * tile_size_bytes 与码流起点两者都不给，由本段推导。
 *
 * tile 信息块每项 16 字节：字节 0 是宽、字节 4 是高，都以超块计、不减 1；字节
 * 8～11 是起点、12～15 是终点，都相对首 tile 的数据起点。硬件按转置后的次序读
 * 描述项（列优先），所以本段外层走列、内层走行，第 i 项对应光栅次序的
 * 行 × 列数 + 列。
 *
 * tile_size_bytes 是 tile 数据前面的大小字段的字节数（规范 5.11.1）：同一 tile 组
 * 里除最后一个 tile 外，每个 tile 的数据前紧挨着一个 tile_size_bytes 字节的小端
 * tile_size_minus_1，组内最后一个 tile 前没有。主线与 MPP 写帧头里的
 * tile_size_bytes_minus_1，标准 DXVA 不给这一项，DXVA 也不标出 tile 组的边界；
 * 码流缓冲里仍有这些大小字段（DataOffset 指向字段之后的 tile 数据），本段从缓冲
 * 读出：
 *   1. 对每个 tile 与 k = 1～4，若 DataOffset 前的 k 个字节按小端读出的值等于
 *      DataSize − 1，记 k 一票；按票数取最多的 k，票数相同时取较大者。组内最后一个
 *      tile 前是上一个 tile 的数据或下一组的组头，偶然相符的概率随 k 增大而变小
 *      （k = 1 时约 1/256），所以平票时较大的 k 更可能是真的。
 *   2. 没有一票（只有一个 tile，或每组只有一个 tile）时写 4：这时码流里没有大小
 *      字段，与主线在 tile 数为 1 时写 dec_tile_size_mag = 3 相同。
 *   调用方经 vcodec_av1_tile_params_ex 显式给出 tile_size_bytes（1～4，来自帧头
 *   StdVideoAV1TileInfo::tile_size_bytes_minus_1 + 1）时直接用该值，不走上面的
 *   投票；显式值 0 表示未知、走投票，大于 4 拒绝。
 * 不能按相邻 tile 的间隙推导：组内最后一个 tile 前没有大小字段，一组两个 tile 时间隙
 * 是 0（开发板实测：Argon test1115，142×67、10 位、一组两个 tile，帧头
 * tile_size_bytes 为 2，MPP 写 2；按间隙只能写 4）。
 * 不按大小字段拒绝帧：大小字段与 DataSize 不符只影响票数。
 *
 * 码流起点是首 tile 偏移按 16 字节向下取整；余数乘 8 写 start_bit，给出该 16
 * 字节单位内的起始位。调用方把起点加到码流地址上，硬件从那里开始读。
 *
 * 覆盖范围按光栅次序逐项核对：每个 tile 的起点须不超过码流长度、长度不为 0 且
 * 不越过缓冲末尾；后一个 tile 的起点不得小于前一个的起点（乱序），也不得小于
 * 前一个的终点（重叠）。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <stddef.h>
#include <string.h>

#include "vcodec_av1.h"

static const char *const av1_tile_reason[] = {
   "OK",
   "POINTER",
   "COUNT",
   "RANGE",
   "ORDER",
   "OVERLAP",
   "SIZE_FIELD",
   "CONTEXT_ID",
   "ANCHOR",
};

static uint32_t
reject (VCODEC_LAYOUT_ERROR *Err, uint32_t Code, const char *Field,
        uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

const char *
vcodec_av1_tile_reason_name (uint32_t Code)
{
   if (Code < VCODEC_AV1_TILE_REJ_TOTAL)
      return av1_tile_reason[Code];
   return "?";
}

/* 字段与寄存器的拼接，只为本文件写得短一些。 */
#define FIELD(Reg, Name, Value)                                                \
   vcodec_av1_reg_field(Set, VDPU981_##Reg, VDPU981_##Name##_SHIFT,            \
                        VDPU981_##Name##_WIDTH, (uint32_t)(Value))

/* 小端写一个 32 位值：tile 信息块的起点与终点。 */
static void
put_le32 (uint8_t *Dst, uint32_t Value)
{
   Dst[0] = (uint8_t)(Value & 0xFFu);
   Dst[1] = (uint8_t)((Value >> 8) & 0xFFu);
   Dst[2] = (uint8_t)((Value >> 16) & 0xFFu);
   Dst[3] = (uint8_t)((Value >> 24) & 0xFFu);
}

/*
 * 按文件头的规则从码流缓冲里每个 tile 前的大小字段推导 tile_size_bytes。调用方
 * 已核对每个 tile 的 DataOffset 不超过码流长度、DataSize 不为 0；只读 DataOffset
 * 之前的字节，不越过缓冲。
 */
static uint32_t
tile_size_bytes (const DXVA_Tile_AV1 *Tiles, uint32_t Count,
                 const uint8_t *Stream)
{
   uint32_t Hits[5] = { 0u, 0u, 0u, 0u, 0u };
   uint32_t Best = VCODEC_AV1_TILE_SIZE_BYTES_ONE, BestHits = 0u;
   uint32_t I, K, J;

   for (I = 0u; I < Count; I++) {
      uint32_t Start = Tiles[I].DataOffset;
      uint32_t Want = Tiles[I].DataSize - 1u;

      for (K = 1u; K <= 4u && K <= Start; K++) {
         uint32_t Value = 0u;

         /* K 字节放不下 Want 时这一宽度不可能。 */
         if (K < 4u && (Want >> (8u * K)) != 0u)
            continue;
         for (J = 0u; J < K; J++)
            Value |= (uint32_t)Stream[Start - K + J] << (8u * J);
         if (Value == Want)
            Hits[K]++;
      }
   }
   /* 从 4 往下找，票数相同时保留较大者。 */
   for (K = 4u; K >= 1u; K--) {
      if (Hits[K] > BestHits) {
         Best = K;
         BestHits = Hits[K];
      }
   }
   return Best;
}

uint32_t
vcodec_av1_tile_params_ex (const DXVA_PicParams_AV1 *Pp,
                           const DXVA_Tile_AV1 *Tiles, uint32_t TileCount,
                           const uint8_t *Stream, uint32_t StreamLength,
                           uint32_t ExplicitTileSizeBytes,
                           uint8_t *TileInfo,
                           VCODEC_AV1_REG_SET *Set,
                           VCODEC_AV1_TILE *Out,
                           VCODEC_LAYOUT_ERROR *Err)
{
   uint32_t Cols, Rows, Count, I, Col, Row;
   uint32_t FirstOffset, LastEnd, PrevEnd;
   uint32_t TileSizeBytes, TileSizeMag, Enable;
   uint32_t ContextId, ContextX, ContextY;
   uint32_t StreamOffset, StartBit;
   uint8_t *Dst;

   if (Err != NULL) {
      Err->Code = VCODEC_AV1_TILE_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
   if (Out != NULL)
      memset(Out, 0, sizeof(*Out));

   if (Pp == NULL)
      return reject(Err, VCODEC_AV1_TILE_REJ_POINTER, "pp", 0u);
   if (Tiles == NULL)
      return reject(Err, VCODEC_AV1_TILE_REJ_POINTER, "tiles", 0u);
   if (Stream == NULL)
      return reject(Err, VCODEC_AV1_TILE_REJ_POINTER, "stream", 0u);
   if (TileInfo == NULL)
      return reject(Err, VCODEC_AV1_TILE_REJ_POINTER, "tile_info", 0u);
   if (Set == NULL)
      return reject(Err, VCODEC_AV1_TILE_REJ_POINTER, "set", 0u);
   if (ExplicitTileSizeBytes > 4u)
      return reject(Err, VCODEC_AV1_TILE_REJ_SIZE_FIELD, "tile_size_bytes",
                    ExplicitTileSizeBytes);

   Cols = Pp->tiles.cols;
   Rows = Pp->tiles.rows;
   if (Cols == 0u || Cols > VCODEC_AV1_MAX_TILE_COLS)
      return reject(Err, VCODEC_AV1_TILE_REJ_COUNT, "tiles.cols", Cols);
   if (Rows == 0u || Rows > VCODEC_AV1_MAX_TILE_ROWS)
      return reject(Err, VCODEC_AV1_TILE_REJ_COUNT, "tiles.rows", Rows);
   Count = Cols * Rows;
   if (Count > VCODEC_AV1_MAX_TILES || TileCount != Count)
      return reject(Err, VCODEC_AV1_TILE_REJ_COUNT, "tile_count", TileCount);

   /* 覆盖范围：越界、乱序与重叠。tile 按光栅次序给出。 */
   FirstOffset = Tiles[0].DataOffset;
   LastEnd = FirstOffset;
   PrevEnd = FirstOffset;
   for (I = 0u; I < Count; I++) {
      uint32_t Start = Tiles[I].DataOffset;
      uint32_t Size = Tiles[I].DataSize;

      /* 大尺度 tile：DXVA 用 anchor_frame 表示 tile list OBU 的 anchor 帧，不属于
       * tile list OBU 的 tile 写 255 [参考: ext-src/ms-learn-dxva-legacy/ns-dxva-dxva_tile_av1.md:72]。
       * 0 是调用方没填这一项（本层只把它当作没有 anchor），255 是规范取值，两者都
       * 收；其余取值是 tile list OBU 的 anchor_frame_idx，即大尺度 tile，本层不支持。 */
      if (Tiles[I].anchor_frame != 0u &&
          Tiles[I].anchor_frame != VCODEC_AV1_ANCHOR_NONE)
         return reject(Err, VCODEC_AV1_TILE_REJ_ANCHOR, "tile.anchor_frame",
                       Tiles[I].anchor_frame);
      if (Start > StreamLength)
         return reject(Err, VCODEC_AV1_TILE_REJ_RANGE, "tile.data_offset",
                       Start);
      if (Size == 0u || Size > StreamLength - Start)
         return reject(Err, VCODEC_AV1_TILE_REJ_RANGE, "tile.data_size", Size);
      if (I > 0u) {
         if (Start < Tiles[I - 1u].DataOffset)
            return reject(Err, VCODEC_AV1_TILE_REJ_ORDER, "tile.data_offset",
                          Start);
         if (Start < PrevEnd)
            return reject(Err, VCODEC_AV1_TILE_REJ_OVERLAP, "tile.data_offset",
                          Start);
      }
      PrevEnd = Start + Size;
      if (PrevEnd > LastEnd)
         LastEnd = PrevEnd;
   }

   TileSizeBytes = (ExplicitTileSizeBytes >= 1u) ? ExplicitTileSizeBytes
                                                 : tile_size_bytes(Tiles, Count,
                                                                   Stream);
   TileSizeMag = TileSizeBytes - 1u;

   /* context_update_tile_id 按转置后的下标：x × 行数 + y。 */
   ContextId = Pp->tiles.context_update_id;
   if (ContextId >= Count)
      return reject(Err, VCODEC_AV1_TILE_REJ_CONTEXT_ID,
                    "tiles.context_update_id", ContextId);
   ContextY = ContextId / Cols;
   ContextX = ContextId % Cols;
   ContextId = ContextX * Rows + ContextY;

   StreamOffset = FirstOffset & ~0xFu;
   StartBit = (FirstOffset & 0xFu) * 8u;
   Enable = (Cols > 1u || Rows > 1u) ? 1u : 0u;

   /* tile 信息块：清 0 后按列优先写 Count 项。 */
   memset(TileInfo, 0, VCODEC_AV1_TILE_INFO_SIZE);
   Dst = TileInfo;
   for (Col = 0u; Col < Cols; Col++) {
      for (Row = 0u; Row < Rows; Row++) {
         uint32_t Id = Row * Cols + Col;
         uint32_t Start = Tiles[Id].DataOffset - FirstOffset;

         Dst[0] = (uint8_t)Pp->tiles.widths[Col];
         Dst[4] = (uint8_t)Pp->tiles.heights[Row];
         put_le32(Dst + 8, Start);
         put_le32(Dst + 12, Start + Tiles[Id].DataSize);
         Dst += VCODEC_AV1_TILE_INFO_ENTRY;
      }
   }

   FIELD(REG_TILE, TILE_TRANSPOSE, 1u);
   FIELD(REG_TILE, TILE_ENABLE, Enable);
   FIELD(REG_TILE, TILE_ROWS, Rows);
   FIELD(REG_TILE, TILE_COLS, Cols);
   FIELD(REG_FRAME_REFS, CONTEXT_TILE, ContextId);
   FIELD(REG_CODING, CONTEXT_UPDATE, (ContextX == 0u) ? 1u : 0u);
   FIELD(REG_CODING, TILE_SIZE_MAG, TileSizeMag);
   FIELD(REG_FRAME_FLAGS, STREAM_START_BIT, StartBit);

   if (Out != NULL) {
      Out->Cols = Cols;
      Out->Rows = Rows;
      Out->Count = Count;
      Out->Enable = Enable;
      Out->Transpose = 1u;
      Out->ContextUpdateId = ContextId;
      Out->TileSizeBytes = TileSizeBytes;
      Out->TileSizeMag = TileSizeMag;
      Out->StreamOffset = StreamOffset;
      Out->StartBit = StartBit;
      /* 只作诊断；寄存器 6 用入参 StreamLength。 */
      Out->StreamLength = LastEnd - FirstOffset;
   }

   return VCODEC_AV1_TILE_OK;
}

uint32_t
vcodec_av1_tile_params (const DXVA_PicParams_AV1 *Pp,
                        const DXVA_Tile_AV1 *Tiles, uint32_t TileCount,
                        const uint8_t *Stream, uint32_t StreamLength,
                        uint8_t *TileInfo,
                        VCODEC_AV1_REG_SET *Set,
                        VCODEC_AV1_TILE *Out,
                        VCODEC_LAYOUT_ERROR *Err)
{
   return vcodec_av1_tile_params_ex(Pp, Tiles, TileCount, Stream, StreamLength,
                                    0u, TileInfo, Set, Out, Err);
}
