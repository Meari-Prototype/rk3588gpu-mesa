/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-H264

/*
 * H.264 的 SPS/PPS 格。
 *
 * 硬件按片头里的 pps_id 取参数集格，格的基址由 reg161 给出，每格 48 字节。
 * 本模块把标准 DXVA 的图像参数写成一份 48 字节的参数集，再复制到全部 256 格，
 * 因此片头取哪一格都一样。
 *
 * 格的位序与主线的 rkvdec_sps、rkvdec_pps 两个紧凑结构一致：同一字节内从低位
 * 数起，字段的取值也从低位先写。SPS 占前 32 字节，PPS 占后 16 字节；SPS 的
 * 起头 13 位（sps_id、profile_idc、constraint_set3_flag）与 PPS 的起头 13 位
 * （pps_id、sps_id）固定写全 1，硬件不检查这三个字段。MVC 关闭：扩展使能位写 1、
 * 层数写 1，扩展区的 view_id 与参考列表全为 0。qpprime_y_zero_transform_bypass_flag
 * 固定写 0，DXVA 结构里没有对应的取值。
 *
 * SPS 的高度字段与 MPP、主线相同，写 PicHeightInMapUnits：帧编码时等于帧的宏块
 * 行数，场编码与 MBAFF（frame_mbs_only_flag 为 0）时是帧的宏块行数的一半。DXVA
 * 给的 wFrameHeightInMbsMinus1 是帧高，本模块按 frame_mbs_only_flag 折算。
 *
 * PPS 的末 32 位写缩放表的 GPU 地址，末 32 位之后接 16 位长期参考位图与 16 位
 * 层号位图。主线把缩放表地址写进这一格，理由是有些帧会用到格里的地址而不是
 * reg180；本库同样写地址，与 reg180 恒写地址的做法一致。DXVA 结构没有 MVC 的
 * 层号，层号位图写 0。
 *
 * 色度与位深照 MPP 的写法原样写入：chroma_format_idc 占 2 位，两个位深各占 3 位
 * （hal_h264d_vdpu34x.c 的 146～148 行）。收 4:0:0 与 4:2:0 两种色度、8 位与 10 位
 * 两种位深；单色只在 8 位（H.264 7.3.2.1.1 只在 profile_idc 为 66、77、88、100
 * 时允许 chroma_format_idc 为 0，Main10 是 110、4:2:2 是 122）。
 *
 * 不支持的取值在写之前返回原因码与字段名、取值，由调用方写拒绝原因：色度不是
 * 4:0:0 或 4:2:0（chroma_format_idc 大于 1，即 4:2:2 与 4:4:4）、两个位深不是 8 或
 * 10（bit_depth_luma_minus8 与 bit_depth_chroma_minus8 不是 0 或 2）、两个位深不
 * 相同、单色而位深不是 8、FMO 打开（num_slice_groups_minus1 不是 0）、继续标志为
 * 0（ContinuationFlag 是 0）、frame_mbs_only_flag 为 0 而帧的宏块行数是奇数
 * （wFrameHeightInMbsMinus1 是偶数）。
 */

#include <string.h>

#include <windows.h>
#include <dxva.h>

#include "vcodec_h264.h"
#include "vcodec_bits.h"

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

/* 长期参考位图：参考项有效时取 AssociatedFlag；空项（bPicEntry 为 0xFF）写 0。 */
static uint32_t
long_term_bitmap (const DXVA_PicParams_H264 *Pic)
{
   uint32_t Map = 0u;
   uint32_t i;

   for (i = 0u; i < 16u; i++) {
      if (Pic->RefFrameList[i].bPicEntry != 0xFF &&
          Pic->RefFrameList[i].AssociatedFlag != 0)
         Map |= 1u << i;
   }
   return Map;
}

/*
 * SPS 格的高度字段是 PicHeightInMapUnits（pic_height_in_map_units_minus1 + 1）。
 * DXVA 的 wFrameHeightInMbsMinus1 是帧的宏块行数减 1，即
 * (2 − frame_mbs_only_flag) × PicHeightInMapUnits − 1，场编码与 MBAFF 时是
 * map unit 数的两倍。调用方已核对 frame_mbs_only_flag 为 0 时帧的宏块行数为偶数。
 */
