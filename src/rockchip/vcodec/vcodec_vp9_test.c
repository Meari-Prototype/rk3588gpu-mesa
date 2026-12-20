/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VP9 寄存器定义（vdpu381_vp9_regs.h）与缓冲布局（vcodec_vp9_layout.c）的
 * 主机单测。概率表、压缩头、差分表、状态与写表入口的用例在这里追加。
 *
 * 寄存器定义核对三件事：
 *   - 头里定义的每个字段：寄存器偏移 4 对齐、落在五段之内，移位与宽度之和
 *     不超过 32 位。
 *   - 寄存器偏移与寄存器号：VP9 专属的偏移与组格换算逐项等于寄存器号乘 4。
 *   - 字段拼接：把 VP9 各字段的已知取值拼成寄存器字与手算对照；带地址标志的
 *     集合恰是第 30 行的 44 个。
 *
 * 布局核对的边界逐值：宽高各档（64×64 到 8192×4352）、奇数宽、行距与对齐
 * 高度不足、10 位字节宽的余数、超上限一档；期望值按算式手算，算式的依据在
 * rk3588gpu-win/docs/video/decode-regs/vp9/reference.md。
 * 文档：VID-REG-VP9
 */

#include <stdio.h>
#include <string.h>

#include "vdpu381_vp9_regs.h"
#include "vcodec_vp9.h"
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

struct field {
   const char *name;
   uint32_t reg;
   uint32_t shift;
   uint32_t width;
};

/* 头里定义了移位与宽度的全部 VP9 字段。整寄存器宽的（帧号、段图帧号等）不
 * 在表里，它们没有字段拆分。 */
static const struct field fields[] = {
   { "reg028.vp9_prob_write_idx", VDPU381_REG_MULTI_CORE_CTRL,
     VDPU381_REG028_VP9_PROB_WRITE_IDX_SHIFT, VDPU381_REG028_VP9_PROB_WRITE_IDX_WIDTH },
   { "reg028.vp9_prob_read_idx", VDPU381_REG_MULTI_CORE_CTRL,
     VDPU381_REG028_VP9_PROB_READ_IDX_SHIFT, VDPU381_REG028_VP9_PROB_READ_IDX_WIDTH },
   { "reg064.vp9_head_offset", VDPU381_REG_VP9_HEAD,
     VDPU381_REG064_VP9_HEAD_OFFSET_SHIFT, VDPU381_REG064_VP9_HEAD_OFFSET_WIDTH },
   { "reg067.vp9_seg_abs_delta", VDPU381_REG_VP9_SEG_FEATURE,
     VDPU381_REG067_VP9_SEG_ABS_DELTA_SHIFT, VDPU381_REG067_VP9_SEG_ABS_DELTA_WIDTH },
   { "reg067.vp9_seg_q_en", VDPU381_REG_VP9_SEG_FEATURE,
     VDPU381_REG067_VP9_SEG_Q_EN_SHIFT, VDPU381_REG067_VP9_SEG_Q_EN_WIDTH },
   { "reg067.vp9_seg_q_delta", VDPU381_REG_VP9_SEG_FEATURE,
     VDPU381_REG067_VP9_SEG_Q_DELTA_SHIFT, VDPU381_REG067_VP9_SEG_Q_DELTA_WIDTH },
   { "reg067.vp9_seg_lf_en", VDPU381_REG_VP9_SEG_FEATURE,
     VDPU381_REG067_VP9_SEG_LF_EN_SHIFT, VDPU381_REG067_VP9_SEG_LF_EN_WIDTH },
   { "reg067.vp9_seg_lf_delta", VDPU381_REG_VP9_SEG_FEATURE,
     VDPU381_REG067_VP9_SEG_LF_DELTA_SHIFT, VDPU381_REG067_VP9_SEG_LF_DELTA_WIDTH },
   { "reg067.vp9_seg_ref_en", VDPU381_REG_VP9_SEG_FEATURE,
     VDPU381_REG067_VP9_SEG_REF_EN_SHIFT, VDPU381_REG067_VP9_SEG_REF_EN_WIDTH },
   { "reg067.vp9_seg_ref_idx", VDPU381_REG_VP9_SEG_FEATURE,
     VDPU381_REG067_VP9_SEG_REF_IDX_SHIFT, VDPU381_REG067_VP9_SEG_REF_IDX_WIDTH },
   { "reg067.vp9_seg_skip_en", VDPU381_REG_VP9_SEG_FEATURE,
     VDPU381_REG067_VP9_SEG_SKIP_EN_SHIFT, VDPU381_REG067_VP9_SEG_SKIP_EN_WIDTH },
   { "reg075.vp9_mode_deltas", VDPU381_REG_VP9_SEG_INFO,
     VDPU381_REG075_VP9_MODE_DELTAS_SHIFT, VDPU381_REG075_VP9_MODE_DELTAS_WIDTH },
   { "reg075.vp9_seg_update", VDPU381_REG_VP9_SEG_INFO,
     VDPU381_REG075_VP9_SEG_UPDATE_SHIFT, VDPU381_REG075_VP9_SEG_UPDATE_WIDTH },
   { "reg075.vp9_seg_en_last", VDPU381_REG_VP9_SEG_INFO,
     VDPU381_REG075_VP9_SEG_EN_LAST_SHIFT, VDPU381_REG075_VP9_SEG_EN_LAST_WIDTH },
   { "reg075.vp9_show_last", VDPU381_REG_VP9_SEG_INFO,
     VDPU381_REG075_VP9_SHOW_LAST_SHIFT, VDPU381_REG075_VP9_SHOW_LAST_WIDTH },
   { "reg075.vp9_intra_only_last", VDPU381_REG_VP9_SEG_INFO,
     VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT, VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH },
   { "reg075.vp9_size_match", VDPU381_REG_VP9_SEG_INFO,
     VDPU381_REG075_VP9_SIZE_MATCH_SHIFT, VDPU381_REG075_VP9_SIZE_MATCH_WIDTH },
   { "reg076.vp9_tx_mode", VDPU381_REG_VP9_TX_REF_MODE,
     VDPU381_REG076_VP9_TX_MODE_SHIFT, VDPU381_REG076_VP9_TX_MODE_WIDTH },
   { "reg076.vp9_ref_mode", VDPU381_REG_VP9_TX_REF_MODE,
     VDPU381_REG076_VP9_REF_MODE_SHIFT, VDPU381_REG076_VP9_REF_MODE_WIDTH },
   { "reg078.vp9_data_size", VDPU381_REG_VP9_DATA_SIZE,
     VDPU381_REG078_VP9_DATA_SIZE_SHIFT, VDPU381_REG078_VP9_DATA_SIZE_WIDTH },
   { "reg079.vp9_ref_stride", VDPU381_REG_VP9_REF_STRIDE,
     VDPU381_REG079_VP9_REF_STRIDE_SHIFT, VDPU381_REG079_VP9_REF_STRIDE_WIDTH },
   { "reg085.vp9_ref_y_size", VDPU381_REG_VP9_REF_Y_SIZE,
     VDPU381_REG085_VP9_REF_Y_SIZE_SHIFT, VDPU381_REG085_VP9_REF_Y_SIZE_WIDTH },
   { "reg088.vp9_ref_scale", VDPU381_REG_VP9_REF_SCALE,
     VDPU381_REG088_VP9_REF_SCALE_SHIFT, VDPU381_REG088_VP9_REF_SCALE_WIDTH },
   { "reg094.vp9_ref_deltas", VDPU381_REG_VP9_REF_DELTA,
     VDPU381_REG094_VP9_REF_DELTAS_SHIFT, VDPU381_REG094_VP9_REF_DELTAS_WIDTH },
   { "reg103.vp9_update_en", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_UPDATE_EN_SHIFT, VDPU381_REG103_VP9_UPDATE_EN_WIDTH },
   { "reg103.vp9_refresh_en", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_REFRESH_EN_SHIFT, VDPU381_REG103_VP9_REFRESH_EN_WIDTH },
   { "reg103.vp9_save_en", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_SAVE_EN_SHIFT, VDPU381_REG103_VP9_SAVE_EN_WIDTH },
   { "reg103.vp9_intra_only", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_INTRA_ONLY_SHIFT, VDPU381_REG103_VP9_INTRA_ONLY_WIDTH },
   { "reg103.vp9_tx_mode_refresh_en", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_TX_MODE_REFRESH_EN_SHIFT, VDPU381_REG103_VP9_TX_MODE_REFRESH_EN_WIDTH },
   { "reg103.vp9_ref_mode_refresh_en", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_REF_MODE_REFRESH_EN_SHIFT, VDPU381_REG103_VP9_REF_MODE_REFRESH_EN_WIDTH },
   { "reg103.vp9_single_ref_refresh_en", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_SINGLE_REF_REFRESH_EN_SHIFT, VDPU381_REG103_VP9_SINGLE_REF_REFRESH_EN_WIDTH },
   { "reg103.vp9_comp_ref_refresh_en", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_COMP_REF_REFRESH_EN_SHIFT, VDPU381_REG103_VP9_COMP_REF_REFRESH_EN_WIDTH },
   { "reg103.vp9_interp_refresh_en", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_INTERP_REFRESH_EN_SHIFT, VDPU381_REG103_VP9_INTERP_REFRESH_EN_WIDTH },
   { "reg103.vp9_high_prec_mv", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_HIGH_PREC_MV_SHIFT, VDPU381_REG103_VP9_HIGH_PREC_MV_WIDTH },
   { "reg103.vp9_last_key_frame", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT, VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH },
   { "reg103.vp9_inter_coef_refresh_en", VDPU381_REG_VP9_PROB_CTRL,
     VDPU381_REG103_VP9_INTER_COEF_REFRESH_EN_SHIFT, VDPU381_REG103_VP9_INTER_COEF_REFRESH_EN_WIDTH },
   { "reg106.vp9_ref_width", VDPU381_REG_VP9_REF_PIC_SIZE,
     VDPU381_REG106_VP9_REF_WIDTH_SHIFT, VDPU381_REG106_VP9_REF_WIDTH_WIDTH },
   { "reg107.vp9_ref_height", VDPU381_REG_VP9_REF_PIC_SIZE,
     VDPU381_REG107_VP9_REF_HEIGHT_SHIFT, VDPU381_REG107_VP9_REF_HEIGHT_WIDTH },
};

/* 每个字段：寄存器偏移对齐、落在五段之内，移位与宽度之和不超过 32。 */
static void
test_field_ranges (void)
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

/* VP9 专属的寄存器偏移与组格换算：逐项等于寄存器号乘 4。寄存器号取"查证
 * 结论"表的第 4、5、10、12、18～20、22、26 行。 */
static void
test_reg_offsets (void)
{
   CHECK(VDPU381_REG_VP9_HEAD == VDPU381_REG(64), "reg064 0x%x",
         VDPU381_REG_VP9_HEAD);
   CHECK(VDPU381_REG_VP9_FRAME_NUM == VDPU381_REG(65), "reg065 0x%x",
         VDPU381_REG_VP9_FRAME_NUM);
   CHECK(VDPU381_REG_VP9_SEG_FEATURE == VDPU381_REG(67), "reg067 0x%x",
         VDPU381_REG_VP9_SEG_FEATURE);
   CHECK(VDPU381_REG_VP9_SEG_INFO == VDPU381_REG(75), "reg075 0x%x",
         VDPU381_REG_VP9_SEG_INFO);
   CHECK(VDPU381_REG_VP9_TX_REF_MODE == VDPU381_REG(76), "reg076 0x%x",
         VDPU381_REG_VP9_TX_REF_MODE);
   CHECK(VDPU381_REG_VP9_DATA_SIZE == VDPU381_REG(78), "reg078 0x%x",
         VDPU381_REG_VP9_DATA_SIZE);
   CHECK(VDPU381_REG_VP9_REF_STRIDE == VDPU381_REG(79), "reg079 0x%x",
         VDPU381_REG_VP9_REF_STRIDE);
   CHECK(VDPU381_REG_VP9_REF_Y_SIZE == VDPU381_REG(85), "reg085 0x%x",
         VDPU381_REG_VP9_REF_Y_SIZE);
   CHECK(VDPU381_REG_VP9_REF_SCALE == VDPU381_REG(88), "reg088 0x%x",
         VDPU381_REG_VP9_REF_SCALE);
   CHECK(VDPU381_REG_VP9_REF_DELTA == VDPU381_REG(94), "reg094 0x%x",
         VDPU381_REG_VP9_REF_DELTA);
   CHECK(VDPU381_REG_VP9_REF_FRAME_NUM == VDPU381_REG(95), "reg095 0x%x",
         VDPU381_REG_VP9_REF_FRAME_NUM);
   CHECK(VDPU381_REG_VP9_COL_FRAME_NUM == VDPU381_REG(98), "reg098 0x%x",
         VDPU381_REG_VP9_COL_FRAME_NUM);
   CHECK(VDPU381_REG_VP9_PROB_FRAME_NUM == VDPU381_REG(99), "reg099 0x%x",
         VDPU381_REG_VP9_PROB_FRAME_NUM);
   CHECK(VDPU381_REG_VP9_SEG_FRAME_NUM == VDPU381_REG(100), "reg100 0x%x",
         VDPU381_REG_VP9_SEG_FRAME_NUM);
   CHECK(VDPU381_REG_VP9_PROB_CTRL == VDPU381_REG(103), "reg103 0x%x",
         VDPU381_REG_VP9_PROB_CTRL);
   CHECK(VDPU381_REG_VP9_REF_PIC_SIZE == VDPU381_REG(106), "reg106 0x%x",
         VDPU381_REG_VP9_REF_PIC_SIZE);
   CHECK(VDPU381_REG_VP9_COUNT_BASE == VDPU381_REG(167), "reg167 0x%x",
         VDPU381_REG_VP9_COUNT_BASE);
   CHECK(VDPU381_REG_VP9_SEG_LAST_BASE == VDPU381_REG(168), "reg168 0x%x",
         VDPU381_REG_VP9_SEG_LAST_BASE);
   CHECK(VDPU381_REG_VP9_SEG_CUR_BASE == VDPU381_REG(169), "reg169 0x%x",
         VDPU381_REG_VP9_SEG_CUR_BASE);
   CHECK(VDPU381_REG_VP9_PREV_COLMV_BASE == VDPU381_REG(170), "reg170 0x%x",
         VDPU381_REG_VP9_PREV_COLMV_BASE);
   CHECK(VDPU381_REG_VP9_PROB_WRITE_BASE == VDPU381_REG(172), "reg172 0x%x",
         VDPU381_REG_VP9_PROB_WRITE_BASE);

   /* 重复格：段 feature 八格、行距与平面大小、缩放、帧号、宽高、参考地址与
    * 参考 colmv 的前三格。 */
   for (unsigned seg = 0; seg < VDPU381_VP9_SEG_COUNT; seg++) {
      CHECK(VDPU381_VP9_SEG_REG(seg) == VDPU381_REG(67u + seg),
            "seg %u: reg 0x%x, expected reg%u", seg, VDPU381_VP9_SEG_REG(seg),
            67u + seg);
   }
   for (unsigned ref = 0; ref < 3u; ref++) {
      CHECK(VDPU381_VP9_REF_STRIDE_Y_REG(ref) == VDPU381_REG(79u + ref * 2u),
            "ref %u y stride: reg 0x%x", ref, VDPU381_VP9_REF_STRIDE_Y_REG(ref));
      CHECK(VDPU381_VP9_REF_STRIDE_UV_REG(ref) == VDPU381_REG(80u + ref * 2u),
            "ref %u uv stride: reg 0x%x", ref,
            VDPU381_VP9_REF_STRIDE_UV_REG(ref));
      CHECK(VDPU381_VP9_REF_Y_SIZE_REG(ref) == VDPU381_REG(85u + ref),
            "ref %u y size: reg 0x%x", ref, VDPU381_VP9_REF_Y_SIZE_REG(ref));
      CHECK(VDPU381_VP9_REF_SCALE_HOR_REG(ref) == VDPU381_REG(88u + ref * 2u),
            "ref %u hor scale: reg 0x%x", ref,
            VDPU381_VP9_REF_SCALE_HOR_REG(ref));
      CHECK(VDPU381_VP9_REF_SCALE_VER_REG(ref) == VDPU381_REG(89u + ref * 2u),
            "ref %u ver scale: reg 0x%x", ref,
            VDPU381_VP9_REF_SCALE_VER_REG(ref));
      CHECK(VDPU381_VP9_REF_FRAME_NUM_REG(ref) == VDPU381_REG(95u + ref),
            "ref %u frame num: reg 0x%x", ref,
            VDPU381_VP9_REF_FRAME_NUM_REG(ref));
      CHECK(VDPU381_VP9_REF_WIDTH_REG(ref) == VDPU381_REG(106u + ref * 2u),
            "ref %u width: reg 0x%x", ref, VDPU381_VP9_REF_WIDTH_REG(ref));
      CHECK(VDPU381_VP9_REF_HEIGHT_REG(ref) == VDPU381_REG(107u + ref * 2u),
            "ref %u height: reg 0x%x", ref, VDPU381_VP9_REF_HEIGHT_REG(ref));
      CHECK(VDPU381_VP9_REF_ADDR_REG(ref) == VDPU381_REG(164u + ref),
            "ref %u addr: reg 0x%x", ref, VDPU381_VP9_REF_ADDR_REG(ref));
      CHECK(VDPU381_VP9_REF_COLMV_ADDR_REG(ref) == VDPU381_REG(181u + ref),
            "ref %u colmv addr: reg 0x%x", ref,
            VDPU381_VP9_REF_COLMV_ADDR_REG(ref));
   }

   /* 头尾两格的偏移与手算对照。 */
   CHECK(VDPU381_VP9_SEG_REG(7) == 0x128u, "seg 7 reg 0x%x",
         VDPU381_VP9_SEG_REG(7));
   CHECK(VDPU381_VP9_REF_STRIDE_UV_REG(2) == 0x150u, "uv stride 2 reg 0x%x",
         VDPU381_VP9_REF_STRIDE_UV_REG(2));
   CHECK(VDPU381_VP9_REF_SCALE_VER_REG(2) == 0x174u, "ver scale 2 reg 0x%x",
         VDPU381_VP9_REF_SCALE_VER_REG(2));
   CHECK(VDPU381_VP9_REF_HEIGHT_REG(2) == 0x1BCu, "height 2 reg 0x%x",
         VDPU381_VP9_REF_HEIGHT_REG(2));
   CHECK(VDPU381_VP9_REF_COLMV_ADDR_REG(2) == 0x2DCu, "colmv addr 2 reg 0x%x",
         VDPU381_VP9_REF_COLMV_ADDR_REG(2));
}

/* 把 VP9 各字段的已知取值拼成寄存器字，与手算对照。公共段的取值照 MPP 的
 * VP9 写表步骤（dec_mode 2、colmv 压缩、等待复位、块门控、IDR 位与超时模
 * 式），参数段的取值按字段的位宽手算。 */
static void
test_pack_words (void)
{
   uint32_t w;
   uint32_t seg;

   /* reg009 = 2 是 VP9 的格式号。 */
   w = vdpu381_field_pack(2u, VDPU381_REG009_DEC_MODE_SHIFT,
                          VDPU381_REG009_DEC_MODE_WIDTH);
   CHECK(w == 0x00000002u, "reg009 vp9 mode 0x%x", w);

   /* reg012：colmv 压缩与等待复位为 1，fbc 为 0。 */
   w = vdpu381_field_pack(1u, VDPU381_REG012_COLMV_COMPRESS_EN_SHIFT,
                          VDPU381_REG012_COLMV_COMPRESS_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG012_WAIT_RESET_EN_SHIFT,
                          VDPU381_REG012_WAIT_RESET_EN_WIDTH);
   CHECK(w == 0x00000082u, "reg012 0x%x", w);

   /* reg013：关键帧位与超时模式。 */
   w = vdpu381_field_pack(1u, VDPU381_REG013_CUR_PIC_IS_IDR_SHIFT,
                          VDPU381_REG013_CUR_PIC_IS_IDR_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG013_TIMEOUT_MODE_SHIFT,
                          VDPU381_REG013_TIMEOUT_MODE_WIDTH);
   CHECK(w == 0x01000001u, "reg013 0x%x", w);

   /* reg026：RK3588 的块门控与寄存器门控。 */
   w = vdpu381_field_pack(0xFFFEFu, VDPU381_REG026_BLOCK_GATING_SHIFT,
                          VDPU381_REG026_BLOCK_GATING_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG026_REG_CFG_GATING_EN_SHIFT,
                          VDPU381_REG026_REG_CFG_GATING_EN_WIDTH);
   CHECK(w == 0x800FFFEFu, "reg026 0x%x", w);

   /* reg028：写回上下文 1、读上下文 2。 */
   w = vdpu381_field_pack(1u, VDPU381_REG028_VP9_PROB_WRITE_IDX_SHIFT,
                          VDPU381_REG028_VP9_PROB_WRITE_IDX_WIDTH) |
       vdpu381_field_pack(2u, VDPU381_REG028_VP9_PROB_READ_IDX_SHIFT,
                          VDPU381_REG028_VP9_PROB_READ_IDX_WIDTH);
   CHECK(w == 0x00000021u, "reg028 0x%x", w);

   /* reg067：一个段的全套 feature。 */
   w = vdpu381_field_pack(1u, VDPU381_REG067_VP9_SEG_ABS_DELTA_SHIFT,
                          VDPU381_REG067_VP9_SEG_ABS_DELTA_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG067_VP9_SEG_Q_EN_SHIFT,
                          VDPU381_REG067_VP9_SEG_Q_EN_WIDTH) |
       vdpu381_field_pack(0x123u, VDPU381_REG067_VP9_SEG_Q_DELTA_SHIFT,
                          VDPU381_REG067_VP9_SEG_Q_DELTA_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG067_VP9_SEG_LF_EN_SHIFT,
                          VDPU381_REG067_VP9_SEG_LF_EN_WIDTH) |
       vdpu381_field_pack(0x5Au, VDPU381_REG067_VP9_SEG_LF_DELTA_SHIFT,
                          VDPU381_REG067_VP9_SEG_LF_DELTA_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG067_VP9_SEG_REF_EN_SHIFT,
                          VDPU381_REG067_VP9_SEG_REF_EN_WIDTH) |
       vdpu381_field_pack(2u, VDPU381_REG067_VP9_SEG_REF_IDX_SHIFT,
                          VDPU381_REG067_VP9_SEG_REF_IDX_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG067_VP9_SEG_SKIP_EN_SHIFT,
                          VDPU381_REG067_VP9_SEG_SKIP_EN_WIDTH);
   CHECK(w == 0x006DAC8Fu, "reg067 0x%x", w);

   seg = vdpu381_field_pack(1u, VDPU381_REG067_VP9_SEG_SKIP_EN_SHIFT,
                            VDPU381_REG067_VP9_SEG_SKIP_EN_WIDTH);
   CHECK(seg == 0x00400000u, "seg skip bit 0x%x", seg);

   /* reg075：两套模式偏移加五个标志。 */
   w = vdpu381_field_pack(0x1555u, VDPU381_REG075_VP9_MODE_DELTAS_SHIFT,
                          VDPU381_REG075_VP9_MODE_DELTAS_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG075_VP9_SEG_UPDATE_SHIFT,
                          VDPU381_REG075_VP9_SEG_UPDATE_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG075_VP9_SEG_EN_LAST_SHIFT,
                          VDPU381_REG075_VP9_SEG_EN_LAST_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG075_VP9_SHOW_LAST_SHIFT,
                          VDPU381_REG075_VP9_SHOW_LAST_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT,
                          VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG075_VP9_SIZE_MATCH_SHIFT,
                          VDPU381_REG075_VP9_SIZE_MATCH_WIDTH);
   CHECK(w == 0x000F9555u, "reg075 0x%x", w);

   /* reg076：变换模式 TX_MODE_SELECT（4）、参考方式选择（2）。 */
   w = vdpu381_field_pack(4u, VDPU381_REG076_VP9_TX_MODE_SHIFT,
                          VDPU381_REG076_VP9_TX_MODE_WIDTH) |
       vdpu381_field_pack(2u, VDPU381_REG076_VP9_REF_MODE_SHIFT,
                          VDPU381_REG076_VP9_REF_MODE_WIDTH);
   CHECK(w == 0x00000014u, "reg076 0x%x", w);

   /* reg078：压缩头之后的长度；超宽的值只取低 24 位。 */
   w = vdpu381_field_pack(0x123456u, VDPU381_REG078_VP9_DATA_SIZE_SHIFT,
                          VDPU381_REG078_VP9_DATA_SIZE_WIDTH);
   CHECK(w == 0x00123456u, "reg078 0x%x", w);
   w = vdpu381_field_pack(0x1234567u, VDPU381_REG078_VP9_DATA_SIZE_SHIFT,
                          VDPU381_REG078_VP9_DATA_SIZE_WIDTH);
   CHECK(w == 0x00234567u, "reg078 truncated 0x%x", w);

   /* reg079、reg085：行距 16 位与亮度平面大小 28 位（16 字节一格）。 */
   w = vdpu381_field_pack(0x40u, VDPU381_REG079_VP9_REF_STRIDE_SHIFT,
                          VDPU381_REG079_VP9_REF_STRIDE_WIDTH);
   CHECK(w == 0x00000040u, "reg079 0x%x", w);
   w = vdpu381_field_pack(0x1E848u, VDPU381_REG085_VP9_REF_Y_SIZE_SHIFT,
                          VDPU381_REG085_VP9_REF_Y_SIZE_WIDTH);
   CHECK(w == 0x0001E848u, "reg085 0x%x", w);

   /* reg088：缩放值 16 位，17 位的值截掉高位。 */
   w = vdpu381_field_pack(0x8000u, VDPU381_REG088_VP9_REF_SCALE_SHIFT,
                          VDPU381_REG088_VP9_REF_SCALE_WIDTH);
   CHECK(w == 0x00008000u, "reg088 0x%x", w);
   w = vdpu381_field_pack(0x10000u, VDPU381_REG088_VP9_REF_SCALE_SHIFT,
                          VDPU381_REG088_VP9_REF_SCALE_WIDTH);
   CHECK(w == 0x00000000u, "reg088 truncated 0x%x", w);

   /* reg094：四个 7 位补码偏移。 */
   w = vdpu381_field_pack(0x7Fu, 7u * 0u, 7u) |
       vdpu381_field_pack(0x01u, 7u * 1u, 7u) |
       vdpu381_field_pack(0x40u, 7u * 2u, 7u) |
       vdpu381_field_pack(0x3Fu, 7u * 3u, 7u);
   CHECK(w == 0x07F000FFu, "reg094 0x%x", w);
   w = vdpu381_field_pack(0x7Fu, VDPU381_REG094_VP9_REF_DELTAS_SHIFT,
                          VDPU381_REG094_VP9_REF_DELTAS_WIDTH);
   CHECK(w == 0x0000007Fu, "reg094 all 0x%x", w);

   /* reg103：十二个开关全 1 在位 20～31；只开更新与写回是两个单独的位。 */
   w = vdpu381_field_pack(1u, VDPU381_REG103_VP9_UPDATE_EN_SHIFT,
                          VDPU381_REG103_VP9_UPDATE_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_REFRESH_EN_SHIFT,
                          VDPU381_REG103_VP9_REFRESH_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_SAVE_EN_SHIFT,
                          VDPU381_REG103_VP9_SAVE_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_INTRA_ONLY_SHIFT,
                          VDPU381_REG103_VP9_INTRA_ONLY_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_TX_MODE_REFRESH_EN_SHIFT,
                          VDPU381_REG103_VP9_TX_MODE_REFRESH_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_REF_MODE_REFRESH_EN_SHIFT,
                          VDPU381_REG103_VP9_REF_MODE_REFRESH_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_SINGLE_REF_REFRESH_EN_SHIFT,
                          VDPU381_REG103_VP9_SINGLE_REF_REFRESH_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_COMP_REF_REFRESH_EN_SHIFT,
                          VDPU381_REG103_VP9_COMP_REF_REFRESH_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_INTERP_REFRESH_EN_SHIFT,
                          VDPU381_REG103_VP9_INTERP_REFRESH_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_HIGH_PREC_MV_SHIFT,
                          VDPU381_REG103_VP9_HIGH_PREC_MV_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT,
                          VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_INTER_COEF_REFRESH_EN_SHIFT,
                          VDPU381_REG103_VP9_INTER_COEF_REFRESH_EN_WIDTH);
   CHECK(w == 0xFFF00000u, "reg103 0x%x", w);

   w = vdpu381_field_pack(1u, VDPU381_REG103_VP9_UPDATE_EN_SHIFT,
                          VDPU381_REG103_VP9_UPDATE_EN_WIDTH) |
       vdpu381_field_pack(1u, VDPU381_REG103_VP9_SAVE_EN_SHIFT,
                          VDPU381_REG103_VP9_SAVE_EN_WIDTH);
   CHECK(w == 0x00500000u, "reg103 update+save 0x%x", w);

   /* reg106、reg107：上一帧的宽高。 */
   w = vdpu381_field_pack(1920u, VDPU381_REG106_VP9_REF_WIDTH_SHIFT,
                          VDPU381_REG106_VP9_REF_WIDTH_WIDTH);
   CHECK(w == 0x00000780u, "reg106 0x%x", w);
   w = vdpu381_field_pack(1080u, VDPU381_REG107_VP9_REF_HEIGHT_SHIFT,
                          VDPU381_REG107_VP9_REF_HEIGHT_WIDTH);
   CHECK(w == 0x00000438u, "reg107 0x%x", w);
}

/* 带地址标志的集合恰是第 30 行的 44 个：128～142、160、162、164～172、
 * 180～197；集合之外的地址段偏移与其余四段都是普通值。 */
static void
test_addr_regs (void)
{
   uint32_t count = 0u;

   for (uint32_t n = 128u; n <= 197u; n++) {
      uint32_t reg = VDPU381_REG(n);
      uint32_t expect =
         ((n >= 128u && n <= 142u) || n == 160u || n == 162u ||
          (n >= 164u && n <= 172u) || (n >= 180u && n <= 197u)) ? 1u : 0u;

      CHECK(vdpu381_vp9_reg_is_addr(reg) == expect,
            "reg%u (0x%x): addr %u, expected %u", n, reg,
            vdpu381_vp9_reg_is_addr(reg), expect);
      count += vdpu381_vp9_reg_is_addr(reg);
   }
   CHECK(count == 44u, "address registers %u, expected 44", count);

   /* 集合外的几个：其余四段与地址段的保留格。 */
   CHECK(vdpu381_vp9_reg_is_addr(0x020u) == 0u, "reg008 is an address");
   CHECK(vdpu381_vp9_reg_is_addr(0x100u) == 0u, "reg064 is an address");
   CHECK(vdpu381_vp9_reg_is_addr(0x23Cu) == 0u, "reg143 is an address");
   CHECK(vdpu381_vp9_reg_is_addr(0x284u) == 0u, "reg161 is an address");
   CHECK(vdpu381_vp9_reg_is_addr(0x28Cu) == 0u, "reg163 is an address");
   CHECK(vdpu381_vp9_reg_is_addr(0x2B4u) == 0u, "reg173 is an address");
   CHECK(vdpu381_vp9_reg_is_addr(0x320u) == 0u, "reg200 is an address");
   CHECK(vdpu381_vp9_reg_is_addr(0x454u) == 0u, "reg277 is an address");
}

/*
 * 布局（vcodec_vp9_layout.c）的用例。行缓冲与 colmv 用与 H.264 共用的公共
 * 算式，1920×1080 与 4096×2304 的行缓冲总量与 vcodec_layout_test 的手算值
 * 相同，可互为对照。
 */

/* 算一份布局并检查成功。 */
static VCODEC_VP9_LAYOUT
layout_ok (uint32_t Width, uint32_t Height, uint32_t BitDepth, uint32_t Stride,
           uint32_t HeightAligned, uint32_t StreamLength)
{
   VCODEC_VP9_LAYOUT   L;
   VCODEC_LAYOUT_ERROR E;

   memset(&L, 0, sizeof(L));
   CHECK(vcodec_vp9_layout(Width, Height, BitDepth, Stride, HeightAligned,
                           StreamLength, &L, &E) == VCODEC_VP9_LAYOUT_OK,
         "%ux%u depth %u stride %u height %u: rejected with %s (field %s, "
         "value %u)", Width, Height, BitDepth, Stride, HeightAligned,
         vcodec_vp9_layout_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_VP9_LAYOUT_OK, "out code %u", E.Code);
   return L;
}

/* 检查输出表面的七个数：字节宽、行距与 16 字节格数、对齐高度、亮度与色度
 * 平面的大小与起点。 */
static void
check_surface (const char *Name, const VCODEC_VP9_LAYOUT *L,
               uint32_t ByteWidth, uint32_t Stride, uint32_t HeightAligned,
               uint64_t ChromaSize)
{
   CHECK(L->ByteWidth == ByteWidth, "%s: byte width %u", Name,
         L->ByteWidth);
   CHECK(L->Stride == Stride, "%s: stride %u", Name, L->Stride);
   CHECK(L->StrideUnits == Stride / 16u, "%s: stride units %u", Name,
         L->StrideUnits);
   CHECK(L->HeightAligned == HeightAligned, "%s: height %u", Name,
         L->HeightAligned);
   CHECK(L->YSize == (uint64_t)Stride * HeightAligned, "%s: y size %llu",
         Name, (unsigned long long)L->YSize);
   CHECK(L->YSizeUnits == (uint32_t)(L->YSize / 16u), "%s: y units %u", Name,
         L->YSizeUnits);
   CHECK(L->ChromaOffset == L->YSize, "%s: chroma offset %llu", Name,
         (unsigned long long)L->ChromaOffset);
   CHECK(L->ChromaSize == ChromaSize, "%s: chroma size %llu", Name,
         (unsigned long long)L->ChromaSize);
   CHECK(L->SurfaceSize == L->YSize + ChromaSize, "%s: surface size %llu",
         Name, (unsigned long long)L->SurfaceSize);
}

/* 检查一块行缓冲的总量与每类 64 字节对齐、偏移累加。 */
static void
check_rcb (const char *Name, const VCODEC_VP9_LAYOUT *L, uint64_t Total)
{
   uint32_t Offset = 0u;
   uint32_t i;

   for (i = 0u; i < VCODEC_RCB_COUNT; i++) {
      CHECK(L->Rcb[i].Size % 64u == 0u, "%s: class %u size %u not aligned",
            Name, i, L->Rcb[i].Size);
      CHECK(L->Rcb[i].Offset == Offset, "%s: class %u offset %u, expected %u",
            Name, i, L->Rcb[i].Offset, Offset);
      Offset += L->Rcb[i].Size;
   }
   CHECK(L->RcbSize == Total, "%s: rcb %llu, expected %llu", Name,
         (unsigned long long)L->RcbSize, (unsigned long long)Total);
}

/* 检查 colmv 与段图块：大小、段图按 4 KiB 对齐、colmv 按 128 字节对齐。 */
static void
check_blocks (const char *Name, const VCODEC_VP9_LAYOUT *L, uint64_t Colmv,
              uint32_t SegMapBlock, uint32_t SegMapTotal)
{
   CHECK(L->ColmvSize == Colmv, "%s: colmv %llu, expected %llu", Name,
         (unsigned long long)L->ColmvSize, (unsigned long long)Colmv);
   CHECK(L->ColmvSize % 128u == 0u, "%s: colmv %llu not 128-aligned", Name,
         (unsigned long long)L->ColmvSize);
   CHECK(L->SegMapBlockSize == SegMapBlock, "%s: segmap block %u, expected %u",
         Name, L->SegMapBlockSize, SegMapBlock);
   CHECK(L->SegMapBlockSize % 4096u == 0u, "%s: segmap %u not 4 KiB aligned",
         Name, L->SegMapBlockSize);
   CHECK(L->SegMapSize == SegMapTotal, "%s: segmap total %u, expected %u",
         Name, L->SegMapSize, SegMapTotal);
   CHECK(L->CtxSize == VCODEC_VP9_CTX_SIZE, "%s: ctx size %u", Name,
         L->CtxSize);
   CHECK(L->PerFrameSize == VCODEC_VP9_PERFRAME_SIZE, "%s: perframe %u", Name,
         L->PerFrameSize);
}

/* 宽高各档：尺寸界两端的 64×64 与 8192×4352、中间各档。 */
static void
test_layout_sizes (void)
{
   VCODEC_VP9_LAYOUT L;

   L = layout_ok(64u, 64u, 8u, 64u, 64u, 0u);
   check_surface("64x64", &L, 64u, 64u, 64u, 2048u);
   check_blocks("64x64", &L, 1152u, 4096u, 8192u);
   check_rcb("64x64", &L, 8064u);
   CHECK(L.StreamSize == 128u, "64x64 stream %llu",
         (unsigned long long)L.StreamSize);

   L = layout_ok(65u, 64u, 8u, 128u, 64u, 0u);
   check_surface("65x64", &L, 65u, 128u, 64u, 4096u);
   check_blocks("65x64", &L, 2176u, 4096u, 8192u);
   check_rcb("65x64", &L, 11584u);

   L = layout_ok(320u, 240u, 8u, 320u, 256u, 1000u);
   check_surface("320x240", &L, 320u, 320u, 256u, 40960u);
   check_blocks("320x240", &L, 20608u, 4096u, 8192u);
   check_rcb("320x240", &L, 35776u);
   CHECK(L.StreamSize == 1136u, "320x240 stream %llu",
         (unsigned long long)L.StreamSize);

   L = layout_ok(1280u, 720u, 8u, 1280u, 768u, 0u);
   check_surface("1280x720", &L, 1280u, 1280u, 768u, 491520u);
   check_blocks("1280x720", &L, 246144u, 8192u, 16384u);
   check_rcb("1280x720", &L, 124928u);

   L = layout_ok(1920u, 1080u, 8u, 1920u, 1088u, 0u);
   check_surface("1920x1080", &L, 1920u, 1920u, 1088u, 1044480u);
   check_blocks("1920x1080", &L, 522880u, 16384u, 32768u);
   check_rcb("1920x1080", &L, 182848u);

   L = layout_ok(4096u, 2304u, 8u, 4096u, 2304u, 0u);
   check_surface("4096x2304", &L, 4096u, 4096u, 2304u, 4718592u);
   check_blocks("4096x2304", &L, 2361600u, 73728u, 147456u);
   check_rcb("4096x2304", &L, 388864u);

   L = layout_ok(8192u, 4352u, 8u, 8192u, 4352u, 0u);
   check_surface("8192x4352", &L, 8192u, 8192u, 4352u, 17825792u);
   check_blocks("8192x4352", &L, 8921600u, 278528u, 557056u);
   check_rcb("8192x4352", &L, 759552u);
}

