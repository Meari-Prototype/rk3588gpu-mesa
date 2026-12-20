/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * AV1 默认 CDF 的主机单测。
 *
 * 核对五件事：
 *   - 硬件布局的大小与偏移：主表 12,256 字节、MV 组 138 字节，MV 区在主表内
 *     偏移 2,192；若干数据表的几个字段偏移。
 *   - base_q_idx 的档：四档的边界（20、21、60、61、120、121）与越界值。
 *   - 四个档各组装一份整表，分别核对整表的 CRC32；同一档的不同 base_q_idx
 *     得到逐字节相同的结果。
 *   - 若干数据表的首项与末行填充；保留区全 0。
 *   - 默认 MV 组与 intrabc 组逐字节相同，首项与参照值相同。
 *   - 每参考帧 CDF 的 prepare 与 finish：帧类型 0～3 与 primary_ref_frame 0～7
 *     的全部组合、两种 disable_frame_end_update_cdf、四个 base_q_idx 档、默认
 *     intrabc 组与源为空。源副本与输出表中另改几个概率，用来认出每一步取的是
 *     主表、普通 MV 组还是 intrabc 组。
 *
 * 期望值取自生成的数据文件（主线 BSD-2 的默认表），换表或改布局时要重算。
 * 文档：VID-REG-AV1
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vcodec_av1.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 与 zlib 的 CRC32 相同的多项式与初值，逐字节算整表。 */
static uint32_t
crc32_bytes (const void *data, size_t size)
{
   const uint8_t *p = data;
   uint32_t crc = 0xFFFFFFFFu;
   size_t i;
   int bit;

   for (i = 0; i < size; i++) {
      crc ^= p[i];
      for (bit = 0; bit < 8; bit++)
         crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
   }
   return crc ^ 0xFFFFFFFFu;
}

static void
test_sizes (void)
{
   CHECK(sizeof(VCODEC_AV1_MV_CDF) == VCODEC_AV1_CDF_MV_SIZE,
         "MV group is %zu bytes, want %u", sizeof(VCODEC_AV1_MV_CDF),
         VCODEC_AV1_CDF_MV_SIZE);
   CHECK(sizeof(VCODEC_AV1_CDF_MAIN) == VCODEC_AV1_CDF_MAIN_SIZE,
         "main table is %zu bytes, want %u", sizeof(VCODEC_AV1_CDF_MAIN),
         VCODEC_AV1_CDF_MAIN_SIZE);
   CHECK(offsetof(VCODEC_AV1_CDF_MAIN, Mv) == VCODEC_AV1_CDF_MV_OFFSET,
         "MV area is at %zu, want %u", offsetof(VCODEC_AV1_CDF_MAIN, Mv),
         VCODEC_AV1_CDF_MV_OFFSET);
   CHECK(offsetof(VCODEC_AV1_CDF_MAIN, Partition) == 0,
         "partition at %zu", offsetof(VCODEC_AV1_CDF_MAIN, Partition));
   CHECK(offsetof(VCODEC_AV1_CDF_MAIN, KfYMode) == (size_t)416,
         "key frame y mode at %zu, want 416",
         offsetof(VCODEC_AV1_CDF_MAIN, KfYMode));
   CHECK(offsetof(VCODEC_AV1_CDF_MAIN, UvMode) == (size_t)1300,
         "uv mode at %zu, want 1300",
         offsetof(VCODEC_AV1_CDF_MAIN, UvMode));
   CHECK(offsetof(VCODEC_AV1_CDF_MAIN, Obmc) == (size_t)2330,
         "obmc at %zu, want 2330",
         offsetof(VCODEC_AV1_CDF_MAIN, Obmc));
   CHECK(offsetof(VCODEC_AV1_CDF_MAIN, TxbSkip) == (size_t)6144,
         "txb skip at %zu, want 6144",
         offsetof(VCODEC_AV1_CDF_MAIN, TxbSkip));
   CHECK(offsetof(VCODEC_AV1_CDF_MAIN, CoeffBase) == (size_t)7168,
         "coeff base at %zu, want 7168",
         offsetof(VCODEC_AV1_CDF_MAIN, CoeffBase));
   CHECK(offsetof(VCODEC_AV1_CDF_MAIN, CoeffBr) == (size_t)10544,
         "coeff br at %zu, want 10544",
         offsetof(VCODEC_AV1_CDF_MAIN, CoeffBr));
   CHECK(VCODEC_AV1_CDF_COPY_MV_OFFSET == VCODEC_AV1_CDF_MAIN_SIZE,
         "normal MV group at %u, want %u", VCODEC_AV1_CDF_COPY_MV_OFFSET,
         VCODEC_AV1_CDF_MAIN_SIZE);
   CHECK(VCODEC_AV1_CDF_COPY_INTRABC_OFFSET ==
         (VCODEC_AV1_CDF_COPY_MV_OFFSET + VCODEC_AV1_CDF_MV_SIZE),
         "intrabc group at %u", VCODEC_AV1_CDF_COPY_INTRABC_OFFSET);
   CHECK(VCODEC_AV1_CDF_COPY_DATA_SIZE ==
         (VCODEC_AV1_CDF_COPY_INTRABC_OFFSET + VCODEC_AV1_CDF_MV_SIZE),
         "copy data size is %u", VCODEC_AV1_CDF_COPY_DATA_SIZE);
   CHECK(VCODEC_AV1_CDF_COPY_SIZE >= VCODEC_AV1_CDF_COPY_DATA_SIZE,
         "copy allocation is %u", VCODEC_AV1_CDF_COPY_SIZE);
}

