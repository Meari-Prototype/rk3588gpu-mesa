/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 真实输入单测：按 vdecprobe -dump -c 出的数组重建库的输入，逐帧调
 * vcodec_vp9_build，把写表、差分表与出参和数组里的值逐字节核对。
 *
 * 三段 libvpx v1.17.0 一致性码流（vp90-2-09-lf_deltas、vp90-2-02-size-66x66、
 * vp92-2-20-10bit-yuv420，共 54 个提交帧，覆盖关键帧、帧间帧、隐藏帧与 10 位）。
 * 每帧的 DXVA 结构、码流字节、表面假地址、码流长度与库的输出都在
 * vcodec_vp9_vectors_data.h 里；地址从 0x20000000 起按 4 KiB 排，开发板预留区
 * [0x200000, 0x10200000) 判通过。跨帧按提交顺序过 vcodec_vp9_state_init 之后的
 * 每一帧：上下文选择、段图轮换、上一帧信息与上一帧 colmv 的跨帧流转由逐字节
 * 断言覆盖（任何一帧的跨帧值错，后面帧的写表就与数组对不上）。
 *
 * lf-deltas 段的关键帧（第 0 帧）与第一个帧间帧（第 1 帧）另逐字段核对参数段与
 * 地址段：期望值按 VP9 寄存器字段的语义手算，依据写在用例注释里；压缩头的变换
 * 模式与参考方式两项由离线的 libvpx 次序布尔解码独立解出
 * （tx_mode 都是 4 = TX_MODE_SELECT，帧间帧参考方式 0 = 单参考；解出的全部
 * 更新标志与差分表前半逐位一致，三方核对成立）。
 * 文档：VID-REG-VP9
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vcodec_vp9.h"
#include "vdpu381_vp9_regs.h"
#include "vcodec_vp9_vectors_data.h"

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

#define VEC_SURFACES 10u

typedef struct {
   const char                       *Name;
   uint32_t                          Frames;       /* 提交帧数（pic/slice/delta/table 的项数） */
   uint32_t                          DecodeFrames; /* 解码顺序帧数（stream_bytes 的项数） */
   uint32_t                          StreamGpu;
   uint32_t                          CtxGpu;
   uint32_t                          SegMapGpu;
   uint32_t                          RcbGpu;
   uint32_t                          PerFrameGpu;
   uint32_t                          Stride;
   uint32_t                          HeightAligned;
   uint32_t                          BitDepth;
   uint32_t                          Width;
   uint32_t                          Height;
   uint32_t                          StreamSize;
   uint32_t                          PerFrameSize;
   const uint32_t                   *LumaGpu;
   const uint32_t                   *ColmvGpu;
   const uint32_t                   *StreamBytes;
   const uint32_t                   *ShowExisting;
   const uint32_t                   *StreamOff;
   const uint8_t                    *StreamData;
   const uint8_t                   (*Pic)[sizeof(DXVA_PicParams_VP9)];
   const uint8_t                   (*Slice)[sizeof(DXVA_Slice_VPx_Short)];
   const uint8_t                   (*Delta)[VCODEC_VP9_DELTA_SIZE];
   const uint8_t                   (*Table)[RKG_VID_SUB_PRIV_SIZE];
   const uint32_t                   *OutCtx;
   const uint32_t                   *OutValid;
   const uint32_t                   *OutRotate;
   const uint32_t                   *OutMissing;
} SEG;