/* 10 位：字节宽是 ceil(宽 × 10 / 8)，行距的下界跟着字节宽走。 */
static void
test_layout_10bit (void)
{
   VCODEC_VP9_LAYOUT L;

   /* 320 宽的字节宽恰为整数（400），行距下界是 align(400, 64) = 448。 */
   L = layout_ok(320u, 240u, 10u, 448u, 256u, 0u);
   check_surface("320x240 10bit", &L, 400u, 448u, 256u, 57344u);

   /* 宽 % 8 为 1、3、5 的三档，字节宽有余数：65、67、69。 */
   L = layout_ok(65u, 64u, 10u, 128u, 64u, 0u);
   check_surface("65x64 10bit", &L, 82u, 128u, 64u, 4096u);

   L = layout_ok(67u, 64u, 10u, 128u, 64u, 0u);
   check_surface("67x64 10bit", &L, 84u, 128u, 64u, 4096u);

   L = layout_ok(69u, 64u, 10u, 128u, 64u, 0u);
   check_surface("69x64 10bit", &L, 87u, 128u, 64u, 4096u);

   /* 8192 宽是 10 位字节宽的上界。 */
   L = layout_ok(8192u, 64u, 10u, 10240u, 64u, 0u);
   check_surface("8192x64 10bit", &L, 10240u, 10240u, 64u, 327680u);
}

/* 码流长度：按 16 字节对齐再加 0x80。 */
static void
test_layout_stream (void)
{
   VCODEC_VP9_LAYOUT L;

   L = layout_ok(320u, 240u, 8u, 320u, 256u, 0u);
   CHECK(L.StreamSize == 128u, "stream 0 %llu",
         (unsigned long long)L.StreamSize);
   L = layout_ok(320u, 240u, 8u, 320u, 256u, 16u);
   CHECK(L.StreamSize == 144u, "stream 16 %llu",
         (unsigned long long)L.StreamSize);
   L = layout_ok(320u, 240u, 8u, 320u, 256u, 17u);
   CHECK(L.StreamSize == 160u, "stream 17 %llu",
         (unsigned long long)L.StreamSize);
   L = layout_ok(320u, 240u, 8u, 320u, 256u, 240u);
   CHECK(L.StreamSize == 368u, "stream 240 %llu",
         (unsigned long long)L.StreamSize);

   /* Out 可省：只做核对也返回 OK。 */
   CHECK(vcodec_vp9_layout(320u, 240u, 8u, 320u, 256u, 0u, NULL,
                           NULL) == VCODEC_VP9_LAYOUT_OK, "out null");
}

/* 概率内存的定长算式：缺省表与四个帧上下文的格与起点、每帧块的差分表与
 * 计数区。 */
static void
test_layout_constants (void)
{
   CHECK(VCODEC_VP9_PROB_SLOT_SIZE == 8192u, "prob slot %u",
         VCODEC_VP9_PROB_SLOT_SIZE);
   CHECK(VCODEC_VP9_CTX_OFFSET(0u) == 8192u, "ctx 0 offset %u",
         VCODEC_VP9_CTX_OFFSET(0u));
   CHECK(VCODEC_VP9_CTX_OFFSET(1u) == 16384u, "ctx 1 offset %u",
         VCODEC_VP9_CTX_OFFSET(1u));
   CHECK(VCODEC_VP9_CTX_OFFSET(2u) == 24576u, "ctx 2 offset %u",
         VCODEC_VP9_CTX_OFFSET(2u));
   CHECK(VCODEC_VP9_CTX_OFFSET(3u) == 32768u, "ctx 3 offset %u",
         VCODEC_VP9_CTX_OFFSET(3u));
   /* 全 0 段图区在五格之后：8192×4352 是 128×68 个超块，每个 32 字节共
    * 278528 字节，恰是 4 KiB 的 68 倍；上下文块 40960 + 278528 = 319488。 */
   CHECK(VCODEC_VP9_ZERO_SEGMAP_OFFSET == 40960u, "zero segmap offset %u",
         VCODEC_VP9_ZERO_SEGMAP_OFFSET);
   CHECK(VCODEC_VP9_ZERO_SEGMAP_SIZE == 278528u, "zero segmap size %u",
         VCODEC_VP9_ZERO_SEGMAP_SIZE);
   CHECK(VCODEC_VP9_CTX_SIZE == 319488u, "ctx size %u", VCODEC_VP9_CTX_SIZE);
   /* 全 0 区装得下库尺寸上限的一块段图（布局层按同一算式给段图块）。 */
   {
      VCODEC_VP9_LAYOUT L;

      CHECK(vcodec_vp9_layout(VCODEC_VP9_MAX_WIDTH, VCODEC_VP9_MAX_HEIGHT,
                              VCODEC_VP9_BIT_DEPTH_8, VCODEC_VP9_MAX_WIDTH,
                              VCODEC_VP9_MAX_HEIGHT, 0u, &L, NULL) ==
               VCODEC_VP9_LAYOUT_OK, "8192x4352 layout rejected");
      CHECK(L.SegMapBlockSize == VCODEC_VP9_ZERO_SEGMAP_SIZE,
            "max segmap block %u, zero area %u", L.SegMapBlockSize,
            VCODEC_VP9_ZERO_SEGMAP_SIZE);
   }
   CHECK(VCODEC_VP9_DELTA_SIZE == 8192u, "delta size %u",
         VCODEC_VP9_DELTA_SIZE);
   CHECK(VCODEC_VP9_COUNT_OFFSET == 8192u, "count offset %u",
         VCODEC_VP9_COUNT_OFFSET);
   CHECK(VCODEC_VP9_COUNT_SIZE == 16384u, "count size %u",
         VCODEC_VP9_COUNT_SIZE);
   CHECK(VCODEC_VP9_PERFRAME_SIZE == 24576u, "perframe size %u",
         VCODEC_VP9_PERFRAME_SIZE);
   CHECK(VCODEC_VP9_SEGMAP_COUNT == 2u, "segmap count %u",
         VCODEC_VP9_SEGMAP_COUNT);
}

/* 检查一个拒绝：返回码、字段名与取值。 */
static void
check_reject (const char *Name, uint32_t Width, uint32_t Height,
              uint32_t BitDepth, uint32_t Stride, uint32_t HeightAligned,
              uint32_t Code, const char *Field, uint32_t Value)
{
   VCODEC_VP9_LAYOUT   L;
   VCODEC_LAYOUT_ERROR E;
   uint32_t            Got;

   memset(&L, 0, sizeof(L));
   memset(&E, 0, sizeof(E));
   Got = vcodec_vp9_layout(Width, Height, BitDepth, Stride, HeightAligned,
                           0u, &L, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_vp9_layout_reason_name(Got), Code,
         vcodec_vp9_layout_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)", Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
}

static void
test_layout_reject (void)
{
   check_reject("width 63", 63u, 64u, 8u, 64u, 64u,
                VCODEC_VP9_LAYOUT_REJ_SIZE_MIN, "width", 63u);
   check_reject("height 63", 64u, 63u, 8u, 64u, 64u,
                VCODEC_VP9_LAYOUT_REJ_SIZE_MIN, "height", 63u);
   check_reject("width 8193", 8193u, 64u, 8u, 8256u, 64u,
                VCODEC_VP9_LAYOUT_REJ_SIZE_MAX, "width", 8193u);
   check_reject("height 4353", 64u, 4353u, 8u, 64u, 4416u,
                VCODEC_VP9_LAYOUT_REJ_SIZE_MAX, "height", 4353u);
   check_reject("depth 0", 320u, 240u, 0u, 320u, 256u,
                VCODEC_VP9_LAYOUT_REJ_BIT_DEPTH, "bit_depth", 0u);
   check_reject("depth 12", 320u, 240u, 12u, 320u, 256u,
                VCODEC_VP9_LAYOUT_REJ_BIT_DEPTH, "bit_depth", 12u);
   check_reject("stride 100", 320u, 240u, 8u, 100u, 256u,
                VCODEC_VP9_LAYOUT_REJ_STRIDE, "stride", 100u);
   check_reject("stride small", 65u, 64u, 8u, 16u, 64u,
                VCODEC_VP9_LAYOUT_REJ_STRIDE_SMALL, "stride", 16u);
   check_reject("stride small 10bit", 320u, 240u, 10u, 416u, 256u,
                VCODEC_VP9_LAYOUT_REJ_STRIDE_SMALL, "stride", 416u);
   check_reject("height 240", 320u, 240u, 8u, 320u, 240u,
                VCODEC_VP9_LAYOUT_REJ_HEIGHT_ALIGN, "aligned_height", 240u);
   check_reject("height small", 1280u, 720u, 8u, 1280u, 704u,
                VCODEC_VP9_LAYOUT_REJ_HEIGHT_SMALL, "aligned_height", 704u);

   /* 寄存器字段的上界：行距 / 16 写 reg018、reg019 的 16 位，亮度平面 / 16
    * 写 reg020 的 28 位。行距 16 × 0x10000 超出前者；行距 16 × 0xFFFF、对齐
    * 高度 4352 时亮度平面 / 16 = 0xFFFF × 4352，超出后者。 */
   check_reject("stride 16x0x10000", 320u, 240u, 8u, 16u * 0x10000u, 256u,
                VCODEC_VP9_LAYOUT_REJ_STRIDE, "stride", 16u * 0x10000u);
   check_reject("ysize 2^28", 8192u, 4352u, 8u, 16u * 0xFFFFu, 4352u,
                VCODEC_VP9_LAYOUT_REJ_HEIGHT_ALIGN, "aligned_height", 4352u);

   /* 原因码的短名。 */
   CHECK(strcmp(vcodec_vp9_layout_reason_name(VCODEC_VP9_LAYOUT_OK), "OK") == 0,
         "OK name");
   CHECK(strcmp(vcodec_vp9_layout_reason_name(VCODEC_VP9_LAYOUT_REJ_STRIDE_SMALL),
                "STRIDE_SMALL") == 0, "STRIDE_SMALL name");
   CHECK(strcmp(vcodec_vp9_layout_reason_name(VCODEC_VP9_LAYOUT_REJ_HEIGHT_SMALL),
                "HEIGHT_SMALL") == 0, "HEIGHT_SMALL name");
   CHECK(vcodec_vp9_layout_reason_name(VCODEC_VP9_LAYOUT_REJ_TOTAL)[0] == '?',
         "unknown name");
}

/*
 * 概率表（vcodec_vp9_probs.c）的用例。每张表按导入源 libvpx（BSD-3，标签
 * v1.17.0）的原表核对两件事：字节数是维数的乘积（系数表含第 0 频带第 3～5
 * 个上下文的补零），CRC32（多项式 0xEDB88320，初值与终值 0xFFFFFFFF）与
 * libvpx 原表相同；期望的 CRC32 由导入脚本从 libvpx 原表算出，逐表的来源
 * 与数值见 rk3588gpu-win/docs/video/decode-regs/vp9/reference.md。
 */

static uint32_t
crc32_bytes (const uint8_t *Data, size_t Size)
{
   uint32_t Crc = 0xFFFFFFFFu;
   size_t i;
   uint32_t b;

   for (i = 0; i < Size; i++) {
      Crc ^= Data[i];
      for (b = 0; b < 8u; b++)
         Crc = (Crc >> 1) ^ (0xEDB88320u & (0u - (Crc & 1u)));
   }
   return Crc ^ 0xFFFFFFFFu;
}

struct prob_table {
   const char *name;
   const void *data;
   size_t size;         /* 表的字节数（sizeof） */
   size_t expect_size;  /* 维数的乘积 */
   uint32_t crc;        /* libvpx 原表的 CRC32 */
};

static const struct prob_table prob_tables[] = {
   { "coef_probs_4x4", vcodec_vp9_coef_probs_4x4,
     sizeof(vcodec_vp9_coef_probs_4x4), 432u, 0xCA584F26u },
   { "coef_probs_8x8", vcodec_vp9_coef_probs_8x8,
     sizeof(vcodec_vp9_coef_probs_8x8), 432u, 0x8F958C5Fu },
   { "coef_probs_16x16", vcodec_vp9_coef_probs_16x16,
     sizeof(vcodec_vp9_coef_probs_16x16), 432u, 0xC4020131u },
   { "coef_probs_32x32", vcodec_vp9_coef_probs_32x32,
     sizeof(vcodec_vp9_coef_probs_32x32), 432u, 0x73978971u },
   { "kf_y_mode_probs", vcodec_vp9_kf_y_mode_probs,
     sizeof(vcodec_vp9_kf_y_mode_probs), 900u, 0x3AF89697u },
   { "kf_uv_mode_probs", vcodec_vp9_kf_uv_mode_probs,
     sizeof(vcodec_vp9_kf_uv_mode_probs), 90u, 0x0914178Du },
   { "kf_partition_probs", vcodec_vp9_kf_partition_probs,
     sizeof(vcodec_vp9_kf_partition_probs), 48u, 0x352F8EFFu },
   { "y_mode_probs", vcodec_vp9_y_mode_probs,
     sizeof(vcodec_vp9_y_mode_probs), 36u, 0x82DB1F28u },
   { "uv_mode_probs", vcodec_vp9_uv_mode_probs,
     sizeof(vcodec_vp9_uv_mode_probs), 90u, 0xF2C4C54Eu },
   { "partition_probs", vcodec_vp9_partition_probs,
     sizeof(vcodec_vp9_partition_probs), 48u, 0xF1AD3E8Du },
   { "inter_mode_probs", vcodec_vp9_inter_mode_probs,
     sizeof(vcodec_vp9_inter_mode_probs), 21u, 0x5EEB9CDDu },
   { "intra_inter_probs", vcodec_vp9_intra_inter_probs,
     sizeof(vcodec_vp9_intra_inter_probs), 4u, 0xC02A8299u },
   { "comp_inter_probs", vcodec_vp9_comp_inter_probs,
     sizeof(vcodec_vp9_comp_inter_probs), 5u, 0x9AF25C2Eu },
   { "comp_ref_probs", vcodec_vp9_comp_ref_probs,
     sizeof(vcodec_vp9_comp_ref_probs), 5u, 0xB41574E3u },
   { "single_ref_probs", vcodec_vp9_single_ref_probs,
     sizeof(vcodec_vp9_single_ref_probs), 10u, 0xA72C036Fu },
   { "interp_filter_probs", vcodec_vp9_interp_filter_probs,
     sizeof(vcodec_vp9_interp_filter_probs), 8u, 0xC9B19042u },
   { "skip_probs", vcodec_vp9_skip_probs,
     sizeof(vcodec_vp9_skip_probs), 3u, 0x23B19689u },
   { "tx_probs_32x32", vcodec_vp9_tx_probs_32x32,
     sizeof(vcodec_vp9_tx_probs_32x32), 6u, 0xE27C3AF3u },
   { "tx_probs_16x16", vcodec_vp9_tx_probs_16x16,
     sizeof(vcodec_vp9_tx_probs_16x16), 4u, 0xB77F7F84u },
   { "tx_probs_8x8", vcodec_vp9_tx_probs_8x8,
     sizeof(vcodec_vp9_tx_probs_8x8), 2u, 0xD89A9CE0u },
   { "mv_probs", &vcodec_vp9_mv_probs,
     sizeof(vcodec_vp9_mv_probs), 69u, 0xAAADBABAu },
};

static void
test_prob_tables (void)
{
   unsigned i;

   for (i = 0; i < sizeof(prob_tables) / sizeof(prob_tables[0]); i++) {
      const struct prob_table *t = &prob_tables[i];
      uint32_t got = crc32_bytes(t->data, t->size);

      CHECK(t->size == t->expect_size, "%s: size %u, expected %u",
            t->name, (unsigned)t->size, (unsigned)t->expect_size);
      CHECK(got == t->crc, "%s: crc 0x%08X, expected 0x%08X",
            t->name, got, t->crc);
   }
}

/*
 * 上下文块（vcodec_vp9_ctx.c）的用例。缺省表以 128 位（16 字节）为一行，
 * 段的起点见 vcodec_vp9.h 的 VCODEC_VP9_DEF_*；各段起点抽查的字节与按
 * 布局手算的值对照（手算过程在各用例注释），整表 CRC32 与
 * rk3588gpu-win/docs/video/decode-regs/vp9/reference.md 第 4 节相同。布局的段次序与行长
 * 同 MPP 缺省表写函数（hal_vp9d_com.c），导入表的行序同 libvpx 原表。
 */

/* 初始化一个上下文块并检查成功。 */
static void
ctx_init_ok (uint8_t *Buf, uint32_t Size)
{
   VCODEC_LAYOUT_ERROR E;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_ctx_init(Buf, Size, &E) == VCODEC_VP9_CTX_OK,
         "ctx_init size %u: rejected with %s (field %s, value %u)", Size,
         vcodec_vp9_ctx_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_VP9_CTX_OK, "ctx_init out code %u", E.Code);
}

/* 写出范围与清 0 范围：块外不动，缺省表 4864 字节之外（含四个帧上下文与
 * 全 0 段图区）全 0；两次初始化逐字节相同。 */
static void
test_ctx_init_range (void)
{
   static uint8_t Buf[VCODEC_VP9_CTX_SIZE + 16u];
   static uint8_t Again[VCODEC_VP9_CTX_SIZE];
   unsigned i;

   memset(Buf, 0xA5u, sizeof(Buf));
   memset(Again, 0x5Au, sizeof(Again));
   ctx_init_ok(Buf, VCODEC_VP9_CTX_SIZE);
   ctx_init_ok(Again, VCODEC_VP9_CTX_SIZE);

   /* 块外的哨兵原样：写表只访问 VCODEC_VP9_CTX_SIZE 字节。 */
   for (i = VCODEC_VP9_CTX_SIZE; i < sizeof(Buf); i++)
      CHECK(Buf[i] == 0xA5u, "byte %u beyond the block was written", i);

   /* 缺省表整表 4864 字节；表内数据结束在 2448，其后全 0。表尾与四个帧
    * 上下文（格 8192，起点 8192、16384、24576、32768）清 0。 */
   CHECK(VCODEC_VP9_DEF_PROB_SIZE == 4864u, "prob size %u",
         VCODEC_VP9_DEF_PROB_SIZE);
   for (i = VCODEC_VP9_DEF_PROB_SIZE; i < VCODEC_VP9_CTX_SIZE; i++) {
      if (Buf[i] != 0u)
         break;
   }
   CHECK(i == VCODEC_VP9_CTX_SIZE, "byte %u past the default table is not 0",
         i);

   /* 全 0 段图区（40960 起 278528 字节）在初始化前填了哨兵，初始化后逐字节
    * 为 0；缺省表不受它影响（与另一块的结果相同，见下）。 */
   for (i = VCODEC_VP9_ZERO_SEGMAP_OFFSET;
        i < VCODEC_VP9_ZERO_SEGMAP_OFFSET + VCODEC_VP9_ZERO_SEGMAP_SIZE; i++) {
      if (Buf[i] != 0u)
         break;
   }
   CHECK(i == VCODEC_VP9_ZERO_SEGMAP_OFFSET + VCODEC_VP9_ZERO_SEGMAP_SIZE,
         "zero segmap byte %u is not 0", i);

   /* 可重入：两次调用结果逐字节相同。 */
   CHECK(memcmp(Buf, Again, VCODEC_VP9_CTX_SIZE) == 0, "second call differs");
}

/* 各段起点的抽查字节与手算对照。手算过程：表从偏移 0 起，第 1 行组到 77
 * 字节补齐到 80，第 2 行组到 165 补齐到 176；系数每块 108 字节按 27 字节
 * 一段补到 32，帧内八块在 176 起每块 128，帧间八块在 1200 起；uv 模式十行
 * 每 3 行一段（27 字节补到 32），2224 起，第 9 行单独在 2224 + 96；运动
 * 矢量在 2352，联合 3 字节加两分量 33 字节 × 2，结束在 2421，2432 一行一
 * 个零字节，2448 起全 0。 */
static void
test_ctx_layout_spots (void)
{
   static uint8_t Buf[VCODEC_VP9_CTX_SIZE];

   ctx_init_ok(Buf, sizeof(Buf));

   /* 偏移 0：分割概率，16 个上下文各 3 个树节点，8×8 块的 4 行在前。
    * 手算：第 0 行取 vcodec_vp9_partition_probs[0] = {199, 122, 141}。 */
   CHECK(Buf[0] == 199u && Buf[1] == 122u && Buf[2] == 141u,
         "partition[0] = %u %u %u", Buf[0], Buf[1], Buf[2]);
   /* 偏移 45：最后一行取 vcodec_vp9_partition_probs[15]（64×64 组的最后一
    * 个上下文）= {10, 7, 6}。 */
   CHECK(Buf[45] == 10u && Buf[46] == 7u && Buf[47] == 6u,
         "partition[15] = %u %u %u", Buf[45], Buf[46], Buf[47]);

   /* 偏移 48：段预测概率槽 3 字节，偏移 51：段树概率槽 7 字节。手算：
    * 48 + 3 = 51，51 + 7 = 58，两槽无缺省值，写 0。 */
   {
      unsigned i;
      for (i = 48u; i < 58u; i++)
         CHECK(Buf[i] == 0u, "segment slot byte %u = %u", i, Buf[i]);
   }

   /* 偏移 58：skip 概率 3 个上下文。手算：段树槽到 57，skip 从 58 起，
    * 取 vcodec_vp9_skip_probs = {192, 128, 64}。 */
   CHECK(Buf[58] == 192u && Buf[59] == 128u && Buf[60] == 64u,
         "skip = %u %u %u", Buf[58], Buf[59], Buf[60]);

   /* 偏移 61：32×32 变换概率 2 个上下文各 3 个节点（61～66），偏移 67：
    * 16×16 各 2 个（67～70），偏移 71：8×8 各 1 个（71～72）。手算：
    * 58 + 3 = 61，61 + 6 = 67，67 + 4 = 71，71 + 2 = 73。 */
   CHECK(Buf[61] == 3u && Buf[62] == 136u && Buf[63] == 37u,
         "tx32[0] = %u %u %u", Buf[61], Buf[62], Buf[63]);
   CHECK(Buf[64] == 5u && Buf[65] == 52u && Buf[66] == 13u,
         "tx32[1] = %u %u %u", Buf[64], Buf[65], Buf[66]);
   CHECK(Buf[67] == 20u && Buf[68] == 152u, "tx16[0] = %u %u", Buf[67],
         Buf[68]);
   CHECK(Buf[69] == 15u && Buf[70] == 101u, "tx16[1] = %u %u", Buf[69],
         Buf[70]);
   CHECK(Buf[71] == 100u && Buf[72] == 66u, "tx8 = %u %u", Buf[71], Buf[72]);

   /* 偏移 73：帧内/帧间概率 4 个上下文（73～76），77～79 是补齐到行界 80
    * 的空隙，写 0。手算：73 + 4 = 77，下一行界 80。 */
   CHECK(Buf[73] == 9u && Buf[74] == 102u && Buf[75] == 187u &&
         Buf[76] == 225u, "intra_inter = %u %u %u %u", Buf[73], Buf[74],
         Buf[75], Buf[76]);
   CHECK(Buf[77] == 0u && Buf[78] == 0u && Buf[79] == 0u,
         "pad 77-79 = %u %u %u", Buf[77], Buf[78], Buf[79]);

   /* 偏移 80：y 模式概率 4 个块组各 9 个节点（80～115）。手算：第 0 组取
    * vcodec_vp9_y_mode_probs[0] 的前三节点 {65, 32, 18}，第 1 组从
    * 80 + 9 = 89 起。 */
   CHECK(Buf[80] == 65u && Buf[81] == 32u && Buf[82] == 18u,
         "y_mode[0][0..2] = %u %u %u", Buf[80], Buf[81], Buf[82]);
   CHECK(Buf[89] == 132u && Buf[90] == 68u && Buf[91] == 18u,
         "y_mode[1][0..2] = %u %u %u", Buf[89], Buf[90], Buf[91]);

   /* 偏移 116：复合运动 5 个上下文（116～120），偏移 121：复合参考
    * （121～125），偏移 126：单参考 5 × 2（126～135）。手算：
    * 80 + 36 = 116，116 + 5 = 121，121 + 5 = 126。 */
   CHECK(Buf[116] == 239u && Buf[120] == 41u, "comp_inter = %u..%u",
         Buf[116], Buf[120]);
   CHECK(Buf[121] == 50u && Buf[125] == 226u, "comp_ref = %u..%u", Buf[121],
         Buf[125]);
   CHECK(Buf[126] == 33u && Buf[127] == 16u && Buf[134] == 238u &&
         Buf[135] == 247u, "single_ref ends = %u %u %u %u", Buf[126],
         Buf[127], Buf[134], Buf[135]);

   /* 偏移 136：帧间模式 7 × 3（136～156），偏移 157：插值滤波 4 × 2
    * （157～164），165～175 是补齐到 176 的空隙。手算：126 + 10 = 136，
    * 136 + 21 = 157，157 + 8 = 165，下一行界 176。 */
   CHECK(Buf[136] == 2u && Buf[137] == 173u && Buf[138] == 34u,
         "inter_mode[0] = %u %u %u", Buf[136], Buf[137], Buf[138]);
   CHECK(Buf[157] == 235u && Buf[158] == 162u && Buf[159] == 36u &&
         Buf[160] == 255u, "interp[0..1] = %u %u %u %u", Buf[157], Buf[158],
         Buf[159], Buf[160]);
   {
      unsigned i;
      for (i = 165u; i < 176u; i++)
         CHECK(Buf[i] == 0u, "pad byte %u = %u", i, Buf[i]);
   }

   /* 偏移 176：系数第一块，4×4 变换亮度平面帧内。手算：块内数据按频带 ×
    * 上下文 × 三节点排，频带 0 上下文 0 是 vcodec_vp9_coef_probs_4x4
    * [0][0][0][0] = {195, 29, 183}；每 27 字节补到 32，第一段在 176～202，
    * 203～207 是补齐的 0，第二段从 176 + 32 = 208 起，是频带 1 上下文 3
    * 起的 9 个字节，[0][0][1][3][0] = 8。 */
   CHECK(Buf[176] == 195u && Buf[177] == 29u && Buf[178] == 183u,
         "coef 4x4 y intra band0 ctx0 = %u %u %u", Buf[176], Buf[177],
         Buf[178]);
   CHECK(Buf[203] == 0u && Buf[204] == 0u && Buf[207] == 0u,
         "coef chunk pad 203-207 = %u %u %u", Buf[203], Buf[204], Buf[207]);
   CHECK(Buf[208] == 8u && Buf[209] == 66u && Buf[210] == 114u,
         "coef 4x4 y intra band1 ctx3 = %u %u %u", Buf[208], Buf[209],
         Buf[210]);

   /* 偏移 304：第二块，4×4 色度平面帧内。手算：176 + 128 = 304，
    * [0] 是 vcodec_vp9_coef_probs_4x4[1][0][0][0][0] = 214。 */
   CHECK(Buf[304] == 214u && Buf[305] == 49u && Buf[306] == 220u,
         "coef 4x4 uv intra band0 ctx0 = %u %u %u", Buf[304], Buf[305],
         Buf[306]);
   /* 偏移 432：第三块，8×8 亮度帧内（176 + 2 × 128），
    * vcodec_vp9_coef_probs_8x8[0][0][0][0] = {125, 34, 187}。 */
   CHECK(Buf[432] == 125u && Buf[433] == 34u && Buf[434] == 187u,
         "coef 8x8 y intra band0 ctx0 = %u %u %u", Buf[432], Buf[433],
         Buf[434]);

   /* 偏移 1200：帧间系数八块的第一块，4×4 亮度。手算：帧内八块占
    * 8 × 128 = 1024，176 + 1024 = 1200，vcodec_vp9_coef_probs_4x4
    * [0][1][0][0] = {191, 107, 226}。 */
   CHECK(Buf[1200] == 191u && Buf[1201] == 107u && Buf[1202] == 226u,
         "coef 4x4 y inter band0 ctx0 = %u %u %u", Buf[1200], Buf[1201],
         Buf[1202]);

   /* 偏移 2224：uv 模式概率，每三行一段。手算：1200 + 1024 = 2224；第 0～
    * 2 行（dc、v、h）各 9 字节排在 2224～2250，2251～2255 补齐；第 3～5 行
    * （d45、d135、d117）从 2224 + 32 = 2256 起；第 9 行（tm）单独一段在
    * 2224 + 3 × 32 = 2320。 */
   CHECK(Buf[2224] == 120u && Buf[2225] == 7u && Buf[2226] == 76u,
         "uv_mode dc = %u %u %u", Buf[2224], Buf[2225], Buf[2226]);
   CHECK(Buf[2233] == 48u && Buf[2242] == 67u, "uv v@2233 %u h@2242 %u",
         Buf[2233], Buf[2242]);
   CHECK(Buf[2251] == 0u && Buf[2255] == 0u, "uv pad 2251/2255 = %u %u",
         Buf[2251], Buf[2255]);
   CHECK(Buf[2256] == 97u && Buf[2257] == 5u && Buf[2258] == 44u,
         "uv_mode d45 = %u %u %u", Buf[2256], Buf[2257], Buf[2258]);
   CHECK(Buf[2320] == 101u && Buf[2321] == 21u && Buf[2328] == 125u,
         "uv_mode tm = %u %u .. %u", Buf[2320], Buf[2321], Buf[2328]);

   /* 偏移 2352：运动矢量。手算：联合 3 个节点（2352～2354），之后同一字段
    * 两个分量相邻：符号 2355、2356；垂直类别树 2357～2366，水平 2367～
    * 2376；垂直高位逐位 2379～2388，水平 2389～2398；类别 0 小数位 2399
    * 起；小数位 2411 起；类别 0 高精度位 2417、2418；高精度位 2419、2420。
    * 2421～2431 补齐，2432 一行一个零字节，2448 起全 0。 */
   CHECK(Buf[2352] == 32u && Buf[2353] == 64u && Buf[2354] == 96u,
         "mv joint = %u %u %u", Buf[2352], Buf[2353], Buf[2354]);
   CHECK(Buf[2355] == 128u && Buf[2356] == 128u, "mv signs = %u %u",
         Buf[2355], Buf[2356]);
   CHECK(Buf[2357] == 224u && Buf[2358] == 144u, "mv v classes = %u %u",
         Buf[2357], Buf[2358]);
   CHECK(Buf[2367] == 216u && Buf[2368] == 128u, "mv h classes = %u %u",
         Buf[2367], Buf[2368]);
   CHECK(Buf[2379] == 136u && Buf[2389] == 136u, "mv bits = %u %u",
         Buf[2379], Buf[2389]);
   CHECK(Buf[2399] == 128u && Buf[2404] == 64u, "mv class0_fp v = %u..%u",
         Buf[2399], Buf[2404]);
   CHECK(Buf[2411] == 64u && Buf[2414] == 64u, "mv fp = %u %u", Buf[2411],
         Buf[2414]);
   CHECK(Buf[2417] == 160u && Buf[2418] == 160u, "mv class0_hp = %u %u",
         Buf[2417], Buf[2418]);
   CHECK(Buf[2419] == 128u && Buf[2420] == 128u, "mv hp = %u %u", Buf[2419],
         Buf[2420]);
   CHECK(Buf[2336] == 0u && Buf[2432] == 0u, "lone zero bytes = %u %u",
         Buf[2336], Buf[2432]);
   {
      unsigned i;
      for (i = VCODEC_VP9_DEF_WRITTEN_SIZE; i < 2500u; i++)
         CHECK(Buf[i] == 0u, "tail byte %u = %u", i, Buf[i]);
   }
}

/* 整表 CRC32：4864 字节（含段间空隙、两个孤立零字节与表尾的 0），多项式
 * 与初值终值同第 3 节的逐表核对；期望值写入 rk3588gpu-win/docs/video/decode-regs/vp9/
 * reference.md 第 4 节。 */
static void
test_ctx_crc (void)
{
   static uint8_t Buf[VCODEC_VP9_CTX_SIZE];
   uint32_t got;

   ctx_init_ok(Buf, sizeof(Buf));
   got = crc32_bytes(Buf, VCODEC_VP9_DEF_PROB_SIZE);
   CHECK(got == 0x1A1C9F0Cu, "default table crc 0x%08X, expected 0x1A1C9F0C",
         got);
}

/* 拒绝：Cpu 为空与容量不足，出参给字段名与取值；Err 可省。 */
static void
test_ctx_reject (void)
{
   static uint8_t Buf[VCODEC_VP9_CTX_SIZE];
   VCODEC_LAYOUT_ERROR E;
   uint32_t got;

   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_ctx_init(NULL, VCODEC_VP9_CTX_SIZE, &E);
   CHECK(got == VCODEC_VP9_CTX_REJ_POINTER, "null cpu: code %u (%s)", got,
         vcodec_vp9_ctx_reason_name(got));
   CHECK(E.Code == VCODEC_VP9_CTX_REJ_POINTER, "null cpu: out code %u",
         E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "cpu") == 0, "null cpu: field %s",
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "null cpu: value %u", E.Value);

   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_ctx_init(Buf, VCODEC_VP9_CTX_SIZE - 1u, &E);
   CHECK(got == VCODEC_VP9_CTX_REJ_SIZE, "size %u: code %u (%s)",
         VCODEC_VP9_CTX_SIZE - 1u, got, vcodec_vp9_ctx_reason_name(got));
   CHECK(E.Code == VCODEC_VP9_CTX_REJ_SIZE, "size: out code %u", E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "size") == 0, "size: field %s",
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == VCODEC_VP9_CTX_SIZE - 1u, "size: value %u", E.Value);

   /* 拒绝时不写块：哨兵原样。容量是旧布局的 40960 字节（只有缺省表与四个
    * 帧上下文、没有全 0 段图区）时同样拒绝，字段与取值写出原因。 */
   memset(Buf, 0xA5u, sizeof(Buf));
   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_ctx_init(Buf, 40960u, &E);
   CHECK(got == VCODEC_VP9_CTX_REJ_SIZE && Buf[0] == 0xA5u && Buf[40959] == 0xA5u,
         "size 40960: code %u, byte0 %u", got, Buf[0]);
   CHECK(E.Field != NULL && strcmp(E.Field, "size") == 0 && E.Value == 40960u,
         "size 40960: field %s value %u", E.Field != NULL ? E.Field : "(null)",
         E.Value);

   /* Err 可省。 */
   CHECK(vcodec_vp9_ctx_init(NULL, VCODEC_VP9_CTX_SIZE,
                             NULL) == VCODEC_VP9_CTX_REJ_POINTER, "no err");

   /* 原因码的短名。 */
   CHECK(strcmp(vcodec_vp9_ctx_reason_name(VCODEC_VP9_CTX_OK), "OK") == 0,
         "OK name");
   CHECK(strcmp(vcodec_vp9_ctx_reason_name(VCODEC_VP9_CTX_REJ_POINTER),
                "POINTER") == 0, "POINTER name");
   CHECK(strcmp(vcodec_vp9_ctx_reason_name(VCODEC_VP9_CTX_REJ_SIZE),
                "SIZE") == 0, "SIZE name");
   CHECK(vcodec_vp9_ctx_reason_name(VCODEC_VP9_CTX_REJ_TOTAL)[0] == '?',
         "unknown name");
}

/*
 * 差分表（vcodec_vp9_delta.c）的用例。帧内布局：标志半区在前（每项 1
 * 位，位序按字节内从低位到高位装配），差分半区在后（每项 8 位），各以
 * 128 位为一行；关键帧三张表直写。期望字节按布局手算，手算过程写在各用
 * 例注释；段概率按标准 DXVA 的取值输入（DXVA_segmentation_VP9 的
 * tree_probs 与 pred_probs，段未使能或未做时域更新时全 255）。
 */

/* 差分表原因码与偏移常量的自洽核对。 */
static void
test_delta_constants (void)
{
   CHECK(VCODEC_VP9_DELTA_SIZE == 8192u, "delta size %u",
         VCODEC_VP9_DELTA_SIZE);
   /* 标志半区：头部 80 位 + 系数标志 16 块 × 128 位 = 2128 位，补齐到
    * 2176 位 = 272 字节（17 行）；系数标志块紧跟头部（10 字节）逐块 16
    * 字节，先帧内后帧间。 */
   CHECK(VCODEC_VP9_DELTA_FLAG_END == 272u, "flag end %u",
         VCODEC_VP9_DELTA_FLAG_END);
   CHECK(VCODEC_VP9_DELTA_FLAG_COEF_OFFSET == 10u, "flag coef base %u",
         VCODEC_VP9_DELTA_FLAG_COEF_OFFSET);
   CHECK(VCODEC_VP9_DELTA_FLAG_COEF_INTER_OFFSET -
            VCODEC_VP9_DELTA_FLAG_COEF_OFFSET == 128u, "flag coef half %u",
         VCODEC_VP9_DELTA_FLAG_COEF_INTER_OFFSET -
            VCODEC_VP9_DELTA_FLAG_COEF_OFFSET);
   CHECK(VCODEC_VP9_DELTA_FLAG_SKIP_BIT == 58u &&
            VCODEC_VP9_DELTA_FLAG_TX32_BIT == 61u &&
            VCODEC_VP9_DELTA_FLAG_TX16_BIT == 67u &&
            VCODEC_VP9_DELTA_FLAG_TX8_BIT == 71u,
         "flag bits %u %u %u %u", VCODEC_VP9_DELTA_FLAG_SKIP_BIT,
         VCODEC_VP9_DELTA_FLAG_TX32_BIT, VCODEC_VP9_DELTA_FLAG_TX16_BIT,
         VCODEC_VP9_DELTA_FLAG_TX8_BIT);
   /* 差分半区：段槽相接、系数两半区隔 y/uv 十段、数据结束在 3680。 */
   CHECK(VCODEC_VP9_DELTA_SEGPRED_OFFSET == VCODEC_VP9_DELTA_PART_OFFSET + 48u,
         "segpred %u", VCODEC_VP9_DELTA_SEGPRED_OFFSET);
   CHECK(VCODEC_VP9_DELTA_SEGTREE_OFFSET ==
            VCODEC_VP9_DELTA_SEGPRED_OFFSET + 3u, "segtree %u",
         VCODEC_VP9_DELTA_SEGTREE_OFFSET);
   CHECK(VCODEC_VP9_DELTA_SKIP_OFFSET == VCODEC_VP9_DELTA_SEGTREE_OFFSET + 7u,
         "skip %u", VCODEC_VP9_DELTA_SKIP_OFFSET);
   CHECK(VCODEC_VP9_DELTA_TX16_OFFSET == VCODEC_VP9_DELTA_TX32_OFFSET + 6u,
         "tx16 %u", VCODEC_VP9_DELTA_TX16_OFFSET);
   CHECK(VCODEC_VP9_DELTA_TX8_OFFSET == VCODEC_VP9_DELTA_TX16_OFFSET + 4u,
         "tx8 %u", VCODEC_VP9_DELTA_TX8_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTRA_INTER_OFFSET == VCODEC_VP9_DELTA_TX8_OFFSET + 2u,
         "intra_inter %u", VCODEC_VP9_DELTA_INTRA_INTER_OFFSET);
   CHECK(VCODEC_VP9_DELTA_COEF_OFFSET == 352u &&
            VCODEC_VP9_DELTA_YUVMODE_OFFSET ==
               VCODEC_VP9_DELTA_COEF_OFFSET + 8u *
                  VCODEC_VP9_DEF_COEF_BLOCK_SIZE,
         "coef %u yuv %u", VCODEC_VP9_DELTA_COEF_OFFSET,
         VCODEC_VP9_DELTA_YUVMODE_OFFSET);
   CHECK(VCODEC_VP9_DELTA_COEF_INTER_OFFSET ==
            VCODEC_VP9_DELTA_YUVMODE_OFFSET +
               10u * VCODEC_VP9_DELTA_YUV_SECTION_SIZE,
         "coef inter %u", VCODEC_VP9_DELTA_COEF_INTER_OFFSET);
   CHECK(VCODEC_VP9_DELTA_WRITTEN_SIZE ==
            VCODEC_VP9_DELTA_COEF_INTER_OFFSET +
               8u * VCODEC_VP9_DEF_COEF_BLOCK_SIZE,
         "written %u", VCODEC_VP9_DELTA_WRITTEN_SIZE);
   CHECK(VCODEC_VP9_DELTA_YUV_SECTION_SIZE == 128u &&
            VCODEC_VP9_DELTA_UV_SLICE == 23u, "yuv section %u slice %u",
         VCODEC_VP9_DELTA_YUV_SECTION_SIZE, VCODEC_VP9_DELTA_UV_SLICE);
}

