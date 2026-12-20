/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VDPU381 寄存器定义（vdpu381_regs.h）的主机单测。
 *
 * 核对三件事：
 *   - 五段的起始与段尾：与 MPP、主线参照里的寄存器号一致，段与段不重叠，
 *     也不越过内核允许写的上界 0x458。
 *   - 本测试用到的每个字段：寄存器偏移 4 对齐、落在五段之内，移位与宽度
 *     之和不超过 32 位。
 *   - 字段拼接：把已知取值拼成寄存器字与手算对照；参考信息与 POC 高位的
 *     格位换算逐格核对。
 *   - 三种格式共用的写表段：统计段按字段拆开与 MPP 的取值对照，超时分档的
 *     四档边界，公共段与行缓冲地址的条目，写表出错时出参的偏移与原因码。
 * 文档：VID-REG-COM
 */

#include <stdio.h>
#include <string.h>

#include "vdpu381_regs.h"
#include "vcodec_h264.h"
#include "vcodec_hevc.h"
#include "vcodec_vp9.h"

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

struct field {
   const char *name;
   uint32_t reg;
   uint32_t shift;
   uint32_t width;
};

/* 头里定义了移位与宽度的全部字段。整寄存器宽的（码流长度、POC、超时阈值
 * 等）不在表里，它们没有字段拆分。 */
