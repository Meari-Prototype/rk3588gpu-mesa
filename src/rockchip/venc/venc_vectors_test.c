/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 真实输入互证：用 venc_h264_vectors_data.h 里的探针数据重建库的输入，逐字节核对两帧
 * 的写表。
 *
 * 数据由 vencprobe -dump -c 在最终的库源码上运行出来：base_176x144 段（Baseline、176×144、
 * QP 30、行距 176）的 IDR 与第一个 P 帧，七块假地址从 0x20000000 起，预留区取开发板实测的
 * [0x200000, 0x10200000)。本测试按头里的宽高、profile、行距、帧类型、QP、序列状态与七个地址
 * 原样填 VENC_H264_ENCODE，调用 venc_h264_build，把 16400 字节的提交私有数据与头里的表逐字节
 * 比较；另核条数、地址条数、参数集字节与片头字段。
 *
 * 头里的可写区段表与地址表也核一遍：它们应与本库的 venc_wtab_* 逐项相同，即这一份数据对应的
 * 就是本版库的表。同一份数据另在 test/hosttest_core.c 的 VID-ENG-VALID venc 组里过内核的校验，
 * 库与内核两份表在那里互证。
 * 文档：VID-ENC-H264
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "venc_h264.h"
#include "venc_wtab.h"
#include "venc_h264_vectors_data.h"

static int failures;

#define CHECK(cond) do {                                              \
   if (!(cond)) {                                                     \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
      failures++;                                                     \
   }                                                                  \
} while (0)

/*
 * 与头里的数据无关的期望值，按探针的输出与库的接口写下：两帧各 1341 条（可写区段的每个
 * 偏移一条），其中 13 条带地址标志；IDR 的参数集 21 字节（SPS 13 加 PPS 8）；level 1.1；
 * 码流缓冲的最小容量是 176 × 144 × 3 / 2 加 64 KiB。
 */
#define VECTORS_ENTRIES       1341u
#define VECTORS_ADDRESSES     13u
#define VECTORS_HEADER_BYTES  21u
#define VECTORS_LEVEL         11u
#define VECTORS_STREAM_CAP    103552u
#define VECTORS_SEGMENTS      29u
#define VECTORS_WRITABLE      1341u
#define VECTORS_ADDRESS_TABLE 32u

/* 提交私有数据是 16,400 字节，放静态存储，不进栈。 */
static VENC_WTAB_PRIV vectors_priv;

/* 头里的可写区段表、覆盖的偏移数与地址表，逐项与本库的表相同。 */
static void
test_tables (void)
{
   uint32_t Segs;
   uint32_t Addrs;
   uint16_t First;
   uint16_t Last;
   uint32_t I;

   Segs = (uint32_t)(sizeof(k_venc_dump_writable) / sizeof(k_venc_dump_writable[0]));
   CHECK(Segs == VECTORS_SEGMENTS);
   CHECK(venc_wtab_segment_count() == Segs);
   for (I = 0u; I < Segs; I++) {
      First = 0u;
      Last = 0u;
      CHECK(venc_wtab_segment(I, &First, &Last) == 1u);
      CHECK(First == k_venc_dump_writable[I][0]);
      CHECK(Last == k_venc_dump_writable[I][1]);
   }
   CHECK(k_venc_dump_writable_count == VECTORS_WRITABLE);
   CHECK(venc_wtab_writable_count() == k_venc_dump_writable_count);

   Addrs = (uint32_t)(sizeof(k_venc_dump_address_table) / sizeof(k_venc_dump_address_table[0]));
   CHECK(Addrs == VECTORS_ADDRESS_TABLE);
   CHECK(venc_wtab_address_count() == Addrs);
   for (I = 0u; I < Addrs; I++) {
      CHECK(venc_wtab_address(I) == k_venc_dump_address_table[I]);
   }

   /* 可写区段里除了地址表的 32 个，其余偏移都不是地址寄存器。 */
   for (I = 0u; I < Addrs; I++) {
      CHECK(venc_wtab_writable(k_venc_dump_address_table[I]) == 1u);
   }
   CHECK(venc_wtab_is_address(0x030u) == 0u && venc_wtab_is_address(0x300u) == 0u);
}

