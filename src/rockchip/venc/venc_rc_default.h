/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-RC

/*
 * 缺省码率的纯函数与它用到的四个取值范围（码率的上下限、宽高的上限、帧率分母的
 * 上限）。
 *
 * 本头只含 <stdint.h>：Media Foundation 前端（src/gallium/frontends/mediafoundation）
 * 直接包含它，那一档既没有主仓库 driver/ 的 -I，也不链接编码库。venc_rc.h 包含
 * 本头，编码库与其它包含方取到的值不变；公式只有这一份，所以推出的码率不会被
 * venc_rc_check_config 拒收。
 */

#ifndef VENC_RC_DEFAULT_H
#define VENC_RC_DEFAULT_H

#include <stdint.h>

#define VENC_RC_BPS_MIN                    1000u
#define VENC_RC_BPS_MAX                    800000000u
#define VENC_RC_DIM_MAX                    8192u
/* 帧率分母的上限：使 GOP 位数的乘积 GopLen × AllocBps × FpsDen 不超过 2^55。 */
#define VENC_RC_FPS_DEN_MAX                65535u

/*
 * 按分辨率与帧率推一个缺省的目标码率（bit/s）：每像素每帧 1/8 位，即
 * 宽 × 高 × 帧率 / 8。系数照厂商库 MPP 的编码工具在未给码率时的取法 [参考:
 * ext-src/rockchip-mpp/utils/mpi_enc_utils.c:2227-2228]；MPP 把帧率截成整数再乘，
 * 这里先乘后除、只截断一次，分数帧率（例如 30000/1001）按精确值换算，与 venc_rc.c
 * 的整数规则一致。
 *
 * 宽、高、帧率有一项为 0 或超出配置的取值范围时推不出，返回 0；其余情况的取值截到
 * VENC_RC_BPS_MIN～VENC_RC_BPS_MAX，所以推出来的值不会被 venc_rc_check_config 按
 * BITRATE 拒收。
 *
 * 写成本头里的 inline：Media Foundation 的前端
 * （src/gallium/frontends/mediafoundation）在输出类型没有 MF_MT_AVG_BITRATE 时
 * 调它，而 HMFT 的动态库不链接编码库（src/rockchip/venc），取一个符号会缺外部
 * 符号。公式只有这一份。
 */
static inline uint32_t
venc_rc_default_bps (uint32_t Width, uint32_t Height, uint32_t FpsNum,
                     uint32_t FpsDen)
{
   uint64_t Bps;

   if (Width == 0u || Height == 0u || FpsNum == 0u || FpsDen == 0u ||
       Width > VENC_RC_DIM_MAX || Height > VENC_RC_DIM_MAX ||
       FpsDen > VENC_RC_FPS_DEN_MAX)
      return 0u;

   /* 宽 × 高不超过 2^26，再乘 32 位的帧率分子不超过 2^58，64 位装得下。 */
   Bps = (uint64_t)Width * Height * FpsNum / (8u * (uint64_t)FpsDen);
   if (Bps < VENC_RC_BPS_MIN)
      return VENC_RC_BPS_MIN;
   if (Bps > VENC_RC_BPS_MAX)
      return VENC_RC_BPS_MAX;
   return (uint32_t)Bps;
}

#endif /* VENC_RC_DEFAULT_H */
