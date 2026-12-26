/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * VDPU981 主机单测的共用部分：rkvcodec_av1、rkvcodec_av1_state、
 * rkvcodec_av1_frame、rkvcodec_av1_gm 四个程序（vcodec_av1_test.c、
 * vcodec_av1_state_test.c、vcodec_av1_frame_test.c、vcodec_av1_gm_test.c）
 * 各包含一次，各自链接成一个程序：failures 每个程序一份，各自计数。这里只放
 * 跨程序用到的：被测库的头、CHECK、两个取字段宏，以及 layout_ok 与
 * make_state_pp 两个底稿函数（写成 static inline）。只在一个程序里用到的辅助
 * 留在那个 .c 里。
 */

#ifndef VCODEC_AV1_TEST_H
#define VCODEC_AV1_TEST_H

#include <stdio.h>
#include <string.h>

#include "vdpu981_regs.h"
#include "vcodec_av1.h"
#include "vcodec_wtab.h"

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

/* 从写表的寄存器值里取回一个字段：Reg 是 VDPU981_REG_x 的字节偏移。 */
#define REGVAL(Set, Reg, Name)                                                 \
   (((Set).Value[(VDPU981_##Reg) >> 2] >> VDPU981_##Name##_SHIFT) &            \
    ((1u << VDPU981_##Name##_WIDTH) - 1u))

/* 从写表的寄存器值里取回一个字段：Reg 可以是算出来的寄存器偏移。 */
#define REGVAL_AT(Set, Reg, Name)                                              \
   (((Set).Value[(Reg) >> 2] >> VDPU981_##Name##_SHIFT) &                      \
    ((1u << VDPU981_##Name##_WIDTH) - 1u))

/* 算一份布局并检查成功。 */
static inline VCODEC_AV1_LAYOUT
layout_ok (uint32_t Width, uint32_t Height, uint32_t BitDepth,
           uint32_t TileCols, uint32_t Format, uint32_t Stride,
           uint32_t HeightAligned, uint32_t StreamLength)
{
   VCODEC_AV1_LAYOUT   L;
   VCODEC_LAYOUT_ERROR E;

   memset(&L, 0, sizeof(L));
   CHECK(vcodec_av1_layout(Width, Height, BitDepth, TileCols, Format, Stride,
                           HeightAligned, StreamLength, &L, &E) ==
         VCODEC_AV1_LAYOUT_OK,
         "%ux%u depth %u cols %u: rejected with %s (field %s, value %u)",
         Width, Height, BitDepth, TileCols,
         vcodec_av1_layout_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_AV1_LAYOUT_OK, "out code %u", E.Code);
   return L;
}

/* 一份帧间帧：七个 frame_refs 的 Index 依次是 0～6，八个 DPB 槽的纹理号
 * 依次是 20～27，当前帧的纹理号是 10；order hint 与位数在用例里改。 */
static inline void
make_state_pp (DXVA_PicParams_AV1 *Pp)
{
   uint32_t i;

   memset(Pp, 0, sizeof(*Pp));
   Pp->width = 352u;
   Pp->height = 288u;
   Pp->bitdepth = VCODEC_AV1_BIT_DEPTH_8;
   Pp->CurrPicTextureIndex = 10u;
   Pp->format.frame_type = VCODEC_AV1_FRAME_TYPE_INTER;
   Pp->order_hint = 100u;
   Pp->order_hint_bits = 8u;
   Pp->coding.reference_mode = 1u;
   Pp->quantization.base_qindex = 40u;
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      Pp->frame_refs[i].Index = (UCHAR)i;
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp->RefFrameMapTextureIndex[i] = (UCHAR)(20u + i);
}

#endif /* VCODEC_AV1_TEST_H */