static void
test_q_ctx (void)
{
   uint32_t q;

   CHECK(vcodec_av1_cdf_q_ctx(0) == 0, "q ctx 0");
   CHECK(vcodec_av1_cdf_q_ctx(20) == 0, "q ctx 20");
   CHECK(vcodec_av1_cdf_q_ctx(21) == 1, "q ctx 21");
   CHECK(vcodec_av1_cdf_q_ctx(60) == 1, "q ctx 60");
   CHECK(vcodec_av1_cdf_q_ctx(61) == 2, "q ctx 61");
   CHECK(vcodec_av1_cdf_q_ctx(120) == 2, "q ctx 120");
   CHECK(vcodec_av1_cdf_q_ctx(121) == 3, "q ctx 121");
   CHECK(vcodec_av1_cdf_q_ctx(255) == 3, "q ctx 255");
   for (q = 0; q < 256; q++) {
      uint32_t want = q <= 20 ? 0 : q <= 60 ? 1 : q <= 120 ? 2 : 3;
      CHECK(vcodec_av1_cdf_q_ctx(q) == want, "q ctx %u", q);
   }
}

/*
 * 四个档的整表 CRC32。表由 vcodec_av1_cdf_default_main 组装，CRC 覆盖整份
 * 12,256 字节（含保留区的 0 与各行的填充 0）。
 */
static const uint32_t expected_crc[VCODEC_AV1_CDF_Q_CTX_COUNT] = {
   0x5DADA8ABu,   /* base_q_idx 0～20 */
   0x3BC021E7u,   /* 21～60 */
   0x4E99BD38u,   /* 61～120 */
   0xB2E94B37u,   /* 121～255 */
};

