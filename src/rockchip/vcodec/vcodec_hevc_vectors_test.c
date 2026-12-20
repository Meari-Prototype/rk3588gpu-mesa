/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 真实输入单测：按 vdecprobe -dump -c 出的数组重建库的输入，逐帧调
 * vcodec_hevc_build，把写表、私有表三段与出参和数组里的值逐字节核对。
 *
 * 三段本机两家硬件编码器出的码流（hevc-main-320x240、hevc-main-1280x720、
 * hevc-main10-320x240，共 22 帧，覆盖 IDR、P、多片与 10 位）。每帧的 DXVA 两结构、
 * 码流字节、表面假地址、片表、私有表三段、整张写表与库的出参都在
 * vcodec_hevc_vectors_data.h 里；假地址从 0x20000000 起按 4 KiB 排，开发板预留区
 * [0x200000, 0x10200000) 判通过。私有表的 CABAC 段由 vcodec_hevc_priv_init 写一次，
 * 与 dump 一样每段初始化一次，之后逐帧过 build：任何一帧写进私有表三个段的字节
 * 与数组不同都会在这里停下。
 *
 * 每段逐帧核对之后，再在同一批真实帧上运行两组变体（check_variants）：SPS 下标的
 * 帧把 wNumBitsForShortTermRPSInSlice 改填 0 仍出同一张表；参考表面或当前表面的
 * 布局与输出不同时，参考按缺失处理、当前表面以 CUR_PIC 拒绝。
 *
 * 第一段（hevc-main-320x240）的 IDR 与第一个 P 帧另按"单测要求"逐字段核对参数段
 * 与地址段：期望值按 hevc/reference.md 第 9 节的语义手算，依据写在用例注释里；
 * 表本身仍由库按最终源码出表，不在这里手改。
 * 文档：VID-REG-HEVC
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vcodec_hevc.h"
#include "vdpu381_hevc_regs.h"
#include "vcodec_hevc_vectors_data.h"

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

/* 本进程的预留区取开发板的一例；dump 的假地址在 0x20000000 附近，都在区外。 */
#define VEC_RESV_START 0x200000ull
#define VEC_RESV_SIZE  0x10000000ull

/* 数据文件里一帧最多两片，这里留两片的位置。 */
#define VEC_MAX_SLICES 2u

typedef struct {
   const char                       *Name;
   uint32_t                          Frames;
   uint32_t                          MaxSlices;
   uint32_t                          StreamGpu;
   uint32_t                          PrivGpu;
   uint32_t                          RcbGpu;
   uint32_t                          Stride;
   uint32_t                          HeightAligned;
   uint32_t                          BitDepth;
   uint32_t                          CtbSize;
   uint32_t                          SurfaceCount;
   uint32_t                          StreamSize;
   uint32_t                          PrivSize;
   const uint32_t                   *StreamBytes;
   const uint32_t                   *StreamOff;
   const uint8_t                    *StreamData;
   const uint32_t                   *LumaGpu;
   const uint32_t                   *ColmvGpu;
   const uint8_t                   (*Pic)[sizeof(DXVA_PicParams_HEVC)];
   const uint8_t                   (*Qm)[sizeof(DXVA_Qmatrix_HEVC)];
   const uint32_t                   *QmPresent;
   const uint32_t                   *SliceCounts;
   const uint8_t                    *Slices;
   const uint8_t                   (*SpsPps)[VCODEC_HEVC_PRIV_SPSPPS_SIZE];
   const uint8_t                   (*Rps)[VCODEC_HEVC_PRIV_RPS_SIZE];
   const uint8_t                   (*Scaling)[VCODEC_HEVC_SCL_SIZE];
   const uint8_t                   (*Table)[RKG_VID_SUB_PRIV_SIZE];
   const uint32_t                   *OutPpsId;
   const uint32_t                   *OutStWritten;
   const uint32_t                   *OutLtWritten;
   const uint32_t                  (*OutLtIndex)[VCODEC_HEVC_RPS_LT_ENTRIES];
   const uint32_t                   *OutRefRpsIdx;
   const uint32_t                   *OutMissingRefs;
   const uint32_t                   *OutSliceCounts;
} SEG;

