/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VP9 寄存器定义（vdpu381_vp9_regs.h）与缓冲布局（vcodec_vp9_layout.c）的
 * 主机单测，另有概率表、上下文块与差分表的用例。跨帧状态的用例在
 * vcodec_vp9_state_test.c（rkvcodec_vp9_state），写表入口的用例在
 * vcodec_vp9_build_test.c（rkvcodec_vp9_build），三个程序各自计数。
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

   if (failures) {
      printf("vcodec_vp9: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_vp9: all passed\n");
   return 0;
}