static const SEG Segments[] = {
   {
      "vp9-conf-lf-deltas", 32u, 32u,
      k_dump_vp9_conf_lf_deltas_stream_gpu, k_dump_vp9_conf_lf_deltas_ctx_gpu,
      k_dump_vp9_conf_lf_deltas_segmap_gpu, k_dump_vp9_conf_lf_deltas_rcb_gpu,
      k_dump_vp9_conf_lf_deltas_perframe_gpu,
      k_dump_vp9_conf_lf_deltas_stride, k_dump_vp9_conf_lf_deltas_height_aligned,
      k_dump_vp9_conf_lf_deltas_bit_depth, k_dump_vp9_conf_lf_deltas_width,
      k_dump_vp9_conf_lf_deltas_height, k_dump_vp9_conf_lf_deltas_stream_size,
      k_dump_vp9_conf_lf_deltas_perframe_size,
      k_dump_vp9_conf_lf_deltas_luma_gpu, k_dump_vp9_conf_lf_deltas_colmv_gpu,
      k_dump_vp9_conf_lf_deltas_stream_bytes, k_dump_vp9_conf_lf_deltas_show_existing,
      k_dump_vp9_conf_lf_deltas_stream_off, k_dump_vp9_conf_lf_deltas_stream_data,
      k_dump_vp9_conf_lf_deltas_pic, k_dump_vp9_conf_lf_deltas_slice,
      k_dump_vp9_conf_lf_deltas_delta, k_dump_vp9_conf_lf_deltas_table,
      k_dump_vp9_conf_lf_deltas_out_ctx, k_dump_vp9_conf_lf_deltas_out_ctx_valid,
      k_dump_vp9_conf_lf_deltas_out_seg_rotate, k_dump_vp9_conf_lf_deltas_out_missing_mask,
   },
   {
      "vp9-conf-size-66x66", 11u, 11u,
      k_dump_vp9_conf_size_66x66_stream_gpu, k_dump_vp9_conf_size_66x66_ctx_gpu,
      k_dump_vp9_conf_size_66x66_segmap_gpu, k_dump_vp9_conf_size_66x66_rcb_gpu,
      k_dump_vp9_conf_size_66x66_perframe_gpu,
      k_dump_vp9_conf_size_66x66_stride, k_dump_vp9_conf_size_66x66_height_aligned,
      k_dump_vp9_conf_size_66x66_bit_depth, k_dump_vp9_conf_size_66x66_width,
      k_dump_vp9_conf_size_66x66_height, k_dump_vp9_conf_size_66x66_stream_size,
      k_dump_vp9_conf_size_66x66_perframe_size,
      k_dump_vp9_conf_size_66x66_luma_gpu, k_dump_vp9_conf_size_66x66_colmv_gpu,
      k_dump_vp9_conf_size_66x66_stream_bytes, k_dump_vp9_conf_size_66x66_show_existing,
      k_dump_vp9_conf_size_66x66_stream_off, k_dump_vp9_conf_size_66x66_stream_data,
      k_dump_vp9_conf_size_66x66_pic, k_dump_vp9_conf_size_66x66_slice,
      k_dump_vp9_conf_size_66x66_delta, k_dump_vp9_conf_size_66x66_table,
      k_dump_vp9_conf_size_66x66_out_ctx, k_dump_vp9_conf_size_66x66_out_ctx_valid,
      k_dump_vp9_conf_size_66x66_out_seg_rotate, k_dump_vp9_conf_size_66x66_out_missing_mask,
   },
   {
      "vp9-conf-10bit-yuv420", 11u, 11u,
      k_dump_vp9_conf_10bit_yuv420_stream_gpu, k_dump_vp9_conf_10bit_yuv420_ctx_gpu,
      k_dump_vp9_conf_10bit_yuv420_segmap_gpu, k_dump_vp9_conf_10bit_yuv420_rcb_gpu,
      k_dump_vp9_conf_10bit_yuv420_perframe_gpu,
      k_dump_vp9_conf_10bit_yuv420_stride, k_dump_vp9_conf_10bit_yuv420_height_aligned,
      k_dump_vp9_conf_10bit_yuv420_bit_depth, k_dump_vp9_conf_10bit_yuv420_width,
      k_dump_vp9_conf_10bit_yuv420_height, k_dump_vp9_conf_10bit_yuv420_stream_size,
      k_dump_vp9_conf_10bit_yuv420_perframe_size,
      k_dump_vp9_conf_10bit_yuv420_luma_gpu, k_dump_vp9_conf_10bit_yuv420_colmv_gpu,
      k_dump_vp9_conf_10bit_yuv420_stream_bytes, k_dump_vp9_conf_10bit_yuv420_show_existing,
      k_dump_vp9_conf_10bit_yuv420_stream_off, k_dump_vp9_conf_10bit_yuv420_stream_data,
      k_dump_vp9_conf_10bit_yuv420_pic, k_dump_vp9_conf_10bit_yuv420_slice,
      k_dump_vp9_conf_10bit_yuv420_delta, k_dump_vp9_conf_10bit_yuv420_table,
      k_dump_vp9_conf_10bit_yuv420_out_ctx, k_dump_vp9_conf_10bit_yuv420_out_ctx_valid,
      k_dump_vp9_conf_10bit_yuv420_out_seg_rotate, k_dump_vp9_conf_10bit_yuv420_out_missing_mask,
   },
};