static const struct field fields[] = {
   { "reg009.dec_mode", VDPU381_REG_DEC_MODE,
     VDPU381_REG009_DEC_MODE_SHIFT, VDPU381_REG009_DEC_MODE_WIDTH },
   { "reg012.wr_ddr_align_en", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_WR_DDR_ALIGN_EN_SHIFT, VDPU381_REG012_WR_DDR_ALIGN_EN_WIDTH },
   { "reg012.colmv_compress_en", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_COLMV_COMPRESS_EN_SHIFT, VDPU381_REG012_COLMV_COMPRESS_EN_WIDTH },
   { "reg012.fbc_e", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_FBC_E_SHIFT, VDPU381_REG012_FBC_E_WIDTH },
   { "reg012.buspr_slot_disable", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_BUSPR_SLOT_DISABLE_SHIFT, VDPU381_REG012_BUSPR_SLOT_DISABLE_WIDTH },
   { "reg012.error_info_en", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_ERROR_INFO_EN_SHIFT, VDPU381_REG012_ERROR_INFO_EN_WIDTH },
   { "reg012.info_collect_en", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_INFO_COLLECT_EN_SHIFT, VDPU381_REG012_INFO_COLLECT_EN_WIDTH },
   { "reg012.wait_reset_en", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_WAIT_RESET_EN_SHIFT, VDPU381_REG012_WAIT_RESET_EN_WIDTH },
   { "reg012.scanlist_addr_valid_en", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_SCANLIST_ADDR_VALID_EN_SHIFT, VDPU381_REG012_SCANLIST_ADDR_VALID_EN_WIDTH },
   { "reg012.scale_down_en", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_SCALE_DOWN_EN_SHIFT, VDPU381_REG012_SCALE_DOWN_EN_WIDTH },
   { "reg012.error_cfg_wr_disable", VDPU381_REG_SECONDARY_EN,
     VDPU381_REG012_ERROR_CFG_WR_DISABLE_SHIFT, VDPU381_REG012_ERROR_CFG_WR_DISABLE_WIDTH },
   { "reg013.timeout_mode", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_TIMEOUT_MODE_SHIFT, VDPU381_REG013_TIMEOUT_MODE_WIDTH },
   { "reg013.req_timeout_rst_sel", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_REQ_TIMEOUT_RST_SEL_SHIFT, VDPU381_REG013_REQ_TIMEOUT_RST_SEL_WIDTH },
   { "reg013.dec_commonirq_mode", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_DEC_COMMONIRQ_MODE_SHIFT, VDPU381_REG013_DEC_COMMONIRQ_MODE_WIDTH },
   { "reg013.stmerror_waitdecfifo_empty", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_STMERROR_WAITDECFIFO_EMPTY_SHIFT, VDPU381_REG013_STMERROR_WAITDECFIFO_EMPTY_WIDTH },
   { "reg013.h26x_streamd_error_mode", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_H26X_STREAMD_ERROR_MODE_SHIFT, VDPU381_REG013_H26X_STREAMD_ERROR_MODE_WIDTH },
   { "reg013.allow_not_wr_unref_bframe", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_ALLOW_NOT_WR_UNREF_BFRAME_SHIFT, VDPU381_REG013_ALLOW_NOT_WR_UNREF_BFRAME_WIDTH },
   { "reg013.fbc_output_wr_disable", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_FBC_OUTPUT_WR_DISABLE_SHIFT, VDPU381_REG013_FBC_OUTPUT_WR_DISABLE_WIDTH },
   { "reg013.colmv_error_mode", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_COLMV_ERROR_MODE_SHIFT, VDPU381_REG013_COLMV_ERROR_MODE_WIDTH },
   { "reg013.h26x_error_mode", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_H26X_ERROR_MODE_SHIFT, VDPU381_REG013_H26X_ERROR_MODE_WIDTH },
   { "reg013.ycacherd_prior", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_YCACHERD_PRIOR_SHIFT, VDPU381_REG013_YCACHERD_PRIOR_WIDTH },
   { "reg013.cur_pic_is_idr", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_CUR_PIC_IS_IDR_SHIFT, VDPU381_REG013_CUR_PIC_IS_IDR_WIDTH },
   { "reg013.right_auto_rst_disable", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_RIGHT_AUTO_RST_DISABLE_SHIFT, VDPU381_REG013_RIGHT_AUTO_RST_DISABLE_WIDTH },
   { "reg013.frame_end_err_rst_flag", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_FRAME_END_ERR_RST_FLAG_SHIFT, VDPU381_REG013_FRAME_END_ERR_RST_FLAG_WIDTH },
   { "reg013.rd_prior_mode", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_RD_PRIOR_MODE_SHIFT, VDPU381_REG013_RD_PRIOR_MODE_WIDTH },
   { "reg013.rd_ctrl_prior_mode", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_RD_CTRL_PRIOR_MODE_SHIFT, VDPU381_REG013_RD_CTRL_PRIOR_MODE_WIDTH },
   { "reg013.filter_outbuf_mode", VDPU381_REG_EN_MODE_SET,
     VDPU381_REG013_FILTER_OUTBUF_MODE_SHIFT, VDPU381_REG013_FILTER_OUTBUF_MODE_WIDTH },
   { "reg015.rlc_mode_direct_write", VDPU381_REG_STREAM_PARAM,
     VDPU381_REG015_RLC_MODE_DIRECT_WRITE_SHIFT, VDPU381_REG015_RLC_MODE_DIRECT_WRITE_WIDTH },
   { "reg015.rlc_mode", VDPU381_REG_STREAM_PARAM,
     VDPU381_REG015_RLC_MODE_SHIFT, VDPU381_REG015_RLC_MODE_WIDTH },
   { "reg015.strm_start_bit", VDPU381_REG_STREAM_PARAM,
     VDPU381_REG015_STRM_START_BIT_SHIFT, VDPU381_REG015_STRM_START_BIT_WIDTH },
   { "reg017.slice_num", VDPU381_REG_SLICE_NUM,
     VDPU381_REG017_SLICE_NUM_SHIFT, VDPU381_REG017_SLICE_NUM_WIDTH },
   { "reg018.y_hor_virstride", VDPU381_REG_Y_HOR_STRIDE,
     VDPU381_REG018_Y_HOR_STRIDE_SHIFT, VDPU381_REG018_Y_HOR_STRIDE_WIDTH },
   { "reg019.uv_hor_virstride", VDPU381_REG_UV_HOR_STRIDE,
     VDPU381_REG019_UV_HOR_STRIDE_SHIFT, VDPU381_REG019_UV_HOR_STRIDE_WIDTH },
   { "reg020.y_virstride", VDPU381_REG_Y_STRIDE,
     VDPU381_REG020_Y_STRIDE_SHIFT, VDPU381_REG020_Y_STRIDE_WIDTH },
   { "reg021.inter_error_prc_mode", VDPU381_REG_ERROR_CTRL,
     VDPU381_REG021_INTER_ERROR_PRC_MODE_SHIFT, VDPU381_REG021_INTER_ERROR_PRC_MODE_WIDTH },
   { "reg021.error_intra_mode", VDPU381_REG_ERROR_CTRL,
     VDPU381_REG021_ERROR_INTRA_MODE_SHIFT, VDPU381_REG021_ERROR_INTRA_MODE_WIDTH },
   { "reg021.error_deb_en", VDPU381_REG_ERROR_CTRL,
     VDPU381_REG021_ERROR_DEB_EN_SHIFT, VDPU381_REG021_ERROR_DEB_EN_WIDTH },
   { "reg025.cabac_err_en_highbits", VDPU381_REG_CABAC_ERR_EN_HI,
     VDPU381_REG025_CABAC_ERR_EN_HIGHBITS_SHIFT, VDPU381_REG025_CABAC_ERR_EN_HIGHBITS_WIDTH },
   { "reg026.block_gating", VDPU381_REG_BLOCK_GATING,
     VDPU381_REG026_BLOCK_GATING_SHIFT, VDPU381_REG026_BLOCK_GATING_WIDTH },
   { "reg026.reg_cfg_gating_en", VDPU381_REG_BLOCK_GATING,
     VDPU381_REG026_REG_CFG_GATING_EN_SHIFT, VDPU381_REG026_REG_CFG_GATING_EN_WIDTH },
   { "reg064.h26x_frame_orslice", VDPU381_REG_H26X_SET,
     VDPU381_REG064_H26X_FRAME_ORSLICE_SHIFT, VDPU381_REG064_H26X_FRAME_ORSLICE_WIDTH },
   { "reg064.h26x_rps_mode", VDPU381_REG_H26X_SET,
     VDPU381_REG064_H26X_RPS_MODE_SHIFT, VDPU381_REG064_H26X_RPS_MODE_WIDTH },
   { "reg064.h26x_stream_mode", VDPU381_REG_H26X_SET,
     VDPU381_REG064_H26X_STREAM_MODE_SHIFT, VDPU381_REG064_H26X_STREAM_MODE_WIDTH },
   { "reg064.h26x_stream_lastpacket", VDPU381_REG_H26X_SET,
     VDPU381_REG064_H26X_STREAM_LASTPACKET_SHIFT, VDPU381_REG064_H26X_STREAM_LASTPACKET_WIDTH },
   { "reg064.h264_firstslice_flag", VDPU381_REG_H26X_SET,
     VDPU381_REG064_H264_FIRSTSLICE_FLAG_SHIFT, VDPU381_REG064_H264_FIRSTSLICE_FLAG_WIDTH },
   { "reg112.ref_error_field", VDPU381_REG_ERROR_REF_INFO,
     VDPU381_REG112_REF_ERROR_FIELD_SHIFT, VDPU381_REG112_REF_ERROR_FIELD_WIDTH },
   { "reg112.ref_error_topfield", VDPU381_REG_ERROR_REF_INFO,
     VDPU381_REG112_REF_ERROR_TOPFIELD_SHIFT, VDPU381_REG112_REF_ERROR_TOPFIELD_WIDTH },
   { "reg112.ref_error_topfield_used", VDPU381_REG_ERROR_REF_INFO,
     VDPU381_REG112_REF_ERROR_TOPFIELD_USED_SHIFT, VDPU381_REG112_REF_ERROR_TOPFIELD_USED_WIDTH },
   { "reg112.ref_error_botfield_used", VDPU381_REG_ERROR_REF_INFO,
     VDPU381_REG112_REF_ERROR_BOTFIELD_USED_SHIFT, VDPU381_REG112_REF_ERROR_BOTFIELD_USED_WIDTH },
   { "reg204.cur_poc_highbit", VDPU381_REG_CUR_POC_HIGH,
     VDPU381_REG204_CUR_POC_HIGH_SHIFT, VDPU381_REG204_CUR_POC_HIGH_WIDTH },
   { "reg256.axi_perf_work_e", VDPU381_REG_STAT_PERF_CTRL0,
     VDPU381_REG256_AXI_PERF_WORK_E_SHIFT, VDPU381_REG256_AXI_PERF_WORK_E_WIDTH },
   { "reg256.axi_perf_clr_e", VDPU381_REG_STAT_PERF_CTRL0,
     VDPU381_REG256_AXI_PERF_CLR_E_SHIFT, VDPU381_REG256_AXI_PERF_CLR_E_WIDTH },
   { "reg256.axi_cnt_type", VDPU381_REG_STAT_PERF_CTRL0,
     VDPU381_REG256_AXI_CNT_TYPE_SHIFT, VDPU381_REG256_AXI_CNT_TYPE_WIDTH },
   { "reg257.addr_align_type", VDPU381_REG_STAT_PERF_CTRL1,
     VDPU381_REG257_ADDR_ALIGN_TYPE_SHIFT, VDPU381_REG257_ADDR_ALIGN_TYPE_WIDTH },
   { "reg270.bus2mc_buffer_qos_level", VDPU381_REG_STAT_QOS_CTRL,
     VDPU381_REG270_BUS2MC_BUFFER_QOS_LEVEL_SHIFT, VDPU381_REG270_BUS2MC_BUFFER_QOS_LEVEL_WIDTH },
   { "reg270.axi_rd_hurry_level", VDPU381_REG_STAT_QOS_CTRL,
     VDPU381_REG270_AXI_RD_HURRY_LEVEL_SHIFT, VDPU381_REG270_AXI_RD_HURRY_LEVEL_WIDTH },
   { "reg270.axi_wr_qos", VDPU381_REG_STAT_QOS_CTRL,
     VDPU381_REG270_AXI_WR_QOS_SHIFT, VDPU381_REG270_AXI_WR_QOS_WIDTH },
   { "reg270.axi_wr_hurry_level", VDPU381_REG_STAT_QOS_CTRL,
     VDPU381_REG270_AXI_WR_HURRY_LEVEL_SHIFT, VDPU381_REG270_AXI_WR_HURRY_LEVEL_WIDTH },
   { "reg270.axi_rd_qos", VDPU381_REG_STAT_QOS_CTRL,
     VDPU381_REG270_AXI_RD_QOS_SHIFT, VDPU381_REG270_AXI_RD_QOS_WIDTH },
};

