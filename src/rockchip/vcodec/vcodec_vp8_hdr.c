/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * VP8 帧头的两层：布尔解码器、帧标记与关键帧头的解出，第一分区帧头的走读
 * （vcodec_vp8_hdr_parse），入口原因码的短名，以及帧头走读用的两张常量更新
 * 概率表。
 *
 * 本层不分配内存、不写日志、没有全局可写状态（两张概率表是只读的）。布尔解
 * 码器的算式照 MPP vp8d_parser.c 的 vp8hwdBoolStart、vp8hwdDecodeBool（它是
 * 给这块硬件配套的解析器）：初始化取前 4 字节大端拼成 32 位窗口、区间 255，
 * 解一位按 split = 1 + (((Range − 1) × Prob) >> 8) 拆区间，区间不足 0x80 时
 * 左移并把新字节并入窗口低位。与 MPP 的差别只有一处：MPP 在读尽输入后停止
 * 并标记流错误，这里把越过分区的字节按 0 读——并入 0 与停止读入对状态的作用
 * 相同，而结果只取决于第一分区；帧头是否越出第一分区由 hdr_parse 按已移出的
 * 位数判（HDR_OVERRUN），解码器本身不判。
 *
 * 帧标记与关键帧头按 RFC 6386 第 9.1 节：3 字节小端标记（1 位类型、3 位版本、
 * 1 位显示、19 位第一分区长度），关键帧在其后另有 7 字节（起始码 9D 01 2A、
 * 宽高各 2 字节小端，低 14 位是尺寸、高 2 位是缩放）。版本号 RFC 只定义 0～3，
 * 大于 3 的按未定义格式拒绝。第一分区帧头的字段次序按第 19.2 节走读；概率、
 * 分段、滤波、量化一律取 DXVA 的值，走读只求布尔解码器的续读状态与 DCT 分
 * 区表。
 */

#include <string.h>

#include "vcodec_vp8.h"

/* 读第一分区的一个字节：越过 Len 按 0 读，使解码结果只取决于第一分区（见文
 * 件头注释的差别说明）。 */
static uint32_t
bool_byte (const VCODEC_VP8_BOOL *Bool, uint32_t Pos)
{
   return (Pos < Bool->Len) ? Bool->Buf[Pos] : 0u;
}

/* 初值：窗口取前 4 字节大端（不足的位按 0），区间 255、窗口低位余 8 位、已
 * 移出 0 位、下一个待并入字节是下标 4。Bool 为 NULL 时什么也不做。 */
void
vcodec_vp8_bool_init (VCODEC_VP8_BOOL *Bool, const uint8_t *Buf, uint32_t Len)
{
   if (Bool == NULL)
      return;

   Bool->Buf = Buf;
   Bool->Len = Len;
   Bool->Value = (bool_byte(Bool, 0) << 24) | (bool_byte(Bool, 1) << 16) |
                 (bool_byte(Bool, 2) << 8) | bool_byte(Bool, 3);
   Bool->Range = 255u;
   Bool->Count = 8u;
   Bool->Shifts = 0u;
   Bool->Pos = 4u;
}

/* 解一位（概率 Prob）：先按概率拆区间并出位（Value 不小于拆分点为 1，区间取
 * 下半；否则为 0，区间取上半），随后在区间不足 0x80 时反复左移规格化——每移
 * 一次 Shifts 加 1、Count 减 1，Count 到 0 时并入 Buf[Pos]（越过 Len 按 0）
 * 并重新计 8。Value 是 32 位，左移移出的位自然丢弃。 */
uint32_t
vcodec_vp8_bool_read (VCODEC_VP8_BOOL *Bool, uint32_t Prob)
{
   uint32_t Split, Bigsplit, Bit;

   if (Bool == NULL)
      return 0u;

   Split = 1u + (((Bool->Range - 1u) * Prob) >> 8);
   Bigsplit = Split << 24;
   if (Bool->Value >= Bigsplit) {
      Bool->Range -= Split;
      Bool->Value -= Bigsplit;
      Bit = 1u;
   } else {
      Bool->Range = Split;
      Bit = 0u;
   }
   while (Bool->Range < 0x80u) {
      Bool->Range <<= 1;
      Bool->Value <<= 1;
      Bool->Shifts++;
      Bool->Count--;
      if (Bool->Count == 0u) {
         Bool->Value |= bool_byte(Bool, Bool->Pos);
         Bool->Pos++;
         Bool->Count = 8u;
      }
   }
   return Bit;
}