static VCODEC_VP9_SURFACE Surfaces[128];
static VCODEC_VP9_STATE   State;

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
 * 行缓冲十类的块内偏移，352×240 的手算：宽高按 64 取整是 384×256，每类
 * align(系数 × 维, 64) 字节依次排（vcodec_layout.c 的公共算式与系数）：去块
 * 384×22 = 0x2100（偏移 0）、帧内 384×6 = 0x900（偏移 0x2100）、变换行 384
 * （偏移 0x2A00）、码流行 384×3 = 0x480（偏移 0x2B80）、帧间行 0x3000、
 * SAO 0x3900、FBC 384×11 = 0x1080（偏移 0x4200）、变换列 256（偏移 0x5280）、
 * 帧间列 256×3（偏移 0x5380）、滤波列 256×67（偏移 0x5680），合计 39296 与
 * 段头的 rcb_size 一致。表按寄存器号排。
 */
static const struct {
   uint32_t Reg;
   uint32_t Offset;
} VecRcb352[10] = {
   { 0x214u, 0x2100u },  /* reg133 帧内（行） */
   { 0x218u, 0x2A00u },  /* reg134 变换（行） */
   { 0x21Cu, 0x5280u },  /* reg135 变换（列） */
   { 0x220u, 0x2B80u },  /* reg136 码流（行） */
   { 0x224u, 0x3000u },  /* reg137 帧间（行） */
   { 0x228u, 0x5380u },  /* reg138 帧间（列） */
   { 0x22Cu, 0x0000u },  /* reg139 去块 */
   { 0x230u, 0x3900u },  /* reg140 SAO */
   { 0x234u, 0x4200u },  /* reg141 FBC */
   { 0x238u, 0x5680u },  /* reg142 滤波（列） */
};

/*
 * lf-deltas 第 0 帧的手算期望。输入（数据文件的 pic[0] 与段头）：关键帧
 * （frame_type 0）、show_frame 1、refresh_frame_context 1、frame_parallel 0、
 * 352×240、qindex 91（非无损）、interp_filter 0（八抽头固定）、无段、无参考
 * （ref_frame_map 与 frame_refs 全 127）、非压缩头 18 字节、MPP 实运行读出的压缩头
 * 147 字节、帧长 27747。压缩头解出 tx_mode 4（TX_MODE_SELECT）。初状态
 * （vcodec_vp9_state_init）：四上下文无效、轮换标志 1、上一帧信息全 0。
 *   - reg065 帧号：初值 0 的下一号是 1。
 *   - reg067～074 上一帧段 feature：初状态掩码与数据全 0，寄存器 0。
 *   - reg075：帧内帧 mode_deltas 两位清 0；关键帧轮换段图（bit15）；上一帧
 *     显示、段使能与尺寸相同是初值 0；last_intra_only 按 MPP 对本帧置 1。
 *     开发板实测的错误值是 0x00008000，正确值是 0x00048000。
 *   - reg076：压缩头的 tx_mode 4，帧内帧参考方式固定单参考 0。
 *   - reg078：帧长减压缩头 27747 − 147 = 27600 = 0x6BD0（MPP 解析器实运行值）。
 *   - reg079～087：三个参考都缺失，MPP 只回退地址，行距与平面大小保持 0。
 *   - reg088～093 帧内帧写 0；reg094 帧内帧写 0。
 *   - reg095～097 缺失参考帧号 0；reg098 col 帧号：本帧显示锁存本帧号 1；
 *     reg099 读缺省表写 0；reg100 轮换帧写 0。
 *   - reg103：位 20 更新使能恒 1、位 21 刷新使能（非并行解码）1、位 22 写回
 *     = refresh_frame_context 1、位 23 帧内 1；位 24 变换刷新只在帧间帧、
 *     位 28 插值刷新只在非帧内且可切换、位 29 本帧高精度（本帧 0）全 0；
 *     位 25～27 参考方式三开关恒 1；位 30 上一帧是帧内帧：初状态 0；位 31
 *     恒 0。合计 0x0EF00000。
 *   - reg106～111 参考编码宽高：缺失时保持 0。
 * 地址段：reg128/129 码流起点；130 输出、131 当前 colmv、132 按 MPP 写 0；133～142 行缓冲（上面的手算偏移）；143～159 写 0；160 差分表 =
 * 每帧块；161 写 0；162 读缺省表 = 上下文块 + 0；163 写 0；164～166 缺失
 * 参考填当前表面 0 的亮度地址；167 计数区 = 每帧块 + 8192；168 关键帧与过去
 * 独立，读上下文块 + 40960 的全 0 段图区；169 按轮换标志 1 取段图第 1 块（块
 * 4 KiB：24 超块 × 32 字节取整）；170 关键帧指当前表面 0 自己的 colmv；
 * 171 写 0；172 写回第 0 个上下文 = 上下文块 + 8192；173～179 写 0；180 缩放
 * 表写 0；181～183 参考缺失填当前表面 0 的 colmv；184～196 写 0；197 CABAC
 * 表写 0。
 */