static void
test_default_images (void)
{
   static const uint32_t base[VCODEC_AV1_CDF_Q_CTX_COUNT] = { 0, 40, 100, 255 };
   /* 四个档各一个首项：txb_skip、eob_extra、coeff_base、coeff_br、eob16。 */
   static const uint16_t txb_skip_first[4] = { 919, 2397, 3154, 5881 };
   static const uint16_t eob_extra_first[4] = { 15807, 15297, 13785, 12591 };
   static const uint16_t coeff_base_first[4] = { 28734, 26727, 23872, 25706 };
   static const uint16_t coeff_br_first[4] = { 18470, 17773, 16630, 14453 };
   static const uint16_t eob16_first[4] = { 31928, 30643, 28752, 26060 };
   VCODEC_AV1_CDF_MAIN table;
   VCODEC_AV1_CDF_MAIN again;
   uint32_t q;

   for (q = 0; q < VCODEC_AV1_CDF_Q_CTX_COUNT; q++) {
      vcodec_av1_cdf_default_main(base[q], &table);
      CHECK(crc32_bytes(&table, sizeof(table)) == expected_crc[q],
            "whole table crc q%u is 0x%08X, want 0x%08X", q,
            crc32_bytes(&table, sizeof(table)), expected_crc[q]);
      CHECK(table.TxbSkip[0][0][0] == txb_skip_first[q],
            "txb skip first q%u is %u", q, table.TxbSkip[0][0][0]);
      CHECK(table.EobExtra[0][0][0][0] == eob_extra_first[q],
            "eob extra first q%u is %u", q, table.EobExtra[0][0][0][0]);
      CHECK(table.CoeffBase[0][0][0][0] == coeff_base_first[q],
            "coeff base first q%u is %u", q, table.CoeffBase[0][0][0][0]);
      CHECK(table.CoeffBr[0][0][0][0] == coeff_br_first[q],
            "coeff br first q%u is %u", q, table.CoeffBr[0][0][0][0]);
      CHECK(table.EobFlag16[0][0][0] == eob16_first[q],
            "eob16 first q%u is %u", q, table.EobFlag16[0][0][0]);
      CHECK(table.DcSign[0][0][0] == 16768,
            "dc sign first q%u is %u", q, table.DcSign[0][0][0]);
   }

   /* 同一档的两个 base_q_idx 逐字节相同。 */
   vcodec_av1_cdf_default_main(0, &table);
   vcodec_av1_cdf_default_main(20, &again);
   CHECK(memcmp(&table, &again, sizeof(table)) == 0, "q ctx 0 is stable");

   /* 与档无关的表：首项与参照值相同，四档相同。 */
   for (q = 0; q < VCODEC_AV1_CDF_Q_CTX_COUNT; q++) {
      vcodec_av1_cdf_default_main(base[q], &table);
      CHECK(table.Partition[0][0] == 13636,
            "partition first q%u is %u", q, table.Partition[0][0]);
      CHECK(table.KfYMode[0][0][0] == 17180,
            "key frame y mode first q%u is %u", q, table.KfYMode[0][0][0]);
      CHECK(table.UvMode[0][0][0] == 10137,
            "uv mode first q%u is %u", q, table.UvMode[0][0][0]);
      CHECK(table.TxTypeIntra0[0][0][0] == 31233,
            "intra tx type first q%u is %u", q, table.TxTypeIntra0[0][0][0]);
      CHECK(table.PaletteYColorIndex[0][0] == 4058 &&
            table.PaletteYColorIndex[0][1] == 11079,
            "palette y color first q%u", q);
      CHECK(table.Mv.Joint[0] == 28672 && table.Mv.Joint[1] == 21504 &&
            table.Mv.Joint[2] == 13440, "mv joint q%u", q);
      CHECK(table.Mv.Sign[0] == 16384 && table.Mv.Sign[1] == 16384,
            "mv sign q%u", q);
      CHECK(table.Mv.Bits[0][0] == 15360 && table.Mv.Bits[0][1] == 14848,
            "mv bits q%u", q);
   }

   /* 色板颜色索引最后一行的 4 个填充 0。 */
   CHECK(table.PaletteYColorIndex[17][0] == 1122 &&
         table.PaletteYColorIndex[17][4] == 0 &&
         table.PaletteYColorIndex[17][5] == 0 &&
         table.PaletteYColorIndex[17][6] == 0 &&
         table.PaletteYColorIndex[17][7] == 0,
         "palette y color last row");
}

