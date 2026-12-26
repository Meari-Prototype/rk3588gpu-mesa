/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-HEVC

/*
 * HEVC 解码图像缓冲里可被参考的图：每帧参考的核对与推进（声明与说明见 venc_h265.h
 * 的"解码图像缓冲的参考核对"一节）。
 *
 * 与 API 无关：入参是中立结构，前端各自把 API 的结构换过来（目前只有 D3D12 前端，
 * 换算在 src/panfrost/d3d12/d3d12_video_enc_map.c）。函数不分配、不写日志、没有
 * 全局可写状态。
 */

#include <string.h>

#include "venc_h265.h"

/* 填一个拒绝并返回原因码；Err 可省。 */
static uint32_t
reject (VENC_H265_DPB_ERROR *Err, uint32_t Code, const char *Field, uint32_t Value)
{
   if (Err != NULL) {
      Err->Code = Code;
      Err->Field = Field;
      Err->Value = Value;
   }
   return Code;
}

/* 进入时把出参清成通过，避免调用方读到上一次的内容。 */
static void
error_clear (VENC_H265_DPB_ERROR *Err)
{
   if (Err != NULL) {
      Err->Code = VENC_H265_DPB_OK;
      Err->Field = NULL;
      Err->Value = 0u;
   }
}

uint32_t
venc_h265_dpb_check (const VENC_H265_DPB *Dpb,
                     const VENC_H265_REF_PIC *Frame,
                     VENC_H265_DPB_ERROR *Err)
{
   uint32_t I;

   error_clear(Err);
   if ((Dpb == NULL) || (Frame == NULL))
      return reject(Err, VENC_H265_DPB_REJ_INPUT, "dpb", 0u);
   if (venc_frame_is_intra(Frame->FrameType))
      return VENC_H265_DPB_OK;
   for (I = 0u; (I < Dpb->Count) && (I < 2u); I++) {
      if (Dpb->Poc[I] == Frame->RefPoc)
         return VENC_H265_DPB_OK;
   }
   return reject(Err, VENC_H265_DPB_REJ_REF, "RefPictureOrderCountNumber",
                 Frame->RefPoc);
}

void
venc_h265_dpb_next (VENC_H265_DPB *Dpb,
                    const VENC_H265_REF_PIC *Frame)
{
   if ((Dpb == NULL) || (Frame == NULL))
      return;
   Dpb->Count = 0u;
   if (!venc_frame_is_intra(Frame->FrameType))
      Dpb->Poc[Dpb->Count++] = Frame->RefPoc;
   if (Frame->NonRef == 0u)
      Dpb->Poc[Dpb->Count++] = Frame->Poc;
}