static void
check_lfdeltas_key_frame (const SEG *S, const RKG_VID_SUB_PRIV *Out)
{
   uint32_t i;

   expect_reg(S->Name, 0u, Out, 0x100u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x104u, 1u, 0u);
   expect_reg(S->Name, 0u, Out, 0x108u, 0u, 0u);
   for (i = 0u; i < 8u; i++)
      expect_reg(S->Name, 0u, Out, 0x10Cu + 4u * i, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x12Cu, 0x00048000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x130u, 4u, 0u);
   expect_reg(S->Name, 0u, Out, 0x134u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x138u, 27747u - 147u, 0u);
   for (i = 0u; i < 9u; i++)
      expect_reg(S->Name, 0u, Out, 0x13Cu + 4u * i, 0u, 0u);
   for (i = 0u; i < 6u; i++)
      expect_reg(S->Name, 0u, Out, 0x160u + 4u * i, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x178u, 0u, 0u);
   for (i = 0u; i < 3u; i++)
      expect_reg(S->Name, 0u, Out, 0x17Cu + 4u * i, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x188u, 1u, 0u);
   expect_reg(S->Name, 0u, Out, 0x18Cu, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x190u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x194u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x198u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x19Cu, 0x0EF00000u, 0u);
   expect_reg(S->Name, 0u, Out, 0x1A0u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x1A4u, 0u, 0u);
   for (i = 0u; i < 3u; i++) {
      expect_reg(S->Name, 0u, Out, 0x1A8u + 8u * i, 0u, 0u);
      expect_reg(S->Name, 0u, Out, 0x1ACu + 8u * i, 0u, 0u);
   }
   expect_reg(S->Name, 0u, Out, 0x1C0u, 0u, 0u);

   expect_reg(S->Name, 0u, Out, 0x200u, S->StreamGpu, 1u);
   expect_reg(S->Name, 0u, Out, 0x204u, S->StreamGpu, 1u);
   expect_reg(S->Name, 0u, Out, 0x208u, S->LumaGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x20Cu, S->ColmvGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x210u, 0u, 1u);
   for (i = 0u; i < 10u; i++)
      expect_reg(S->Name, 0u, Out, VecRcb352[i].Reg, S->RcbGpu + VecRcb352[i].Offset, 1u);
   for (i = 0u; i < 17u; i++)
      expect_reg(S->Name, 0u, Out, 0x23Cu + 4u * i, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x280u, S->PerFrameGpu, 1u);
   expect_reg(S->Name, 0u, Out, 0x284u, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x288u, S->CtxGpu, 1u);
   expect_reg(S->Name, 0u, Out, 0x28Cu, 0u, 0u);
   for (i = 0u; i < 3u; i++)
      expect_reg(S->Name, 0u, Out, 0x290u + 4u * i, S->LumaGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x29Cu, S->PerFrameGpu + 8192u, 1u);
   expect_reg(S->Name, 0u, Out, 0x2A0u,
              S->CtxGpu + VCODEC_VP9_ZERO_SEGMAP_OFFSET, 1u);
   expect_reg(S->Name, 0u, Out, 0x2A4u, S->SegMapGpu + 4096u, 1u);
   expect_reg(S->Name, 0u, Out, 0x2A8u, S->ColmvGpu[0], 1u);
   expect_reg(S->Name, 0u, Out, 0x2ACu, 0u, 1u);
   expect_reg(S->Name, 0u, Out, 0x2B0u, S->CtxGpu + 8192u, 1u);
   for (i = 0u; i < 7u; i++)
      expect_reg(S->Name, 0u, Out, 0x2B4u + 4u * i, 0u, 0u);
   expect_reg(S->Name, 0u, Out, 0x2D0u, 0u, 1u);
   for (i = 0u; i < 3u; i++)
      expect_reg(S->Name, 0u, Out, 0x2D4u + 4u * i, S->ColmvGpu[0], 1u);
   for (i = 0u; i < 13u; i++)
      expect_reg(S->Name, 0u, Out, 0x2E0u + 4u * i, 0u, 1u);
   expect_reg(S->Name, 0u, Out, 0x314u, 0u, 1u);
}