static const SEG Segments[] = {
   {
      "hevc-main-320x240", 8u, 1u,
      k_dump_hevc_main_320x240_stream_gpu, k_dump_hevc_main_320x240_priv_gpu,
      k_dump_hevc_main_320x240_rcb_gpu,
      k_dump_hevc_main_320x240_stride, k_dump_hevc_main_320x240_height_aligned,
      k_dump_hevc_main_320x240_bit_depth, k_dump_hevc_main_320x240_ctb_size,
      k_dump_hevc_main_320x240_surface_count,
      k_dump_hevc_main_320x240_stream_size, k_dump_hevc_main_320x240_priv_size,
      k_dump_hevc_main_320x240_stream_bytes, k_dump_hevc_main_320x240_stream_off,
      k_dump_hevc_main_320x240_stream_data,
      k_dump_hevc_main_320x240_luma_gpu, k_dump_hevc_main_320x240_colmv_gpu,
      k_dump_hevc_main_320x240_pic, k_dump_hevc_main_320x240_qm,
      k_dump_hevc_main_320x240_qm_present, k_dump_hevc_main_320x240_slice_count,
      (const uint8_t *)k_dump_hevc_main_320x240_slices,
      k_dump_hevc_main_320x240_spspps, k_dump_hevc_main_320x240_rps,
      k_dump_hevc_main_320x240_scaling, k_dump_hevc_main_320x240_table,
      k_dump_hevc_main_320x240_out_pps_id, k_dump_hevc_main_320x240_out_st_written,
      k_dump_hevc_main_320x240_out_lt_written, k_dump_hevc_main_320x240_out_lt_index,
      k_dump_hevc_main_320x240_out_ref_rps_idx, k_dump_hevc_main_320x240_out_missing_refs,
      k_dump_hevc_main_320x240_out_slice_count,
   },
   {
      "hevc-main-1280x720", 8u, 2u,
      k_dump_hevc_main_1280x720_stream_gpu, k_dump_hevc_main_1280x720_priv_gpu,
      k_dump_hevc_main_1280x720_rcb_gpu,
      k_dump_hevc_main_1280x720_stride, k_dump_hevc_main_1280x720_height_aligned,
      k_dump_hevc_main_1280x720_bit_depth, k_dump_hevc_main_1280x720_ctb_size,
      k_dump_hevc_main_1280x720_surface_count,
      k_dump_hevc_main_1280x720_stream_size, k_dump_hevc_main_1280x720_priv_size,
      k_dump_hevc_main_1280x720_stream_bytes, k_dump_hevc_main_1280x720_stream_off,
      k_dump_hevc_main_1280x720_stream_data,
      k_dump_hevc_main_1280x720_luma_gpu, k_dump_hevc_main_1280x720_colmv_gpu,
      k_dump_hevc_main_1280x720_pic, k_dump_hevc_main_1280x720_qm,
      k_dump_hevc_main_1280x720_qm_present, k_dump_hevc_main_1280x720_slice_count,
      (const uint8_t *)k_dump_hevc_main_1280x720_slices,
      k_dump_hevc_main_1280x720_spspps, k_dump_hevc_main_1280x720_rps,
      k_dump_hevc_main_1280x720_scaling, k_dump_hevc_main_1280x720_table,
      k_dump_hevc_main_1280x720_out_pps_id, k_dump_hevc_main_1280x720_out_st_written,
      k_dump_hevc_main_1280x720_out_lt_written, k_dump_hevc_main_1280x720_out_lt_index,
      k_dump_hevc_main_1280x720_out_ref_rps_idx, k_dump_hevc_main_1280x720_out_missing_refs,
      k_dump_hevc_main_1280x720_out_slice_count,
   },
   {
      "hevc-main10-320x240", 6u, 1u,
      k_dump_hevc_main10_320x240_stream_gpu, k_dump_hevc_main10_320x240_priv_gpu,
      k_dump_hevc_main10_320x240_rcb_gpu,
      k_dump_hevc_main10_320x240_stride, k_dump_hevc_main10_320x240_height_aligned,
      k_dump_hevc_main10_320x240_bit_depth, k_dump_hevc_main10_320x240_ctb_size,
      k_dump_hevc_main10_320x240_surface_count,
      k_dump_hevc_main10_320x240_stream_size, k_dump_hevc_main10_320x240_priv_size,
      k_dump_hevc_main10_320x240_stream_bytes, k_dump_hevc_main10_320x240_stream_off,
      k_dump_hevc_main10_320x240_stream_data,
      k_dump_hevc_main10_320x240_luma_gpu, k_dump_hevc_main10_320x240_colmv_gpu,
      k_dump_hevc_main10_320x240_pic, k_dump_hevc_main10_320x240_qm,
      k_dump_hevc_main10_320x240_qm_present, k_dump_hevc_main10_320x240_slice_count,
      (const uint8_t *)k_dump_hevc_main10_320x240_slices,
      k_dump_hevc_main10_320x240_spspps, k_dump_hevc_main10_320x240_rps,
      k_dump_hevc_main10_320x240_scaling, k_dump_hevc_main10_320x240_table,
      k_dump_hevc_main10_320x240_out_pps_id, k_dump_hevc_main10_320x240_out_st_written,
      k_dump_hevc_main10_320x240_out_lt_written, k_dump_hevc_main10_320x240_out_lt_index,
      k_dump_hevc_main10_320x240_out_ref_rps_idx, k_dump_hevc_main10_320x240_out_missing_refs,
      k_dump_hevc_main10_320x240_out_slice_count,
   },
};

