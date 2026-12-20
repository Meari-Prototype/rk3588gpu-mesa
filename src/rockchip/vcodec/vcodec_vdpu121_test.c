/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VDPU121 与 rkjpegd 寄存器位域头、VDPU121 公共段（原生布局与寄存器映像）
 * 的主机单测。
 *
 * 位域一组的期望值由拆单脚本从 MPP 寄存器结构算出，与主线 hantro 交叉核对
 * 过；表的行数等于头里字段的个数，漏抄一个字段时编不过或行数断言失败。
 * 同一格式里同一寄存器的字段互不重叠，起始位加位宽不超过 32。
 *
 * 后续各组（rkjpegd、布局、映像、映像发出）追加在本文件，各自写明输入与期望的来历。
 * 文档：VID-REG-LEGCY
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vdpu121_regs.h"
#include "rkjpegd_regs.h"
#include "vcodec_vdpu121.h"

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

/* 字段用到的格式，一位一种；MPEG-4 Part 2 与 H.263 短头同用 F_M4。 */
#define F_M2 0x1u
#define F_M4 0x2u
#define F_VP8 0x4u
#define F_MP (F_M2 | F_M4)
#define F_ALL (F_M2 | F_M4 | F_VP8)

/* 头里的宏（shift、width）与拆单脚本算出的期望（reg、exp_shift、exp_width、fmts）。 */
struct v121_field {
   const char *name;
   uint32_t shift;
   uint32_t width;
   uint32_t reg;
   uint32_t exp_shift;
   uint32_t exp_width;
   uint32_t fmts;
};

#define FIELD(m, r, s, w, f) { #m, m##_SHIFT, m##_WIDTH, (r), (s), (w), (f) }