/*
 * lf-deltas 第 1 帧的手算期望。输入（pic[1] 与段头）：帧间帧（frame_type 1）、
 * show_frame 0（隐藏帧）、refresh_frame_context 1、frame_parallel 0、
 * frame_context_idx 1、allow_high_precision_mv 1、interp_filter 4（可切换）、
 * 352×240（与上一帧同尺寸）、qindex 102、无段、ref_deltas [1, 0, -1, -1] 与
 * mode_deltas [0, 0]、非压缩头 10 字节、MPP 实运行读出的压缩头 92 字节、帧长 12432。压缩头
 * 离线解出 tx_mode 4、参考方式 0（三个符号偏置全 0，复合参考不允许，固定单
 * 参考）。提交第 0 帧后的状态：帧号 1、上下文 0 有效（refresh 1）、表面 0
 * 的解码帧号 1、col 帧号 1（第 0 帧显示）、段图轮换标志翻成 0、segid 帧号 1、
 * 上一帧显示 1、上一帧帧内 1、上一帧 colmv 为表面 0（首帧提交时建立的回退值）、上一帧
 * ref/mode deltas 与段 feature 用第 0 帧的值。
 *   - reg065 帧号 2；reg067～074 上一帧段 feature 仍全 0（第 0 帧无段）。
 *   - reg075：帧间帧 mode_deltas 取上一帧 [0,0] 打包 0；本帧不轮换（段关闭、
 *     尺寸相同、非帧内、非容错）bit15 = 0；上一帧显示 bit17、上一帧帧内
 *     bit18、尺寸相同 bit19 全 1。合计 0x000E0000。
 *   - reg076：tx_mode 4、参考方式 0。
 *   - reg078：12432 − 92 = 12340 = 0x3034。
 *   - reg079～087：三个参考都指表面 0，行距与亮度平面取表面 0 自己的值
 *     （与当前表面同布局，0x30/0x3000）。
 *   - reg088～093：帧间帧写缩放 (参考宽 << 14) / 宽 = 16384 = 0x4000（参考
 *     与本帧同尺寸）。
 *   - reg094：上一帧（关键帧）的 ref_deltas [1, 0, -1, -1] 按 7 位补码打包
 *     1 | 0<<7 | 127<<14 | 127<<21 = 0x0FFFC001。
 *   - reg095～097：三个参考都是表面 0，取它的解码帧号 1；reg098 隐藏帧沿用
 *     col 帧号 1；reg099 上下文 1 无效读缺省表写 0；reg100 不轮换取 segid
 *     帧号 1。
 *   - reg103：位 20～22 与位 25～27 同前全 1；位 23 帧内 0；位 24 变换刷新
 *     （tx_mode 4）1；位 28 插值刷新（可切换）1；位 29 本帧高精度 1；位 30
 *     上一帧是帧内帧（关键帧）1；位 31 恒 0。合计 0x7F700000。
 *   - reg106～111：三个参考的编码宽高取 ref_frame_map[0]（表面 0）的 352/240。
 * 地址段：reg130 与 reg131 取当前表面 1，reg132 按 MPP 写 0；133～142 行缓冲同第 0 帧；160 每帧块、
 * 162 缺省表（上下文 1 无效）、164～166 参考填表面 0、167 计数区同前；168/
 * 169 本帧不轮换：168 = 第 1 块（关键帧写出的那一块；本帧不容错、尺寸不变，
 * 不读全 0 区）、169 = 第 0 块（块 4 KiB，同上）；170 仍取第 0 帧表面 0 的 colmv（当前输出另记，不改变本帧参考）；172 写回上下文 1 = 上下
 * 文块 + 16384；181～183 参考表面 0 的 colmv。
 */
