/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-VP9

/*
 * VP9 上下文块的初始化：写缺省概率表，清四个帧上下文与全 0 段图区。解码器
 * 建立时与设备重建后各调一次；之后帧间帧的概率更新由硬件按差分表落在帧上下
 * 文里，缺省表与全 0 段图区在解码器存续期间不变（硬件不写全 0 段图区，原因
 * 见 vcodec_vp9.h 的 VCODEC_VP9_ZERO_SEGMAP_OFFSET）。
 *
 * 表的排布（段偏移见 vcodec_vp9.h 的 VCODEC_VP9_DEF_*）：以 128 位（16
 * 字节）为一行，各段的起点都在行界上，行内的空隙写 0。段的次序、行长与
 * 空隙位置与 MPP 缺省表写函数（ext-src/rockchip-mpp/mpp/hal/rkdec/vp9d/
 * hal_vp9d_com.c 的 hal_vp9d_prob_default）逐字节相同，实现与字段名自写。
 * 几点布局决定：
 *   - 分割概率 16 个上下文按 8×8 块在前，uv 模式十行按 dc、v、h、d45、
 *     d135、d117、d153、d207、d63、tm 的规范次序分段：与本库导入的表
 *     （vcodec_vp9_probs.c，行序同 libvpx 原表）相同，逐行沿用即可。MPP
 *     解析器的内部行序与规范不同，它在写表前把行换回去，本库不需要换。
 *   - 系数每块（变换 × 平面 × 参考）108 字节按每 27 字节一段排在 128 位
 *     行上（共 4 段，段尾补 0 到 32 字节），帧内八块在前、帧间八块在后，
 *     各按变换 4×4→32×32、块内先亮度后色度。
 *   - 段预测与段树两槽写 0：段概率是逐帧值，随段使能由码流的非压缩头或
 *     标准 DXVA 的 DXVA_segmentation_VP9 给出，没有缺省表；差分表在帧内
 *     帧才写这两槽，硬件只在段使能时读。MPP 的缺省表同样写 0。
 *   - 两个孤立的零字节（偏移 2336、2432）与表尾（最后一段数据结束在 2448，
 *     整表 4864）由整块清 0 覆盖。
 *
 * 本层不分配内存、不写日志、没有全局可写状态，结果只取决于入参。
 */

#include <string.h>

#include "vcodec_vp9.h"

static const char *const vp9_ctx_reason[] = {
   "OK",
   "POINTER",
   "SIZE",
};

const char *
vcodec_vp9_ctx_reason_name (uint32_t Code)
{
   if (Code < VCODEC_VP9_CTX_REJ_TOTAL)
      return vp9_ctx_reason[Code];
   return "?";
}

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

/* 把一张系数表摆进 128 位行：数据（6 频带 × 6 上下文 × 3 节点）在表里
 * 就是行内的字节次序，按 27 字节一段搬，段尾的 5 个空隙字节已是 0。 */
static void
write_coef_block (uint8_t *Dst, const uint8_t *Src)
{
   uint32_t chunk;

   for (chunk = 0u; chunk < 4u; chunk++) {
      memcpy(Dst + chunk * VCODEC_VP9_DEF_COEF_CHUNK_SIZE,
             Src + chunk * VCODEC_VP9_DEF_COEF_CHUNK_DATA,
             VCODEC_VP9_DEF_COEF_CHUNK_DATA);
   }
}

/* 系数四张表的展平指针：维数 [平面][参考][频带][上下文][节点]，一张表内
 * 先帧内后帧间、先亮度后色度，展平序正好是行内字节次序。 */
static const uint8_t *const vp9_coef_tables[4] = {
   (const uint8_t *)vcodec_vp9_coef_probs_4x4,
   (const uint8_t *)vcodec_vp9_coef_probs_8x8,
   (const uint8_t *)vcodec_vp9_coef_probs_16x16,
   (const uint8_t *)vcodec_vp9_coef_probs_32x32,
};