/* 写表里偏移 Reg 的一条；没有时返回 NULL。 */
static const RKG_VID_REG_ENTRY *
find_entry (const RKG_VID_SUB_PRIV *Table, uint32_t Reg)
{
   uint32_t i;

   for (i = 0u; i < Table->Count; i++) {
      if (Table->Entry[i].Reg == Reg)
         return &Table->Entry[i];
   }
   return NULL;
}

/* 偏移 Reg 的值与期望相同；Iova 非 0 还要求带地址标志，为 0 要求不带。 */
static void
expect_reg (const char *Name, uint32_t Frame, const RKG_VID_SUB_PRIV *Table,
            uint32_t Reg, uint32_t Want, uint32_t Iova)
{
   const RKG_VID_REG_ENTRY *E = find_entry(Table, Reg);

   CHECK(E != NULL, "%s frame %u: reg 0x%03X is missing", Name, Frame, Reg);
   if (E == NULL)
      return;
   CHECK(E->Value == Want, "%s frame %u: reg 0x%03X = 0x%08X, expected 0x%08X",
         Name, Frame, Reg, E->Value, Want);
   CHECK(((E->Flags & RKG_VID_REG_F_IOVA) != 0u) == (Iova != 0u),
         "%s frame %u: reg 0x%03X address flag is %u, expected %u", Name, Frame,
         Reg, (unsigned)((E->Flags & RKG_VID_REG_F_IOVA) != 0u), Iova != 0u);
}

/*
 * 行缓冲十类的块内偏移，320×256 的手算：宽高按 64 取整是 320×256，每类
 * align(系数 × 维度, 64) 字节依次排（vcodec_layout.c 的公共算式与系数）：
 * 去块 320×22 = 0x1B80（偏移 0）、帧内 320×6 = 0x780（偏移 0x1B80）、
 * 变换行 320（偏移 0x2300）、码流行 320×3 = 0x3C0（偏移 0x2440）、
 * 帧间行 0x780（偏移 0x2800）、SAO 0x780（偏移 0x2F80）、
 * FBC 320×11 = 0xDC0（偏移 0x3700）、变换列 256（偏移 0x44C0）、
 * 帧间列 256×3（偏移 0x45C0）、滤波列 256×67 = 0x4300（偏移 0x48C0），
 * 合计 35776 与段头的 rcb_size 一致。表按寄存器号排。
 */
static const struct {
   uint32_t Reg;
   uint32_t Offset;
} VecRcb320[10] = {
   { 0x214u, 0x1B80u },  /* reg133 帧内（行） */
   { 0x218u, 0x2300u },  /* reg134 变换（行） */
   { 0x21Cu, 0x44C0u },  /* reg135 变换（列） */
   { 0x220u, 0x2440u },  /* reg136 码流（行） */
   { 0x224u, 0x2800u },  /* reg137 帧间（行） */
   { 0x228u, 0x45C0u },  /* reg138 帧间（列） */
   { 0x22Cu, 0x0000u },  /* reg139 去块 */
   { 0x230u, 0x2F80u },  /* reg140 SAO */
   { 0x234u, 0x3700u },  /* reg141 FBC */
   { 0x238u, 0x48C0u },  /* reg142 滤波（列） */
};

/*
 * 第一段第 0 帧（IDR）的参数段与地址段的手算期望。输入（数据文件的 pic[0] 与
 * 段头）：320×240 可见、320×256 编码、CTB 32、8 位、无 tile、无缩放表；POC 0，
 * IDR，一个片段、码流 628 字节；当前表面 0（亮度 0x20015000、colmv 0x2005D000），
 * 参考列表全 0xFF。私有表 0x20001000，行缓冲 0x2000C000，码流 0x20000000。
 *   - reg064 整帧、硬件参考集、整包：0。
 *   - reg065 当前 POC 0；reg067～082 十六个参考 POC 0；reg083～098、reg100～102、
 *     reg105～111 与 reg112 为 0；reg103 的 sc_ref_same_as_cur 写 0xFFFF。
 *   - reg099 参考有效位：没有参考，错误参考是当前帧，位 0 也不置，写 0。
 *   - reg021 错误参考为当前帧 → error_intra_mode 1（位 1），去块错误处理（位 2）
 *     恒开；帧间错误处理方式 0：0x6。
 * 地址段：
 *   - reg128/129 = 码流起点；reg130 = 当前亮度；reg131 = 当前 colmv；reg132 =
 *     错误参考的表面 = 当前亮度；reg133～142 = 行缓冲块加上面的十类偏移。
 *   - reg143～159、reg160、reg162 为普通值 0；reg161 = 私有表 + 28672（SPS/PPS）；
 *     reg163 = 私有表 + 36864（参考集表）；reg164～179 十六个参考表面都填错误参考
 *     （当前亮度 0x20015000）；没有缩放表，不写 reg180。
 *   - reg181～196 十六个参考 colmv 都填错误参考的 colmv 0x2005D000；
 *     reg197 = 私有表起点（CABAC 表）。
 */