static void
check_lfdeltas_inter_frame (const SEG *S, const RKG_VID_SUB_PRIV *Out)
{
   uint32_t i;

   expect_reg(S->Name, 1u, Out, 0x100u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x104u, 2u, 0u);
   expect_reg(S->Name, 1u, Out, 0x108u, 0u, 0u);
   for (i = 0u; i < 8u; i++)
      expect_reg(S->Name, 1u, Out, 0x10Cu + 4u * i, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x12Cu, 0x000E0000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x130u, 4u, 0u);
   expect_reg(S->Name, 1u, Out, 0x134u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x138u, 12432u - 92u, 0u);
   for (i = 0u; i < 6u; i++)
      expect_reg(S->Name, 1u, Out, 0x13Cu + 4u * i, 768u / 16u, 0u);
   for (i = 0u; i < 3u; i++)
      expect_reg(S->Name, 1u, Out, 0x154u + 4u * i, 768u * 256u / 16u, 0u);
   for (i = 0u; i < 6u; i++)
      expect_reg(S->Name, 1u, Out, 0x160u + 4u * i, 1u << 14, 0u);
   expect_reg(S->Name, 1u, Out, 0x178u, 0x0FFFC001u, 0u);
   for (i = 0u; i < 3u; i++)
      expect_reg(S->Name, 1u, Out, 0x17Cu + 4u * i, 1u, 0u);
   expect_reg(S->Name, 1u, Out, 0x188u, 1u, 0u);
   expect_reg(S->Name, 1u, Out, 0x18Cu, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x190u, 1u, 0u);
   expect_reg(S->Name, 1u, Out, 0x194u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x198u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x19Cu, 0x7F700000u, 0u);
   expect_reg(S->Name, 1u, Out, 0x1A0u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x1A4u, 0u, 0u);
   for (i = 0u; i < 3u; i++) {
      expect_reg(S->Name, 1u, Out, 0x1A8u + 8u * i, 352u, 0u);
      expect_reg(S->Name, 1u, Out, 0x1ACu + 8u * i, 240u, 0u);
   }
   expect_reg(S->Name, 1u, Out, 0x1C0u, 0u, 0u);

   expect_reg(S->Name, 1u, Out, 0x200u, S->StreamGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x204u, S->StreamGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x208u, S->LumaGpu[1], 1u);
   expect_reg(S->Name, 1u, Out, 0x20Cu, S->ColmvGpu[1], 1u);
   expect_reg(S->Name, 1u, Out, 0x210u, 0u, 1u);
   for (i = 0u; i < 10u; i++)
      expect_reg(S->Name, 1u, Out, VecRcb352[i].Reg, S->RcbGpu + VecRcb352[i].Offset, 1u);
   for (i = 0u; i < 17u; i++)
      expect_reg(S->Name, 1u, Out, 0x23Cu + 4u * i, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x280u, S->PerFrameGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x284u, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x288u, S->CtxGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x28Cu, 0u, 0u);
   for (i = 0u; i < 3u; i++)
      expect_reg(S->Name, 1u, Out, 0x290u + 4u * i, S->LumaGpu[0], 1u);
   expect_reg(S->Name, 1u, Out, 0x29Cu, S->PerFrameGpu + 8192u, 1u);
   expect_reg(S->Name, 1u, Out, 0x2A0u, S->SegMapGpu + 4096u, 1u);
   expect_reg(S->Name, 1u, Out, 0x2A4u, S->SegMapGpu, 1u);
   expect_reg(S->Name, 1u, Out, 0x2A8u, S->ColmvGpu[0], 1u);
   expect_reg(S->Name, 1u, Out, 0x2ACu, 0u, 1u);
   expect_reg(S->Name, 1u, Out, 0x2B0u, S->CtxGpu + 16384u, 1u);
   for (i = 0u; i < 7u; i++)
      expect_reg(S->Name, 1u, Out, 0x2B4u + 4u * i, 0u, 0u);
   expect_reg(S->Name, 1u, Out, 0x2D0u, 0u, 1u);
   for (i = 0u; i < 3u; i++)
      expect_reg(S->Name, 1u, Out, 0x2D4u + 4u * i, S->ColmvGpu[0], 1u);
   for (i = 0u; i < 13u; i++)
      expect_reg(S->Name, 1u, Out, 0x2E0u + 4u * i, 0u, 1u);
   expect_reg(S->Name, 1u, Out, 0x314u, 0u, 1u);
}

/*
 * reg099（概率表的参考帧号）在这批码流里不为 0 的提交帧：本帧读的上下文在
 * 别的上下文被写回之后仍有效，交回它自己最近一次写回时的帧号。期望值取 MPP
 * 的解析器与 HAL 对同一码流写出的值（寄存器对照测试台 regoracle -mpp-dump 的
 * 读数，MPP 的 hal_vp9d_vdpu34x.c 第 582～597 行的 prob_ref_poc）。其余提交帧
 * 的 reg099 为 0，由逐字节断言覆盖。
 */