/* 造一份"无更新"的解析结果：全部更新标志与差分为 0（概率值不进差分
 * 表，未更新项的标志 0、差分字节 0）。 */
static void
hdr_plain (VCODEC_VP9_HDR *H)
{
   memset(H, 0, sizeof(*H));
}

/* 写一张帧内差分表并检查成功。 */
static void
delta_ok (uint8_t *Buf, uint32_t Size, const VCODEC_VP9_HDR *H,
          const VCODEC_VP9_DELTA_SEG *Seg)
{
   VCODEC_LAYOUT_ERROR E;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_delta_intra(Buf, Size, H, Seg, &E) == VCODEC_VP9_DELTA_OK,
         "delta_intra size %u: rejected with %s (field %s, value %u)", Size,
         vcodec_vp9_delta_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_VP9_DELTA_OK, "delta_intra out code %u", E.Code);
}

/* 拒绝：指针为空与容量不足，出参给字段名与取值；拒绝时不写块；Err 可
 * 省；原因码的短名。 */
static void
test_delta_reject (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   VCODEC_LAYOUT_ERROR E;
   uint32_t got;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));

   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_delta_intra(NULL, VCODEC_VP9_DELTA_SIZE, &H, &Seg, &E);
   CHECK(got == VCODEC_VP9_DELTA_REJ_POINTER, "null cpu: code %u (%s)", got,
         vcodec_vp9_delta_reason_name(got));
   CHECK(E.Code == VCODEC_VP9_DELTA_REJ_POINTER, "null cpu: out code %u",
         E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, "cpu") == 0, "null cpu: field %s",
         E.Field != NULL ? E.Field : "(null)");

   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_delta_intra(Buf, VCODEC_VP9_DELTA_SIZE, NULL, &Seg, &E);
   CHECK(got == VCODEC_VP9_DELTA_REJ_POINTER &&
            E.Field != NULL && strcmp(E.Field, "header") == 0,
         "null header: code %u field %s", got,
         E.Field != NULL ? E.Field : "(null)");

   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_delta_intra(Buf, VCODEC_VP9_DELTA_SIZE, &H, NULL, &E);
   CHECK(got == VCODEC_VP9_DELTA_REJ_POINTER &&
            E.Field != NULL && strcmp(E.Field, "seg") == 0,
         "null seg: code %u field %s", got,
         E.Field != NULL ? E.Field : "(null)");

   memset(Buf, 0xA5u, sizeof(Buf));
   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_delta_intra(Buf, VCODEC_VP9_DELTA_SIZE - 1u, &H, &Seg, &E);
   CHECK(got == VCODEC_VP9_DELTA_REJ_SIZE, "size %u: code %u (%s)",
         VCODEC_VP9_DELTA_SIZE - 1u, got, vcodec_vp9_delta_reason_name(got));
   CHECK(E.Field != NULL && strcmp(E.Field, "size") == 0, "size: field %s",
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == VCODEC_VP9_DELTA_SIZE - 1u, "size: value %u", E.Value);
   CHECK(Buf[0] == 0xA5u && Buf[VCODEC_VP9_DELTA_SIZE - 1u] == 0xA5u,
         "size reject wrote the block: %u %u", Buf[0],
         Buf[VCODEC_VP9_DELTA_SIZE - 1u]);

   CHECK(vcodec_vp9_delta_intra(NULL, VCODEC_VP9_DELTA_SIZE, &H, &Seg,
                                NULL) == VCODEC_VP9_DELTA_REJ_POINTER,
         "no err");

   CHECK(strcmp(vcodec_vp9_delta_reason_name(VCODEC_VP9_DELTA_OK), "OK") == 0,
         "OK name");
   CHECK(strcmp(vcodec_vp9_delta_reason_name(VCODEC_VP9_DELTA_REJ_POINTER),
                "POINTER") == 0, "POINTER name");
   CHECK(strcmp(vcodec_vp9_delta_reason_name(VCODEC_VP9_DELTA_REJ_SIZE),
                "SIZE") == 0, "SIZE name");
   CHECK(vcodec_vp9_delta_reason_name(VCODEC_VP9_DELTA_REJ_TOTAL)[0] == '?',
         "unknown name");
}

/*
 * 全不更新：解析结果全 0（无任何更新标志与差分），段概率取标准 DXVA 的
 * 未定值 255。表内除直写的三张关键帧表与段概率槽外全 0。
 */
static void
test_delta_intra_plain (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE + 16u];
   static uint8_t Again[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   unsigned i, Mode;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));
   memset(Seg.Pred, 255u, sizeof(Seg.Pred));
   memset(Seg.Tree, 255u, sizeof(Seg.Tree));
   memset(Buf, 0xA5u, sizeof(Buf));
   delta_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);

   /* 块外的哨兵原样：只访问偏移 0 的 8192 字节，计数区不动。 */
   for (i = VCODEC_VP9_DELTA_SIZE; i < sizeof(Buf); i++)
      CHECK(Buf[i] == 0xA5u, "byte %u beyond the block was written", i);

   /* 标志半区（0..271）全 0：帧内帧的码流不更新分割与帧内/帧间，本例
    * 也没有 skip、变换、系数的更新；段概率两组的标志恒 0。 */
   for (i = 0; i < VCODEC_VP9_DELTA_FLAG_END; i++)
      CHECK(Buf[i] == 0u, "flag half byte %u = %u", i, Buf[i]);

   /* 差分半区从标志半区的行界起。手算：头部 80 位加系数标志 16 块各 128
    * 位 = 2128 位，补齐到 2176 位 = 272 字节（17 行）。关键帧分割概率 48
    * 字节直写固定表：272..319，[0] = {158, 97, 94}，末行 [15] 在
    * 272 + 15 × 3 = 317。 */
   CHECK(Buf[272] == 158u && Buf[273] == 97u && Buf[274] == 94u,
         "kf partition[0] = %u %u %u", Buf[272], Buf[273], Buf[274]);
   CHECK(Buf[317] == 12u && Buf[318] == 3u && Buf[319] == 3u,
         "kf partition[15] = %u %u %u", Buf[317], Buf[318], Buf[319]);
   CHECK(memcmp(Buf + VCODEC_VP9_DELTA_PART_OFFSET,
                vcodec_vp9_kf_partition_probs,
                sizeof(vcodec_vp9_kf_partition_probs)) == 0,
         "kf partition table differs");

   /* 段概率槽：预测 3 字节在 272 + 48 = 320，树 7 字节在 323；本例是
    * DXVA 的未定值 255。 */
   for (i = 320u; i < 330u; i++)
      CHECK(Buf[i] == 255u, "seg prob byte %u = %u", i, Buf[i]);

   /* skip、变换三档、帧内/帧间的差分全 0（330..348），349～351 补齐到行
    * 界 352。 */
   for (i = 330u; i < 352u; i++)
      CHECK(Buf[i] == 0u, "delta header byte %u = %u", i, Buf[i]);

   /* 系数差分两半区全 0：帧内参考八块在 352..1375，帧间参考八块在
    * 2656..3679。 */
   for (i = VCODEC_VP9_DELTA_COEF_OFFSET; i < VCODEC_VP9_DELTA_YUVMODE_OFFSET;
        i++)
      CHECK(Buf[i] == 0u, "coef intra byte %u = %u", i, Buf[i]);
   for (i = VCODEC_VP9_DELTA_COEF_INTER_OFFSET; i < VCODEC_VP9_DELTA_WRITTEN_SIZE;
        i++)
      CHECK(Buf[i] == 0u, "coef inter byte %u = %u", i, Buf[i]);

   /* 关键帧 y/uv 模式十段（1376 起，每段 128 字节）。y 模式一行 90 字节
    * 按 27、27、27、9 四段排：段首在 0、32、64、96。逐段与导入表核对，
    * 再抽查手算位置。 */
   for (Mode = 0u; Mode < 10u; Mode++) {
      const uint8_t *Y = vcodec_vp9_kf_y_mode_probs[Mode][0];
      uint32_t S = VCODEC_VP9_DELTA_YUVMODE_OFFSET +
                   Mode * VCODEC_VP9_DELTA_YUV_SECTION_SIZE;

      CHECK(memcmp(Buf + S, Y, 27u) == 0, "y mode %u chunk 0 differs", Mode);
      CHECK(memcmp(Buf + S + 32u, Y + 27u, 27u) == 0,
            "y mode %u chunk 1 differs", Mode);
      CHECK(memcmp(Buf + S + 64u, Y + 54u, 27u) == 0,
            "y mode %u chunk 2 differs", Mode);
      CHECK(memcmp(Buf + S + 96u, Y + 81u, 9u) == 0,
            "y mode %u chunk 3 differs", Mode);
      /* 段内补齐：27..31、59..63、91..95 全 0。 */
      CHECK(Buf[S + 27u] == 0u && Buf[S + 31u] == 0u && Buf[S + 59u] == 0u &&
               Buf[S + 63u] == 0u && Buf[S + 91u] == 0u && Buf[S + 95u] == 0u,
            "y mode %u pad nonzero", Mode);
   }

   /* 抽查的手算：第 0 段数据首字节是 kf_y_mode[0][0][0] = 137；展平第
    * 26 项（第 2 行第 8 个）= 100；第二段首在 1376 + 32 = 1408，
    * kf_y_mode[0][3][0] = 91。uv 切片接在第四段的 9 个 y 字节之后（段内
    * 偏移 105）：1376 + 105 = 1481 取 kf_uv 展平 0 = 144，展平 22（第 2
    * 行第 4 个）在 1503 = 226。 */
   CHECK(Buf[1376] == 137u, "y mode 0 byte 0 = %u", Buf[1376]);
   CHECK(Buf[1376 + 26u] == 100u, "y mode 0 flat 26 = %u", Buf[1376 + 26u]);
   CHECK(Buf[1408] == 91u, "y mode 0 chunk 1 = %u", Buf[1408]);
   CHECK(Buf[1481] == 144u, "uv slice 0 byte 0 = %u", Buf[1481]);
   CHECK(Buf[1503] == 226u, "uv slice 0 flat 22 = %u", Buf[1503]);

   /* 十行 uv 模式按展平次序切片分给前四段：第 0 段取 0..22，第 1 段取
    * 23..45（1504 + 105 = 1609 是展平 23 = 第 2 行第 5 个 = 142），第 2
    * 段取 46..68（1632 + 105 = 1737 是展平 46 = 第 5 行第 1 个 = 9），第
    * 3 段取 69..89（1760 + 105 = 1865 是展平 69 = 第 7 行第 6 个 = 32，
    * 末字节 1865 + 20 = 1885 是展平 89 = 128；只带 21 字节，1865 + 21 =
    * 1886 起的两个字节是 0）。 */
   CHECK(Buf[1609] == 142u, "uv slice 1 byte 0 = %u", Buf[1609]);
   CHECK(Buf[1737] == 9u, "uv slice 2 byte 0 = %u", Buf[1737]);
   CHECK(Buf[1865] == 32u && Buf[1885] == 128u, "uv slice 3 = %u..%u",
         Buf[1865], Buf[1885]);
   CHECK(Buf[1886] == 0u && Buf[1887] == 0u, "uv slice 3 tail = %u %u",
         Buf[1886], Buf[1887]);
   /* 四个切片与展平的 uv 表逐字节相同（前三段各 23 字节、第四段 21 字
    * 节，切片各自顶到段界或补齐位）。 */
   CHECK(memcmp(Buf + 1481u, (const uint8_t *)vcodec_vp9_kf_uv_mode_probs,
                23u) == 0, "uv slice 0 differs");
   CHECK(memcmp(Buf + 1609u, (const uint8_t *)vcodec_vp9_kf_uv_mode_probs + 23u,
                23u) == 0, "uv slice 1 differs");
   CHECK(memcmp(Buf + 1737u, (const uint8_t *)vcodec_vp9_kf_uv_mode_probs + 46u,
                23u) == 0, "uv slice 2 differs");
   CHECK(memcmp(Buf + 1865u, (const uint8_t *)vcodec_vp9_kf_uv_mode_probs + 69u,
                21u) == 0, "uv slice 3 differs");

   /* 第 4 段起的切片位置全 0：第 4 段在 1888（y 行首 kf_y_mode[4][0][0] =
    * 69），切片在 1888 + 105 = 1993；第 9 段在 1376 + 9 × 128 = 2528
    * （y 行首 kf_y_mode[9][0][0] = 65），切片在 2633。 */
   CHECK(Buf[1888] == 69u, "y mode 4 byte 0 = %u", Buf[1888]);
   for (i = 1993u; i < 2016u; i++)
      CHECK(Buf[i] == 0u, "uv slot 4 byte %u = %u", i, Buf[i]);
   CHECK(Buf[2528] == 65u, "y mode 9 byte 0 = %u", Buf[2528]);
   for (i = 2633u; i < 2656u; i++)
      CHECK(Buf[i] == 0u, "uv slot 9 byte %u = %u", i, Buf[i]);

   /* 表尾：数据结束在 3680，其后全 0。 */
   for (i = VCODEC_VP9_DELTA_WRITTEN_SIZE; i < VCODEC_VP9_DELTA_SIZE; i++)
      CHECK(Buf[i] == 0u, "tail byte %u = %u", i, Buf[i]);

   /* 可重入：两次调用逐字节相同。 */
   delta_ok(Again, VCODEC_VP9_DELTA_SIZE, &H, &Seg);
   CHECK(memcmp(Buf, Again, VCODEC_VP9_DELTA_SIZE) == 0, "second call differs");
}

/*
 * 系数单项更新：帧内参考一项加帧间参考一项（各只动一个展平项），核对
 * 标志位与差分字节的位置。
 */
static void
test_delta_intra_coef_update (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   unsigned i;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));
   /* 4×4 变换、亮度、帧内参考、频带 1、上下文 3、节点 0：展平第
    * 1 × 18 + 3 × 3 + 0 = 27 项。 */
   H.Coef[0][0][0][1][3][0].Update = 1u;
   H.Coef[0][0][0][1][3][0].Raw = 200u;
   /* 32×32 变换、色度、帧间参考、频带 5、上下文 5、节点 2：展平第
    * 5 × 18 + 5 × 3 + 2 = 107 项，块号 3 × 2 + 1 = 7。 */
   H.Coef[3][1][1][5][5][2].Update = 1u;
   H.Coef[3][1][1][5][5][2].Raw = 99u;
   delta_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);

   /* 手算（帧内参考项）：头部 80 位后系数标志块紧跟（10 字节），每块
    * 108 位按 27 位一段、段尾补 5 位（恰 16 字节）；第 27 项是块 0 第二
    * 段的第 0 项，块内位 32，落到 10 × 8 + 32 = 字节 14 的第 0 位。差分
    * 字节在 352 + 32 + 0 = 384（第二段数据首）。 */
   CHECK(Buf[14] == 0x01u, "coef intra flag byte 14 = 0x%x", Buf[14]);
   CHECK(Buf[384] == 200u, "coef intra delta = %u", Buf[384]);

   /* 手算（帧间参考项）：块号 7 的标志块首在 138 + 7 × 16 = 250 字节；
    * 第 107 项在第四段，块内第 96 + 26 = 122 位落到 250 × 8 + 122 =
    * 字节 265 的第 2 位。差分块在 2656 + 7 × 128 = 3552，第四段数据首在
    * + 96，第 26 字节 = 3674。 */
   CHECK(Buf[265] == 0x04u, "coef inter flag byte 265 = 0x%x", Buf[265]);
   CHECK(Buf[3674] == 99u, "coef inter delta = %u", Buf[3674]);

   /* 其余标志位与差分字节全 0：标志半区除 14、265 外全 0；系数差分区内
    * 除 384、3674 外全 0。 */
   for (i = 0u; i < VCODEC_VP9_DELTA_FLAG_END; i++) {
      uint8_t e = (i == 14u) ? 0x01u : (i == 265u) ? 0x04u : 0u;

      CHECK(Buf[i] == e, "flag byte %u = 0x%x, expected 0x%x", i, Buf[i], e);
   }
   for (i = VCODEC_VP9_DELTA_COEF_OFFSET; i < VCODEC_VP9_DELTA_YUVMODE_OFFSET;
        i++) {
      uint8_t e = (i == 384u) ? 200u : 0u;

      CHECK(Buf[i] == e, "coef intra byte %u = %u, expected %u", i, Buf[i], e);
   }
   for (i = VCODEC_VP9_DELTA_COEF_INTER_OFFSET; i < VCODEC_VP9_DELTA_WRITTEN_SIZE;
        i++) {
      uint8_t e = (i == 3674u) ? 99u : 0u;

      CHECK(Buf[i] == e, "coef inter byte %u = %u, expected %u", i, Buf[i], e);
   }
}

/*
 * 模式单项更新：skip 一项加 32×32 变换一项，核对标志位与差分字节的位
 * 置（手算见用例注释）。
 */
static void
test_delta_intra_mode_update (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   unsigned i;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));
   H.Skip[1].Update = 1u;
   H.Skip[1].Raw = 77u;
   H.Tx32x32[1][2].Update = 1u;
   H.Tx32x32[1][2].Raw = 155u;
   delta_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);

   /* 手算：头部位偏移是分割 48、段预测 3、段树 7 之后，skip 的 3 位在
    * 58～60，第 1 个上下文在第 59 位 = 字节 7 的第 3 位（0x08）。32×32
    * 的 6 位在 61～66（上下文在外层），上下文 1 的节点 2 在 61 + 1 × 3 +
    * 2 = 66 位 = 字节 8 的第 2 位（0x04）。 */
   CHECK(Buf[7] == 0x08u, "skip flag byte 7 = 0x%x", Buf[7]);
   CHECK(Buf[8] == 0x04u, "tx32 flag byte 8 = 0x%x", Buf[8]);

   /* 差分字节：skip 在 330 + 1 = 331；32×32 在 333 + 1 × 3 + 2 = 338。 */
   CHECK(Buf[331] == 77u, "skip delta = %u", Buf[331]);
   CHECK(Buf[338] == 155u, "tx32 delta = %u", Buf[338]);

   /* 头部其余标志位全 0：0..9 十个字节中只有 7、8 非零。 */
   for (i = 0u; i < 10u; i++) {
      uint8_t e = (i == 7u) ? 0x08u : (i == 8u) ? 0x04u : 0u;

      CHECK(Buf[i] == e, "flag byte %u = 0x%x, expected 0x%x", i, Buf[i], e);
   }
}

/*
 * 段概率三例：差分字节按调用方的逐帧值直写、标志恒 0；与 skip 更新相邻
 * 时的位界。段概率按标准 DXVA 的 DXVA_segmentation_VP9 输入。
 */
static void
test_delta_intra_seg (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   unsigned i;
   static const uint8_t Tree2[7] = { 11u, 22u, 33u, 44u, 55u, 66u, 77u };
   static const uint8_t Pred2[3] = { 13u, 57u, 101u };

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));

   /* 例 1：段未使能的 DXVA 未定值（两组全 255），无任何更新。手算：预测
    * 槽在 320..322，树槽在 323..329；两组的标志位在 48..58，全 0，即字
    * 节 6（位 48..55）与字节 7 的低 2 位（位 56、57）都是 0。 */
   memset(Seg.Pred, 255u, sizeof(Seg.Pred));
   memset(Seg.Tree, 255u, sizeof(Seg.Tree));
   delta_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);
   for (i = 320u; i < 330u; i++)
      CHECK(Buf[i] == 255u, "seg 1 byte %u = %u", i, Buf[i]);
   CHECK(Buf[6] == 0u && (Buf[7] & 0x03u) == 0u,
         "seg 1 flag bytes 6/7 = 0x%x/0x%x", Buf[6], Buf[7]);

   /* 例 2：段使能、逐帧值：预测 {13, 57, 101} 在 320..322，树
    * {11..77} 在 323..329；标志位仍全 0（字节 6、字节 7 低 2 位）。 */
   memcpy(Seg.Tree, Tree2, sizeof(Tree2));
   memcpy(Seg.Pred, Pred2, sizeof(Pred2));
   delta_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);
   CHECK(Buf[320] == 13u && Buf[321] == 57u && Buf[322] == 101u,
         "seg 2 pred = %u %u %u", Buf[320], Buf[321], Buf[322]);
   CHECK(memcmp(Buf + VCODEC_VP9_DELTA_SEGTREE_OFFSET, Tree2, 7u) == 0,
         "seg 2 tree differs");
   CHECK(Buf[6] == 0u && (Buf[7] & 0x03u) == 0u,
         "seg 2 flag bytes 6/7 = 0x%x/0x%x", Buf[6], Buf[7]);

   /* 例 3：段概率与 skip 更新相邻：skip 第 0 个上下文的标志在位 58 =
    * 字节 7 的第 2 位，段树的最后一位在位 57 = 字节 7 的第 1 位，两者不
    * 相互覆盖：Buf[7] == 0x04（低 2 位仍 0）；skip 差分在 330。 */
   hdr_plain(&H);
   H.Skip[0].Update = 1u;
   H.Skip[0].Raw = 5u;
   delta_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);
   CHECK(Buf[7] == 0x04u, "seg 3 flag byte 7 = 0x%x", Buf[7]);
   CHECK(Buf[6] == 0u, "seg 3 flag byte 6 = 0x%x", Buf[6]);
   CHECK(Buf[330] == 5u, "seg 3 skip delta = %u", Buf[330]);
   CHECK(memcmp(Buf + VCODEC_VP9_DELTA_SEGTREE_OFFSET, Tree2, 7u) == 0,
         "seg 3 tree differs");
}

/*
 * 帧间布局（vcodec_vp9_delta_inter）的用例。前半头部 80 位与帧内同位，其
 * 后是帧间各组，系数标志块在字节 22 与 150，前半补到 320 字节；后半各段
 * 与缺省表同构（缺省表偏移加 320），系数两组相邻，运动矢量差分写绝对概
 * 率。期望字节按布局手算，手算过程写在各用例注释；段概率按标准 DXVA 的
 * 取值输入，与帧内函数共用 hdr_plain 等基建。
 */

/* 写一张帧间差分表并检查成功。 */
static void
delta_inter_ok (uint8_t *Buf, uint32_t Size, const VCODEC_VP9_HDR *H,
                const VCODEC_VP9_DELTA_SEG *Seg)
{
   VCODEC_LAYOUT_ERROR E;

   memset(&E, 0, sizeof(E));
   CHECK(vcodec_vp9_delta_inter(Buf, Size, H, Seg, &E) == VCODEC_VP9_DELTA_OK,
         "delta_inter size %u: rejected with %s (field %s, value %u)", Size,
         vcodec_vp9_delta_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_VP9_DELTA_OK, "delta_inter out code %u", E.Code);
}

/* 帧间偏移常量的自洽核对：前半各组位次、系数标志两块的起点、后半与缺省
 * 表的同构关系（缺省表偏移加 320）。 */
static void
test_delta_inter_constants (void)
{
   /* 帧间各组的位次与缺省表同名段的字节偏移相同（y 模式 80、复合运动
    * 116、复合参考 121、单参考 126、帧间模式 136、插值滤波 157）。 */
   CHECK(VCODEC_VP9_DELTA_INTER_FLAG_YMODE_BIT == 80u &&
            VCODEC_VP9_DELTA_INTER_FLAG_COMP_INTER_BIT == 116u &&
            VCODEC_VP9_DELTA_INTER_FLAG_COMP_REF_BIT == 121u &&
            VCODEC_VP9_DELTA_INTER_FLAG_SINGLE_REF_BIT == 126u &&
            VCODEC_VP9_DELTA_INTER_FLAG_INTER_MODE_BIT == 136u &&
            VCODEC_VP9_DELTA_INTER_FLAG_INTERP_BIT == 157u,
         "inter flag bits %u %u %u %u %u %u",
         VCODEC_VP9_DELTA_INTER_FLAG_YMODE_BIT,
         VCODEC_VP9_DELTA_INTER_FLAG_COMP_INTER_BIT,
         VCODEC_VP9_DELTA_INTER_FLAG_COMP_REF_BIT,
         VCODEC_VP9_DELTA_INTER_FLAG_SINGLE_REF_BIT,
         VCODEC_VP9_DELTA_INTER_FLAG_INTER_MODE_BIT,
         VCODEC_VP9_DELTA_INTER_FLAG_INTERP_BIT);
   /* 系数标志块：帧内参考从字节 22 起（头部 176 位 = 22 字节），帧间参考
    * 相隔 8 块 × 16 字节；块尾 278 字节 = 2224 位是 uv 模式标志。 */
   CHECK(VCODEC_VP9_DELTA_INTER_FLAG_COEF_OFFSET == 22u, "inter flag coef %u",
         VCODEC_VP9_DELTA_INTER_FLAG_COEF_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_FLAG_COEF_INTER_OFFSET -
            VCODEC_VP9_DELTA_INTER_FLAG_COEF_OFFSET == 128u,
         "inter flag coef half %u",
         VCODEC_VP9_DELTA_INTER_FLAG_COEF_INTER_OFFSET -
            VCODEC_VP9_DELTA_INTER_FLAG_COEF_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_FLAG_UV_BIT ==
            (VCODEC_VP9_DELTA_INTER_FLAG_COEF_INTER_OFFSET + 128u) * 8u,
         "inter flag uv %u", VCODEC_VP9_DELTA_INTER_FLAG_UV_BIT);
   /* uv 标志 4 段各 32 位，运动矢量 69 项加补齐 11 位，保留 8×16 位，前
    * 半补到 2560 位 = 320 字节。 */
   CHECK(VCODEC_VP9_DELTA_INTER_FLAG_MV_BIT ==
            VCODEC_VP9_DELTA_INTER_FLAG_UV_BIT + 4u * 32u,
         "inter flag mv %u", VCODEC_VP9_DELTA_INTER_FLAG_MV_BIT);
   CHECK(VCODEC_VP9_DELTA_INTER_FLAG_END ==
            (VCODEC_VP9_DELTA_INTER_FLAG_MV_BIT + 69u + 11u + 128u) / 8u,
         "inter flag end %u", VCODEC_VP9_DELTA_INTER_FLAG_END);
   /* 后半：段槽相接，帧间各组依次排下，系数两组相邻，数据结束在 2768。 */
   CHECK(VCODEC_VP9_DELTA_INTER_PART_OFFSET ==
            VCODEC_VP9_DELTA_INTER_FLAG_END, "inter part %u",
         VCODEC_VP9_DELTA_INTER_PART_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_SEGPRED_OFFSET ==
            VCODEC_VP9_DELTA_INTER_PART_OFFSET + 48u, "inter segpred %u",
         VCODEC_VP9_DELTA_INTER_SEGPRED_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_SEGTREE_OFFSET ==
            VCODEC_VP9_DELTA_INTER_SEGPRED_OFFSET + 3u, "inter segtree %u",
         VCODEC_VP9_DELTA_INTER_SEGTREE_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_SKIP_OFFSET ==
            VCODEC_VP9_DELTA_INTER_SEGTREE_OFFSET + 7u, "inter skip %u",
         VCODEC_VP9_DELTA_INTER_SKIP_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_TX32_OFFSET ==
            VCODEC_VP9_DELTA_INTER_SKIP_OFFSET + 3u, "inter tx32 %u",
         VCODEC_VP9_DELTA_INTER_TX32_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_TX16_OFFSET ==
            VCODEC_VP9_DELTA_INTER_TX32_OFFSET + 6u, "inter tx16 %u",
         VCODEC_VP9_DELTA_INTER_TX16_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_TX8_OFFSET ==
            VCODEC_VP9_DELTA_INTER_TX16_OFFSET + 4u, "inter tx8 %u",
         VCODEC_VP9_DELTA_INTER_TX8_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_INTRA_INTER_OFFSET ==
            VCODEC_VP9_DELTA_INTER_TX8_OFFSET + 2u, "inter intra_inter %u",
         VCODEC_VP9_DELTA_INTER_INTRA_INTER_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_YMODE_OFFSET ==
            VCODEC_VP9_DELTA_INTER_INTRA_INTER_OFFSET + 4u + 3u,
         "inter ymode %u", VCODEC_VP9_DELTA_INTER_YMODE_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_COMP_INTER_OFFSET ==
            VCODEC_VP9_DELTA_INTER_YMODE_OFFSET + 36u, "inter comp %u",
         VCODEC_VP9_DELTA_INTER_COMP_INTER_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_COMP_REF_OFFSET ==
            VCODEC_VP9_DELTA_INTER_COMP_INTER_OFFSET + 5u, "inter compref %u",
         VCODEC_VP9_DELTA_INTER_COMP_REF_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_SINGLE_REF_OFFSET ==
            VCODEC_VP9_DELTA_INTER_COMP_REF_OFFSET + 5u, "inter single %u",
         VCODEC_VP9_DELTA_INTER_SINGLE_REF_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_INTER_MODE_OFFSET ==
            VCODEC_VP9_DELTA_INTER_SINGLE_REF_OFFSET + 10u, "inter mode %u",
         VCODEC_VP9_DELTA_INTER_INTER_MODE_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_INTERP_OFFSET ==
            VCODEC_VP9_DELTA_INTER_INTER_MODE_OFFSET + 21u, "inter interp %u",
         VCODEC_VP9_DELTA_INTER_INTERP_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_COEF_OFFSET ==
            VCODEC_VP9_DELTA_INTER_INTERP_OFFSET + 8u + 11u, "inter coef %u",
         VCODEC_VP9_DELTA_INTER_COEF_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_COEF_INTER_OFFSET ==
            VCODEC_VP9_DELTA_INTER_COEF_OFFSET +
               8u * VCODEC_VP9_DEF_COEF_BLOCK_SIZE, "inter coef inter %u",
         VCODEC_VP9_DELTA_INTER_COEF_INTER_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_UV_OFFSET ==
            VCODEC_VP9_DELTA_INTER_COEF_INTER_OFFSET +
               8u * VCODEC_VP9_DEF_COEF_BLOCK_SIZE, "inter uv %u",
         VCODEC_VP9_DELTA_INTER_UV_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_MV_OFFSET ==
            VCODEC_VP9_DELTA_INTER_UV_OFFSET + 128u, "inter mv %u",
         VCODEC_VP9_DELTA_INTER_MV_OFFSET);
   CHECK(VCODEC_VP9_DELTA_INTER_WRITTEN_SIZE ==
            VCODEC_VP9_DELTA_INTER_MV_OFFSET + 69u + 27u, "inter written %u",
         VCODEC_VP9_DELTA_INTER_WRITTEN_SIZE);
   /* 后半与缺省表同构：同名段的偏移都差 320。抽查六段。 */
   CHECK(VCODEC_VP9_DELTA_INTER_SKIP_OFFSET ==
            VCODEC_VP9_DEF_SKIP_OFFSET + 320u, "mirror skip");
   CHECK(VCODEC_VP9_DELTA_INTER_YMODE_OFFSET ==
            VCODEC_VP9_DEF_YMODE_OFFSET + 320u, "mirror ymode");
   CHECK(VCODEC_VP9_DELTA_INTER_COEF_OFFSET ==
            VCODEC_VP9_DEF_COEF_OFFSET + 320u, "mirror coef");
   CHECK(VCODEC_VP9_DELTA_INTER_UV_OFFSET ==
            VCODEC_VP9_DEF_UVMODE_OFFSET + 320u, "mirror uv");
   CHECK(VCODEC_VP9_DELTA_INTER_MV_OFFSET ==
            VCODEC_VP9_DEF_MV_OFFSET + 320u, "mirror mv");
   CHECK(VCODEC_VP9_DELTA_INTER_WRITTEN_SIZE ==
            VCODEC_VP9_DEF_WRITTEN_SIZE + 320u, "mirror written");
}

/* 拒绝：指针为空与容量不足，出参给字段名与取值；拒绝时不写块；Err 可
 * 省。原因码与帧内函数共用。 */
static void
test_delta_inter_reject (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   VCODEC_LAYOUT_ERROR E;
   uint32_t got;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));

   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_delta_inter(NULL, VCODEC_VP9_DELTA_SIZE, &H, &Seg, &E);
   CHECK(got == VCODEC_VP9_DELTA_REJ_POINTER &&
            E.Field != NULL && strcmp(E.Field, "cpu") == 0,
         "inter null cpu: code %u field %s", got,
         E.Field != NULL ? E.Field : "(null)");

   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_delta_inter(Buf, VCODEC_VP9_DELTA_SIZE, NULL, &Seg, &E);
   CHECK(got == VCODEC_VP9_DELTA_REJ_POINTER &&
            E.Field != NULL && strcmp(E.Field, "header") == 0,
         "inter null header: code %u field %s", got,
         E.Field != NULL ? E.Field : "(null)");

   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_delta_inter(Buf, VCODEC_VP9_DELTA_SIZE, &H, NULL, &E);
   CHECK(got == VCODEC_VP9_DELTA_REJ_POINTER &&
            E.Field != NULL && strcmp(E.Field, "seg") == 0,
         "inter null seg: code %u field %s", got,
         E.Field != NULL ? E.Field : "(null)");

   memset(Buf, 0xA5u, sizeof(Buf));
   memset(&E, 0, sizeof(E));
   got = vcodec_vp9_delta_inter(Buf, VCODEC_VP9_DELTA_SIZE - 1u, &H, &Seg, &E);
   CHECK(got == VCODEC_VP9_DELTA_REJ_SIZE &&
            E.Field != NULL && strcmp(E.Field, "size") == 0 &&
            E.Value == VCODEC_VP9_DELTA_SIZE - 1u, "inter size %u: code %u",
         VCODEC_VP9_DELTA_SIZE - 1u, got);
   CHECK(Buf[0] == 0xA5u && Buf[VCODEC_VP9_DELTA_SIZE - 1u] == 0xA5u,
         "inter size reject wrote the block: %u %u", Buf[0],
         Buf[VCODEC_VP9_DELTA_SIZE - 1u]);

   CHECK(vcodec_vp9_delta_inter(NULL, VCODEC_VP9_DELTA_SIZE, &H, &Seg,
                                NULL) == VCODEC_VP9_DELTA_REJ_POINTER,
         "inter no err");
}

/*
 * 全不更新整块：解析结果全 0，段概率取标准 DXVA 的未定值 255。帧间布局没
 * 有关键帧三张表，表内除段概率槽外应全 0（分割差分槽取解析结果、运动矢量
 * 差分在未更新时写 0、uv 模式槽恒 0）。
 */
static void
test_delta_inter_plain (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE + 16u];
   static uint8_t Again[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   unsigned i;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));
   memset(Seg.Pred, 255u, sizeof(Seg.Pred));
   memset(Seg.Tree, 255u, sizeof(Seg.Tree));
   memset(Buf, 0xA5u, sizeof(Buf));
   delta_inter_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);

   /* 块外的哨兵原样：只访问偏移 0 的 8192 字节，计数区不动。 */
   for (i = VCODEC_VP9_DELTA_SIZE; i < sizeof(Buf); i++)
      CHECK(Buf[i] == 0xA5u, "inter byte %u beyond the block was written", i);

   /* 前半（0..319）全 0：无任何更新标志，补齐与保留段也全 0。手算：头部
    * 80 位加帧间各组 96 位补到字节 22，系数标志 16 块各 128 位到字节 278
    * （2224 位），uv 标志 128 位、mv 标志 69 位加补齐 11 位、保留 128 位
    * 补到 2560 位 = 320 字节。 */
   for (i = 0; i < VCODEC_VP9_DELTA_INTER_FLAG_END; i++)
      CHECK(Buf[i] == 0u, "inter flag half byte %u = %u", i, Buf[i]);

   /* 分割差分槽（320..367）全 0：帧间帧的分割差分取解析结果，本例无更
    * 新；紧接段概率槽（368..377）是调用方的 255。 */
   for (i = 320u; i < 368u; i++)
      CHECK(Buf[i] == 0u, "inter partition byte %u = %u", i, Buf[i]);
   for (i = 368u; i < 378u; i++)
      CHECK(Buf[i] == 255u, "inter seg byte %u = %u", i, Buf[i]);

   /* skip、变换、帧内/帧间、帧间各组（378..484）与补齐（397..399、
    * 485..495）全 0。 */
   for (i = 378u; i < 496u; i++)
      CHECK(Buf[i] == 0u, "inter mode byte %u = %u", i, Buf[i]);

   /* 系数差分两组与 uv 模式槽到偏移 2648 全 0；其后 23 个保留字节按
    * MPP 的 hal_vp9d_prob_flag_delta 写 0xff，运动矢量未更新项写 0。 */
   for (i = 496u; i < VCODEC_VP9_DELTA_INTER_MV_OFFSET - 23u; i++)
      CHECK(Buf[i] == 0u, "inter coef byte %u = %u", i, Buf[i]);
   for (i = VCODEC_VP9_DELTA_INTER_MV_OFFSET - 23u;
        i < VCODEC_VP9_DELTA_INTER_MV_OFFSET; i++)
      CHECK(Buf[i] == 255u, "inter reserved byte %u = %u", i, Buf[i]);
   for (i = VCODEC_VP9_DELTA_INTER_MV_OFFSET;
        i < VCODEC_VP9_DELTA_INTER_WRITTEN_SIZE; i++)
      CHECK(Buf[i] == 0u, "inter mv byte %u = %u", i, Buf[i]);

   /* 表尾：数据结束在 2768，其后全 0。 */
   for (i = VCODEC_VP9_DELTA_INTER_WRITTEN_SIZE; i < VCODEC_VP9_DELTA_SIZE; i++)
      CHECK(Buf[i] == 0u, "inter tail byte %u = %u", i, Buf[i]);

   /* 可重入：两次调用逐字节相同。 */
   delta_inter_ok(Again, VCODEC_VP9_DELTA_SIZE, &H, &Seg);
   CHECK(memcmp(Buf, Again, VCODEC_VP9_DELTA_SIZE) == 0, "inter second call differs");
}