static const struct v121_field v121_fields[] = {
   FIELD(VDPU121_R50_OUT_TILED_E, 50u, 0u, 1u, F_ALL),
   FIELD(VDPU121_R50_LATENCY, 50u, 1u, 6u, F_ALL),
   FIELD(VDPU121_R50_FIXED_QUANT, 50u, 7u, 1u, F_ALL),
   FIELD(VDPU121_R50_FILTERING_DIS, 50u, 8u, 1u, F_ALL),
   FIELD(VDPU121_R50_SKIP_MODE, 50u, 9u, 1u, F_ALL),
   FIELD(VDPU121_R50_SCMD_DIS, 50u, 10u, 1u, F_ALL),
   FIELD(VDPU121_R50_ADV_PRE_DIS, 50u, 11u, 1u, F_ALL),
   FIELD(VDPU121_R50_REFBU2_THR, 50u, 13u, 12u, F_ALL),
   FIELD(VDPU121_R50_REFBU2_PICID, 50u, 25u, 5u, F_ALL),
   FIELD(VDPU121_R51_STREAM_LEN, 51u, 0u, 24u, F_ALL),
   FIELD(VDPU121_R51_INIT_QP, 51u, 25u, 6u, F_ALL),
   FIELD(VDPU121_R52_STARTMB_Y, 52u, 0u, 8u, F_ALL),
   FIELD(VDPU121_R52_STARTMB_X, 52u, 8u, 9u, F_ALL),
   FIELD(VDPU121_R52_APF_THRESHOLD, 52u, 17u, 14u, F_ALL),
   FIELD(VDPU121_R53_DEC_MODE, 53u, 0u, 4u, F_ALL),
   FIELD(VDPU121_R54_IN_ENDIAN, 54u, 0u, 1u, F_ALL),
   FIELD(VDPU121_R54_OUT_ENDIAN, 54u, 1u, 1u, F_ALL),
   FIELD(VDPU121_R54_IN_SWAP32_E, 54u, 2u, 1u, F_ALL),
   FIELD(VDPU121_R54_OUT_SWAP32_E, 54u, 3u, 1u, F_ALL),
   FIELD(VDPU121_R54_STR_SWAP32_E, 54u, 4u, 1u, F_ALL),
   FIELD(VDPU121_R54_STR_ENDIAN_E, 54u, 5u, 1u, F_ALL),
   FIELD(VDPU121_R55_IRQ, 55u, 0u, 1u, F_ALL),
   FIELD(VDPU121_R55_IRQ_DIS, 55u, 1u, 1u, F_ALL),
   FIELD(VDPU121_R55_RDY_INT, 55u, 4u, 1u, F_ALL),
   FIELD(VDPU121_R55_BUS_INT, 55u, 5u, 1u, F_ALL),
   FIELD(VDPU121_R55_BUFFER_INT, 55u, 6u, 1u, F_ALL),
   FIELD(VDPU121_R55_ASO_INT, 55u, 8u, 1u, F_ALL),
   FIELD(VDPU121_R55_SLICE_INT, 55u, 9u, 1u, F_ALL),
   FIELD(VDPU121_R55_PIC_INF, 55u, 10u, 1u, F_ALL),
   FIELD(VDPU121_R55_ERROR_INT, 55u, 12u, 1u, F_ALL),
   FIELD(VDPU121_R55_TIMEOUT, 55u, 13u, 1u, F_ALL),
   FIELD(VDPU121_R56_AXI_RD_ID, 56u, 0u, 8u, F_ALL),
   FIELD(VDPU121_R56_AXI_WR_ID, 56u, 8u, 8u, F_ALL),
   FIELD(VDPU121_R56_MAX_BURST, 56u, 16u, 5u, F_ALL),
   FIELD(VDPU121_R56_DATA_DISC_E, 56u, 22u, 1u, F_ALL),
   FIELD(VDPU121_R57_DEC_E, 57u, 0u, 1u, F_ALL),
   FIELD(VDPU121_R57_OUT_DIS, 57u, 2u, 1u, F_ALL),
   FIELD(VDPU121_R57_CLK_GATE_E, 57u, 4u, 1u, F_ALL),
   FIELD(VDPU121_R57_TIMEOUT_E, 57u, 5u, 1u, F_ALL),
   FIELD(VDPU121_R57_WRITE_MVS_E, 57u, 10u, 1u, F_ALL),
   FIELD(VDPU121_R57_FWD_INTERLACE_E, 57u, 12u, 1u, F_ALL),
   FIELD(VDPU121_R57_PIC_TOPFIELD_E, 57u, 13u, 1u, F_ALL),
   FIELD(VDPU121_R57_PIC_INTER_E, 57u, 14u, 1u, F_ALL),
   FIELD(VDPU121_R57_PIC_B_E, 57u, 15u, 1u, F_ALL),
   FIELD(VDPU121_R57_PIC_FIELDMODE_E, 57u, 16u, 1u, F_ALL),
   FIELD(VDPU121_R57_PIC_INTERLACE_E, 57u, 17u, 1u, F_ALL),
   FIELD(VDPU121_R57_RLC_MODE_E, 57u, 20u, 1u, F_ALL),
   FIELD(VDPU121_R57_AHB_HLOCK_E, 57u, 31u, 1u, F_ALL),
   FIELD(VDPU121_R58_SOFT_RESET, 58u, 0u, 1u, F_ALL),
   FIELD(VDPU121_R120_PIC_MB_HEIGHT_P, 120u, 11u, 8u, F_ALL),
   FIELD(VDPU121_R120_PIC_MB_WIDTH, 120u, 23u, 9u, F_ALL),
   FIELD(VDPU121_R120_M2_TOPFIELDFIRST_E, 120u, 5u, 1u, F_M2),
   FIELD(VDPU121_R120_M2_ALT_SCAN_E, 120u, 6u, 1u, F_M2),
   FIELD(VDPU121_R122_M2_FRAME_PRED_DCT, 122u, 0u, 1u, F_M2),
   FIELD(VDPU121_R122_M2_INTRA_VLC_TAB, 122u, 1u, 1u, F_M2),
   FIELD(VDPU121_R122_M2_INTRA_DC_PREC, 122u, 2u, 2u, F_M2),
   FIELD(VDPU121_R122_M2_CON_MV_E, 122u, 4u, 1u, F_M2),
   FIELD(VDPU121_R122_M2_QSCALE_TYPE, 122u, 24u, 1u, F_M2),
   FIELD(VDPU121_R122_M2_STRM_START_BIT, 122u, 26u, 6u, F_M2),
   FIELD(VDPU121_R136_M2_MV_ACCURACY_BWD, 136u, 1u, 1u, F_M2),
   FIELD(VDPU121_R136_M2_MV_ACCURACY_FWD, 136u, 2u, 1u, F_M2),
   FIELD(VDPU121_R136_M2_FCODE_BWD_VER, 136u, 3u, 4u, F_M2),
   FIELD(VDPU121_R136_M2_FCODE_BWD_HOR, 136u, 7u, 4u, F_M2),
   FIELD(VDPU121_R136_M2_FCODE_FWD_VER, 136u, 11u, 4u, F_M2),
   FIELD(VDPU121_R136_M2_FCODE_FWD_HOR, 136u, 15u, 4u, F_M2),
   FIELD(VDPU121_R136_M2_ALT_SCAN_FLAG_E, 136u, 19u, 1u, F_M2),
   FIELD(VDPU121_R59_M4_PFLT_TAP2, 59u, 2u, 10u, F_M4),
   FIELD(VDPU121_R59_M4_PFLT_TAP1, 59u, 12u, 10u, F_M4),
   FIELD(VDPU121_R59_M4_PFLT_TAP0, 59u, 22u, 10u, F_M4),
   FIELD(VDPU121_R120_M4_TOPFIELDFIRST_E, 120u, 5u, 1u, F_M4),
   FIELD(VDPU121_R120_M4_MB_HEIGHT_OFF, 120u, 7u, 4u, F_M4),
   FIELD(VDPU121_R120_M4_MB_WIDTH_OFF, 120u, 19u, 4u, F_M4),
   FIELD(VDPU121_R122_M4_VOP_TIME_INCR, 122u, 0u, 16u, F_M4),
   FIELD(VDPU121_R122_M4_INTRADC_VLC_THR, 122u, 16u, 3u, F_M4),
   FIELD(VDPU121_R122_M4_CH_QP_OFFSET, 122u, 19u, 5u, F_M4),
   FIELD(VDPU121_R122_M4_QUANT_TYPE_1_EN, 122u, 24u, 1u, F_M4),
   FIELD(VDPU121_R122_M4_SYNC_MARKERS_EN, 122u, 25u, 1u, F_M4),
   FIELD(VDPU121_R122_M4_STREAM_START_BIT, 122u, 26u, 6u, F_M4),
   FIELD(VDPU121_R136_M4_PREV_PIC_TYPE, 136u, 0u, 1u, F_M4),
   FIELD(VDPU121_R136_M4_ROUNDING, 136u, 1u, 1u, F_M4),
   FIELD(VDPU121_R136_M4_QUARTER_SAMPLE, 136u, 2u, 1u, F_M4),
   FIELD(VDPU121_R136_M4_FCODE_BWD_VER, 136u, 3u, 4u, F_M4),
   FIELD(VDPU121_R136_M4_FCODE_BWD_HOR, 136u, 7u, 4u, F_M4),
   FIELD(VDPU121_R136_M4_FCODE_FWD_VER, 136u, 11u, 4u, F_M4),
   FIELD(VDPU121_R136_M4_FCODE_FWD_HOR, 136u, 15u, 4u, F_M4),
   FIELD(VDPU121_R136_M4_ALT_SCAN_FLAG_E, 136u, 19u, 1u, F_M4),
   FIELD(VDPU121_R137_M4_TRB_PER_TRD_D0, 137u, 0u, 27u, F_M4),
   FIELD(VDPU121_R138_M4_TRB_PER_TRD_DM1, 138u, 0u, 27u, F_M4),
   FIELD(VDPU121_R139_M4_TRB_PER_TRD_D1, 139u, 0u, 27u, F_M4),
   FIELD(VDPU121_R153_M4_PFLT_TAP3, 153u, 22u, 10u, F_M4),
   FIELD(VDPU121_R59_VP8_TAP_0_2, 59u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R59_VP8_TAP_0_1, 59u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R59_VP8_TAP_0_0, 59u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R120_VP8_MB_H_EXT, 120u, 0u, 3u, F_VP8),
   FIELD(VDPU121_R120_VP8_MB_W_EXT, 120u, 3u, 3u, F_VP8),
   FIELD(VDPU121_R121_VP8_BILIN_MC_E, 121u, 12u, 1u, F_VP8),
   FIELD(VDPU121_R121_VP8_REMAIN_MV, 121u, 13u, 1u, F_VP8),
   FIELD(VDPU121_R121_VP8_DCT2_START_BIT, 121u, 20u, 6u, F_VP8),
   FIELD(VDPU121_R121_VP8_DCT1_START_BIT, 121u, 26u, 6u, F_VP8),
   FIELD(VDPU121_R122_VP8_BOOL_RANGE, 122u, 0u, 8u, F_VP8),
   FIELD(VDPU121_R122_VP8_BOOL_VALUE, 122u, 8u, 8u, F_VP8),
   FIELD(VDPU121_R122_VP8_STRM1_START_BIT, 122u, 18u, 6u, F_VP8),
   FIELD(VDPU121_R122_VP8_STRM_START_BIT, 122u, 26u, 6u, F_VP8),
   FIELD(VDPU121_R124_VP8_STREAM1_LEN, 124u, 0u, 24u, F_VP8),
   FIELD(VDPU121_R124_VP8_COEFFS_PART_AM, 124u, 24u, 4u, F_VP8),
   FIELD(VDPU121_R125_VP8_TAP_5_3, 125u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R125_VP8_TAP_5_2, 125u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R125_VP8_TAP_5_1, 125u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R126_VP8_TAP_6_2, 126u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R126_VP8_TAP_6_1, 126u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R126_VP8_TAP_6_0, 126u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R127_VP8_TAP_7_1, 127u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R127_VP8_TAP_7_0, 127u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R127_VP8_TAP_6_3, 127u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R128_VP8_TAP_6_4, 128u, 0u, 2u, F_VP8),
   FIELD(VDPU121_R128_VP8_TAP_6_M1, 128u, 2u, 2u, F_VP8),
   FIELD(VDPU121_R128_VP8_TAP_4_4, 128u, 4u, 2u, F_VP8),
   FIELD(VDPU121_R128_VP8_TAP_4_M1, 128u, 6u, 2u, F_VP8),
   FIELD(VDPU121_R128_VP8_TAP_2_4, 128u, 8u, 2u, F_VP8),
   FIELD(VDPU121_R128_VP8_TAP_2_M1, 128u, 10u, 2u, F_VP8),
   FIELD(VDPU121_R128_VP8_TAP_7_3, 128u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R128_VP8_TAP_7_2, 128u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R129_VP8_FILT_LEVEL_3, 129u, 0u, 6u, F_VP8),
   FIELD(VDPU121_R129_VP8_FILT_LEVEL_2, 129u, 6u, 6u, F_VP8),
   FIELD(VDPU121_R129_VP8_FILT_LEVEL_1, 129u, 12u, 6u, F_VP8),
   FIELD(VDPU121_R129_VP8_FILT_LEVEL_0, 129u, 18u, 6u, F_VP8),
   FIELD(VDPU121_R130_VP8_QUANT_1, 130u, 0u, 11u, F_VP8),
   FIELD(VDPU121_R130_VP8_QUANT_0, 130u, 11u, 11u, F_VP8),
   FIELD(VDPU121_R130_VP8_QUANT_DELTA_1, 130u, 22u, 5u, F_VP8),
   FIELD(VDPU121_R130_VP8_QUANT_DELTA_0, 130u, 27u, 5u, F_VP8),
   FIELD(VDPU121_R132_VP8_FILT_MB_ADJ_3, 132u, 0u, 7u, F_VP8),
   FIELD(VDPU121_R132_VP8_FILT_MB_ADJ_2, 132u, 7u, 7u, F_VP8),
   FIELD(VDPU121_R132_VP8_FILT_MB_ADJ_1, 132u, 14u, 7u, F_VP8),
   FIELD(VDPU121_R132_VP8_FILT_MB_ADJ_0, 132u, 21u, 7u, F_VP8),
   FIELD(VDPU121_R132_VP8_FILT_SHARPNESS, 132u, 28u, 3u, F_VP8),
   FIELD(VDPU121_R132_VP8_FILT_TYPE, 132u, 31u, 1u, F_VP8),
   FIELD(VDPU121_R133_VP8_FILT_REF_ADJ_3, 133u, 0u, 7u, F_VP8),
   FIELD(VDPU121_R133_VP8_FILT_REF_ADJ_2, 133u, 7u, 7u, F_VP8),
   FIELD(VDPU121_R133_VP8_FILT_REF_ADJ_1, 133u, 14u, 7u, F_VP8),
   FIELD(VDPU121_R133_VP8_FILT_REF_ADJ_0, 133u, 21u, 7u, F_VP8),
   FIELD(VDPU121_R136_VP8_GOLDEN_SIGN_BIAS, 136u, 0u, 1u, F_VP8),
   FIELD(VDPU121_R137_VP8_ALTREF_SIGN_BIAS, 137u, 0u, 1u, F_VP8),
   FIELD(VDPU121_R149_VP8_SEGMENT_E, 149u, 0u, 1u, F_VP8),
   FIELD(VDPU121_R149_VP8_SEGMENT_UPD_E, 149u, 1u, 1u, F_VP8),
   FIELD(VDPU121_R150_VP8_DCT7_START_BIT, 150u, 0u, 6u, F_VP8),
   FIELD(VDPU121_R150_VP8_DCT6_START_BIT, 150u, 6u, 6u, F_VP8),
   FIELD(VDPU121_R150_VP8_DCT5_START_BIT, 150u, 12u, 6u, F_VP8),
   FIELD(VDPU121_R150_VP8_DCT4_START_BIT, 150u, 18u, 6u, F_VP8),
   FIELD(VDPU121_R150_VP8_DCT3_START_BIT, 150u, 24u, 6u, F_VP8),
   FIELD(VDPU121_R151_VP8_QUANT_3, 151u, 0u, 11u, F_VP8),
   FIELD(VDPU121_R151_VP8_QUANT_2, 151u, 11u, 11u, F_VP8),
   FIELD(VDPU121_R151_VP8_QUANT_DELTA_3, 151u, 22u, 5u, F_VP8),
   FIELD(VDPU121_R151_VP8_QUANT_DELTA_2, 151u, 27u, 5u, F_VP8),
   FIELD(VDPU121_R152_VP8_QUANT_DELTA_4, 152u, 27u, 5u, F_VP8),
   FIELD(VDPU121_R153_VP8_TAP_1_1, 153u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R153_VP8_TAP_1_0, 153u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R153_VP8_TAP_0_3, 153u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R154_VP8_TAP_2_0, 154u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R154_VP8_TAP_1_3, 154u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R154_VP8_TAP_1_2, 154u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R155_VP8_TAP_2_3, 155u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R155_VP8_TAP_2_2, 155u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R155_VP8_TAP_2_1, 155u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R156_VP8_TAP_3_2, 156u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R156_VP8_TAP_3_1, 156u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R156_VP8_TAP_3_0, 156u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R157_VP8_TAP_4_1, 157u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R157_VP8_TAP_4_0, 157u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R157_VP8_TAP_3_3, 157u, 22u, 10u, F_VP8),
   FIELD(VDPU121_R158_VP8_TAP_5_0, 158u, 2u, 10u, F_VP8),
   FIELD(VDPU121_R158_VP8_TAP_4_3, 158u, 12u, 10u, F_VP8),
   FIELD(VDPU121_R158_VP8_TAP_4_2, 158u, 22u, 10u, F_VP8),
};

