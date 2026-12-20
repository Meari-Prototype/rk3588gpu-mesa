/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-JPEG

/*
 * VEPU121 JPEG 编码的质量换算与 JFIF 头：质量换量化表、量化表的 16 个寄存器
 * 字、头长计算与头的写出。
 *
 * 质量换算用 IJG 公式，与主线 hantro_jpeg.c 的 jpeg_set_quality、MPP
 * hal_jpege_hdr.c 的 qfactor_to_qf_table 相同。头的次序照主线 hantro_jpeg.c
 * 的头模板（SOI、APP0、一段 DQT 两张表、SOF0、DHT、COM、SOS），DRI 的位置照
 * MPP hal_jpege_hdr.c 的 write_jpeg_RestartInterval（SOF0 之后、DHT 之前）。
 * 头由库写进输出缓冲的开头并用 COM 段补到 8 字节的倍数，硬件从紧接头的 8 字
 * 节对齐地址写熵编码段（主线 rockchip_vpu2_jpeg_enc_set_buffers 的输出地址 =
 * 缓冲 + 头长，同一做法），因此 0x0CC、0x0D0 与 0x0F0 的起始位偏移都写 0，
 * 分段与不分段同一写法，不走 MPP 的"头余字节"路径。
 *
 * 约束照 venc_wtab.h 的头注释：纯 C，只包含标准头、本目录的头与 driver/ 的
 * 共享头；不分配内存、不写日志、没有全局可写状态。
 */

#include <stddef.h>
#include <stdint.h>

#include "venc_jpeg.h"

/*
 * JFIF APP0 段：段长 0x10、标识 JFIF\0、版本 1.01、单位 0（无单位）、密度
 * 1:1、无缩略图。
 */
static const uint8_t hdr_app0[18] = {
   0xFFu, 0xE0u, 0x00u, 0x10u, 0x4Au, 0x46u, 0x49u, 0x46u, 0x00u,
   0x01u, 0x01u, 0x00u, 0x00u, 0x01u, 0x00u, 0x01u, 0x00u, 0x00u,
};

/*
 * SOS 段：三个分量（Y 用 DC/AC 表 0，Cb、Cr 用表 1）、Ss 0、Se 63、Ah/Al 0。
 */
static const uint8_t hdr_sos[14] = {
   0xFFu, 0xDAu, 0x00u, 0x0Cu, 0x03u, 0x01u, 0x00u, 0x02u, 0x11u,
   0x03u, 0x11u, 0x00u, 0x3Fu, 0x00u,
};

/*
 * COM 补齐的字节数：p = (-Len) mod 8；p 在 1～3 时加 8。按 FF FE、两字节长度
 * 域、其余为数据字节的写法，段最短 4 字节（长度域最小 2），补 1～3 字节装不
 * 下。
 */
static uint32_t
com_pad (uint32_t Len)
{
   uint32_t p = (8u - (Len & 7u)) & 7u;

   if (p != 0u && p < 4u)
      p += 8u;
   return p;
}

/* 写一个 DHT 段：FF C4、两字节长度（含长度域自身、不含标记）、一字节 Tc/Th、
 * 16 字节 BITS、HUFFVAL，返回新的偏移。 */
static uint32_t
put_dht (uint8_t *Out, uint32_t Off, uint8_t TcTh, const uint8_t *Bits,
         const uint8_t *Vals, uint32_t NVals)
{
   uint32_t Len = 2u + 1u + 16u + NVals;
   uint32_t i;

   Out[Off] = 0xFFu;
   Out[Off + 1u] = 0xC4u;
   Out[Off + 2u] = (uint8_t)(Len >> 8);
   Out[Off + 3u] = (uint8_t)(Len & 0xFFu);
   Out[Off + 4u] = TcTh;
   Off += 5u;
   for (i = 0; i < 16u; i++)
      Out[Off + i] = Bits[i];
   Off += 16u;
   for (i = 0; i < NVals; i++)
      Out[Off + i] = Vals[i];
   return Off + NVals;
}

/* 写 COM 补齐段：FF FE、两字节长度域（p - 2）、p - 4 个 0 数据字节，返回新
 * 的偏移；p 为 0 时不写。 */