/* 五段：偏移与寄存器号一一对应，段尾是段内最后一个寄存器，段按升序排且不
 * 重叠，最末一段不越过 0x458。 */
static void
test_segments(void)
{
   static const struct {
      const char *name;
      uint32_t base;
      uint32_t end;
      uint32_t first;
      uint32_t last;
   } segs[] = {
      { "common", VDPU381_SEG_COMMON_BASE, VDPU381_SEG_COMMON_END, 8, 32 },
      { "param", VDPU381_SEG_PARAM_BASE, VDPU381_SEG_PARAM_END, 64, 112 },
      { "addr", VDPU381_SEG_ADDR_BASE, VDPU381_SEG_ADDR_END, 128, 197 },
      { "poc-high", VDPU381_SEG_POC_HIGH_BASE, VDPU381_SEG_POC_HIGH_END, 200, 204 },
      { "stat", VDPU381_SEG_STAT_BASE, VDPU381_SEG_STAT_END, 256, 277 },
   };

   for (unsigned i = 0; i < sizeof(segs) / sizeof(segs[0]); i++) {
      CHECK(segs[i].base == VDPU381_REG(segs[i].first),
            "%s: base 0x%x, reg(%u) is 0x%x", segs[i].name, segs[i].base,
            segs[i].first, VDPU381_REG(segs[i].first));
      CHECK(segs[i].end == VDPU381_REG(segs[i].last),
            "%s: end 0x%x, reg(%u) is 0x%x", segs[i].name, segs[i].end,
            segs[i].last, VDPU381_REG(segs[i].last));
      CHECK(segs[i].base % 4u == 0u && segs[i].end % 4u == 0u,
            "%s: 0x%x..0x%x not 4-byte aligned", segs[i].name, segs[i].base,
            segs[i].end);
      CHECK(segs[i].base <= segs[i].end, "%s: base above end", segs[i].name);
   }

   for (unsigned i = 0; i + 1 < sizeof(segs) / sizeof(segs[0]); i++) {
      CHECK(segs[i].end < segs[i + 1].base, "%s end 0x%x overlaps %s base 0x%x",
            segs[i].name, segs[i].end, segs[i + 1].name, segs[i + 1].base);
   }

   CHECK(segs[4].end <= 0x458u, "stat segment ends at 0x%x, limit is 0x458",
         segs[4].end);

   /* 地址段里的几个寄存器：码流、colmv、PPS、RPS、缩放表、CABAC 表。 */
   CHECK(VDPU381_REG(128) == 0x200u, "reg128 0x%x", VDPU381_REG(128));
   CHECK(VDPU381_REG(131) == 0x20Cu, "reg131 0x%x", VDPU381_REG(131));
   CHECK(VDPU381_REG(161) == 0x284u, "reg161 0x%x", VDPU381_REG(161));
   CHECK(VDPU381_REG(163) == 0x28Cu, "reg163 0x%x", VDPU381_REG(163));
   CHECK(VDPU381_REG(180) == 0x2D0u, "reg180 0x%x", VDPU381_REG(180));
   CHECK(VDPU381_REG(197) == 0x314u, "reg197 0x%x", VDPU381_REG(197));
}