/* 上表应有的行数：等于头里字段的个数。 */
#define V121_FIELD_COUNT 172u

struct v121_addr {
   const char *name;
   uint32_t off;
   uint32_t exp_off;
};

#define ADDR(m, o) { #m, (m), (o) }

static const struct v121_addr v121_addrs[] = {
   ADDR(VDPU121_REG_QTABLE_BASE, 0x0F4u),
   ADDR(VDPU121_REG_DIRECT_MV_BASE, 0x0F8u),
   ADDR(VDPU121_REG_DST_BASE, 0x0FCu),
   ADDR(VDPU121_REG_STREAM_BASE, 0x100u),
   ADDR(VDPU121_REG_REF0_BASE, 0x20Cu),
   ADDR(VDPU121_REG_REF2_BASE, 0x218u),
   ADDR(VDPU121_REG_REF3_BASE, 0x21Cu),
   ADDR(VDPU121_REG_REF1_BASE, 0x250u),
   ADDR(VDPU121_REG_VP8_GOLDEN_BASE, 0x220u),
   ADDR(VDPU121_REG_VP8_ALTREF_BASE, 0x224u),
   ADDR(VDPU121_REG_VP8_DCT1_BASE, 0x230u),
   ADDR(VDPU121_REG_VP8_DCT2_BASE, 0x234u),
   ADDR(VDPU121_REG_VP8_DCT3_BASE, 0x238u),
   ADDR(VDPU121_REG_VP8_DCT4_BASE, 0x23Cu),
   ADDR(VDPU121_REG_VP8_DCT5_BASE, 0x240u),
   ADDR(VDPU121_REG_VP8_CTRL_PART_BASE, 0x244u),
   ADDR(VDPU121_REG_VP8_DCT6_BASE, 0x248u),
   ADDR(VDPU121_REG_VP8_DCT7_BASE, 0x24Cu),
   ADDR(VDPU121_REG_VP8_SEGMAP_BASE, 0x254u),
};

#define V121_ADDR_COUNT 19u

/* 一个字段占的位。只对已经核过 width > 0 且 shift + width <= 32 的行调用。 */
static uint32_t field_mask(uint32_t shift, uint32_t width)
{
   if (width >= 32u)
      return 0xFFFFFFFFu;
   return ((1u << width) - 1u) << shift;
}

/* 逐个核对移位、位宽与可写范围，再核对同格式同寄存器的字段互不重叠。 */
static void case_v121_fields(void)
{
   uint32_t n = (uint32_t)(sizeof(v121_fields) / sizeof(v121_fields[0]));
   const struct v121_field *f;
   const struct v121_field *b;
   uint32_t i;
   uint32_t j;

   CHECK(n == V121_FIELD_COUNT, "v121 field table has %u rows, expected %u",
         n, V121_FIELD_COUNT);

   for (i = 0; i < n; i++) {
      f = &v121_fields[i];
      CHECK(f->shift == f->exp_shift, "%s: shift %u, expected %u",
            f->name, f->shift, f->exp_shift);
      CHECK(f->width == f->exp_width, "%s: width %u, expected %u",
            f->name, f->width, f->exp_width);
      CHECK(f->reg >= VDPU121_REG_FIRST && f->reg <= VDPU121_REG_LAST,
            "%s: register %u outside %u..%u", f->name, f->reg,
            VDPU121_REG_FIRST, VDPU121_REG_LAST);
      CHECK(f->width > 0u && f->shift + f->width <= 32u,
            "%s: shift %u + width %u exceeds 32", f->name, f->shift, f->width);

      for (j = 0; j < i; j++) {
         b = &v121_fields[j];
         if (f->width > 0u && f->shift + f->width <= 32u &&
             b->width > 0u && b->shift + b->width <= 32u &&
             f->reg == b->reg && (f->fmts & b->fmts) != 0u) {
            CHECK((field_mask(f->shift, f->width) &
                   field_mask(b->shift, b->width)) == 0u,
                  "%s overlaps %s", f->name, b->name);
         }
      }
   }
}

/* 逐个核对地址寄存器常量的偏移、4 字节对齐与可写范围。 */
static void case_v121_addr(void)
{
   uint32_t n = (uint32_t)(sizeof(v121_addrs) / sizeof(v121_addrs[0]));
   const struct v121_addr *a;
   uint32_t i;

   CHECK(n == V121_ADDR_COUNT, "v121 address table has %u rows, expected %u",
         n, V121_ADDR_COUNT);

   for (i = 0; i < n; i++) {
      a = &v121_addrs[i];
      CHECK(a->off == a->exp_off, "%s: offset 0x%03X, expected 0x%03X",
            a->name, a->off, a->exp_off);
      CHECK(a->off % 4u == 0u, "%s: offset 0x%03X not 4-byte aligned",
            a->name, a->off);
      CHECK(a->off >= VDPU121_REG(VDPU121_REG_FIRST) &&
            a->off <= VDPU121_REG(VDPU121_REG_LAST),
            "%s: offset 0x%03X outside the writable range", a->name, a->off);
   }
}

/* 换算、范围、格式号与拼字宏的已知结果。 */
static void case_v121_consts(void)
{
   CHECK(VDPU121_REG(50) == 0x0C8u, "VDPU121_REG(50) should be 0x0C8");
   CHECK(VDPU121_REG(158) == 0x278u, "VDPU121_REG(158) should be 0x278");
   CHECK(VDPU121_REG_FIRST == 50u && VDPU121_REG_LAST == 158u &&
         VDPU121_REG_COUNT == 109u, "writable range constants 50/158/109");
   CHECK(VDPU121_REG_LAST - VDPU121_REG_FIRST + 1u == VDPU121_REG_COUNT,
         "writable range count is consistent");
   CHECK(VDPU121_DEC_MODE_MPEG4 == 1u, "DEC_MODE_MPEG4 should be 1");
   CHECK(VDPU121_DEC_MODE_H263 == 2u, "DEC_MODE_H263 should be 2");
   CHECK(VDPU121_DEC_MODE_MPEG2 == 5u, "DEC_MODE_MPEG2 should be 5");
   CHECK(VDPU121_DEC_MODE_MPEG1 == 6u, "DEC_MODE_MPEG1 should be 6");
   CHECK(VDPU121_DEC_MODE_VP8 == 10u, "DEC_MODE_VP8 should be 10");
   CHECK(VDPU121_PACK(0xFFFFFFFFu, 23u, 9u) == 0xFF800000u,
         "PACK takes low 9 bits then shifts by 23");
   CHECK(VDPU121_PACK(0x12345678u, 0u, 32u) == 0x12345678u,
         "PACK width 32 keeps the whole word");
   CHECK(VDPU121_PACK(0x1FFu, 0u, 4u) == 0x0000000Fu,
         "PACK truncates the over-wide high bits");
   CHECK(VDPU121_FIELD(VDPU121_R56_MAX_BURST, 16u) == 0x00100000u,
         "FIELD R56_MAX_BURST packs 16 at shift 16");
   CHECK(VDPU121_FIELD(VDPU121_R120_PIC_MB_WIDTH, 120u) == 0x3C000000u,
         "FIELD R120_PIC_MB_WIDTH packs 120 at shift 23");
   CHECK((VDPU121_FIELD(VDPU121_R57_CLK_GATE_E, 1u) |
          VDPU121_FIELD(VDPU121_R57_TIMEOUT_E, 1u)) == 0x00000030u,
         "FIELD OR of CLK_GATE_E and TIMEOUT_E sets bits 4 and 5");
   CHECK(VDPU121_FIELD(VDPU121_R59_M4_PFLT_TAP0, (uint32_t)-1) == 0xFFC00000u,
         "FIELD R59_M4_PFLT_TAP0 packs -1 at shift 22");
   CHECK(VDPU121_FIELD(VDPU121_R120_VP8_MB_W_EXT, 600u >> 9) == 0x00000008u,
         "FIELD R120_VP8_MB_W_EXT packs 600 >> 9 at shift 3");
   CHECK(VDPU121_FIELD(VDPU121_R149_VP8_SEGMENT_UPD_E, 1u) == 0x00000002u,
         "FIELD R149_VP8_SEGMENT_UPD_E packs 1 at shift 1");
   CHECK(VDPU121_FIELD(VDPU121_R130_VP8_QUANT_DELTA_0, (uint32_t)-3) == 0xE8000000u,
         "FIELD R130_VP8_QUANT_DELTA_0 packs -3 at shift 27");
}