static void
check_main_idr (const SEG *S, const RKG_VID_SUB_PRIV *Out)
{
   uint32_t i;

   expect_reg(S->Name, 0u, Out, 0x100u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x104u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x108u, 0u, 0u);
   for (i = 0u; i < 16u; i++)
      expect_reg(S->Name, 0u, Out, 0x10Cu + 4u * i, 0u, 0u);
   for (i = 0u; i < 16u; i++)
      expect_reg(S->Name, 0u, Out, 0x14Cu + 4u * i, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x18Cu, 0u, 0u);
   for (i = 0u; i < 3u; i++)
      expect_reg(S->Name, 0u, Out, 0x190u + 4u * i, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x19Cu, 0xFFFFu, 0u);
   expect_reg(S->Name, 0u, Out, 0x1A0u, 0u, 0u);
   for (i = 0u; i < 7u; i++)
      expect_reg(S->Name, 0u, Out, 0x1A4u + 4u * i, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x1C0u, 0u, 0u);

   expect_reg(S->Name, 0u, Out, 0x200u, S->StreamGpu, 1u);
   expect_reg(S->Name, 0u, Out, 0x204u, S->StreamGpu, 1u);
   expect_reg(S->Name, 0u, Out, 0x208u, S->LumaGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x20Cu, S->ColmvGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x210u, S->LumaGpu[0], 1u);
   for (i = 0u; i < 10u; i++)
      expect_reg(S->Name, 0u, Out, VecRcb320[i].Reg, S->RcbGpu + VecRcb320[i].Offset, 1u);
   for (i = 0u; i < 17u; i++)
      expect_reg(S->Name, 0u, Out, 0x23Cu + 4u * i, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x280u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x284u, S->PrivGpu + VCODEC_HEVC_PRIV_SPSPPS_OFFSET, 1u);
   expect_reg(S->Name, 0u, Out, 0x288u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x28Cu, S->PrivGpu + VCODEC_HEVC_PRIV_RPS_OFFSET, 1u);
   for (i = 0u; i < 16u; i++)
      expect_reg(S->Name, 0u, Out, 0x290u + 4u * i, S->LumaGpu[0], 1u);
   for (i = 0u; i < 16u; i++)
      expect_reg(S->Name, 0u, Out, 0x2D4u + 4u * i, S->ColmvGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x314u, S->PrivGpu, 1u);
}

/*
 * 第一段第 1 帧（第一个 P 帧）的手算期望。输入（pic[1] 与段头）：POC 1，非 IDR，
 * 一个片段、码流 798 字节；RefPicList[0] 是表面 0（POC 0，长期标志 0），当前表面
 * 1（亮度 0x20060000、colmv 0x200A8000）；参考集表写 st[0]。
 *   - reg064 与 reg066 为 0；reg065 当前 POC 1；reg067 参考 0 的 POC 0，
 *     reg068～082 其余参考 POC 0；reg099 只有参考 0 有效 → 位 0 置 1。
 *   - reg103 = 0xFFFF；reg112 与 reg105～111 为 0。
 *   - reg021：错误参考是表面 0（最近的可用参考，POC 差 1）→ error_intra_mode 0，
 *     只有去块错误处理位 2：0x4。
 * 地址段：
 *   - reg130 = 当前表面 1 的亮度；reg131 = 它的 colmv；reg132 = 错误参考表面 0 的
 *     亮度 0x20015000；行缓冲与私有表三段同上。
 *   - reg164～179 十六个参考表面都填错误参考（表面 0 的亮度）；reg181～196 十六个
 *     参考 colmv 都填 0x2005D000；不写 reg180；reg197 不变。
 */
