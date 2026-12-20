/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC、VID-ENC-JPEG

/*
 * H.264 与 HEVC 每帧写表共用的部分：控制段。
 *
 * 两种格式的控制段都是厂商公共结构的 Vepu580CtlCommon（偏移 0x0030～0x005C），
 * 取值与格式无关，共用一份写法：H.264 上板若查出控制段的错，一处改两边生效。
 * 基础段的取值两种格式不同，不共用（见 venc_h264_frame.c 与 venc_h265_frame.c）。
 *
 * 本层不分配内存、不写日志、没有全局可写状态；写表满时把 venc_wtab 的原因码
 * 原样返回，出参的 Value 是当时的条目数，由调用方换成自己一层的"写表已满"。
 */

#include "venc_common_frame.h"
#include "vepu580_regs.h"

/*
 * 看门狗每毫秒的计数：核心时钟（kHz）除以 256，594 MHz 时为 2320。时限按一帧
 * 取整后的像素数分四档。
 */
#define VENC_FRAME_WD_TICKS_PER_MS (VENC_WTAB_CORE_KHZ / 256u)

/*
 * 看门狗的低 24 位：一帧取整后的像素数不超过 1920 × 1088 给 50 毫秒，不超过
 * 2560 × 1440 给 100，不超过 4096 × 2304 给 200，再大给 400。厂商的分档用
 * (pic_wd8 + 1) × (pic_hd8 + 1) × 64，就是取整后的像素数。
 */
static uint32_t
watchdog_limit (uint32_t W16, uint32_t H16)
{
   uint64_t Pixels = (uint64_t)W16 * H16;
   uint32_t Ms;

   if (Pixels <= 1920ull * 1088ull)
      Ms = 50u;
   else if (Pixels <= 2560ull * 1440ull)
      Ms = 100u;
   else if (Pixels <= 4096ull * 2304ull)
      Ms = 200u;
   else
      Ms = 400u;

   return Ms * VENC_FRAME_WD_TICKS_PER_MS;
}

uint32_t
venc_common_ctrl_wtab (VENC_WTAB_PRIV *Priv, uint32_t W16, uint32_t H16,
                       VENC_WTAB_ERROR *Err)
{
   uint32_t Code;

   /* 0x0030 是 BS 写通道的端序 7、AFBC 块大小 1，0x0034 是读通道未完成事务的
    * 判定位。 */
   Code = venc_wtab_add(Priv, VENC_580_REG_BUS_MAP, 0x08007000u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;
   Code = venc_wtab_add(Priv, VENC_580_REG_BUS_CFG, 0x00000080u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;
   Code = venc_wtab_add(Priv, VENC_580_REG_WATCHDOG, watchdog_limit(W16, H16),
                        Err);
   if (Code != VENC_WTAB_OK)
      return Code;

   /* QoS 的开关、周期与三个阈值，以及空闲检测，都不开。 */
   Code = venc_wtab_add(Priv, VENC_580_REG_QOS, 0u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;
   Code = venc_wtab_add(Priv, VENC_580_REG_QOS_STAT_PERIOD, 0u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;
   Code = venc_wtab_add(Priv, VENC_580_REG_QOS_THD_LOW, 0u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;
   Code = venc_wtab_add(Priv, VENC_580_REG_QOS_THD_MID, 0u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;
   Code = venc_wtab_add(Priv, VENC_580_REG_QOS_THD_HIGH, 0u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;
   Code = venc_wtab_add(Priv, VENC_580_REG_IDLE, 0u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;

   /* 功能使能：时钟开、内部复位撤销、完成时更新运动矢量预测，SRAM 门控不开。 */
   Code = venc_wtab_add(Priv, VENC_580_REG_FUNC, 0x00000007u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;
   Code = venc_wtab_add(Priv, VENC_580_REG_RDO_CG, 0u, Err);
   if (Code != VENC_WTAB_OK)
      return Code;

   /* 核号 0。 */
   return venc_wtab_add(Priv, VENC_580_REG_CORE, 0u, Err);
}