/* rkjpegd：头里的宏（shift、width）与拆单脚本从 MPP 的 JpegRegSet 算出的期望。 */
struct jpgd_field {
   const char *name;
   uint32_t shift;
   uint32_t width;
   uint32_t reg;
   uint32_t exp_shift;
   uint32_t exp_width;
};

#define JFIELD(m, r, s, w) { #m, m##_SHIFT, m##_WIDTH, (r), (s), (w) }

static const struct jpgd_field jpgd_fields[] = {
   JFIELD(RKJPEGD_R0_MINOR_VER, 0u, 0u, 8u),
   JFIELD(RKJPEGD_R0_BIT_DEPTH, 0u, 8u, 1u),
   JFIELD(RKJPEGD_R0_PROD_NUM, 0u, 16u, 16u),
   JFIELD(RKJPEGD_R1_DEC_E, 1u, 0u, 1u),
   JFIELD(RKJPEGD_R1_DEC_IRQ_DIS, 1u, 1u, 1u),
   JFIELD(RKJPEGD_R1_DEC_TIMEOUT_E, 1u, 2u, 1u),
   JFIELD(RKJPEGD_R1_BUF_EMPTY_E, 1u, 3u, 1u),
   JFIELD(RKJPEGD_R1_BUF_EMPTY_RELOAD_P, 1u, 4u, 1u),
   JFIELD(RKJPEGD_R1_SOFT_RST_EN_P, 1u, 5u, 1u),
   JFIELD(RKJPEGD_R1_DEC_IRQ_RAW, 1u, 6u, 1u),
   JFIELD(RKJPEGD_R1_WAIT_RESET_E, 1u, 7u, 1u),
   JFIELD(RKJPEGD_R1_DEC_IRQ, 1u, 8u, 1u),
   JFIELD(RKJPEGD_R1_DEC_RDY_STA, 1u, 9u, 1u),
   JFIELD(RKJPEGD_R1_DEC_BUS_STA, 1u, 10u, 1u),
   JFIELD(RKJPEGD_R1_DEC_ERROR_STA, 1u, 11u, 1u),
   JFIELD(RKJPEGD_R1_DEC_TIMEOUT_STA, 1u, 12u, 1u),
   JFIELD(RKJPEGD_R1_DEC_BUF_EMPTY_STA, 1u, 13u, 1u),
   JFIELD(RKJPEGD_R1_SOFT_REST_RDY, 1u, 14u, 1u),
   JFIELD(RKJPEGD_R1_BUF_EMPTY_FORCE_END_FLAG, 1u, 15u, 1u),
   JFIELD(RKJPEGD_R1_CARE_STRM_ERROR_E, 1u, 16u, 1u),
   JFIELD(RKJPEGD_R1_LOW_DELAY_OUT_STA, 1u, 17u, 1u),
   JFIELD(RKJPEGD_R1_LKT_OPERATION_ERROR_STA, 1u, 18u, 1u),
   JFIELD(RKJPEGD_R1_LKT_MODE_INT_STA, 1u, 19u, 1u),
   JFIELD(RKJPEGD_R1_LKT_FORCE_STOP_STA, 1u, 20u, 1u),
   JFIELD(RKJPEGD_R1_LKT_NODE_INT_STA, 1u, 21u, 1u),
   JFIELD(RKJPEGD_R1_LKT_ERR_STOP_STA, 1u, 22u, 1u),
   JFIELD(RKJPEGD_R1_LKT_DATA_ERR_STA, 1u, 23u, 1u),
   JFIELD(RKJPEGD_R2_IN_ENDIAN, 2u, 0u, 1u),
   JFIELD(RKJPEGD_R2_IN_SWAP32_E, 2u, 1u, 1u),
   JFIELD(RKJPEGD_R2_IN_SWAP64_E, 2u, 2u, 1u),
   JFIELD(RKJPEGD_R2_STR_ENDIAN, 2u, 3u, 1u),
   JFIELD(RKJPEGD_R2_STR_SWAP32_E, 2u, 4u, 1u),
   JFIELD(RKJPEGD_R2_STR_SWAP64_E, 2u, 5u, 1u),
   JFIELD(RKJPEGD_R2_OUT_ENDIAN, 2u, 6u, 1u),
   JFIELD(RKJPEGD_R2_OUT_SWAP32_E, 2u, 7u, 1u),
   JFIELD(RKJPEGD_R2_OUT_SWAP64_E, 2u, 8u, 1u),
   JFIELD(RKJPEGD_R2_OUT_CBCR_SWAP, 2u, 9u, 1u),
   JFIELD(RKJPEGD_R2_OUT_BYTE_SWAP, 2u, 10u, 1u),
   JFIELD(RKJPEGD_R2_SCALEDOWN_MODE, 2u, 12u, 2u),
   JFIELD(RKJPEGD_R2_TIME_OUT_MODE, 2u, 16u, 1u),
   JFIELD(RKJPEGD_R2_FORCE_SOFTREST_VALID, 2u, 17u, 1u),
   JFIELD(RKJPEGD_R2_FBC_E, 2u, 20u, 1u),
   JFIELD(RKJPEGD_R2_ALLOW_16X8_CP_FLAG, 2u, 21u, 1u),
   JFIELD(RKJPEGD_R2_FBC_FORCE_UNCOMPRESS, 2u, 22u, 1u),
   JFIELD(RKJPEGD_R2_BGR_SEQUENCE, 2u, 23u, 1u),
   JFIELD(RKJPEGD_R2_FILL_DOWN_E, 2u, 24u, 1u),
   JFIELD(RKJPEGD_R2_FILL_RIGHT_E, 2u, 25u, 1u),
   JFIELD(RKJPEGD_R2_DEC_OUT_SEQUENCE, 2u, 26u, 1u),
   JFIELD(RKJPEGD_R2_YUV_OUT_FORMAT, 2u, 27u, 3u),
   JFIELD(RKJPEGD_R2_YUV2RGB_REC, 2u, 30u, 1u),
   JFIELD(RKJPEGD_R2_YUV2RGB_RANGE, 2u, 31u, 1u),
   JFIELD(RKJPEGD_R3_PIC_WIDTH_M1, 3u, 0u, 16u),
   JFIELD(RKJPEGD_R3_PIC_HEIGHT_M1, 3u, 16u, 16u),
   JFIELD(RKJPEGD_R4_JPEG_MODE, 4u, 0u, 3u),
   JFIELD(RKJPEGD_R4_PIXEL_DEPTH, 4u, 4u, 3u),
   JFIELD(RKJPEGD_R4_QTABLES_SEL, 4u, 8u, 2u),
   JFIELD(RKJPEGD_R4_HTABLES_SEL, 4u, 12u, 2u),
   JFIELD(RKJPEGD_R4_DRI_E, 4u, 15u, 1u),
   JFIELD(RKJPEGD_R4_DRI_MCU_NUM_M1, 4u, 16u, 16u),
   JFIELD(RKJPEGD_R5_Y_HOR_VIRSTRIDE, 5u, 0u, 16u),
   JFIELD(RKJPEGD_R5_UV_HOR_VIRSTRIDE, 5u, 16u, 16u),
   JFIELD(RKJPEGD_R6_Y_VIRSTRIDE, 6u, 4u, 28u),
   JFIELD(RKJPEGD_R7_QTBL_LEN, 7u, 0u, 5u),
   JFIELD(RKJPEGD_R7_HTBL_MINCODE_LEN, 7u, 8u, 5u),
   JFIELD(RKJPEGD_R7_HTBL_VALUE_LEN, 7u, 16u, 6u),
   JFIELD(RKJPEGD_R7_Y_HOR_VIRSTRIDE_H, 7u, 24u, 1u),
   JFIELD(RKJPEGD_R8_STRM_START_BYTE, 8u, 0u, 4u),
   JFIELD(RKJPEGD_R8_STREAM_LEN, 8u, 4u, 28u),
   JFIELD(RKJPEGD_R14_ERROR_PRC_MODE, 14u, 0u, 1u),
   JFIELD(RKJPEGD_R14_STRM_R0_ERR_MODE, 14u, 1u, 2u),
   JFIELD(RKJPEGD_R14_STRM_R1_ERR_MODE, 14u, 3u, 2u),
   JFIELD(RKJPEGD_R14_STRM_FFFF_ERR_MODE, 14u, 5u, 2u),
   JFIELD(RKJPEGD_R14_STRM_OTHER_MARK_MODE, 14u, 7u, 2u),
   JFIELD(RKJPEGD_R14_STRM_DRI_SEQ_ERR_MODE, 14u, 9u, 1u),
   JFIELD(RKJPEGD_R14_HFM_FORCE_STOP, 14u, 16u, 5u),
   JFIELD(RKJPEGD_R15_STRM_R0_MARKER, 15u, 0u, 8u),
   JFIELD(RKJPEGD_R15_STRM_R0_MASK, 15u, 8u, 8u),
   JFIELD(RKJPEGD_R15_STRM_R1_MARKER, 15u, 16u, 8u),
   JFIELD(RKJPEGD_R15_STRM_R1_MASK, 15u, 24u, 8u),
   JFIELD(RKJPEGD_R16_DEC_CLKGATE_E, 16u, 0u, 1u),
   JFIELD(RKJPEGD_R16_DEC_STRM_GATE_E, 16u, 1u, 1u),
   JFIELD(RKJPEGD_R16_DEC_HUFFMAN_GATE_E, 16u, 2u, 1u),
   JFIELD(RKJPEGD_R16_DEC_IZQ_GATE_E, 16u, 3u, 1u),
   JFIELD(RKJPEGD_R16_DEC_IDCT_GATE_E, 16u, 4u, 1u),
   JFIELD(RKJPEGD_R16_BUSIFD_GATE_E, 16u, 5u, 1u),
   JFIELD(RKJPEGD_R16_POST_PRS_GATE_E, 16u, 6u, 1u),
   JFIELD(RKJPEGD_R16_DEC_SRAM_GATE_E, 16u, 7u, 1u),
   JFIELD(RKJPEGD_R17_LOW_DELAY_OUTPUT, 17u, 0u, 17u),
   JFIELD(RKJPEGD_R18_LOW_DELAY_OUTPUT_STATUS, 18u, 0u, 17u),
   JFIELD(RKJPEGD_R30_AXI_PERF_WORK_E, 30u, 0u, 1u),
   JFIELD(RKJPEGD_R30_AXI_PERF_CLR_E, 30u, 1u, 1u),
   JFIELD(RKJPEGD_R30_AXI_PERF_FRM_TYPE, 30u, 2u, 1u),
   JFIELD(RKJPEGD_R30_AXI_CNT_TYPE, 30u, 3u, 1u),
   JFIELD(RKJPEGD_R30_RD_LATENCY_ID, 30u, 4u, 4u),
   JFIELD(RKJPEGD_R30_RD_LATENCY_THR, 30u, 8u, 12u),
   JFIELD(RKJPEGD_R31_ADDR_ALIGN_TYPE, 31u, 0u, 2u),
   JFIELD(RKJPEGD_R31_AR_CNT_ID_TYPE, 31u, 2u, 1u),
   JFIELD(RKJPEGD_R31_AW_CNT_ID_TYPE, 31u, 3u, 1u),
   JFIELD(RKJPEGD_R31_AR_COUNT_ID, 31u, 4u, 4u),
   JFIELD(RKJPEGD_R31_AW_COUNT_ID, 31u, 8u, 4u),
   JFIELD(RKJPEGD_R31_RD_TOTOAL_BYTES_MODE, 31u, 12u, 1u),
   JFIELD(RKJPEGD_R32_MCU_POS_X, 32u, 0u, 16u),
   JFIELD(RKJPEGD_R32_MCU_POS_Y, 32u, 16u, 16u),
   JFIELD(RKJPEGD_R33_STREAM_DRI_SEQ_ERR_STA, 33u, 0u, 1u),
   JFIELD(RKJPEGD_R33_STREAM_R0_ERR_STA, 33u, 1u, 1u),
   JFIELD(RKJPEGD_R33_STREAM_R1_ERR_STA, 33u, 2u, 1u),
   JFIELD(RKJPEGD_R33_STREAM_FFFF_ERR_STA, 33u, 3u, 1u),
   JFIELD(RKJPEGD_R33_STREAM_OTHER_MARK_ERR_STA, 33u, 4u, 1u),
   JFIELD(RKJPEGD_R33_HUFFMAN_MCU_CNT_L, 33u, 8u, 1u),
   JFIELD(RKJPEGD_R33_HUFFMAN_MCU_CNT_M, 33u, 9u, 1u),
   JFIELD(RKJPEGD_R33_HUFFMAN_EOI_WITHOUT_END, 33u, 10u, 1u),
   JFIELD(RKJPEGD_R33_HUFFMAN_END_WITHOUT_EOI, 33u, 11u, 1u),
   JFIELD(RKJPEGD_R33_HUFFMAN_OVERFLOW, 33u, 12u, 1u),
   JFIELD(RKJPEGD_R33_HUFFMAN_BUF_EMPTY, 33u, 13u, 1u),
   JFIELD(RKJPEGD_R33_FIRST_ERROR_IDX, 33u, 16u, 4u),
   JFIELD(RKJPEGD_R34_RD_MAX_LATENCY_NUM_CH0, 34u, 0u, 16u),
   JFIELD(RKJPEGD_R40_BUS_STATUS_FLAG, 40u, 0u, 19u),
   JFIELD(RKJPEGD_R41_WORK_STATUS_FLAG, 41u, 0u, 18u),
};

