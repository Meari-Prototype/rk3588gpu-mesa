/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * IEP2 I5O2 作业的写表与私有数据。
 *
 * 写序照厂商的每个作业：先配置（格式、尺寸、行距、模式、地址、各项门限），再 OSD
 * 八个区，再 16 个运动表寄存器，再真运动矢量表的两个字，最后帧合并。内核在每个
 * 作业里另写三笔（WORK_MODE、TIMEOUT_CFG、INT_EN）再加启动笔，写表里没有它们
 * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:377-604]。
 * 写序不按偏移升序：寄存器的副作用只在启动笔之后，次序本身不影响结果；按同一写序
 * 便于与厂商逐行对照。
 *
 * 参数取 MPP 的缺省值，再按 iep2_set_param 两类换算：行距按 32 位字、尺寸按 16 × 4
 * 的块对齐、OSD 像素门限按宽度算。
 * [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2.c:99-163]
 * [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2.c:296-341]
 */

#include <string.h>

#include "iep2_wtab.h"
#include "video_wtab.h"

/* 库对外的条目数与内核共享头的可写表逐项同号：内核的整表核对要求 60 个偏移每个
 * 都出现，写表少一条就被拒。 */
RKGPU_W_STATIC_ASSERT(IEP2_WTAB_ENTRIES == RKG_VID_VALID_IEP2_WRITABLE_COUNT,
                      "the 60 entries match the kernel writable table");
RKGPU_W_STATIC_ASSERT(sizeof(RKG_VID_SUB_ENC_PRIV) == RKG_VID_SUB_ENC_PRIV_SIZE,
                      "the IEP2 private data is the same 16408 bytes as encoders");
/* 0x004 的 bit19～22 是内核的复位与保护位：作业校验拒绝用户值里的这四个位。 */
RKGPU_W_STATIC_ASSERT(IEP2_CFG0_RESET_MASK == RKG_VID_VALID_IEP2_CONFIG0_RESET,
                      "the reset mask matches the kernel entry check");

/* 行距的上限：两个行距字段都是 16 位，按 32 位字计，因此字节上限是 0xFFFF × 4。 */
#define IEP2_STRIDE_MAX (0xFFFFu * 4u)

/* IEP2 的缺省参数（MPP iep2_init 的初值）。与尺寸相关的三项（行距、块数、OSD
 * 像素门限）在写表时按作业的宽高换算，不在这里。 */
struct iep2_defaults {
   uint32_t src_fmt;
   uint32_t src_yuv_swap;
   uint32_t dst_fmt;
   uint32_t dst_yuv_swap;
   uint32_t dil_out_mode;
   uint32_t md_theta;
   uint32_t md_r;
   uint32_t md_lambda;
   uint32_t dect_resi_thr;
   uint32_t osd_area_num;
   uint32_t osd_gradh_thr;
   uint32_t osd_gradv_thr;
   uint32_t osd_pos_limit_en;
   uint32_t osd_pos_limit_num;
   uint32_t osd_limit_area[2];
   uint32_t osd_line_num;
   uint32_t me_pena;
   uint32_t mv_similar_thr;
   uint32_t mv_similar_num_thr0;
   uint32_t mv_bonus;
   uint32_t me_thr_offset;
   uint32_t mv_left_limit;
   uint32_t mv_right_limit;
   uint32_t eedi_thr0;
   uint32_t ble_backtoma_num;
   uint32_t comb_osd_vld;      /* 八路 OSD 有效位合成一个掩码，缺省全 1 */
   uint32_t comb_t_thr;
   uint32_t comb_feature_thr;
   uint32_t comb_cnt_thr;
};