static const struct {
   const char *Segment;
   uint32_t    Submit;
   uint32_t    ProbFrameNum;
} VecProbFrameNum[] = {
   { "vp9-conf-lf-deltas",    2u,  1u },
   { "vp9-conf-lf-deltas",    15u, 2u },
   { "vp9-conf-lf-deltas",    16u, 15u },
   { "vp9-conf-size-66x66",   2u,  1u },
   { "vp9-conf-10bit-yuv420", 2u,  1u },
};

/* 一帧：按数组重建输入，调库，逐字节核对写表与差分表，出参逐项核对。 */
static void
check_frame (const SEG *S, uint32_t DecodeIndex, uint32_t SubmitIndex,
             uint32_t FieldCheck, uint8_t *Stream, uint8_t *PerFrame)
{
   DXVA_PicParams_VP9   Pic;
   DXVA_Slice_VPx_Short Slice;
   VCODEC_VP9_BUILD_IN  In;
   VCODEC_VP9_BUILD_OUT Out;
   VCODEC_VP9_ERROR     Err;
   RKG_VID_SUB_PRIV     Table;
   uint32_t             Ret;
   uint32_t             Bytes;

   memcpy(&Pic, S->Pic[SubmitIndex], sizeof(Pic));
   memcpy(&Slice, S->Slice[SubmitIndex], sizeof(Slice));
   Bytes = S->StreamBytes[DecodeIndex];
   CHECK(Slice.BSNALunitDataLocation == 0u && Slice.wBadSliceChopping == 0u &&
         Slice.SliceBytesInBuffer == Bytes,
         "%s frame %u: the slice control does not match the stream length", S->Name,
         DecodeIndex);
   CHECK(S->StreamOff[SubmitIndex + 1u] - S->StreamOff[SubmitIndex] == Bytes,
         "%s frame %u: the stream bytes are %u long, expected %u", S->Name,
         DecodeIndex, S->StreamOff[SubmitIndex + 1u] - S->StreamOff[SubmitIndex],
         Bytes);

   memset(Stream, 0, S->StreamSize);
   memcpy(Stream, S->StreamData + S->StreamOff[SubmitIndex], Bytes);
   memset(PerFrame, 0, S->PerFrameSize);
   memset(&In, 0, sizeof(In));
   memset(&Out, 0, sizeof(Out));
   memset(&Err, 0, sizeof(Err));
   In.Pic = &Pic;
   In.Slices = &Slice;
   In.SliceCount = 1u;
   In.StreamGpu = S->StreamGpu;
   In.StreamCpu = Stream;
   In.StreamCapacity = S->StreamSize;
   In.Surfaces = Surfaces;
   In.OutputStride = S->Stride;
   In.OutputHeight = S->HeightAligned;
   In.CtxGpu = S->CtxGpu;
   In.SegMapGpu = S->SegMapGpu;
   In.RcbGpu = S->RcbGpu;
   In.PerFrameGpu = S->PerFrameGpu;
   In.PerFrameCpu = PerFrame;
   In.ResvStart = VEC_RESV_START;
   In.ResvSize = VEC_RESV_SIZE;
   In.TimeoutThreshold = 0u;

   Ret = vcodec_vp9_build(&In, &State, &Table, &Out, &Err);
   CHECK(Ret == VCODEC_VP9_OK, "%s frame %u: build refused %s = %u", S->Name,
         DecodeIndex, Err.Field != NULL ? Err.Field : "?", Err.Value);
   if (Ret != VCODEC_VP9_OK)
      return;
   CHECK(memcmp(&Table, S->Table[SubmitIndex], RKG_VID_SUB_PRIV_SIZE) == 0,
         "%s frame %u: the write table differs from the dump", S->Name, DecodeIndex);
   CHECK(memcmp(PerFrame, S->Delta[SubmitIndex], VCODEC_VP9_DELTA_SIZE) == 0,
         "%s frame %u: the delta table differs from the dump", S->Name, DecodeIndex);
   CHECK(Out.Ctx == S->OutCtx[SubmitIndex] &&
         Out.CtxValid == S->OutValid[SubmitIndex] &&
         Out.SegRotate == S->OutRotate[SubmitIndex] &&
         Out.MissingMask == S->OutMissing[SubmitIndex],
         "%s frame %u: out ctx=%u valid=%u rotate=%u missing=0x%X, dump %u/%u/%u/0x%X",
         S->Name, DecodeIndex, Out.Ctx, Out.CtxValid, Out.SegRotate, Out.MissingMask,
         S->OutCtx[SubmitIndex], S->OutValid[SubmitIndex], S->OutRotate[SubmitIndex],
         S->OutMissing[SubmitIndex]);

   {
      uint32_t i;

      for (i = 0u; i < sizeof(VecProbFrameNum) / sizeof(VecProbFrameNum[0]); i++) {
         if (strcmp(VecProbFrameNum[i].Segment, S->Name) == 0 &&
             VecProbFrameNum[i].Submit == SubmitIndex)
            expect_reg(S->Name, DecodeIndex, &Table, 0x18Cu,
                       VecProbFrameNum[i].ProbFrameNum, 0u);
      }
   }

   if (FieldCheck != 0u) {
      if (SubmitIndex == 0u)
         check_lfdeltas_key_frame(S, &Table);
      else if (SubmitIndex == 1u)
         check_lfdeltas_inter_frame(S, &Table);
      else if (SubmitIndex == 2u)
         /* 第 1 帧是隐藏帧，第 2 帧仍读关键帧表面 0 的 colmv，不能提前
          * 换成隐藏帧表面 1。 */
         expect_reg(S->Name, 2u, &Table, 0x2A8u, S->ColmvGpu[0], 1u);
   }
}