#define JPGD_FIELD_COUNT 118u

struct jpgd_addr {
   const char *name;
   uint32_t off;
   uint32_t exp_off;
};

#define JADDR(m, o) { #m, (m), (o) }

static const struct jpgd_addr jpgd_addrs[] = {
   JADDR(RKJPEGD_REG_QTBL_BASE, 0x024u),
   JADDR(RKJPEGD_REG_HTBL_MINCODE_BASE, 0x028u),
   JADDR(RKJPEGD_REG_HTBL_VALUE_BASE, 0x02Cu),
   JADDR(RKJPEGD_REG_STRM_BASE, 0x030u),
   JADDR(RKJPEGD_REG_DEC_OUT_BASE, 0x034u),
   JADDR(RKJPEGD_REG_PERF_RD_LATENCY_SAMP_NUM, 0x08Cu),
   JADDR(RKJPEGD_REG_PERF_RD_LATENCY_ACC_SUM, 0x090u),
   JADDR(RKJPEGD_REG_PERF_RD_AXI_TOTAL_BYTE, 0x094u),
   JADDR(RKJPEGD_REG_PERF_WR_AXI_TOTAL_BYTE, 0x098u),
   JADDR(RKJPEGD_REG_PERF_WORKING_CNT, 0x09Cu),
};

#define JPGD_ADDR_COUNT 10u

/* 逐个核对移位、位宽与寄存器号，再核对同一寄存器的字段互不重叠。 */
static void case_jpgd_fields(void)
{
   uint32_t n = (uint32_t)(sizeof(jpgd_fields) / sizeof(jpgd_fields[0]));
   const struct jpgd_field *f;
   const struct jpgd_field *b;
   uint32_t i;
   uint32_t j;

   CHECK(n == JPGD_FIELD_COUNT, "jpgd field table has %u rows, expected %u",
         n, JPGD_FIELD_COUNT);

   for (i = 0; i < n; i++) {
      f = &jpgd_fields[i];
      CHECK(f->shift == f->exp_shift, "%s: shift %u, expected %u",
            f->name, f->shift, f->exp_shift);
      CHECK(f->width == f->exp_width, "%s: width %u, expected %u",
            f->name, f->width, f->exp_width);
      CHECK(f->reg <= RKJPEGD_REG_LAST, "%s: register %u beyond %u",
            f->name, f->reg, RKJPEGD_REG_LAST);
      CHECK(f->width > 0u && f->shift + f->width <= 32u,
            "%s: shift %u + width %u exceeds 32", f->name, f->shift, f->width);

      for (j = 0; j < i; j++) {
         b = &jpgd_fields[j];
         if (f->width > 0u && f->shift + f->width <= 32u &&
             b->width > 0u && b->shift + b->width <= 32u &&
             f->reg == b->reg) {
            CHECK((field_mask(f->shift, f->width) &
                   field_mask(b->shift, b->width)) == 0u,
                  "%s overlaps %s", f->name, b->name);
         }
      }
   }
}

/* 逐个核对地址寄存器常量的偏移、4 字节对齐与寄存器号范围。 */
static void case_jpgd_addr(void)
{
   uint32_t n = (uint32_t)(sizeof(jpgd_addrs) / sizeof(jpgd_addrs[0]));
   const struct jpgd_addr *a;
   uint32_t i;

   CHECK(n == JPGD_ADDR_COUNT, "jpgd address table has %u rows, expected %u",
         n, JPGD_ADDR_COUNT);

   for (i = 0; i < n; i++) {
      a = &jpgd_addrs[i];
      CHECK(a->off == a->exp_off, "%s: offset 0x%03X, expected 0x%03X",
            a->name, a->off, a->exp_off);
      CHECK(a->off % 4u == 0u, "%s: offset 0x%03X not 4-byte aligned",
            a->name, a->off);
      CHECK(a->off <= RKJPEGD_REG(RKJPEGD_REG_LAST),
            "%s: offset 0x%03X beyond the last register", a->name, a->off);
   }
}