static void
test_mv_groups (void)
{
   VCODEC_AV1_MV_CDF normal;
   VCODEC_AV1_MV_CDF intrabc;
   VCODEC_AV1_CDF_MAIN table;

   vcodec_av1_cdf_default_mv(&normal);
   vcodec_av1_cdf_default_intrabc(&intrabc);
   CHECK(memcmp(&normal, &intrabc, sizeof(normal)) == 0,
         "default normal and intrabc MV groups must be equal");
   CHECK(sizeof(normal) == (size_t)138,
         "MV group is %zu bytes", sizeof(normal));
   CHECK(normal.Joint[0] == 28672 && normal.Class[0][0] == 4096 &&
         normal.Class0Fp[0][0][0] == 16384 && normal.Fp[0][0] == 24576,
         "MV group first values");
   CHECK(normal.Bits[0][9] == 2048,
         "mv bits last is %u", normal.Bits[0][9]);

   /* 主表的 MV 区就是默认的普通组。 */
   vcodec_av1_cdf_default_main(0, &table);
   CHECK(memcmp(&normal, &table.Mv, sizeof(normal)) == 0,
         "default main table must contain the default MV group");
}

static void
test_zero_fill (void)
{
   VCODEC_AV1_CDF_MAIN table;
   uint32_t i;

   vcodec_av1_cdf_default_main(0, &table);
   for (i = 0; i < 14; i++)
      CHECK(table.Reserved0[i] == 0, "reserved0[%u]", i);
   for (i = 0; i < 5; i++)
      CHECK(table.Reserved1[i] == 0, "reserved1[%u]", i);
   for (i = 0; i < 2; i++)
      CHECK(table.Reserved2[i] == 0, "reserved2[%u]", i);
   for (i = 0; i < 16; i++)
      CHECK(table.Reserved3[i] == 0, "reserved3[%u]", i);
}

/* ---------- 每参考帧的 CDF ---------- */

/* 表面的副本：默认主表加默认的两组 MV，另改三个概率作为源的标记。主表的 MV
 * 区与普通 MV 组一致，这是 finish 写完副本后的不变量；末尾的填充写 0xCC，用
 * 来查出实现有没有写到填充。 */
static void
make_source_copy (uint32_t BaseQIndex, uint8_t *Copy)
{
   VCODEC_AV1_CDF_MAIN Table;
   VCODEC_AV1_MV_CDF Mv;
   VCODEC_AV1_MV_CDF Intrabc;

   vcodec_av1_cdf_default_main(BaseQIndex, &Table);
   vcodec_av1_cdf_default_mv(&Mv);
   vcodec_av1_cdf_default_intrabc(&Intrabc);

   Table.Partition[0][1] = 9000u;
   Mv.Joint[0] = 30000u;
   Intrabc.Joint[0] = 12000u;
   Table.Mv = Mv;

   memset(Copy, 0xCC, VCODEC_AV1_CDF_COPY_SIZE);
   memcpy(Copy, &Table, VCODEC_AV1_CDF_MAIN_SIZE);
   memcpy(Copy + VCODEC_AV1_CDF_COPY_MV_OFFSET, &Mv, sizeof(Mv));
   memcpy(Copy + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET, &Intrabc,
          sizeof(Intrabc));
}

/* 默认的源副本：默认主表加两组默认 MV，作为 finish 取默认源时的期望值。末尾
 * 的填充同样写 0xCC，与源副本的取法一致。 */
static void
make_default_copy (uint32_t BaseQIndex, uint8_t *Copy)
{
   VCODEC_AV1_CDF_MAIN Table;
   VCODEC_AV1_MV_CDF Mv;

   vcodec_av1_cdf_default_main(BaseQIndex, &Table);
   vcodec_av1_cdf_default_mv(&Mv);

   memset(Copy, 0xCC, VCODEC_AV1_CDF_COPY_SIZE);
   memcpy(Copy, &Table, VCODEC_AV1_CDF_MAIN_SIZE);
   memcpy(Copy + VCODEC_AV1_CDF_COPY_MV_OFFSET, &Mv, sizeof(Mv));
   vcodec_av1_cdf_default_intrabc(&Mv);
   memcpy(Copy + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET, &Mv, sizeof(Mv));
}