/*
 * 模式各项的更新：skip、帧内/帧间、y 模式、帧间模式、插值滤波各一项，核
 * 对标志位与差分字节的位置。手算：
 *   - skip[0]：位 58 = 字节 7 的第 2 位（0x04）；差分 378。
 *   - intra_inter[3]：位 73 + 3 = 76 = 字节 9 的第 4 位（0x10）；差分
 *     393 + 3 = 396（帧内布局只写差分、标志恒 0，帧间写标志）。
 *   - y_mode[2][4]：80 + 2×9 + 4 = 位 102 = 字节 12 的第 6 位（0x40）；
 *     差分 400 + 22 = 422。
 *   - inter_mode[5][1]：136 + 5×3 + 1 = 位 152 = 字节 19 的第 0 位
 *     （0x01）；差分 456 + 16 = 472。
 *   - interp[3][1]：157 + 3×2 + 1 = 位 164 = 字节 20 的第 4 位（0x10）；
 *     差分 477 + 7 = 484。
 */
static void
test_delta_inter_mode_update (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   unsigned i;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));
   H.Skip[0].Update = 1u;
   H.Skip[0].Raw = 41u;
   H.IntraInter[3].Update = 1u;
   H.IntraInter[3].Raw = 66u;
   H.YMode[2][4].Update = 1u;
   H.YMode[2][4].Raw = 90u;
   H.InterMode[5][1].Update = 1u;
   H.InterMode[5][1].Raw = 44u;
   H.InterpFilter[3][1].Update = 1u;
   H.InterpFilter[3][1].Raw = 7u;
   delta_inter_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);

   CHECK(Buf[7] == 0x04u, "inter skip flag byte 7 = 0x%x", Buf[7]);
   CHECK(Buf[9] == 0x10u, "inter intra_inter flag byte 9 = 0x%x", Buf[9]);
   CHECK(Buf[12] == 0x40u, "inter ymode flag byte 12 = 0x%x", Buf[12]);
   CHECK(Buf[19] == 0x01u, "inter inter_mode flag byte 19 = 0x%x", Buf[19]);
   CHECK(Buf[20] == 0x10u, "inter interp flag byte 20 = 0x%x", Buf[20]);

   CHECK(Buf[378] == 41u, "inter skip delta = %u", Buf[378]);
   CHECK(Buf[396] == 66u, "inter intra_inter delta = %u", Buf[396]);
   CHECK(Buf[422] == 90u, "inter ymode delta = %u", Buf[422]);
   CHECK(Buf[472] == 44u, "inter inter_mode delta = %u", Buf[472]);
   CHECK(Buf[484] == 7u, "inter interp delta = %u", Buf[484]);

   /* 前半其余字节全 0；后半除段概率槽外只有这五个差分字节非 0。 */
   for (i = 0u; i < VCODEC_VP9_DELTA_INTER_FLAG_END; i++) {
      uint8_t e = (i == 7u) ? 0x04u : (i == 9u) ? 0x10u :
                  (i == 12u) ? 0x40u : (i == 19u) ? 0x01u :
                  (i == 20u) ? 0x10u : 0u;

      CHECK(Buf[i] == e, "inter flag byte %u = 0x%x, expected 0x%x", i,
            Buf[i], e);
   }
   for (i = 378u; i < 496u; i++) {
      uint8_t e = (i == 378u) ? 41u : (i == 396u) ? 66u :
                  (i == 422u) ? 90u : (i == 472u) ? 44u :
                  (i == 484u) ? 7u : 0u;

      CHECK(Buf[i] == e, "inter mode byte %u = %u, expected %u", i, Buf[i], e);
   }
}

/*
 * 参考三组的更新：复合运动、复合参考、单参考各一项，核对标志位与差分字
 * 节。手算：
 *   - comp_inter[2]：位 116 + 2 = 118 = 字节 14 的第 6 位（0x40）；差分
 *     436 + 2 = 438。
 *   - comp_ref[4]：位 121 + 4 = 125 = 字节 15 的第 5 位（0x20）；差分
 *     441 + 4 = 445。
 *   - single_ref[1][1]：位 126 + 1×2 + 1 = 129 = 字节 16 的第 1 位
 *     （0x02）；差分 446 + 3 = 449。
 */
static void
test_delta_inter_ref_update (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   unsigned i;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));
   H.CompInter[2].Update = 1u;
   H.CompInter[2].Raw = 31u;
   H.CompRef[4].Update = 1u;
   H.CompRef[4].Raw = 32u;
   H.SingleRef[1][1].Update = 1u;
   H.SingleRef[1][1].Raw = 33u;
   delta_inter_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);

   CHECK(Buf[14] == 0x40u, "inter comp_inter flag byte 14 = 0x%x", Buf[14]);
   CHECK(Buf[15] == 0x20u, "inter comp_ref flag byte 15 = 0x%x", Buf[15]);
   CHECK(Buf[16] == 0x02u, "inter single_ref flag byte 16 = 0x%x", Buf[16]);

   CHECK(Buf[438] == 31u, "inter comp_inter delta = %u", Buf[438]);
   CHECK(Buf[445] == 32u, "inter comp_ref delta = %u", Buf[445]);
   CHECK(Buf[449] == 33u, "inter single_ref delta = %u", Buf[449]);

   /* 前半其余字节全 0；后半 378..496 除这三个差分字节外全 0。 */
   for (i = 0u; i < VCODEC_VP9_DELTA_INTER_FLAG_END; i++) {
      uint8_t e = (i == 14u) ? 0x40u : (i == 15u) ? 0x20u :
                  (i == 16u) ? 0x02u : 0u;

      CHECK(Buf[i] == e, "inter flag byte %u = 0x%x, expected 0x%x", i,
            Buf[i], e);
   }
   for (i = 378u; i < 496u; i++) {
      uint8_t e = (i == 438u) ? 31u : (i == 445u) ? 32u :
                  (i == 449u) ? 33u : 0u;

      CHECK(Buf[i] == e, "inter ref byte %u = %u, expected %u", i, Buf[i], e);
   }
}

/*
 * 运动矢量各段的更新：联合、符号、类别树、类别 0、高位逐位、类别 0 小数
 * 位、小数位、类别 0 高精度位、高精度位各一项（两分量各取若干），核对标
 * 志位与差分字节。运动矢量段 69 项按同字段两分量相邻排（联合 0..2、符号
 * 3..4、类别树 5..24、类别 0 25..26、高位逐位 27..46、类别 0 小数位
 * 47..58、小数位 59..64、类别 0 高精度 65..66、高精度 67..68），差分字节
 * 是段起点 2672 加展平项号，标志位是位 2352 加展平项号。各项手算：
 *   - Joint[1]：项 1，位 2353 = 字节 294 的第 1 位；差分 2673。
 *   - Comp[0].Sign：项 3，位 2355 = 字节 294 的第 3 位（两项同字节
 *     0x0A）；差分 2675。
 *   - Comp[1].Classes[5]：项 15 + 5 = 20，位 2372 = 字节 296 的第 4 位；
 *     差分 2692。
 *   - Comp[0].Class0：项 25，位 2377 = 字节 297 的第 1 位；差分 2697。
 *   - Comp[1].Bits[8]：项 37 + 8 = 45，位 2397 = 字节 299 的第 5 位；差
 *     分 2717。
 *   - Comp[1].Class0Fp[1][2]：项 53 + 3 + 2 = 58，位 2410 = 字节 301 的
 *     第 2 位；差分 2730。
 *   - Comp[0].Fp[1]：项 59 + 1 = 60，位 2412 = 字节 301 的第 4 位（两项
 *     同字节 0x14）；差分 2732。
 *   - Comp[1].Class0Hp：项 66，位 2418 = 字节 302 的第 2 位；差分 2738。
 *   - Comp[0].Hp：项 67，位 2419 = 字节 302 的第 3 位（两项同字节
 *     0x0C）；差分 2739。
 * 差分字节写解析解出的绝对概率（(7 位 << 1) | 1 的奇数，与码流取值同
 * 形）；未更新项的差分字节为 0。
 */
static void
test_delta_inter_mv_update (void)
{
   static uint8_t Buf[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;
   unsigned i;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));
   H.Mv.Joint[1].Update = 1u;
   H.Mv.Joint[1].Prob = 97u;
   H.Mv.Comp[0].Sign.Update = 1u;
   H.Mv.Comp[0].Sign.Prob = 129u;
   H.Mv.Comp[1].Classes[5].Update = 1u;
   H.Mv.Comp[1].Classes[5].Prob = 147u;
   H.Mv.Comp[0].Class0.Update = 1u;
   H.Mv.Comp[0].Class0.Prob = 157u;
   H.Mv.Comp[1].Bits[8].Update = 1u;
   H.Mv.Comp[1].Bits[8].Prob = 167u;
   H.Mv.Comp[1].Class0Fp[1][2].Update = 1u;
   H.Mv.Comp[1].Class0Fp[1][2].Prob = 177u;
   H.Mv.Comp[0].Fp[1].Update = 1u;
   H.Mv.Comp[0].Fp[1].Prob = 187u;
   H.Mv.Comp[1].Class0Hp.Update = 1u;
   H.Mv.Comp[1].Class0Hp.Prob = 197u;
   H.Mv.Comp[0].Hp.Update = 1u;
   H.Mv.Comp[0].Hp.Prob = 207u;
   delta_inter_ok(Buf, VCODEC_VP9_DELTA_SIZE, &H, &Seg);

   CHECK(Buf[294] == 0x0Au, "inter mv flag byte 294 = 0x%x", Buf[294]);
   CHECK(Buf[296] == 0x10u, "inter mv flag byte 296 = 0x%x", Buf[296]);
   CHECK(Buf[297] == 0x02u, "inter mv flag byte 297 = 0x%x", Buf[297]);
   CHECK(Buf[299] == 0x20u, "inter mv flag byte 299 = 0x%x", Buf[299]);
   CHECK(Buf[301] == 0x14u, "inter mv flag byte 301 = 0x%x", Buf[301]);
   CHECK(Buf[302] == 0x0Cu, "inter mv flag byte 302 = 0x%x", Buf[302]);

   CHECK(Buf[2673] == 97u, "inter mv joint delta = %u", Buf[2673]);
   CHECK(Buf[2675] == 129u, "inter mv sign delta = %u", Buf[2675]);
   CHECK(Buf[2692] == 147u, "inter mv classes delta = %u", Buf[2692]);
   CHECK(Buf[2697] == 157u, "inter mv class0 delta = %u", Buf[2697]);
   CHECK(Buf[2717] == 167u, "inter mv bits delta = %u", Buf[2717]);
   CHECK(Buf[2730] == 177u, "inter mv class0_fp delta = %u", Buf[2730]);
   CHECK(Buf[2732] == 187u, "inter mv fp delta = %u", Buf[2732]);
   CHECK(Buf[2738] == 197u, "inter mv class0_hp delta = %u", Buf[2738]);
   CHECK(Buf[2739] == 207u, "inter mv hp delta = %u", Buf[2739]);

   /* 标志半区除这六个字节外全 0；运动矢量段除这九个差分字节外全 0（未更
    * 新项写 0，基准概率不进表）。 */
   for (i = 0u; i < VCODEC_VP9_DELTA_INTER_FLAG_END; i++) {
      uint8_t e = (i == 294u) ? 0x0Au : (i == 296u) ? 0x10u :
                  (i == 297u) ? 0x02u : (i == 299u) ? 0x20u :
                  (i == 301u) ? 0x14u : (i == 302u) ? 0x0Cu : 0u;

      CHECK(Buf[i] == e, "inter flag byte %u = 0x%x, expected 0x%x", i,
            Buf[i], e);
   }
   for (i = VCODEC_VP9_DELTA_INTER_MV_OFFSET;
        i < VCODEC_VP9_DELTA_INTER_WRITTEN_SIZE; i++) {
      uint8_t e = (i == 2673u) ? 97u : (i == 2675u) ? 129u :
                  (i == 2692u) ? 147u : (i == 2697u) ? 157u :
                  (i == 2717u) ? 167u : (i == 2730u) ? 177u :
                  (i == 2732u) ? 187u : (i == 2738u) ? 197u :
                  (i == 2739u) ? 207u : 0u;

      CHECK(Buf[i] == e, "inter mv byte %u = %u, expected %u", i, Buf[i], e);
   }
}

/*
 * 帧间与帧内布局的差异点，各一例，同一份输入分别交给两个函数：
 *   - 分割：帧间帧的分割标志与差分取解析结果（标志位 11 = 字节 1 的第 3
 *     位，差分 320 + 11 = 331）；帧内布局跳过这两组（标志位为 0），同一槽
 *     位写关键帧固定表（272 起的 48 字节 kf partition）。
 *   - 帧间参考系数块：帧间布局与帧内参考相邻（标志块从字节 150 起、差分
 *     块从 1520 起），帧内布局隔关键帧 y/uv 十段（标志块从字节 138 起、
 *     差分块从 2656 起）。帧内参考一项同时核对两组的相对位置：帧间在字节
 *     134 / 差分 1514（块 7），帧内在字节 122 / 差分 1370。
 */
static void
test_delta_inter_vs_intra (void)
{
   static uint8_t BufI[VCODEC_VP9_DELTA_SIZE];
   static uint8_t BufA[VCODEC_VP9_DELTA_SIZE];
   VCODEC_VP9_HDR H;
   VCODEC_VP9_DELTA_SEG Seg;

   hdr_plain(&H);
   memset(&Seg, 0, sizeof(Seg));
   memset(Seg.Pred, 255u, sizeof(Seg.Pred));
   memset(Seg.Tree, 255u, sizeof(Seg.Tree));
   H.Partition[3][2].Update = 1u;
   H.Partition[3][2].Raw = 71u;
   H.Coef[0][0][1][0][0][0].Update = 1u;
   H.Coef[0][0][1][0][0][0].Raw = 52u;
   H.Coef[3][1][0][5][5][2].Update = 1u;
   H.Coef[3][1][0][5][5][2].Raw = 53u;
   delta_inter_ok(BufI, VCODEC_VP9_DELTA_SIZE, &H, &Seg);
   delta_ok(BufA, VCODEC_VP9_DELTA_SIZE, &H, &Seg);

   /* 分割例：展平项 3×3 + 2 = 11。帧间：位 11 = 字节 1 的第 3 位，差分
    * 320 + 11 = 331。帧内：标志位被跳过（字节 1 为 0），272 起直写关键帧
    * 分割表。段树槽两布局同来源、偏移不同：帧间 371..377，帧内 323..329。 */
   CHECK(BufI[1] == 0x08u, "inter partition flag byte 1 = 0x%x", BufI[1]);
   CHECK(BufI[331] == 71u, "inter partition delta = %u", BufI[331]);
   CHECK(BufA[1] == 0u, "intra partition flag byte 1 = 0x%x", BufA[1]);
   CHECK(memcmp(BufA + VCODEC_VP9_DELTA_PART_OFFSET,
                vcodec_vp9_kf_partition_probs,
                sizeof(vcodec_vp9_kf_partition_probs)) == 0,
         "intra kf partition differs");
   CHECK(memcmp(BufI + 371u, Seg.Tree, 7u) == 0, "inter seg tree differs");
   CHECK(memcmp(BufA + VCODEC_VP9_DELTA_SEGTREE_OFFSET, Seg.Tree, 7u) == 0,
         "intra seg tree differs");

   /* 系数例（帧间参考一项）：展平项 0，标志块首字节即其标志位。帧间：标
    * 志字节 150、差分 1520；帧内：标志字节 138、差分 2656。 */
   CHECK(BufI[150] == 0x01u, "inter coef inter-ref flag byte 150 = 0x%x",
         BufI[150]);
   CHECK(BufI[1520] == 52u, "inter coef inter-ref delta = %u", BufI[1520]);
   CHECK(BufA[138] == 0x01u, "intra coef inter-ref flag byte 138 = 0x%x",
         BufA[138]);
   CHECK(BufA[2656] == 52u, "intra coef inter-ref delta = %u", BufA[2656]);

   /* 系数例（帧内参考一项）：4×32 变换、色度、帧内参考、频带 5、上下文
    * 5、节点 2 = 展平项 107、块 7。块首帧间在 22 + 7×16 = 134 字节，项 107
    * 在第四段（块内位 96 + 26 = 122），落 134×8 + 122 = 字节 149 的第 2
    * 位；差分 496 + 7×128 + 96 + 26 = 1514。帧内布局同项：块首 122 字节，
    * 标志落字节 137，差分 352 + 896 + 122 = 1370。 */
   CHECK(BufI[149] == 0x04u, "inter coef intra-ref flag byte 149 = 0x%x",
         BufI[149]);
   CHECK(BufI[1514] == 53u, "inter coef intra-ref delta = %u", BufI[1514]);
   CHECK(BufA[137] == 0x04u, "intra coef intra-ref flag byte 137 = 0x%x",
         BufA[137]);
   CHECK(BufA[1370] == 53u, "intra coef intra-ref delta = %u", BufA[1370]);

   /* 帧间布局的系数差分两组相邻：帧内参考区 496..1519 内只有 1514 非零，
    * 帧间参考区 1520 起只有 1520 非零。 */
   for (unsigned i = VCODEC_VP9_DELTA_INTER_COEF_OFFSET;
        i < VCODEC_VP9_DELTA_INTER_COEF_INTER_OFFSET; i++) {
      uint8_t e = (i == 1514u) ? 53u : 0u;

      CHECK(BufI[i] == e, "inter coef intra byte %u = %u, expected %u", i,
            BufI[i], e);
   }
   for (unsigned i = VCODEC_VP9_DELTA_INTER_COEF_INTER_OFFSET;
        i < VCODEC_VP9_DELTA_INTER_UV_OFFSET; i++) {
      uint8_t e = (i == 1520u) ? 52u : 0u;

      CHECK(BufI[i] == e, "inter coef inter byte %u = %u, expected %u", i,
            BufI[i], e);
   }
}

/* ---- 跨帧状态（vcodec_vp9_state.c）---- */

/* VP9 跨帧状态的取值按 SDK 结构逐字段给（开发板实测见后文的码流用例）；
 * 无效表面用两种写法各输入一遍（Index7Bits 127 即 bPicEntry 0x7F，与
 * bPicEntry 0xFF）。 */

/* 一帧帧间显示帧的底稿：320×240，当前表面 3，参考全部无效。 */
static void
pic_default (DXVA_PicParams_VP9 *P)
{
   memset(P, 0, sizeof(*P));
   P->width = 320u;
   P->height = 240u;
   P->frame_type = 1u;
   P->show_frame = 1u;
   P->CurrPic.bPicEntry = 3u;
   memset(P->ref_frame_map, 0xFF, sizeof(P->ref_frame_map));
   memset(P->frame_refs, 0xFF, sizeof(P->frame_refs));
}

static void
state_ok (uint32_t Code)
{
   CHECK(Code == VCODEC_VP9_STATE_OK, "state call returned %u (%s)", Code,
         vcodec_vp9_state_reason_name(Code));
}

/* 底稿状态：四个上下文全有效、帧号各不相同、帧号计数 100、段图标志 1、
 * 上一帧 320×240 且显示。 */
static void
state_busy (VCODEC_VP9_STATE *S)
{
   state_ok(vcodec_vp9_state_init(S));
   S->CtxValid[0] = 1u;
   S->CtxValid[1] = 1u;
   S->CtxValid[2] = 1u;
   S->CtxValid[3] = 1u;
   S->CtxFrameNum[0] = 10u;
   S->CtxFrameNum[1] = 20u;
   S->CtxFrameNum[2] = 30u;
   S->CtxFrameNum[3] = 40u;
   S->FrameNum = 100u;
   S->LastWidth = 320u;
   S->LastHeight = 240u;
   S->LastShowFrame = 1u;
}

static void
test_state_init (void)
{
   VCODEC_VP9_STATE S;
   unsigned i;
   static const int8_t RefInit[4] = { 1, 0, -1, -1 };
   static const int8_t ModeInit[2] = { 0, 0 };

   CHECK(vcodec_vp9_state_init(NULL) == VCODEC_VP9_STATE_REJ_POINTER,
         "init(NULL) = %u", vcodec_vp9_state_init(NULL));

   memset(&S, 0xA5u, sizeof(S));
   state_ok(vcodec_vp9_state_init(&S));

   CHECK(S.SegIdFlip == 1u, "seg flip init %u", S.SegIdFlip);
   CHECK(S.PrevColmvAddr == 0u && S.LastColmvAddr == 0u,
         "colmv init %llu/%llu", (unsigned long long)S.PrevColmvAddr,
         (unsigned long long)S.LastColmvAddr);
   CHECK(S.FrameNum == 0u, "frame num init %u", S.FrameNum);
   CHECK(S.ColFrameNum == 0u && S.SegIdFrameNum == 0u,
         "col/segid init %u %u", S.ColFrameNum, S.SegIdFrameNum);
   for (i = 0u; i < 4u; i++)
      CHECK(S.CtxValid[i] == 0u, "ctx %u valid init %u", i, S.CtxValid[i]);
   for (i = 0u; i < 4u; i++)
      CHECK(S.CtxFrameNum[i] == 0u, "ctx %u frame num init %u", i,
            S.CtxFrameNum[i]);
   for (i = 0u; i < 128u; i++)
      CHECK(S.SurfaceFrameNum[i] == 0u, "surface %u frame num init %u", i,
            S.SurfaceFrameNum[i]);
   CHECK(memcmp(S.LastRefDeltas, RefInit, 4u) == 0,
         "ref deltas init = %d %d %d %d", S.LastRefDeltas[0],
         S.LastRefDeltas[1], S.LastRefDeltas[2], S.LastRefDeltas[3]);
   CHECK(memcmp(S.LastModeDeltas, ModeInit, 2u) == 0, "mode deltas init");
   CHECK(S.LastShowFrame == 0u && S.LastIntraOnly == 0u &&
            S.LastKey == 0u && S.LastSegEnabled == 0u,
         "last flags init %u %u %u %u", S.LastShowFrame, S.LastIntraOnly,
         S.LastKey, S.LastSegEnabled);
}

/*
 * 上下文复位全组合：关键帧、容错帧、intra_only 帧、
 * 普通帧间帧 × reset_frame_context 0～3。复位语义按规范（libvpx 的
 * setup_past_independence，MPP 解析器同式）：复位只发生在帧内帧与容错帧
 * 上；关键帧与容错帧四个全无效；intra_only 帧为 2 时只复位帧头给出的
 * frame_context_idx 那一个，为 0、1 不动；帧间帧任何 reset 值都不复位。
 * 帧内帧与容错帧一律用第 0 个上下文。
 */
static void
test_state_ctx_reset (void)
{
   static const struct {
      const char *Name;
      uint32_t KeyFrame;
      uint32_t IntraOnly;
      uint32_t Er;
   } Kinds[] = {
      { "key", 1u, 0u, 0u },
      { "error-resilient", 0u, 0u, 1u },
      { "intra-only", 0u, 1u, 0u },
      { "inter", 0u, 0u, 0u },
   };
   unsigned Kind, Reset;

   for (Kind = 0u; Kind < 4u; Kind++) {
      for (Reset = 0u; Reset < 4u; Reset++) {
         VCODEC_VP9_STATE S;
         VCODEC_VP9_FRAME F;
         DXVA_PicParams_VP9 P;
         uint32_t Ctx = (Kind == 3u) ? 2u : 0u;
         uint32_t ResetAll = (Kind == 0u || Kind == 1u ||
                              (Kind == 2u && Reset == 3u)) ? 1u : 0u;
         uint32_t ResetOne = (Kind == 2u && Reset == 2u) ? 1u : 0u;
         uint32_t Before[4];
         uint32_t ExpCtxValid, ExpRdIdx, ExpProbNum;
         unsigned i;

         state_busy(&S);
         pic_default(&P);
         /* frame_type 为 0 是关键帧、1 是帧间帧（SDK 的位定义）。 */
         P.frame_type = (Kinds[Kind].KeyFrame != 0u) ? 0u : 1u;
         P.intra_only = Kinds[Kind].IntraOnly;
         P.error_resilient_mode = Kinds[Kind].Er;
         P.reset_frame_context = Reset;
         P.frame_context_idx = 2u;
         P.refresh_frame_context = 1u;
         state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));

         /* 复位后的本地有效位（读侧用），提交后有效位再加 refresh。 */
         memcpy(Before, S.CtxValid, sizeof(Before));
         if (ResetAll != 0u) {
            Before[0] = 0u;
            Before[1] = 0u;
            Before[2] = 0u;
            Before[3] = 0u;
         } else if (ResetOne != 0u) {
            Before[2] = 0u;
         }

         /* 所有 intraFlag 帧（关键帧与 intra_only）恒从缺省概率表解码，哪怕
          * 上下文槽仍有效；帧间帧才按槽有效位读该上下文。 */
         ExpCtxValid = (Kind == 2u) ? 0u : Before[Ctx];
         ExpRdIdx = (ExpCtxValid != 0u) ? Ctx + 1u : 0u;
         ExpProbNum = (ExpCtxValid != 0u) ? S.CtxFrameNum[Ctx] : 0u;
         for (i = 0u; i < 4u; i++) {
            uint32_t Exp = Before[i];

            /* 无效的当前上下文按 refresh 置回有效；容错帧 refresh 强制
             * 0，保持无效。 */
            if (i == Ctx && Exp == 0u && Kind != 1u)
               Exp = 1u;
            CHECK(F.CtxValidNext[i] == Exp,
                  "%s reset %u: ctx %u valid next %u expected %u",
                  Kinds[Kind].Name, Reset, i, F.CtxValidNext[i], Exp);
         }
         CHECK(F.Ctx == Ctx, "%s reset %u: ctx %u expected %u",
               Kinds[Kind].Name, Reset, F.Ctx, Ctx);
         CHECK(F.CtxValid == ExpCtxValid, "%s reset %u: ctx valid %u exp %u",
               Kinds[Kind].Name, Reset, F.CtxValid, ExpCtxValid);
         CHECK(F.RdProbIdx == ExpRdIdx, "%s reset %u: rd idx %u exp %u",
               Kinds[Kind].Name, Reset, F.RdProbIdx, ExpRdIdx);
         CHECK(F.ProbFrameNum == ExpProbNum,
               "%s reset %u: prob frame num %u exp %u", Kinds[Kind].Name,
               Reset, F.ProbFrameNum, ExpProbNum);
         CHECK(F.WrProbIdx == Ctx + 1u, "%s reset %u: wr idx %u",
               Kinds[Kind].Name, Reset, F.WrProbIdx);
         /* 容错帧强制 refresh = 0，写回使能为 0；其余帧照主机的 refresh。 */
         CHECK(F.ProbSaveEn == (Kind == 1u ? 0u : 1u),
               "%s reset %u: save en %u", Kinds[Kind].Name, Reset,
               F.ProbSaveEn);
      }
   }

   /* intra_only 帧 reset 0、1 不复位且读第 0 个上下文：
    * 第 0 个上下文无效时读缺省表，refresh = 0 时保持无效。 */
   {
      VCODEC_VP9_STATE S;
      VCODEC_VP9_FRAME F;
      DXVA_PicParams_VP9 P;

      state_busy(&S);
      S.CtxValid[0] = 0u;
      pic_default(&P);
      P.intra_only = 1u;
      P.reset_frame_context = 0u;
      P.frame_context_idx = 2u;
      P.refresh_frame_context = 0u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.Ctx == 0u && F.CtxValid == 0u && F.RdProbIdx == 0u,
            "intra reset0 invalid ctx0: ctx %u valid %u rd %u", F.Ctx,
            F.CtxValid, F.RdProbIdx);
      CHECK(F.ProbFrameNum == 0u, "intra reset0 prob frame num %u",
            F.ProbFrameNum);
      CHECK(F.CtxValidNext[0] == 0u && F.CtxValidNext[2] == 1u,
            "intra reset0: next0 %u next2 %u", F.CtxValidNext[0],
            F.CtxValidNext[2]);
   }

   /* inter -> intra_only(reset_ctx=0, refresh=0) -> inter：intra_only 帧恒读缺省
    * 概率表（RdProbIdx=0、ProbFrameNum=0），不写回时槽 0 的有效位与帧号保留，
    * 后续帧间帧读回原上下文（帧号为帧间帧写回的那一帧，而非 intra_only 帧）。 */
   {
      VCODEC_VP9_STATE S;
      VCODEC_VP9_FRAME F;
      DXVA_PicParams_VP9 P;
      uint32_t SavedNum;

      state_busy(&S);
      pic_default(&P);
      P.frame_context_idx = 0u;
      P.refresh_frame_context = 1u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.CtxValid == 1u && F.RdProbIdx == 1u,
            "inter before intra: valid %u rd %u", F.CtxValid, F.RdProbIdx);
      vcodec_vp9_state_commit(&P, NULL, &S, &F);
      SavedNum = S.CtxFrameNum[0];
      CHECK(S.CtxValid[0] == 1u && SavedNum == F.FrameNum,
            "inter commit: valid %u num %u (frame %u)", S.CtxValid[0],
            SavedNum, F.FrameNum);

      pic_default(&P);
      P.intra_only = 1u;
      P.reset_frame_context = 0u;
      P.refresh_frame_context = 0u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.CtxValid == 0u && F.RdProbIdx == 0u && F.ProbFrameNum == 0u,
            "intra_only(reset0, refresh0) must read default: valid %u rd %u "
            "num %u", F.CtxValid, F.RdProbIdx, F.ProbFrameNum);
      CHECK(F.CtxValidNext[0] == 1u && F.CtxFrameNumNext[0] == SavedNum,
            "intra_only(reset0, refresh0) must keep ctx0: valid %u num %u "
            "(want 1, %u)", F.CtxValidNext[0], F.CtxFrameNumNext[0],
            SavedNum);
      vcodec_vp9_state_commit(&P, NULL, &S, &F);
      CHECK(S.CtxValid[0] == 1u && S.CtxFrameNum[0] == SavedNum,
            "after intra_only commit: valid %u num %u (want 1, %u)",
            S.CtxValid[0], S.CtxFrameNum[0], SavedNum);

      pic_default(&P);
      P.frame_context_idx = 0u;
      P.refresh_frame_context = 0u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.CtxValid == 1u && F.RdProbIdx == 1u &&
               F.ProbFrameNum == SavedNum,
            "inter after intra_only must reuse ctx0: valid %u rd %u num %u "
            "(want 1, 1, %u)", F.CtxValid, F.RdProbIdx, F.ProbFrameNum,
            SavedNum);
   }
}

/* 容错帧的强制（第 8 行）：refresh_frame_context 与
 * frame_parallel_decoding_mode 由库强制为 0 与 1，主机给 1 也一样。 */
static void
test_state_er_forced (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;

   state_busy(&S);
   S.CtxValid[0] = 0u;
   pic_default(&P);
   P.error_resilient_mode = 1u;
   P.refresh_frame_context = 1u;
   P.frame_parallel_decoding_mode = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.Ctx == 0u, "er ctx %u", F.Ctx);
   CHECK(F.ProbSaveEn == 0u, "er save en %u", F.ProbSaveEn);
   CHECK(F.RefreshEn == 0u, "er refresh en %u", F.RefreshEn);
   CHECK(F.CtxValidNext[0] == 0u, "er ctx0 stays invalid: %u",
         F.CtxValidNext[0]);

   /* 非容错帧的两位照主机给的值。 */
   pic_default(&P);
   P.refresh_frame_context = 0u;
   P.frame_parallel_decoding_mode = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ProbSaveEn == 0u && F.RefreshEn == 0u,
         "parallel frame: save %u refresh %u", F.ProbSaveEn, F.RefreshEn);
   pic_default(&P);
   P.refresh_frame_context = 1u;
   P.frame_parallel_decoding_mode = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ProbSaveEn == 1u && F.RefreshEn == 1u,
         "serial frame: save %u refresh %u", F.ProbSaveEn, F.RefreshEn);
}

/* 普通帧间帧的上下文选择：frame_context_idx 0～3 逐个用，有效时读该上下
 * 文，无效时读缺省表并置有效位、记帧号。 */
static void
test_state_ctx_select (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   unsigned Ctx;

   for (Ctx = 0u; Ctx < 4u; Ctx++) {
      state_busy(&S);
      S.CtxValid[Ctx] = 0u;
      pic_default(&P);
      P.frame_context_idx = Ctx;
      P.refresh_frame_context = 1u;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.Ctx == Ctx, "invalid ctx %u: got %u", Ctx, F.Ctx);
      CHECK(F.CtxValid == 0u && F.RdProbIdx == 0u && F.ProbFrameNum == 0u,
            "invalid ctx %u reads default: valid %u rd %u num %u", Ctx,
            F.CtxValid, F.RdProbIdx, F.ProbFrameNum);
      CHECK(F.CtxValidNext[Ctx] == 1u, "invalid ctx %u set by refresh: %u",
            Ctx, F.CtxValidNext[Ctx]);
      CHECK(F.WrProbIdx == Ctx + 1u, "invalid ctx %u wr idx %u", Ctx,
            F.WrProbIdx);
   }
   for (Ctx = 0u; Ctx < 4u; Ctx++) {
      state_busy(&S);
      pic_default(&P);
      P.frame_context_idx = Ctx;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.CtxValid == 1u && F.RdProbIdx == Ctx + 1u,
            "valid ctx %u: valid %u rd %u", Ctx, F.CtxValid, F.RdProbIdx);
      CHECK(F.ProbFrameNum == S.CtxFrameNum[Ctx],
            "valid ctx %u prob frame num %u exp %u", Ctx, F.ProbFrameNum,
            S.CtxFrameNum[Ctx]);
   }
}

/* 段图轮换四条件逐一：enabled 且 update_map、尺寸变化、
 * 帧内帧、容错帧。基准是不满足任何条件的帧间帧。 */
static void
test_state_seg_rotate (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;

   /* 基准：轮换标志 1，MPP 的 reg168 用第 0 块、reg169 用第 1 块。 */
   state_busy(&S);
   S.SegIdFrameNum = 88u;
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegUpdate == 0u && F.SegRotate == 0u,
         "baseline rotates: update %u", F.SegUpdate);
   CHECK(F.SegIdFrameNum == 88u, "baseline segid num %u", F.SegIdFrameNum);
   CHECK(F.SegBlockLast == 0u && F.SegBlockCur == 1u,
         "baseline blocks %u %u", F.SegBlockLast, F.SegBlockCur);

   /* enabled 且 update_map：缺 update_map 不轮换，两者都 1 才轮换。 */
   state_busy(&S);
   pic_default(&P);
   P.stVP9Segments.enabled = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 0u, "enabled without update_map rotates");
   P.stVP9Segments.update_map = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u && F.SegUpdate == 1u,
         "enabled+update_map: rotate %u update %u", F.SegRotate, F.SegUpdate);
   CHECK(F.SegIdFrameNum == 0u, "rotation segid num %u", F.SegIdFrameNum);
   CHECK(F.SegBlockLast == 0u && F.SegBlockCur == 1u,
         "rotation blocks use pre-flip flag: %u %u", F.SegBlockLast,
         F.SegBlockCur);

   /* 尺寸变化：宽或高不同即轮换。 */
   state_busy(&S);
   pic_default(&P);
   P.height = 241u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "height change rotates");
   CHECK(F.SizeEq == 0u, "height change size eq %u", F.SizeEq);
   state_busy(&S);
   pic_default(&P);
   P.width = 321u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "width change rotates");

   /* 帧内帧（关键帧或 intra_only）轮换。 */
   state_busy(&S);
   pic_default(&P);
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "key frame rotates");
   state_busy(&S);
   pic_default(&P);
   P.intra_only = 1u;
   P.show_frame = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "intra_only frame rotates");

   /* 容错帧轮换。 */
   state_busy(&S);
   pic_default(&P);
   P.error_resilient_mode = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 1u, "error resilient rotates");

   /* 轮换提交后标志翻转，下一帧按翻转后的标志选块；段图帧号记轮换帧。 */
   state_busy(&S);
   S.FrameNum = 40u;
   pic_default(&P);
   P.stVP9Segments.enabled = 1u;
   P.stVP9Segments.update_map = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.SegIdFlip == 0u && S.SegIdFrameNum == 41u,
         "after rotation: flip %u segid num %u", S.SegIdFlip, S.SegIdFrameNum);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegRotate == 0u, "frame after rotation rotates again");
   CHECK(F.SegBlockLast == 1u && F.SegBlockCur == 0u,
         "blocks after rotation %u %u", F.SegBlockLast, F.SegBlockCur);
   CHECK(F.SegIdFrameNum == 41u, "segid num after rotation %u",
         F.SegIdFrameNum);
}