/* 换算、范围、取值常量与拼字宏的已知结果。 */
static void case_jpgd_consts(void)
{
   CHECK(RKJPEGD_REG(41) == 0x0A4u, "RKJPEGD_REG(41) should be 0x0A4");
   CHECK(RKJPEGD_REG_LAST == 41u && RKJPEGD_REG_COUNT == 42u,
         "register range constants 41/42");
   CHECK(RKJPEGD_REG_LAST + 1u == RKJPEGD_REG_COUNT,
         "register count is consistent");
   CHECK(RKJPEGD_JPEG_MODE_400 == 0u, "JPEG_MODE_400 should be 0");
   CHECK(RKJPEGD_JPEG_MODE_411 == 1u, "JPEG_MODE_411 should be 1");
   CHECK(RKJPEGD_JPEG_MODE_420 == 2u, "JPEG_MODE_420 should be 2");
   CHECK(RKJPEGD_JPEG_MODE_422 == 3u, "JPEG_MODE_422 should be 3");
   CHECK(RKJPEGD_JPEG_MODE_440 == 4u, "JPEG_MODE_440 should be 4");
   CHECK(RKJPEGD_JPEG_MODE_444 == 5u, "JPEG_MODE_444 should be 5");
   CHECK(RKJPEGD_YUV_OUT_NO_TRANS == 0u, "YUV_OUT_NO_TRANS should be 0");
   CHECK(RKJPEGD_YUV_OUT_RGB888 == 1u, "YUV_OUT_RGB888 should be 1");
   CHECK(RKJPEGD_YUV_OUT_RGB565 == 2u, "YUV_OUT_RGB565 should be 2");
   CHECK(RKJPEGD_YUV_OUT_NV12 == 3u, "YUV_OUT_NV12 should be 3");
   CHECK(RKJPEGD_YUV_OUT_YUYV == 4u, "YUV_OUT_YUYV should be 4");
   CHECK(RKJPEGD_SCALEDOWN_OFF == 0u, "SCALEDOWN_OFF should be 0");
   CHECK(RKJPEGD_SCALEDOWN_HALF == 1u, "SCALEDOWN_HALF should be 1");
   CHECK(RKJPEGD_SCALEDOWN_QUARTER == 2u, "SCALEDOWN_QUARTER should be 2");
   CHECK(RKJPEGD_SCALEDOWN_EIGHTH == 3u, "SCALEDOWN_EIGHTH should be 3");
   CHECK(RKJPEGD_PACK(0xFFFFFFFFu, 4u, 28u) == 0xFFFFFFF0u,
         "PACK takes low 28 bits then shifts by 4");
   CHECK((RKJPEGD_FIELD(RKJPEGD_R3_PIC_HEIGHT_M1, 1087u) |
          RKJPEGD_FIELD(RKJPEGD_R3_PIC_WIDTH_M1, 1919u)) == 0x043F077Fu,
         "FIELD OR packs 1920x1088 width and height minus one");
   CHECK((RKJPEGD_FIELD(RKJPEGD_R14_ERROR_PRC_MODE, 1u) |
          RKJPEGD_FIELD(RKJPEGD_R14_STRM_FFFF_ERR_MODE, 2u) |
          RKJPEGD_FIELD(RKJPEGD_R14_STRM_OTHER_MARK_MODE, 2u)) == 0x00000141u,
         "FIELD OR packs register 14 error handling modes");
   CHECK((RKJPEGD_FIELD(RKJPEGD_R30_AXI_PERF_WORK_E, 1u) |
          RKJPEGD_FIELD(RKJPEGD_R30_AXI_PERF_CLR_E, 1u) |
          RKJPEGD_FIELD(RKJPEGD_R30_AXI_CNT_TYPE, 1u) |
          RKJPEGD_FIELD(RKJPEGD_R30_RD_LATENCY_ID, 0xAu)) == 0x000000ABu,
         "FIELD OR packs register 30 performance counter control");
}

/* 布局：输入宽高，期望的返回值与七个字段（越界时七个字段都是 0）。 */
struct layout_case {
   uint32_t w, h, ret;
   uint32_t mbw, mbh, pitch, chroma, frame, seg, dmv;
};

