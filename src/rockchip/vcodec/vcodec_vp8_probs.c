/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * VP8 的 1,208 字节概率表辅助缓冲：把 DXVA 给的概率与计数抄成硬件要的七段布
 * 局（偏移 0、8、16、24、40、56、440，见 rk3588gpu-win/docs/video/decode-regs/legacy/
 * reference.md 的 VP8 概率表一节）。
 *
 * 布局与两份参考逐字节相同（主线 hantro_vp8.c 的 hantro_vp8_prob_update、
 * MPP hal_vp8d_vdpu2.c 的 hal_vp8hw_asic_probe_update）：前三段每段 8 字节，
 * 末位补 0——跳块与三个帧内概率加段树三支一段、亮度与色度模式概率一段；运
 * 动矢量概率按硬件读的下标散开（两个上下文的 is_short 与 sign 两对、短到长
 * 的两支、9～16 八项一组、2～8 七项加一个 0 一段）；系数概率按 (i,j,k) 分
 * 96 组，每组前 4 项排 56 起的 4 字节一档、后 7 项排 440 起的 8 字节一档
 * （末位补 0）。整表先清 0，参考没有写到的空位保持 0。
 *
 * DXVA 的 vp8_coef_update_probs、vp8_mv_update_probs 名字带 update，语义是
 * 当前帧解系数与运动矢量用的概率（DXVA_VPx 规范："The forward probability
 * updates are accumulative"、"Specify the corresponding MV decoding
 * probability estimates for the current frame"），这里原样抄进表里，不做
 * 累计：DXVA 每帧交的是累计后的结果。
 *
 * 纯函数：不分配内存、不写日志、没有全局可写状态；Pp 或 Out 为 NULL 时什么
 * 也不做。
 */

#include <string.h>

#include "vcodec_vp8.h"

void
vcodec_vp8_probs_pack (const DXVA_PicParams_VP8 *Pp, uint8_t Out[VCODEC_VP8_PROBS_SIZE])
{
   const uint8_t *Mv, *Coef;
   uint32_t I, J, K, Blk;

   if (Pp == NULL || Out == NULL)
      return;

   memset(Out, 0, VCODEC_VP8_PROBS_SIZE);

   /* 段 0（偏移 0）：跳块概率、帧内（intra、last、golden）概率、段树三支。 */
   Out[0] = Pp->prob_skip_false;
   Out[1] = Pp->prob_intra;
   Out[2] = Pp->prob_last;
   Out[3] = Pp->prob_golden;
   Out[4] = Pp->stVP8Segments.mb_segment_tree_probs[0];
   Out[5] = Pp->stVP8Segments.mb_segment_tree_probs[1];
   Out[6] = Pp->stVP8Segments.mb_segment_tree_probs[2];

   /* 段 1（偏移 8）：四个亮度 16x16 模式概率、三个色度模式概率。 */
   for (I = 0u; I < 4u; I++)
      Out[8u + I] = Pp->intra_16x16_prob[I];
   for (I = 0u; I < 3u; I++)
      Out[12u + I] = Pp->intra_chroma_prob[I];

   /*
    * 段 2～4（偏移 16、24、40）：运动矢量概率，两个上下文（[0] 行分量、
    * [1] 列分量）按硬件的下标次序散开——段 2 是两上下文的 is_short（[0]）、
    * sign（[1]）与短到长的两支（[17]、[18]）交错；段 3 是各上下文的 9～16
    * 八项；段 4 是各上下文的 2～8 七项，末位补 0。
    */
   Mv = &Pp->vp8_mv_update_probs[0][0];
   Out[16] = Mv[0 * 19u + 0u];
   Out[17] = Mv[1 * 19u + 0u];
   Out[18] = Mv[0 * 19u + 1u];
   Out[19] = Mv[1 * 19u + 1u];
   Out[20] = Mv[0 * 19u + 17u];
   Out[21] = Mv[0 * 19u + 18u];
   Out[22] = Mv[1 * 19u + 17u];
   Out[23] = Mv[1 * 19u + 18u];
   for (I = 0u; I < 2u; I++) {
      for (J = 0u; J < 8u; J++)
         Out[24u + I * 8u + J] = Mv[I * 19u + 9u + J];
   }
   for (I = 0u; I < 2u; I++) {
      for (J = 0u; J < 7u; J++)
         Out[40u + I * 8u + J] = Mv[I * 19u + 2u + J];
   }

   /*
    * 段 5、6（偏移 56、440）：系数概率按 (i,j,k) 分 96 组。每组 11 项拆成两
    * 处：前 4 项排 56 起的 4 字节一档（共 384 字节），后 7 项排 440 起的
    * 8 字节一档、末位补 0（共 768 字节）。
    */
   Coef = &Pp->vp8_coef_update_probs[0][0][0][0];
   Blk = 0u;
   for (I = 0u; I < 4u; I++) {
      for (J = 0u; J < 8u; J++) {
         for (K = 0u; K < 3u; K++, Blk++) {
            const uint8_t *Src = &Coef[(Blk * 11u)];
            memcpy(&Out[56u + Blk * 4u], Src, 4u);
            memcpy(&Out[440u + Blk * 8u], Src + 4u, 7u);
         }
      }
   }
}