/* 帧号计数 1～0xffff 循环与四个帧号寄存器的取值（第 26 行）。 */
static void
test_state_frame_num (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_VP9_SURFACE Surfs[128];

   memset(Surfs, 0, sizeof(Surfs));
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.FrameNum == 1u, "first frame num %u", F.FrameNum);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.FrameNum == 1u, "committed frame num %u", S.FrameNum);
   CHECK(S.SurfaceFrameNum[3] == 1u, "surface 3 frame num %u",
         S.SurfaceFrameNum[3]);

   /* 帧号循环：0xffff 之后回到 1。 */
   S.FrameNum = 0xffffu;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.FrameNum == 1u, "wrapped frame num %u", F.FrameNum);

   /* col 帧号（reg098）：还没有显示帧时取当前帧号，有显示帧后锁存。 */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   P.show_frame = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ColFrameNum == F.FrameNum, "no show frame: col num %u vs %u",
         F.ColFrameNum, F.FrameNum);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.ColFrameNum == 0u, "hidden frame latched col num %u",
         S.ColFrameNum);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ColFrameNum == F.FrameNum, "after hidden: col num %u vs %u",
         F.ColFrameNum, F.FrameNum);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.ColFrameNum == 2u, "show frame latched col num %u", S.ColFrameNum);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ColFrameNum == 2u, "latched col num %u", F.ColFrameNum);

   /* 参考帧号（reg095～097）：取参考表面最近一次解码的帧号。 */
   Surfs[5].ColmvAddress = 0x5000u;
   pic_default(&P);
   P.CurrPic.bPicEntry = 5u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.SurfaceFrameNum[5] == 3u, "surface 5 frame num %u",
         S.SurfaceFrameNum[5]);
   pic_default(&P);
   P.frame_refs[0].bPicEntry = 5u;
   P.ref_frame_map[2].bPicEntry = 5u;
   P.ref_frame_coded_width[2] = 640u;
   P.ref_frame_coded_height[2] = 480u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.RefFrameNum[0] == 3u, "ref 0 frame num %u", F.RefFrameNum[0]);

   /* 无效 CurrPic（Index7Bits 127，bPicEntry 0xFF 同义）的提交：帧间显示帧
    * 本应换置 colmv，但帧号正常前进，表面帧号不记、上一帧 colmv 不换置。 */
   S.SurfaceFrameNum[127] = 0x5A5Au;
   Surfs[127].ColmvAddress = 0xBAD00000ull;
   P.CurrPic.bPicEntry = 0xFFu;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(F.ColmvSwap == 1u && S.FrameNum == 4u &&
            S.SurfaceFrameNum[127] == 0x5A5Au &&
            S.PrevColmvAddr == 0x5000u,
         "invalid curr pic commit: swap %u num %u surf num %u colmv %llu",
         F.ColmvSwap, S.FrameNum, S.SurfaceFrameNum[127],
         (unsigned long long)S.PrevColmvAddr);
}

/* 参考与缩放（第 18、19、28 行）：无效参考的两种写法、找不到槽、同一表面
 * 占多槽、缩放恰在边界与越界。 */
static void
test_state_refs (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_LAYOUT_ERROR Err;

   /* 三个参考全部无效：缺失位图 7，填当前帧尺寸，缩放恰为 1。 */
   state_busy(&S);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.MissingMask == 7u, "all invalid: mask %u", F.MissingMask);
   for (unsigned Ref = 0u; Ref < 3u; Ref++) {
      CHECK(F.RefWidth[Ref] == 320u && F.RefHeight[Ref] == 240u,
            "all invalid ref %u dims %ux%u", Ref, F.RefWidth[Ref],
            F.RefHeight[Ref]);
      CHECK(F.ScaleHor[Ref] == (1u << 14) && F.ScaleVer[Ref] == (1u << 14),
            "all invalid ref %u scale %u %u", Ref, F.ScaleHor[Ref],
            F.ScaleVer[Ref]);
      CHECK(F.RefFrameNum[Ref] == 0u, "all invalid ref %u num %u", Ref,
            F.RefFrameNum[Ref]);
   }

   /* bPicEntry 0x7F（Index7Bits 127、AssociatedFlag 0）同样无效。 */
   state_busy(&S);
   pic_default(&P);
   P.frame_refs[0].bPicEntry = 0x7Fu;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK((F.MissingMask & 1u) == 1u, "bPicEntry 0x7F counts as invalid: %u",
         F.MissingMask);

   /* 有效参考：表面号找槽取编码宽高；同一表面占两槽取任一。缺失帧号取
    * 该表面最近一次解码的帧号。 */
   state_busy(&S);
   S.SurfaceFrameNum[5] = 77u;
   pic_default(&P);
   P.frame_refs[0].bPicEntry = 5u;
   P.ref_frame_map[2].bPicEntry = 5u;
   P.ref_frame_coded_width[2] = 640u;
   P.ref_frame_coded_height[2] = 480u;
   P.ref_frame_map[4].bPicEntry = 5u;
   P.ref_frame_coded_width[4] = 640u;
   P.ref_frame_coded_height[4] = 480u;
   P.frame_refs[2].bPicEntry = 9u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK((F.MissingMask & 1u) == 0u, "valid ref 0 flagged missing: %u",
         F.MissingMask);
   CHECK(F.RefWidth[0] == 640u && F.RefHeight[0] == 480u,
         "valid ref 0 dims %ux%u", F.RefWidth[0], F.RefHeight[0]);
   CHECK(F.ScaleHor[0] == 32768u && F.ScaleVer[0] == 32768u,
         "valid ref 0 scale %u %u", F.ScaleHor[0], F.ScaleVer[0]);
   CHECK(F.RefFrameNum[0] == 77u, "valid ref 0 frame num %u",
         F.RefFrameNum[0]);
   CHECK((F.MissingMask & 4u) == 4u, "unmapped surface flagged missing: %u",
         F.MissingMask);
   CHECK(F.RefWidth[2] == 320u && F.RefHeight[2] == 240u,
         "unmapped ref dims %ux%u", F.RefWidth[2], F.RefHeight[2]);

   /* 缩放恰在边界与越界（第 19 行）：本帧 1024×256，参考恰 2 倍、恰 1/2、
    * 本帧恰为参考 16 倍都收；超出 2 倍、不足 1/16 拒绝。 */
   state_busy(&S);
   pic_default(&P);
   P.width = 1024u;
   P.height = 256u;
   P.frame_refs[0].bPicEntry = 1u;
   P.ref_frame_map[0].bPicEntry = 1u;
   P.ref_frame_coded_width[0] = 2048u;
   P.ref_frame_coded_height[0] = 512u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(F.ScaleHor[0] == 32768u && F.ScaleVer[0] == 32768u,
         "2x ref scale %u %u", F.ScaleHor[0], F.ScaleVer[0]);
   P.ref_frame_coded_width[0] = 512u;
   P.ref_frame_coded_height[0] = 128u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(F.ScaleHor[0] == 8192u && F.ScaleVer[0] == 8192u,
         "1/2 ref scale %u %u", F.ScaleHor[0], F.ScaleVer[0]);
   P.ref_frame_coded_width[0] = 64u;
   P.ref_frame_coded_height[0] = 16u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(F.ScaleHor[0] == 1024u && F.ScaleVer[0] == 1024u,
         "1/16 ref scale %u %u", F.ScaleHor[0], F.ScaleVer[0]);

   P.ref_frame_coded_width[0] = 2049u;
   P.ref_frame_coded_height[0] = 512u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
               VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL && strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 2049u,
         "over 2x width: code %u field %s value %u",
         vcodec_vp9_state_frame(&P, &S, &F, &Err), Err.Field, Err.Value);
   P.ref_frame_coded_width[0] = 63u;
   P.ref_frame_coded_height[0] = 16u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
               VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 63u,
         "under 1/16 width rejected: field %s value %u", Err.Field, Err.Value);
   P.ref_frame_coded_width[0] = 2048u;
   P.ref_frame_coded_height[0] = 513u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
               VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_height") == 0 &&
            Err.Value == 513u,
         "over 2x height rejected: field %s value %u", Err.Field, Err.Value);
   P.ref_frame_coded_width[0] = 64u;
   P.ref_frame_coded_height[0] = 15u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
               VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_height") == 0 &&
            Err.Value == 15u,
         "under 1/16 height rejected: field %s value %u", Err.Field,
         Err.Value);
}

/*
 * 帧内帧的参考：关键帧把分辨率从 1920×1080 降到 640×360（超过 2 倍），宿主
 * 沿用上一帧的 frame_refs（三个参考都指向 1920×1080 的表面 5，FFmpeg 的
 * dxva2_vp9 与 Chromium 都会这样填）。帧内帧正常查槽、取参考宽高与帧号，
 * 不核尺寸界、不算缩放；同一组参考放在帧间帧上按尺寸界拒绝。intra_only
 * 帧与关键帧相同。帧内帧上无效参考仍记进内部的缺失位图（写表层回退地址）。
 */
static void
test_state_intra_refs (void)
{
   VCODEC_VP9_STATE    S;
   VCODEC_VP9_FRAME    F;
   DXVA_PicParams_VP9  P;
   VCODEC_LAYOUT_ERROR Err;
   unsigned            Ref, Kind;

   for (Kind = 0u; Kind < 2u; Kind++) {
      state_busy(&S);
      S.SurfaceFrameNum[5] = 55u;
      pic_default(&P);
      P.width = 640u;
      P.height = 360u;
      if (Kind == 0u) {
         P.frame_type = 0u;
      } else {
         P.intra_only = 1u;
         P.show_frame = 0u;
      }
      P.ref_frame_map[0].bPicEntry = 5u;
      P.ref_frame_coded_width[0] = 1920u;
      P.ref_frame_coded_height[0] = 1080u;
      for (Ref = 0u; Ref < 3u; Ref++)
         P.frame_refs[Ref].bPicEntry = 5u;

      memset(&Err, 0, sizeof(Err));
      CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) == VCODEC_VP9_STATE_OK,
            "intra kind %u downscale: rejected %s field %s value %u", Kind,
            vcodec_vp9_state_reason_name(Err.Code),
            Err.Field != NULL ? Err.Field : "(null)", Err.Value);
      CHECK(F.MissingMask == 0u, "intra kind %u: mask %u", Kind,
            F.MissingMask);
      for (Ref = 0u; Ref < 3u; Ref++) {
         CHECK(F.RefWidth[Ref] == 1920u && F.RefHeight[Ref] == 1080u,
               "intra kind %u ref %u dims %ux%u", Kind, Ref, F.RefWidth[Ref],
               F.RefHeight[Ref]);
         CHECK(F.ScaleHor[Ref] == 0u && F.ScaleVer[Ref] == 0u,
               "intra kind %u ref %u scale %u %u", Kind, Ref,
               F.ScaleHor[Ref], F.ScaleVer[Ref]);
         CHECK(F.RefFrameNum[Ref] == 55u, "intra kind %u ref %u num %u",
               Kind, Ref, F.RefFrameNum[Ref]);
      }
   }

   /* 同一组参考在帧间帧上：1920 超过 640 的 2 倍，拒绝。 */
   state_busy(&S);
   pic_default(&P);
   P.width = 640u;
   P.height = 360u;
   P.ref_frame_map[0].bPicEntry = 5u;
   P.ref_frame_coded_width[0] = 1920u;
   P.ref_frame_coded_height[0] = 1080u;
   for (Ref = 0u; Ref < 3u; Ref++)
      P.frame_refs[Ref].bPicEntry = 5u;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 1920u,
         "inter downscale: field %s value %u",
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);

   /* 关键帧上参考全部无效：内部缺失位图 7，缩放保持写表层回退用的 1<<14。 */
   state_busy(&S);
   pic_default(&P);
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.MissingMask == 7u, "key all invalid: internal mask %u",
         F.MissingMask);

   /* 两个指针为空时字段名分别写 in 与 state。 */
   CHECK(vcodec_vp9_state_frame(NULL, &S, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_POINTER &&
            Err.Field != NULL && strcmp(Err.Field, "in") == 0,
         "null in: field %s", Err.Field != NULL ? Err.Field : "(null)");
   CHECK(vcodec_vp9_state_frame(&P, NULL, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_POINTER &&
            Err.Field != NULL && strcmp(Err.Field, "state") == 0,
         "null state: field %s", Err.Field != NULL ? Err.Field : "(null)");
}

/*
 * 上一帧段使能照 MPP 保持（hal_vp9d_vdpu34x.c 的两步赋值：帧内帧先清 0，
 * 提交时只在标志为 0 时取本帧的 enabled）：关键帧段关 → 帧间帧段开 → 两帧
 * 段关的帧间帧仍读到 1 → 下一个关键帧 reg075 读到 0，提交时取它自己的
 * enabled → 段关的关键帧提交后回到 0。
 */
static void
test_state_seg_sticky (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   static const struct {
      uint8_t Key;
      uint8_t Enabled;
      uint8_t ExpectRegister;   /* 本帧 reg075 位 16 */
      uint8_t ExpectCommitted;  /* 提交后的 LastSegEnabled */
   } Seq[] = {
      { 1u, 0u, 0u, 0u },
      { 0u, 1u, 0u, 1u },
      { 0u, 0u, 1u, 1u },
      { 0u, 0u, 1u, 1u },
      { 1u, 1u, 0u, 1u },
      { 0u, 0u, 1u, 1u },
      { 1u, 0u, 0u, 0u },
      { 0u, 0u, 0u, 0u },
   };
   unsigned i;

   state_ok(vcodec_vp9_state_init(&S));
   for (i = 0u; i < sizeof(Seq) / sizeof(Seq[0]); i++) {
      pic_default(&P);
      P.frame_type = (Seq[i].Key != 0u) ? 0u : 1u;
      P.stVP9Segments.enabled = Seq[i].Enabled;
      state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
      CHECK(F.SegEnLast == Seq[i].ExpectRegister,
            "seg sticky frame %u: reg075 seg en %u expected %u", i,
            F.SegEnLast, Seq[i].ExpectRegister);
      vcodec_vp9_state_commit(&P, NULL, &S, &F);
      CHECK(S.LastSegEnabled == Seq[i].ExpectCommitted,
            "seg sticky frame %u: committed %u expected %u", i,
            S.LastSegEnabled, Seq[i].ExpectCommitted);
   }
}

/* 上一帧信息与段图、colmv 的跨帧流转（第 20、22、23 行）。 */
static void
test_state_last_info (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_VP9_SURFACE Surfs[128];

   memset(Surfs, 0, sizeof(Surfs));
   Surfs[3].ColmvAddress = 0x12345600ull;
   Surfs[4].ColmvAddress = 0x12345A00ull;

   /* 第一帧（帧间显示）：reg075、reg094 取初值，尺寸相同标志 0，colmv
    * 不换置（上一帧未显示）。 */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   P.CurrPic.bPicEntry = 3u;
   P.ref_deltas[0] = 1;
   P.ref_deltas[1] = 0;
   P.ref_deltas[2] = -1;
   P.ref_deltas[3] = -1;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ShowLast == 0u && F.IntraOnlyLast == 0u && F.SegEnLast == 0u,
         "first frame last flags %u %u %u", F.ShowLast, F.IntraOnlyLast,
         F.SegEnLast);
   CHECK(F.SizeEq == 0u, "first frame size eq %u", F.SizeEq);
   CHECK(F.RefDeltas28 == 0x0FFFC001u,
         "first frame ref deltas 0x%x", F.RefDeltas28);
   CHECK(F.ModeDeltas14 == 0u, "first frame mode deltas %u", F.ModeDeltas14);
   CHECK(F.PrevColmvAddr == 0u, "first frame prev colmv %llu",
         (unsigned long long)F.PrevColmvAddr);
   CHECK(F.ColmvSwap == 0u, "first frame colmv swap %u", F.ColmvSwap);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastShowFrame == 1u && S.LastWidth == 320u && S.LastHeight == 240u,
         "committed last info %u %u %u", S.LastShowFrame, S.LastWidth,
         S.LastHeight);
   CHECK(S.PrevColmvAddr == 0x12345600ull,
         "first frame initializes prev colmv to the current surface: %llu",
         (unsigned long long)S.PrevColmvAddr);

   /* 第二帧：上一帧显示且尺寸相同；寄存器仍取第一帧的 delta，参考 colmv
    * 仍取第一帧；当前帧的地址只记为最近输出，供下一帧使用。 */
   pic_default(&P);
   P.CurrPic.bPicEntry = 4u;
   P.ref_deltas[0] = -3;
   P.ref_deltas[1] = -2;
   P.ref_deltas[2] = 1;
   P.ref_deltas[3] = 0;
   P.mode_deltas[0] = -1;
   P.mode_deltas[1] = 5;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.ShowLast == 1u && F.SizeEq == 1u, "second frame %u %u", F.ShowLast,
         F.SizeEq);
   CHECK(F.RefDeltas28 == 0x0FFFC001u, "second frame ref deltas 0x%x",
         F.RefDeltas28);
   CHECK(F.ModeDeltas14 == 0u, "second frame mode deltas 0x%x",
         F.ModeDeltas14);
   CHECK(F.ColmvSwap == 1u, "second frame colmv swap %u", F.ColmvSwap);
   CHECK(F.PrevColmvAddr == 0x12345600ull,
         "second frame reads the first frame colmv %llu",
         (unsigned long long)F.PrevColmvAddr);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.PrevColmvAddr == 0x12345600ull,
         "second frame keeps the first frame as its colmv reference: %llu",
         (unsigned long long)S.PrevColmvAddr);
   CHECK(S.LastColmvAddr == 0x12345A00ull,
         "second frame records its own colmv for the next frame: %llu",
         (unsigned long long)S.LastColmvAddr);
   CHECK(S.LastRefDeltas[0] == -3 && S.LastRefDeltas[1] == -2 &&
            S.LastRefDeltas[2] == 1 && S.LastRefDeltas[3] == 0,
         "committed ref deltas %d %d %d %d", S.LastRefDeltas[0],
         S.LastRefDeltas[1], S.LastRefDeltas[2], S.LastRefDeltas[3]);
   CHECK(S.LastModeDeltas[0] == -1 && S.LastModeDeltas[1] == 5,
         "committed mode deltas %d %d", S.LastModeDeltas[0],
         S.LastModeDeltas[1]);

   /* 第三帧（帧间）：此时寄存器取第二帧提交的 delta，4 × 7 位与 2 × 7 位
    * 各打包一次（-3 为 0x7D、-2 为 0x7E、-1 为 0x7F）。 */
   pic_default(&P);
   P.CurrPic.bPicEntry = 4u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.RefDeltas28 == 0x00007F7Du, "third frame ref deltas 0x%x",
         F.RefDeltas28);
   CHECK(F.ModeDeltas14 == 0x000002FFu, "third frame mode deltas 0x%x",
         F.ModeDeltas14);
   CHECK(F.PrevColmvAddr == 0x12345A00ull,
         "third frame advances to the second frame colmv: %llu",
         (unsigned long long)F.PrevColmvAddr);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);

   /* 第四帧是关键帧：reg094 与 mode_deltas 写 0；reg075 的
    * last_intra_only 按本帧置 1，reg103 的 last_key_frame_flag 仍取上一帧
    * 的值（0），colmv 不换置；提交后上一帧帧内置 1。 */
   pic_default(&P);
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.RefDeltas28 == 0u && F.ModeDeltas14 == 0u,
         "intra frame deltas %u %u", F.RefDeltas28, F.ModeDeltas14);
   CHECK(F.IntraOnlyLast == 1u && F.LastIntraOnlyFlag == 0u &&
         F.LastKeyFlag == 0u,
         "intra frame reg075/reg103 flags %u/%u/%u",
         F.IntraOnlyLast, F.LastIntraOnlyFlag, F.LastKeyFlag);
   CHECK(F.ColmvSwap == 0u, "intra frame colmv swap %u", F.ColmvSwap);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastIntraOnly == 1u && S.LastKey == 1u,
         "committed last intra/key %u/%u", S.LastIntraOnly, S.LastKey);
   CHECK(S.PrevColmvAddr == 0x12345A00ull,
         "intra frame keeps prev colmv %llu", (unsigned long long)S.PrevColmvAddr);

   /* 第五帧 intra_only：上一帧是 KEY，reg103 的 last_key_frame_flag 为 1；
    * 上一帧的段 feature 掩码与数据随提交更新并在下一帧输出。 */
   pic_default(&P);
   P.intra_only = 1u;
   P.show_frame = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastKeyFlag == 1u, "intra_only last key flag %u",
         F.LastKeyFlag);
   P.stVP9Segments.enabled = 1u;
   P.stVP9Segments.update_map = 1u;
   P.stVP9Segments.abs_delta = 1u;
   P.stVP9Segments.feature_mask[2] = 0x1u;
   P.stVP9Segments.feature_data[2][0] = -40;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastAbsDelta == 0u, "feature abs delta from state %u",
         F.LastAbsDelta);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastKey == 0u && S.LastIntraOnly == 1u,
         "committed intra_only last key/intra %u/%u", S.LastKey,
         S.LastIntraOnly);
   CHECK(S.LastSegEnabled == 1u && S.LastAbsDelta == 1u,
         "committed seg %u %u", S.LastSegEnabled, S.LastAbsDelta);
   CHECK(S.LastFeatureMask[2] == 0x1u && S.LastFeatureData[2][0] == -40,
         "committed feature mask/data %u %d", S.LastFeatureMask[2],
         S.LastFeatureData[2][0]);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegEnLast == 1u, "seg en last %u", F.SegEnLast);
   CHECK(F.LastFeatureMask[2] == 0x1u && F.LastFeatureData[2][0] == -40,
         "frame feature mask/data %u %d", F.LastFeatureMask[2],
         F.LastFeatureData[2][0]);
   CHECK(F.LastAbsDelta == 1u, "frame abs delta %u", F.LastAbsDelta);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);

   /* 段已启用后的关键帧：MPP 的 hal_vp9d_vdpu34x.c 在写 reg075 前把
    * segmentation_enable_lstframe 清 0、last_intra_only 置 1；reg103 仍取
    * 上一帧（这里的帧间帧）状态。 */
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.SegEnLast == 0u && F.IntraOnlyLast == 1u &&
         F.LastIntraOnlyFlag == 0u && F.LastKeyFlag == 0u,
         "key after segmentation: reg075 seg/intra %u/%u reg103 key %u/%u",
         F.SegEnLast, F.IntraOnlyLast, F.LastIntraOnlyFlag, F.LastKeyFlag);
}

/* reg103 bit30（LastKeyFlag）与 reg075 bit18（IntraOnlyLast）的区分：
 *   ① KEY（frame_type=0）-> inter：LastKeyFlag=1，IntraOnlyLast=1；
 *   ② intra_only（frame_type=1, intra_only=1）-> inter：LastKeyFlag=0，
 *      IntraOnlyLast=1；
 *   ③ inter -> inter：两者都是 0。 */
static void
test_state_last_key_vs_intra_only (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_VP9_SURFACE Surfs[128];

   memset(Surfs, 0, sizeof(Surfs));

   /* ① KEY -> inter */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   P.frame_type = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastKey == 1u && S.LastIntraOnly == 1u,
         "last key->inter state key/intra %u/%u", S.LastKey, S.LastIntraOnly);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastKeyFlag == 1u && F.IntraOnlyLast == 1u,
         "last key->inter flags key=%u intra=%u", F.LastKeyFlag,
         F.IntraOnlyLast);

   /* ② intra_only -> inter */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   P.frame_type = 1u;
   P.intra_only = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastKey == 0u && S.LastIntraOnly == 1u,
         "last intra_only->inter state key/intra %u/%u", S.LastKey,
         S.LastIntraOnly);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastKeyFlag == 0u && F.IntraOnlyLast == 1u,
         "last intra_only->inter flags key=%u intra=%u", F.LastKeyFlag,
         F.IntraOnlyLast);

   /* ③ inter -> inter */
   state_ok(vcodec_vp9_state_init(&S));
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.LastKey == 0u && S.LastIntraOnly == 0u,
         "last inter->inter state key/intra %u/%u", S.LastKey,
         S.LastIntraOnly);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.LastKeyFlag == 0u && F.IntraOnlyLast == 0u,
         "last inter->inter flags key=%u intra=%u", F.LastKeyFlag,
         F.IntraOnlyLast);
}

/* 关键帧、隐藏帧、显示帧的 colmv 次序：MPP 的 pre_mv_base_addr 只在上一帧
 * 显示时取最近一次输出的地址，隐藏帧自己的地址不能提前变成参考。 */
static void
test_state_colmv_hidden (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_VP9_SURFACE Surfs[128];

   memset(Surfs, 0, sizeof(Surfs));
   Surfs[0].ColmvAddress = 0x1000u;
   Surfs[1].ColmvAddress = 0x2000u;
   Surfs[2].ColmvAddress = 0x3000u;
   state_ok(vcodec_vp9_state_init(&S));

   pic_default(&P);
   P.frame_type = 0u;
   P.CurrPic.bPicEntry = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.PrevColmvAddr == 0u, "first key has no colmv fallback yet");
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.PrevColmvAddr == 0x1000u && S.LastColmvAddr == 0x1000u,
         "key initializes colmv state %llu/%llu",
         (unsigned long long)S.PrevColmvAddr,
         (unsigned long long)S.LastColmvAddr);

   pic_default(&P);
   P.show_frame = 0u;
   P.CurrPic.bPicEntry = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.PrevColmvAddr == 0x1000u && F.ColmvSwap == 1u,
         "hidden frame reads key colmv %llu", (unsigned long long)F.PrevColmvAddr);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.PrevColmvAddr == 0x1000u && S.LastColmvAddr == 0x2000u,
         "hidden commit keeps reference but records output %llu/%llu",
         (unsigned long long)S.PrevColmvAddr,
         (unsigned long long)S.LastColmvAddr);

   pic_default(&P);
   P.CurrPic.bPicEntry = 2u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.PrevColmvAddr == 0x1000u && F.ColmvSwap == 0u,
         "frame after hidden still reads key colmv %llu",
         (unsigned long long)F.PrevColmvAddr);
   vcodec_vp9_state_commit(&P, Surfs, &S, &F);
   CHECK(S.PrevColmvAddr == 0x1000u && S.LastColmvAddr == 0x3000u,
         "shown commit records its output %llu/%llu",
         (unsigned long long)S.PrevColmvAddr,
         (unsigned long long)S.LastColmvAddr);

   pic_default(&P);
   P.CurrPic.bPicEntry = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.PrevColmvAddr == 0x3000u && F.ColmvSwap == 1u,
         "frame after a shown frame advances colmv %llu",
         (unsigned long long)F.PrevColmvAddr);
}

/*
 * 一张帧的帧头取值（用于真实输入的跨帧单测）：帧型、容错、显示、段的三个
 * 开关、宽高与 refresh_frame_flags；三个参考固定取 ref_frame_idx 0、1、2。
 */
typedef struct {
   uint8_t  Key;
   uint8_t  ErrorRes;
   uint8_t  Show;
   uint8_t  Seg;
   uint8_t  UpdateMap;
   uint8_t  Temporal;
   uint16_t Width;
   uint16_t Height;
   uint8_t  Refresh;
} HDR_ROW;

/*
 * libvpx 一致性码流 vp90-2-21-resize_inter_320x180_5_1-2.webm 第 0～10 帧的非
 * 压缩头，按 VP9 规范第 6.2 节逐帧解析该码流（本机
 * ext-src/libvpx-vp9-resize/vp90-2-21-resize_inter_320x180_5_1-2.webm）的
 * 非压缩头所得：全部帧容错，第 0 帧关键帧，第 1～9 帧开段且
 * update_map、temporal_update 都为 1（自适应量化的循环刷新），第 10 帧变到
 * 160×90、关段、refresh 0x03。开发板实测第 0～7 帧通过、第 8 帧起输出不同。
 */
static const HDR_ROW hdr_resize_320x180[11] = {
   { 1u, 1u, 1u, 0u, 0u, 0u, 320u, 180u, 0xFFu },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 1u, 1u, 1u, 320u, 180u, 0x01u },
   { 0u, 1u, 1u, 0u, 0u, 0u, 160u,  90u, 0x03u },
};

/*
 * libvpx 一致性码流 vp90-2-09-aq2.webm 第 0、1 帧的非压缩头，按 VP9 规范
 * 第 6.2 节逐帧解析该码流（本机 ext-src/libvpx-vp9-full/vp90-2-09-aq2.webm）
 * 的非压缩头所得：第 0 帧关键帧、不容错、开段且 update_map 1；第 1 帧是不容错的隐藏帧间帧，开段且
 * update_map、temporal_update 都为 1，用上一帧段号作预测（这份码流里这样的帧
 * 是第 1、15、29、43、69、81 帧），refresh 0x04。开发板实测 100 帧逐帧通过。
 */
static const HDR_ROW hdr_aq2[2] = {
   { 1u, 0u, 1u, 1u, 1u, 0u, 352u, 240u, 0xFFu },
   { 0u, 0u, 0u, 1u, 1u, 1u, 352u, 240u, 0x04u },
};

/*
 * 按帧头逐帧过 state_frame 与 commit 的模拟：八个参考槽记表面号与编码宽高，
 * 本帧取第一张不被任何槽占用的表面（与探针 vdecprobe 的表面选取相同；
 * 320×180 一段由此得到第 8 帧输出 surface[2]、LAST 为 surface[1]、GOLDEN 与
 * ALTREF 为 surface[0]，与开发板实测的诊断行一致）。
 */
typedef struct {
   VCODEC_VP9_STATE   State;
   VCODEC_VP9_SURFACE Surfs[128];
   uint32_t           SlotSurf[8];
   uint32_t           SlotW[8];
   uint32_t           SlotH[8];
} HDR_SIM;

static void
hdr_sim_init (HDR_SIM *M)
{
   uint32_t i;

   memset(M, 0, sizeof(*M));
   state_ok(vcodec_vp9_state_init(&M->State));
   for (i = 0u; i < 8u; i++)
      M->SlotSurf[i] = 127u;
   for (i = 0u; i < 128u; i++) {
      M->Surfs[i].YAddress = 0x30000000ull + 0x100000ull * i;
      M->Surfs[i].ColmvAddress = 0x30080000ull + 0x100000ull * i;
   }
}

/* 按模拟的槽填一帧的 DXVA（留在 P），不算决策、不提交；返回本帧的表面号。 */
static uint32_t
hdr_sim_pic (const HDR_SIM *M, const HDR_ROW *R, DXVA_PicParams_VP9 *P)
{
   uint32_t Curr, i, j;

   for (Curr = 0u; Curr < 127u; Curr++) {
      for (j = 0u; j < 8u; j++) {
         if (M->SlotSurf[j] == Curr)
            break;
      }
      if (j == 8u)
         break;
   }

   pic_default(P);
   P->width = R->Width;
   P->height = R->Height;
   P->frame_type = (R->Key != 0u) ? 0u : 1u;
   P->show_frame = R->Show;
   P->error_resilient_mode = R->ErrorRes;
   P->CurrPic.bPicEntry = (UCHAR)Curr;
   P->stVP9Segments.enabled = R->Seg;
   P->stVP9Segments.update_map = R->UpdateMap;
   P->stVP9Segments.temporal_update = R->Temporal;
   for (i = 0u; i < 8u; i++) {
      if (M->SlotSurf[i] != 127u) {
         P->ref_frame_map[i].bPicEntry = (UCHAR)M->SlotSurf[i];
         P->ref_frame_coded_width[i] = M->SlotW[i];
         P->ref_frame_coded_height[i] = M->SlotH[i];
      }
   }
   if (R->Key == 0u) {
      for (i = 0u; i < 3u; i++)
         P->frame_refs[i].bPicEntry = (UCHAR)M->SlotSurf[i];
   }
   return Curr;
}

/* 一帧：填 DXVA（留在 P）、算本帧决策（出参 F），之后提交并刷新槽。 */
static void
hdr_sim_frame (HDR_SIM *M, const HDR_ROW *R, DXVA_PicParams_VP9 *P,
               VCODEC_VP9_FRAME *F)
{
   uint32_t Curr, i;

   Curr = hdr_sim_pic(M, R, P);
   state_ok(vcodec_vp9_state_frame(P, &M->State, F, NULL));
   vcodec_vp9_state_commit(P, M->Surfs, &M->State, F);
   for (i = 0u; i < 8u; i++) {
      if (((R->Refresh >> i) & 1u) != 0u) {
         M->SlotSurf[i] = Curr;
         M->SlotW[i] = R->Width;
         M->SlotH[i] = R->Height;
      }
   }
}

/*
 * 与过去独立的帧上 reg168 读全 0 段图区、reg170 指本帧 colmv（真实输入）：
 *   - 320×180 一段的第 0～10 帧全是容错帧，SegLastZero 与 ColmvSelf 都为 1，
 *     段图照旧每帧轮换。第 7、8 帧开段且 update_map、temporal_update 都为 1；
 *     第 8 帧的表面与开发板诊断行相同。
 *   - 同一段第 10 帧：容错且宽高从 320×180 变到 160×90，SegLastZero 为 1，
 *     缩放为 2 倍。
 *   - aq2 第 1 帧：不容错、尺寸不变，reg168 取关键帧写出的那一块（关键帧
 *     的 reg169 块号），reg170 取关键帧的 colmv。
 */
static void
test_state_past_independence (void)
{
   static HDR_SIM M;
   VCODEC_VP9_FRAME F, Key;
   DXVA_PicParams_VP9 P;
   uint32_t i;

   hdr_sim_init(&M);
   for (i = 0u; i < 11u; i++) {
      hdr_sim_frame(&M, &hdr_resize_320x180[i], &P, &F);
      CHECK(F.SegLastZero == 1u, "resize 320x180 frame %u: seg last zero %u",
            i, F.SegLastZero);
      CHECK(F.ColmvSelf == 1u, "resize 320x180 frame %u: colmv self %u", i,
            F.ColmvSelf);
      CHECK(F.SegRotate == 1u, "resize 320x180 frame %u: rotate %u", i,
            F.SegRotate);
      if (i == 8u) {
         CHECK(P.CurrPic.Index7Bits == 2u && P.frame_refs[0].Index7Bits == 1u &&
               P.frame_refs[1].Index7Bits == 0u &&
               P.frame_refs[2].Index7Bits == 0u,
               "resize 320x180 frame 8: curr %u refs %u/%u/%u",
               P.CurrPic.Index7Bits, P.frame_refs[0].Index7Bits,
               P.frame_refs[1].Index7Bits, P.frame_refs[2].Index7Bits);
      }
      if (i == 10u) {
         CHECK(F.SizeEq == 0u && P.width == 160u && P.height == 90u,
               "resize 320x180 frame 10: size eq %u (%ux%u)", F.SizeEq,
               P.width, P.height);
         CHECK(F.ScaleHor[0] == 32768u && F.ScaleVer[0] == 32768u,
               "resize 320x180 frame 10: scale %u/%u", F.ScaleHor[0],
               F.ScaleVer[0]);
      }
   }

   hdr_sim_init(&M);
   hdr_sim_frame(&M, &hdr_aq2[0], &P, &Key);
   CHECK(Key.SegLastZero == 1u && Key.ColmvSelf == 1u,
         "aq2 frame 0 (key): seg last zero %u colmv self %u", Key.SegLastZero,
         Key.ColmvSelf);
   hdr_sim_frame(&M, &hdr_aq2[1], &P, &F);
   CHECK(F.SegLastZero == 0u && F.ColmvSelf == 0u,
         "aq2 frame 1: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
   CHECK(F.SegBlockLast == Key.SegBlockCur,
         "aq2 frame 1: reg168 block %u, key frame wrote block %u",
         F.SegBlockLast, Key.SegBlockCur);
   CHECK(F.PrevColmvAddr == M.Surfs[0].ColmvAddress && F.ColmvSwap == 1u,
         "aq2 frame 1: prev colmv 0x%llX swap %u",
         (unsigned long long)F.PrevColmvAddr, F.ColmvSwap);

   /* 设想值：不容错的帧间帧只改宽或高（上一帧 320×240）时读全 0 区，colmv
    * 仍照上一帧；尺寸不变时都不改；intra_only 帧两项都为 1。 */
   state_busy(&M.State);
   pic_default(&P);
   P.width = 321u;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.SegLastZero == 1u && F.ColmvSelf == 0u,
         "width change: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
   pic_default(&P);
   P.height = 239u;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.SegLastZero == 1u && F.ColmvSelf == 0u,
         "height change: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.SegLastZero == 0u && F.ColmvSelf == 0u,
         "same size inter: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
   pic_default(&P);
   P.intra_only = 1u;
   P.show_frame = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.SegLastZero == 1u && F.ColmvSelf == 1u,
         "intra_only: seg last zero %u colmv self %u", F.SegLastZero,
         F.ColmvSelf);
}

/*
 * 同一码流第 11 帧的非压缩头：VP9 规范第 6.2 节解析该码流所得（解析脚本逐帧
 * 打印的第 11 帧）：容错、显示、关段，160×90，refresh 0x01，三个参考取
 * ref_frame_idx 0、1、2，其中槽 0、1 是第 10 帧写的 160×90，槽 2 仍是关键帧
 * 写的 320×180。
 */
static const HDR_ROW hdr_resize_320x180_f11 =
   { 0u, 1u, 1u, 0u, 0u, 0u, 160u, 90u, 0x01u };

/* 八个槽的编码宽高全部改为 W×H（设想值用）。 */
static void
pic_all_slots_dims (DXVA_PicParams_VP9 *P, uint32_t W, uint32_t H)
{
   uint32_t i;

   for (i = 0u; i < 8u; i++) {
      P->ref_frame_coded_width[i] = W;
      P->ref_frame_coded_height[i] = H;
   }
}

/*
 * 参考尺寸按规范第 7.2.5 节"至少一个在界内"与参考位深（第 5.16 节）。
 * 真实输入是 vp90-2-21-resize_inter_320x180_5_1-2 第 0～11 帧的帧头
 * （hdr_resize_320x180 与 hdr_resize_320x180_f11）：第 10 帧本帧 160×90、三个
 * 参考 320×180；第 11 帧 LAST、GOLDEN 160×90，ALTREF 320×180。缩放期望与寄
 * 存器对照台对这份码流的 -scan 读数相同（第 10 帧 reg088～093 全为 0x8000；第
 * 11 帧 reg088～091 为 0x4000、reg092～093 为 0x8000，与 MPP 无差异）。其余
 * 用例在第 11 帧上改槽的宽高、表面号或状态里的位深，标明"设想值"。
 */