static uint32_t
put_com (uint8_t *Out, uint32_t Off, uint32_t p)
{
   uint32_t i;

   if (p == 0u)
      return Off;
   Out[Off] = 0xFFu;
   Out[Off + 1u] = 0xFEu;
   Out[Off + 2u] = (uint8_t)((p - 2u) >> 8);
   Out[Off + 3u] = (uint8_t)((p - 2u) & 0xFFu);
   for (i = 0; i < p - 4u; i++)
      Out[Off + 4u + i] = 0u;
   return Off + p;
}

void
venc_jpeg_qtable (const uint8_t Base[64], uint32_t Quality, uint8_t Out[64])
{
   uint32_t Scale;
   uint32_t i;

   /* 质量的越界按边界值算；配置的核对与拒绝在 venc_jpeg_plan 里做。 */
   if (Quality < 1u)
      Quality = 1u;
   if (Quality > 100u)
      Quality = 100u;

   /* IJG 的非线性换算：Quality < 50 用 5000 / Quality，其余用 200 - 2 ×
    * Quality（整数除）。 */
   Scale = (Quality < 50u) ? 5000u / Quality : 200u - 2u * Quality;

   for (i = 0; i < 64u; i++) {
      uint32_t Q = (Base[i] * Scale + 50u) / 100u;

      /* 一项的取值域是 1～255：基准表里没有 0，但调用方给的表可能有，换算出
       * 0 会编出非法的码流。 */
      if (Q < 1u)
         Q = 1u;
      if (Q > 255u)
         Q = 255u;
      Out[i] = (uint8_t)Q;
   }
}

void
venc_jpeg_qtab_regs (const uint8_t Q[64], uint32_t R[16])
{
   uint32_t i;

   /* 每个字装 4 项、首项在高字节，项的装填次序按 venc_jpeg_hw_reorder。主线
    * 的 rockchip_vpu2_jpeg_enc_set_qtable 把重排后的表按大端 32 位字写入并注
    * 明量化表寄存器必须成块连续写；写表按偏移升序发出，满足。 */
   for (i = 0; i < 16u; i++) {
      R[i] = ((uint32_t)Q[venc_jpeg_hw_reorder[4u * i + 0u]] << 24) |
             ((uint32_t)Q[venc_jpeg_hw_reorder[4u * i + 1u]] << 16) |
             ((uint32_t)Q[venc_jpeg_hw_reorder[4u * i + 2u]] << 8) |
              (uint32_t)Q[venc_jpeg_hw_reorder[4u * i + 3u]];
   }
}

uint32_t
venc_jpeg_header_size (uint32_t Flags, uint32_t Dri)
{
   /* 不含 APP0 与 DRI 的部分：SOI 2 + DQT 134 + SOF0 19 + 四个 DHT 432 +
    * SOS 14 = 601 字节。 */
   uint32_t Len = 2u + 134u + 19u + 432u + 14u;

   if (!(Flags & VENC_JPEG_F_NO_APP0))
      Len += 18u;
   if (Dri != 0u)
      Len += 6u;
   return Len + com_pad(Len);
}