/* 每个字段：寄存器偏移对齐、落在五段之内，移位与宽度之和不超过 32。 */
static void
test_field_ranges(void)
{
   for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
      const struct field *f = &fields[i];

      CHECK(f->reg % 4u == 0u, "%s: reg 0x%x not 4-byte aligned", f->name,
            f->reg);
      CHECK(f->reg >= VDPU381_SEG_COMMON_BASE && f->reg <= VDPU381_SEG_STAT_END,
            "%s: reg 0x%x outside the five segments", f->name, f->reg);
      CHECK(f->width > 0u, "%s: zero width", f->name);
      CHECK(f->shift + f->width <= 32u,
            "%s: shift %u + width %u exceeds 32", f->name, f->shift, f->width);
   }
}

/* 把 init_common_regs 的取值拼成寄存器字，与手算对照。取值来自 MPP 的
 * init_common_regs（RK3588 分支）与主线 rkvdec-vdpu381-h264.c 的同名步骤。 */
static void
test_common_words(void)
{
   uint32_t w;

   w = vdpu381_field_pack(1u, VDPU381_REG009_DEC_MODE_SHIFT,
                          VDPU381_REG009_DEC_MODE_WIDTH);
   CHECK(w == 0x00000001u, "reg009 h264 mode 0x%x", w);

   w = vdpu381_field_pack(1u, VDPU381_REG012_COLMV_COMPRESS_EN_SHIFT,
                          VDPU381_REG012_COLMV_COMPRESS_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG012_WAIT_RESET_EN_SHIFT,
                          VDPU381_REG012_WAIT_RESET_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG012_SCANLIST_ADDR_VALID_EN_SHIFT,
                          VDPU381_REG012_SCANLIST_ADDR_VALID_EN_WIDTH);
   CHECK(w == 0x00000182u, "reg012 0x%x", w);

   w = vdpu381_field_pack(1u, VDPU381_REG013_TIMEOUT_MODE_SHIFT,
                          VDPU381_REG013_TIMEOUT_MODE_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG013_H26X_STREAMD_ERROR_MODE_SHIFT,
                          VDPU381_REG013_H26X_STREAMD_ERROR_MODE_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG013_COLMV_ERROR_MODE_SHIFT,
                          VDPU381_REG013_COLMV_ERROR_MODE_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG013_H26X_ERROR_MODE_SHIFT,
                          VDPU381_REG013_H26X_ERROR_MODE_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG013_CUR_PIC_IS_IDR_SHIFT,
                          VDPU381_REG013_CUR_PIC_IS_IDR_WIDTH);
   CHECK(w == 0x01048201u, "reg013 0x%x", w);

   w = vdpu381_field_pack(1u, VDPU381_REG021_ERROR_INTRA_MODE_SHIFT,
                          VDPU381_REG021_ERROR_INTRA_MODE_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG021_ERROR_DEB_EN_SHIFT,
                          VDPU381_REG021_ERROR_DEB_EN_WIDTH);
   CHECK(w == 0x00000006u, "reg021 0x%x", w);

   w = vdpu381_field_pack(1u, VDPU381_REG026_REG_CFG_GATING_EN_SHIFT,
                          VDPU381_REG026_REG_CFG_GATING_EN_WIDTH) |
       vdpu381_field_pack(0xFFFEFu, VDPU381_REG026_BLOCK_GATING_SHIFT,
                          VDPU381_REG026_BLOCK_GATING_WIDTH);
   CHECK(w == 0x800FFFEFu, "reg026 0x%x", w);

   w = vdpu381_field_pack(0x3FFFu, VDPU381_REG017_SLICE_NUM_SHIFT,
                          VDPU381_REG017_SLICE_NUM_WIDTH);
   CHECK(w == 0x00003FFFu, "reg017 0x%x", w);

   w = vdpu381_field_pack(0xFFFFFFFFu, VDPU381_REG025_CABAC_ERR_EN_HIGHBITS_SHIFT,
                          VDPU381_REG025_CABAC_ERR_EN_HIGHBITS_WIDTH);
   CHECK(w == 0x3FFFFFFFu, "reg025 0x%x", w);

   w = vdpu381_field_pack(1u, VDPU381_REG064_H264_FIRSTSLICE_FLAG_SHIFT,
                          VDPU381_REG064_H264_FIRSTSLICE_FLAG_WIDTH);
   CHECK(w == 0x00000010u, "reg064 0x%x", w);

   /* 超宽的值只取低 width 位；width 32 取整个值。 */
   w = vdpu381_field_pack(0xFFFFFFFFu, 0u, 10u);
   CHECK(w == 0x000003FFu, "pack low 10 bits 0x%x", w);
   w = vdpu381_field_pack(0x12345678u, 0u, 32u);
   CHECK(w == 0x12345678u, "pack 32 bits 0x%x", w);
}