static void
test_state_ref_dim_depth (void)
{
   static HDR_SIM M;
   static VCODEC_VP9_STATE Snapshot;
   VCODEC_VP9_FRAME F, Real;
   DXVA_PicParams_VP9 P;
   VCODEC_LAYOUT_ERROR Err;
   uint32_t i, Ref, Outputs[11];

   /* 真实：第 0～10 帧依次提交；第 10 帧接受、没有越界参考、缩放 2 倍。 */
   hdr_sim_init(&M);
   for (i = 0u; i < 11u; i++) {
      hdr_sim_frame(&M, &hdr_resize_320x180[i], &P, &F);
      Outputs[i] = P.CurrPic.Index7Bits;
   }
   CHECK(F.RefDimMask == 0u && F.MissingMask == 0u,
         "real frame 10: ref dim 0x%X missing 0x%X", F.RefDimMask,
         F.MissingMask);
   for (Ref = 0u; Ref < 3u; Ref++)
      CHECK(F.ScaleHor[Ref] == 0x8000u && F.ScaleVer[Ref] == 0x8000u,
            "real frame 10 ref %u: scale 0x%X/0x%X", Ref, F.ScaleHor[Ref],
            F.ScaleVer[Ref]);

   /* 真实：各输出面提交后记 8 位（profile 0 的 BitDepthMinus8Luma 为 0）。 */
   for (i = 0u; i < 11u; i++)
      CHECK(M.State.SurfaceBitDepth[Outputs[i]] == 8u,
            "real frame %u: surface %u bit depth %u", i, Outputs[i],
            M.State.SurfaceBitDepth[Outputs[i]]);

   /* 真实：第 11 帧接受，LAST、GOLDEN 缩放 1 倍、ALTREF 2 倍。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &Real, &Err) ==
            VCODEC_VP9_STATE_OK,
         "real frame 11: rejected %s field %s value %u",
         vcodec_vp9_state_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);
   CHECK(Real.RefDimMask == 0u && Real.MissingMask == 0u,
         "real frame 11: ref dim 0x%X missing 0x%X", Real.RefDimMask,
         Real.MissingMask);
   CHECK(Real.ScaleHor[0] == 0x4000u && Real.ScaleVer[0] == 0x4000u &&
            Real.ScaleHor[1] == 0x4000u && Real.ScaleVer[1] == 0x4000u &&
            Real.ScaleHor[2] == 0x8000u && Real.ScaleVer[2] == 0x8000u,
         "real frame 11: scale 0x%X/0x%X 0x%X/0x%X 0x%X/0x%X",
         Real.ScaleHor[0], Real.ScaleVer[0], Real.ScaleHor[1],
         Real.ScaleVer[1], Real.ScaleHor[2], Real.ScaleVer[2]);

   /* 设想值：ALTREF 所在槽 2 的编码宽改为 336（> 2 × 160），只宽越界；再把
    * 宽改回、高改为 181（> 2 × 90），只高越界。两种都接受，ALTREF 按缺失参
    * 考回退，LAST、GOLDEN 与真实用例逐值相同。 */
   for (i = 0u; i < 2u; i++) {
      hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
      if (i == 0u)
         P.ref_frame_coded_width[2] = 336u;
      else
         P.ref_frame_coded_height[2] = 181u;
      memset(&Err, 0, sizeof(Err));
      CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
               VCODEC_VP9_STATE_OK,
            "altref %s out of range: rejected %s field %s value %u",
            (i == 0u) ? "width" : "height",
            vcodec_vp9_state_reason_name(Err.Code),
            Err.Field != NULL ? Err.Field : "(null)", Err.Value);
      CHECK(F.RefDimMask == 0x4u && F.MissingMask == 0u,
            "altref %s out of range: ref dim 0x%X missing 0x%X",
            (i == 0u) ? "width" : "height", F.RefDimMask, F.MissingMask);
      CHECK(F.RefWidth[2] == 160u && F.RefHeight[2] == 90u &&
               F.ScaleHor[2] == 0x4000u && F.ScaleVer[2] == 0x4000u &&
               F.RefFrameNum[2] == 0u,
            "altref %s out of range: fallback %ux%u scale 0x%X/0x%X num %u",
            (i == 0u) ? "width" : "height", F.RefWidth[2], F.RefHeight[2],
            F.ScaleHor[2], F.ScaleVer[2], F.RefFrameNum[2]);
      for (Ref = 0u; Ref < 2u; Ref++)
         CHECK(F.RefWidth[Ref] == Real.RefWidth[Ref] &&
                  F.RefHeight[Ref] == Real.RefHeight[Ref] &&
                  F.ScaleHor[Ref] == Real.ScaleHor[Ref] &&
                  F.ScaleVer[Ref] == Real.ScaleVer[Ref] &&
                  F.RefFrameNum[Ref] == Real.RefFrameNum[Ref],
               "altref %s out of range: ref %u differs from the real frame",
               (i == 0u) ? "width" : "height", Ref);
   }

   /* 设想值：八个槽都改为 336×180，三个参考全部越界：拒绝，字段与取值是
    * 第一个越界参考（LAST）的宽；状态不变。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   pic_all_slots_dims(&P, 336u, 180u);
   Snapshot = M.State;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 336u,
         "all refs out of range: code %u field %s value %u", Err.Code,
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);
   CHECK(memcmp(&Snapshot, &M.State, sizeof(Snapshot)) == 0,
         "all refs out of range: state changed");

   /* 设想值：LAST 缺失（Index7Bits 127），GOLDEN、ALTREF 越界：找到槽的参考
    * 全部越界，拒绝，字段与取值是 GOLDEN 的宽。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   pic_all_slots_dims(&P, 336u, 180u);
   P.frame_refs[0].bPicEntry = 0x7Fu;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_DIM &&
            Err.Field != NULL &&
            strcmp(Err.Field, "ref_frame_coded_width") == 0 &&
            Err.Value == 336u,
         "last missing, others out of range: code %u field %s value %u",
         Err.Code, Err.Field != NULL ? Err.Field : "(null)", Err.Value);

   /* 设想值：三个参考都缺失：照缺失参考接受（宿主没给参考不属于尺寸界）。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   pic_all_slots_dims(&P, 336u, 180u);
   for (Ref = 0u; Ref < 3u; Ref++)
      P.frame_refs[Ref].bPicEntry = 0xFFu;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   CHECK(F.MissingMask == 0x7u && F.RefDimMask == 0u,
         "all refs missing: missing 0x%X ref dim 0x%X", F.MissingMask,
         F.RefDimMask);

   /* 设想值：LAST 表面的位深记为 10：拒绝（REF_FORMAT），状态不变；三个参考
    * 表面的位深都为 0（本状态里没有解码过）：不核对，接受。 */
   hdr_sim_pic(&M, &hdr_resize_320x180_f11, &P);
   Snapshot = M.State;
   M.State.SurfaceBitDepth[P.frame_refs[0].Index7Bits] = 10u;
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_FORMAT &&
            Err.Field != NULL && strcmp(Err.Field, "ref_bit_depth") == 0 &&
            Err.Value == 10u,
         "last 10-bit: code %u (%s) field %s value %u", Err.Code,
         vcodec_vp9_state_reason_name(Err.Code),
         Err.Field != NULL ? Err.Field : "(null)", Err.Value);
   for (Ref = 0u; Ref < 3u; Ref++)
      M.State.SurfaceBitDepth[P.frame_refs[Ref].Index7Bits] = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &M.State, &F, NULL));
   M.State = Snapshot;

   /* 设想值：关键帧上参考给任意尺寸（4096×16）与位深（10）：帧内帧不核对，
    * 接受，越界位图为 0。 */
   hdr_sim_pic(&M, &hdr_resize_320x180[0], &P);
   pic_all_slots_dims(&P, 4096u, 16u);
   for (Ref = 0u; Ref < 3u; Ref++) {
      P.frame_refs[Ref].bPicEntry = P.ref_frame_map[0].bPicEntry;
      M.State.SurfaceBitDepth[P.frame_refs[Ref].Index7Bits] = 10u;
   }
   memset(&Err, 0, sizeof(Err));
   CHECK(vcodec_vp9_state_frame(&P, &M.State, &F, &Err) ==
            VCODEC_VP9_STATE_OK && F.RefDimMask == 0u,
         "key frame with odd refs: code %u field %s ref dim 0x%X", Err.Code,
         Err.Field != NULL ? Err.Field : "(null)", F.RefDimMask);
   M.State = Snapshot;

   CHECK(strcmp(vcodec_vp9_state_reason_name(VCODEC_VP9_STATE_REJ_REF_FORMAT),
                "REF_FORMAT") == 0 &&
            strcmp(vcodec_vp9_state_reason_name(VCODEC_VP9_STATE_REJ_TOTAL),
                   "?") == 0,
         "state reason names: %s %s",
         vcodec_vp9_state_reason_name(VCODEC_VP9_STATE_REJ_REF_FORMAT),
         vcodec_vp9_state_reason_name(VCODEC_VP9_STATE_REJ_TOTAL));
}

/* 上下文跨帧的读与写回：关键帧建上下文 0，之后的帧间帧读它；上下文 2 建
 * 立前读缺省表；用过上下文 2 之后再回到上下文 0，帧号仍是它自己最近写回的
 * 那一帧；从未建立的上下文 1 读缺省表。 */
static void
test_state_ctx_persist (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;

   state_ok(vcodec_vp9_state_init(&S));

   /* 帧一（关键帧，refresh = 1）：读缺省表，上下文 0 由 refresh 置有效。 */
   pic_default(&P);
   P.frame_type = 0u;
   P.refresh_frame_context = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.Ctx == 0u && F.CtxValid == 0u && F.RdProbIdx == 0u,
         "key frame reads default: %u %u %u", F.Ctx, F.CtxValid, F.RdProbIdx);
   CHECK(F.WrProbIdx == 1u && F.ProbSaveEn == 1u, "key write back %u %u",
         F.WrProbIdx, F.ProbSaveEn);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.CtxValid[0] == 1u && S.CtxFrameNum[0] == 1u,
         "after key: ctx0 valid %u num %u", S.CtxValid[0], S.CtxFrameNum[0]);

   /* 帧二（帧间，上下文 0）：读上下文 0，帧号取关键帧的。 */
   pic_default(&P);
   P.frame_context_idx = 0u;
   P.refresh_frame_context = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 1u && F.RdProbIdx == 1u && F.ProbFrameNum == 1u,
         "inter reads ctx0: %u %u %u", F.CtxValid, F.RdProbIdx,
         F.ProbFrameNum);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.CtxFrameNum[0] == 2u, "ctx0 num after inter %u", S.CtxFrameNum[0]);

   /* 帧三（帧间，上下文 2，refresh = 0）：无效读缺省表，保持无效。 */
   pic_default(&P);
   P.frame_context_idx = 2u;
   P.refresh_frame_context = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.Ctx == 2u && F.CtxValid == 0u, "ctx2 invalid: %u %u", F.Ctx,
         F.CtxValid);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.CtxValid[2] == 0u, "ctx2 stays invalid %u", S.CtxValid[2]);
   /* 本帧只动上下文 2：上下文 0 的帧号仍是帧二的。 */
   CHECK(S.CtxFrameNum[0] == 2u, "ctx0 num kept across ctx2 frame %u",
         S.CtxFrameNum[0]);

   /* 帧四（帧间，上下文 2，refresh = 1）：仍无效，提交后有效、帧号记本帧。 */
   pic_default(&P);
   P.frame_context_idx = 2u;
   P.refresh_frame_context = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 0u && F.CtxFrameNumNext[2] == F.FrameNum,
         "ctx2 rebuild: valid %u next num %u", F.CtxValid,
         F.CtxFrameNumNext[2]);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(S.CtxValid[2] == 1u && S.CtxFrameNum[2] == 4u,
         "after rebuild: ctx2 valid %u num %u", S.CtxValid[2],
         S.CtxFrameNum[2]);

   /* 帧五（帧间，上下文 2）：读上下文 2，帧号取帧四的。 */
   pic_default(&P);
   P.frame_context_idx = 2u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 1u && F.RdProbIdx == 3u && F.ProbFrameNum == 4u,
         "ctx2 reads back: %u %u %u", F.CtxValid, F.RdProbIdx,
         F.ProbFrameNum);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);

   /* 帧六（帧间，回到上下文 0）：上下文 0 在帧三至帧五没有被写回，reg099 交回
    * 帧二记下的帧号 2。期望值按 MPP 的 prob_ref_poc 逐帧模拟得出（MPP 的
    * hal_vp9d_vdpu34x.c 第 548～597 行；帧一至帧五的读数与上面的断言相同）。 */
   pic_default(&P);
   P.frame_context_idx = 0u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 1u && F.RdProbIdx == 1u && F.ProbFrameNum == 2u,
         "ctx0 reads back after ctx2 frames: %u %u %u", F.CtxValid,
         F.RdProbIdx, F.ProbFrameNum);
   CHECK(F.CtxFrameNumNext[2] == 5u && F.CtxFrameNumNext[0] == 6u,
         "next nums: ctx2 %u ctx0 %u", F.CtxFrameNumNext[2],
         F.CtxFrameNumNext[0]);
   vcodec_vp9_state_commit(&P, NULL, &S, &F);

   /* 帧七（帧间，上下文 1 从未建立）：读缺省表，reg099 写 0。 */
   pic_default(&P);
   P.frame_context_idx = 1u;
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, NULL));
   CHECK(F.CtxValid == 0u && F.RdProbIdx == 0u && F.ProbFrameNum == 0u,
         "ctx1 never built: %u %u %u", F.CtxValid, F.RdProbIdx,
         F.ProbFrameNum);
}

/* 失败路径不改状态（事务性）：指针与参考尺寸两种拒绝，逐字节比对状态。 */
static void
test_state_no_change_on_fail (void)
{
   VCODEC_VP9_STATE S;
   VCODEC_VP9_STATE Snapshot;
   VCODEC_VP9_FRAME F;
   DXVA_PicParams_VP9 P;
   VCODEC_LAYOUT_ERROR Err;

   state_busy(&S);
   Snapshot = S;

   CHECK(vcodec_vp9_state_frame(NULL, &S, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_POINTER,
         "null input code %u", vcodec_vp9_state_frame(NULL, &S, &F, &Err));
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) == 0, "null input touched state");

   pic_default(&P);
   P.frame_refs[0].bPicEntry = 1u;
   P.ref_frame_map[0].bPicEntry = 1u;
   P.ref_frame_coded_width[0] = 4096u;
   P.ref_frame_coded_height[0] = 240u;
   CHECK(vcodec_vp9_state_frame(&P, &S, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_REF_DIM,
         "bad ref dims code %u", vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) == 0, "ref reject touched state");

   CHECK(vcodec_vp9_state_frame(&P, NULL, &F, &Err) ==
            VCODEC_VP9_STATE_REJ_POINTER,
         "null state code %u", vcodec_vp9_state_frame(&P, NULL, &F, &Err));
   pic_default(&P);
   CHECK(vcodec_vp9_state_frame(&P, &S, NULL, &Err) == VCODEC_VP9_STATE_OK,
         "null out still checks: %u",
         vcodec_vp9_state_frame(&P, &S, NULL, &Err));
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) == 0, "null out touched state");

   /* 成功路径之后 commit 才动状态：commit 前状态仍是快照。 */
   pic_default(&P);
   state_ok(vcodec_vp9_state_frame(&P, &S, &F, &Err));
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) == 0, "frame touched state");
   vcodec_vp9_state_commit(&P, NULL, &S, &F);
   CHECK(memcmp(&S, &Snapshot, sizeof(S)) != 0, "commit did not change state");
}

/* ---- 写表入口（vcodec_vp9.c）---- */

/*
 * 320×240 两帧（关键帧、第一个帧间帧）的写表逐条手算。底稿：行距 320、对齐
 * 高度 256（0x100），码流 48 字节＝非压缩头 10 加压缩头 32 加 6，补零后 176
 * （0xB0）；reg078 = 48 − 32 = 16。地址：码流 0x10400000、上下文块
 * 0x10500000、段图 0x10510000、每帧块 0x10580000、行缓冲 0x10600000、当前
 * 表面 3 是亮度 0x10700000 与 colmv 0x10710000；预留区 [0x200000, 0x10200000)。
 * 参考全部无效（Index7Bits 0xFF）：地址与 colmv 填当前帧、缩放 1<<14、帧号
 * 0；reg079～087 与 reg106～111 保持 0。Out.MissingMask 在关键帧上为 0（帧内
 * 帧不使用参考），在帧间帧上为 7。超时按 64 对齐宽高
 * 320×256 = 81920 像素，落 1080p 档 0xEFFFFF。
 */
typedef struct BUILD_EXPECT {
   uint16_t     Reg;
   uint16_t     Flags;
   uint32_t     Value;
} BUILD_EXPECT;

#define EVP(reg, value) { (reg), 0u, (value) }
#define EVA(reg, value) { (reg), RKG_VID_REG_F_IOVA, (value) }

typedef struct BUILD_FIXTURE {
   DXVA_PicParams_VP9     Pic;
   DXVA_Slice_VPx_Short   Slices[2];
   uint8_t                Stream[256];
   VCODEC_VP9_SURFACE     Surfaces[128];
   VCODEC_VP9_STATE       State;
   uint8_t                PerFrame[VCODEC_VP9_PERFRAME_SIZE];
   uint32_t               StreamLength;
   VCODEC_VP9_BUILD_IN    In;
   VCODEC_VP9_BUILD_OUT   Out;
} BUILD_FIXTURE;

static void
build_expect_table (const char *Name, const RKG_VID_SUB_PRIV *Table,
                    const BUILD_EXPECT *Exp, uint32_t Count)
{
   uint32_t i;

   CHECK(Table->Count == Count, "%s: count %u expected %u", Name,
         Table->Count, Count);
   CHECK(Table->Format == VCODEC_WTAB_FMT_VP9, "%s: format %u", Name,
         Table->Format);
   for (i = 0u; i < Count && i < Table->Count; i++) {
      CHECK(Table->Entry[i].Reg == Exp[i].Reg &&
            Table->Entry[i].Flags == Exp[i].Flags &&
            Table->Entry[i].Value == Exp[i].Value,
            "%s: entry %u: reg 0x%03X flags 0x%X value 0x%X, expected "
            "reg 0x%03X flags 0x%X value 0x%X", Name, i,
            Table->Entry[i].Reg, Table->Entry[i].Flags,
            Table->Entry[i].Value, Exp[i].Reg, Exp[i].Flags, Exp[i].Value);
   }
}

/* 期望表里的一条设为另一组值。 */
static void
build_set_expected (BUILD_EXPECT *Exp, uint32_t Count, uint16_t Reg,
                    uint16_t Flags, uint32_t Value)
{
   uint32_t i;

   for (i = 0u; i < Count; i++) {
      if (Exp[i].Reg == Reg) {
         Exp[i].Flags = Flags;
         Exp[i].Value = Value;
         return;
      }
   }
   CHECK(0, "expected entry 0x%03X not found", Reg);
}

static const RKG_VID_REG_ENTRY *
build_find (const RKG_VID_SUB_PRIV *Table, uint16_t Reg)
{
   uint32_t i;

   for (i = 0u; i < Table->Count; i++) {
      if (Table->Entry[i].Reg == Reg)
         return &Table->Entry[i];
   }
   return NULL;
}

/* 按 VP9 的 f(n) 高位在前写 Count 位（测试自己的写法，库按同一规则读）。 */
static void
head_put (uint8_t *Buf, uint32_t *Pos, uint32_t Value, uint32_t Count)
{
   uint32_t i;

   for (i = 0u; i < Count; i++) {
      uint32_t Bit = (Value >> (Count - 1u - i)) & 1u;

      if (Bit != 0u)
         Buf[*Pos >> 3] |= (uint8_t)(0x80u >> (*Pos & 7u));
      (*Pos)++;
   }
}

/*
 * 在码流开头写关键帧的非压缩头，按 libvpx 的 read_uncompressed_header 的次
 * 序写到帧尺寸为止：帧标记 0b10、profile 两位（低位在前）、show_existing 0、
 * frame_type 0（关键帧）、show_frame 1、error_resilient 0、同步码 0x49 0x83
 * 0x42、color_config（profile 2 先写 ten_or_twelve_bit；色彩空间 0、
 * color_range 0）、宽减 1 与高减 1 各 16 位。前 10 字节先清 0；320×240 的
 * profile 0 头是 82 49 83 42 00 13 F0 0E F0，与开发板码流 vp90-2-09-lf_deltas
 * 第 0 帧（352×240）的 82 49 83 42 00 15 F0 0E F4 同一排法。TenOrTwelve 为 1
 * 表示 12 位。
 */
static void
head_key (uint8_t *Buf, uint32_t Profile, uint32_t TenOrTwelve,
          uint32_t Width, uint32_t Height)
{
   uint32_t Pos = 0u;

   memset(Buf, 0, 10u);
   head_put(Buf, &Pos, 2u, 2u);
   head_put(Buf, &Pos, Profile & 1u, 1u);
   head_put(Buf, &Pos, (Profile >> 1) & 1u, 1u);
   head_put(Buf, &Pos, 0u, 1u); /* show_existing_frame */
   head_put(Buf, &Pos, 0u, 1u); /* frame_type：关键帧 */
   head_put(Buf, &Pos, 1u, 1u); /* show_frame */
   head_put(Buf, &Pos, 0u, 1u); /* error_resilient_mode */
   head_put(Buf, &Pos, 0x498342u, 24u);
   if (Profile >= 2u)
      head_put(Buf, &Pos, TenOrTwelve, 1u);
   head_put(Buf, &Pos, 0u, 3u); /* color_space */
   head_put(Buf, &Pos, 0u, 1u); /* color_range */
   head_put(Buf, &Pos, Width - 1u, 16u);
   head_put(Buf, &Pos, Height - 1u, 16u);
}

/*
 * 帧间帧的非压缩头：frame_type 1、show_frame 1、error_resilient 取
 * ErrorRes（为 0 时随后写 reset_frame_context 0，为 1 时码流不带这两位）、
 * refresh_frame_flags 1、三个参考的 ref_frame_idx 与符号位 0；Found 为 0～2
 * 时第 Found 个 found_ref 为 1（之前的为 0），为 3 时三个都为 0，随后写显式
 * 宽高。
 */
static void
head_inter_er (uint8_t *Buf, const uint32_t RefIdx[3], uint32_t Found,
               uint32_t Width, uint32_t Height, uint32_t ErrorRes)
{
   uint32_t Pos = 0u;
   uint32_t i;

   memset(Buf, 0, 10u);
   head_put(Buf, &Pos, 2u, 2u);
   head_put(Buf, &Pos, 0u, 2u); /* profile 0 */
   head_put(Buf, &Pos, 0u, 1u); /* show_existing_frame */
   head_put(Buf, &Pos, 1u, 1u); /* frame_type：非关键帧 */
   head_put(Buf, &Pos, 1u, 1u); /* show_frame */
   head_put(Buf, &Pos, ErrorRes, 1u); /* error_resilient_mode */
   if (ErrorRes == 0u)
      head_put(Buf, &Pos, 0u, 2u); /* reset_frame_context */
   head_put(Buf, &Pos, 1u, 8u); /* refresh_frame_flags */
   for (i = 0u; i < 3u; i++) {
      head_put(Buf, &Pos, RefIdx[i], 3u);
      head_put(Buf, &Pos, 0u, 1u);
   }
   for (i = 0u; i < 3u; i++) {
      head_put(Buf, &Pos, (i == Found) ? 1u : 0u, 1u);
      if (i == Found)
         return;
   }
   head_put(Buf, &Pos, Width - 1u, 16u);
   head_put(Buf, &Pos, Height - 1u, 16u);
}

/* 不容错的帧间帧非压缩头（见 head_inter_er）。 */
static void
head_inter (uint8_t *Buf, const uint32_t RefIdx[3], uint32_t Found,
            uint32_t Width, uint32_t Height)
{
   head_inter_er(Buf, RefIdx, Found, Width, Height, 0u);
}

/*
 * 把底稿设为帧间帧：DXVA 的 frame_type 改 1、intra_only 清 0，码流头换成
 * 同一尺寸（DXVA 的 width、height）的帧间帧非压缩头，三个 found_ref 都为 0、
 * 带显式宽高。DXVA 与码流的帧型一致，入口才受理。
 */
static void
fixture_set_inter (BUILD_FIXTURE *F)
{
   static const uint32_t RefIdx[3] = { 0u, 1u, 2u };

   F->Pic.frame_type = 1u;
   F->Pic.intra_only = 0u;
   head_inter(F->Stream, RefIdx, 3u, F->Pic.width, F->Pic.height);
}

/*
 * 底稿：第 0～9 字节是 320×240 profile 0 关键帧的非压缩头（head_key），第
 * 10～41 字节是全零压缩头（32 字节装得下帧间帧的全部更新标志位），第 42～47
 * 字节是帧数据。KeyFrame 为 0 时码流头换成同一尺寸的帧间帧头
 * （fixture_set_inter），与 DXVA 的帧型一致。基准量化 100（非无损）。
 */
static void
build_fixture (BUILD_FIXTURE *F, uint32_t KeyFrame)
{
   memset(F, 0, sizeof(*F));

   F->Pic.profile = 0u;
   F->Pic.frame_type = (KeyFrame != 0u) ? 0u : 1u;
   F->Pic.show_frame = 1u;
   F->Pic.subsampling_x = 1u;
   F->Pic.subsampling_y = 1u;
   F->Pic.refresh_frame_context = 1u;
   F->Pic.width = 320u;
   F->Pic.height = 240u;
   F->Pic.base_qindex = 100u;
   F->Pic.ref_deltas[0] = 1;
   F->Pic.ref_deltas[1] = 0;
   F->Pic.ref_deltas[2] = -1;
   F->Pic.ref_deltas[3] = -1;
   F->Pic.CurrPic.bPicEntry = 3u;
   memset(F->Pic.ref_frame_map, 0xFF, sizeof(F->Pic.ref_frame_map));
   memset(F->Pic.frame_refs, 0xFF, sizeof(F->Pic.frame_refs));
   F->Pic.uncompressed_header_size_byte_aligned = 10u;
   F->Pic.first_partition_size = 32u;

   memset(F->Stream, 0xCDu, sizeof(F->Stream));
   /* 帧内 48 字节：非压缩头之后全 0（压缩头与帧数据都没有更新项，末尾不
    * 是超帧索引）；帧尾之后的缓冲保持 0xCD，用来核对补零与越界。 */
   memset(F->Stream, 0u, 48u);
   head_key(F->Stream, 0u, 0u, 320u, 240u);
   F->StreamLength = 48u;

   F->Slices[0].BSNALunitDataLocation = 0u;
   F->Slices[0].SliceBytesInBuffer = F->StreamLength;
   F->Slices[0].wBadSliceChopping = 0u;

   F->Surfaces[3].YAddress = 0x10700000u;
   F->Surfaces[3].ColmvAddress = 0x10710000u;
   F->Surfaces[3].Stride = 320u;
   F->Surfaces[3].HeightAligned = 256u;
   F->Surfaces[3].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
   F->Surfaces[3].Width = 320u;
   F->Surfaces[3].Height = 240u;

   memset(F->PerFrame, 0xCDu, sizeof(F->PerFrame));
   CHECK(vcodec_vp9_state_init(&F->State) == VCODEC_VP9_STATE_OK,
         "fixture: state init");

   F->In.Pic = &F->Pic;
   F->In.Slices = F->Slices;
   F->In.SliceCount = 1u;
   F->In.StreamGpu = 0x10400000u;
   F->In.StreamCpu = F->Stream;
   F->In.StreamCapacity = sizeof(F->Stream);
   F->In.Surfaces = F->Surfaces;
   F->In.OutputStride = 320u;
   F->In.OutputHeight = 256u;
   F->In.CtxGpu = 0x10500000u;
   F->In.SegMapGpu = 0x10510000u;
   F->In.RcbGpu = 0x10600000u;
   F->In.PerFrameGpu = 0x10580000u;
   F->In.PerFrameCpu = F->PerFrame;
   F->In.ResvStart = 0x200000u;
   F->In.ResvSize = 0x10000000u; /* [0x200000, 0x10200000) */
   F->In.TimeoutThreshold = 0u;

   if (KeyFrame == 0u)
      fixture_set_inter(F);
}

/*
 * 关键帧（fresh 状态）的 164 条期望。手算：
 *   - 公共段：reg012 = colmv 压缩(1<<1) | 等复位(1<<7) = 0x82；reg013 =
 *     超时模式(bit0) | 关键帧 IDR(bit24) = 0x01000001；reg016 = 176；reg018、
 *     reg019 = 320/16 = 20；reg020 = 320×256/16 = 5120；reg026 = 0x800FFFEF；
 *     reg028 = 写下标 1、读缺省表 0；reg032 = 1080p 档。
 *   - 参数段：reg065 = 帧号 1；reg067～074 上一帧段全 0；reg075 有段图轮换
 *     (bit15)与帧内标志(bit18)；reg076 变换 ONLY_4X4、单参考全 0；reg078 = 16；
 *     无效参考的 reg079～087 与 reg106～111 保持 0；reg088～094 帧内帧写 0；reg098 =
 *     col 帧号 1、reg099、reg100 读缺省表与轮换帧写 0；reg103 = 更新、刷新、
 *     写回、帧内、参考方式、单参考、复合参考七位（0x0EF00000，无 tx/插值刷
 *     新、无高精度、上一帧不是帧内）。
 *   - 地址段：行缓冲块 0x10600000 加各块内偏移（320×240 按十类系数手算：
 *     去块 320×22=7040 在 0、帧内 320×6=1920 在 7040=0x1B80、变换行 320 在
 *     8960=0x2300、码流行 320×3=960 在 9280=0x2440、帧间行 1920 在
 *     10240=0x2800、SAO 1920 在 12160=0x2F80、FBC 320×11=3520 在
 *     14080=0x3700、变换列 256×1=256 在 17600=0x44C0、帧间列 256×3=768 在
 *     17856=0x45C0、滤波列 256×67=17152 在 18624=0x48C0）；reg160 = 每帧块；
 *     reg162 = 上下文块（读缺省表）；reg164～166 参考缺失填当前亮度；
 *     reg167 = 每帧块加 8192 计数区；reg168 = 上下文块加 40960 的全 0 段图
 *     区（关键帧与过去独立）、reg169 = 段图第 1 块（轮换标志初值 1）；
 *     reg170 = 当前 colmv（关键帧指本帧输出面自己的 colmv）；
 *     reg172 = 上下文块
 *     加 8192（写回第 0 个上下文）；其余地址偏移按集合带标志写 0。
 *   - POC 高位五条全 0；统计段与 H.264 同值；带地址标志的恰是 44 条。
 */
static const BUILD_EXPECT build_key_expected[] = {
   EVP(0x020, 0u), EVP(0x024, 2u), EVP(0x030, 0x82u),
   EVP(0x034, 0x01000001u), EVP(0x038, 0u), EVP(0x03C, 0u),
   EVP(0x040, 176u), EVP(0x044, 0u), EVP(0x048, 20u),
   EVP(0x04C, 20u), EVP(0x050, 5120u), EVP(0x054, 0u),
   EVP(0x058, 0u), EVP(0x05C, 0u), EVP(0x060, 0u), EVP(0x064, 0u),
   EVP(0x068, 0x800FFFEFu), EVP(0x06C, 0u), EVP(0x070, 1u),
   EVP(0x074, 0u), EVP(0x078, 0u), EVP(0x07C, 0u),
   EVP(0x080, 0xEFFFFFu),

   EVP(0x100, 0u), EVP(0x104, 1u), EVP(0x108, 0u),
   EVP(0x10C, 0u), EVP(0x110, 0u), EVP(0x114, 0u), EVP(0x118, 0u),
   EVP(0x11C, 0u), EVP(0x120, 0u), EVP(0x124, 0u), EVP(0x128, 0u),
   EVP(0x12C, 0x48000u), EVP(0x130, 0u), EVP(0x134, 0u),
   EVP(0x138, 16u),
   EVP(0x13C, 0u), EVP(0x140, 0u), EVP(0x144, 0u), EVP(0x148, 0u),
   EVP(0x14C, 0u), EVP(0x150, 0u),
   EVP(0x154, 0u), EVP(0x158, 0u), EVP(0x15C, 0u),
   EVP(0x160, 0u), EVP(0x164, 0u), EVP(0x168, 0u), EVP(0x16C, 0u),
   EVP(0x170, 0u), EVP(0x174, 0u),
   EVP(0x178, 0u),
   EVP(0x17C, 0u), EVP(0x180, 0u), EVP(0x184, 0u),
   EVP(0x188, 1u), EVP(0x18C, 0u), EVP(0x190, 0u),
   EVP(0x194, 0u), EVP(0x198, 0u),
   EVP(0x19C, 0x0EF00000u),
   EVP(0x1A0, 0u), EVP(0x1A4, 0u),
   EVP(0x1A8, 0u), EVP(0x1AC, 0u), EVP(0x1B0, 0u),
   EVP(0x1B4, 0u), EVP(0x1B8, 0u), EVP(0x1BC, 0u),
   EVP(0x1C0, 0u),

   EVA(0x200, 0x10400000u), EVA(0x204, 0x10400000u),
   EVA(0x208, 0x10700000u), EVA(0x20C, 0x10710000u),
   EVA(0x210, 0u),
   EVA(0x214, 0x10601B80u), EVA(0x218, 0x10602300u),
   EVA(0x21C, 0x106044C0u), EVA(0x220, 0x10602440u),
   EVA(0x224, 0x10602800u), EVA(0x228, 0x106045C0u),
   EVA(0x22C, 0x10600000u), EVA(0x230, 0x10602F80u),
   EVA(0x234, 0x10603700u), EVA(0x238, 0x106048C0u),
   EVP(0x23C, 0u), EVP(0x240, 0u), EVP(0x244, 0u), EVP(0x248, 0u),
   EVP(0x24C, 0u), EVP(0x250, 0u), EVP(0x254, 0u), EVP(0x258, 0u),
   EVP(0x25C, 0u), EVP(0x260, 0u), EVP(0x264, 0u), EVP(0x268, 0u),
   EVP(0x26C, 0u), EVP(0x270, 0u), EVP(0x274, 0u), EVP(0x278, 0u),
   EVP(0x27C, 0u),
   EVA(0x280, 0x10580000u),
   EVP(0x284, 0u),
   EVA(0x288, 0x10500000u),
   EVP(0x28C, 0u),
   EVA(0x290, 0x10700000u), EVA(0x294, 0x10700000u),
   EVA(0x298, 0x10700000u),
   EVA(0x29C, 0x10582000u),
   EVA(0x2A0, 0x1050A000u),
   EVA(0x2A4, 0x10511000u),
   EVA(0x2A8, 0x10710000u),
   EVA(0x2AC, 0u),
   EVA(0x2B0, 0x10502000u),
   EVP(0x2B4, 0u), EVP(0x2B8, 0u), EVP(0x2BC, 0u), EVP(0x2C0, 0u),
   EVP(0x2C4, 0u), EVP(0x2C8, 0u), EVP(0x2CC, 0u),
   EVA(0x2D0, 0u),
   EVA(0x2D4, 0x10710000u), EVA(0x2D8, 0x10710000u),
   EVA(0x2DC, 0x10710000u),
   EVA(0x2E0, 0u), EVA(0x2E4, 0u), EVA(0x2E8, 0u), EVA(0x2EC, 0u),
   EVA(0x2F0, 0u), EVA(0x2F4, 0u), EVA(0x2F8, 0u), EVA(0x2FC, 0u),
   EVA(0x300, 0u), EVA(0x304, 0u), EVA(0x308, 0u), EVA(0x30C, 0u),
   EVA(0x310, 0u),
   EVA(0x314, 0u),

   EVP(0x320, 0u), EVP(0x324, 0u), EVP(0x328, 0u), EVP(0x32C, 0u),
   EVP(0x330, 0u),

   EVP(0x400, 0x0Bu), EVP(0x404, 1u), EVP(0x408, 0u), EVP(0x40C, 0u),
   EVP(0x410, 0u), EVP(0x414, 0u), EVP(0x418, 0u), EVP(0x420, 0u),
   EVP(0x434, 0u), EVP(0x438, 0x311300FFu), EVP(0x43C, 0u),
   EVP(0x440, 0u), EVP(0x444, 0u), EVP(0x448, 0u), EVP(0x44C, 0u),
   EVP(0x450, 0u), EVP(0x454, 0u),
};

#define BUILD_KEY_COUNT (sizeof(build_key_expected) / sizeof(BUILD_EXPECT))

/*
 * 第一个帧间帧（关键帧已提交：第 0 个上下文有效、帧号 1，col 帧号 1，段图
 * 已轮换到第一块，上一帧显示且帧内）相对关键帧改的十七条（按寄存器合为九组）：
 *   - reg013：非关键帧，IDR 位落 0；reg028：写读下标都为 1；reg065 = 2。
 *   - reg075：mode_deltas 0 加上一帧显示、帧内、尺寸相同三位（0xE0000），
 *     不轮换。
 *   - reg088～093：帧间帧写缩放，参考缺失恰为 1<<14。
 *   - reg094：上一帧参考偏移 1、0、-1、-1 按 7 位补码打包（1 + 127<<7 +
 *     127<<14 + 127<<21 = 0xFFFC001）。
 *   - reg099 = 该上下文的帧号 1；reg100 = 记下的段图帧号 1。
 *   - reg103：更新、刷新、写回、参考方式、单参考、复合参考与"上一帧帧内"
 *     七位（0x4E700000；帧间、tx 与插值不刷新、无高精度）。
 *   - reg162 = 上下文块加 8192（读第 0 个上下文）；reg168 改读关键帧写过
 *     的段图第 1 块（非容错、尺寸相同），reg169 换到第 0 块；reg170 仍是关
 *     键帧的 colmv；当前帧地址只记为最近输出，不改变本帧参考。
 */
static const BUILD_EXPECT build_inter_diff[] = {
   EVP(0x034, 0x1u), EVP(0x070, 0x11u), EVP(0x104, 2u),
   EVP(0x12C, 0xE0000u),
   EVP(0x160, 16384u), EVP(0x164, 16384u), EVP(0x168, 16384u),
   EVP(0x16C, 16384u), EVP(0x170, 16384u), EVP(0x174, 16384u),
   EVP(0x178, 0xFFFC001u),
   EVP(0x18C, 1u), EVP(0x190, 1u),
   EVP(0x19C, 0x4E700000u),
   EVA(0x288, 0x10502000u),
   EVA(0x2A0, 0x10511000u), EVA(0x2A4, 0x10510000u),
};

static void
vp9_build_ok (const char *Name, BUILD_FIXTURE *F, RKG_VID_SUB_PRIV *Table)
{
   VCODEC_VP9_ERROR E;

   memset(&E, 0xA5, sizeof(E));
   memset(Table, 0xA5, sizeof(*Table));
   F->Out.Ctx = 0xFFFFFFFFu;
   CHECK(vcodec_vp9_build(&F->In, &F->State, Table, &F->Out, &E) ==
         VCODEC_VP9_OK,
         "%s: rejected with %s (field %s, value %u)", Name,
         vcodec_vp9_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_VP9_OK, "%s: out code %u", Name, E.Code);
   CHECK(E.Field == NULL, "%s: out field '%s'", Name,
         E.Field != NULL ? E.Field : "(null)");
   CHECK(E.Value == 0u, "%s: out value %u", Name, E.Value);
}