static void
check_main_p (const SEG *S, const RKG_VID_SUB_PRIV *Out)
{
   uint32_t i;

   expect_reg(S->Name, 1u, Out, 0x100u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x104u, 1u, 0u);
   expect_reg(S->Name, 1u, Out, 0x108u, 0u, 0u);
   for (i = 0u; i < 16u; i++)
      expect_reg(S->Name, 1u, Out, 0x10Cu + 4u * i, 0u, 0u);
   for (i = 0u; i < 16u; i++)
      expect_reg(S->Name, 1u, Out, 0x14Cu + 4u * i, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x18Cu, 1u, 0u);
   for (i = 0u; i < 3u; i++)
      expect_reg(S->Name, 1u, Out, 0x190u + 4u * i, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x19Cu, 0xFFFFu, 0u);
   expect_reg(S->Name, 1u, Out, 0x1A0u, 0u, 0u);
   for (i = 0u; i < 7u; i++)
      expect_reg(S->Name, 1u, Out, 0x1A4u + 4u * i, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x1C0u, 0u, 0u);

   expect_reg(S->Name, 1u, Out, 0x200u, S->StreamGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x204u, S->StreamGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x208u, S->LumaGpu[1], 1u);
   expect_reg(S->Name, 1u, Out, 0x20Cu, S->ColmvGpu[1], 1u);
   expect_reg(S->Name, 1u, Out, 0x210u, S->LumaGpu[0], 1u);
   for (i = 0u; i < 10u; i++)
      expect_reg(S->Name, 1u, Out, VecRcb320[i].Reg, S->RcbGpu + VecRcb320[i].Offset, 1u);
   for (i = 0u; i < 17u; i++)
      expect_reg(S->Name, 1u, Out, 0x23Cu + 4u * i, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x280u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x284u, S->PrivGpu + VCODEC_HEVC_PRIV_SPSPPS_OFFSET, 1u);
   expect_reg(S->Name, 1u, Out, 0x288u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x28Cu, S->PrivGpu + VCODEC_HEVC_PRIV_RPS_OFFSET, 1u);
   for (i = 0u; i < 16u; i++)
      expect_reg(S->Name, 1u, Out, 0x290u + 4u * i, S->LumaGpu[0], 1u);
   for (i = 0u; i < 16u; i++)
      expect_reg(S->Name, 1u, Out, 0x2D4u + 4u * i, S->ColmvGpu[0], 1u);
   expect_reg(S->Name, 1u, Out, 0x314u, S->PrivGpu, 1u);
}

/* 一帧的库输入：按数组重建的 DXVA 两结构、片表与入口参数。 */
typedef struct {
   DXVA_PicParams_HEVC   Pic;
   DXVA_Qmatrix_HEVC     Qm;
   DXVA_Slice_HEVC_Short Slices[VEC_MAX_SLICES];
   VCODEC_HEVC_BUILD_IN  In;
} FRAME_INPUT;

/* 按数组重建第 Frame 帧的输入，码流复制进 Stream。片表或码流长度与数组不符时
 * 记失败并返回 0。 */
static uint32_t
frame_input (const SEG *S, uint32_t Frame, uint8_t *Stream, uint8_t *Priv,
             const VCODEC_HEVC_SURFACE *Surfaces, FRAME_INPUT *F)
{
   uint32_t Bytes;
   uint32_t Count;
   uint32_t i;

   memset(F, 0, sizeof(*F));
   memcpy(&F->Pic, S->Pic[Frame], sizeof(F->Pic));
   if (S->QmPresent[Frame] != 0u)
      memcpy(&F->Qm, S->Qm[Frame], sizeof(F->Qm));

   Bytes = S->StreamBytes[Frame];
   Count = S->SliceCounts[Frame];
   CHECK(Count >= 1u && Count <= S->MaxSlices && Count <= VEC_MAX_SLICES,
         "%s frame %u: slice count %u, the data file holds %u", S->Name, Frame,
         Count, S->MaxSlices);
   if (Count < 1u || Count > VEC_MAX_SLICES)
      return 0u;
   memcpy(F->Slices,
          S->Slices + ((size_t)Frame * S->MaxSlices) * sizeof(F->Slices[0]),
          (size_t)Count * sizeof(F->Slices[0]));
   CHECK(S->StreamOff[Frame + 1u] - S->StreamOff[Frame] == Bytes,
         "%s frame %u: the stream bytes are %u long, expected %u", S->Name,
         Frame, S->StreamOff[Frame + 1u] - S->StreamOff[Frame], Bytes);

   /* 片表覆盖整个码流：首片从 0 起、各片首尾相接。 */
   CHECK(F->Slices[0].BSNALunitDataLocation == 0u,
         "%s frame %u: the first slice starts at %u", S->Name, Frame,
         F->Slices[0].BSNALunitDataLocation);
   for (i = 0u; i + 1u < Count; i++)
      CHECK(F->Slices[i + 1u].BSNALunitDataLocation ==
            F->Slices[i].BSNALunitDataLocation + F->Slices[i].SliceBytesInBuffer,
            "%s frame %u: slice %u ends at %u, slice %u starts at %u", S->Name,
            Frame, i,
            F->Slices[i].BSNALunitDataLocation + F->Slices[i].SliceBytesInBuffer,
            i + 1u, F->Slices[i + 1u].BSNALunitDataLocation);
   CHECK(F->Slices[Count - 1u].BSNALunitDataLocation +
         F->Slices[Count - 1u].SliceBytesInBuffer == Bytes,
         "%s frame %u: the slice table ends at %u, the stream is %u long",
         S->Name, Frame,
         F->Slices[Count - 1u].BSNALunitDataLocation +
         F->Slices[Count - 1u].SliceBytesInBuffer, Bytes);

   memset(Stream, 0, S->StreamSize);
   memcpy(Stream, S->StreamData + S->StreamOff[Frame], Bytes);
   F->In.Pic = &F->Pic;
   F->In.Qm = (S->QmPresent[Frame] != 0u) ? &F->Qm : NULL;
   F->In.Slices = F->Slices;
   F->In.SliceCount = Count;
   F->In.StreamGpu = S->StreamGpu;
   F->In.StreamCpu = Stream;
   F->In.StreamLength = Bytes;
   F->In.StreamCapacity = S->StreamSize;
   F->In.Surfaces = Surfaces;
   F->In.OutputStride = S->Stride;
   F->In.OutputHeight = S->HeightAligned;
   F->In.PrivGpu = S->PrivGpu;
   F->In.PrivCpu = Priv;
   F->In.RcbGpu = S->RcbGpu;
   F->In.ResvStart = VEC_RESV_START;
   F->In.ResvSize = VEC_RESV_SIZE;
   F->In.TimeoutThreshold = 0u;
   return 1u;
}