static const struct iep2_defaults iep2_param_defaults = {
   3u, 0u, 3u, 0u,             /* 输入与输出都是 420 半平面、UV 在前（NV12 的次序） */
   0u,                         /* 逐行输出 */
   1u, 6u, 4u,                 /* 运动检测：θ、邻域、λ */
   30u, 0u, 60u, 60u,          /* 场序检测门限、OSD 区数、两个梯度门限 */
   0u, 0u,                     /* OSD 位置限制关 */
   { 0u, 0u },
   2u,                         /* OSD 行数 */
   5u, 4u, 4u, 10u, 20u,       /* 运动估计：惩罚、相似门限、相似数、奖励、门限偏移 */
   28u, 27u,                   /* 运动矢量左界与右界 */
   12u,                        /* EEDI 门限 */
   1u,                         /* BLE 回退量 */
   0xFFu,                      /* 八路 OSD 全有效 */
   4u, 16u, 0u,                /* 帧合并的三个门限 */
};

/* 16 个运动表寄存器：厂商缺省的一张级联表，直接在作业里写。
 * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:81-86] */
static const uint32_t iep2_mtn_tab[IEP2_MTN_TAB_WORDS] = {
   0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
   0x01010000u, 0x06050302u, 0x0F0D0A08u, 0x1C191512u,
   0x2B282420u, 0x3634312Eu, 0x3D3C3A38u, 0x40403F3Eu,
   0x40404040u, 0x40404040u, 0x40404040u, 0x40404040u,
};

/* 写表游标：条目数组由调用方提供，n 是已写条数。 */
struct iep2_out {
   RKG_VID_REG_ENTRY *entry;
   uint32_t           count;
};

static void
put (struct iep2_out *out, uint16_t reg, uint32_t value)
{
   out->entry[out->count].Reg = reg;
   out->entry[out->count].Flags = 0u;
   out->entry[out->count].Value = value;
   out->count++;
}

/* 地址寄存器：值非 0 时标 IOVA。半平面格式的三个 V 地址写 0、不标地址，作业校验
 * 对地址表里值为 0 的条目不判（这一路缓冲不用）。 */
static void
put_addr (struct iep2_out *out, uint16_t reg, uint32_t iova)
{
   put(out, reg, iova);
   out->entry[out->count - 1u].Flags = RKG_VID_REG_F_IOVA;
}

/* 真运动矢量表的一个字：项 k 的 6 位值在 [8k+7:8k+2]，有效位在 bit 8k。
 * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:560-587] */
static uint32_t
tru_word (const int8_t list[IEP2_MV_TRU_COUNT],
          const uint8_t vld[IEP2_MV_TRU_COUNT], uint32_t first)
{
   uint32_t word = 0u;
   uint32_t k;

   for (k = 0u; k < 4u; k++) {
      uint32_t i = first + k;

      if (vld[i] == 0u)
         continue;
      word |= IEP2_MV_TRU_VALUE(k, (uint32_t)(int32_t)list[i]);
      word |= IEP2_MV_TRU_VLD(k);
   }
   return word;
}

/* 两个行距的核对：必须是 4 的倍数（硬件按 32 位字计），不小于按 16 对齐之后的宽，
 * 不大于 0xFFFF × 4。 */
static int
stride_ok (uint32_t width, uint32_t stride)
{
   uint32_t aligned = (width + IEP2_TILE_W - 1u) / IEP2_TILE_W * IEP2_TILE_W;

   if ((stride % 4u) != 0u)
      return 0;
   if (stride < aligned || stride > IEP2_STRIDE_MAX)
      return 0;
   return 1;
}

