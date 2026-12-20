/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-COM

/*
 * VDPU381 寄存器字段的拼接，以及 H.264、HEVC、VP9 三种格式共用的写表段：
 * 公共段、十类行缓冲地址、统计段与超时分档。
 *
 * 字段拼接只做取低位与移位，不做范围检查。共用段的取值只在这里写一份，
 * 三种格式的入口只给出各自不同的字段（格式号、reg012、reg013、片数上限、
 * reg021 与 reg028）。
 *
 * 统计段照 MPP 的 vdpu34x_setup_statistic（mpp/hal/rkdec/common/vdpu34x_com.c），
 * 三种格式的 HAL 都调用它，取值相同。超时分档照主线 rkvdec 的 VDPU381 H.264 与
 * HEVC（rkvdec-vdpu381-h264.c、rkvdec-vdpu381-hevc.c）：像素数用"小于"与
 * 1920×1088、4096×2304、7680×4320 比较。MPP 写固定的 0x3ffff、不分档，本库
 * 不采用。
 */

#include <string.h>

#include "vdpu381_regs.h"

/* 块门控：RK3588 的自动门控位 0xFFFEF（MPP 的 vdpu34x 各格式 HAL 同值），并
 * 打开寄存器配置门控。 */
#define BLOCK_GATING_AUTO      0xFFFEFu

uint32_t
vdpu381_field_pack(uint32_t value, uint32_t shift, uint32_t width)
{
   const uint32_t mask =
      (width >= 32u) ? 0xFFFFFFFFu : ((1u << width) - 1u);

   return (value & mask) << shift;
}

static uint32_t
add_entry(RKG_VID_SUB_PRIV *Table, uint32_t Reg, uint32_t Value,
          uint32_t Addr, VCODEC_WTAB_ERROR *W)
{
   VCODEC_WTAB_ERROR R;
   uint32_t          Ret;

   memset(&R, 0, sizeof(R));
   Ret = (Addr != 0u)
            ? vcodec_wtab_add_addr(Table, (uint16_t)Reg, Value, &R)
            : vcodec_wtab_add(Table, (uint16_t)Reg, Value, &R);
   if (Ret != VCODEC_WTAB_OK) {
      /* 追加只在表满时失败，核对层不知道是哪一条；这里补上偏移。 */
      R.Reg = Reg;
      if (W != NULL)
         *W = R;
   }
   return Ret;
}

uint32_t
vdpu381_add_value(RKG_VID_SUB_PRIV *Table, uint32_t Reg, uint32_t Value,
                  VCODEC_WTAB_ERROR *W)
{
   return add_entry(Table, Reg, Value, 0u, W);
}

uint32_t
vdpu381_add_addr(RKG_VID_SUB_PRIV *Table, uint32_t Reg, uint32_t Iova,
                 VCODEC_WTAB_ERROR *W)
{
   return add_entry(Table, Reg, Iova, 1u, W);
}

#define SEG_ADD(reg, value)                                                    \
   do {                                                                        \
      Ret = vdpu381_add_value(Table, (reg), (value), W);                       \
      if (Ret != VCODEC_WTAB_OK)                                               \
         return Ret;                                                           \
   } while (0)

uint32_t
vdpu381_write_common(RKG_VID_SUB_PRIV *Table, const VDPU381_COMMON *C,
                     VCODEC_WTAB_ERROR *W)
{
   uint32_t Ret;

   SEG_ADD(VDPU381_REG_IN_OUT, 0u);
   SEG_ADD(VDPU381_REG_DEC_MODE,
           vdpu381_field_pack(C->DecMode, VDPU381_REG009_DEC_MODE_SHIFT,
                              VDPU381_REG009_DEC_MODE_WIDTH));
   SEG_ADD(VDPU381_REG_SECONDARY_EN, C->Reg012);
   SEG_ADD(VDPU381_REG_EN_MODE_SET, C->Reg013);
   SEG_ADD(VDPU381_REG_FBC_PARAM, 0u);
   SEG_ADD(VDPU381_REG_STREAM_PARAM, 0u);
   SEG_ADD(VDPU381_REG_STREAM_LEN, C->StreamSize);
   SEG_ADD(VDPU381_REG_SLICE_NUM,
           vdpu381_field_pack(C->SliceNum, VDPU381_REG017_SLICE_NUM_SHIFT,
                              VDPU381_REG017_SLICE_NUM_WIDTH));
   SEG_ADD(VDPU381_REG_Y_HOR_STRIDE,
           vdpu381_field_pack(C->StrideUnits, VDPU381_REG018_Y_HOR_STRIDE_SHIFT,
                              VDPU381_REG018_Y_HOR_STRIDE_WIDTH));
   SEG_ADD(VDPU381_REG_UV_HOR_STRIDE,
           vdpu381_field_pack(C->StrideUnits,
                              VDPU381_REG019_UV_HOR_STRIDE_SHIFT,
                              VDPU381_REG019_UV_HOR_STRIDE_WIDTH));
   SEG_ADD(VDPU381_REG_Y_STRIDE,
           vdpu381_field_pack(C->YSizeUnits, VDPU381_REG020_Y_STRIDE_SHIFT,
                              VDPU381_REG020_Y_STRIDE_WIDTH));
   if (C->WriteErrorCtrl != 0u)
      SEG_ADD(VDPU381_REG_ERROR_CTRL, C->ErrorCtrl);
   SEG_ADD(VDPU381_REG_ERR_ROI_START, 0u);
   SEG_ADD(VDPU381_REG_ERR_ROI_END, 0u);
   SEG_ADD(VDPU381_REG_CABAC_ERR_EN_LO, 0u);
   SEG_ADD(VDPU381_REG_CABAC_ERR_EN_HI, 0u);
   SEG_ADD(VDPU381_REG_BLOCK_GATING,
           vdpu381_field_pack(BLOCK_GATING_AUTO,
                              VDPU381_REG026_BLOCK_GATING_SHIFT,
                              VDPU381_REG026_BLOCK_GATING_WIDTH) |
           vdpu381_field_pack(1u, VDPU381_REG026_REG_CFG_GATING_EN_SHIFT,
                              VDPU381_REG026_REG_CFG_GATING_EN_WIDTH));
   SEG_ADD(VDPU381_REG_CORE_SAFE_PIXELS, 0u);
   SEG_ADD(VDPU381_REG_MULTI_CORE_CTRL, C->Reg028);
   SEG_ADD(VDPU381_REG_SCALE_DOWN_CTRL, 0u);
   SEG_ADD(VDPU381_REG_Y_SCALE_STRIDE, 0u);
   SEG_ADD(VDPU381_REG_UV_SCALE_STRIDE, 0u);
   SEG_ADD(VDPU381_REG_TIMEOUT, C->Timeout);

   return VCODEC_WTAB_OK;
}