static const struct layout_case layout_cases[] = {
   { 48u, 48u, VCODEC_VDPU121_OK, 3u, 3u, 48u, 2304u, 4096u, 64u, 192u },
   { 176u, 144u, VCODEC_VDPU121_OK, 11u, 9u, 176u, 25344u, 40960u, 64u, 1600u },
   { 320u, 240u, VCODEC_VDPU121_OK, 20u, 15u, 320u, 76800u, 118784u, 128u, 4800u },
   { 544u, 352u, VCODEC_VDPU121_OK, 34u, 22u, 544u, 191488u, 290816u, 192u, 11968u },
   { 720u, 480u, VCODEC_VDPU121_OK, 45u, 30u, 720u, 345600u, 520192u, 384u, 21632u },
   { 720u, 576u, VCODEC_VDPU121_OK, 45u, 36u, 720u, 414720u, 622592u, 448u, 25920u },
   { 1280u, 720u, VCODEC_VDPU121_OK, 80u, 45u, 1280u, 921600u, 1384448u, 960u, 57600u },
   { 1920u, 1080u, VCODEC_VDPU121_OK, 120u, 68u, 1920u, 2088960u, 3133440u, 2048u, 130560u },
   { 1920u, 1088u, VCODEC_VDPU121_OK, 120u, 68u, 1920u, 2088960u, 3133440u, 2048u, 130560u },
   { 49u, 49u, VCODEC_VDPU121_OK, 4u, 4u, 64u, 4096u, 8192u, 64u, 256u },
   { 1919u, 1087u, VCODEC_VDPU121_OK, 120u, 68u, 1920u, 2088960u, 3133440u, 2048u, 130560u },
   { 47u, 48u, VCODEC_VDPU121_REJ_SIZE, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
   { 48u, 47u, VCODEC_VDPU121_REJ_SIZE, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
   { 1921u, 1088u, VCODEC_VDPU121_REJ_SIZE, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
   { 1920u, 1089u, VCODEC_VDPU121_REJ_SIZE, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
   { 0u, 0u, VCODEC_VDPU121_REJ_SIZE, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
   { 0xFFFFFFFFu, 0xFFFFFFFFu, VCODEC_VDPU121_REJ_SIZE, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
   { 48u, 0xFFFFFFFFu, VCODEC_VDPU121_REJ_SIZE, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
   { 0xFFFFFFF0u, 48u, VCODEC_VDPU121_REJ_SIZE, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
   { 2000u, 10u, VCODEC_VDPU121_REJ_SIZE, 0u, 0u, 0u, 0u, 0u, 0u, 0u },
};

#define LAYOUT_CASE_COUNT 20u

/* 布局：逐行核对返回值与七个字段，再核对尺寸常量、原因码、结构大小与整除。 */
static void case_layout(void)
{
   uint32_t n = (uint32_t)(sizeof(layout_cases) / sizeof(layout_cases[0]));
   uint32_t i;

   CHECK(n == LAYOUT_CASE_COUNT, "layout table has %u rows, expected %u",
         n, LAYOUT_CASE_COUNT);

   for (i = 0; i < n; i++) {
      const struct layout_case *c = &layout_cases[i];
      VCODEC_VDPU121_LAYOUT L;
      uint32_t ret;

      memset(&L, 0xA5, sizeof(L));
      ret = vcodec_vdpu121_layout(c->w, c->h, &L);
      CHECK(ret == c->ret, "layout %ux%u: returned %u, expected %u",
            c->w, c->h, ret, c->ret);
      CHECK(L.MbWidth == c->mbw, "layout %ux%u: MbWidth %u, expected %u",
            c->w, c->h, L.MbWidth, c->mbw);
      CHECK(L.MbHeight == c->mbh, "layout %ux%u: MbHeight %u, expected %u",
            c->w, c->h, L.MbHeight, c->mbh);
      CHECK(L.Pitch == c->pitch, "layout %ux%u: Pitch %u, expected %u",
            c->w, c->h, L.Pitch, c->pitch);
      CHECK(L.ChromaOffset == c->chroma, "layout %ux%u: ChromaOffset %u, expected %u",
            c->w, c->h, L.ChromaOffset, c->chroma);
      CHECK(L.FrameSize == c->frame, "layout %ux%u: FrameSize %u, expected %u",
            c->w, c->h, L.FrameSize, c->frame);
      CHECK(L.SegmapSize == c->seg, "layout %ux%u: SegmapSize %u, expected %u",
            c->w, c->h, L.SegmapSize, c->seg);
      CHECK(L.DirectMvSize == c->dmv, "layout %ux%u: DirectMvSize %u, expected %u",
            c->w, c->h, L.DirectMvSize, c->dmv);

      /* 第 2 组第 8 行：只对返回 OK 的行核对取整与色度算式。 */
      if (ret == VCODEC_VDPU121_OK) {
         CHECK(L.FrameSize % 4096u == 0u,
               "layout %ux%u: FrameSize %u not aligned to 4096",
               c->w, c->h, L.FrameSize);
         CHECK(L.SegmapSize % 64u == 0u,
               "layout %ux%u: SegmapSize %u not aligned to 64",
               c->w, c->h, L.SegmapSize);
         CHECK(L.DirectMvSize % 64u == 0u,
               "layout %ux%u: DirectMvSize %u not aligned to 64",
               c->w, c->h, L.DirectMvSize);
         CHECK(L.ChromaOffset == L.Pitch * L.MbHeight * 16u,
               "layout %ux%u: ChromaOffset %u mismatches Pitch x MbHeight x 16",
               c->w, c->h, L.ChromaOffset);
      }
   }

   /* 第 2 组第 1～7 行：NULL 出参、尺寸界、原因码、结构与下标。 */
   CHECK(vcodec_vdpu121_layout(720u, 480u, NULL) == VCODEC_VDPU121_OK,
         "layout 720x480 with NULL L should return OK");
   CHECK(vcodec_vdpu121_layout(47u, 48u, NULL) == VCODEC_VDPU121_REJ_SIZE,
         "layout 47x48 with NULL L should return REJ_SIZE");
   CHECK(VCODEC_VDPU121_MIN_DIM == 48u, "MIN_DIM should be 48");
   CHECK(VCODEC_VDPU121_MAX_WIDTH == 1920u, "MAX_WIDTH should be 1920");
   CHECK(VCODEC_VDPU121_MAX_HEIGHT == 1088u, "MAX_HEIGHT should be 1088");
   CHECK(VCODEC_VDPU121_MAX_SURFACES == 128u, "MAX_SURFACES should be 128");
   CHECK(VCODEC_VDPU121_OK == 0u, "OK should be 0");
   CHECK(VCODEC_VDPU121_REJ_SIZE == 1u, "REJ_SIZE should be 1");
   CHECK(VCODEC_VDPU121_REJ_TOTAL == 2u, "REJ_TOTAL should be 2");
   CHECK(sizeof(VCODEC_VDPU121_SURFACE) == 8u,
         "sizeof(VCODEC_VDPU121_SURFACE) = %u", (unsigned)sizeof(VCODEC_VDPU121_SURFACE));
   CHECK(sizeof(VCODEC_VDPU121_IMG) == 436u,
         "sizeof(VCODEC_VDPU121_IMG) = %u", (unsigned)sizeof(VCODEC_VDPU121_IMG));
   CHECK(VCODEC_VDPU121_IMG_INDEX(50) == 0u, "IMG_INDEX(50) should be 0");
   CHECK(VCODEC_VDPU121_IMG_INDEX(158) == 108u, "IMG_INDEX(158) should be 108");
}

/* 短名：表内两个码与两个越界码。 */
static void case_reason_name(void)
{
   CHECK(strcmp(vcodec_vdpu121_reason_name(VCODEC_VDPU121_OK), "OK") == 0,
         "reason_name(OK) should be OK");
   CHECK(strcmp(vcodec_vdpu121_reason_name(VCODEC_VDPU121_REJ_SIZE), "SIZE") == 0,
         "reason_name(REJ_SIZE) should be SIZE");
   CHECK(strcmp(vcodec_vdpu121_reason_name(VCODEC_VDPU121_REJ_TOTAL), "?") == 0,
         "reason_name(REJ_TOTAL) should be ?");
   CHECK(strcmp(vcodec_vdpu121_reason_name(0xFFFFFFFFu), "?") == 0,
         "reason_name(unknown) should be ?");
}

/* 映像：输入格式号与宏块数，期望寄存器 53 与 120；54、56、57 是固定值，其余 104 项为 0。 */
struct img_case {
   uint32_t mode, mbw, mbh;
   uint32_t r53, r120;
};

static const struct img_case img_cases[] = {
   { 1u, 45u, 30u, 0x00000001u, 0x1680F000u },
   { 2u, 45u, 30u, 0x00000002u, 0x1680F000u },
   { 5u, 45u, 30u, 0x00000005u, 0x1680F000u },
   { 6u, 45u, 30u, 0x00000006u, 0x1680F000u },
   { 10u, 45u, 30u, 0x0000000Au, 0x1680F000u },
   { 1u, 120u, 68u, 0x00000001u, 0x3C022000u },
   { 2u, 120u, 68u, 0x00000002u, 0x3C022000u },
   { 5u, 120u, 68u, 0x00000005u, 0x3C022000u },
   { 6u, 120u, 68u, 0x00000006u, 0x3C022000u },
   { 10u, 120u, 68u, 0x0000000Au, 0x3C022000u },
   { 10u, 600u, 300u, 0x0000000Au, 0x2C016009u },
   { 5u, 600u, 300u, 0x00000005u, 0x2C016000u },
   { 10u, 4095u, 2047u, 0x0000000Au, 0xFF87F83Fu },
   { 0x15u, 45u, 30u, 0x00000005u, 0x1680F000u },
};

#define IMG_CASE_COUNT 14u

/* 映像：逐行核对 109 项，再核 NULL 布局、NULL 映像与布局串起来的次序。 */
static void case_img_init(void)
{
   uint32_t n = (uint32_t)(sizeof(img_cases) / sizeof(img_cases[0]));
   uint32_t k;

   CHECK(n == IMG_CASE_COUNT, "image table has %u rows, expected %u",
         n, IMG_CASE_COUNT);

   for (k = 0; k < n; k++) {
      const struct img_case *c = &img_cases[k];
      VCODEC_VDPU121_IMG Img;
      VCODEC_VDPU121_LAYOUT L;
      uint32_t i;

      memset(&Img, 0xA5, sizeof(Img));
      memset(&L, 0, sizeof(L));
      L.MbWidth = c->mbw;
      L.MbHeight = c->mbh;
      vcodec_vdpu121_img_init(&Img, c->mode, &L);

      for (i = 0; i < VDPU121_REG_COUNT; i++) {
         uint32_t reg = i + VDPU121_REG_FIRST;
         uint32_t expected;
         uint32_t actual = Img.R[VCODEC_VDPU121_IMG_INDEX(reg)];

         if (reg == 53u)
            expected = c->r53;
         else if (reg == 54u)
            expected = 0x0000003Fu;
         else if (reg == 56u)
            expected = 0x00100000u;
         else if (reg == 57u)
            expected = 0x00000030u;
         else if (reg == 120u)
            expected = c->r120;
         else
            expected = 0u;

         CHECK(actual == expected,
               "img mode %u reg %u: 0x%08X, expected 0x%08X",
               c->mode, reg, actual, expected);
      }
   }

   /* 第 2 组：L 为 NULL 时寄存器 120 留 0，其余公共值与映像表一致。 */
   {
      VCODEC_VDPU121_IMG Img;
      uint32_t i;

      memset(&Img, 0xA5, sizeof(Img));
      vcodec_vdpu121_img_init(&Img, VDPU121_DEC_MODE_MPEG2, NULL);

      for (i = 0; i < VDPU121_REG_COUNT; i++) {
         uint32_t reg = i + VDPU121_REG_FIRST;
         uint32_t expected;
         uint32_t actual = Img.R[VCODEC_VDPU121_IMG_INDEX(reg)];

         if (reg == 53u)
            expected = 0x00000005u;
         else if (reg == 54u)
            expected = 0x0000003Fu;
         else if (reg == 56u)
            expected = 0x00100000u;
         else if (reg == 57u)
            expected = 0x00000030u;
         else
            expected = 0u;

         CHECK(actual == expected,
               "img NULL L reg %u: 0x%08X, expected 0x%08X",
               reg, actual, expected);
      }
   }

   /* 第 2 组：Img 为 NULL 时直接返回，不崩溃；这一行不另写 CHECK。 */
   {
      VCODEC_VDPU121_LAYOUT L;
      memset(&L, 0, sizeof(L));
      vcodec_vdpu121_img_init(NULL, VDPU121_DEC_MODE_MPEG2, &L);
   }

   /* 第 2 组：布局与映像串起来的真实次序，核寄存器 120。 */
   {
      VCODEC_VDPU121_IMG Img;
      VCODEC_VDPU121_LAYOUT L;
      uint32_t ret;

      memset(&Img, 0xA5, sizeof(Img));
      memset(&L, 0, sizeof(L));
      ret = vcodec_vdpu121_layout(720u, 480u, &L);
      CHECK(ret == VCODEC_VDPU121_OK,
            "layout 720x480 returned %u, expected OK", ret);
      vcodec_vdpu121_img_init(&Img, VDPU121_DEC_MODE_MPEG2, &L);
      CHECK(Img.R[VCODEC_VDPU121_IMG_INDEX(120)] == 0x1680F000u,
            "img after layout 720x480: reg 120 0x%08X, expected 0x1680F000",
            Img.R[VCODEC_VDPU121_IMG_INDEX(120)]);
   }
}

/* 在排好序的写表里按偏移找一条；找不到回 NULL。 */
static const RKG_VID_REG_ENTRY *
entry_by_reg (const RKG_VID_SUB_PRIV *P, uint32_t Reg)
{
   uint32_t I;

   for (I = 0u; I < P->Count; I++) {
      if ((uint32_t)P->Entry[I].Reg == Reg)
         return &P->Entry[I];
   }
   return NULL;
}

/* 标了地址标志的条目数。 */
static uint32_t
flagged_addrs (const RKG_VID_SUB_PRIV *P)
{
   uint32_t I;
   uint32_t N = 0u;

   for (I = 0u; I < P->Count; I++) {
      if ((P->Entry[I].Flags & RKG_VID_REG_F_IOVA) != 0u)
         N++;
   }
   return N;
}

/* 映像发成写表（`vcodec_vdpu121_emit`）的期望按共享头的规则来：单元 4 的范围
 * 0x0C8～0x278 里除 0x0DC、0x0E8 的 107 个偏移各一条，地址标志只加在值非 0、
 * 且在本格式地址表里的条目上。E1、E4、E5 用同一份 MPEG-2 映像（720×480），
 * E2 用 VP8 的 15 个地址寄存器，E3 只把寄存器 53 的格式号换成 6。
 * 参考实现 vlleg_ref.py 第 1 节列出的偏移与条数与这里相同。 */
static void case_emit(void)
{
   static const uint32_t mpeg_addr_regs[7] = { 61u, 63u, 64u, 131u, 134u, 135u, 148u };
   /* 寄存器号；写表里的偏移是它 × 4。 */
   static const uint32_t vp8_addr_regs[15] = {
      61u, 63u, 64u, 131u, 136u, 137u, 140u, 141u,
      142u, 143u, 144u, 145u, 146u, 147u, 149u,
   };
   VCODEC_VDPU121_IMG       Img;
   VCODEC_VDPU121_LAYOUT    L;
   RKG_VID_SUB_PRIV         P;
   VCODEC_WTAB_ERROR        E;
   const RKG_VID_REG_ENTRY *En;
   uint32_t                 I;
   uint32_t                 Ret;

   memset(&L, 0, sizeof(L));
   CHECK(vcodec_vdpu121_layout(720u, 480u, &L) == VCODEC_VDPU121_OK,
         "layout 720x480 failed");

   /* E1：MPEG-2 映像，七个地址寄存器依次 0x10000000 + i × 0x00100000，62 为 0。 */
   memset(&Img, 0, sizeof(Img));
   vcodec_vdpu121_img_init(&Img, VDPU121_DEC_MODE_MPEG2, &L);
   for (I = 0u; I < 7u; I++)
      Img.R[VCODEC_VDPU121_IMG_INDEX(mpeg_addr_regs[I])] =
         0x10000000u + I * 0x00100000u;
   Img.R[VCODEC_VDPU121_IMG_INDEX(62)] = 0u;

   Ret = vcodec_vdpu121_emit(&Img, VCODEC_WTAB_FMT_MPEG2, &P, 0u, 0u, &E);
   CHECK(Ret == VCODEC_WTAB_OK, "E1: emit returned %s",
         vcodec_wtab_reason_name(Ret));
   CHECK(E.Code == VCODEC_WTAB_OK, "E1: out code %s",
         vcodec_wtab_reason_name(E.Code));
   CHECK(P.Unit == VCODEC_WTAB_UNIT_VDPU121, "E1: unit %u", P.Unit);
   CHECK(P.Format == VCODEC_WTAB_FMT_MPEG2, "E1: format 0x%x", P.Format);
   CHECK(P.Count == 107u, "E1: count %u, expected 107", P.Count);
   CHECK(P.Entry[0].Reg == 0x0C8u && P.Entry[106].Reg == 0x278u,
         "E1: range 0x%x..0x%x, expected 0x0c8..0x278", P.Entry[0].Reg,
         P.Entry[106].Reg);
   for (I = 0u; I < P.Count; I++) {
      CHECK(P.Entry[I].Reg != 0x0DCu && P.Entry[I].Reg != 0x0E8u,
            "E1: entry %u writes the kernel-owned register 0x%x", I,
            P.Entry[I].Reg);
      if (I != 0u)
         CHECK(P.Entry[I - 1u].Reg < P.Entry[I].Reg,
               "E1: entry %u 0x%x not ascending", I, P.Entry[I].Reg);
   }
   CHECK(flagged_addrs(&P) == 7u, "E1: %u flagged addresses, expected 7",
         flagged_addrs(&P));
   for (I = 0u; I < 7u; I++) {
      En = entry_by_reg(&P, mpeg_addr_regs[I] * 4u);
      CHECK(En != NULL && En->Value == 0x10000000u + I * 0x00100000u &&
            En->Flags == RKG_VID_REG_F_IOVA,
            "E1: reg %u entry %p/0x%x/0x%x", mpeg_addr_regs[I], (void *)En,
            En != NULL ? En->Value : 0u, En != NULL ? En->Flags : 0u);
   }
   En = entry_by_reg(&P, 0x0F8u);
   CHECK(En != NULL && En->Value == 0u && En->Flags == 0u,
         "E1: reg 62 entry is not (0x0f8, 0, 0)");

   /* E2：VP8 映像，15 个地址寄存器非 0，136 = 0x20040001。 */
   memset(&L, 0, sizeof(L));
   CHECK(vcodec_vdpu121_layout(176u, 144u, &L) == VCODEC_VDPU121_OK,
         "layout 176x144 failed");
   memset(&Img, 0, sizeof(Img));
   vcodec_vdpu121_img_init(&Img, VDPU121_DEC_MODE_VP8, &L);
   for (I = 0u; I < 15u; I++)
      Img.R[VCODEC_VDPU121_IMG_INDEX(vp8_addr_regs[I])] =
         0x30000000u + I * 0x00001000u;
   Img.R[VCODEC_VDPU121_IMG_INDEX(136)] = 0x20040001u;

   Ret = vcodec_vdpu121_emit(&Img, VCODEC_WTAB_FMT_VP8, &P, 0u, 0u, &E);
   CHECK(Ret == VCODEC_WTAB_OK, "E2: emit returned %s",
         vcodec_wtab_reason_name(Ret));
   CHECK(P.Unit == VCODEC_WTAB_UNIT_VDPU121 && P.Count == 107u,
         "E2: unit %u count %u", P.Unit, P.Count);
   CHECK(flagged_addrs(&P) == 15u, "E2: %u flagged addresses, expected 15",
         flagged_addrs(&P));
   En = entry_by_reg(&P, 0x220u);
   CHECK(En != NULL && En->Value == 0x20040001u &&
         En->Flags == RKG_VID_REG_F_IOVA,
         "E2: reg 136 entry value 0x%x flags 0x%x",
         En != NULL ? En->Value : 0u, En != NULL ? En->Flags : 0u);

   /* E3：同一份映像但按 DecMode 6（MPEG-1）初始化，格式写 0x205：共享头核 0x0D4
    * 的低 4 位与格式号低 4 位，不符报 FORMAT。 */
   memset(&L, 0, sizeof(L));
   CHECK(vcodec_vdpu121_layout(720u, 480u, &L) == VCODEC_VDPU121_OK,
         "layout 720x480 failed");
   memset(&Img, 0, sizeof(Img));
   vcodec_vdpu121_img_init(&Img, VDPU121_DEC_MODE_MPEG1, &L);
   for (I = 0u; I < 7u; I++)
      Img.R[VCODEC_VDPU121_IMG_INDEX(mpeg_addr_regs[I])] =
         0x10000000u + I * 0x00100000u;

   Ret = vcodec_vdpu121_emit(&Img, VCODEC_WTAB_FMT_MPEG2, &P, 0u, 0u, &E);
   CHECK(Ret == VCODEC_WTAB_REJ_FORMAT, "E3: emit returned %s",
         vcodec_wtab_reason_name(Ret));
   CHECK(E.Code == VCODEC_WTAB_REJ_FORMAT && E.Reg == 0x0D4u && E.Value == 6u,
         "E3: code %s reg 0x%x value %u", vcodec_wtab_reason_name(E.Code),
         E.Reg, E.Value);
   CHECK(E.Field != NULL && strcmp(E.Field, "entry.dec_mode") == 0,
         "E3: field '%s'", E.Field != NULL ? E.Field : "(null)");

   /* E4：同一份 MPEG-2 映像，预留区 [0x10000000, 0x11000000)：量化表地址
    * 0x10000000 落在预留区。 */
   memset(&Img, 0, sizeof(Img));
   vcodec_vdpu121_img_init(&Img, VDPU121_DEC_MODE_MPEG2, &L);
   for (I = 0u; I < 7u; I++)
      Img.R[VCODEC_VDPU121_IMG_INDEX(mpeg_addr_regs[I])] =
         0x10000000u + I * 0x00100000u;

   Ret = vcodec_vdpu121_emit(&Img, VCODEC_WTAB_FMT_MPEG2, &P, 0x10000000u,
                             0x01000000u, &E);
   CHECK(Ret == VCODEC_WTAB_REJ_IOVA_RESV, "E4: emit returned %s",
         vcodec_wtab_reason_name(Ret));
   CHECK(E.Code == VCODEC_WTAB_REJ_IOVA_RESV && E.Reg == 0x0F4u &&
         E.Value == 0x10000000u, "E4: code %s reg 0x%x value 0x%x",
         vcodec_wtab_reason_name(E.Code), E.Reg, E.Value);
   CHECK(E.Field != NULL && strcmp(E.Field, "entry.value") == 0,
         "E4: field '%s'", E.Field != NULL ? E.Field : "(null)");

   /* E5：同一份映像，格式写 0x300（JPEG）：头里单元成 5，共享头按单元 5 的范围
    * 0x004～0x044 拒绝第一条 0x0C8。 */
   Ret = vcodec_vdpu121_emit(&Img, VCODEC_WTAB_FMT_JPEG, &P, 0u, 0u, &E);
   CHECK(Ret == VCODEC_WTAB_REJ_RANGE, "E5: emit returned %s",
         vcodec_wtab_reason_name(Ret));
   CHECK(E.Code == VCODEC_WTAB_REJ_RANGE && E.Reg == 0x0C8u &&
         E.Value == 0u, "E5: code %s reg 0x%x value 0x%x",
         vcodec_wtab_reason_name(E.Code), E.Reg, E.Value);
   CHECK(E.Field != NULL && strcmp(E.Field, "entry.reg") == 0,
         "E5: field '%s'", E.Field != NULL ? E.Field : "(null)");

   /* 空指针：没有可发的映像或没有写表，按 MAGIC 拒绝并写出空的参数名。 */
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vdpu121_emit(NULL, VCODEC_WTAB_FMT_MPEG2, &P, 0u, 0u, &E) ==
         VCODEC_WTAB_REJ_MAGIC, "emit with a NULL image not rejected");
   CHECK(E.Field != NULL && strcmp(E.Field, "img") == 0,
         "NULL image field '%s'", E.Field != NULL ? E.Field : "(null)");
   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vdpu121_emit(&Img, VCODEC_WTAB_FMT_MPEG2, NULL, 0u, 0u, &E) ==
         VCODEC_WTAB_REJ_MAGIC, "emit with a NULL table not rejected");
   CHECK(E.Field != NULL && strcmp(E.Field, "priv") == 0,
         "NULL table field '%s'", E.Field != NULL ? E.Field : "(null)");
}

int
main(void)
{
   case_v121_fields();
   case_v121_addr();
   case_v121_consts();
   case_jpgd_fields();
   case_jpgd_addr();
   case_jpgd_consts();
   case_layout();
   case_reason_name();
   case_img_init();
   case_emit();

   if (failures) {
      printf("vcodec_vdpu121: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_vdpu121: all passed\n");
   return 0;
}