/* 硬件的输出表：主表取源的值，改一个概率表示解码更新过；MV 区换成另一组概率。
 * 主表以外的 32 字节写 0xAA，用来查出实现有没有读主表以外的字节。 */
static void
make_output_table (const uint8_t *SrcCdf, uint8_t *Out)
{
   VCODEC_AV1_CDF_MAIN Table;
   VCODEC_AV1_MV_CDF Mv;

   memcpy(&Table, SrcCdf, VCODEC_AV1_CDF_MAIN_SIZE);
   Table.Partition[0][2] = 7000u;
   vcodec_av1_cdf_default_mv(&Mv);
   Mv.Joint[0] = 20000u;
   Mv.Joint[2] = 8000u;
   Table.Mv = Mv;

   memset(Out, 0xAA, VCODEC_AV1_CDF_TABLE_SIZE);
   memcpy(Out, &Table, VCODEC_AV1_CDF_MAIN_SIZE);
}

static void
make_params (DXVA_PicParams_AV1 *Pp, uint32_t FrameType, uint32_t PrimaryRef,
             uint32_t BaseQIndex, uint32_t DisableUpdate)
{
   memset(Pp, 0, sizeof(*Pp));
   Pp->format.frame_type = FrameType & 3u;
   Pp->primary_ref_frame = (UCHAR)PrimaryRef;
   Pp->quantization.base_qindex = (UCHAR)BaseQIndex;
   Pp->coding.disable_frame_end_update_cdf = DisableUpdate & 1u;
}

static int
frame_type_is_intra (uint32_t FrameType)
{
   return FrameType == VCODEC_AV1_FRAME_TYPE_KEY ||
          FrameType == VCODEC_AV1_FRAME_TYPE_INTRA_ONLY;
}

/* 输入的末尾 32 字节是布局的填充，不属于主表，两个方向都不访问。 */
static void
check_table_padding (const uint8_t *Table, uint8_t Want)
{
   uint32_t i;

   for (i = VCODEC_AV1_CDF_MAIN_SIZE; i < VCODEC_AV1_CDF_TABLE_SIZE; i++)
      CHECK(Table[i] == Want, "input padding byte %u is 0x%02X", i, Table[i]);
}

static void
check_copy_padding (const uint8_t *Copy, uint8_t Want)
{
   uint32_t i;

   for (i = VCODEC_AV1_CDF_COPY_DATA_SIZE; i < VCODEC_AV1_CDF_COPY_SIZE; i++)
      CHECK(Copy[i] == Want, "copy padding byte %u is 0x%02X", i, Copy[i]);
}