/* 一帧：按数组重建输入，调库，逐字节核对写表、私有表三段与出参。FieldCheck 非 0
 * 时对第 0、1 帧另做逐字段核对。 */
static void
check_frame (const SEG *S, uint32_t Frame, uint32_t FieldCheck, uint8_t *Stream,
             uint8_t *Priv, const VCODEC_HEVC_SURFACE *Surfaces)
{
   static FRAME_INPUT    F;
   VCODEC_HEVC_BUILD_OUT Out;
   VCODEC_HEVC_ERROR     Err;
   RKG_VID_SUB_PRIV      Table;
   uint32_t              Ret;
   uint32_t              i;

   if (frame_input(S, Frame, Stream, Priv, Surfaces, &F) == 0u)
      return;
   memset(&Out, 0, sizeof(Out));
   memset(&Err, 0, sizeof(Err));

   Ret = vcodec_hevc_build(&F.In, &Table, &Out, &Err);
   CHECK(Ret == VCODEC_HEVC_OK, "%s frame %u: build refused %s = %u", S->Name,
         Frame, Err.Field != NULL ? Err.Field : "?", Err.Value);
   if (Ret != VCODEC_HEVC_OK)
      return;
   CHECK(memcmp(&Table, S->Table[Frame], RKG_VID_SUB_PRIV_SIZE) == 0,
         "%s frame %u: the write table differs from the dump", S->Name, Frame);
   CHECK(memcmp(Priv + VCODEC_HEVC_PRIV_SPSPPS_OFFSET, S->SpsPps[Frame],
                VCODEC_HEVC_PRIV_SPSPPS_SIZE) == 0,
         "%s frame %u: the SPS/PPS segment differs from the dump", S->Name, Frame);
   CHECK(memcmp(Priv + VCODEC_HEVC_PRIV_RPS_OFFSET, S->Rps[Frame],
                VCODEC_HEVC_PRIV_RPS_SIZE) == 0,
         "%s frame %u: the reference set segment differs from the dump", S->Name,
         Frame);
   CHECK(memcmp(Priv + VCODEC_HEVC_PRIV_SCALING_OFFSET, S->Scaling[Frame],
                VCODEC_HEVC_SCL_SIZE) == 0,
         "%s frame %u: the scaling segment differs from the dump", S->Name, Frame);
   CHECK(Out.PpsId == S->OutPpsId[Frame] &&
         Out.StWritten == S->OutStWritten[Frame] &&
         Out.LtWritten == S->OutLtWritten[Frame] &&
         Out.RefRpsIdx == S->OutRefRpsIdx[Frame] &&
         Out.MissingRefs == S->OutMissingRefs[Frame] &&
         Out.SliceCount == S->OutSliceCounts[Frame],
         "%s frame %u: out pps=%u st=0x%X lt=%u ref=0x%X missing=0x%X slices=%u", S->Name,
         Frame, Out.PpsId, Out.StWritten, Out.LtWritten, Out.RefRpsIdx,
         Out.MissingRefs, Out.SliceCount);
   for (i = 0u; i < VCODEC_HEVC_RPS_LT_ENTRIES; i++)
      CHECK(Out.LtIndex[i] == S->OutLtIndex[Frame][i],
            "%s frame %u: out lt index[%u] = %u, dump %u", S->Name, Frame, i,
            Out.LtIndex[i], S->OutLtIndex[Frame][i]);

   if (FieldCheck != 0u) {
      if (Frame == 0u)
         check_main_idr(S, &Table);
      else if (Frame == 1u)
         check_main_p(S, &Table);
   }
}