uint32_t
vdpu381_write_rcb(RKG_VID_SUB_PRIV *Table, uint32_t RcbGpu,
                  const VCODEC_LAYOUT_RCB_ENTRY *Rcb, VCODEC_WTAB_ERROR *W)
{
   uint32_t i, Ret;

   for (i = 0u; i < VCODEC_RCB_COUNT; i++) {
      Ret = vdpu381_add_addr(Table, VDPU381_REG(Rcb[i].Reg),
                             RcbGpu + Rcb[i].Offset, W);
      if (Ret != VCODEC_WTAB_OK)
         return Ret;
   }
   return VCODEC_WTAB_OK;
}

uint32_t
vdpu381_stat_perf_ctrl0(void)
{
   return vdpu381_field_pack(1u, VDPU381_REG256_AXI_PERF_WORK_E_SHIFT,
                             VDPU381_REG256_AXI_PERF_WORK_E_WIDTH) |
          vdpu381_field_pack(1u, VDPU381_REG256_AXI_PERF_CLR_E_SHIFT,
                             VDPU381_REG256_AXI_PERF_CLR_E_WIDTH) |
          vdpu381_field_pack(1u, VDPU381_REG256_AXI_CNT_TYPE_SHIFT,
                             VDPU381_REG256_AXI_CNT_TYPE_WIDTH);
}

uint32_t
vdpu381_stat_perf_ctrl1(void)
{
   return vdpu381_field_pack(1u, VDPU381_REG257_ADDR_ALIGN_TYPE_SHIFT,
                             VDPU381_REG257_ADDR_ALIGN_TYPE_WIDTH);
}

uint32_t
vdpu381_stat_qos_ctrl(void)
{
   return vdpu381_field_pack(255u, VDPU381_REG270_BUS2MC_BUFFER_QOS_LEVEL_SHIFT,
                             VDPU381_REG270_BUS2MC_BUFFER_QOS_LEVEL_WIDTH) |
          vdpu381_field_pack(3u, VDPU381_REG270_AXI_RD_HURRY_LEVEL_SHIFT,
                             VDPU381_REG270_AXI_RD_HURRY_LEVEL_WIDTH) |
          vdpu381_field_pack(1u, VDPU381_REG270_AXI_WR_QOS_SHIFT,
                             VDPU381_REG270_AXI_WR_QOS_WIDTH) |
          vdpu381_field_pack(1u, VDPU381_REG270_AXI_WR_HURRY_LEVEL_SHIFT,
                             VDPU381_REG270_AXI_WR_HURRY_LEVEL_WIDTH) |
          vdpu381_field_pack(3u, VDPU381_REG270_AXI_RD_QOS_SHIFT,
                             VDPU381_REG270_AXI_RD_QOS_WIDTH);
}

uint32_t
vdpu381_write_stat(RKG_VID_SUB_PRIV *Table, VCODEC_WTAB_ERROR *W)
{
   /* 写 0 的统计段寄存器：调试计数与保留位，清掉上一个作业留下的值。 */
   static const uint32_t Zero[] = {
      258u, 259u, 260u, 261u, 262u, 264u, 269u,
      272u, 273u, 274u, 275u, 276u, 277u,
   };
   uint32_t i, Ret;

   SEG_ADD(VDPU381_REG_STAT_PERF_CTRL0, vdpu381_stat_perf_ctrl0());
   SEG_ADD(VDPU381_REG_STAT_PERF_CTRL1, vdpu381_stat_perf_ctrl1());
   SEG_ADD(VDPU381_REG_STAT_QOS_CTRL, vdpu381_stat_qos_ctrl());
   SEG_ADD(VDPU381_REG_STAT_QOS_WAIT, 0u);
   for (i = 0u; i < sizeof(Zero) / sizeof(Zero[0]); i++)
      SEG_ADD(VDPU381_REG(Zero[i]), 0u);

   return VCODEC_WTAB_OK;
}

#undef SEG_ADD

uint32_t
vdpu381_timeout_threshold(uint32_t Override, uint32_t AlignedWidth,
                          uint32_t AlignedHeight)
{
   uint64_t Pixels;

   if (Override != 0u)
      return Override;

   Pixels = (uint64_t)AlignedWidth * AlignedHeight;
   if (Pixels < VDPU381_TIMEOUT_1080P_PIXELS)
      return VDPU381_TIMEOUT_1080P;
   if (Pixels < VDPU381_TIMEOUT_4K_PIXELS)
      return VDPU381_TIMEOUT_4K;
   if (Pixels < VDPU381_TIMEOUT_8K_PIXELS)
      return VDPU381_TIMEOUT_8K;
   return VDPU381_TIMEOUT_MAX;
}