uint32_t
venc_jpeg_header (const VENC_JPEG_CFG *Cfg, const VENC_JPEG_PLAN *Plan,
                  uint8_t *Out, uint32_t Cap)
{
   uint32_t HdrSize;
   uint32_t We, He;
   uint32_t Off = 0u;
   uint32_t i;

   /* 计划与头必须出自同一组参数：先核计划里的头长与按 Flags、Dri 算出的一
    * 致，再核缓冲装得下；任一不符返回 0，一字节都不写，调用方不会把半个头交
    * 给硬件。 */
   if (Cfg == NULL || Plan == NULL || Out == NULL)
      return 0u;
   HdrSize = venc_jpeg_header_size(Cfg->Flags, Plan->Dri);
   if (Plan->HdrSize != HdrSize || Cap < HdrSize)
      return 0u;

   /* 头里 SOF0 的宽高按编码方向：旋转 90°/270° 时宽高互换，照 MPP 单核路径
    * hal_jpege_vepu2_gen_regs 先交换宽高再算其余。 */
   if (Cfg->Rotation == 90u || Cfg->Rotation == 270u) {
      We = Cfg->Height;
      He = Cfg->Width;
   } else {
      We = Cfg->Width;
      He = Cfg->Height;
   }

   /* SOI。 */
   Out[Off] = 0xFFu;
   Out[Off + 1u] = 0xD8u;
   Off += 2u;

   /* APP0（JFIF 1.01、单位 0、密度 1:1、无缩略图）；标志关掉时不写。 */
   if (!(Cfg->Flags & VENC_JPEG_F_NO_APP0)) {
      for (i = 0; i < 18u; i++)
         Out[Off + i] = hdr_app0[i];
      Off += 18u;
   }

   /* 一段 DQT 两张表：FF DB、段长 0x84、Pq/Tq 各 4 位（0 号亮度、1 号色度）、
    * 各 64 项按 venc_jpeg_zigzag 换成 Z 字形次序（MPP write_jpeg_dqt_header
    * 取 qtable[zigzag[i]]，主线模板同一段装两张表）。 */
   Out[Off] = 0xFFu;
   Out[Off + 1u] = 0xDBu;
   Out[Off + 2u] = 0x00u;
   Out[Off + 3u] = 0x84u;
   Out[Off + 4u] = 0x00u;
   Off += 5u;
   for (i = 0; i < 64u; i++)
      Out[Off + i] = Plan->QtabY[venc_jpeg_zigzag[i]];
   Off += 64u;
   Out[Off] = 0x01u;
   Off += 1u;
   for (i = 0; i < 64u; i++)
      Out[Off + i] = Plan->QtabC[venc_jpeg_zigzag[i]];
   Off += 64u;

   /* SOF0：段长 0x11、8 位、编码方向的高 2 字节与宽 2 字节、三个分量（Y 采
    * 样 0x22 用表 0，Cb、Cr 采样 0x11 用表 1）。 */
   Out[Off] = 0xFFu;
   Out[Off + 1u] = 0xC0u;
   Out[Off + 2u] = 0x00u;
   Out[Off + 3u] = 0x11u;
   Out[Off + 4u] = 0x08u;
   Out[Off + 5u] = (uint8_t)(He >> 8);
   Out[Off + 6u] = (uint8_t)(He & 0xFFu);
   Out[Off + 7u] = (uint8_t)(We >> 8);
   Out[Off + 8u] = (uint8_t)(We & 0xFFu);
   Out[Off + 9u] = 0x03u;
   Out[Off + 10u] = 0x01u;
   Out[Off + 11u] = 0x22u;
   Out[Off + 12u] = 0x00u;
   Out[Off + 13u] = 0x02u;
   Out[Off + 14u] = 0x11u;
   Out[Off + 15u] = 0x01u;
   Out[Off + 16u] = 0x03u;
   Out[Off + 17u] = 0x11u;
   Out[Off + 18u] = 0x01u;
   Off += 19u;

   /* DRI：分段时写在 SOF0 与 DHT 之间（MPP write_jpeg_RestartInterval）。 */
   if (Plan->Dri != 0u) {
      Out[Off] = 0xFFu;
      Out[Off + 1u] = 0xDDu;
      Out[Off + 2u] = 0x00u;
      Out[Off + 3u] = 0x04u;
      Out[Off + 4u] = (uint8_t)(Plan->Dri >> 8);
      Out[Off + 5u] = (uint8_t)(Plan->Dri & 0xFFu);
      Off += 6u;
   }

   /* 四个 DHT 段：亮度 DC（Tc/Th 0x00）、亮度 AC（0x10）、色度 DC（0x01）、
    * 色度 AC（0x11），次序与 MPP write_jpeg_dht_header 相同。 */
   Off = put_dht(Out, Off, 0x00u, venc_jpeg_dc_l_bits, venc_jpeg_dc_l_vals,
                 12u);
   Off = put_dht(Out, Off, 0x10u, venc_jpeg_ac_l_bits, venc_jpeg_ac_l_vals,
                 162u);
   Off = put_dht(Out, Off, 0x01u, venc_jpeg_dc_c_bits, venc_jpeg_dc_c_vals,
                 12u);
   Off = put_dht(Out, Off, 0x11u, venc_jpeg_ac_c_bits, venc_jpeg_ac_c_vals,
                 162u);

   /* COM 补齐到 8 字节的倍数：补齐量按含末尾 14 字节 SOS 的总长算，使熵编码
    * 段的起点（紧接 SOS）8 字节对齐（主线头模板的注释：SOS 段的载荷直接交给
    * 硬件写）。 */
   Off = put_com(Out, Off, com_pad(Off + 14u));

   /* SOS。 */
   for (i = 0; i < 14u; i++)
      Out[Off + i] = hdr_sos[i];
   Off += 14u;

   return Off;
}