/*
 * 真实帧上的两组变体，核对入口的两项判定：
 *   - 片头用 SPS 下标的帧把 wNumBitsForShortTermRPSInSlice 改填 0（MPP 解析器
 *     在 SPS 下标时的填法）：仍然出表，写表与参考集表段和 dump 逐字节相同。
 *     hevc-main-1280x720 有 7 个短期集合，探针在它的 P 帧上填的是下标位数 3。
 *   - 第 1 帧把各参考表面的行距加 64：这些参考记进 MissingRefs，错误参考退到
 *     当前帧；当前表面的行距、对齐高度或位深与输出不同时以 CUR_PIC 拒绝。
 * 返回改填 0 之后仍出表的帧数。
 */
static uint32_t
check_variants (const SEG *S, uint8_t *Stream, uint8_t *Priv,
                const VCODEC_HEVC_SURFACE *Surfaces)
{
   static FRAME_INPUT         F;
   static VCODEC_HEVC_SURFACE Local[VCODEC_HEVC_SURFACE_COUNT];
   static RKG_VID_SUB_PRIV    Table;
   VCODEC_HEVC_SLICE          Slice;
   VCODEC_HEVC_BUILD_OUT      Out;
   VCODEC_HEVC_ERROR          Err;
   const RKG_VID_REG_ENTRY   *E;
   uint32_t                   ZeroBits = 0u;
   uint32_t                   Missing;
   uint32_t                   Curr;
   uint32_t                   f;
   uint32_t                   i;

   for (f = 0u; f < S->Frames; f++) {
      if (frame_input(S, f, Stream, Priv, Surfaces, &F) == 0u)
         continue;
      memset(&Err, 0, sizeof(Err));
      if (vcodec_hevc_slice_parse(&F.Pic, F.Slices, F.In.SliceCount, Stream,
                                  F.In.StreamLength, &Slice, &Err) !=
          VCODEC_HEVC_OK) {
         CHECK(0, "%s frame %u: slice parse refused %s = %u", S->Name, f,
               Err.Field != NULL ? Err.Field : "?", Err.Value);
         continue;
      }
      if (Slice.ShortTermRefPicSetSpsFlag == 0u ||
          F.Pic.wNumBitsForShortTermRPSInSlice == 0u)
         continue;

      F.Pic.wNumBitsForShortTermRPSInSlice = 0u;
      memset(&Err, 0, sizeof(Err));
      CHECK(vcodec_hevc_build(&F.In, &Table, &Out, &Err) == VCODEC_HEVC_OK,
            "%s frame %u: bits 0: build refused %s = %u", S->Name, f,
            Err.Field != NULL ? Err.Field : "?", Err.Value);
      CHECK(memcmp(&Table, S->Table[f], RKG_VID_SUB_PRIV_SIZE) == 0,
            "%s frame %u: bits 0: the write table differs from the dump",
            S->Name, f);
      CHECK(memcmp(Priv + VCODEC_HEVC_PRIV_RPS_OFFSET, S->Rps[f],
                   VCODEC_HEVC_PRIV_RPS_SIZE) == 0,
            "%s frame %u: bits 0: the reference set segment differs", S->Name,
            f);
      ZeroBits++;
   }

   if (S->Frames < 2u || frame_input(S, 1u, Stream, Priv, Surfaces, &F) == 0u)
      return ZeroBits;
   Curr = F.Pic.CurrPic.Index7Bits;

   /* 参考表面的行距与当前表面不同。 */
   memcpy(Local, Surfaces, sizeof(Local));
   Missing = S->OutMissingRefs[1];
   for (i = 0u; i < VCODEC_HEVC_REF_LIST_COUNT; i++) {
      uint32_t Index = F.Pic.RefPicList[i].Index7Bits;

      if (F.Pic.RefPicList[i].bPicEntry == 0xFFu || Index == 0x7Fu ||
          Index == Curr)
         continue;
      Local[Index].Stride = S->Stride + 64u;
      Missing |= 1u << i;
   }
   F.In.Surfaces = Local;
   memset(&Err, 0, sizeof(Err));
   memset(&Out, 0, sizeof(Out));
   CHECK(vcodec_hevc_build(&F.In, &Table, &Out, &Err) == VCODEC_HEVC_OK,
         "%s frame 1: ref stride: build refused %s = %u", S->Name,
         Err.Field != NULL ? Err.Field : "?", Err.Value);
   CHECK(Out.MissingRefs == Missing,
         "%s frame 1: ref stride: missing refs 0x%X, expected 0x%X", S->Name,
         Out.MissingRefs, Missing);
   E = find_entry(&Table, 0x210u);
   CHECK(E != NULL && E->Value == Surfaces[Curr].LumaGpu,
         "%s frame 1: ref stride: error ref 0x%08X, expected the current "
         "surface 0x%08X", S->Name, E != NULL ? E->Value : 0u,
         Surfaces[Curr].LumaGpu);

   /* 当前表面的三项各与输出不同一次。 */
   for (i = 0u; i < 3u; i++) {
      static const char *const Fields[3] = {
         "CurrPic.Stride", "CurrPic.HeightAligned", "CurrPic.BitDepth"
      };
      uint32_t Want;

      memcpy(Local, Surfaces, sizeof(Local));
      if (i == 0u)
         Want = Local[Curr].Stride = S->Stride + 64u;
      else if (i == 1u)
         Want = Local[Curr].HeightAligned = S->HeightAligned + 8u;
      else
         Want = Local[Curr].BitDepth = (S->BitDepth == 8u) ? 10u : 8u;
      memset(&Err, 0, sizeof(Err));
      CHECK(vcodec_hevc_build(&F.In, &Table, NULL, &Err) ==
               VCODEC_HEVC_REJ_CUR_PIC &&
            Err.Field != NULL && strcmp(Err.Field, Fields[i]) == 0 &&
            Err.Value == Want,
            "%s frame 1: %s: code %u field %s value %u, expected CUR_PIC %u",
            S->Name, Fields[i], Err.Code,
            Err.Field != NULL ? Err.Field : "?", Err.Value, Want);
   }
   return ZeroBits;
}