/*
 * 拒绝的核对：返回值、出参的码、字段名与取值，以及拒绝不改状态、不写码流
 * （补零区）与每帧块（计数区与差分表）。出参整份留在 vp9_last_reject，
 * 供需要核对 SubCode 与 Expected 的用例使用。
 */
static VCODEC_VP9_ERROR vp9_last_reject;

static void
vp9_build_reject (const char *Name, const BUILD_FIXTURE *F, uint32_t Code,
                  const char *Field, uint32_t Value)
{
   static RKG_VID_SUB_PRIV table;
   static uint8_t          stream[sizeof(F->Stream)];
   static uint8_t          perframe[VCODEC_VP9_PERFRAME_SIZE];
   VCODEC_VP9_STATE       state;
   VCODEC_VP9_ERROR       E;
   uint32_t               Got;

   memset(&E, 0, sizeof(E));
   state = F->State;
   memcpy(stream, F->Stream, sizeof(stream));
   memcpy(perframe, F->PerFrame, sizeof(perframe));
   Got = vcodec_vp9_build(&F->In, &state, &table, NULL, &E);
   vp9_last_reject = E;
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_vp9_reason_name(Got), Code, vcodec_vp9_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: out field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)", Field);
   CHECK(E.Value == Value, "%s: out value %u, expected %u", Name, E.Value,
         Value);
   CHECK(memcmp(&state, &F->State, sizeof(state)) == 0,
         "%s: reject touched state", Name);
   CHECK(memcmp(stream, F->Stream, sizeof(stream)) == 0,
         "%s: reject wrote the stream buffer", Name);
   CHECK(memcmp(perframe, F->PerFrame, sizeof(perframe)) == 0,
         "%s: reject wrote the per-frame block", Name);
}

/* 在 vp9_build_reject 之后核对 SubCode 与 Expected。 */
static void
vp9_reject_extra (const char *Name, uint32_t SubCode, uint32_t Expected)
{
   CHECK(vp9_last_reject.SubCode == SubCode,
         "%s: subcode %u, expected %u", Name, vp9_last_reject.SubCode, SubCode);
   CHECK(vp9_last_reject.Expected == Expected,
         "%s: expected-value %u, expected %u", Name,
         vp9_last_reject.Expected, Expected);
}

/*
 * 两帧逐条手算。除期望表外核对：码流补零（帧尾到 176 全 0，缓冲其余不动）、
 * 每帧块的计数区全 0、差分表内容（关键帧带关键帧分割表与 y/uv 十段，帧间全
 * 0）、Out 四项、成功提交状态（关键帧后第 0 个上下文有效；参考 colmv 与
 * 最近输出 colmv 分开保存）。
 */
static void
test_build_key_inter (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   static BUILD_EXPECT     Exp[BUILD_KEY_COUNT];
   uint32_t                i;
   uint32_t                AddrCount = 0u;

   /* 关键帧。 */
   build_fixture(&F, 1u);
   vp9_build_ok("keyframe", &F, &table);
   build_expect_table("keyframe", &table, build_key_expected,
                      BUILD_KEY_COUNT);
   CHECK(F.Out.Ctx == 0u && F.Out.CtxValid == 0u && F.Out.SegRotate == 1u &&
         F.Out.MissingMask == 0u,
         "keyframe out: ctx %u valid %u rotate %u missing 0x%X",
         F.Out.Ctx, F.Out.CtxValid, F.Out.SegRotate, F.Out.MissingMask);
   CHECK(F.State.FrameNum == 1u && F.State.CtxValid[0] == 1u &&
         F.State.CtxValid[1] == 0u && F.State.CtxFrameNum[0] == 1u &&
         F.State.ColFrameNum == 1u && F.State.SegIdFrameNum == 1u &&
         F.State.SegIdFlip == 0u && F.State.PrevColmvAddr == 0x10710000u &&
         F.State.LastIntraOnly == 1u && F.State.LastShowFrame == 1u &&
         F.State.SurfaceFrameNum[3] == 1u,
         "keyframe commit: frame %u valid0 %u ctxnum %u col %u segid %u "
         "flip %u", F.State.FrameNum, F.State.CtxValid[0],
         F.State.CtxFrameNum[0], F.State.ColFrameNum, F.State.SegIdFrameNum,
         F.State.SegIdFlip);

   /* 码流补零：帧尾 48 到 176 全 0，缓冲其余保持 0xCD。 */
   for (i = F.StreamLength; i < 176u; i++)
      CHECK(F.Stream[i] == 0u, "keyframe padding byte %u = 0x%X", i,
            F.Stream[i]);
   for (i = 176u; i < sizeof(F.Stream); i++)
      CHECK(F.Stream[i] == 0xCDu, "keyframe byte %u overwritten", i);

   /* 每帧块：计数区 8192～24575 全 0；差分表按帧内布局。 */
   for (i = VCODEC_VP9_COUNT_OFFSET; i < VCODEC_VP9_PERFRAME_SIZE; i++)
      CHECK(F.PerFrame[i] == 0u, "keyframe count byte %u = 0x%X", i,
            F.PerFrame[i]);
   for (i = 0u; i < VCODEC_VP9_DELTA_PART_OFFSET; i++)
      CHECK(F.PerFrame[i] == 0u, "keyframe delta flag byte %u = 0x%X", i,
            F.PerFrame[i]);
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_PART_OFFSET,
                vcodec_vp9_kf_partition_probs,
                sizeof(vcodec_vp9_kf_partition_probs)) == 0,
         "keyframe delta kf partition differs");
   /* y/uv 十段每段 128 字节：y 模式一行 90 字节按 27、27、27、9 排在四个
    * 32 字节块（段尾各补 5 个 0），段内偏移 105 起是 uv 模式切片。 */
   CHECK(F.PerFrame[1376u] == vcodec_vp9_kf_y_mode_probs[0][0][0] &&
         F.PerFrame[1376u + 26u] == vcodec_vp9_kf_y_mode_probs[0][2][8] &&
         F.PerFrame[1376u + 27u] == 0u,
         "keyframe delta y chunk 0 spot: %u %u %u", F.PerFrame[1376u],
         F.PerFrame[1376u + 26u], F.PerFrame[1376u + 27u]);
   CHECK(F.PerFrame[1376u + 32u] == vcodec_vp9_kf_y_mode_probs[0][3][0] &&
         F.PerFrame[1376u + 64u] == vcodec_vp9_kf_y_mode_probs[0][6][0] &&
         F.PerFrame[1376u + 96u] == vcodec_vp9_kf_y_mode_probs[0][9][0],
         "keyframe delta y chunk 1..3 spots");
   CHECK(F.PerFrame[1376u + 105u] == vcodec_vp9_kf_uv_mode_probs[0][0],
         "keyframe delta uv slice byte = 0x%X", F.PerFrame[1376u + 105u]);
   CHECK(F.PerFrame[1376u + 128u] == vcodec_vp9_kf_y_mode_probs[1][0][0],
         "keyframe delta y row 1 byte = 0x%X", F.PerFrame[1376u + 128u]);

   for (i = 0u; i < table.Count; i++) {
      if ((table.Entry[i].Flags & RKG_VID_REG_F_IOVA) != 0u) {
         AddrCount++;
         CHECK(vdpu381_vp9_reg_is_addr(table.Entry[i].Reg) != 0u,
               "keyframe: entry %u reg 0x%03X flagged but not in kernel set",
               i, table.Entry[i].Reg);
      }
   }
   CHECK(AddrCount == 44u, "keyframe: addr entry count %u", AddrCount);
   CHECK(vcodec_wtab_check(&table, F.In.ResvStart, F.In.ResvSize, NULL) ==
         VCODEC_WTAB_OK, "keyframe: local check failed");

   /* 第一个帧间帧：同一底稿的 DXVA 与码流头都按帧间帧填写（状态接关键帧提交
    * 后的值），期望表从关键帧复制后改九条。 */
   memcpy(Exp, build_key_expected, sizeof(Exp));
   for (i = 0u; i < sizeof(build_inter_diff) / sizeof(BUILD_EXPECT); i++)
      build_set_expected(Exp, BUILD_KEY_COUNT, build_inter_diff[i].Reg,
                         build_inter_diff[i].Flags,
                         build_inter_diff[i].Value);

   fixture_set_inter(&F);
   vp9_build_ok("inter", &F, &table);
   build_expect_table("inter", &table, Exp, BUILD_KEY_COUNT);
   CHECK(F.Out.Ctx == 0u && F.Out.CtxValid == 1u && F.Out.SegRotate == 0u &&
         F.Out.MissingMask == 7u,
         "inter out: ctx %u valid %u rotate %u missing 0x%X", F.Out.Ctx,
         F.Out.CtxValid, F.Out.SegRotate, F.Out.MissingMask);
   CHECK(F.State.FrameNum == 2u && F.State.PrevColmvAddr == 0x10710000u &&
         F.State.LastIntraOnly == 0u && F.State.SegIdFlip == 0u,
         "inter commit: frame %u prev colmv 0x%llX intra %u",
         F.State.FrameNum, (unsigned long long)F.State.PrevColmvAddr,
         F.State.LastIntraOnly);

   /* 帧间差分表：无更新项，除 MPP 规定的 23 个 0xff 保留字节外全 0；
    * 计数区正常清 0。 */
   for (i = 0u; i < VCODEC_VP9_DELTA_SIZE; i++) {
      uint8_t Want = (i >= VCODEC_VP9_DELTA_INTER_MV_OFFSET - 23u &&
                      i < VCODEC_VP9_DELTA_INTER_MV_OFFSET) ? 0xFFu : 0u;
      CHECK(F.PerFrame[i] == Want, "inter delta byte %u = 0x%X, expected 0x%X", i,
            F.PerFrame[i], Want);
   }
   for (i = VCODEC_VP9_COUNT_OFFSET; i < VCODEC_VP9_PERFRAME_SIZE; i++)
      CHECK(F.PerFrame[i] == 0u, "inter count byte %u = 0x%X", i,
            F.PerFrame[i]);

   /* Err 可省（NULL）；Out 可省（NULL）。 */
   build_fixture(&F, 1u);
   CHECK(vcodec_vp9_build(&F.In, &F.State, &table, NULL, NULL) ==
         VCODEC_VP9_OK, "null err/out rejected: %u",
         vcodec_vp9_build(&F.In, &F.State, &table, NULL, NULL));
}

/*
 * reg168 与 reg170 的地址装配（底稿是设想值，帧序取 320×180 一段的形态：
 * 关键帧、不容错帧间帧、容错帧间帧、再一张不容错帧间帧）：
 *   - 关键帧：reg168 = 上下文块 + 40960（全 0 段图区），reg169 = 段图第 1 块，
 *     reg170 = 本帧 colmv。
 *   - 不容错帧间帧（尺寸不变）：reg168 = 关键帧写过的第 1 块，reg170 = 关键帧
 *     的 colmv。
 *   - 容错帧间帧（输出到表面 4）：reg168 回到全 0 区，reg169 = 第 0 块，reg170
 *     = 表面 4 自己的 colmv，不取上一帧的；状态里的参考 colmv 不变。
 *   - 其后不容错帧间帧（表面 3）：reg168 = 容错帧写出的第 0 块（本帧写出的段
 *     图照旧进轮换），reg170 = 容错帧的 colmv（容错帧显示，按 MPP 的规则前进）。
 */
static void
test_build_past_independence (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   static const uint32_t   RefIdx[3] = { 0u, 1u, 2u };
   const RKG_VID_REG_ENTRY *E168, *E169, *E170;

   build_fixture(&F, 1u);
   F.Surfaces[4] = F.Surfaces[3];
   F.Surfaces[4].YAddress = 0x10800000u;
   F.Surfaces[4].ColmvAddress = 0x10810000u;

   vp9_build_ok("past independence key", &F, &table);
   E168 = build_find(&table, VDPU381_REG_VP9_SEG_LAST_BASE);
   E169 = build_find(&table, VDPU381_REG_VP9_SEG_CUR_BASE);
   E170 = build_find(&table, VDPU381_REG_VP9_PREV_COLMV_BASE);
   CHECK(E168 != NULL &&
         E168->Value == 0x10500000u + VCODEC_VP9_ZERO_SEGMAP_OFFSET &&
         E168->Flags == RKG_VID_REG_F_IOVA,
         "key: reg168 0x%X", E168 != NULL ? E168->Value : 0u);
   CHECK(E169 != NULL && E169->Value == 0x10511000u, "key: reg169 0x%X",
         E169 != NULL ? E169->Value : 0u);
   CHECK(E170 != NULL && E170->Value == 0x10710000u, "key: reg170 0x%X",
         E170 != NULL ? E170->Value : 0u);

   fixture_set_inter(&F);
   vp9_build_ok("past independence inter", &F, &table);
   E168 = build_find(&table, VDPU381_REG_VP9_SEG_LAST_BASE);
   E170 = build_find(&table, VDPU381_REG_VP9_PREV_COLMV_BASE);
   CHECK(E168 != NULL && E168->Value == 0x10511000u, "inter: reg168 0x%X",
         E168 != NULL ? E168->Value : 0u);
   CHECK(E170 != NULL && E170->Value == 0x10710000u, "inter: reg170 0x%X",
         E170 != NULL ? E170->Value : 0u);

   F.Pic.error_resilient_mode = 1u;
   F.Pic.CurrPic.bPicEntry = 4u;
   head_inter_er(F.Stream, RefIdx, 3u, F.Pic.width, F.Pic.height, 1u);
   vp9_build_ok("past independence error resilient", &F, &table);
   E168 = build_find(&table, VDPU381_REG_VP9_SEG_LAST_BASE);
   E169 = build_find(&table, VDPU381_REG_VP9_SEG_CUR_BASE);
   E170 = build_find(&table, VDPU381_REG_VP9_PREV_COLMV_BASE);
   CHECK(E168 != NULL &&
         E168->Value == 0x10500000u + VCODEC_VP9_ZERO_SEGMAP_OFFSET,
         "error resilient: reg168 0x%X", E168 != NULL ? E168->Value : 0u);
   CHECK(E169 != NULL && E169->Value == 0x10510000u,
         "error resilient: reg169 0x%X", E169 != NULL ? E169->Value : 0u);
   CHECK(E170 != NULL && E170->Value == 0x10810000u,
         "error resilient: reg170 0x%X", E170 != NULL ? E170->Value : 0u);
   CHECK(F.State.PrevColmvAddr == 0x10710000u &&
         F.State.LastColmvAddr == 0x10810000u,
         "error resilient commit: prev 0x%llX last 0x%llX",
         (unsigned long long)F.State.PrevColmvAddr,
         (unsigned long long)F.State.LastColmvAddr);

   F.Pic.error_resilient_mode = 0u;
   F.Pic.CurrPic.bPicEntry = 3u;
   head_inter(F.Stream, RefIdx, 3u, F.Pic.width, F.Pic.height);
   vp9_build_ok("past independence after error resilient", &F, &table);
   E168 = build_find(&table, VDPU381_REG_VP9_SEG_LAST_BASE);
   E170 = build_find(&table, VDPU381_REG_VP9_PREV_COLMV_BASE);
   CHECK(E168 != NULL && E168->Value == 0x10510000u,
         "after error resilient: reg168 0x%X", E168 != NULL ? E168->Value : 0u);
   CHECK(E170 != NULL && E170->Value == 0x10810000u,
         "after error resilient: reg170 0x%X", E170 != NULL ? E170->Value : 0u);
}

/* 带地址标志的恰是内核 VP9 集合的 44 个，普通条目都不带标志。 */
static void
test_build_addr_flags (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   uint32_t                i, AddrCount = 0u;

   build_fixture(&F, 1u);
   vp9_build_ok("addr flags", &F, &table);

   for (i = 0u; i < table.Count; i++) {
      uint32_t Flagged = (table.Entry[i].Flags & RKG_VID_REG_F_IOVA) != 0u;

      if (vdpu381_vp9_reg_is_addr(table.Entry[i].Reg) != 0u) {
         CHECK(Flagged, "addr flags: reg 0x%03X in set without flag",
               table.Entry[i].Reg);
         AddrCount++;
      } else {
         CHECK(!Flagged, "addr flags: reg 0x%03X flagged but not in set",
               table.Entry[i].Reg);
      }
   }
   CHECK(AddrCount == 44u, "addr flags: count %u", AddrCount);
}

/*
 * frame_context_idx 0～3：四个上下文都无效时读缺省表、
 * 写回指向各自的上下文——reg028 写下标为号加 1、读下标 0，reg162 = 上下文
 * 块、reg172 = 上下文块加（号加 1）×8192、reg099 = 0。
 */
static void
test_build_ctx_loop (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   unsigned                Ctx;

   for (Ctx = 0u; Ctx < 4u; Ctx++) {
      const RKG_VID_REG_ENTRY *E;
      uint32_t Reg028, Expect;

      build_fixture(&F, 0u);
      F.Pic.frame_context_idx = (uint32_t)Ctx;
      vp9_build_ok("ctx loop", &F, &table);

      E = build_find(&table, VDPU381_REG_MULTI_CORE_CTRL);
      CHECK(E != NULL, "ctx %u: reg028 missing", Ctx);
      Reg028 = E != NULL ? E->Value : 0u;
      Expect = Ctx + 1u; /* 写下标为号加 1，读缺省表读下标 0 */
      CHECK(Reg028 == Expect, "ctx %u: reg028 0x%X expected 0x%X", Ctx,
            Reg028, Expect);

      E = build_find(&table, VDPU381_REG_LAST_PROB_BASE);
      CHECK(E != NULL && E->Value == F.In.CtxGpu,
            "ctx %u: reg162 0x%X expected default table", Ctx,
            E != NULL ? E->Value : 0u);
      E = build_find(&table, VDPU381_REG_VP9_PROB_WRITE_BASE);
      CHECK(E != NULL && E->Value == F.In.CtxGpu + 8192u * (Ctx + 1u),
            "ctx %u: reg172 0x%X", Ctx, E != NULL ? E->Value : 0u);
      E = build_find(&table, VDPU381_REG_VP9_PROB_FRAME_NUM);
      CHECK(E != NULL && E->Value == 0u, "ctx %u: reg099 = %u", Ctx,
            E != NULL ? E->Value : 0u);
      CHECK(F.Out.Ctx == Ctx && F.Out.CtxValid == 0u, "ctx %u: out", Ctx);
      CHECK(F.State.CtxValid[Ctx] == 1u, "ctx %u: refresh not applied", Ctx);
   }
}

/* profile 2（10 位）：位深 2/2 通过，行距按字节宽 400 的下界取 448。 */
static void
test_build_profile2 (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;

   build_fixture(&F, 1u);
   F.Pic.profile = 2u;
   F.Pic.BitDepthMinus8Luma = 2u;
   F.Pic.BitDepthMinus8Chroma = 2u;
   head_key(F.Stream, 2u, 0u, 320u, 240u);
   F.In.OutputStride = 448u;
   F.Surfaces[3].Stride = 448u;
   vp9_build_ok("profile2", &F, &table);

   E = build_find(&table, VDPU381_REG_Y_HOR_STRIDE);
   CHECK(E != NULL && E->Value == 28u, "profile2: reg018 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_REG_Y_STRIDE);
   CHECK(E != NULL && E->Value == 448u * 256u / 16u,
         "profile2: reg020 = %u", E != NULL ? E->Value : 0u);
   CHECK(F.Surfaces[3].Stride * F.Surfaces[3].HeightAligned / 16u == 7168u,
         "profile2: reg085 spot");
   /* 无效参考的 reg085 保持 0；地址仍回退到当前表面。 */
   E = build_find(&table, VDPU381_VP9_REF_Y_SIZE_REG(0));
   CHECK(E != NULL && E->Value == 0u, "profile2: reg085 = %u",
         E != NULL ? E->Value : 0u);
}

/*
 * 关键帧降分辨率超过 2 倍：320×240 的关键帧，三个参考沿用指向 1920×1080 表面
 * 5 的旧值。出表通过；Out.MissingMask 为 0；MPP 在帧内帧上正常写参考的行距、
 * 平面大小、宽高与地址，只不写缩放，故 reg079、reg085、reg106、reg107 取表面
 * 5 的值，reg088 写 0，reg164 是表面 5 的亮度。之后的帧间帧带同一组参考按尺
 * 寸界拒绝（REJ_STATE），状态不变。
 */
static void
test_build_key_downscale (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   unsigned                Ref;

   build_fixture(&F, 1u);
   F.Pic.ref_frame_map[0].bPicEntry = 5u;
   F.Pic.ref_frame_coded_width[0] = 1920u;
   F.Pic.ref_frame_coded_height[0] = 1080u;
   for (Ref = 0u; Ref < 3u; Ref++)
      F.Pic.frame_refs[Ref].bPicEntry = 5u;
   F.Surfaces[5].YAddress = 0x10800000u;
   F.Surfaces[5].ColmvAddress = 0x10A00000u;
   F.Surfaces[5].Stride = 1920u;
   F.Surfaces[5].HeightAligned = 1088u;
   F.Surfaces[5].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
   F.Surfaces[5].Width = 1920u;
   F.Surfaces[5].Height = 1080u;

   vp9_build_ok("key downscale", &F, &table);
   CHECK(F.Out.MissingMask == 0u, "key downscale: missing 0x%X",
         F.Out.MissingMask);
   E = build_find(&table, VDPU381_VP9_REF_STRIDE_Y_REG(0));
   CHECK(E != NULL && E->Value == 120u, "key downscale: reg079 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_Y_SIZE_REG(0));
   CHECK(E != NULL && E->Value == 1920u * 1088u / 16u,
         "key downscale: reg085 = %u", E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_WIDTH_REG(0));
   CHECK(E != NULL && E->Value == 1920u, "key downscale: reg106 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_HEIGHT_REG(0));
   CHECK(E != NULL && E->Value == 1080u, "key downscale: reg107 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_SCALE_HOR_REG(0));
   CHECK(E != NULL && E->Value == 0u, "key downscale: reg088 = %u",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_VP9_REF_ADDR_REG(0));
   CHECK(E != NULL && E->Value == 0x10800000u, "key downscale: reg164 = 0x%X",
         E != NULL ? E->Value : 0u);

   fixture_set_inter(&F);
   vp9_build_reject("inter downscale", &F, VCODEC_VP9_REJ_STATE,
                    "ref_frame_coded_width", 1920u);
}

/* 底稿的帧间帧上放三个有效参考：LAST、GOLDEN、ALTREF 依次是表面 5、6、7，
 * 在槽 0、1、2，LAST、GOLDEN 与本帧同为 320×240，ALTREF 宽为 AltWidth。 */
static void
fixture_three_refs (BUILD_FIXTURE *F, uint32_t AltWidth)
{
   uint32_t Ref;

   build_fixture(F, 0u);
   for (Ref = 0u; Ref < 3u; Ref++) {
      uint32_t S = 5u + Ref;

      F->Pic.frame_refs[Ref].bPicEntry = (UCHAR)S;
      F->Pic.ref_frame_map[Ref].bPicEntry = (UCHAR)S;
      F->Pic.ref_frame_coded_width[Ref] = (Ref == 2u) ? AltWidth : 320u;
      F->Pic.ref_frame_coded_height[Ref] = 240u;
      F->Surfaces[S].YAddress = 0x10800000u + 0x100000u * Ref;
      F->Surfaces[S].ColmvAddress = 0x10880000u + 0x100000u * Ref;
      F->Surfaces[S].Stride = (Ref == 2u) ? 704u : 320u;
      F->Surfaces[S].HeightAligned = 256u;
      F->Surfaces[S].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
      F->Surfaces[S].Width = F->Pic.ref_frame_coded_width[Ref];
      F->Surfaces[S].Height = 240u;
   }
}

/*
 * 越界参考的写表（设想值）：320×240 的帧间帧，ALTREF 宽 672（> 2 × 320），
 * LAST、GOLDEN 在界内。接受，出参 RefDimMask 为 0x4、MissingMask 为 0；ALTREF
 * 的亮度与 colmv 地址等于当前帧（表面 3）、缩放 0x4000、行距、平面大小、宽高
 * 与帧号写 0；LAST、GOLDEN 的寄存器与 ALTREF 宽 640（恰在界内）时逐值相同。
 */
static void
test_build_ref_dim (void)
{
   static BUILD_FIXTURE    F, G;
   static RKG_VID_SUB_PRIV table, inbound;
   static const struct {
      uint16_t Reg;
      uint32_t Value;
   } AltExpect[] = {
      { VDPU381_VP9_REF_ADDR_REG(2),        0x10700000u },
      { VDPU381_VP9_REF_COLMV_ADDR_REG(2),  0x10710000u },
      { VDPU381_VP9_REF_SCALE_HOR_REG(2),   0x4000u },
      { VDPU381_VP9_REF_SCALE_VER_REG(2),   0x4000u },
      { VDPU381_VP9_REF_STRIDE_Y_REG(2),    0u },
      { VDPU381_VP9_REF_STRIDE_UV_REG(2),   0u },
      { VDPU381_VP9_REF_Y_SIZE_REG(2),      0u },
      { VDPU381_VP9_REF_WIDTH_REG(2),       0u },
      { VDPU381_VP9_REF_HEIGHT_REG(2),      0u },
      { VDPU381_VP9_REF_FRAME_NUM_REG(2),   0u },
   };
   const RKG_VID_REG_ENTRY *E, *E2;
   uint32_t                i, Ref;

   fixture_three_refs(&G, 640u);
   vp9_build_ok("altref 640 in range", &G, &inbound);
   CHECK(G.Out.RefDimMask == 0u && G.Out.MissingMask == 0u,
         "altref 640 in range: ref dim 0x%X missing 0x%X", G.Out.RefDimMask,
         G.Out.MissingMask);
   E = build_find(&inbound, VDPU381_VP9_REF_SCALE_HOR_REG(2));
   CHECK(E != NULL && E->Value == 0x8000u, "altref 640 in range: reg092 0x%X",
         E != NULL ? E->Value : 0u);

   fixture_three_refs(&F, 672u);
   vp9_build_ok("altref 672 out of range", &F, &table);
   CHECK(F.Out.RefDimMask == 0x4u && F.Out.MissingMask == 0u,
         "altref 672 out of range: ref dim 0x%X missing 0x%X",
         F.Out.RefDimMask, F.Out.MissingMask);
   for (i = 0u; i < sizeof(AltExpect) / sizeof(AltExpect[0]); i++) {
      E = build_find(&table, AltExpect[i].Reg);
      CHECK(E != NULL && E->Value == AltExpect[i].Value,
            "altref 672 out of range: reg 0x%03X = 0x%X, expected 0x%X",
            AltExpect[i].Reg, E != NULL ? E->Value : 0u, AltExpect[i].Value);
   }
   for (Ref = 0u; Ref < 2u; Ref++) {
      const uint16_t Regs[] = {
         VDPU381_VP9_REF_ADDR_REG(Ref), VDPU381_VP9_REF_COLMV_ADDR_REG(Ref),
         VDPU381_VP9_REF_SCALE_HOR_REG(Ref), VDPU381_VP9_REF_SCALE_VER_REG(Ref),
         VDPU381_VP9_REF_STRIDE_Y_REG(Ref), VDPU381_VP9_REF_STRIDE_UV_REG(Ref),
         VDPU381_VP9_REF_Y_SIZE_REG(Ref), VDPU381_VP9_REF_WIDTH_REG(Ref),
         VDPU381_VP9_REF_HEIGHT_REG(Ref), VDPU381_VP9_REF_FRAME_NUM_REG(Ref),
      };

      for (i = 0u; i < sizeof(Regs) / sizeof(Regs[0]); i++) {
         E = build_find(&table, Regs[i]);
         E2 = build_find(&inbound, Regs[i]);
         CHECK(E != NULL && E2 != NULL && E->Value == E2->Value &&
                  E->Flags == E2->Flags,
               "ref %u reg 0x%03X: 0x%X with altref out of range, 0x%X in "
               "range", Ref, Regs[i], E != NULL ? E->Value : 0u,
               E2 != NULL ? E2->Value : 0u);
      }
   }

   /* 三个参考全部越界：拒绝，状态与缓冲不变（vp9_build_reject 逐字节核）。 */
   fixture_three_refs(&F, 672u);
   F.Pic.ref_frame_coded_width[0] = 672u;
   F.Pic.ref_frame_coded_width[1] = 672u;
   vp9_build_reject("all refs out of range", &F, VCODEC_VP9_REJ_STATE,
                    "ref_frame_coded_width", 672u);
   vp9_reject_extra("all refs out of range", VCODEC_VP9_STATE_REJ_REF_DIM, 0u);
}

/*
 * 段 feature 与两套环路滤波偏移（取值走上一帧）：关键帧带段使能、feature
 * 数据取负值（q −255、lf −63、ref 3）与 abs_delta，段概率 pred 全 255、
 * tree 10～70；帧间帧的 reg067～075 取这些值，差分表的段概率两槽照写。
 */
static void
test_build_seg_feature (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   unsigned                i;
   static const uint8_t    Tree[7] = { 10, 20, 30, 40, 50, 60, 70 };

   build_fixture(&F, 1u);
   F.Pic.stVP9Segments.enabled = 1u;
   F.Pic.stVP9Segments.abs_delta = 1u;
   F.Pic.stVP9Segments.feature_mask[0] = 0x0Fu;
   F.Pic.stVP9Segments.feature_data[0][0] = -255;
   F.Pic.stVP9Segments.feature_data[0][1] = -63;
   F.Pic.stVP9Segments.feature_data[0][2] = 3;
   F.Pic.stVP9Segments.feature_data[0][3] = 1;
   F.Pic.mode_deltas[0] = 3;
   F.Pic.mode_deltas[1] = -4;
   for (i = 0u; i < 7u; i++)
      F.Pic.stVP9Segments.tree_probs[i] = Tree[i];
   memset(F.Pic.stVP9Segments.pred_probs, 255u,
          sizeof(F.Pic.stVP9Segments.pred_probs));
   vp9_build_ok("seg keyframe", &F, &table);

   /* 帧内差分表：段预测槽在 320、段树槽在 323。 */
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_SEGPRED_OFFSET,
                F.Pic.stVP9Segments.pred_probs, 3u) == 0,
         "seg keyframe: delta pred slot differs");
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_SEGTREE_OFFSET, Tree, 7u) == 0,
         "seg keyframe: delta tree slot differs");

   /* 帧间帧：同一底稿的 DXVA 与码流头都按帧间帧填写、段关掉（状态接关键帧提
    * 交后的值）。
    * reg067 = abs(bit0) + q 使能(bit1) + q −255 的 9 位补码 257 左 2 (0x404)
    * + lf 使能(bit11=0x800) + lf −63 的 7 位补码 65 左 12 (0x41000) + ref 使
    * 能(bit19=0x80000) + ref 3 左 20 (0x300000) + skip 使能(bit22=0x400000)
    * = 0x7C1C07；reg068～074 段掩码全 0 写 0；reg075 低 14 位 = 3 |
    * (−4 & 0x7F) << 7 = 15875，加上一帧段使能、显示、帧内、尺寸相同四位
    * （0xF0000）得 0xF3E03；reg094 = 1、0、−1、−1 打包 0xFFFC001。 */
   fixture_set_inter(&F);
   F.Pic.stVP9Segments.enabled = 0u;
   F.Pic.stVP9Segments.abs_delta = 0u;
   memset(F.Pic.stVP9Segments.feature_mask, 0u,
          sizeof(F.Pic.stVP9Segments.feature_mask));
   vp9_build_ok("seg inter", &F, &table);
   E = build_find(&table, VDPU381_VP9_SEG_REG(0));
   CHECK(E != NULL && E->Value == 0x7C1C07u, "seg inter: reg067 = 0x%X",
         E != NULL ? E->Value : 0u);
   for (i = 1u; i < 8u; i++) {
      E = build_find(&table, VDPU381_VP9_SEG_REG(i));
      CHECK(E != NULL && E->Value == 0u, "seg inter: reg%03u = 0x%X",
            67u + i, E != NULL ? E->Value : 0u);
   }
   E = build_find(&table, VDPU381_REG_VP9_SEG_INFO);
   CHECK(E != NULL && E->Value == 0xF3E03u, "seg inter: reg075 = 0x%X",
         E != NULL ? E->Value : 0u);
   E = build_find(&table, VDPU381_REG_VP9_REF_DELTA);
   CHECK(E != NULL && E->Value == 0xFFFC001u, "seg inter: reg094 = 0x%X",
         E != NULL ? E->Value : 0u);

   /* 帧间差分表：段两槽照写（368、371），其余无更新项全 0。 */
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_INTER_SEGPRED_OFFSET,
                F.Pic.stVP9Segments.pred_probs, 3u) == 0,
         "seg inter: delta pred slot differs");
   CHECK(memcmp(F.PerFrame + VCODEC_VP9_DELTA_INTER_SEGTREE_OFFSET, Tree,
                7u) == 0, "seg inter: delta tree slot differs");
}

/* 超时阈值四档（64 对齐宽高）与 fault 用例（阈值 1 原样写）。 */
static void
test_build_timeout (void)
{
   static const struct {
      uint32_t Width;
      uint32_t Height;
      uint32_t Stride;
      uint32_t Timeout;
   } Tiers[] = {
      { 320u, 240u, 320u, 0xEFFFFFu },    /* 320×256 = 81920 */
      { 1920u, 1024u, 1920u, 0xEFFFFFu }, /* 1920×1024，小于 1920×1088 */
      { 1920u, 1080u, 1920u, 0x2CFFFFFu }, /* 1920×1088 恰等于上界，按"小于"落 4K 档 */
      { 1984u, 1088u, 1984u, 0x2CFFFFFu }, /* 1984×1088，过 1080p 档 */
      { 4096u, 2304u, 4096u, 0x4FFFFFFu }, /* 恰 4K 像素，落 8K 档 */
      { 7680u, 4352u, 7680u, 0xFFFFFFFFu }, /* 过 8K 档 */
   };
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   const RKG_VID_REG_ENTRY *E;
   unsigned                T;

   for (T = 0u; T < sizeof(Tiers) / sizeof(Tiers[0]); T++) {
      build_fixture(&F, 1u);
      F.Pic.width = Tiers[T].Width;
      F.Pic.height = Tiers[T].Height;
      head_key(F.Stream, 0u, 0u, Tiers[T].Width, Tiers[T].Height);
      F.In.OutputStride = Tiers[T].Stride;
      F.In.OutputHeight = ((Tiers[T].Height + 63u) / 64u) * 64u;
      F.Surfaces[3].Stride = Tiers[T].Stride;
      F.Surfaces[3].HeightAligned = F.In.OutputHeight;
      vp9_build_ok("timeout tier", &F, &table);
      E = build_find(&table, VDPU381_REG_TIMEOUT);
      CHECK(E != NULL && E->Value == Tiers[T].Timeout,
            "timeout: %ux%u reg032 = 0x%X expected 0x%X", Tiers[T].Width,
            Tiers[T].Height, E != NULL ? E->Value : 0u, Tiers[T].Timeout);
   }

   build_fixture(&F, 1u);
   F.In.TimeoutThreshold = 1u;
   vp9_build_ok("fault timeout", &F, &table);
   E = build_find(&table, VDPU381_REG_TIMEOUT);
   CHECK(E != NULL && E->Value == 1u, "fault: reg032 = 0x%X",
         E != NULL ? E->Value : 0u);
}

/*
 * intra_only 帧的非压缩头：frame_type 1、show_frame 0、error_resilient 0、
 * intra_only 1、reset_frame_context 0、同步码；profile 大于 0 时带
 * color_config（ten_or_twelve_bit 0、色彩空间 0、color_range 0）；
 * refresh_frame_flags 0xFF；宽高减 1。
 */
static void
head_intra_only (uint8_t *Buf, uint32_t Profile, uint32_t Width,
                 uint32_t Height)
{
   uint32_t Pos = 0u;

   memset(Buf, 0, 10u);
   head_put(Buf, &Pos, 2u, 2u);
   head_put(Buf, &Pos, Profile & 1u, 1u);
   head_put(Buf, &Pos, (Profile >> 1) & 1u, 1u);
   head_put(Buf, &Pos, 0u, 1u); /* show_existing_frame */
   head_put(Buf, &Pos, 1u, 1u); /* frame_type：非关键帧 */
   head_put(Buf, &Pos, 0u, 1u); /* show_frame */
   head_put(Buf, &Pos, 0u, 1u); /* error_resilient_mode */
   head_put(Buf, &Pos, 1u, 1u); /* intra_only */
   head_put(Buf, &Pos, 0u, 2u); /* reset_frame_context */
   head_put(Buf, &Pos, 0x498342u, 24u);
   if (Profile > 0u) {
      head_put(Buf, &Pos, 0u, 1u);
      head_put(Buf, &Pos, 0u, 3u);
      head_put(Buf, &Pos, 0u, 1u);
   }
   head_put(Buf, &Pos, 0xFFu, 8u); /* refresh_frame_flags */
   head_put(Buf, &Pos, Width - 1u, 16u);
   head_put(Buf, &Pos, Height - 1u, 16u);
}

/*
 * 入口对码流的核对：帧长先于读码流与容量比较；非压缩头的 profile、位深、
 * 同步码、色彩空间与帧尺寸与 DXVA 比较（关键帧、intra_only 帧、帧间帧的
 * found_ref 与显式尺寸）；非压缩头装不下这些字段；State 为空。每一种拒绝都
 * 核对码、字段名与码流一侧的取值，不一致类另核 DXVA 一侧的取值
 * （Expected）；vp9_build_reject 同时核对不写补零区、计数区与差分表、不改
 * 状态。真实输入取 libvpx 一致性码流 vp90-2-09-lf_deltas 第 0 帧（352×240
 * 关键帧，vcodec_vp9_vectors_data.h 里同一份字节）的前 10 字节。
 */