static uint32_t
map_unit_height (const DXVA_PicParams_H264 *Pic)
{
   uint32_t FrameMbRows = (uint32_t)Pic->wFrameHeightInMbsMinus1 + 1u;

   return Pic->frame_mbs_only_flag != 0u ? FrameMbRows : FrameMbRows / 2u;
}

/* 写一格。Cpu 指向 48 字节的格，格在写之前已清 0。 */
static void
write_cell (uint8_t *Cell, const DXVA_PicParams_H264 *Pic,
            uint32_t ScalingListGpu, uint32_t ScalingEnable)
{
   VCODEC_BITS Bits;
   uint32_t    LongTerm = long_term_bitmap(Pic);

   vcodec_bits_init(&Bits, Cell, VCODEC_H264_SPSPPS_CELL_SIZE);

   /* SPS：起头的三个字段固定全 1。 */
   vcodec_bits_put(&Bits, 0x1FFFu, 13u);
   vcodec_bits_put(&Bits, Pic->chroma_format_idc, 2u);
   vcodec_bits_put(&Bits, Pic->bit_depth_luma_minus8, 3u);
   vcodec_bits_put(&Bits, Pic->bit_depth_chroma_minus8, 3u);
   vcodec_bits_put(&Bits, 0u, 1u);   /* qpprime_y_zero_transform_bypass_flag */
   vcodec_bits_put(&Bits, Pic->log2_max_frame_num_minus4, 4u);
   vcodec_bits_put(&Bits, Pic->num_ref_frames, 5u);
   vcodec_bits_put(&Bits, Pic->pic_order_cnt_type, 2u);
   vcodec_bits_put(&Bits, Pic->log2_max_pic_order_cnt_lsb_minus4, 4u);
   vcodec_bits_put(&Bits, Pic->delta_pic_order_always_zero_flag, 1u);
   vcodec_bits_put(&Bits, (uint32_t)Pic->wFrameWidthInMbsMinus1 + 1u, 12u);
   vcodec_bits_put(&Bits, map_unit_height(Pic), 12u);
   vcodec_bits_put(&Bits, Pic->frame_mbs_only_flag, 1u);
   vcodec_bits_put(&Bits, Pic->MbaffFrameFlag, 1u);
   vcodec_bits_put(&Bits, Pic->direct_8x8_inference_flag, 1u);
   vcodec_bits_put(&Bits, 1u, 1u);   /* mvc_extension_enable */
   vcodec_bits_put(&Bits, 1u, 2u);   /* num_views：MVC 关时为 1 */

   /* MVC 关时扩展区的 view_id 与四个参考列表全为 0，SPS 补满 32 字节。 */
   vcodec_bits_align(&Bits, 256u);

   /* PPS：起头的 pps_id 与 sps_id 固定全 1。 */
   vcodec_bits_put(&Bits, 0x1FFFu, 13u);
   vcodec_bits_put(&Bits, Pic->entropy_coding_mode_flag, 1u);
   vcodec_bits_put(&Bits, Pic->pic_order_present_flag, 1u);
   vcodec_bits_put(&Bits, Pic->num_ref_idx_l0_active_minus1, 5u);
   vcodec_bits_put(&Bits, Pic->num_ref_idx_l1_active_minus1, 5u);
   vcodec_bits_put(&Bits, Pic->weighted_pred_flag, 1u);
   vcodec_bits_put(&Bits, Pic->weighted_bipred_idc, 2u);
   vcodec_bits_put(&Bits, (uint32_t)Pic->pic_init_qp_minus26, 7u);
   vcodec_bits_put(&Bits, (uint32_t)Pic->pic_init_qs_minus26, 6u);
   vcodec_bits_put(&Bits, (uint32_t)Pic->chroma_qp_index_offset, 5u);
   vcodec_bits_put(&Bits, Pic->deblocking_filter_control_present_flag, 1u);
   vcodec_bits_put(&Bits, Pic->constrained_intra_pred_flag, 1u);
   vcodec_bits_put(&Bits, Pic->redundant_pic_cnt_present_flag, 1u);
   vcodec_bits_put(&Bits, Pic->transform_8x8_mode_flag, 1u);
   vcodec_bits_put(&Bits, (uint32_t)Pic->second_chroma_qp_index_offset, 5u);
   vcodec_bits_put(&Bits, ScalingEnable != 0u ? 1u : 0u, 1u);
   vcodec_bits_put(&Bits, ScalingListGpu, 32u);
   vcodec_bits_put(&Bits, LongTerm, 16u);
   vcodec_bits_put(&Bits, 0u, 16u);  /* 层号位图：DXVA 没有 MVC 层号 */

   /* PPS 补满 16 字节，整格共 48 字节。 */
   vcodec_bits_align(&Bits, 64u);
}