/* 一段：表面表与私有表按段的常量准备，逐帧提交。FieldCheck 非 0 时对该段第 0、1
 * 帧另做逐字段核对（只有第一段传 1）。返回 check_variants 改填 0 之后出表的
 * 帧数。 */
static uint32_t
check_segment (const SEG *S, uint32_t FieldCheck)
{
   VCODEC_HEVC_SURFACE Surfaces[VCODEC_HEVC_SURFACE_COUNT];
   VCODEC_HEVC_ERROR   Err;
   uint8_t            *Stream;
   uint8_t            *Priv;
   uint32_t            ZeroBits;
   uint32_t            f;
   uint32_t            i;

   CHECK(S->StreamOff[0] == 0u, "%s: the first stream offset is not 0", S->Name);
   CHECK(S->PrivSize >= VCODEC_HEVC_PRIV_SIZE, "%s: private table %u bytes",
         S->Name, S->PrivSize);
   CHECK(S->SurfaceCount >= 2u && S->SurfaceCount <= VCODEC_HEVC_SURFACE_COUNT,
         "%s: surface count %u", S->Name, S->SurfaceCount);

   Stream = (uint8_t *)malloc(S->StreamSize);
   Priv = (uint8_t *)malloc(S->PrivSize);
   CHECK(Stream != NULL && Priv != NULL, "%s: malloc failed", S->Name);
   if (Stream == NULL || Priv == NULL) {
      free(Stream);
      free(Priv);
      return 0u;
   }

   /* 表面表与 dump 相同：前十七项分配、colmv 有效、同一布局。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   for (i = 0u; i < S->SurfaceCount; i++) {
      Surfaces[i].LumaGpu = S->LumaGpu[i];
      Surfaces[i].ColmvGpu = S->ColmvGpu[i];
      Surfaces[i].Stride = S->Stride;
      Surfaces[i].HeightAligned = S->HeightAligned;
      Surfaces[i].BitDepth = S->BitDepth;
      Surfaces[i].ColmvValid = 1u;
   }

   memset(Priv, 0, S->PrivSize);
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_hevc_priv_init(Priv, S->PrivSize, &Err) == VCODEC_HEVC_OK,
         "%s: priv init refused %s = %u", S->Name,
         Err.Field != NULL ? Err.Field : "?", Err.Value);

   for (f = 0u; f < S->Frames; f++)
      check_frame(S, f, FieldCheck, Stream, Priv, Surfaces);
   ZeroBits = check_variants(S, Stream, Priv, Surfaces);

   free(Stream);
   free(Priv);
   return ZeroBits;
}

static void
test_vectors (void)
{
   uint32_t s;
   uint32_t Frames = 0u;
   uint32_t ZeroBits = 0u;

   for (s = 0u; s < (sizeof(Segments) / sizeof(Segments[0])); s++) {
      ZeroBits += check_segment(&Segments[s], (s == 0u) ? 1u : 0u);
      Frames += Segments[s].Frames;
   }
   /* 至少一帧走到"SPS 下标、位数改填 0"的变体，否则那组核对没有输入。 */
   CHECK(ZeroBits > 0u, "no frame uses an SPS index with nonzero RPS bits");
   printf("vectors: %u segments, %u frames, %u frames with RPS bits 0\n",
          (unsigned)(sizeof(Segments) / sizeof(Segments[0])), Frames,
          ZeroBits);
}

int
main (void)
{
   test_vectors();

   if (failures) {
      printf("vcodec_hevc_vectors: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_hevc_vectors: all passed\n");
   return 0;
}