/* 参考信息：16 个参考，每寄存器 4 格、每格 8 位；四个标志在格内的 0～3 位。 */
static void
test_ref_info(void)
{
   for (unsigned slot = 0; slot < 16; slot++) {
      uint32_t reg = VDPU381_REF_INFO_REG(slot);
      uint32_t shift = VDPU381_REF_INFO_SLOT_SHIFT(slot);
      uint32_t expect_reg = 0x18Cu + (slot / 4u) * 4u;
      uint32_t expect_shift = (slot % 4u) * 8u;

      CHECK(reg == expect_reg, "slot %u: reg 0x%x, expected 0x%x", slot, reg,
            expect_reg);
      CHECK(shift == expect_shift, "slot %u: shift %u, expected %u", slot,
            shift, expect_shift);
      CHECK(reg <= VDPU381_SEG_ADDR_END, "slot %u: reg 0x%x past the segment",
            slot, reg);
   }

   CHECK(vdpu381_field_pack(1u, VDPU381_REF_INFO_SLOT_SHIFT(3) +
                            VDPU381_REF_INFO_TOP_FIELD_USED_BIT, 1u) ==
         (1u << 25), "slot 3 top-field-used is not bit 25");
   CHECK(vdpu381_field_pack(1u, VDPU381_REF_INFO_SLOT_SHIFT(15) +
                            VDPU381_REF_INFO_BOT_FIELD_USED_BIT, 1u) ==
         (1u << 26), "slot 15 bot-field-used is not bit 26");

   /* 错误参考的四个标志 */
   CHECK(VDPU381_REG112_REF_ERROR_FIELD_SHIFT == 0u, "reg112 field bit");
   CHECK(VDPU381_REG112_REF_ERROR_TOPFIELD_USED_SHIFT == 2u, "reg112 top used bit");
   CHECK(VDPU381_REG112_REF_ERROR_BOTFIELD_USED_SHIFT == 3u, "reg112 bot used bit");
}

/* POC 高位：32 个参考每 4 位、每寄存器 8 个；当前图的 4 位在 reg204 的低 4 位。 */
static void
test_poc_high(void)
{
   for (unsigned ref = 0; ref < 32; ref++) {
      uint32_t reg = VDPU381_POC_HIGH_REF_REG(ref);
      uint32_t shift = VDPU381_POC_HIGH_REF_SHIFT(ref);
      uint32_t expect_reg = 0x320u + (ref / 8u) * 4u;
      uint32_t expect_shift = (ref % 8u) * 4u;

      CHECK(reg == expect_reg, "ref %u: reg 0x%x, expected 0x%x", ref, reg,
            expect_reg);
      CHECK(shift == expect_shift, "ref %u: shift %u, expected %u", ref, shift,
            expect_shift);
      CHECK(reg <= VDPU381_SEG_POC_HIGH_END, "ref %u: reg 0x%x past the segment",
            ref, reg);
   }

   CHECK(VDPU381_POC_HIGH_REF_REG(31u) == 0x32Cu, "ref 31 reg 0x%x",
         VDPU381_POC_HIGH_REF_REG(31u));
   CHECK(VDPU381_POC_HIGH_REF_SHIFT(31u) == 28u, "ref 31 shift %u",
         VDPU381_POC_HIGH_REF_SHIFT(31u));
   CHECK(VDPU381_REG_CUR_POC_HIGH == 0x330u, "cur POC high reg 0x%x",
         VDPU381_REG_CUR_POC_HIGH);
}

/* 按字段取出寄存器字中的一段。 */
static uint32_t
field_get(uint32_t word, uint32_t shift, uint32_t width)
{
   return (word >> shift) & ((width >= 32u) ? 0xFFFFFFFFu : ((1u << width) - 1u));
}

static const RKG_VID_REG_ENTRY *
table_find(const RKG_VID_SUB_PRIV *table, uint32_t reg)
{
   for (uint32_t i = 0; i < table->Count; i++) {
      if (table->Entry[i].Reg == reg)
         return &table->Entry[i];
   }
   return NULL;
}

/*
 * 统计段：取值照 MPP 的 vdpu34x_setup_statistic，按字段拆开核对，三种格式
 * 写的是同一份。reg270 合成 0xFF | 3<<16 | 1<<20 | 1<<24 | 3<<28 = 0x311300FF。
 */