uint32_t
vcodec_vp9_ctx_init (void *Cpu, uint32_t Size, VCODEC_LAYOUT_ERROR *Err)
{
   uint8_t *Base = (uint8_t *)Cpu;
   uint8_t *Pos;
   uint32_t Ref, Tx, Plane, Group, Comp;

   if (Err != NULL) {
      Err->Code = VCODEC_VP9_CTX_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }

   if (Base == NULL)
      return reject(Err, VCODEC_VP9_CTX_REJ_POINTER, "cpu", 0u);
   if (Size < VCODEC_VP9_CTX_SIZE)
      return reject(Err, VCODEC_VP9_CTX_REJ_SIZE, "size", Size);

   /* 整块清 0：表的段间空隙、两个孤立零字节与表尾、四个帧上下文与全 0 段
    * 图区。 */
   memset(Base, 0, VCODEC_VP9_CTX_SIZE);

   /* 第 1 行组（80 字节）：分割、段槽、skip、变换三档、帧内/帧间。 */
   memcpy(Base + VCODEC_VP9_DEF_PART_OFFSET, vcodec_vp9_partition_probs,
          sizeof(vcodec_vp9_partition_probs));
   /* 段预测与段树两槽保持 0，原因见文件头。 */
   memcpy(Base + VCODEC_VP9_DEF_SKIP_OFFSET, vcodec_vp9_skip_probs,
          sizeof(vcodec_vp9_skip_probs));
   memcpy(Base + VCODEC_VP9_DEF_TX32_OFFSET, vcodec_vp9_tx_probs_32x32,
          sizeof(vcodec_vp9_tx_probs_32x32));
   memcpy(Base + VCODEC_VP9_DEF_TX16_OFFSET, vcodec_vp9_tx_probs_16x16,
          sizeof(vcodec_vp9_tx_probs_16x16));
   memcpy(Base + VCODEC_VP9_DEF_TX8_OFFSET, vcodec_vp9_tx_probs_8x8,
          sizeof(vcodec_vp9_tx_probs_8x8));
   memcpy(Base + VCODEC_VP9_DEF_INTRA_INTER_OFFSET, vcodec_vp9_intra_inter_probs,
          sizeof(vcodec_vp9_intra_inter_probs));

   /* 第 2 行组（96 字节）：y 模式、复合运动、复合参考、单参考、帧间模式、
    * 插值滤波。 */
   memcpy(Base + VCODEC_VP9_DEF_YMODE_OFFSET, vcodec_vp9_y_mode_probs,
          sizeof(vcodec_vp9_y_mode_probs));
   memcpy(Base + VCODEC_VP9_DEF_COMP_INTER_OFFSET, vcodec_vp9_comp_inter_probs,
          sizeof(vcodec_vp9_comp_inter_probs));
   memcpy(Base + VCODEC_VP9_DEF_COMP_REF_OFFSET, vcodec_vp9_comp_ref_probs,
          sizeof(vcodec_vp9_comp_ref_probs));
   memcpy(Base + VCODEC_VP9_DEF_SINGLE_REF_OFFSET, vcodec_vp9_single_ref_probs,
          sizeof(vcodec_vp9_single_ref_probs));
   memcpy(Base + VCODEC_VP9_DEF_INTER_MODE_OFFSET, vcodec_vp9_inter_mode_probs,
          sizeof(vcodec_vp9_inter_mode_probs));
   memcpy(Base + VCODEC_VP9_DEF_INTERP_OFFSET, vcodec_vp9_interp_filter_probs,
          sizeof(vcodec_vp9_interp_filter_probs));

   /* 第 3 行组（2048 字节）：系数，先帧内八块后帧间八块。 */
   for (Ref = 0u; Ref < 2u; Ref++) {
      uint32_t Start = (Ref == 0u) ? VCODEC_VP9_DEF_COEF_OFFSET
                                   : VCODEC_VP9_DEF_COEF_INTER_OFFSET;

      for (Tx = 0u; Tx < 4u; Tx++) {
         for (Plane = 0u; Plane < 2u; Plane++) {
            write_coef_block(Base + Start + (Tx * 2u + Plane) *
                                       VCODEC_VP9_DEF_COEF_BLOCK_SIZE,
                             vp9_coef_tables[Tx] + (Plane * 2u + Ref) *
                                       VCODEC_VP9_DEF_COEF_BLOCK_DATA);
         }
      }
   }

   /* 第 4 行组（128 字节）：uv 模式十行，每三行一段，第 9 行（tm）单独
    * 一段；段间空隙已是 0。 */
   for (Group = 0u; Group < 3u; Group++) {
      memcpy(Base + VCODEC_VP9_DEF_UVMODE_OFFSET +
                        Group * VCODEC_VP9_DEF_UVMODE_GROUP_SIZE,
             vcodec_vp9_uv_mode_probs + Group * 3u, 3u * 9u);
   }
   memcpy(Base + VCODEC_VP9_DEF_UVMODE_LAST_OFFSET,
          vcodec_vp9_uv_mode_probs + 9u, 9u);

   /* 第 5 行组（96 字节）：运动矢量，联合在前，之后同一字段两个分量相邻
    * （先全部符号、再全部类别树，依此类推）。 */
   Pos = Base + VCODEC_VP9_DEF_MV_OFFSET;
   memcpy(Pos, vcodec_vp9_mv_probs.Joint, sizeof(vcodec_vp9_mv_probs.Joint));
   Pos += sizeof(vcodec_vp9_mv_probs.Joint);
   for (Comp = 0u; Comp < 2u; Comp++)
      *Pos++ = vcodec_vp9_mv_probs.Comp[Comp].Sign;
   for (Comp = 0u; Comp < 2u; Comp++) {
      memcpy(Pos, vcodec_vp9_mv_probs.Comp[Comp].Classes,
             sizeof(vcodec_vp9_mv_probs.Comp[Comp].Classes));
      Pos += sizeof(vcodec_vp9_mv_probs.Comp[Comp].Classes);
   }
   for (Comp = 0u; Comp < 2u; Comp++)
      *Pos++ = vcodec_vp9_mv_probs.Comp[Comp].Class0;
   for (Comp = 0u; Comp < 2u; Comp++) {
      memcpy(Pos, vcodec_vp9_mv_probs.Comp[Comp].Bits,
             sizeof(vcodec_vp9_mv_probs.Comp[Comp].Bits));
      Pos += sizeof(vcodec_vp9_mv_probs.Comp[Comp].Bits);
   }
   for (Comp = 0u; Comp < 2u; Comp++) {
      memcpy(Pos, vcodec_vp9_mv_probs.Comp[Comp].Class0Fp,
             sizeof(vcodec_vp9_mv_probs.Comp[Comp].Class0Fp));
      Pos += sizeof(vcodec_vp9_mv_probs.Comp[Comp].Class0Fp);
   }
   for (Comp = 0u; Comp < 2u; Comp++) {
      memcpy(Pos, vcodec_vp9_mv_probs.Comp[Comp].Fp,
             sizeof(vcodec_vp9_mv_probs.Comp[Comp].Fp));
      Pos += sizeof(vcodec_vp9_mv_probs.Comp[Comp].Fp);
   }
   for (Comp = 0u; Comp < 2u; Comp++)
      *Pos++ = vcodec_vp9_mv_probs.Comp[Comp].Class0Hp;
   for (Comp = 0u; Comp < 2u; Comp++)
      *Pos++ = vcodec_vp9_mv_probs.Comp[Comp].Hp;

   return VCODEC_VP9_CTX_OK;
}