enum iep2_build_status
iep2_build (const struct iep2_job *job, RKG_VID_REG_ENTRY *out,
            uint32_t cap, uint32_t *out_count)
{
   const struct iep2_defaults *d = &iep2_param_defaults;
   struct iep2_out o;
   uint32_t tile_cols;
   uint32_t tile_rows;
   uint32_t width;
   uint32_t height;
   uint32_t dil;
   uint32_t i;

   /* 出参缓冲不可用时没有可写的地方，与"cap 装不下 60 条"同一类结果。 */
   if (job == NULL || out == NULL || out_count == NULL)
      return IEP2_BUILD_CAP;
   *out_count = 0u;

   /* 核对次序固定：先看调用方的缓冲，再看尺寸、场序、行距，最后看地址。任一不通过
    * 都不写条目：调用方看到条目数 0 就知道这张表不可用。 */
   if (cap < IEP2_WTAB_ENTRIES)
      return IEP2_BUILD_CAP;
   if (job->width == 0u || job->height == 0u ||
       job->width > IEP2_MAX_WIDTH || job->height > IEP2_MAX_HEIGHT)
      return IEP2_BUILD_SIZE;
   if (job->field_order != IEP2_FIELD_TFF && job->field_order != IEP2_FIELD_BFF)
      return IEP2_BUILD_FIELD;
   if (!stride_ok(job->width, job->src_stride) ||
       !stride_ok(job->width, job->dst_stride))
      return IEP2_BUILD_STRIDE;
   if (job->cur_y == 0u || job->cur_uv == 0u ||
       job->nxt_y == 0u || job->nxt_uv == 0u ||
       job->pre_y == 0u || job->pre_uv == 0u ||
       job->top_y == 0u || job->top_c == 0u ||
       job->bot_y == 0u || job->bot_c == 0u ||
       job->md == 0u || job->mv == 0u || job->roi == 0u)
      return IEP2_BUILD_ADDR;

   tile_cols = (job->width + IEP2_TILE_W - 1u) / IEP2_TILE_W;
   tile_rows = (job->height + IEP2_TILE_H - 1u) / IEP2_TILE_H;
   width = tile_cols * IEP2_TILE_W;
   height = tile_rows * IEP2_TILE_H;

   o.entry = out;
   o.count = 0u;

   /* 配置：格式、尺寸、行距、模式。
    * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:384-405] */
   put(&o, (uint16_t)IEP2_R_IEP_CONFIG0,
       IEP2_CFG0_SRC_FMT(d->src_fmt) |
       IEP2_CFG0_SRC_YUV_SWAP(d->src_yuv_swap) |
       IEP2_CFG0_DST_FMT(d->dst_fmt) |
       IEP2_CFG0_DST_YUV_SWAP(d->dst_yuv_swap) |
       IEP2_CFG0_DEBUG_DATA_EN(1u));
   /* 尺寸字段写"按 16 × 4 的块对齐之后减 1"：宽 720 写 719，高 480 写 479；1080 行
    * 写 1079，不是按 16 对齐的 1087。 */
   put(&o, (uint16_t)IEP2_R_SRC_IMG_SIZE,
       IEP2_SRC_PIC_WIDTH(width - 1u) | IEP2_SRC_PIC_HEIGHT(height - 1u));
   /* 行距的单位是 32 位字；半平面的 UV 行距与 Y 相同，输出只有一个行距字段。 */
   put(&o, (uint16_t)IEP2_R_VIR_SRC_IMG_WIDTH,
       IEP2_SRC_Y_STRIDE(job->src_stride / 4u) |
       IEP2_SRC_UV_STRIDE(job->src_stride / 4u));
   put(&o, (uint16_t)IEP2_R_VIR_DST_IMG_WIDTH,
       IEP2_DST_Y_STRIDE(job->dst_stride / 4u));

   /* 去隔行模式 I5O2：每作业置场序检测、反电视电影、OSD、运动补偿、边缘插值、
    * 边界消除、帧合并与运动矢量直方；λ 小于 8 时另置预检测。厂商在 I5O2 每作业置
    * 这些位，手册把 bit13、14 标为保留，按厂商写。
    * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:407-422] */
   dil = IEP2_DIL_FF_EN | IEP2_DIL_PD_EN | IEP2_DIL_OSD_EN | IEP2_DIL_MEMC_EN |
         IEP2_DIL_EEDI_EN | IEP2_DIL_BLE_EN | IEP2_DIL_COMB_EN |
         IEP2_DIL_MV_HIST_EN |
         IEP2_DIL_FIELD_ORDER(job->field_order) |
         IEP2_DIL_OUT_MODE(d->dil_out_mode) |
         IEP2_DIL_MODE(IEP2_DIL_MODE_I5O2);
   if (d->md_lambda < 8u)
      dil |= IEP2_DIL_MD_PRE_EN;
   put(&o, (uint16_t)IEP2_R_DIL_CONFIG0, dil);

   /* 三帧输入的地址。三个 V 地址写 0、不标地址：半平面格式不用 V 平面。
    * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:424-483] */
   put_addr(&o, (uint16_t)IEP2_R_SRC_ADDR_CURY, job->cur_y);
   put_addr(&o, (uint16_t)IEP2_R_SRC_ADDR_CURUV, job->cur_uv);
   put(&o, (uint16_t)IEP2_R_SRC_ADDR_CURV, 0u);
   put_addr(&o, (uint16_t)IEP2_R_SRC_ADDR_NXTY, job->nxt_y);
   put_addr(&o, (uint16_t)IEP2_R_SRC_ADDR_NXTUV, job->nxt_uv);
   put(&o, (uint16_t)IEP2_R_SRC_ADDR_NXTV, 0u);
   put_addr(&o, (uint16_t)IEP2_R_SRC_ADDR_PREY, job->pre_y);
   put_addr(&o, (uint16_t)IEP2_R_SRC_ADDR_PREUV, job->pre_uv);
   put(&o, (uint16_t)IEP2_R_SRC_ADDR_PREV, 0u);
   put_addr(&o, (uint16_t)IEP2_R_SRC_ADDR_MD, job->md);
   put_addr(&o, (uint16_t)IEP2_R_SRC_ADDR_MV, job->mv);
   put_addr(&o, (uint16_t)IEP2_R_DST_ADDR_MD, job->md);
   put_addr(&o, (uint16_t)IEP2_R_DST_ADDR_MV, job->mv);
   put_addr(&o, (uint16_t)IEP2_R_ROI_ADDR, job->roi);
   put_addr(&o, (uint16_t)IEP2_R_DST_ADDR_TOPY, job->top_y);
   put_addr(&o, (uint16_t)IEP2_R_DST_ADDR_TOPC, job->top_c);
   put_addr(&o, (uint16_t)IEP2_R_DST_ADDR_BOTY, job->bot_y);
   put_addr(&o, (uint16_t)IEP2_R_DST_ADDR_BOTC, job->bot_c);

   /* 运动检测、场序检测与 OSD 的门限。
    * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:485-510] */
   put(&o, (uint16_t)IEP2_R_MD_CONFIG0,
       IEP2_MD_THETA(d->md_theta) | IEP2_MD_R(d->md_r) |
       IEP2_MD_LAMBDA(d->md_lambda));
   put(&o, (uint16_t)IEP2_R_DECT_CONFIG0,
       IEP2_DECT_RESI_THR(d->dect_resi_thr) |
       IEP2_OSD_AREA_NUM(d->osd_area_num) |
       IEP2_OSD_GRADH_THR(d->osd_gradh_thr) |
       IEP2_OSD_GRADV_THR(d->osd_gradv_thr));
   put(&o, (uint16_t)IEP2_R_OSD_LIMIT_CONFIG,
       IEP2_OSD_POS_LIMIT_NUM(d->osd_pos_limit_num) |
       (d->osd_pos_limit_en != 0u ? IEP2_OSD_POS_LIMIT_EN : 0u));
   put(&o, (uint16_t)IEP2_R_OSD_LIMIT_AREA(0u), d->osd_limit_area[0]);
   put(&o, (uint16_t)IEP2_R_OSD_LIMIT_AREA(1u), d->osd_limit_area[1]);
   /* OSD 像素门限按宽度算：宽 × 26 ÷ 128。 */
   put(&o, (uint16_t)IEP2_R_OSD_CONFIG0,
       IEP2_OSD_PEC_THR((job->width * 26u) >> 7) |
       IEP2_OSD_LINE_NUM(d->osd_line_num));

   /* 运动估计、运动矢量边界、EEDI 与 BLE。
    * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:512-522] */
   put(&o, (uint16_t)IEP2_R_ME_CONFIG0,
       IEP2_ME_PENA(d->me_pena) |
       IEP2_MV_BONUS(d->mv_bonus) |
       IEP2_MV_SIMILAR_THR(d->mv_similar_thr) |
       IEP2_MV_SIMILAR_NUM_THR0(d->mv_similar_num_thr0) |
       IEP2_ME_THR_OFFSET(d->me_thr_offset));
   /* 左界写负数的 6 位补码：缺省 28 写成 (−28) & 0x3F = 0x24。 */
   put(&o, (uint16_t)IEP2_R_ME_LIMIT_CONFIG,
       IEP2_MV_LEFT_LIMIT((uint32_t)(-(int32_t)d->mv_left_limit)) |
       IEP2_MV_RIGHT_LIMIT(d->mv_right_limit));
   put(&o, (uint16_t)IEP2_R_EEDI_CONFIG0, IEP2_EEDI_THR0(d->eedi_thr0));
   put(&o, (uint16_t)IEP2_R_BLE_CONFIG0,
       IEP2_BLE_BACKTOMA_NUM(d->ble_backtoma_num));

   /* OSD 八个区：区数为 0 时八个都写 0。寄存器在作业之间保持上一次的值，少写一个
    * 就继承上一个作业（可能是别的进程）的配置。
    * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:525-541] */
   for (i = 0u; i < IEP2_OSD_AREAS; i++)
      put(&o, (uint16_t)IEP2_R_OSD_AREA_CONF(i), 0u);

   /* 16 个运动表寄存器：缺省表逐字写。
    * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:543-551] */
   for (i = 0u; i < IEP2_MTN_TAB_WORDS; i++)
      put(&o, (uint16_t)IEP2_R_DIL_MTN_TAB(i), iep2_mtn_tab[i]);

   /* 真运动矢量表的两个字：每字四项，无效项写 0。
    * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:560-587] */
   put(&o, (uint16_t)IEP2_R_MV_TRU_LIST(0u),
       tru_word(job->mv_list, job->mv_vld, 0u));
   put(&o, (uint16_t)IEP2_R_MV_TRU_LIST(1u),
       tru_word(job->mv_list, job->mv_vld, 4u));

   /* 帧合并：八路 OSD 有效位与三个门限。
    * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:589-604] */
   put(&o, (uint16_t)IEP2_R_COMB_CONFIG0,
       (d->comb_osd_vld & 0xFFu) |
       IEP2_COMB_T_THR(d->comb_t_thr) |
       IEP2_COMB_FEATURE_THR(d->comb_feature_thr) |
       IEP2_COMB_CNT_THR(d->comb_cnt_thr));

   *out_count = o.count;
   return IEP2_BUILD_OK;
}

const char *
iep2_build_status_text (enum iep2_build_status status)
{
   switch (status) {
   case IEP2_BUILD_OK:    return "ok";
   case IEP2_BUILD_CAP:   return "cap";
   case IEP2_BUILD_SIZE:  return "size";
   case IEP2_BUILD_FIELD: return "field";
   case IEP2_BUILD_STRIDE: return "stride";
   case IEP2_BUILD_ADDR:  return "addr";
   }
   return "?";
}

void
iep2_fill_priv (RKG_VID_SUB_ENC_PRIV *priv, uint32_t count, uint64_t user_seq)
{
   memset(priv, 0, sizeof(*priv));
   priv->Table.Magic = RKG_VID_SUB_PRIV_MAGIC;
   priv->Table.Version = RKG_VID_SUB_PRIV_VERSION;
   priv->Table.Unit = RKG_VID_SUB_UNIT_IEP2;
   priv->Table.Format = RKG_VID_SUB_FMT_IEP2;
   priv->Table.Count = (uint16_t)count;
   priv->Table.Flags = 0u;
   priv->UserSeq = user_seq;
}