static void
test_stat_words(void)
{
   static RKG_VID_SUB_PRIV table;
   VCODEC_WTAB_ERROR w;
   const RKG_VID_REG_ENTRY *e;
   uint32_t v = vdpu381_stat_qos_ctrl();

   CHECK(field_get(v, VDPU381_REG270_BUS2MC_BUFFER_QOS_LEVEL_SHIFT,
                   VDPU381_REG270_BUS2MC_BUFFER_QOS_LEVEL_WIDTH) == 255u,
         "reg270 bus2mc_buffer_qos_level");
   CHECK(field_get(v, VDPU381_REG270_AXI_RD_HURRY_LEVEL_SHIFT,
                   VDPU381_REG270_AXI_RD_HURRY_LEVEL_WIDTH) == 3u,
         "reg270 axi_rd_hurry_level");
   CHECK(field_get(v, VDPU381_REG270_AXI_WR_QOS_SHIFT,
                   VDPU381_REG270_AXI_WR_QOS_WIDTH) == 1u, "reg270 axi_wr_qos");
   CHECK(field_get(v, VDPU381_REG270_AXI_WR_HURRY_LEVEL_SHIFT,
                   VDPU381_REG270_AXI_WR_HURRY_LEVEL_WIDTH) == 1u,
         "reg270 axi_wr_hurry_level");
   CHECK(field_get(v, VDPU381_REG270_AXI_RD_QOS_SHIFT,
                   VDPU381_REG270_AXI_RD_QOS_WIDTH) == 3u, "reg270 axi_rd_qos");
   CHECK(v == 0x311300FFu, "reg270 0x%08X", v);

   CHECK(vdpu381_stat_perf_ctrl0() == 0x0000000Bu, "reg256 0x%X",
         vdpu381_stat_perf_ctrl0());
   CHECK(vdpu381_stat_perf_ctrl1() == 0x00000001u, "reg257 0x%X",
         vdpu381_stat_perf_ctrl1());

   /* 整段 17 条：内核自管的 0x41C 与 0x424～0x430 不出现。 */
   vcodec_wtab_init(&table, VCODEC_WTAB_FMT_H264);
   memset(&w, 0, sizeof(w));
   CHECK(vdpu381_write_stat(&table, &w) == VCODEC_WTAB_OK, "write stat");
   CHECK(table.Count == 17u, "stat entries %u", table.Count);
   e = table_find(&table, VDPU381_REG_STAT_QOS_CTRL);
   CHECK(e != NULL && e->Value == 0x311300FFu, "stat reg270 entry");
   CHECK(table_find(&table, 0x41Cu) == NULL, "stat writes 0x41C");
   for (uint32_t reg = 0x424u; reg <= 0x430u; reg += 4u)
      CHECK(table_find(&table, reg) == NULL, "stat writes 0x%X", reg);
   /* 只有统计段的 17 条过得了逐条判定，但不是整表：共享头第 8 步按 FORMAT 拒绝，
    * 字段 entry.full_table，报按偏移升序第一个缺的 0x020。每帧的产品路径把
    * 公共、参数、地址与统计各段写进同一张表之后才核对。 */
   CHECK(vcodec_wtab_finish(&table, 0u, 0u, &w) == VCODEC_WTAB_REJ_FORMAT &&
         w.Field != NULL && strcmp(w.Field, "entry.full_table") == 0 &&
         w.Reg == 0x020u && w.Entry == VCODEC_WTAB_NO_ENTRY &&
         w.Value == 0xFFFFFFFFu,
         "stat-only table: code %u, field %s, reg 0x%X", w.Code,
         w.Field ? w.Field : "?", w.Reg);

   /* 其余必需偏移各补一条 0（单元 1 可写表的 7 段去掉 0x318、0x31C，与共享头
    * 的 RkgVidValidVdpu381Writable 相同）凑成整表，统计段的取值不变，核对通过。 */
   {
      static const struct {
         uint32_t first, last;
      } writable[] = {
         { 0x020u, 0x024u }, { 0x030u, 0x080u }, { 0x100u, 0x1C0u },
         { 0x200u, 0x330u }, { 0x400u, 0x418u }, { 0x420u, 0x420u },
         { 0x434u, 0x454u },
      };

      for (unsigned s = 0; s < sizeof(writable) / sizeof(writable[0]); s++) {
         for (uint32_t reg = writable[s].first; reg <= writable[s].last;
              reg += 4u) {
            if (reg == 0x318u || reg == 0x31Cu || table_find(&table, reg) != NULL)
               continue;
            CHECK(vcodec_wtab_add(&table, (uint16_t)reg, 0u, NULL) ==
                  VCODEC_WTAB_OK, "fill 0x%X", reg);
         }
      }
   }
   CHECK(table.Count == 164u, "full table entries %u", table.Count);
   CHECK(vcodec_wtab_finish(&table, 0u, 0u, &w) == VCODEC_WTAB_OK,
         "stat table in a full table: %s", w.Field ? w.Field : "?");
   e = table_find(&table, VDPU381_REG_STAT_QOS_CTRL);
   CHECK(e != NULL && e->Value == 0x311300FFu, "stat reg270 entry after fill");
}