static void
test_prepare (void)
{
   static const uint32_t Base[VCODEC_AV1_CDF_Q_CTX_COUNT] = {10, 40, 100, 200};
   DXVA_PicParams_AV1 Pp;
   uint8_t Source[VCODEC_AV1_CDF_COPY_SIZE];
   uint8_t In[VCODEC_AV1_CDF_TABLE_SIZE];
   VCODEC_AV1_MV_CDF Normal;
   VCODEC_AV1_MV_CDF Intrabc;
   VCODEC_AV1_MV_CDF WantMv;
   VCODEC_AV1_CDF_MAIN Default;
   uint32_t Q, Type, Ref;

   for (Q = 0; Q < VCODEC_AV1_CDF_Q_CTX_COUNT; Q++) {
      make_source_copy(Base[Q], Source);
      vcodec_av1_cdf_default_main(Base[Q], &Default);
      vcodec_av1_cdf_default_mv(&Normal);
      vcodec_av1_cdf_default_intrabc(&Intrabc);

      for (Type = 0; Type <= 3; Type++) {
         for (Ref = 0; Ref <= 7; Ref++) {
            memset(In, 0x55, sizeof(In));
            make_params(&Pp, Type, Ref, Base[Q], 0);
            vcodec_av1_cdf_prepare(&Pp, Source, In);

            if (Ref == VCODEC_AV1_PRIMARY_REF_NONE) {
               /* primary_ref_frame 为 7：默认主表。帧内帧把 MV 区换成默认
                * intrabc 组，其余帧用默认普通组。 */
               CHECK(memcmp(In, &Default, VCODEC_AV1_CDF_MAIN_SIZE) == 0,
                     "default main q%u type%u ref%u", Q, Type, Ref);
               if (frame_type_is_intra(Type))
                  CHECK(memcmp(In + VCODEC_AV1_CDF_MV_OFFSET, &Intrabc,
                               VCODEC_AV1_CDF_MV_SIZE) == 0,
                        "default intrabc mv q%u type%u ref%u", Q, Type, Ref);
               else
                  CHECK(memcmp(In + VCODEC_AV1_CDF_MV_OFFSET, &Normal,
                               VCODEC_AV1_CDF_MV_SIZE) == 0,
                        "default normal mv q%u type%u ref%u", Q, Type, Ref);
            } else {
               /* 用 primary ref 的副本：主表整份取源；帧内帧的 MV 区取源的
                * intrabc 组，其余帧取源的普通组。 */
               memcpy(&WantMv,
                      Source + (frame_type_is_intra(Type)
                                   ? VCODEC_AV1_CDF_COPY_INTRABC_OFFSET
                                   : VCODEC_AV1_CDF_COPY_MV_OFFSET),
                      sizeof(WantMv));
               CHECK(memcmp(In, Source, VCODEC_AV1_CDF_MV_OFFSET) == 0,
                     "source main head q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(In + VCODEC_AV1_CDF_MV_OFFSET, &WantMv,
                            sizeof(WantMv)) == 0,
                     "source mv group q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(In + VCODEC_AV1_CDF_MV_OFFSET +
                            VCODEC_AV1_CDF_MV_SIZE,
                            Source + VCODEC_AV1_CDF_MV_OFFSET +
                            VCODEC_AV1_CDF_MV_SIZE,
                            VCODEC_AV1_CDF_MAIN_SIZE -
                            VCODEC_AV1_CDF_MV_OFFSET -
                            VCODEC_AV1_CDF_MV_SIZE) == 0,
                     "source main tail q%u type%u ref%u", Q, Type, Ref);
            }
            check_table_padding(In, 0x55);
         }
      }

      /* 源为空：不论 primary_ref_frame 与帧类型，都用默认表。 */
      for (Type = 0; Type <= 3; Type++) {
         for (Ref = 0; Ref <= 7; Ref++) {
            memset(In, 0x55, sizeof(In));
            make_params(&Pp, Type, Ref, Base[Q], 0);
            vcodec_av1_cdf_prepare(&Pp, NULL, In);
            CHECK(memcmp(In, &Default, VCODEC_AV1_CDF_MAIN_SIZE) == 0,
                  "null source main q%u type%u ref%u", Q, Type, Ref);
            check_table_padding(In, 0x55);
         }
      }
   }
}