/* N 位字面量：N 位、高位在前，每位概率 128（等价于 MPP 对 128 概率的专用算
 * 子 vp8hwdDecodeBool128：split = (Range + 1) >> 1 与通用算式同值）。N = 0
 * 时返回 0。 */
uint32_t
vcodec_vp8_bool_literal (VCODEC_VP8_BOOL *Bool, uint32_t N)
{
   uint32_t V = 0u;

   for (uint32_t i = 0; i < N; i++)
      V = (V << 1) | vcodec_vp8_bool_read(Bool, 128u);
   return V;
}

/* N 位有符号数：先读 N 位绝对值，再读一位符号（1 为负）。 */
int32_t
vcodec_vp8_bool_signed (VCODEC_VP8_BOOL *Bool, uint32_t N)
{
   uint32_t V = vcodec_vp8_bool_literal(Bool, N);

   if (vcodec_vp8_bool_read(Bool, 128u))
      return -(int32_t)V;
   return (int32_t)V;
}

/* RFC 6386 第 13.4 节 coeff_update_probs（帧头走读用的常量更新概率），脚本从 rfc6386.txt 抽出，不手改。 */
const uint8_t vcodec_vp8_coeff_update_probs[4][8][3][11] = {
   {
      { { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 176, 246, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 223, 241, 252, 255, 255, 255, 255, 255, 255, 255, 255 }, { 249, 253, 253, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 244, 252, 255, 255, 255, 255, 255, 255, 255, 255 }, { 234, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 253, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 246, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 239, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 254, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 248, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 251, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 251, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 254, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 254, 253, 255, 254, 255, 255, 255, 255, 255, 255 }, { 250, 255, 254, 255, 254, 255, 255, 255, 255, 255, 255 }, { 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
   },
   {
      { { 217, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 225, 252, 241, 253, 255, 255, 254, 255, 255, 255, 255 }, { 234, 250, 241, 250, 253, 255, 253, 254, 255, 255, 255 } },
      { { 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 223, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 238, 253, 254, 254, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 248, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 249, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 253, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 247, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 252, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 253, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 254, 253, 255, 255, 255, 255, 255, 255, 255, 255 }, { 250, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
   },
   {
      { { 186, 251, 250, 255, 255, 255, 255, 255, 255, 255, 255 }, { 234, 251, 244, 254, 255, 255, 255, 255, 255, 255, 255 }, { 251, 251, 243, 253, 254, 255, 254, 255, 255, 255, 255 } },
      { { 255, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 236, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 251, 253, 253, 254, 254, 255, 255, 255, 255, 255, 255 } },
      { { 255, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 254, 254, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 254, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
   },
   {
      { { 248, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 250, 254, 252, 254, 255, 255, 255, 255, 255, 255, 255 }, { 248, 254, 249, 253, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 253, 253, 255, 255, 255, 255, 255, 255, 255, 255 }, { 246, 253, 253, 255, 255, 255, 255, 255, 255, 255, 255 }, { 252, 254, 251, 254, 254, 255, 255, 255, 255, 255, 255 } },
      { { 255, 254, 252, 255, 255, 255, 255, 255, 255, 255, 255 }, { 248, 254, 253, 255, 255, 255, 255, 255, 255, 255, 255 }, { 253, 255, 254, 254, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 251, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 245, 251, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 253, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 251, 253, 255, 255, 255, 255, 255, 255, 255, 255 }, { 252, 253, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 254, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 252, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 249, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 254, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 255, 253, 255, 255, 255, 255, 255, 255, 255, 255 }, { 250, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
      { { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 254, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 }, { 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 } },
   },
};

/* RFC 6386 第 17.2 节 vp8_mv_update_probs（帧头走读用的常量更新概率），脚本与 rfc6386.txt 逐项核过，不手改。 */
const uint8_t vcodec_vp8_mv_update_probs[2][19] = {
   { 237, 246, 253, 253, 254, 254, 254, 254, 254, 254, 254, 254, 254, 254, 250, 250, 252, 254, 254 },
   { 231, 243, 245, 253, 254, 254, 254, 254, 254, 254, 254, 254, 254, 254, 251, 251, 254, 254, 254 },
};

/* 两张表取外部链接并在头里声明（与 vcodec_vdpu121_zigzag 同法）：单测直接核对
 * 项数与抽样项；hdr_parse 按下标遍历，维度不符会读越界，编译期锁住。 */
_Static_assert(sizeof(vcodec_vp8_coeff_update_probs) == 4u * 8u * 3u * 11u, "coefficient update prob table must hold 1056 items");
_Static_assert(sizeof(vcodec_vp8_mv_update_probs) == 2u * 19u, "mv update prob table must hold 38 items");

/* 短名表按下标对齐原因码：POINTER 对 REJ_POINTER，余同。 */
static const char *const vp8_reason[] = {
   "OK",
   "POINTER",
   "FRAME_SHORT",
   "VERSION",
   "START_CODE",
   "PART_SIZE",
   "HDR_OVERRUN",
   "PARTITION",
   "SLICE",
   "SIZE",
   "ALIGN",
   "TAG",
   "DIMENSION",
   "SURFACE",
   "WTAB",
};

/* 拒绝时填出错结构的三个基本项（Code、Field、Value）并回原因码；Err 可省。
 * Reg 与 SubCode 只由写表核对失败（REJ_WTAB）的入口层填。 */
static uint32_t
reject (VCODEC_VP8_ERROR *Err, uint32_t Code, const char *Field, uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 原因码在短名表内时返回表里的串，未知码返回 "?"。 */
const char *
vcodec_vp8_reason_name (uint32_t Code)
{
   if (Code < VCODEC_VP8_REJ_TOTAL)
      return vp8_reason[Code];
   return "?";
}

/*
 * 帧头走读，判定接在 frame_tag 的五步之后：
 *   6. 按 RFC 6386 第 19.2 节的次序走完第一分区的帧头（MPP vp8d_parser.c 的
 *      vp8_header_parser 是同一次序）：关键帧先色彩空间与钳位；分段使能时段
 *      特征与段图概率；滤波类型、档位与锐度；按宏块的滤波差值；DCT 分区数；
 *      量化索引；刷新与符号偏置；1,056 个系数概率更新；跳块标志；帧间帧的
 *      三个模式概率、模式树概率与 38 个运动矢量概率更新。段特征、差值与概
 *      率更新的取值只为走完位流而解，不保存（概率、分段、滤波、量化一律取
 *      DXVA 的值）；保存的只有走读状态与用于比对的滤波、量化、跳块字段。
 *   7. 已移出的位数 s 越出第一分区 → HDR_OVERRUN（解码器预读最多 4 字节，
 *      只按移出数判，不按并入位置判）。
 *   8. 分区大小表越出帧 → PARTITION（partition.table）。
 *   9. 逐个累加分区终点，任一个越出帧 → PARTITION（partition.size）；最后
 *      一个分区到帧尾，长度可以为 0。
 *   10. 成功：填 Hdr 的走读字段与 DCT 分区表（frame_tag 已把 Hdr 清 0，失败
 *       时走读字段保持 0）。
 */
uint32_t
vcodec_vp8_hdr_parse (const uint8_t *Frame, uint32_t Length, VCODEC_VP8_HDR *Hdr,
                      VCODEC_VP8_ERROR *Err)
{
   VCODEC_VP8_BOOL B;
   uint32_t Off[8], Size[8];
   uint32_t I, J, K, M;
   uint32_t FilterType, FilterLevel, Sharpness, MbNoCoeffSkip, YAcQi;
   uint32_t Log2Parts, N, TableEnd, Start;
   uint64_t End;
   uint32_t S, Code;

   if (Err != NULL) {
      Err->Code = VCODEC_VP8_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Reg = 0u;
      Err->SubCode = 0u;
   }

   /* 1～5 步：帧标记与关键帧头，不通过按原码返回（Hdr 此时已清 0）。 */
   Code = vcodec_vp8_frame_tag(Frame, Length, Hdr, Err);
   if (Code != VCODEC_VP8_OK)
      return Code;

   /* 布尔解码器对第一分区初始化，越过分区的字节按 0 读。 */
   vcodec_vp8_bool_init(&B, Frame + Hdr->FirstPartOffset, Hdr->FirstPartSize);

   /* 关键帧先解色彩空间与钳位（第 9.2 节）。 */
   if (Hdr->KeyFrame) {
      vcodec_vp8_bool_literal(&B, 1u);
      vcodec_vp8_bool_literal(&B, 1u);
   }

   /* 分段（第 9.3 节）：段图更新与段特征数据各 1 位标志，段特征数据内先段
    * 模式、四个量化段特征（标志后 7 位带符号）、四个滤波段特征（6 位），
    * 段图更新时再三个树概率（标志后 8 位）。 */
   if (vcodec_vp8_bool_read(&B, 128u)) {
      uint32_t MapUpdate = vcodec_vp8_bool_read(&B, 128u);
      uint32_t DataUpdate = vcodec_vp8_bool_read(&B, 128u);

      if (DataUpdate) {
         vcodec_vp8_bool_read(&B, 128u);               /* segment_feature_mode */
         for (I = 0u; I < 4u; I++)
            if (vcodec_vp8_bool_read(&B, 128u))
               vcodec_vp8_bool_signed(&B, 7u);
         for (I = 0u; I < 4u; I++)
            if (vcodec_vp8_bool_read(&B, 128u))
               vcodec_vp8_bool_signed(&B, 6u);
      }
      if (MapUpdate)
         for (I = 0u; I < 3u; I++)
            if (vcodec_vp8_bool_read(&B, 128u))
               vcodec_vp8_bool_literal(&B, 8u);
   }

   /* 滤波类型、档位与锐度（第 9.4 节）。 */
   FilterType = vcodec_vp8_bool_read(&B, 128u);
   FilterLevel = vcodec_vp8_bool_literal(&B, 6u);
   Sharpness = vcodec_vp8_bool_literal(&B, 3u);

   /* 按宏块的滤波差值（第 9.4 节末）：使能后读更新标志，更新时参考四组、
    * 模式四组（各标志后 6 位带符号）。 */
   if (vcodec_vp8_bool_read(&B, 128u)) {
      if (vcodec_vp8_bool_read(&B, 128u)) {
         for (I = 0u; I < 8u; I++)
            if (vcodec_vp8_bool_read(&B, 128u))
               vcodec_vp8_bool_signed(&B, 6u);
      }
   }

   /* DCT 分区个数的以 2 为底对数（第 9.5 节，2 位取 0～3）。 */
   Log2Parts = vcodec_vp8_bool_literal(&B, 2u);

   /* 量化索引（第 9.6 节）：基值 7 位必读，五个差值各有 1 位标志（4 位带符
    * 号），次序 ydc、y2dc、y2ac、uvdc、uvac。 */
   YAcQi = vcodec_vp8_bool_literal(&B, 7u);
   for (I = 0u; I < 5u; I++)
      if (vcodec_vp8_bool_read(&B, 128u))
         vcodec_vp8_bool_signed(&B, 4u);

   /* 刷新与符号偏置（第 9.7～9.8 节）：关键帧只有 refresh_entropy_probs；
    * 帧间帧刷新标志为 0 时才读 2 位拷贝项。 */
   if (Hdr->KeyFrame) {
      vcodec_vp8_bool_read(&B, 128u);
   } else {
      uint32_t RefreshGf = vcodec_vp8_bool_read(&B, 128u);
      uint32_t RefreshAf = vcodec_vp8_bool_read(&B, 128u);

      if (RefreshGf == 0u)
         vcodec_vp8_bool_literal(&B, 2u);
      if (RefreshAf == 0u)
         vcodec_vp8_bool_literal(&B, 2u);
      vcodec_vp8_bool_read(&B, 128u);                 /* sign_bias_golden */
      vcodec_vp8_bool_read(&B, 128u);                 /* sign_bias_alternate */
      vcodec_vp8_bool_read(&B, 128u);                 /* refresh_entropy_probs */
      vcodec_vp8_bool_read(&B, 128u);                 /* refresh_last */
   }

   /* 1,056 个系数概率更新（第 9.9、13.4 节）：以常量表对应项读标志，为 1 再
    * 读 8 位新概率。 */
   for (I = 0u; I < 4u; I++)
      for (J = 0u; J < 8u; J++)
         for (K = 0u; K < 3u; K++)
            for (M = 0u; M < 11u; M++)
               if (vcodec_vp8_bool_read(&B, vcodec_vp8_coeff_update_probs[I][J][K][M]))
                  vcodec_vp8_bool_literal(&B, 8u);

   /* 跳块标志与 prob_skip_false（第 9.9 节）。 */
   MbNoCoeffSkip = vcodec_vp8_bool_read(&B, 128u);
   if (MbNoCoeffSkip)
      vcodec_vp8_bool_literal(&B, 8u);

   /* 帧间帧余下的帧头（第 9.10、17.2 节）：三个模式概率、两个模式树概率段、
    * 38 个运动矢量概率更新（以常量表对应项读标志，为 1 再读 7 位）。 */
   if (!Hdr->KeyFrame) {
      vcodec_vp8_bool_literal(&B, 8u);                /* prob_intra */
      vcodec_vp8_bool_literal(&B, 8u);                /* prob_last */
      vcodec_vp8_bool_literal(&B, 8u);                /* prob_gf */
      if (vcodec_vp8_bool_read(&B, 128u))
         for (I = 0u; I < 4u; I++)
            vcodec_vp8_bool_literal(&B, 8u);
      if (vcodec_vp8_bool_read(&B, 128u))
         for (I = 0u; I < 3u; I++)
            vcodec_vp8_bool_literal(&B, 8u);
      for (I = 0u; I < 2u; I++)
         for (J = 0u; J < 19u; J++)
            if (vcodec_vp8_bool_read(&B, vcodec_vp8_mv_update_probs[I][J]))
               vcodec_vp8_bool_literal(&B, 7u);
   }

   /* 6. 已移出的位数越出第一分区：帧头不完整（64 位算，防乘法回绕）。 */
   S = B.Shifts;
   if ((uint64_t)S > (uint64_t)Hdr->FirstPartSize * 8u)
      return reject(Err, VCODEC_VP8_REJ_HDR_OVERRUN, "first_partition.bits", S);

   /* 7. 分区大小表（n−1 项、每项 3 字节小端）自第一分区终点起，越出帧拒绝。 */
   N = 1u << Log2Parts;
   TableEnd = Hdr->FirstPartOffset + Hdr->FirstPartSize + 3u * (N - 1u);
   if ((uint64_t)TableEnd > (uint64_t)Length)
      return reject(Err, VCODEC_VP8_REJ_PARTITION, "partition.table", TableEnd);

   /* 8. 分区 0 起于大小表之后，i 起于前一分区终点；终点越出帧拒绝（64 位算，
    * 防加法回绕）。最后一个分区到帧尾，长度可以为 0。 */
   Start = TableEnd;
   for (I = 0u; I + 1u < N; I++) {
      uint32_t T = Hdr->FirstPartOffset + Hdr->FirstPartSize + 3u * I;

      Off[I] = Start;
      Size[I] = (uint32_t)Frame[T] | ((uint32_t)Frame[T + 1u] << 8) |
                ((uint32_t)Frame[T + 2u] << 16);
      End = (uint64_t)Start + (uint64_t)Size[I];
      if (End > (uint64_t)Length)
         return reject(Err, VCODEC_VP8_REJ_PARTITION, "partition.size",
                       (uint32_t)End);
      Start = (uint32_t)End;
   }
   Off[N - 1u] = Start;
   Size[N - 1u] = Length - Start;

   /* 9. 成功：填走读字段与 DCT 分区表。 */
   Hdr->HeaderBits = S;
   Hdr->BoolValue = (B.Value >> 24) & 0xFFu;
   Hdr->BoolRange = B.Range & 0xFFu;
   Hdr->CtrlBit = Hdr->FirstPartOffset * 8u + S + 8u;
   Hdr->Log2Parts = Log2Parts;
   Hdr->PartCount = N;
   for (I = 0u; I < N; I++) {
      Hdr->PartOffset[I] = Off[I];
      Hdr->PartSize[I] = Size[I];
   }
   Hdr->FilterType = FilterType;
   Hdr->FilterLevel = FilterLevel;
   Hdr->Sharpness = Sharpness;
   Hdr->MbNoCoeffSkip = MbNoCoeffSkip;
   Hdr->YAcQi = YAcQi;
   return VCODEC_VP8_OK;
}

/*
 * 解帧标记与关键帧头，判定次序：
 *   1. Length < 3 → FRAME_SHORT（帧长连 3 字节标记都放不下）。
 *   2. 解 3 字节小端标记：KeyFrame = !(tag & 1)（0 型是关键帧）、Version =
 *      (tag >> 1) & 7、ShowFrame = (tag >> 4) & 1、FirstPartSize = tag >> 5；
 *      Version 大于 3 → VERSION（RFC 6386 只定义 0～3 四种档次）。
 *   3. 关键帧再解标记后的 7 字节：Length < 10 → FRAME_SHORT；起始码不是
 *      9D 01 2A → START_CODE（Value 取实际的三字节，便于对出是哪一位错）；
 *      宽高各取 2 字节小端，低 14 位是尺寸、高 2 位是缩放；FirstPartOffset
 *      = 10。帧间帧 FirstPartOffset = 3。
 *   4. FirstPartSize 为 0 或 FirstPartOffset + FirstPartSize 越出帧 →
 *      PART_SIZE（第一分区放不下，后面的分区大小表也没有着落）。
 *   5. 成功：Hdr 填帧标记、尺寸（帧间帧的尺寸字段保持 0）与 FirstPartOffset，
 *      走读字段全部清 0（hdr_parse 接着填）。
 * Frame 只在 Length 不小于 3 时解引用（更短的帧在第 1 步就拒绝）；Hdr 为
 * NULL 时只核对不填。
 */
uint32_t
vcodec_vp8_frame_tag (const uint8_t *Frame, uint32_t Length, VCODEC_VP8_HDR *Hdr,
                      VCODEC_VP8_ERROR *Err)
{
   uint32_t Tag, KeyFrame, Version, ShowFrame, FirstPartSize;
   uint32_t Width, Height, HorizScale, VertScale, FirstPartOffset;

   if (Err != NULL) {
      Err->Code = VCODEC_VP8_OK;
      Err->Field = NULL;
      Err->Value = 0u;
      Err->Reg = 0u;
      Err->SubCode = 0u;
   }
   if (Hdr != NULL)
      memset(Hdr, 0, sizeof(*Hdr));

   /* 1. 帧长下限：3 字节标记。 */
   if (Length < 3u)
      return reject(Err, VCODEC_VP8_REJ_FRAME_SHORT, "frame.length", Length);

   /* 2. 帧标记与版本号。 */
   Tag = (uint32_t)Frame[0] | ((uint32_t)Frame[1] << 8) | ((uint32_t)Frame[2] << 16);
   KeyFrame = !(Tag & 1u);
   Version = (Tag >> 1) & 7u;
   ShowFrame = (Tag >> 4) & 1u;
   FirstPartSize = Tag >> 5;
   if (Version > 3u)
      return reject(Err, VCODEC_VP8_REJ_VERSION, "frame_tag.version", Version);

   /* 3. 关键帧的起始码、宽高与缩放；帧间帧只有 3 字节标记。 */
   if (KeyFrame) {
      if (Length < 10u)
         return reject(Err, VCODEC_VP8_REJ_FRAME_SHORT, "frame.length", Length);
      if (Frame[3] != 0x9Du || Frame[4] != 0x01u || Frame[5] != 0x2Au)
         return reject(Err, VCODEC_VP8_REJ_START_CODE, "frame.start_code",
                       ((uint32_t)Frame[3] << 16) | ((uint32_t)Frame[4] << 8) |
                       (uint32_t)Frame[5]);
      Width = (uint32_t)Frame[6] | ((uint32_t)Frame[7] << 8);
      HorizScale = Width >> 14;
      Width &= 0x3FFFu;
      Height = (uint32_t)Frame[8] | ((uint32_t)Frame[9] << 8);
      VertScale = Height >> 14;
      Height &= 0x3FFFu;
      FirstPartOffset = 10u;
   } else {
      Width = 0u;
      Height = 0u;
      HorizScale = 0u;
      VertScale = 0u;
      FirstPartOffset = 3u;
   }

   /* 4. 第一分区长度：为 0 或越出帧都拒绝（64 位算，防加法回绕）。 */
   if (FirstPartSize == 0u ||
       (uint64_t)FirstPartOffset + (uint64_t)FirstPartSize > (uint64_t)Length)
      return reject(Err, VCODEC_VP8_REJ_PART_SIZE, "frame_tag.first_part_size",
                    FirstPartSize);

   /* 5. 成功：填帧标记与尺寸，走读字段保持入口的清 0。 */
   if (Hdr != NULL) {
      Hdr->KeyFrame = KeyFrame;
      Hdr->Version = Version;
      Hdr->ShowFrame = ShowFrame;
      Hdr->FirstPartSize = FirstPartSize;
      Hdr->Width = Width;
      Hdr->Height = Height;
      Hdr->HorizScale = HorizScale;
      Hdr->VertScale = VertScale;
      Hdr->FirstPartOffset = FirstPartOffset;
   }
   return VCODEC_VP8_OK;
}