/* 超时分档的四档边界：比较用"小于"，恰等于上界的落到下一档。 */
static void
test_timeout_tiers(void)
{
   static const struct {
      uint32_t w, h, expect;
   } cases[] = {
      { 1920u, 1088u - 1u, VDPU381_TIMEOUT_1080P },   /* 1920×1088 − 1920 */
      { 1u, 1920u * 1088u - 1u, VDPU381_TIMEOUT_1080P },
      { 1u, 1920u * 1088u, VDPU381_TIMEOUT_4K },
      { 1920u, 1088u, VDPU381_TIMEOUT_4K },
      { 1u, 4096u * 2304u - 1u, VDPU381_TIMEOUT_4K },
      { 4096u, 2304u, VDPU381_TIMEOUT_8K },
      { 1u, 7680u * 4320u - 1u, VDPU381_TIMEOUT_8K },
      { 7680u, 4320u, VDPU381_TIMEOUT_MAX },
      { 0xFFFFFFFFu, 0xFFFFFFFFu, VDPU381_TIMEOUT_MAX },  /* 乘积超出 32 位 */
      { 0u, 0u, VDPU381_TIMEOUT_1080P },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      uint32_t got = vdpu381_timeout_threshold(0u, cases[i].w, cases[i].h);
      CHECK(got == cases[i].expect, "timeout %ux%u: 0x%X, expected 0x%X",
            cases[i].w, cases[i].h, got, cases[i].expect);
   }

   /* 非 0 的覆盖值原样返回（故障用例写 1）。 */
   CHECK(vdpu381_timeout_threshold(1u, 1920u, 1088u) == 1u, "override 1");
   CHECK(vdpu381_timeout_threshold(0x12345u, 0u, 0u) == 0x12345u,
         "override 0x12345");
   CHECK(VDPU381_TIMEOUT_1080P == 0xEFFFFFu && VDPU381_TIMEOUT_4K == 0x2CFFFFFu &&
         VDPU381_TIMEOUT_8K == 0x4FFFFFFu, "timeout tier values");
}

/*
 * 公共段：22 条（reg021 由调用方选择写不写），reg018～020 经字段宽度截取，
 * reg026 为 RK3588 的块门控 0x800FFFEF。取值用 H.264 的 176×144 用例
 * （行距 192、对齐高度 144）。
 */
static void
test_common_segment(void)
{
   static RKG_VID_SUB_PRIV table;
   VDPU381_COMMON c;
   VCODEC_WTAB_ERROR w;
   const RKG_VID_REG_ENTRY *e;

   memset(&c, 0, sizeof(c));
   c.DecMode = VCODEC_WTAB_FMT_H264;
   c.Reg012 = 0x182u;
   c.Reg013 = 0x01048201u;
   c.StreamSize = 16u;
   c.SliceNum = 0x3FFFu;
   c.StrideUnits = 12u;
   c.YSizeUnits = 1728u;
   c.WriteErrorCtrl = 1u;
   c.ErrorCtrl = 6u;
   c.Timeout = vdpu381_timeout_threshold(0u, 176u, 144u);

   vcodec_wtab_init(&table, VCODEC_WTAB_FMT_H264);
   memset(&w, 0, sizeof(w));
   CHECK(vdpu381_write_common(&table, &c, &w) == VCODEC_WTAB_OK, "common");
   CHECK(table.Count == 23u, "common entries %u", table.Count);
   e = table_find(&table, VDPU381_REG_Y_HOR_STRIDE);
   CHECK(e != NULL && e->Value == 12u, "reg018");
   e = table_find(&table, VDPU381_REG_Y_STRIDE);
   CHECK(e != NULL && e->Value == 1728u, "reg020");
   e = table_find(&table, VDPU381_REG_BLOCK_GATING);
   CHECK(e != NULL && e->Value == 0x800FFFEFu, "reg026");
   e = table_find(&table, VDPU381_REG_TIMEOUT);
   CHECK(e != NULL && e->Value == 0xEFFFFFu, "reg032");
   CHECK(table_find(&table, 0x028u) == NULL && table_find(&table, 0x02Cu) == NULL,
         "common writes kernel-owned 0x028/0x02C");

   /* 不写 reg021（HEVC 由参考层写）；超出字段的行距与平面大小只取低位。 */
   c.DecMode = VCODEC_WTAB_FMT_HEVC;
   c.WriteErrorCtrl = 0u;
   c.StrideUnits = 0x12345u;
   c.YSizeUnits = 0x1ABCDEF0u;
   vcodec_wtab_init(&table, VCODEC_WTAB_FMT_HEVC);
   CHECK(vdpu381_write_common(&table, &c, &w) == VCODEC_WTAB_OK, "common hevc");
   CHECK(table.Count == 22u, "common hevc entries %u", table.Count);
   CHECK(table_find(&table, VDPU381_REG_ERROR_CTRL) == NULL, "reg021 written");
   e = table_find(&table, VDPU381_REG_UV_HOR_STRIDE);
   CHECK(e != NULL && e->Value == 0x2345u, "reg019 truncated 0x%X",
         e != NULL ? e->Value : 0u);
   e = table_find(&table, VDPU381_REG_Y_STRIDE);
   CHECK(e != NULL && e->Value == 0x0ABCDEF0u, "reg020 truncated 0x%X",
         e != NULL ? e->Value : 0u);
   e = table_find(&table, VDPU381_REG_DEC_MODE);
   CHECK(e != NULL && e->Value == 0u, "reg009 hevc");
}

/* 行缓冲十类：176×144 的布局与 H.264 写表用例（h264/reference.md 第 8 节）
 * 的地址逐条相同，都带地址标志。 */