uint32_t
vcodec_h264_spspps_write (const DXVA_PicParams_H264 *Pic, uint8_t *Cpu,
                          uint32_t Size, uint32_t ScalingListGpu,
                          uint32_t ScalingEnable, VCODEC_H264_ERROR *Err)
{
   uint32_t i;

   if (Err != NULL) {
      Err->Code  = VCODEC_H264_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }

   if (Pic == NULL)
      return reject(Err, VCODEC_H264_REJ_PIC_NULL, "pic", 0u);
   if (Cpu == NULL)
      return reject(Err, VCODEC_H264_REJ_PRIV_NULL, "spspps.cpu", 0u);
   if (Size < VCODEC_LAYOUT_SPSPPS_SIZE)
      return reject(Err, VCODEC_H264_REJ_PRIV_SIZE, "spspps.size", Size);

   /* 4:0:0（单色）与 4:2:0 收；4:2:2（2）与 4:4:4（3）不收：硬件表 5-4 列了
    * 4:0:0 与 4:2:2 的输出，但本库的 4:2:2 输出还没做，4:4:4 硬件没有。 */
   if (Pic->chroma_format_idc > 1)
      return reject(Err, VCODEC_H264_REJ_CHROMA, "chroma_format_idc",
                    Pic->chroma_format_idc);
   if (Pic->bit_depth_luma_minus8 != 0 && Pic->bit_depth_luma_minus8 != 2)
      return reject(Err, VCODEC_H264_REJ_LUMA_DEPTH, "bit_depth_luma_minus8",
                    Pic->bit_depth_luma_minus8);
   if (Pic->bit_depth_chroma_minus8 != Pic->bit_depth_luma_minus8)
      return reject(Err, VCODEC_H264_REJ_CHROMA_DEPTH,
                    "bit_depth_chroma_minus8", Pic->bit_depth_chroma_minus8);
   /* 单色只在 8 位：H.264 7.3.2.1.1 的 chroma_format_idc 为 0 只出现在
    * profile_idc 66、77、88、100（Main10 是 110，要求 4:2:0）。 */
   if (Pic->chroma_format_idc == 0u && Pic->bit_depth_luma_minus8 != 0)
      return reject(Err, VCODEC_H264_REJ_LUMA_DEPTH, "bit_depth_luma_minus8",
                    Pic->bit_depth_luma_minus8);
   if (Pic->num_slice_groups_minus1 != 0)
      return reject(Err, VCODEC_H264_REJ_SLICE_GROUPS,
                    "num_slice_groups_minus1", Pic->num_slice_groups_minus1);
   if (Pic->ContinuationFlag == 0)
      return reject(Err, VCODEC_H264_REJ_CONTINUATION, "ContinuationFlag",
                    Pic->ContinuationFlag);
   /* 场编码与 MBAFF 时帧由两个场（或宏块对）组成，帧的宏块行数必为偶数
    * （H.264 7.4.2.1.1 的 FrameHeightInMbs = (2 − frame_mbs_only_flag) ×
    * PicHeightInMapUnits）；奇数时折不出 map unit 数。 */
   if (Pic->frame_mbs_only_flag == 0u &&
       ((uint32_t)Pic->wFrameHeightInMbsMinus1 + 1u) % 2u != 0u)
      return reject(Err, VCODEC_H264_REJ_FIELD_HEIGHT,
                    "wFrameHeightInMbsMinus1", Pic->wFrameHeightInMbsMinus1);

   memset(Cpu, 0, VCODEC_LAYOUT_SPSPPS_SIZE);
   for (i = 0u; i < VCODEC_H264_SPSPPS_CELLS; i++)
      write_cell(Cpu + i * VCODEC_H264_SPSPPS_CELL_SIZE, Pic,
                 ScalingListGpu, ScalingEnable);

   return VCODEC_H264_OK;
}