static void
test_build_stream_head (void)
{
   static const uint8_t    LfDeltas0[10] = {
      0x82, 0x49, 0x83, 0x42, 0x00, 0x15, 0xF0, 0x0E, 0xF4, 0x10,
   };
   static const uint32_t   RefIdx[3] = { 0u, 4u, 7u };
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;

   /* 帧长大于容量：末字节恰是超帧索引的标记，仍先报容量，说明拒绝发生在读
    * 码流之前。 */
   build_fixture(&F, 1u);
   F.In.StreamCapacity = 40u;
   F.Stream[47] = 0xC0u;
   vp9_build_reject("length over capacity", &F,
                    VCODEC_VP9_REJ_STREAM_CAPACITY,
                    "slice[0].SliceBytesInBuffer", 48u);
   build_fixture(&F, 1u);
   F.Slices[0].SliceBytesInBuffer = 257u;
   vp9_build_reject("length over buffer", &F, VCODEC_VP9_REJ_STREAM_CAPACITY,
                    "slice[0].SliceBytesInBuffer", 257u);

   /* 码流 profile 与 DXVA 不同：DXVA 0 配码流 2，DXVA 2 配码流 0。 */
   build_fixture(&F, 1u);
   head_key(F.Stream, 2u, 0u, 320u, 240u);
   vp9_build_reject("dxva p0 stream p2", &F, VCODEC_VP9_REJ_PROFILE,
                    "stream.profile", 2u);
   vp9_reject_extra("dxva p0 stream p2", 0u, 0u);
   build_fixture(&F, 1u);
   F.Pic.profile = 2u;
   F.Pic.BitDepthMinus8Luma = 2u;
   F.Pic.BitDepthMinus8Chroma = 2u;
   F.In.OutputStride = 448u;
   vp9_build_reject("dxva p2 stream p0", &F, VCODEC_VP9_REJ_PROFILE,
                    "stream.profile", 0u);
   vp9_reject_extra("dxva p2 stream p0", 0u, 2u);

   /* profile 2 的码流是 12 位，DXVA 是 10 位。 */
   build_fixture(&F, 1u);
   F.Pic.profile = 2u;
   F.Pic.BitDepthMinus8Luma = 2u;
   F.Pic.BitDepthMinus8Chroma = 2u;
   F.In.OutputStride = 448u;
   head_key(F.Stream, 2u, 1u, 320u, 240u);
   vp9_build_reject("stream 12 bit", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "stream.bit_depth", 12u);
   vp9_reject_extra("stream 12 bit", 0u, 10u);

   /* 关键帧的显式尺寸大于、小于 DXVA。 */
   build_fixture(&F, 1u);
   head_key(F.Stream, 0u, 0u, 640u, 240u);
   vp9_build_reject("stream wider", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_width", 640u);
   vp9_reject_extra("stream wider", 0u, 320u);
   build_fixture(&F, 1u);
   head_key(F.Stream, 0u, 0u, 320u, 480u);
   vp9_build_reject("stream taller", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_height", 480u);
   vp9_reject_extra("stream taller", 0u, 240u);
   build_fixture(&F, 1u);
   head_key(F.Stream, 0u, 0u, 160u, 240u);
   vp9_build_reject("stream narrower", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_width", 160u);

   /* 同步码错、profile 0 的 RGB 色彩空间、非压缩头 8 字节装不下帧尺寸。 */
   build_fixture(&F, 1u);
   F.Stream[1] = 0x48u;
   vp9_build_reject("sync code", &F, VCODEC_VP9_REJ_SYNC_CODE,
                    "stream.frame_sync_code", 0x488342u);
   build_fixture(&F, 1u);
   F.Stream[4] |= 0xE0u;
   vp9_build_reject("rgb", &F, VCODEC_VP9_REJ_SUBSAMPLING,
                    "stream.color_space", 7u);
   build_fixture(&F, 1u);
   F.Pic.uncompressed_header_size_byte_aligned = 8u;
   vp9_build_reject("head short", &F, VCODEC_VP9_REJ_HEADER_SIZE,
                    "uncompressed_header_size_byte_aligned", 8u);

   /* 真实码流的头：352×240 与 DXVA 352×240 一致时通过，DXVA 写 320 时拒绝。 */
   build_fixture(&F, 1u);
   memcpy(F.Stream, LfDeltas0, sizeof(LfDeltas0));
   F.Pic.width = 352u;
   F.In.OutputStride = 384u;
   F.Surfaces[3].Stride = 384u;
   vp9_build_ok("lf_deltas frame 0 head", &F, &table);
   build_fixture(&F, 1u);
   memcpy(F.Stream, LfDeltas0, sizeof(LfDeltas0));
   vp9_build_reject("lf_deltas head vs 320", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_width", 352u);
   vp9_reject_extra("lf_deltas head vs 320", 0u, 320u);

   /* intra_only 帧（profile 0，不带 color_config）：尺寸一致通过，不一致拒绝。 */
   build_fixture(&F, 0u);
   F.Pic.intra_only = 1u;
   F.Pic.show_frame = 0u;
   head_intra_only(F.Stream, 0u, 320u, 240u);
   vp9_build_ok("intra_only head", &F, &table);
   build_fixture(&F, 0u);
   F.Pic.intra_only = 1u;
   F.Pic.show_frame = 0u;
   head_intra_only(F.Stream, 0u, 320u, 256u);
   vp9_build_reject("intra_only taller", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_height", 256u);

   /* 帧间帧：显式尺寸一致通过、不一致拒绝；found_ref 落在 GOLDEN（frame_refs[1]
    * 的实际 DPB 表面号 4，池号只是码流的 3 位参考池下标、不参与查表），表项
    * Index7Bits 为该表面号、编码宽高在同一项上；与 DXVA 一致通过、不一致拒绝；
    * 表面号在表里找不到时不核对。 */
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 3u, 320u, 240u);
   vp9_build_ok("inter explicit size", &F, &table);
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 3u, 640u, 240u);
   vp9_build_reject("inter explicit wider", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "stream.frame_width", 640u);
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   F.Pic.ref_frame_map[4].bPicEntry = 4u;
   F.Pic.ref_frame_coded_width[4] = 320u;
   F.Pic.ref_frame_coded_height[4] = 240u;
   F.Pic.frame_refs[1].bPicEntry = 4u; /* GOLDEN 的实际 DPB 表面号 */
   vp9_build_ok("inter found ref", &F, &table);
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   F.Pic.ref_frame_map[4].bPicEntry = 4u;
   F.Pic.ref_frame_coded_width[4] = 640u;
   F.Pic.ref_frame_coded_height[4] = 480u;
   F.Pic.frame_refs[1].bPicEntry = 4u;
   vp9_build_reject("inter found ref wider", &F, VCODEC_VP9_REJ_FRAME_SIZE,
                    "ref_frame_coded_width", 640u);
   vp9_reject_extra("inter found ref wider", 0u, 320u);
   build_fixture(&F, 0u);
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   F.Pic.ref_frame_coded_width[4] = 640u;
   vp9_build_ok("inter found ref unmapped", &F, &table);

   /* 码流与 DXVA 的帧型不同：DXVA 关键帧配帧间帧头，DXVA 帧间帧配关键帧头，
    * 都按 frame_type 拒绝；DXVA 帧间帧（intra_only 1、show_frame 0）配码流
    * 的普通隐藏帧间帧头（intra_only 0），按 intra_only 拒绝。 */
   build_fixture(&F, 1u);
   head_inter(F.Stream, RefIdx, 3u, 320u, 240u);
   vp9_build_reject("dxva key stream inter", &F, VCODEC_VP9_REJ_FRAME_TYPE,
                    "stream.frame_type", 1u);
   vp9_reject_extra("dxva key stream inter", 0u, 0u);
   build_fixture(&F, 0u);
   head_key(F.Stream, 0u, 0u, 320u, 240u);
   vp9_build_reject("dxva inter stream key", &F, VCODEC_VP9_REJ_FRAME_TYPE,
                    "stream.frame_type", 0u);
   vp9_reject_extra("dxva inter stream key", 0u, 1u);
   build_fixture(&F, 0u);
   F.Pic.intra_only = 1u;
   F.Pic.show_frame = 0u;
   head_intra_only(F.Stream, 0u, 320u, 240u);
   F.Stream[1] &= 0x7Fu; /* 第 8 位（第 1 字节最高位）intra_only 清 0 */
   vp9_build_reject("dxva intra_only stream inter", &F,
                    VCODEC_VP9_REJ_FRAME_TYPE, "stream.intra_only", 0u);
   vp9_reject_extra("dxva intra_only stream inter", 0u, 1u);

   /* State 为空。 */
   {
      VCODEC_VP9_ERROR E;
      uint32_t         Got;

      build_fixture(&F, 1u);
      memset(&E, 0, sizeof(E));
      Got = vcodec_vp9_build(&F.In, NULL, &table, NULL, &E);
      CHECK(Got == VCODEC_VP9_REJ_STATE_NULL && E.Field != NULL &&
               strcmp(E.Field, "state") == 0,
            "state null: code %u field %s", Got,
            E.Field != NULL ? E.Field : "(null)");
      CHECK(strcmp(vcodec_vp9_reason_name(VCODEC_VP9_REJ_FRAME_SIZE),
                   "FRAME_SIZE") == 0 &&
               strcmp(vcodec_vp9_reason_name(VCODEC_VP9_REJ_FRAME_TYPE),
                      "FRAME_TYPE") == 0 &&
               strcmp(vcodec_vp9_reason_name(VCODEC_VP9_REJ_TOTAL), "?") == 0,
            "reason names");
   }
}

/*
 * 码流的 ref_frame_idx 与参考名的次序不同（变分辨率码流）：宿主按名次序填
 * ref_frame_map 的前三槽（LAST→0、GOLDEN→1、ALTREF→2），每项的 Index7Bits 是
 * 该参考的池号（与 frame_refs 同号空间）。本帧 320×240；三个参考的池号
 * LAST 2、GOLDEN 0、ALTREF 1；LAST 是上一个 GOP 的 640×480（只作别的参考的尺
 * 寸），GOLDEN 与 ALTREF 与本帧同为 320×240。
 *   · found_ref 落在 GOLDEN 上：池号 0，取尺寸要在整张 8 项表里找 Index7Bits
 *     等于 0 的那一项（名次序的槽 1）；拿池号直接索引槽 0 会读到 LAST 的
 *     640×480，误拒本帧（修前拒在这一条）。
 *   · found_ref 落在 ALTREF 上：池号 1，找的是名次序的槽 2。
 *   · GOLDEN 那一项写没有的池号 7：不核对尺寸，缺失参考由跨帧决策回退。
 */
static void
test_build_ref_slot (void)
{
   static const uint32_t  RefIdx[3] = { 2u, 0u, 1u };
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   uint32_t               Ref;

   build_fixture(&F, 0u);
   for (Ref = 0u; Ref < 3u; Ref++) {
      uint32_t Surface = 5u + Ref;

      /* 名次序的槽 Ref 是参考名 Ref：池号写进 Index7Bits，编码宽高按池号。 */
      F.Pic.ref_frame_map[Ref].bPicEntry = (UCHAR)RefIdx[Ref];
      F.Pic.ref_frame_coded_width[Ref] = (Ref == 0u) ? 640u : 320u;
      F.Pic.ref_frame_coded_height[Ref] = (Ref == 0u) ? 480u : 240u;
      F.Pic.frame_refs[Ref].bPicEntry = (UCHAR)RefIdx[Ref];
      F.Surfaces[Surface].Width = F.Pic.ref_frame_coded_width[Ref];
      F.Surfaces[Surface].Height = F.Pic.ref_frame_coded_height[Ref];
      F.Surfaces[Surface].Stride = F.Pic.ref_frame_coded_width[Ref];
      F.Surfaces[Surface].HeightAligned = F.Pic.ref_frame_coded_height[Ref];
      F.Surfaces[Surface].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
      F.Surfaces[Surface].YAddress = 0x10800000u + 0x100000u * Ref;
      F.Surfaces[Surface].ColmvAddress = 0x10880000u + 0x100000u * Ref;
   }

   /* LAST（池 2，表下标 0）是 640×480，只在别处被参考时如此。 */
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   vp9_build_ok("ref slot golden", &F, &table);
   CHECK(F.Out.MissingMask == 0u && F.Out.RefDimMask == 0u,
         "ref slot golden: missing 0x%X ref dim 0x%X", F.Out.MissingMask,
         F.Out.RefDimMask);

   /* found_ref 落在 ALTREF（池 1，表下标 2，320×240）。 */
   head_inter(F.Stream, RefIdx, 2u, 0u, 0u);
   vp9_build_ok("ref slot altref", &F, &table);
   CHECK(F.Out.MissingMask == 0u && F.Out.RefDimMask == 0u,
         "ref slot altref: missing 0x%X ref dim 0x%X", F.Out.MissingMask,
         F.Out.RefDimMask);

   /* 池号在表里找不到：不核对尺寸，缺失参考由跨帧决策回退。 */
   F.Pic.ref_frame_map[1].bPicEntry = 7u;
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   vp9_build_ok("ref slot unmapped", &F, &table);
   CHECK(F.Out.MissingMask == 0x2u,
         "ref slot unmapped: missing 0x%X", F.Out.MissingMask);
}

/*
 * 参考的 DPB 表面号与码流的 3 位参考池下标不是同一个号空间（修后的
 * check_inter_size）：宿主按名次序填 ref_frame_map 的前三槽（LAST→0、
 * GOLDEN→1、ALTREF→2），每项的 Index7Bits 是实际 DPB 表面号（这里 5、7、9），
 * frame_refs 给同一表面号；码流的 ref_frame_idx 是池号（这里 {1,5,2}）。本帧
 * 320×240；LAST 是 640×480，GOLDEN/ALTREF 是 320×240。found_ref 落在 GOLDEN：
 * 池号 5、实际表面 7。旧实现拿池号 5 在表里找 Index7Bits==5 的项（LAST，
 * 640×480）→ 误拒本帧；修后按 frame_refs[1]=7 找到 GOLDEN 的 320×240 → 通过。
 */
static void
test_build_ref_slot_by_surface (void)
{
   static const uint32_t RefIdx[3] = { 1u, 5u, 2u };
   static const uint32_t Surface[3] = { 5u, 7u, 9u };
   static BUILD_FIXTURE   F;
   static RKG_VID_SUB_PRIV table;
   uint32_t               Ref;

   build_fixture(&F, 0u);
   for (Ref = 0u; Ref < 3u; Ref++) {
      const uint32_t S = Surface[Ref];

      /* 名次序的槽 Ref：Index7Bits 是实际 DPB 表面号，编码宽高按该表面。 */
      F.Pic.ref_frame_map[Ref].bPicEntry = (UCHAR)S;
      F.Pic.ref_frame_coded_width[Ref] = (Ref == 0u) ? 640u : 320u;
      F.Pic.ref_frame_coded_height[Ref] = (Ref == 0u) ? 480u : 240u;
      F.Pic.frame_refs[Ref].bPicEntry = (UCHAR)S;
      F.Surfaces[S].Width = F.Pic.ref_frame_coded_width[Ref];
      F.Surfaces[S].Height = F.Pic.ref_frame_coded_height[Ref];
      F.Surfaces[S].Stride = F.Pic.ref_frame_coded_width[Ref];
      F.Surfaces[S].HeightAligned = F.Pic.ref_frame_coded_height[Ref];
      F.Surfaces[S].BitDepth = VCODEC_VP9_BIT_DEPTH_8;
      F.Surfaces[S].YAddress = 0x10800000u + 0x100000u * Ref;
      F.Surfaces[S].ColmvAddress = 0x10880000u + 0x100000u * Ref;
   }

   /* found_ref 落在 GOLDEN（池号 5、实际表面 7，320×240）。 */
   head_inter(F.Stream, RefIdx, 1u, 0u, 0u);
   vp9_build_ok("ref slot by surface golden", &F, &table);
   CHECK(F.Out.MissingMask == 0u && F.Out.RefDimMask == 0u,
         "ref slot by surface: missing 0x%X ref dim 0x%X", F.Out.MissingMask,
         F.Out.RefDimMask);

   /* found_ref 落在 ALTREF（池号 2、实际表面 9，320×240）。 */
   head_inter(F.Stream, RefIdx, 2u, 0u, 0u);
   vp9_build_ok("ref slot by surface altref", &F, &table);
   CHECK(F.Out.MissingMask == 0u && F.Out.RefDimMask == 0u,
         "ref slot by surface altref: missing 0x%X ref dim 0x%X",
         F.Out.MissingMask, F.Out.RefDimMask);
}

/*
 * 入口的拒绝（的未定值枚举）：出参带字段名与取值，失败不改
 * 状态。未列的容错帧两位、interp_filter 0～4、tile 列行 0～6/0～2、无损帧
 * 由状态层与压缩头层覆盖，这里补 DXVA 字段与码流头上的每一种。
 */
static void
test_build_reject (void)
{
   static BUILD_FIXTURE F;
   static RKG_VID_SUB_PRIV table;
   unsigned             i;

   build_fixture(&F, 1u);
   F.In.Pic = NULL;
   vp9_build_reject("pic null", &F, VCODEC_VP9_REJ_PIC_NULL, "pic", 0u);

   /* 写表结构为空：核对助手传的是本地表，这条直接调。 */
   {
      static RKG_VID_SUB_PRIV table;
      VCODEC_VP9_ERROR       E;
      uint32_t               Got;

      build_fixture(&F, 1u);
      memset(&E, 0, sizeof(E));
      memset(&table, 0xA5, sizeof(table));
      Got = vcodec_vp9_build(&F.In, &F.State, NULL, &F.Out, &E);
      CHECK(Got == VCODEC_VP9_REJ_PRIV_NULL, "priv null: code %u", Got);
      CHECK(E.Field != NULL && strcmp(E.Field, "priv") == 0,
            "priv null: field '%s'", E.Field != NULL ? E.Field : "(null)");
   }

   build_fixture(&F, 1u);
   F.In.Surfaces = NULL;
   vp9_build_reject("surfaces null", &F, VCODEC_VP9_REJ_SURFACE_NULL,
                    "surfaces", 0u);

   build_fixture(&F, 1u);
   F.In.Slices = NULL;
   vp9_build_reject("slices null", &F, VCODEC_VP9_REJ_SLICE_NULL, "slices",
                    0u);

   build_fixture(&F, 1u);
   F.In.SliceCount = 0u;
   vp9_build_reject("slices 0", &F, VCODEC_VP9_REJ_SLICE_NULL, "slices", 0u);

   build_fixture(&F, 1u);
   F.In.SliceCount = 2u;
   vp9_build_reject("slices 2", &F, VCODEC_VP9_REJ_SLICE_COUNT, "slices",
                    2u);

   build_fixture(&F, 1u);
   F.Slices[0].BSNALunitDataLocation = 16u;
   vp9_build_reject("slice location", &F, VCODEC_VP9_REJ_SLICE_LOCATION,
                    "slice[0].BSNALunitDataLocation", 16u);

   for (i = 1u; i <= 3u; i++) {
      build_fixture(&F, 1u);
      F.Slices[0].wBadSliceChopping = (uint16_t)i;
      vp9_build_reject("slice chopping", &F, VCODEC_VP9_REJ_SLICE_CHOP,
                       "wBadSliceChopping", i);
   }

   build_fixture(&F, 1u);
   F.In.StreamCpu = NULL;
   vp9_build_reject("stream null", &F, VCODEC_VP9_REJ_STREAM_NULL,
                    "stream.cpu", 0u);

   build_fixture(&F, 1u);
   F.In.PerFrameCpu = NULL;
   vp9_build_reject("perframe null", &F, VCODEC_VP9_REJ_PERFRAME_NULL,
                    "perframe.cpu", 0u);

   /* DXVA 的 profile 1、3 与未定义的 4、255；码流里的 profile 1、3。 */
   {
      static const uint32_t Bad[] = { 1u, 3u, 4u, 255u };

      for (i = 0u; i < sizeof(Bad) / sizeof(Bad[0]); i++) {
         build_fixture(&F, 1u);
         F.Pic.profile = (uint8_t)Bad[i];
         vp9_build_reject("profile", &F, VCODEC_VP9_REJ_PROFILE, "profile",
                          Bad[i]);
      }
   }
   build_fixture(&F, 1u);
   F.Stream[0] = 0xA0u; /* 标记 0b10、profile 低位 1 高位 0 */
   vp9_build_reject("stream profile 1", &F, VCODEC_VP9_REJ_PROFILE,
                    "stream.profile", 1u);
   build_fixture(&F, 1u);
   F.Stream[0] = 0xB0u; /* profile 两位都 1 */
   vp9_build_reject("stream profile 3", &F, VCODEC_VP9_REJ_PROFILE,
                    "stream.profile", 3u);

   /* 位深：非 0（profile 0）、非 2、两路不同。 */
   build_fixture(&F, 1u);
   F.Pic.BitDepthMinus8Luma = 4u;
   vp9_build_reject("bit depth luma", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "BitDepthMinus8Luma", 4u);
   build_fixture(&F, 1u);
   F.Pic.BitDepthMinus8Chroma = 4u;
   vp9_build_reject("bit depth chroma", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "BitDepthMinus8Chroma", 4u);
   build_fixture(&F, 1u);
   F.Pic.BitDepthMinus8Luma = 0u;
   F.Pic.BitDepthMinus8Chroma = 2u;
   vp9_build_reject("bit depth differ", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "BitDepthMinus8Chroma", 2u);
   build_fixture(&F, 1u);
   F.Pic.profile = 2u;
   F.Pic.BitDepthMinus8Luma = 2u;
   F.Pic.BitDepthMinus8Chroma = 0u;
   vp9_build_reject("bit depth p2", &F, VCODEC_VP9_REJ_BIT_DEPTH,
                    "BitDepthMinus8Chroma", 0u);

   /* subsampling 四种组合：全 1 通过（底稿），其余三种拒绝。 */
   build_fixture(&F, 1u);
   F.Pic.subsampling_x = 0u;
   vp9_build_reject("subsampling x", &F, VCODEC_VP9_REJ_SUBSAMPLING,
                    "subsampling_x", 0u);
   build_fixture(&F, 1u);
   F.Pic.subsampling_y = 0u;
   vp9_build_reject("subsampling y", &F, VCODEC_VP9_REJ_SUBSAMPLING,
                    "subsampling_y", 0u);
   build_fixture(&F, 1u);
   F.Pic.subsampling_x = 0u;
   F.Pic.subsampling_y = 0u;
   vp9_build_reject("subsampling both", &F, VCODEC_VP9_REJ_SUBSAMPLING,
                    "subsampling_x", 0u);

   build_fixture(&F, 1u);
   F.Pic.extra_plane = 1u;
   vp9_build_reject("extra plane", &F, VCODEC_VP9_REJ_EXTRA_PLANE,
                    "extra_plane", 1u);

   /* CurrPic 无效的两种写法（bPicEntry 0xFF 与 0x7F 都是 127）。 */
   build_fixture(&F, 1u);
   F.Pic.CurrPic.bPicEntry = 0xFFu;
   vp9_build_reject("currpic ff", &F, VCODEC_VP9_REJ_CUR_PIC,
                    "CurrPic.Index7Bits", 127u);
   build_fixture(&F, 1u);
   F.Pic.CurrPic.bPicEntry = 0x7Fu;
   vp9_build_reject("currpic 7f", &F, VCODEC_VP9_REJ_CUR_PIC,
                    "CurrPic.Index7Bits", 127u);

   /* 码流头：帧标记 0、1、3；show_existing；末尾超帧索引。 */
   for (i = 0u; i <= 3u; i++) {
      if (i == 2u)
         continue;
      build_fixture(&F, 1u);
      F.Stream[0] = (uint8_t)(i << 6);
      vp9_build_reject("frame marker", &F, VCODEC_VP9_REJ_STREAM_MARKER,
                       "stream.frame_marker", i);
   }
   build_fixture(&F, 1u);
   F.Stream[0] = 0x88u; /* show_existing 位 3 置 1 */
   vp9_build_reject("show existing", &F, VCODEC_VP9_REJ_SHOW_EXISTING,
                    "show_existing_frame", 1u);
   /* 末尾超帧索引：按 VP9 附录 B 的整字节校验。首尾两个 marker 字节必须
    * 完全相同（(marker<<5)|(frames<<2)|magnitude）。frames_minus1=0、mag=0 的
    * 索引长 3 字节（首 marker、一个帧长字节、尾 marker），首尾相同 → 拒绝。 */
   build_fixture(&F, 1u);
   F.Stream[45] = 0xC0u;
   F.Stream[46] = 0x01u;
   F.Stream[47] = 0xC0u;
   vp9_build_reject("superframe", &F, VCODEC_VP9_REJ_SUPERFRAME,
                    "stream.superframe_index", 0xC0u);
   /* 首字节高三位也是 0b110、但低 5 位与末字节不同：整字节不等，不是超帧，
    * 正常单帧必须放行（libvpx parse_superframe_index 比的是整字节）。 */
   build_fixture(&F, 1u);
   F.Stream[45] = 0xC1u;
   F.Stream[46] = 0x01u;
   F.Stream[47] = 0xC0u;
   vp9_build_ok("frame tail 0xc0 with different low bits", &F, &table);
   /* 普通单帧的末字节碰巧以 0b110 开头（索引首字节不是标记）：放行。 */
   build_fixture(&F, 1u);
   F.Stream[45] = 0x00u;
   F.Stream[46] = 0x12u;
   F.Stream[47] = 0xC0u;
   vp9_build_ok("normal frame tail 0xc0", &F, &table);
   /* 按末字节算出的索引长（2 + 8 * 8 = 66）超过帧长 48：放行。 */
   build_fixture(&F, 1u);
   F.Stream[47] = 0xDFu; /* marker 110, frames_minus1 7, magnitude 3 */
   vp9_build_ok("superframe index longer than the frame", &F, &table);

   /* 两个头大小：非压缩头为 0；与压缩头之和越帧长。 */
   build_fixture(&F, 1u);
   F.Pic.uncompressed_header_size_byte_aligned = 0u;
   vp9_build_reject("header size 0", &F, VCODEC_VP9_REJ_HEADER_SIZE,
                    "uncompressed_header_size_byte_aligned", 0u);
   build_fixture(&F, 1u);
   F.Pic.first_partition_size = 100u;
   vp9_build_reject("header size over", &F, VCODEC_VP9_REJ_HEADER_SIZE,
                    "first_partition_size", 110u);

   /* 宽高与行距：布局层拒绝；码流容量不足。 */
   build_fixture(&F, 1u);
   F.Pic.width = 63u;
   head_key(F.Stream, 0u, 0u, 63u, 240u);
   vp9_build_reject("width 63", &F, VCODEC_VP9_REJ_LAYOUT, "width", 63u);
   vp9_reject_extra("width 63", VCODEC_VP9_LAYOUT_REJ_SIZE_MIN, 0u);
   build_fixture(&F, 1u);
   F.Pic.height = 63u;
   head_key(F.Stream, 0u, 0u, 320u, 63u);
   vp9_build_reject("height 63", &F, VCODEC_VP9_REJ_LAYOUT, "height", 63u);
   build_fixture(&F, 1u);
   F.In.OutputStride = 200u;
   vp9_build_reject("stride 200", &F, VCODEC_VP9_REJ_LAYOUT, "stride", 200u);
   build_fixture(&F, 1u);
   F.In.OutputStride = 16u * 0x10000u;
   vp9_build_reject("stride 16x0x10000", &F, VCODEC_VP9_REJ_LAYOUT, "stride",
                    16u * 0x10000u);
   build_fixture(&F, 1u);
   F.In.OutputHeight = 100u;
   vp9_build_reject("height align 100", &F, VCODEC_VP9_REJ_LAYOUT,
                    "aligned_height", 100u);
   build_fixture(&F, 1u);
   F.In.StreamCapacity = 64u;
   vp9_build_reject("stream capacity", &F, VCODEC_VP9_REJ_STREAM_CAPACITY,
                    "stream.capacity", 176u);

   /* 压缩头：越过 first_partition_size（帧间帧的更新位超过 1 字节）与首位
    * 标记位非 0；插值滤波保留值 5～7。 */
   build_fixture(&F, 0u);
   F.Pic.first_partition_size = 1u;
   vp9_build_reject("hdr overrun", &F, VCODEC_VP9_REJ_HDR, "size", 1u);
   vp9_reject_extra("hdr overrun", VCODEC_VP9_HDR_REJ_RANGE, 0u);
   build_fixture(&F, 1u);
   F.Stream[10] = 0x80u;
   vp9_build_reject("hdr marker", &F, VCODEC_VP9_REJ_HDR, "marker", 1u);
   vp9_reject_extra("hdr marker", VCODEC_VP9_HDR_REJ_MARKER, 0u);
   build_fixture(&F, 1u);
   F.Pic.interp_filter = 5u;
   vp9_build_reject("interp filter 5", &F, VCODEC_VP9_REJ_HDR,
                    "interp_filter", 5u);

   /* 参考尺寸越界（状态层）：参考 4096 宽超过本帧 2 倍。 */
   build_fixture(&F, 0u);
   F.Pic.frame_refs[0].bPicEntry = 5u;
   F.Pic.ref_frame_map[0].bPicEntry = 5u;
   F.Pic.ref_frame_coded_width[0] = 4096u;
   F.Pic.ref_frame_coded_height[0] = 240u;
   vp9_build_reject("ref dims", &F, VCODEC_VP9_REJ_STATE,
                    "ref_frame_coded_width", 4096u);
   vp9_reject_extra("ref dims", VCODEC_VP9_STATE_REJ_REF_DIM, 0u);
}

/*
 * 本地核对（预留区与各 GPU 地址）：0x10000（命令缓冲）与 0x10200000（第一
 * 块解码分配）在预留区外，通过；预留区内的 0x200000、0x101FF000 与 0x0080
 * 0000 被核对层拒绝（内核原因码 IOVA_RESV，出参 field entry.value）；地址
 * 上界 0xFFE00000 被拒（内核原因码 IOVA_HI）。
 */
static void
test_build_local_check (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;

   build_fixture(&F, 1u);
   F.In.StreamGpu = 0x10000u;
   vp9_build_ok("command buffer address", &F, &table);
   F.In.StreamGpu = 0x10200000u;
   vp9_build_ok("first decode allocation", &F, &table);

   build_fixture(&F, 1u);
   F.Surfaces[3].YAddress = 0x200000u;
   vp9_build_reject("reserve start", &F, VCODEC_VP9_REJ_WTAB, "entry.value",
                    0x200000u);
   build_fixture(&F, 1u);
   F.Surfaces[3].YAddress = 0x101FF000u;
   vp9_build_reject("reserve end", &F, VCODEC_VP9_REJ_WTAB, "entry.value",
                    0x101FF000u);
   build_fixture(&F, 1u);
   F.Surfaces[3].YAddress = 0x00800000u;
   vp9_build_reject("reserve middle", &F, VCODEC_VP9_REJ_WTAB, "entry.value",
                    0x00800000u);
   {
      VCODEC_VP9_STATE state = F.State;
      VCODEC_VP9_ERROR E;

      /* 出参带核对层的偏移与原因码：第一条落在预留区的是 reg130（输出表面）。 */
      memset(&E, 0, sizeof(E));
      (void)vcodec_vp9_build(&F.In, &state, &table, NULL, &E);
      CHECK(E.Reg == VDPU381_REG_DECOUT_BASE, "reserve middle: reg 0x%X",
            E.Reg);
      CHECK(E.SubCode == VCODEC_WTAB_REJ_IOVA_RESV,
            "reserve middle: subcode %u", E.SubCode);
   }
   build_fixture(&F, 1u);
   F.Surfaces[3].YAddress = 0xFFE00000u;
   vp9_build_reject("iova limit", &F, VCODEC_VP9_REJ_WTAB, "entry.value",
                    0xFFE00000u);
}

/*
 * 保留字段不影响输出：Reserved8Bits、Reserved16Bits、Reserved32Bits 与
 * StatusReportFeedbackNumber 取非 0，写表与全 0 的底稿逐字节相同；tile 列
 * 6 行 2、容错帧两位、无损量化、interp_filter 4、高精度、
 * frame_parallel_decoding_mode 同样只改 reg103 的对应位，不改结构其余。
 */
static void
test_build_reserved (void)
{
   static BUILD_FIXTURE    F0;
   static RKG_VID_SUB_PRIV table0;
   static RKG_VID_SUB_PRIV table1;

   build_fixture(&F0, 1u);
   vp9_build_ok("reserved baseline", &F0, &table0);

   build_fixture(&F0, 1u);
   F0.Pic.Reserved8Bits = 0xA5u;
   F0.Pic.Reserved16Bits = 0x5A5Au;
   F0.Pic.Reserved32Bits = 0xDEADBEEFu;
   F0.Pic.StatusReportFeedbackNumber = 0x12345678u;
   vp9_build_ok("reserved fields", &F0, &table1);
   CHECK(memcmp(&table0, &table1, sizeof(table0)) == 0,
         "reserved fields changed the table");

   /* tile 列 6 行 2：库不核对 tile 数，输出不变（新底稿，避开帧间状态）。 */
   build_fixture(&F0, 1u);
   vp9_build_ok("tile baseline", &F0, &table0);
   build_fixture(&F0, 1u);
   F0.Pic.log2_tile_cols = 6u;
   F0.Pic.log2_tile_rows = 2u;
   vp9_build_ok("tile 6x2", &F0, &table1);
   CHECK(memcmp(&table0, &table1, sizeof(table0)) == 0,
         "tile counts changed the table");
}

/* 写表层的 reg103 bit30 与 reg075 bit18 对照：直接读表项，不靠状态字段间接推断。 */
static uint32_t
build_field_bits (const RKG_VID_SUB_PRIV *Table, uint16_t Reg, uint32_t Shift,
                  uint32_t Width)
{
   const RKG_VID_REG_ENTRY *E = build_find(Table, Reg);

   return E != NULL ? (E->Value >> Shift) & ((1u << Width) - 1u) : 0xFFFFFFFFu;
}

static void
test_build_last_key_vs_intra_only (void)
{
   static BUILD_FIXTURE    F;
   static RKG_VID_SUB_PRIV table;
   uint32_t                key30, intra18;

   /* ① KEY（frame_type=0）-> inter：reg103 bit30=1、reg075 bit18=1。 */
   build_fixture(&F, 1u);
   vp9_build_ok("last key baseline", &F, &table);
   CHECK(F.State.LastKey == 1u && F.State.LastIntraOnly == 1u,
         "build key state key/intra %u/%u", F.State.LastKey,
         F.State.LastIntraOnly);
   fixture_set_inter(&F);
   vp9_build_ok("last key->inter", &F, &table);
   key30 = build_field_bits(&table, VDPU381_REG_VP9_PROB_CTRL,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH);
   intra18 = build_field_bits(&table, VDPU381_REG_VP9_SEG_INFO,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH);
   CHECK(key30 == 1u && intra18 == 1u,
         "build key->inter reg103 bit30=%u reg075 bit18=%u", key30, intra18);

   /* ② intra_only（frame_type=1, intra_only=1）-> inter：reg103 bit30=0、
    * reg075 bit18=1。 */
   build_fixture(&F, 0u);
   F.Pic.intra_only = 1u;
   F.Pic.show_frame = 0u;
   head_intra_only(F.Stream, 0u, F.Pic.width, F.Pic.height);
   vp9_build_ok("last intra_only baseline", &F, &table);
   CHECK(F.State.LastKey == 0u && F.State.LastIntraOnly == 1u,
         "build intra_only state key/intra %u/%u", F.State.LastKey,
         F.State.LastIntraOnly);
   F.Pic.show_frame = 1u;
   fixture_set_inter(&F);
   vp9_build_ok("last intra_only->inter", &F, &table);
   key30 = build_field_bits(&table, VDPU381_REG_VP9_PROB_CTRL,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH);
   intra18 = build_field_bits(&table, VDPU381_REG_VP9_SEG_INFO,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH);
   CHECK(key30 == 0u && intra18 == 1u,
         "build intra_only->inter reg103 bit30=%u reg075 bit18=%u",
         key30, intra18);

   /* ③ inter -> inter：两位都是 0。 */
   build_fixture(&F, 0u);
   vp9_build_ok("last inter baseline", &F, &table);
   CHECK(F.State.LastKey == 0u && F.State.LastIntraOnly == 0u,
         "build inter state key/intra %u/%u", F.State.LastKey,
         F.State.LastIntraOnly);
   fixture_set_inter(&F);
   vp9_build_ok("last inter->inter", &F, &table);
   key30 = build_field_bits(&table, VDPU381_REG_VP9_PROB_CTRL,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_SHIFT,
                            VDPU381_REG103_VP9_LAST_KEY_FRAME_WIDTH);
   intra18 = build_field_bits(&table, VDPU381_REG_VP9_SEG_INFO,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_SHIFT,
                              VDPU381_REG075_VP9_INTRA_ONLY_LAST_WIDTH);
   CHECK(key30 == 0u && intra18 == 0u,
         "build inter->inter reg103 bit30=%u reg075 bit18=%u", key30,
         intra18);
}

int
main (void)
{
   test_field_ranges();
   test_reg_offsets();
   test_pack_words();
   test_addr_regs();
   test_layout_sizes();
   test_layout_10bit();
   test_layout_stream();
   test_layout_constants();
   test_layout_reject();
   test_prob_tables();
   test_ctx_init_range();
   test_ctx_layout_spots();
   test_ctx_crc();
   test_ctx_reject();
   test_delta_constants();
   test_delta_reject();
   test_delta_intra_plain();
   test_delta_intra_coef_update();
   test_delta_intra_mode_update();
   test_delta_intra_seg();
   test_delta_inter_constants();
   test_delta_inter_reject();
   test_delta_inter_plain();
   test_delta_inter_mode_update();
   test_delta_inter_ref_update();
   test_delta_inter_mv_update();
   test_delta_inter_vs_intra();
   test_state_init();
   test_state_ctx_reset();
   test_state_er_forced();
   test_state_ctx_select();
   test_state_seg_rotate();
   test_state_frame_num();
   test_state_refs();
   test_state_intra_refs();
   test_state_seg_sticky();
   test_state_last_info();
   test_state_last_key_vs_intra_only();
   test_state_colmv_hidden();
   test_state_past_independence();
   test_state_ref_dim_depth();
   test_state_ctx_persist();
   test_state_no_change_on_fail();
   test_build_key_inter();
   test_build_last_key_vs_intra_only();
   test_build_past_independence();
   test_build_addr_flags();
   test_build_ctx_loop();
   test_build_profile2();
   test_build_key_downscale();
   test_build_ref_dim();
   test_build_seg_feature();
   test_build_timeout();
   test_build_reject();
   test_build_stream_head();
   test_build_ref_slot();
   test_build_ref_slot_by_surface();
   test_build_local_check();
   test_build_reserved();

   if (failures) {
      printf("vcodec_vp9: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_vp9: all passed\n");
   return 0;
}