/* 一帧：按头里的输入重建，写表与头里的表逐字节相同，参数集与原样。I 是帧号 0 或 1。 */
static void
test_frame (uint32_t Frame)
{
   VENC_H264_LAYOUT      Layout;
   VENC_H264_LAYOUT_ERROR LErr;
   VENC_H264_PS          Ps;
   VENC_H264_ENCODE      Enc;
   VENC_H264_OUT         Out;
   VENC_H264_BUILD_ERROR BErr;
   uint8_t              *Stream;
   uint8_t               Zero[VENC_DUMP_SPSPPS_BYTES];
   uint32_t              I;
   uint32_t              Addresses = 0u;
   uint32_t              Code;

   memset(&Layout, 0, sizeof(Layout));
   memset(&Ps, 0, sizeof(Ps));
   memset(&BErr, 0, sizeof(BErr));
   memset(Zero, 0, sizeof(Zero));

   /* 布局：行距、色度起点、输入大小与码流的最小容量都按头里交给探针的取值重算。 */
   memset(&LErr, 0, sizeof(LErr));
   Code = venc_h264_layout(k_venc_dump_width, k_venc_dump_height, k_venc_dump_profile, k_venc_dump_stride,
                           &Layout, &LErr);
   CHECK(Code == VENC_H264_LAYOUT_OK);
   CHECK(Layout.Width == k_venc_dump_width && Layout.Height == k_venc_dump_height);
   CHECK(Layout.Profile == k_venc_dump_profile);
   CHECK(Layout.StrideY == k_venc_dump_stride);
   CHECK(Layout.ChromaStart == (uint64_t)k_venc_dump_src[1] - (uint64_t)k_venc_dump_src[0]);
   CHECK(Layout.InputSize == 176u * 144u * 3u / 2u);
   CHECK(Layout.StreamMin == VECTORS_STREAM_CAP);
   CHECK(k_venc_dump_stream_cap == VECTORS_STREAM_CAP);

   Stream = (uint8_t *)calloc(1u, (size_t)k_venc_dump_stream_cap);
   CHECK(Stream != NULL);
   if (Stream == NULL) {
      return;
   }

   /* 头里的输入原样填进入口：假地址、序列状态、帧类型、QP 与去块都取数组里的值。 */
   memset(&Enc, 0, sizeof(Enc));
   Enc.Width = k_venc_dump_width;
   Enc.Height = k_venc_dump_height;
   Enc.Profile = k_venc_dump_profile;
   Enc.FrameType = k_venc_dump_frame_type[Frame];
   Enc.Qp = k_venc_dump_qp;
   Enc.DeblockIdc = k_venc_dump_deblock[Frame];
   Enc.DeblockBeta = 0;
   Enc.DeblockAlpha = 0;
   Enc.Seq.FrameNum = k_venc_dump_seq[Frame][0];
   Enc.Seq.PocLsb = k_venc_dump_seq[Frame][1];
   Enc.Seq.IdrPicId = k_venc_dump_seq[Frame][2];
   Enc.Seq.RecnIndex = k_venc_dump_seq[Frame][3];
   Enc.Seq.HaveIdr = k_venc_dump_seq[Frame][4];
   Enc.SrcLuma = k_venc_dump_src[0];
   Enc.SrcChroma = k_venc_dump_src[1];
   Enc.SrcStride = k_venc_dump_stride;
   Enc.Recn[0] = k_venc_dump_recn[Frame][0];
   Enc.Recn[1] = k_venc_dump_recn[Frame][1];
   Enc.Thumb[0] = k_venc_dump_thumb[Frame][0];
   Enc.Thumb[1] = k_venc_dump_thumb[Frame][1];
   Enc.Stream = k_venc_dump_stream[Frame];
   Enc.StreamCpu = Stream;
   Enc.StreamCap = k_venc_dump_stream_cap;
   Enc.ResvStart = k_venc_dump_resv_start;
   Enc.ResvSize = k_venc_dump_resv_size;
   Enc.Layout = &Layout;
   Enc.Ps = &Ps;
   Enc.Priv = &vectors_priv;

   memset(&vectors_priv, 0, sizeof(vectors_priv));
   memset(&Out, 0, sizeof(Out));
   Code = venc_h264_build(&Enc, &Out, &BErr);
   if (Code != VENC_H264_BUILD_OK) {
      printf("FAIL frame %u: the library refused the input: %s = %u (%s, inner %u, detail 0x%03X)\n", Frame,
             (BErr.Field != NULL) ? BErr.Field : "?", BErr.Value, venc_h264_build_reason_name(BErr.Code),
             BErr.Inner, BErr.Detail);
      failures++;
      free(Stream);
      return;
   }

   /* 条数、地址条数与参数集。 */
   CHECK(k_venc_dump_entries[Frame] == VECTORS_ENTRIES);
   CHECK(Out.EntryCount == k_venc_dump_entries[Frame]);
   CHECK(k_venc_dump_addresses[Frame] == VECTORS_ADDRESSES);
   CHECK(Out.AddressCount == k_venc_dump_addresses[Frame]);
   CHECK(Out.HeaderLen == k_venc_dump_header_len[Frame]);
   CHECK(Ps.LevelIdc == k_venc_dump_level);
   CHECK(k_venc_dump_level == VECTORS_LEVEL);
   CHECK((uint32_t)(Ps.SpsLen + Ps.PpsLen) == k_venc_dump_header_len[0]);
   CHECK(k_venc_dump_header_len[0] == VECTORS_HEADER_BYTES && k_venc_dump_header_len[1] == 0u);
   CHECK(Out.Slice.FrameNum == k_venc_dump_seq[Frame][0]);
   CHECK(Out.Slice.PocLsb == k_venc_dump_seq[Frame][1]);
   CHECK(Out.Slice.Qp == k_venc_dump_qp);

   /* 参数集只在 IDR 帧写进码流开头；P 帧的码流缓冲不动。 */
   if (Frame == 0u) {
      CHECK(Out.Slice.NalType == VENC_H264_NAL_TYPE_IDR);
      CHECK(Out.Slice.IdrPicId == k_venc_dump_seq[0][2]);
      CHECK(memcmp(Stream, k_venc_dump_spspps[0], (size_t)Out.HeaderLen) == 0);
   } else {
      CHECK(Out.Slice.NalType == VENC_H264_NAL_TYPE_P);
      CHECK(memcmp(Stream, Zero, sizeof(Zero)) == 0);
   }

   /* 写表：头与条目一起比，条目数之后的字节也要相同（库不写表外的字节）。 */
   CHECK(vectors_priv.Magic == RKG_VID_SUB_PRIV_MAGIC);
   CHECK(vectors_priv.Version == RKG_VID_SUB_PRIV_VERSION);
   CHECK(vectors_priv.Unit == VENC_WTAB_UNIT_VEPU580);
   CHECK(vectors_priv.Format == VENC_WTAB_FMT_H264E);
   CHECK(vectors_priv.Count == k_venc_dump_entries[Frame]);
   CHECK(vectors_priv.Flags == 0u);
   CHECK(memcmp(&vectors_priv, k_venc_dump_table[Frame], (size_t)VENC_DUMP_TABLE_BYTES) == 0);

   /* 逐项：条目的偏移升序、不重复、都在可写区段里；带地址标志的恰是地址表里的 13 个。 */
   for (I = 0u; I < vectors_priv.Count; I++) {
      const RKG_VID_REG_ENTRY *E = &vectors_priv.Entry[I];

      CHECK(venc_wtab_writable(E->Reg) == 1u);
      if (I > 0u) {
         CHECK((uint32_t)E->Reg > (uint32_t)vectors_priv.Entry[I - 1u].Reg);
      }
      if ((E->Flags & RKG_VID_REG_F_IOVA) != 0u) {
         Addresses++;
         CHECK(venc_wtab_is_address(E->Reg) == 1u);
      }
   }
   CHECK(Addresses == VECTORS_ADDRESSES);

   free(Stream);
}

int
main (void)
{
   test_tables();
   test_frame(0u);
   test_frame(1u);

   if (failures != 0) {
      printf("venc_vectors: %d failure(s)\n", failures);
      return 1;
   }
   printf("venc_vectors: all passed\n");
   return 0;
}