/* 一段：表面表与跨帧状态按段的常量准备，按解码顺序逐帧提交。FieldCheck 非 0
 * 时对该段第 0、1 帧另做逐字段核对（只有 lf-deltas 段传 1）。 */
static void
check_segment (const SEG *S, uint32_t FieldCheck)
{
   uint8_t  *Stream;
   uint8_t  *PerFrame;
   uint32_t  f;
   uint32_t  Submitted = 0u;

   /* 码流数组的前缀和与帧长一致（stream_off 是提交帧的累计，show_existing
 的帧不占码流，这批向量里没有这种帧，两者长度相同）。 */
   CHECK(S->StreamOff[0] == 0u, "%s: the first stream offset is not 0", S->Name);
   CHECK(S->StreamOff[S->Frames] == S->StreamOff[S->DecodeFrames],
         "%s: the stream data ends at %u, prefix sum %u", S->Name,
         S->StreamOff[S->DecodeFrames], S->StreamOff[S->Frames]);

   Stream = (uint8_t *)malloc(S->StreamSize);
   PerFrame = (uint8_t *)malloc(S->PerFrameSize);
   CHECK(Stream != NULL && PerFrame != NULL, "%s: malloc failed", S->Name);
   if (Stream == NULL || PerFrame == NULL) {
      free(Stream);
      free(PerFrame);
      return;
   }

   memset(Surfaces, 0, sizeof(Surfaces));
   for (f = 0u; f < VEC_SURFACES; f++) {
      Surfaces[f].YAddress = S->LumaGpu[f];
      Surfaces[f].ColmvAddress = S->ColmvGpu[f];
      Surfaces[f].Stride = S->Stride;
      Surfaces[f].HeightAligned = S->HeightAligned;
      Surfaces[f].BitDepth = S->BitDepth;
      Surfaces[f].Width = S->Width;
      Surfaces[f].Height = S->Height;
   }
   CHECK(vcodec_vp9_state_init(&State) == VCODEC_VP9_STATE_OK,
         "%s: state_init refused", S->Name);

   for (f = 0u; f < S->DecodeFrames; f++) {
      if (S->ShowExisting[f] != 0u)
         continue;
      check_frame(S, f, Submitted, FieldCheck, Stream, PerFrame);
      Submitted++;
   }
   CHECK(Submitted == S->Frames, "%s: %u frame(s) submitted, dump has %u",
         S->Name, Submitted, S->Frames);

   free(Stream);
   free(PerFrame);
}

static void
test_vectors (void)
{
   uint32_t s;
   uint32_t Frames = 0u;

   for (s = 0u; s < (sizeof(Segments) / sizeof(Segments[0])); s++) {
      check_segment(&Segments[s], (s == 0u) ? 1u : 0u);
      Frames += Segments[s].Frames;
   }
   printf("vectors: %u segments, %u frames\n",
          (unsigned)(sizeof(Segments) / sizeof(Segments[0])), Frames);
}

int
main (void)
{
   test_vectors();

   if (failures) {
      printf("vcodec_vp9_vectors: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_vp9_vectors: all passed\n");
   return 0;
}