static void
test_finish_update (void)
{
   static const uint32_t Base[VCODEC_AV1_CDF_Q_CTX_COUNT] = {10, 40, 100, 200};
   DXVA_PicParams_AV1 Pp;
   uint8_t Source[VCODEC_AV1_CDF_COPY_SIZE];
   uint8_t Default[VCODEC_AV1_CDF_COPY_SIZE];
   uint8_t Out[VCODEC_AV1_CDF_TABLE_SIZE];
   uint8_t Dst[VCODEC_AV1_CDF_COPY_SIZE];
   const uint8_t *Src;
   VCODEC_AV1_CDF_MAIN OutMain;
   VCODEC_AV1_MV_CDF SrcMv;
   uint32_t Q, Type, Ref;

   for (Q = 0; Q < VCODEC_AV1_CDF_Q_CTX_COUNT; Q++) {
      make_source_copy(Base[Q], Source);
      make_default_copy(Base[Q], Default);
      make_output_table(Source, Out);

      for (Type = 0; Type <= 3; Type++) {
         for (Ref = 0; Ref <= 7; Ref++) {
            Src = Ref == VCODEC_AV1_PRIMARY_REF_NONE ? Default : Source;
            memcpy(&SrcMv, Src + VCODEC_AV1_CDF_COPY_MV_OFFSET,
                   sizeof(SrcMv));
            memset(Dst, 0xDD, sizeof(Dst));
            make_params(&Pp, Type, Ref, Base[Q], 0);
            vcodec_av1_cdf_finish(&Pp, Source, Out, Dst);
            memcpy(&OutMain, Out, sizeof(OutMain));

            if (frame_type_is_intra(Type)) {
               /* 主表取输出表，但主表的 MV 区取源的普通组；普通 MV 组取源，
                * intrabc 组取输出表的 MV 区。 */
               OutMain.Mv = SrcMv;
               CHECK(memcmp(Dst, &OutMain, VCODEC_AV1_CDF_MAIN_SIZE) == 0,
                     "intra main q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(Dst + VCODEC_AV1_CDF_COPY_MV_OFFSET,
                            Src + VCODEC_AV1_CDF_COPY_MV_OFFSET,
                            VCODEC_AV1_CDF_MV_SIZE) == 0,
                     "intra normal mv q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(Dst + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET,
                            Out + VCODEC_AV1_CDF_MV_OFFSET,
                            VCODEC_AV1_CDF_MV_SIZE) == 0,
                     "intra intrabc mv q%u type%u ref%u", Q, Type, Ref);
            } else {
               /* 主表与普通 MV 组取输出表，intrabc 组取源。 */
               CHECK(memcmp(Dst, Out, VCODEC_AV1_CDF_MAIN_SIZE) == 0,
                     "inter main q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(Dst + VCODEC_AV1_CDF_COPY_MV_OFFSET,
                            Out + VCODEC_AV1_CDF_MV_OFFSET,
                            VCODEC_AV1_CDF_MV_SIZE) == 0,
                     "inter normal mv q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(Dst + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET,
                            Src + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET,
                            VCODEC_AV1_CDF_MV_SIZE) == 0,
                     "inter intrabc mv q%u type%u ref%u", Q, Type, Ref);
            }
            check_copy_padding(Dst, 0xDD);
         }
      }
   }
}

static void
test_finish_keep_source (void)
{
   static const uint32_t Base[VCODEC_AV1_CDF_Q_CTX_COUNT] = {10, 40, 100, 200};
   DXVA_PicParams_AV1 Pp;
   uint8_t Source[VCODEC_AV1_CDF_COPY_SIZE];
   uint8_t Default[VCODEC_AV1_CDF_COPY_SIZE];
   uint8_t Out[VCODEC_AV1_CDF_TABLE_SIZE];
   uint8_t Dst[VCODEC_AV1_CDF_COPY_SIZE];
   uint32_t Q, Type, Ref;

   for (Q = 0; Q < VCODEC_AV1_CDF_Q_CTX_COUNT; Q++) {
      make_source_copy(Base[Q], Source);
      make_default_copy(Base[Q], Default);
      make_output_table(Source, Out);

      for (Type = 0; Type <= 3; Type++) {
         for (Ref = 0; Ref <= 7; Ref++) {
            memset(Dst, 0xDD, sizeof(Dst));
            make_params(&Pp, Type, Ref, Base[Q], 1);
            vcodec_av1_cdf_finish(&Pp, Source, Out, Dst);

            if (Ref == VCODEC_AV1_PRIMARY_REF_NONE)
               CHECK(memcmp(Dst, Default, VCODEC_AV1_CDF_COPY_DATA_SIZE) == 0,
                     "keep default source q%u type%u ref%u", Q, Type, Ref);
            else
               CHECK(memcmp(Dst, Source, VCODEC_AV1_CDF_COPY_DATA_SIZE) == 0,
                     "keep source q%u type%u ref%u", Q, Type, Ref);
            check_copy_padding(Dst, 0xDD);
         }
      }

      /* 源为空：源就是默认表。 */
      for (Type = 0; Type <= 3; Type++) {
         for (Ref = 0; Ref <= 7; Ref++) {
            memset(Dst, 0xDD, sizeof(Dst));
            make_params(&Pp, Type, Ref, Base[Q], 1);
            vcodec_av1_cdf_finish(&Pp, NULL, Out, Dst);
            CHECK(memcmp(Dst, Default, VCODEC_AV1_CDF_COPY_DATA_SIZE) == 0,
                  "keep null source q%u type%u ref%u", Q, Type, Ref);
            check_copy_padding(Dst, 0xDD);
         }
      }
   }
}