static void
test_rcb_addresses(void)
{
   static const struct {
      uint32_t reg, iova;
   } expect[] = {
      { 0x214u, 0x10601080u }, { 0x218u, 0x10601500u },
      { 0x21Cu, 0x10602940u }, { 0x220u, 0x106015C0u },
      { 0x224u, 0x10601800u }, { 0x228u, 0x10602A00u },
      { 0x22Cu, 0x10600000u }, { 0x230u, 0x10601C80u },
      { 0x234u, 0x10602100u }, { 0x238u, 0x10602C40u },
   };
   static RKG_VID_SUB_PRIV table;
   VCODEC_LAYOUT_RCB_ENTRY rcb[VCODEC_RCB_COUNT];
   VCODEC_WTAB_ERROR w;

   (void)vcodec_layout_rcb(176u, 144u, rcb);
   vcodec_wtab_init(&table, VCODEC_WTAB_FMT_H264);
   memset(&w, 0, sizeof(w));
   CHECK(vdpu381_write_rcb(&table, 0x10600000u, rcb, &w) == VCODEC_WTAB_OK,
         "rcb");
   CHECK(table.Count == VCODEC_RCB_COUNT, "rcb entries %u", table.Count);
   for (unsigned i = 0; i < sizeof(expect) / sizeof(expect[0]); i++) {
      const RKG_VID_REG_ENTRY *e = table_find(&table, expect[i].reg);
      CHECK(e != NULL && e->Value == expect[i].iova &&
            (e->Flags & RKG_VID_REG_F_IOVA) != 0u,
            "rcb 0x%X: 0x%X", expect[i].reg, e != NULL ? e->Value : 0u);
   }
}

/*
 * 写表出错时的出参：重复写同一偏移由核对层报 DUP，出参的 Reg 是该偏移；
 * 表满时追加失败，Reg 是追加的那一条。三种格式的转换都带上 Reg 与 SubCode，
 * Value 仍是该条目写的值。
 */
static void
test_wtab_error(void)
{
   static RKG_VID_SUB_PRIV table;
   VCODEC_WTAB_ERROR w;
   VCODEC_H264_ERROR h;
   VCODEC_HEVC_ERROR v;
   VCODEC_VP9_ERROR p;

   vcodec_wtab_init(&table, VCODEC_WTAB_FMT_H264);
   memset(&w, 0, sizeof(w));
   CHECK(vdpu381_add_value(&table, VDPU381_REG_TIMEOUT, 0xEFFFFFu, &w) ==
         VCODEC_WTAB_OK, "dup first");
   CHECK(vdpu381_add_value(&table, VDPU381_REG_TIMEOUT, 0x2CFFFFFu, &w) ==
         VCODEC_WTAB_OK, "dup second");
   CHECK(vcodec_wtab_finish(&table, 0u, 0u, &w) == VCODEC_WTAB_REJ_DUP,
         "dup not rejected (%u)", w.Code);
   CHECK(w.Reg == VDPU381_REG_TIMEOUT, "dup reg 0x%X", w.Reg);

   memset(&h, 0, sizeof(h));
   CHECK(vcodec_h264_reject_wtab(&h, &w) == VCODEC_H264_REJ_WTAB, "h264 code");
   CHECK(h.Code == VCODEC_H264_REJ_WTAB && h.Reg == VDPU381_REG_TIMEOUT &&
         h.SubCode == VCODEC_WTAB_REJ_DUP && h.Value == 0x2CFFFFFu &&
         h.Field != NULL && strcmp(h.Field, "entry.reg") == 0,
         "h264 dup: reg 0x%X subcode %u value 0x%X", h.Reg, h.SubCode, h.Value);

   memset(&v, 0, sizeof(v));
   CHECK(vcodec_hevc_reject_wtab(&v, &w) == VCODEC_HEVC_REJ_WTAB, "hevc code");
   CHECK(v.Code == VCODEC_HEVC_REJ_WTAB && v.Reg == VDPU381_REG_TIMEOUT &&
         v.SubCode == VCODEC_WTAB_REJ_DUP && v.Value == 0x2CFFFFFu,
         "hevc dup: reg 0x%X subcode %u", v.Reg, v.SubCode);

   memset(&p, 0, sizeof(p));
   CHECK(vcodec_vp9_reject_wtab(&p, &w) == VCODEC_VP9_REJ_WTAB, "vp9 code");
   CHECK(p.Code == VCODEC_VP9_REJ_WTAB && p.Reg == VDPU381_REG_TIMEOUT &&
         p.SubCode == VCODEC_WTAB_REJ_DUP && p.Value == 0x2CFFFFFu,
         "vp9 dup: reg 0x%X subcode %u", p.Reg, p.SubCode);

   /* 出参可省。 */
   CHECK(vcodec_h264_reject_wtab(NULL, &w) == VCODEC_H264_REJ_WTAB, "h264 null");

   /* 表满：384 条之后再追加，Reg 是这一条的偏移，原因码 COUNT。 */
   vcodec_wtab_init(&table, VCODEC_WTAB_FMT_VP9);
   for (uint32_t i = 0; i < RKG_VID_SUB_MAX_ENTRIES; i++)
      (void)vdpu381_add_value(&table, 4u * i, 0u, NULL);
   memset(&w, 0, sizeof(w));
   CHECK(vdpu381_add_addr(&table, VDPU381_REG_DECOUT_BASE, 0x10700000u, &w) ==
         VCODEC_WTAB_REJ_COUNT, "full table not rejected");
   CHECK(w.Code == VCODEC_WTAB_REJ_COUNT && w.Reg == VDPU381_REG_DECOUT_BASE &&
         w.Value == RKG_VID_SUB_MAX_ENTRIES && w.Field != NULL &&
         strcmp(w.Field, "header.count") == 0,
         "full table: reg 0x%X value %u", w.Reg, w.Value);
}

int
main(void)
{
   test_segments();
   test_field_ranges();
   test_common_words();
   test_ref_info();
   test_poc_high();
   test_stat_words();
   test_timeout_tiers();
   test_common_segment();
   test_rcb_addresses();
   test_wtab_error();

   if (failures) {
      printf("vcodec_regs: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_regs: all passed\n");
   return 0;
}