static void
test_finish_default_update (void)
{
   static const uint32_t Base[VCODEC_AV1_CDF_Q_CTX_COUNT] = {10, 40, 100, 200};
   DXVA_PicParams_AV1 Pp;
   uint8_t Default[VCODEC_AV1_CDF_COPY_SIZE];
   uint8_t Out[VCODEC_AV1_CDF_TABLE_SIZE];
   uint8_t Dst[VCODEC_AV1_CDF_COPY_SIZE];
   VCODEC_AV1_MV_CDF Normal;
   VCODEC_AV1_CDF_MAIN OutMain;
   uint32_t Q, Type, Ref;

   for (Q = 0; Q < VCODEC_AV1_CDF_Q_CTX_COUNT; Q++) {
      make_default_copy(Base[Q], Default);
      make_output_table(Default, Out);

      for (Type = 0; Type <= 3; Type++) {
         for (Ref = 0; Ref <= 7; Ref++) {
            memset(Dst, 0xDD, sizeof(Dst));
            make_params(&Pp, Type, Ref, Base[Q], 0);
            vcodec_av1_cdf_finish(&Pp, NULL, Out, Dst);

            vcodec_av1_cdf_default_mv(&Normal);
            memcpy(&OutMain, Out, sizeof(OutMain));
            if (frame_type_is_intra(Type)) {
               OutMain.Mv = Normal;
               CHECK(memcmp(Dst, &OutMain, VCODEC_AV1_CDF_MAIN_SIZE) == 0,
                     "null intra main q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(Dst + VCODEC_AV1_CDF_COPY_MV_OFFSET, &Normal,
                            sizeof(Normal)) == 0,
                     "null intra normal mv q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(Dst + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET,
                            Out + VCODEC_AV1_CDF_MV_OFFSET,
                            VCODEC_AV1_CDF_MV_SIZE) == 0,
                     "null intra intrabc mv q%u type%u ref%u", Q, Type, Ref);
            } else {
               CHECK(memcmp(Dst, Out, VCODEC_AV1_CDF_MAIN_SIZE) == 0,
                     "null inter main q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(Dst + VCODEC_AV1_CDF_COPY_MV_OFFSET,
                            Out + VCODEC_AV1_CDF_MV_OFFSET,
                            VCODEC_AV1_CDF_MV_SIZE) == 0,
                     "null inter normal mv q%u type%u ref%u", Q, Type, Ref);
               CHECK(memcmp(Dst + VCODEC_AV1_CDF_COPY_INTRABC_OFFSET, &Normal,
                            sizeof(Normal)) == 0,
                     "null inter intrabc mv q%u type%u ref%u", Q, Type, Ref);
            }
            check_copy_padding(Dst, 0xDD);
         }
      }
   }
}

int
main (void)
{
   test_sizes();
   test_q_ctx();
   test_default_images();
   test_mv_groups();
   test_zero_fill();
   test_prepare();
   test_finish_update();
   test_finish_keep_source();
   test_finish_default_update();

   if (failures) {
      printf("vcodec_av1_cdf: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_av1_cdf: all passed\n");
   return 0;
}
