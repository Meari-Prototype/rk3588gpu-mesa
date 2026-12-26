/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VDPU981 写表库的主机单测之一（rkvcodec_av1_frame）：序列与帧头参数段
 * （vcodec_av1_frame.c）、tile 段（vcodec_av1_tile.c）、分段与环路滤波段
 * （vcodec_av1_filter.c），以及错误恢复位与参考 6、7 的调整。期望值的来历与
 * 覆盖范围写在各节节首。共用的 failures、CHECK、取字段宏与底稿函数在
 * vcodec_av1_test.h；其余各节见 vcodec_av1_test.c 的文件头。
 * 文档：VID-REG-AV1
 */

#include "vcodec_av1_test.h"

/* ------------------------------------------------------------------ *
 * 序列与帧头参数段（vcodec_av1_frame.c）的主机单测。期望值按参考实现的算式
 * 手算：固定值、帧头开关、量化与量化矩阵、无损与 preskip、以 8 像素为单位的
 * 宽高与补零、超分辨率的步长与初值。覆盖四个尺寸、8 位与 10 位、tx_mode 的
 * 四种取值、插值滤波 0～4、量化矩阵级的 0xFF 与 0～15、超分辨率的分母两端与
 * 不缩放的两条路径。
 * ------------------------------------------------------------------ */

/* 一份 352×288 的帧间帧：宽高、位深、最大尺寸、量化与帧头开关都写成确定的
 * 值，各用例只改自己关心的字段。 */
static void
make_frame_pp (DXVA_PicParams_AV1 *Pp)
{
   memset(Pp, 0, sizeof(*Pp));
   Pp->width = 352u;
   Pp->height = 288u;
   Pp->max_width = 4096u;
   Pp->max_height = 2304u;
   Pp->bitdepth = VCODEC_AV1_BIT_DEPTH_8;
   Pp->superres_denom = 8u;
   Pp->seq_profile = 0u;
   Pp->format.frame_type = VCODEC_AV1_FRAME_TYPE_INTER;
   Pp->format.show_frame = 1u;
   Pp->format.subsampling_x = 1u;
   Pp->format.subsampling_y = 1u;
   Pp->primary_ref_frame = 3u;
   Pp->interp_filter = 2u;
   Pp->coding.tx_mode = 1u;
   Pp->coding.reference_mode = 1u;
   Pp->quantization.base_qindex = 40u;
   Pp->quantization.qm_y = 0xFFu;
   Pp->quantization.qm_u = 0xFFu;
   Pp->quantization.qm_v = 0xFFu;
}

/* 清表、调用一次，返回出参。 */
static void
run_frame_params (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_FRAME *F,
                  VCODEC_AV1_REG_SET *Set)
{
   memset(Set, 0, sizeof(*Set));
   CHECK(vcodec_av1_frame_params(Pp, F, Set, NULL) == VCODEC_AV1_FRAME_OK,
         "frame params");
}

/* 公共与模式的固定值、序列头、尺寸与补零。 */
static void
test_frame_fixed (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;

   memset(&F, 0, sizeof(F));
   make_frame_pp(&Pp);
   run_frame_params(&Pp, &F, &Set);

   CHECK(REGVAL(Set, REG_CONFIG, CFG_CLOCK_GATE) == 1u, "clock gate");
   CHECK(Set.Value[VDPU981_REG_MODE >> 2] == 0x88001100u, "mode word 0x%08X",
         Set.Value[VDPU981_REG_MODE >> 2]);
   CHECK(REGVAL(Set, REG_MODE, MODE_CODEC) == VDPU981_CODEC_AV1, "codec 17");
   CHECK(REGVAL(Set, REG_MODE, MODE_OUT_UNCOMPRESSED) == 1u, "out ec bypass");
   CHECK(REGVAL(Set, REG_MODE, MODE_WRITE_MV) == 1u, "write mv");
   CHECK(REGVAL(Set, REG_MODE, MODE_OUT_BYTE_WORD) == 0u, "byte word");
   CHECK(REGVAL(Set, REG_MODE, MODE_SKIP_MODE) == 0u, "skip mode off");

   /* 寄存器 50、56 不写：输入的 max_width 4096、max_height 2304 不进写表，两个
    * 寄存器整字为 0，与 MPP 的 HAL 相同（它不给这两个寄存器的字段赋值，整份
    * 寄存器结构写下去是 0）。 */
   CHECK(Set.Value[VDPU981_REG_MAX_WIDTH >> 2] == 0u, "reg50 0x%08X",
         Set.Value[VDPU981_REG_MAX_WIDTH >> 2]);
   CHECK(Set.Value[VDPU981_REG_MAX_HEIGHT >> 2] == 0u, "reg56 0x%08X",
         Set.Value[VDPU981_REG_MAX_HEIGHT >> 2]);
   CHECK(REGVAL(Set, REG_AXI, AXI_MAX_BURST) == 16u, "max burst");
   CHECK(REGVAL(Set, REG_AXI, AXI_BUS_WIDTH) == 2u, "bus width");
   CHECK(REGVAL(Set, REG_AXI_QOS, AXI_READ_OUTSTANDING) == 64u, "rd ostd");
   CHECK(REGVAL(Set, REG_AXI_QOS, AXI_WRITE_OUTSTANDING) == 64u, "wr ostd");
   CHECK(REGVAL(Set, REG_BUS_MODE, BUS_ERROR_CONCEAL) == 0u, "error conceal");
   CHECK(REGVAL(Set, REG_ALIGNMENT, ALIGNMENT) == 64u, "alignment");
   CHECK(REGVAL(Set, REG_APF, APF_THRESHOLD) == 8u, "apf threshold");
   CHECK(REGVAL(Set, REG_APF, APF_OFF) == 0u, "apf off");
   CHECK(Set.Value[VDPU981_REG_ALIGNMENT >> 2] == 64u, "alignment word");
   CHECK(Set.Value[VDPU981_REG_APF >> 2] == 8u, "apf word");

   /* 352×288：宽 44、高 36 个 8 像素单位，没有补零。 */
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_WIDTH_CB) == 44u, "width cb");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_HEIGHT_CB) == 36u, "height cb");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES) == 0u, "ref frames untouched");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_WIDTH_PAD) == 0u, "width pad 0");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_HEIGHT_PAD) == 0u, "height pad 0");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, MAX_CB_SIZE) == 6u, "max cb 64");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, MIN_CB_SIZE) == 3u, "min cb 8");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, COMP_PRED_FIXED_REF) == 0u, "fixed ref");
   CHECK(Set.Value[VDPU981_REG_PIC_INFO >> 2] == 0x01600900u, "pic info word");
   CHECK(Set.Value[VDPU981_REG_CB_LAYOUT >> 2] == 0x00007800u, "cb layout word");

   /* 宽度不是 8 的倍数：66 的补零是 6，宽高都是 9 个单位。 */
   Pp.width = 66u;
   Pp.height = 66u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_WIDTH_CB) == 9u, "66 width cb");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_HEIGHT_CB) == 9u, "66 height cb");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_WIDTH_PAD) == 6u, "66 width pad");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_HEIGHT_PAD) == 6u, "66 height pad");
   CHECK(Set.Value[VDPU981_REG_PIC_INFO >> 2] == 0x00480240u, "66 pic info");
   CHECK(Set.Value[VDPU981_REG_CB_LAYOUT >> 2] == 0xD8007800u, "66 cb layout");

   /* 1920×1080 与 4096×2304 的边界。 */
   Pp.width = 1920u;
   Pp.height = 1080u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(Set.Value[VDPU981_REG_PIC_INFO >> 2] == 0x078021C0u, "1080 pic info");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_WIDTH_PAD) == 0u, "1080 width pad");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_HEIGHT_PAD) == 0u, "1080 height pad");

   /* 库的尺寸上限（手册 5.4.6 节：7680×4320）：宽 960、高 540 个单位。 */
   Pp.width = VCODEC_AV1_MAX_WIDTH;
   Pp.height = VCODEC_AV1_MAX_HEIGHT;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_WIDTH_CB) == 960u, "max width cb");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_HEIGHT_CB) == 540u, "max height cb");
   CHECK(Set.Value[VDPU981_REG_PIC_INFO >> 2] == 0x1E008700u, "max pic info");

   /* 4096×2304 一档作对照：宽 512、高 288 个单位。 */
   Pp.width = 4096u;
   Pp.height = 2304u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(Set.Value[VDPU981_REG_PIC_INFO >> 2] == 0x10004800u, "4096 pic info");

   /* 64×64 的上限一侧：宽高各 8 个单位。 */
   Pp.width = VCODEC_AV1_MIN_DIM;
   Pp.height = VCODEC_AV1_MIN_DIM;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_WIDTH_CB) == 8u, "64 width cb");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_HEIGHT_CB) == 8u, "64 height cb");
}

/* 帧头开关与帧内、帧间、切换三种帧的错误恢复。 */
static void
test_frame_flags (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;

   memset(&F, 0, sizeof(F));
   make_frame_pp(&Pp);

   /* 帧间帧、primary ref 不是 7：只有 show_frame 一位。 */
   run_frame_params(&Pp, &F, &Set);
   CHECK(Set.Value[VDPU981_REG_FRAME_FLAGS >> 2] == 0x00010000u,
         "flags base 0x%08X", Set.Value[VDPU981_REG_FRAME_FLAGS >> 2]);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT) == 0u,
         "inter with primary ref");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_SHOW_FRAME) == 1u, "show frame");

   /* 帧间帧、primary ref 是 7：错误恢复。 */
   Pp.primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT) == 1u,
         "inter without primary ref");

   /* 帧内帧不管 primary ref：错误恢复为 1，帧内标志置位。 */
   Pp.primary_ref_frame = 0u;
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT) == 1u, "key frame");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_FORCE_INTEGER_MV) == 1u,
         "key integer mv");
   CHECK(REGVAL(Set, REG_DEPTH_Q, IDR_PIC) == 1u, "key idr flag");
   CHECK(REGVAL(Set, REG_DEPTH_Q, BASE_QINDEX) == 40u, "base qindex");
   CHECK(REGVAL(Set, REG_MODE, MODE_SKIP_MODE) == 0u, "key skip mode off");

   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_INTRA_ONLY;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT) == 1u,
         "intra only");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_FORCE_INTEGER_MV) == 1u,
         "intra only integer mv");
   CHECK(REGVAL(Set, REG_DEPTH_Q, IDR_PIC) == 1u, "intra only idr flag");

   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_SWITCH;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT) == 1u, "switch");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_FORCE_INTEGER_MV) == 0u,
         "switch integer mv");
   CHECK(REGVAL(Set, REG_DEPTH_Q, IDR_PIC) == 0u, "switch is not intra");

   /* 规范 5.9.2 推得出的两条：SWITCH 帧与显示的 KEY 帧恒为 1；use_ref_frame_mvs
    * 为 1 的帧不是错误恢复帧。帧间帧 primary_ref_frame 为 7、use_ref_frame_mvs 为 1
    * 是合法组合（非错误恢复帧显式编码 primary_ref_frame = 7），这时写 0，与
    * TEMPORAL_MVP = 1 不矛盾。 */
   Pp.coding.use_ref_frame_mvs = 1u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT) == 1u,
         "switch with ref frame mvs");
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_INTER;
   Pp.primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT) == 0u &&
         REGVAL(Set, REG_FRAME_FLAGS, FLAG_TEMPORAL_MVP) == 1u,
         "inter primary ref 7 with ref frame mvs");
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 0u,
         "inter primary ref 7 with ref frame mvs (helper)");
   Pp.coding.use_ref_frame_mvs = 0u;
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 1u,
         "inter primary ref 7 without ref frame mvs");
   /* 不显示的 KEY 帧：规范上两种取值都可能，按推断取 1。 */
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   Pp.format.show_frame = 0u;
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 1u, "hidden key frame");
   Pp.format.show_frame = 1u;
   Pp.primary_ref_frame = 0u;

   /* 全部开关打开，preskip 取跨帧推导的值；期望的字是各位的或。错误恢复位为 0：
    * use_ref_frame_mvs 为 1 的帧不是错误恢复帧。 */
   make_frame_pp(&Pp);
   Pp.primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;
   Pp.coding.intrabc = 1u;
   Pp.coding.screen_content_tools = 1u;
   Pp.coding.integer_mv = 1u;
   Pp.coding.reduced_tx_set = 1u;
   Pp.coding.dual_filter = 1u;
   Pp.coding.jnt_comp = 1u;
   Pp.coding.filter_intra = 1u;
   Pp.coding.intra_edge_filter = 1u;
   Pp.coding.use_ref_frame_mvs = 1u;
   Pp.coding.interintra_compound = 1u;
   Pp.coding.masked_compound = 1u;
   Pp.coding.switchable_motion_mode = 1u;
   Pp.coding.warped_motion = 1u;
   Pp.coding.disable_cdf_update = 1u;
   Pp.coding.use_128x128_superblock = 1u;
   Pp.format.show_frame = 1u;
   F.SegIdPreSkip = 1u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(Set.Value[VDPU981_REG_FRAME_FLAGS >> 2] == 0x001DBFF8u,
         "flags all 0x%08X", Set.Value[VDPU981_REG_FRAME_FLAGS >> 2]);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_FORCE_INTEGER_MV) == 1u,
         "force integer mv");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ALLOW_INTRABC) == 1u, "intrabc");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ALLOW_SCREEN_CONTENT) == 1u,
         "screen content");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_REDUCED_TX_SET) == 1u, "reduced tx");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_DUAL_FILTER) == 1u, "dual filter");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_JOINT_COMPOUND) == 1u, "jnt comp");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ALLOW_FILTER_INTRA) == 1u,
         "filter intra");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_INTRA_EDGE_FILTER) == 1u,
         "intra edge");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_TEMPORAL_MVP) == 1u, "temporal mvp");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ALLOW_INTERINTRA) == 1u,
         "interintra");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ALLOW_MASKED_COMPOUND) == 1u,
         "masked compound");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_SWITCHABLE_MOTION) == 1u,
         "switchable motion");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ALLOW_WARP) == 1u, "warp");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_NO_CDF_UPDATE) == 1u, "no cdf update");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_PRESKIP_SEGID) == 1u, "preskip");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, MAX_CB_SIZE) == 7u, "max cb 128");

   /* 允许屏幕内容工具才有整数运动矢量；不允许时写 0。 */
   Pp.coding.screen_content_tools = 0u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_FORCE_INTEGER_MV) == 0u,
         "no screen content mv");
}

/* 量化、量化矩阵、无损与变换方式、复合预测与插值滤波。 */
static void
test_frame_quant (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   uint32_t v;
   static const uint32_t tx_code[4] = { 0u, 3u, 4u, 3u };

   make_frame_pp(&Pp);
   memset(&F, 0, sizeof(F));
   run_frame_params(&Pp, &F, &Set);

   /* 量化矩阵级的“不用”是 0xFF，四位字段截成 15。 */
   CHECK(REGVAL(Set, REG_QM_LEVEL_Y, QM_LEVEL_Y) == 15u, "qm y 0xff");
   CHECK(REGVAL(Set, REG_QM_LEVEL_U, QM_LEVEL_U) == 15u, "qm u 0xff");
   CHECK(REGVAL(Set, REG_QM_LEVEL_V, QM_LEVEL_V) == 15u, "qm v 0xff");
   CHECK(Set.Value[VDPU981_REG_QM_LEVEL_Y >> 2] == 0x78000000u, "qm y word");
   CHECK(Set.Value[VDPU981_REG_QM_LEVEL_V >> 2] == 0x0003C000u, "qm v word");

   /* 0～15 原样写。 */
   Pp.quantization.qm_y = 0u;
   Pp.quantization.qm_u = 15u;
   Pp.quantization.qm_v = 1u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_QM_LEVEL_Y, QM_LEVEL_Y) == 0u, "qm y 0");
   CHECK(REGVAL(Set, REG_QM_LEVEL_U, QM_LEVEL_U) == 15u, "qm u 15");
   CHECK(REGVAL(Set, REG_QM_LEVEL_V, QM_LEVEL_V) == 1u, "qm v 1");

   /* 五个差值：符号按补码放进七位字段；无损与 delta q 的开关。 */
   Pp.quantization.y_dc_delta_q = -63;
   Pp.quantization.u_dc_delta_q = 63;
   Pp.quantization.u_ac_delta_q = -1;
   Pp.quantization.v_dc_delta_q = -5;
   Pp.quantization.v_ac_delta_q = 12;
   Pp.quantization.delta_q_present = 1u;
   Pp.quantization.delta_q_res = 3u;
   F.CodedLossless = 1u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_SEG_FLAGS, LOSSLESS) == 1u, "lossless");
   CHECK(REGVAL(Set, REG_SEG_FLAGS, QP_DELTA_LUMA_DC) == 65u, "y dc -63");
   CHECK(REGVAL(Set, REG_SEG_FLAGS, QP_DELTA_CHROMA_DC) == 63u, "u dc 63");
   CHECK(REGVAL(Set, REG_SEG_FLAGS, QP_DELTA_CHROMA_AC) == 127u, "u ac -1");
   CHECK(Set.Value[VDPU981_REG_SEG_FLAGS >> 2] == 0x82FFFA00u, "seg flags word");
   CHECK(REGVAL(Set, REG_QP_DELTA_V_DC, QP_DELTA_V_DC) == 123u, "v dc -5");
   CHECK(REGVAL(Set, REG_QP_DELTA_V_AC, QP_DELTA_V_AC) == 12u, "v ac 12");
   CHECK(Set.Value[VDPU981_REG_QP_DELTA_V_DC >> 2] == 0xF6000000u, "v dc word");
   CHECK(REGVAL(Set, REG_DELTA_Q, DELTA_Q_PRESENT) == 1u, "delta q present");
   CHECK(REGVAL(Set, REG_DELTA_Q, DELTA_Q_RES_LOG) == 3u, "delta q res 3");

   /* 位深：8 位写 0，10 位写 2。 */
   Pp.bitdepth = VCODEC_AV1_BIT_DEPTH_10;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_DEPTH_Q, DEPTH_LUMA_MINUS8) == 2u, "10-bit luma");
   CHECK(REGVAL(Set, REG_DEPTH_Q, DEPTH_CHROMA_MINUS8) == 2u, "10-bit chroma");
   CHECK(Set.Value[VDPU981_REG_DEPTH_Q >> 2] == 0x02C028A0u,
         "10-bit depth word 0x%08X", Set.Value[VDPU981_REG_DEPTH_Q >> 2]);

   /* 变换方式的硬件码：ONLY_4X4 为 0、LARGEST 为 3、SELECT 为 4，SDK 的第四
    * 种取值按 LARGEST 写。 */
   for (v = 0u; v <= 3u; v++) {
      Pp.bitdepth = VCODEC_AV1_BIT_DEPTH_8;
      Pp.coding.tx_mode = (UCHAR)v;
      run_frame_params(&Pp, &F, &Set);
      CHECK(REGVAL(Set, REG_CODING, TRANSFORM_MODE) == tx_code[v],
            "tx_mode %u code %u", v, REGVAL(Set, REG_CODING, TRANSFORM_MODE));
   }

   /* 插值滤波取 0～4；复合预测方式取 2 与 0；高精度运动矢量一位。 */
   for (v = 0u; v <= 4u; v++) {
      Pp.interp_filter = (UCHAR)v;
      Pp.coding.high_precision_mv = v & 1u;
      run_frame_params(&Pp, &F, &Set);
      CHECK(REGVAL(Set, REG_CODING, INTERP_FILTER) == v, "interp %u", v);
      CHECK(REGVAL(Set, REG_CODING, HIGH_PRECISION_MV) == (v & 1u),
            "high precision %u", v);
      CHECK(REGVAL(Set, REG_CODING, COMP_PRED_MODE) == 2u, "comp pred sel");
   }
   Pp.coding.reference_mode = 0u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_CODING, COMP_PRED_MODE) == 0u, "comp pred single");
}

/* 超分辨率的步长、初值与反向步长：不缩放、两个分母端点、不启用的两条路径。 */
static void
test_frame_superres (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   static const uint32_t Denom[6] = { 10u, 11u, 12u, 13u, 14u, 15u };
   static const uint32_t Down[6] = { 282u, 256u, 235u, 217u, 201u, 188u };
   uint32_t i;

   memset(&F, 0, sizeof(F));
   make_frame_pp(&Pp);

   /* 不启用：两个步长与两个反向步长都写 RS_SCALE_SUBPEL_BITS（14），初值 0，
    * 分母写 0，与主线 rockchip_vpu981_av1_dec_set_superres_params、MPP
    * hal_av1d_vdpu.c 不缩放时的写法相同。寄存器 51 = 14 << 14 | 14，寄存器
    * 298 = 14 << 16 | 14。 */
   run_frame_params(&Pp, &F, &Set);
   CHECK(Set.Value[VDPU981_REG_SR_STEP >> 2] == 0x0003800Eu, "sr step 1:1 0x%08X",
         Set.Value[VDPU981_REG_SR_STEP >> 2]);
   CHECK(REGVAL(Set, REG_SR_STEP, SR_LUMA_STEP) == 14u &&
         REGVAL(Set, REG_SR_STEP, SR_CHROMA_STEP) == 14u, "sr step 1:1 fields");
   CHECK(Set.Value[VDPU981_REG_SR_INIT >> 2] == 0u, "sr init 1:1");
   CHECK(Set.Value[VDPU981_REG_SR_STEP_INV >> 2] == 0x000E000Eu,
         "sr inv 1:1 0x%08X", Set.Value[VDPU981_REG_SR_STEP_INV >> 2]);
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_LUMA_STEP_INV) == 14u &&
         REGVAL(Set, REG_SR_STEP_INV, SR_CHROMA_STEP_INV) == 14u,
         "sr inv 1:1 fields");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_SUPERRES_SCALED) == 0u, "not scaled");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SCALE_DENOM_MINUS9) == 0u, "denom 0");
   CHECK(REGVAL(Set, REG_SCALING, SUPERRES_WIDTH) == 352u, "superres width");
   CHECK(Set.Value[VDPU981_REG_SCALING >> 2] == 0x02C02800u, "scaling word");

   /* 352 宽、分母 9：编码宽度 313。亮度步长 14569、初值 15557，色度步长
    * 14615、初值 15653，反向步长 18425 与 18367；分母寄存器写 0。 */
   Pp.coding.superres = 1u;
   Pp.superres_denom = 9u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_SUPERRES_SCALED) == 1u, "352 scaled");
   /* 以 8 像素为单位的宽与补零用编码宽度 313：宽 40 个单位、补零 7；高不变。 */
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_WIDTH_CB) == 40u, "352 coded width cb");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_WIDTH_PAD) == 7u, "352 coded width pad");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_HEIGHT_CB) == 36u, "352 height cb");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_HEIGHT_PAD) == 0u, "352 height pad");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SCALE_DENOM_MINUS9) == 0u, "352 denom 0");
   CHECK(REGVAL(Set, REG_SR_STEP, SR_LUMA_STEP) == 14569u, "luma step 14569");
   CHECK(REGVAL(Set, REG_SR_STEP, SR_CHROMA_STEP) == 14615u, "chroma step");
   CHECK(REGVAL(Set, REG_SR_INIT, SR_LUMA_INIT) == 15557u, "luma init");
   CHECK(REGVAL(Set, REG_SR_INIT, SR_CHROMA_INIT) == 15653u, "chroma init");
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_LUMA_STEP_INV) == 18425u, "luma inv");
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_CHROMA_STEP_INV) == 18367u,
         "chroma inv");
   CHECK(Set.Value[VDPU981_REG_SR_STEP >> 2] == 0x0E3A7917u, "352 sr step word");
   CHECK(Set.Value[VDPU981_REG_SR_INIT >> 2] == 0x0F317D25u, "352 sr init word");
   CHECK(Set.Value[VDPU981_REG_SR_STEP_INV >> 2] == 0x47F947BFu,
         "352 sr inv word");

   /* 4096 宽（超分辨率的一档对照尺寸，不是库的上限）、分母 16：编码宽度
    * 2048，两个步长都是 8192、初值 12417，反向步长 32768；分母寄存器写 7。 */
   Pp.width = 4096u;
   Pp.height = 2304u;
   Pp.superres_denom = 16u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_REFS, SCALE_DENOM_MINUS9) == 7u, "4096 denom 7");
   /* 编码宽度 2048：宽 256 个单位，没有补零。 */
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_WIDTH_CB) == 256u, "4096 coded cb");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_WIDTH_PAD) == 0u, "4096 coded pad");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_HEIGHT_CB) == 288u, "4096 height cb");
   CHECK(REGVAL(Set, REG_SR_STEP, SR_LUMA_STEP) == 8192u, "4096 luma step");
   CHECK(REGVAL(Set, REG_SR_STEP, SR_CHROMA_STEP) == 8192u, "4096 chroma step");
   CHECK(REGVAL(Set, REG_SR_INIT, SR_LUMA_INIT) == 12417u, "4096 luma init");
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_LUMA_STEP_INV) == 32768u, "4096 inv");
   CHECK(Set.Value[VDPU981_REG_SR_STEP >> 2] == 0x08002000u, "4096 sr step");
   CHECK(Set.Value[VDPU981_REG_SR_INIT >> 2] == 0x0C207081u, "4096 sr init");
   CHECK(Set.Value[VDPU981_REG_SR_STEP_INV >> 2] == 0x80008000u, "4096 sr inv");

   /* 1920 宽、分母 16：步长与 4096 相同，宽度字段是 1920。 */
   Pp.width = 1920u;
   Pp.height = 1080u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_SCALING, SUPERRES_WIDTH) == 1920u, "1920 width");
   CHECK(Set.Value[VDPU981_REG_SCALING >> 2] == 0x0F002800u, "1920 scaling");
   CHECK(REGVAL(Set, REG_SR_STEP, SR_LUMA_STEP) == 8192u, "1920 luma step");

   /* 64 宽、分母 9：编码宽度 57，色度 29。 */
   Pp.width = VCODEC_AV1_MIN_DIM;
   Pp.height = VCODEC_AV1_MIN_DIM;
   Pp.superres_denom = 9u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_SR_STEP, SR_LUMA_STEP) == 14592u, "64 luma step");
   /* 编码宽度 57：宽 8 个单位、补零 7。 */
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_WIDTH_CB) == 8u, "64 coded cb");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_WIDTH_PAD) == 7u, "64 coded pad");
   CHECK(REGVAL(Set, REG_SR_STEP, SR_CHROMA_STEP) == 14848u, "64 chroma step");
   CHECK(REGVAL(Set, REG_SR_INIT, SR_LUMA_INIT) == 15617u, "64 luma init");
   CHECK(REGVAL(Set, REG_SR_INIT, SR_CHROMA_INIT) == 15745u, "64 chroma init");
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_LUMA_STEP_INV) == 18396u, "64 luma inv");
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_CHROMA_STEP_INV) == 18079u, "64 inv");
   CHECK(Set.Value[VDPU981_REG_SR_STEP >> 2] == 0x0E403A00u, "64 sr step");
   CHECK(Set.Value[VDPU981_REG_SR_INIT >> 2] == 0x0F407D81u, "64 sr init");
   CHECK(Set.Value[VDPU981_REG_SR_STEP_INV >> 2] == 0x47DC469Fu, "64 sr inv");

   /* 分母 10～15：编码宽度按公式缩小，分母寄存器写分母减 9。 */
   Pp.width = 352u;
   Pp.height = 288u;
   Pp.coding.superres = 1u;
   for (i = 0u; i < 6u; i++) {
      uint32_t WidthCb = (Down[i] + 7u) >> 3;
      uint32_t WidthPad = ((Down[i] + 7u) & ~7u) - Down[i];

      Pp.superres_denom = (UCHAR)Denom[i];
      run_frame_params(&Pp, &F, &Set);
      CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_SUPERRES_SCALED) == 1u,
            "denom %u scaled", Denom[i]);
      CHECK(REGVAL(Set, REG_FRAME_REFS, SCALE_DENOM_MINUS9) == Denom[i] - 9u,
            "denom %u reg", Denom[i]);
      CHECK(REGVAL(Set, REG_PIC_INFO, PIC_WIDTH_CB) == WidthCb,
            "denom %u width cb", Denom[i]);
      CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_WIDTH_PAD) == WidthPad,
            "denom %u width pad", Denom[i]);
   }

   /* 分母 12 的步长、初值与反向步长手算：编码宽度 235，色度 118。 */
   Pp.superres_denom = 12u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_SR_STEP, SR_LUMA_STEP) == 10938u,
         "denom 12 luma step");
   CHECK(REGVAL(Set, REG_SR_STEP, SR_CHROMA_STEP) == 10985u,
         "denom 12 chroma step");
   CHECK(REGVAL(Set, REG_SR_INIT, SR_LUMA_INIT) == 13822u,
         "denom 12 luma init");
   CHECK(REGVAL(Set, REG_SR_INIT, SR_CHROMA_INIT) == 13789u,
         "denom 12 chroma init");
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_LUMA_STEP_INV) == 24541u,
         "denom 12 luma inv");
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_CHROMA_STEP_INV) == 24437u,
         "denom 12 chroma inv");

   /* 分母 0、17、255 不在 9～16：按不缩放处理，分母寄存器写 0。 */
   for (i = 0u; i < 3u; i++) {
      static const uint32_t Bad[3] = { 0u, 17u, 255u };

      Pp.superres_denom = (UCHAR)Bad[i];
      run_frame_params(&Pp, &F, &Set);
      CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_SUPERRES_SCALED) == 0u,
            "denom %u not scaled", Bad[i]);
      CHECK(REGVAL(Set, REG_FRAME_REFS, SCALE_DENOM_MINUS9) == 0u,
            "denom %u reg 0", Bad[i]);
      CHECK(REGVAL(Set, REG_SR_STEP, SR_LUMA_STEP) == 14u,
            "denom %u step 1:1", Bad[i]);
      CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_LUMA_STEP_INV) == 14u,
            "denom %u inv 1:1", Bad[i]);
      CHECK(REGVAL(Set, REG_PIC_INFO, PIC_WIDTH_CB) == 44u,
            "denom %u full width", Bad[i]);
      CHECK(REGVAL(Set, REG_CB_LAYOUT, PIC_WIDTH_PAD) == 0u,
            "denom %u no pad", Bad[i]);
   }

   /* 启用但分母是 8（规范里不启用超分辨率的分母）、或分母是 9 但没启用：
    * 都不缩放，四个步长字段写 14，分母写 0。 */
   Pp.width = 352u;
   Pp.height = 288u;
   Pp.superres_denom = 8u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_SUPERRES_SCALED) == 0u, "denom 8");
   CHECK(REGVAL(Set, REG_SR_STEP, SR_LUMA_STEP) == 14u, "denom 8 step");
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_LUMA_STEP_INV) == 14u,
         "denom 8 inv");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SCALE_DENOM_MINUS9) == 0u, "denom 8 reg");

   Pp.coding.superres = 0u;
   Pp.superres_denom = 9u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_SUPERRES_SCALED) == 0u, "flag off");
   CHECK(REGVAL(Set, REG_SR_STEP_INV, SR_LUMA_STEP_INV) == 14u,
         "flag off inv");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SCALE_DENOM_MINUS9) == 0u, "flag off reg");
}

/* 原因码与空指针：给出对象与字段。 */
static void
test_frame_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_LAYOUT_ERROR E;

   make_frame_pp(&Pp);
   memset(&F, 0, sizeof(F));
   memset(&Set, 0, sizeof(Set));

   CHECK(strcmp(vcodec_av1_frame_reason_name(VCODEC_AV1_FRAME_OK), "OK") == 0,
         "frame OK name");
   CHECK(strcmp(vcodec_av1_frame_reason_name(VCODEC_AV1_FRAME_REJ_POINTER),
                "POINTER") == 0, "frame POINTER name");
   CHECK(vcodec_av1_frame_reason_name(VCODEC_AV1_FRAME_REJ_TOTAL)[0] == '?',
         "frame unknown name");

   CHECK(vcodec_av1_frame_params(NULL, &F, &Set, &E) ==
         VCODEC_AV1_FRAME_REJ_POINTER, "frame null pp");
   CHECK(E.Code == VCODEC_AV1_FRAME_REJ_POINTER &&
         strcmp(E.Field, "pp") == 0 && E.Value == 0u, "frame null pp reason");
   CHECK(vcodec_av1_frame_params(&Pp, NULL, &Set, &E) ==
         VCODEC_AV1_FRAME_REJ_POINTER, "frame null frame");
   CHECK(E.Code == VCODEC_AV1_FRAME_REJ_POINTER &&
         strcmp(E.Field, "frame") == 0, "frame null frame reason");
   CHECK(vcodec_av1_frame_params(&Pp, &F, NULL, &E) ==
         VCODEC_AV1_FRAME_REJ_POINTER, "frame null set");
   CHECK(E.Code == VCODEC_AV1_FRAME_REJ_POINTER &&
         strcmp(E.Field, "set") == 0, "frame null set reason");

   /* Err 可省；段只按位或，不清表里已有的值。 */
   Set.Value[VDPU981_REG_PIC_INFO >> 2] = 0x80000000u;
   CHECK(vcodec_av1_frame_params(&Pp, &F, &Set, NULL) ==
         VCODEC_AV1_FRAME_OK, "frame null err");
   CHECK((Set.Value[VDPU981_REG_PIC_INFO >> 2] & 0x80000000u) != 0u,
         "frame keeps other bits");
}

/* SDK 里“未定、未指定”一类取值：本段照写，字段宽度不足时截掉高位。 */
static void
test_frame_unspecified (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   uint32_t v;

   memset(&F, 0, sizeof(F));
   make_frame_pp(&Pp);

   /* seq_profile 1 与 2：本段不写寄存器 50，两种取值下它都是 0（profile 只由
    * 入口核对，见 test_build_reject 一类用例）。 */
   Pp.seq_profile = 1u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(Set.Value[VDPU981_REG_MAX_WIDTH >> 2] == 0u, "profile 1: reg50 0x%08X",
         Set.Value[VDPU981_REG_MAX_WIDTH >> 2]);
   Pp.seq_profile = 2u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(Set.Value[VDPU981_REG_MAX_WIDTH >> 2] == 0u, "profile 2: reg50 0x%08X",
         Set.Value[VDPU981_REG_MAX_WIDTH >> 2]);

   /* bitdepth 12：两个位深字段各 2 位，12 − 8 = 4 截为 0。 */
   Pp.bitdepth = 12u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_DEPTH_Q, DEPTH_LUMA_MINUS8) == 0u,
         "bitdepth 12 luma");
   CHECK(REGVAL(Set, REG_DEPTH_Q, DEPTH_CHROMA_MINUS8) == 0u,
         "bitdepth 12 chroma");

   /* coding.skip_mode = 1 写进寄存器 3 的一位。 */
   Pp.coding.skip_mode = 1u;
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_MODE, MODE_SKIP_MODE) == 1u, "skip mode 1");

   /* interp_filter 5～7：三位字段原样写。 */
   for (v = 5u; v <= 7u; v++) {
      Pp.interp_filter = (UCHAR)v;
      run_frame_params(&Pp, &F, &Set);
      CHECK(REGVAL(Set, REG_CODING, INTERP_FILTER) == v,
            "interp filter %u", v);
   }
}

/* tile 信息块里的一项：小端读 32 位。 */
static uint32_t
tile_u32 (const uint8_t *P)
{
   return (uint32_t)P[0] | ((uint32_t)P[1] << 8) |
          ((uint32_t)P[2] << 16) | ((uint32_t)P[3] << 24);
}

/* 一组 tile 的入参：列、行与各列、各行占的超块数。 */
static void
make_tile_pp (DXVA_PicParams_AV1 *Pp, uint32_t Cols, uint32_t Rows)
{
   uint32_t i;

   memset(Pp, 0, sizeof(*Pp));
   Pp->width = 352u;
   Pp->height = 288u;
   Pp->bitdepth = VCODEC_AV1_BIT_DEPTH_8;
   Pp->tiles.cols = (UCHAR)Cols;
   Pp->tiles.rows = (UCHAR)Rows;
   for (i = 0u; i < Cols; i++)
      Pp->tiles.widths[i] = 1u;
   for (i = 0u; i < Rows; i++)
      Pp->tiles.heights[i] = 1u;
}

/* tile 段用例的码流缓冲：用例只在 tile 数据前写大小字段，其余字节为 0。 */
static uint8_t tile_stream[2400];

/* 在 Stream 的 Offset 之前写 Width 字节的小端 Value，即 tile 数据前的
 * tile_size_minus_1。 */
static void
put_size_field (uint8_t *Stream, uint32_t Offset, uint32_t Width, uint32_t Value)
{
   uint32_t i;

   for (i = 0u; i < Width; i++)
      Stream[Offset - Width + i] = (uint8_t)(Value >> (8u * i));
}

/* 按一个 tile 组排 Count 个 tile（规范 5.11.1）：除最后一个 tile 外，每个 tile 的
 * 数据前有 Gap 字节的大小字段、写 Size − 1；最后一个 tile 紧接前一个，前面没有
 * 大小字段。首 tile 的数据从偏移 Gap 开始（只有一个 tile 时从 0 开始）；
 * tile_stream 先清 0。 */
static void
make_tiles (DXVA_Tile_AV1 *Tiles, uint32_t Count, uint32_t Size, uint32_t Gap)
{
   uint32_t i, Pos = 0u;

   memset(Tiles, 0, sizeof(*Tiles) * Count);
   memset(tile_stream, 0, sizeof(tile_stream));
   for (i = 0u; i < Count; i++) {
      if (i + 1u < Count) {
         Pos += Gap;
         put_size_field(tile_stream, Pos, Gap, Size - 1u);
      }
      Tiles[i].DataOffset = Pos;
      Tiles[i].DataSize = Size;
      Pos += Size;
   }
}

/* tile 段：1×1、2×1、非均匀、64 列、64 行与 128 个。 */
static void
test_tile_info (void)
{
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[VCODEC_AV1_MAX_TILES];
   uint8_t Info[VCODEC_AV1_TILE_INFO_SIZE];
   uint8_t InfoCopy[VCODEC_AV1_TILE_INFO_SIZE];
   VCODEC_AV1_TILE T;
   VCODEC_AV1_REG_SET Set;
   VCODEC_LAYOUT_ERROR E;
   uint32_t i;

   /* 1×1：唯一的 tile 前没有大小字段，tile_size_bytes 写 4；首 tile 偏移 21 的
    * 起点是 16、start_bit 是 40。 */
   memset(tile_stream, 0, sizeof(tile_stream));
   make_tile_pp(&Pp, 1u, 1u);
   Pp.tiles.widths[0] = 6u;
   Pp.tiles.heights[0] = 5u;
   memset(Tiles, 0, sizeof(Tiles));
   Tiles[0].DataOffset = 21u;
   Tiles[0].DataSize = 100u;
   memset(&Set, 0, sizeof(Set));
   memset(Info, 0xAA, sizeof(Info));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_OK, "tile 1x1");
   CHECK(T.Cols == 1u && T.Rows == 1u && T.Count == 1u, "tile 1x1 count");
   CHECK(T.Enable == 0u && T.Transpose == 1u, "tile 1x1 enable");
   CHECK(T.ContextUpdateId == 0u, "tile 1x1 context");
   CHECK(T.TileSizeBytes == 4u && T.TileSizeMag == 3u, "tile 1x1 size field");
   CHECK(T.StreamOffset == 16u && T.StartBit == 40u, "tile 1x1 stream");
   CHECK(T.StreamLength == 100u, "tile 1x1 stream length");
   CHECK(Info[0] == 6u && Info[4] == 5u, "tile 1x1 descriptor");
   CHECK(tile_u32(Info + 8) == 0u && tile_u32(Info + 12) == 100u,
         "tile 1x1 offsets");
   CHECK(Info[16] == 0u, "tile 1x1 clears rest");
   CHECK(REGVAL(Set, REG_TILE, TILE_TRANSPOSE) == 1u, "tile transpose");
   CHECK(REGVAL(Set, REG_TILE, TILE_ENABLE) == 0u, "tile enable 0");
   CHECK(REGVAL(Set, REG_TILE, TILE_ROWS) == 1u, "tile rows");
   CHECK(REGVAL(Set, REG_TILE, TILE_COLS) == 1u, "tile cols");
   CHECK(REGVAL(Set, REG_CODING, TILE_SIZE_MAG) == 3u, "tile size mag 3");
   CHECK(REGVAL(Set, REG_CODING, CONTEXT_UPDATE) == 1u, "tile context update");
   CHECK(REGVAL(Set, REG_FRAME_REFS, CONTEXT_TILE) == 0u, "tile context id");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, STREAM_START_BIT) == 40u,
         "tile start bit");

   /* Reserved16Bits 与 Reserved8Bits 不参与计算：取 0 与非 0 时输出相同。 */
   CHECK(Tiles[0].Reserved16Bits == 0u && Tiles[0].Reserved8Bits == 0u,
         "tile reserved zero");
   memcpy(InfoCopy, Info, sizeof(InfoCopy));
   Tiles[0].Reserved16Bits = 0xFFFFu;
   Tiles[0].Reserved8Bits = 0x5Au;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_OK, "tile reserved nonzero");
   CHECK(memcmp(Info, InfoCopy, sizeof(InfoCopy)) == 0, "tile reserved info");
   CHECK(T.StreamLength == 100u && T.StreamOffset == 16u && T.StartBit == 40u,
         "tile reserved out");

   /* 2×1、一个 tile 组：首 tile 前有 3 字节的大小字段（50 − 1），第二个 tile 是组内
    * 最后一个，紧接首 tile、前面没有大小字段；tile_size_bytes 为 3，码流起点 0、
    * start_bit 24。context_update_id 1 转置后仍是 1，x 不为 0 时
    * expect_context_update 为 0。 */
   make_tile_pp(&Pp, 2u, 1u);
   Pp.tiles.widths[0] = 3u;
   Pp.tiles.widths[1] = 3u;
   Pp.tiles.heights[0] = 5u;
   Pp.tiles.context_update_id = 1u;
   memset(Tiles, 0, sizeof(Tiles));
   memset(tile_stream, 0, sizeof(tile_stream));
   Tiles[0].DataOffset = 3u;
   Tiles[0].DataSize = 50u;
   Tiles[1].DataOffset = 53u;
   Tiles[1].DataSize = 60u;
   put_size_field(tile_stream, 3u, 3u, 49u);
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_OK, "tile 2x1");
   CHECK(T.Count == 2u && T.Enable == 1u, "tile 2x1 count");
   CHECK(T.TileSizeBytes == 3u && T.TileSizeMag == 2u, "tile 2x1 size field");
   CHECK(T.ContextUpdateId == 1u, "tile 2x1 context");
   CHECK(T.StreamOffset == 0u && T.StartBit == 24u, "tile 2x1 stream");
   CHECK(Info[0] == 3u && Info[4] == 5u, "tile 2x1 desc 0");
   CHECK(tile_u32(Info + 8) == 0u && tile_u32(Info + 12) == 50u,
         "tile 2x1 desc 0 offsets");
   CHECK(Info[16] == 3u && Info[20] == 5u, "tile 2x1 desc 1");
   CHECK(tile_u32(Info + 24) == 50u && tile_u32(Info + 28) == 110u,
         "tile 2x1 desc 1 offsets");
   CHECK(REGVAL(Set, REG_TILE, TILE_COLS) == 2u, "tile 2x1 cols");
   CHECK(REGVAL(Set, REG_CODING, CONTEXT_UPDATE) == 0u, "tile 2x1 expect");
   CHECK(REGVAL(Set, REG_CODING, TILE_SIZE_MAG) == 2u, "tile 2x1 mag");

   /* 2×2 非均匀：列宽 2、4，行高 3、2；描述项按列优先，第 1 项是左下的
    * tile（光栅次序 2）。 */
   make_tile_pp(&Pp, 2u, 2u);
   Pp.tiles.widths[0] = 2u;
   Pp.tiles.widths[1] = 4u;
   Pp.tiles.heights[0] = 3u;
   Pp.tiles.heights[1] = 2u;
   Pp.tiles.context_update_id = 2u;
   memset(Tiles, 0, sizeof(Tiles));
   memset(tile_stream, 0, sizeof(tile_stream));
   Tiles[0].DataOffset = 0u;  Tiles[0].DataSize = 10u;
   Tiles[1].DataOffset = 13u; Tiles[1].DataSize = 20u;
   Tiles[2].DataOffset = 36u; Tiles[2].DataSize = 30u;
   Tiles[3].DataOffset = 69u; Tiles[3].DataSize = 40u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 4u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_OK, "tile 2x2");
   CHECK(T.ContextUpdateId == 1u, "tile 2x2 context");
   CHECK(REGVAL(Set, REG_CODING, CONTEXT_UPDATE) == 1u, "tile 2x2 expect");
   CHECK(Info[0] == 2u && Info[4] == 3u, "tile 2x2 desc 0");
   CHECK(tile_u32(Info + 8) == 0u && tile_u32(Info + 12) == 10u,
         "tile 2x2 desc 0 offsets");
   CHECK(Info[16] == 2u && Info[20] == 2u, "tile 2x2 desc 1");
   CHECK(tile_u32(Info + 24) == 36u && tile_u32(Info + 28) == 66u,
         "tile 2x2 desc 1 offsets");
   CHECK(Info[32] == 4u && Info[36] == 3u, "tile 2x2 desc 2");
   CHECK(tile_u32(Info + 40) == 13u && tile_u32(Info + 44) == 33u,
         "tile 2x2 desc 2 offsets");
   CHECK(Info[48] == 4u && Info[52] == 2u, "tile 2x2 desc 3");
   CHECK(tile_u32(Info + 56) == 69u && tile_u32(Info + 60) == 109u,
         "tile 2x2 desc 3 offsets");

   /* 64 列 × 1 行、一个 tile 组、大小字段 2 字节：64 项，最后一项在 63 × 16，
    * 它前面没有大小字段，起点是 63 × 12 − 2；行数、列数字段直接写 64。 */
   make_tile_pp(&Pp, 64u, 1u);
   for (i = 0u; i < 64u; i++)
      Pp.tiles.widths[i] = 1u;
   Pp.tiles.heights[0] = 5u;
   Pp.tiles.context_update_id = 63u;
   make_tiles(Tiles, 64u, 10u, 2u);
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 64u, tile_stream, 800u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_OK, "tile 64 cols");
   CHECK(T.Count == 64u && T.Enable == 1u, "tile 64 cols count");
   CHECK(T.ContextUpdateId == 63u, "tile 64 cols context");
   CHECK(T.TileSizeBytes == 2u && T.TileSizeMag == 1u, "tile 64 cols size");
   CHECK(Info[63u * 16u] == 1u && Info[63u * 16u + 4u] == 5u,
         "tile 64 cols last desc");
   CHECK(tile_u32(Info + 63u * 16u + 8u) == 754u &&
         tile_u32(Info + 63u * 16u + 12u) == 764u,
         "tile 64 cols last offsets");
   CHECK(REGVAL(Set, REG_TILE, TILE_COLS) == 64u, "tile 64 cols reg");
   CHECK(REGVAL(Set, REG_TILE, TILE_ROWS) == 1u, "tile 64 rows reg");

   /* 1 列 × 64 行、大小字段 3 字节：行数的上限；64 项，最后一项在 63 × 16，
    * 起点是 63 × 13 − 3。 */
   make_tile_pp(&Pp, 1u, 64u);
   Pp.tiles.widths[0] = 4u;
   Pp.tiles.heights[63] = 2u;
   Pp.tiles.context_update_id = 63u;
   make_tiles(Tiles, 64u, 10u, 3u);
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 64u, tile_stream, 900u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_OK, "tile 64 rows");
   CHECK(T.Count == 64u && T.Enable == 1u, "tile 64 rows count");
   CHECK(T.ContextUpdateId == 63u, "tile 64 rows context");
   CHECK(T.TileSizeBytes == 3u && T.TileSizeMag == 2u, "tile 64 rows size");
   CHECK(Info[63u * 16u] == 4u && Info[63u * 16u + 4u] == 2u,
         "tile 64 rows last desc");
   CHECK(tile_u32(Info + 63u * 16u + 8u) == 816u &&
         tile_u32(Info + 63u * 16u + 12u) == 826u,
         "tile 64 rows last offsets");
   CHECK(REGVAL(Set, REG_TILE, TILE_ROWS) == 64u, "tile 64 rows reg");
   CHECK(REGVAL(Set, REG_TILE, TILE_COLS) == 1u, "tile 64 rows cols reg");

   /* 64 列 × 2 行 = 128 个、大小字段 1 字节：信息块写满 2048 字节；最后一项是
    * 右下角的 tile（光栅次序 127，转置后的下标 63 × 2 + 1 = 127），起点是
    * 127 × 9 − 1。 */
   make_tile_pp(&Pp, 64u, 2u);
   for (i = 0u; i < 64u; i++)
      Pp.tiles.widths[i] = 1u;
   Pp.tiles.heights[0] = 3u;
   Pp.tiles.heights[1] = 2u;
   Pp.tiles.context_update_id = 127u;
   make_tiles(Tiles, 128u, 8u, 1u);
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 128u, tile_stream, 1200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_OK, "tile 128");
   CHECK(T.Count == 128u && T.Enable == 1u, "tile 128 count");
   CHECK(T.ContextUpdateId == 127u, "tile 128 context");
   CHECK(T.TileSizeBytes == 1u && T.TileSizeMag == 0u, "tile 128 size");
   CHECK(Info[127u * 16u] == 1u && Info[127u * 16u + 4u] == 2u,
         "tile 128 last desc");
   CHECK(tile_u32(Info + 127u * 16u + 8u) == 1142u &&
         tile_u32(Info + 127u * 16u + 12u) == 1150u,
         "tile 128 last offsets");
   CHECK(REGVAL(Set, REG_TILE, TILE_COLS) == 64u, "tile 128 cols");
   CHECK(REGVAL(Set, REG_TILE, TILE_ROWS) == 2u, "tile 128 rows");
   CHECK(REGVAL(Set, REG_CODING, TILE_SIZE_MAG) == 0u, "tile 128 mag");
}

/*
 * 一帧多个 tile 组（规范 5.11.1，tile_start_and_end_present_flag 为 1）：每组除最后
 * 一个 tile 外，tile 数据前有 tile_size_bytes 字节的大小字段；组与组之间另有 OBU 头、
 * obu_size 与 tile 组头。推导读每个 tile 前的 1～4 字节，与 DataSize − 1 相符的宽度
 * 记一票，取票数最多的，平票取较大者，没有票时写 4。各用例每个 tile 20 字节，大小
 * 字段写 19，组头按 0 填。
 */
static void
set_tile (DXVA_Tile_AV1 *Tiles, uint32_t i, uint32_t Offset, uint32_t Size)
{
   Tiles[i].DataOffset = Offset;
   Tiles[i].DataSize = Size;
}

static void
test_tile_groups (void)
{
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[VCODEC_AV1_MAX_TILES];
   uint8_t Info[VCODEC_AV1_TILE_INFO_SIZE];
   VCODEC_AV1_TILE T;
   VCODEC_AV1_REG_SET Set;
   VCODEC_LAYOUT_ERROR E;

   /* 4 × 1、两个组各两个 tile、tile_size_bytes 4：大小字段在 0～3 与 49～52；
    * 第二组前有 OBU 头 1、obu_size 1、组头 3 共 5 字节（44～48）。写 4。 */
   make_tile_pp(&Pp, 4u, 1u);
   memset(Tiles, 0, sizeof(Tiles));
   memset(tile_stream, 0, sizeof(tile_stream));
   memset(&Set, 0, sizeof(Set));
   set_tile(Tiles, 0u, 4u, 20u);
   set_tile(Tiles, 1u, 24u, 20u);
   set_tile(Tiles, 2u, 53u, 20u);
   set_tile(Tiles, 3u, 73u, 20u);
   put_size_field(tile_stream, 4u, 4u, 19u);
   put_size_field(tile_stream, 53u, 4u, 19u);
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 4u, tile_stream, 200u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK,
         "tile groups 2x2: %s %s %u", vcodec_av1_tile_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(T.TileSizeBytes == 4u && T.TileSizeMag == 3u &&
         REGVAL(Set, REG_CODING, TILE_SIZE_MAG) == 3u, "tile groups 2x2 -> %u",
         T.TileSizeBytes);
   /* tile 信息块正常按每个 tile 的起点与终点写，相对首 tile（偏移 4）。 */
   CHECK(tile_u32(Info + 2u * 16u + 8u) == 49u &&
         tile_u32(Info + 2u * 16u + 12u) == 69u, "tile groups 2x2 info");

   /* 同样两组各两个 tile、tile_size_bytes 2，组头 3 字节（42～44）：相邻 tile 的
    * 间隙是 0、5、0，没有一个等于 2；大小字段在 0～1 与 45～46，写 2。 */
   memset(tile_stream, 0, sizeof(tile_stream));
   set_tile(Tiles, 0u, 2u, 20u);
   set_tile(Tiles, 1u, 22u, 20u);
   set_tile(Tiles, 2u, 47u, 20u);
   set_tile(Tiles, 3u, 67u, 20u);
   put_size_field(tile_stream, 2u, 2u, 19u);
   put_size_field(tile_stream, 47u, 2u, 19u);
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 4u, tile_stream, 200u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 2u && T.TileSizeMag == 1u,
         "tile groups 2x2 size 2 -> %u", T.TileSizeBytes);

   /* 一个组四个 tile、tile_size_bytes 1：前三个 tile 前各 1 字节，写 1。 */
   memset(tile_stream, 0, sizeof(tile_stream));
   set_tile(Tiles, 0u, 1u, 20u);
   set_tile(Tiles, 1u, 22u, 20u);
   set_tile(Tiles, 2u, 43u, 20u);
   set_tile(Tiles, 3u, 63u, 20u);
   put_size_field(tile_stream, 1u, 1u, 19u);
   put_size_field(tile_stream, 22u, 1u, 19u);
   put_size_field(tile_stream, 43u, 1u, 19u);
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 4u, tile_stream, 200u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 1u && T.TileSizeMag == 0u,
         "tile one group size 1 -> %u", T.TileSizeBytes);

   /* 每组只有一个 tile：码流里没有大小字段（组头 7 字节，按 0 填），写 4。 */
   memset(tile_stream, 0, sizeof(tile_stream));
   set_tile(Tiles, 0u, 7u, 20u);
   set_tile(Tiles, 1u, 34u, 20u);
   set_tile(Tiles, 2u, 61u, 20u);
   set_tile(Tiles, 3u, 88u, 20u);
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 4u, tile_stream, 200u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 4u, "tile groups 1 each -> %u", T.TileSizeBytes);

   /* 偶然相符按票数压下：一个组三个 tile、tile_size_bytes 2；最后一个 tile 前是
    * 上一个 tile 的末字节，恰为 19，按 1 字节读也相符。票数 2 比 1，写 2。 */
   make_tile_pp(&Pp, 3u, 1u);
   memset(Tiles, 0, sizeof(Tiles));
   memset(tile_stream, 0, sizeof(tile_stream));
   set_tile(Tiles, 0u, 2u, 20u);
   set_tile(Tiles, 1u, 24u, 20u);
   set_tile(Tiles, 2u, 44u, 20u);
   put_size_field(tile_stream, 2u, 2u, 19u);
   put_size_field(tile_stream, 24u, 2u, 19u);
   tile_stream[43] = 19u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 3u, tile_stream, 200u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 2u, "tile majority 2 over 1 -> %u", T.TileSizeBytes);

   /* 平票取较大者：一个组两个 tile、tile_size_bytes 2，第二个 tile 前的字节恰为
    * 19。1 字节与 2 字节各一票，写 2。 */
   make_tile_pp(&Pp, 2u, 1u);
   memset(Tiles, 0, sizeof(Tiles));
   memset(tile_stream, 0, sizeof(tile_stream));
   set_tile(Tiles, 0u, 2u, 20u);
   set_tile(Tiles, 1u, 22u, 20u);
   put_size_field(tile_stream, 2u, 2u, 19u);
   tile_stream[21] = 19u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 200u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 2u, "tile tie 1 and 2 -> %u", T.TileSizeBytes);
}

/* 显式 tile_size_bytes 透传（test1019 形状）：2×2、4 个独立单 tile 组、码流里
 * 没有大小字段前缀；显式 2 时 TileSizeBytes=2、TileSizeMag=1，显式 0 时仍按旧
 * 规则投票回退 4，大于 4 以 SIZE_FIELD 拒绝。 */
static void
test_tile_explicit_size (void)
{
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[4];
   uint8_t Info[VCODEC_AV1_TILE_INFO_SIZE];
   VCODEC_AV1_TILE T;
   VCODEC_AV1_REG_SET Set;
   VCODEC_LAYOUT_ERROR E;
   uint32_t i;

   make_tile_pp(&Pp, 2u, 2u);
   Pp.width = 110u;
   Pp.height = 1082u;
   Pp.bitdepth = VCODEC_AV1_BIT_DEPTH_10;
   Pp.tiles.widths[0] = 1u;
   Pp.tiles.widths[1] = 1u;
   Pp.tiles.heights[0] = 9u;
   Pp.tiles.heights[1] = 8u;
   Pp.tiles.context_update_id = 0u;
   memset(Tiles, 0, sizeof(Tiles));
   memset(tile_stream, 0, sizeof(tile_stream));
   for (i = 0u; i < 4u; i++) {
      Tiles[i].DataOffset = 7u + i * 27u;
      Tiles[i].DataSize = 20u;
      Tiles[i].anchor_frame = VCODEC_AV1_ANCHOR_NONE;
   }

   memset(&Set, 0, sizeof(Set));
   memset(&T, 0xFF, sizeof(T));
   CHECK(vcodec_av1_tile_params_ex(&Pp, Tiles, 4u, tile_stream, 120u, 2u, Info,
                                   &Set, &T, &E) == VCODEC_AV1_TILE_OK,
         "tile explicit 2: %s %s %u", vcodec_av1_tile_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(T.TileSizeBytes == 2u && T.TileSizeMag == 1u,
         "tile explicit 2 -> %u/%u", T.TileSizeBytes, T.TileSizeMag);
   CHECK(REGVAL(Set, REG_CODING, TILE_SIZE_MAG) == 1u,
         "tile explicit 2 reg mag %u", REGVAL(Set, REG_CODING, TILE_SIZE_MAG));

   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params_ex(&Pp, Tiles, 4u, tile_stream, 120u, 0u, Info,
                                   &Set, &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 4u && T.TileSizeMag == 3u &&
         REGVAL(Set, REG_CODING, TILE_SIZE_MAG) == 3u,
         "tile explicit 0 fallback -> %u/%u mag %u", T.TileSizeBytes,
         T.TileSizeMag, REGVAL(Set, REG_CODING, TILE_SIZE_MAG));

   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 4u, tile_stream, 120u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 4u && T.TileSizeMag == 3u,
         "tile wrapper fallback -> %u/%u", T.TileSizeBytes, T.TileSizeMag);

   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params_ex(&Pp, Tiles, 4u, tile_stream, 120u, 4u, Info,
                                   &Set, &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 4u && T.TileSizeMag == 3u,
         "tile explicit 4 -> %u/%u", T.TileSizeBytes, T.TileSizeMag);

   memset(&T, 0xFF, sizeof(T));
   CHECK(vcodec_av1_tile_params_ex(&Pp, Tiles, 4u, tile_stream, 120u, 5u, Info,
                                   &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_SIZE_FIELD, "tile explicit 5 reject");
   CHECK(E.Code == VCODEC_AV1_TILE_REJ_SIZE_FIELD && E.Field != NULL &&
         strcmp(E.Field, "tile_size_bytes") == 0 && E.Value == 5u &&
         T.TileSizeBytes == 0u, "tile explicit 5 reason %s %u %u",
         E.Field != NULL ? E.Field : "(null)", E.Value, T.TileSizeBytes);
}

/* tile 段的原因码：乱序、重叠、越界、上下文号、数量、anchor 与空指针；大小字段
 * 不作为拒绝原因，tile_size_bytes 的推导见 test_tile_groups 与本函数的实测用例。 */
static void
test_tile_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[VCODEC_AV1_MAX_TILES];
   uint8_t Info[VCODEC_AV1_TILE_INFO_SIZE];
   VCODEC_AV1_TILE T;
   VCODEC_AV1_REG_SET Set;
   VCODEC_LAYOUT_ERROR E;

   CHECK(strcmp(vcodec_av1_tile_reason_name(VCODEC_AV1_TILE_OK), "OK") == 0,
         "tile OK name");
   CHECK(strcmp(vcodec_av1_tile_reason_name(VCODEC_AV1_TILE_REJ_OVERLAP),
                "OVERLAP") == 0, "tile OVERLAP name");
   CHECK(vcodec_av1_tile_reason_name(VCODEC_AV1_TILE_REJ_TOTAL)[0] == '?',
         "tile unknown name");

   make_tile_pp(&Pp, 2u, 1u);
   Pp.tiles.widths[0] = 3u;
   Pp.tiles.widths[1] = 3u;
   memset(Tiles, 0, sizeof(Tiles));
   memset(&Set, 0, sizeof(Set));

   /* 乱序：后一个 tile 的起点小于前一个的。 */
   Tiles[0].DataOffset = 50u; Tiles[0].DataSize = 10u;
   Tiles[1].DataOffset = 40u; Tiles[1].DataSize = 10u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_ORDER, "tile order");
   CHECK(E.Code == VCODEC_AV1_TILE_REJ_ORDER &&
         strcmp(E.Field, "tile.data_offset") == 0 && E.Value == 40u,
         "tile order reason");

   /* 重叠：后一个 tile 的起点在前一个的终点之前。 */
   Tiles[1].DataOffset = 55u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_OVERLAP, "tile overlap");
   CHECK(E.Value == 55u, "tile overlap value");

   /* 越界：起点超过码流长度时报 tile.data_offset；终点超过码流长度或长度为 0
    * 时报 tile.data_size。 */
   Tiles[1].DataOffset = 201u;
   Tiles[1].DataSize = 10u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_RANGE, "tile range offset");
   CHECK(strcmp(E.Field, "tile.data_offset") == 0 && E.Value == 201u,
         "tile range offset reason");
   Tiles[1].DataOffset = 150u;
   Tiles[1].DataSize = 60u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_RANGE, "tile range");
   CHECK(strcmp(E.Field, "tile.data_size") == 0 && E.Value == 60u,
         "tile range reason");
   Tiles[1].DataOffset = 60u;
   Tiles[1].DataSize = 0u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_RANGE, "tile empty");
   CHECK(strcmp(E.Field, "tile.data_size") == 0 && E.Value == 0u,
         "tile empty reason");

   /* 大小字段与 DataSize 不符：不拒绝、不计票，写 4。首 tile 前 3 字节是 48，
    * 而 DataSize − 1 是 49；第二个 tile 前是首 tile 的数据（0）。 */
   memset(tile_stream, 0, sizeof(tile_stream));
   Tiles[0].DataOffset = 3u;  Tiles[0].DataSize = 50u;
   Tiles[1].DataOffset = 53u; Tiles[1].DataSize = 10u;
   put_size_field(tile_stream, 3u, 3u, 48u);
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 200u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 4u, "tile size field mismatch -> %u",
         T.TileSizeBytes);

   /* k 字节放不下 DataSize − 1 时不按 k 读：DataSize 300（299 = 0x12B），首 tile
    * 前 1 字节是 0x2B，与低字节相同，但 299 放不进 1 字节，不计票，写 4；前面
    * 再补 0x01 成为 2 字节的大小字段后写 2。 */
   memset(tile_stream, 0, sizeof(tile_stream));
   Tiles[0].DataOffset = 2u;   Tiles[0].DataSize = 300u;
   Tiles[1].DataOffset = 302u; Tiles[1].DataSize = 10u;
   tile_stream[1] = 0x2Bu;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 400u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 4u, "tile size field too wide -> %u",
         T.TileSizeBytes);
   put_size_field(tile_stream, 2u, 2u, 299u);
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 400u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK &&
         T.TileSizeBytes == 2u, "tile size field 2 bytes -> %u",
         T.TileSizeBytes);

   /* 开发板实测：Argon test1115（142×67、10 位、tile 列数 2、码流 870 字节、
    * 2 个 tile），修正前写 tile_size_bytes=4、整帧摘要不符。码流缓冲是 tile 组
    * 载荷：字节 0～5 为 00 C5 02 F9 B4 6B，即组头 1 字节、首 tile 的 2 字节大小
    * 字段 0x02C5，首 tile 从 3 起、长 710（0x2C6），第二个 tile 紧接在 713、长
    * 157（偏移与长度取自同一码流在电脑上的探针转储）。帧头 tile_size_bytes 为
    * 2，MPP 写寄存器 11 为 0x60000800（TILE_SIZE_MAG = 1）。 */
   make_tile_pp(&Pp, 2u, 1u);
   Pp.width = 142u;
   Pp.height = 67u;
   Pp.bitdepth = VCODEC_AV1_BIT_DEPTH_10;
   memset(Tiles, 0, sizeof(Tiles));
   memset(tile_stream, 0, sizeof(tile_stream));
   tile_stream[0] = 0x00u;
   tile_stream[1] = 0xC5u;
   tile_stream[2] = 0x02u;
   tile_stream[3] = 0xF9u;
   tile_stream[4] = 0xB4u;
   tile_stream[5] = 0x6Bu;
   Tiles[0].DataOffset = 3u;   Tiles[0].DataSize = 710u;
   Tiles[1].DataOffset = 713u; Tiles[1].DataSize = 157u;
   Tiles[0].anchor_frame = VCODEC_AV1_ANCHOR_NONE;
   Tiles[1].anchor_frame = VCODEC_AV1_ANCHOR_NONE;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 870u, Info, &Set,
                                &T, &E) == VCODEC_AV1_TILE_OK,
         "tile test1115 board");
   CHECK(T.TileSizeBytes == 2u && T.TileSizeMag == 1u &&
         REGVAL(Set, REG_CODING, TILE_SIZE_MAG) == 1u,
         "tile test1115 board size -> %u", T.TileSizeBytes);
   CHECK(T.StreamOffset == 0u && T.StartBit == 24u && T.StreamLength == 867u,
         "tile test1115 board stream");
   CHECK(tile_u32(Info + 8) == 0u && tile_u32(Info + 12) == 710u &&
         tile_u32(Info + 24) == 710u && tile_u32(Info + 28) == 867u,
         "tile test1115 board info");

   /* context_update_id 不小于 tile 数。 */
   make_tile_pp(&Pp, 2u, 1u);
   memset(Tiles, 0, sizeof(Tiles));
   Tiles[0].DataOffset = 0u;  Tiles[0].DataSize = 10u;
   Tiles[1].DataOffset = 13u; Tiles[1].DataSize = 10u;
   Pp.tiles.context_update_id = 2u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 2u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_CONTEXT_ID, "tile context id");
   CHECK(strcmp(E.Field, "tiles.context_update_id") == 0 && E.Value == 2u,
         "tile context id reason");

   /* 数量：列 0、列 65、行 0、行 65、列 × 行超过 128、TileCount 与列 × 行不同。 */
   make_tile_pp(&Pp, 1u, 1u);
   Pp.tiles.cols = 0u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_COUNT, "tile cols 0");
   CHECK(strcmp(E.Field, "tiles.cols") == 0, "tile cols 0 field");
   make_tile_pp(&Pp, 1u, 1u);
   Pp.tiles.cols = 65u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_COUNT, "tile cols 65");
   CHECK(strcmp(E.Field, "tiles.cols") == 0 && E.Value == 65u,
         "tile cols 65 field");
   make_tile_pp(&Pp, 1u, 1u);
   Pp.tiles.rows = 0u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_COUNT, "tile rows 0");
   CHECK(strcmp(E.Field, "tiles.rows") == 0, "tile rows 0 field");
   make_tile_pp(&Pp, 1u, 1u);
   Pp.tiles.rows = 65u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_COUNT, "tile rows 65");
   CHECK(strcmp(E.Field, "tiles.rows") == 0, "tile rows 65 field");
   make_tile_pp(&Pp, 64u, 64u);
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 128u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_COUNT, "tile count over 128");
   make_tile_pp(&Pp, 2u, 1u);
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_COUNT, "tile count mismatch");

   /* anchor_frame：255 是 DXVA 给"不属于 tile list OBU"的 tile 的取值，0 是调用方
    * 没填这一项，两者都正常建表；其余取值是 tile list OBU 的 anchor_frame_idx，即
    * 大尺度 tile，本层不支持。开发板实测：Edge 播放的 AV1 帧写 255
    * （field=tile.anchor_frame value=255），1280x720、8 位、tile 列数上限 20、本帧
    * 1 个 tile、码流 2241 字节。 */
   make_tile_pp(&Pp, 1u, 1u);
   memset(Tiles, 0, sizeof(Tiles));
   Tiles[0].DataOffset = 0u;
   Tiles[0].DataSize = 10u;
   Tiles[0].anchor_frame = 1u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_ANCHOR, "tile anchor");
   CHECK(strcmp(E.Field, "tile.anchor_frame") == 0 && E.Value == 1u,
         "tile anchor reason");
   Tiles[0].anchor_frame = 254u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_ANCHOR, "tile anchor 254");
   CHECK(E.Value == 254u, "tile anchor 254 reason");
   Tiles[0].anchor_frame = 0u;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_OK, "tile anchor 0");
   make_tile_pp(&Pp, 1u, 1u);
   Pp.width = 1280u;
   Pp.height = 720u;
   memset(Tiles, 0, sizeof(Tiles));
   Tiles[0].DataOffset = 0u;
   Tiles[0].DataSize = 2241u;
   Tiles[0].anchor_frame = VCODEC_AV1_ANCHOR_NONE;
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 2241u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_OK, "tile anchor 255 board");
   CHECK(T.Cols == 1u && T.Rows == 1u && T.Count == 1u &&
         T.StreamOffset == 0u && T.StartBit == 0u && T.StreamLength == 2241u,
         "tile anchor 255 board fields");
   /* 恢复下一组用例的输入：352×288、一个 tile 10 字节、码流 200 字节。 */
   make_tile_pp(&Pp, 1u, 1u);
   Tiles[0].DataSize = 10u;

   /* 空指针：给出对象与字段。 */
   Tiles[0].anchor_frame = 0u;
   CHECK(vcodec_av1_tile_params(NULL, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_POINTER, "tile null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "tile null pp field");
   CHECK(vcodec_av1_tile_params(&Pp, NULL, 1u, tile_stream, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_POINTER, "tile null tiles");
   CHECK(strcmp(E.Field, "tiles") == 0, "tile null tiles field");
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, NULL, 200u, Info, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_POINTER, "tile null stream");
   CHECK(strcmp(E.Field, "stream") == 0, "tile null stream field");
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, NULL, &Set, &T, &E) ==
         VCODEC_AV1_TILE_REJ_POINTER, "tile null info");
   CHECK(strcmp(E.Field, "tile_info") == 0, "tile null info field");
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, NULL, &T, &E) ==
         VCODEC_AV1_TILE_REJ_POINTER, "tile null set");
   CHECK(strcmp(E.Field, "set") == 0, "tile null set field");

   /* Err 与 Out 都可省；返回原因码时 Out 清 0。 */
   memset(&T, 0xFF, sizeof(T));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, NULL) ==
         VCODEC_AV1_TILE_OK, "tile null err");
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, NULL, NULL) ==
         VCODEC_AV1_TILE_OK, "tile null out");
   Tiles[0].anchor_frame = 1u;
   memset(&T, 0xFF, sizeof(T));
   CHECK(vcodec_av1_tile_params(&Pp, Tiles, 1u, tile_stream, 200u, Info, &Set, &T, NULL) ==
         VCODEC_AV1_TILE_REJ_ANCHOR, "tile out cleared");
   CHECK(T.Count == 0u && T.TileSizeBytes == 0u, "tile out cleared fields");
}

/* ------------------------------------------------------------------ *
 * 分段与环路滤波段（vcodec_av1_filter.c）的主机单测。期望值按参考实现的算式
 * 手算：每段的量化与符号、四个平面的滤波级差值、参考帧、跳过与全局运动、
 * last_active_seg、环路滤波的四个基准级与锐度、参考与模式的调整、delta lf，
 * 以及段图读地址。覆盖八个段、feature 全开、feature_data 的两端、帧类型 0～3、
 * primary_ref_frame 0～7、delta_lf_res 0～3、缺失参考，以及 SDK 结构里“未定、
 * 未指定”一类的取值。
 * ------------------------------------------------------------------ */

/* 一份 352×288 的帧间帧：分段与环路滤波的字段写成确定的值，各用例只改自己
 * 关心的字段。primary_ref_frame 缺省是 7，段图不需要读地址。 */
static void
make_filter_pp (DXVA_PicParams_AV1 *Pp)
{
   memset(Pp, 0, sizeof(*Pp));
   Pp->width = 352u;
   Pp->height = 288u;
   Pp->bitdepth = VCODEC_AV1_BIT_DEPTH_8;
   Pp->CurrPicTextureIndex = 10u;
   Pp->format.frame_type = VCODEC_AV1_FRAME_TYPE_INTER;
   Pp->primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;
   Pp->quantization.base_qindex = 40u;
   Pp->loop_filter.filter_level[0] = 40u;
   Pp->loop_filter.filter_level[1] = 33u;
   Pp->loop_filter.filter_level_u = 20u;
   Pp->loop_filter.filter_level_v = 10u;
   Pp->loop_filter.sharpness_level = 5u;
}

/* 清表、调用一次，返回原因码。Set 为空时不清表，走空指针的分支。 */
static uint32_t
run_filter (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_FRAME *F,
            const VCODEC_AV1_SURFACE *S, VCODEC_AV1_REG_SET *Set,
            VCODEC_AV1_FILTER *Out, VCODEC_LAYOUT_ERROR *Err)
{
   if (Set != NULL)
      memset(Set, 0, sizeof(*Set));
   return vcodec_av1_filter_params(Pp, F, S, Set, Out, Err);
}

/*
 * 八个段的 feature 全开。段 s 的取值：量化 20（奇数段取负）、竖直滤波级差值
 * −(s+1)、水平 s、U −s、V 63−s、参考帧 s、跳过与全局运动各 1。四个基准级
 * 40、33、20、10 与段 0～3 的量化同寄存器，一起核整字。
 */
static void
test_filter_segments (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FILTER Out;
   uint32_t Seg;

   memset(&F, 0, sizeof(F));
   memset(S, 0, sizeof(S));
   make_filter_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.update_map = 1u;
   Pp.segmentation.temporal_update = 1u;
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++) {
      Pp.segmentation.feature_mask[Seg].mask = 0xFFu;
      Pp.segmentation.feature_data[Seg][VCODEC_AV1_SEG_LVL_ALT_Q] =
         (Seg & 1u) ? -20 : 20;
      Pp.segmentation.feature_data[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_Y_V] =
         -(int32_t)Seg - 1;
      Pp.segmentation.feature_data[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_Y_H] =
         (int32_t)Seg;
      Pp.segmentation.feature_data[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_U] =
         -(int32_t)Seg;
      Pp.segmentation.feature_data[Seg][VCODEC_AV1_SEG_LVL_ALT_LF_V] =
         63 - (int32_t)Seg;
      Pp.segmentation.feature_data[Seg][VCODEC_AV1_SEG_LVL_REF_FRAME] =
         (int32_t)Seg;
   }

   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter segments");

   /* 分段的三个开关与量化差值的符号位（奇数段为负）。 */
   CHECK(REGVAL(Set, REG_SEG_FLAGS, SEGMENT_ENABLE) == 1u, "seg enable");
   CHECK(REGVAL(Set, REG_SEG_FLAGS, SEGMENT_UPDATE) == 1u, "seg update");
   CHECK(REGVAL(Set, REG_SEG_FLAGS, SEGMENT_TEMPORAL_UPDATE) == 1u,
         "seg temporal update");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, SEG_QUANT_SIGN) == 0xAAu,
         "seg quant sign 0x%X", REGVAL(Set, REG_CB_LAYOUT, SEG_QUANT_SIGN));
   CHECK(REGVAL(Set, REG_LAST_ACTIVE_SEG, LAST_ACTIVE_SEG) == 7u,
         "last active seg");
   CHECK(Out.SegQuantSign == 0xAAu, "out seg quant sign");
   CHECK(Out.LastActiveSegId == 7u, "out last active seg");

   /* 段 0～3 的参数寄存器：量化、跳过、参考帧、竖直差值、基准级整字。 */
   CHECK(Set.Value[VDPU981_SEG_PARAM_REG(0u) >> 2] == 0xA3F8C014u,
         "seg 0 word 0x%08X", Set.Value[VDPU981_SEG_PARAM_REG(0u) >> 2]);
   CHECK(Set.Value[VDPU981_SEG_PARAM_REG(1u) >> 2] == 0x87F14014u,
         "seg 1 word 0x%08X", Set.Value[VDPU981_SEG_PARAM_REG(1u) >> 2]);
   CHECK(Set.Value[VDPU981_SEG_PARAM_REG(2u) >> 2] == 0x53E9C014u,
         "seg 2 word 0x%08X", Set.Value[VDPU981_SEG_PARAM_REG(2u) >> 2]);
   CHECK(Set.Value[VDPU981_SEG_PARAM_REG(3u) >> 2] == 0x2BE24014u,
         "seg 3 word 0x%08X", Set.Value[VDPU981_SEG_PARAM_REG(3u) >> 2]);

   /* 段 4、5 的参数寄存器没有基准级，高 6 位是 0。 */
   CHECK(Set.Value[VDPU981_SEG_PARAM_REG(4u) >> 2] == 0x03DAC014u,
         "seg 4 word 0x%08X", Set.Value[VDPU981_SEG_PARAM_REG(4u) >> 2]);
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(5u), SEG_QUANT) == 20u,
         "seg 5 quant");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(5u), SEG_REF_FRAME) == 6u,
         "seg 5 ref frame");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(5u), SEG_LF_DELTA0) == 0x7Au,
         "seg 5 delta0");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(5u), SEG14_LF_LEVEL_Y_VERT) == 0u,
         "seg 5 no base level");

   /* 段 6、7 的参数寄存器在 31、32，与 skip 模式的两个参考同寄存器。 */
   CHECK(Set.Value[VDPU981_SEG_PARAM_REG(6u) >> 2] == 0x03CBC014u,
         "seg 6 word 0x%08X", Set.Value[VDPU981_SEG_PARAM_REG(6u) >> 2]);
   CHECK(Set.Value[VDPU981_SEG_PARAM_REG(7u) >> 2] == 0x03C44014u,
         "seg 7 word 0x%08X", Set.Value[VDPU981_SEG_PARAM_REG(7u) >> 2]);

   /* 段差值寄存器：三个平面的差值与全局运动。 */
   CHECK(Set.Value[VDPU981_SEG_DELTA_REG(0u) >> 2] == 0x002FC000u,
         "seg 0 delta word 0x%08X", Set.Value[VDPU981_SEG_DELTA_REG(0u) >> 2]);
   CHECK(Set.Value[VDPU981_SEG_DELTA_REG(1u) >> 2] == 0x002FBF81u,
         "seg 1 delta word 0x%08X", Set.Value[VDPU981_SEG_DELTA_REG(1u) >> 2]);
   CHECK(Set.Value[VDPU981_SEG_DELTA_REG(7u) >> 2] == 0x002E3C87u,
         "seg 7 delta word 0x%08X", Set.Value[VDPU981_SEG_DELTA_REG(7u) >> 2]);
   CHECK(REGVAL_AT(Set, VDPU981_SEG_DELTA_REG(4u), SEG_LF_DELTA1) == 4u,
         "seg 4 delta1");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_DELTA_REG(4u), SEG_LF_DELTA2) == 0x7Cu,
         "seg 4 delta2");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_DELTA_REG(4u), SEG_LF_DELTA3) == 59u,
         "seg 4 delta3");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_DELTA_REG(4u), SEG_GLOBAL_MV) == 1u,
         "seg 4 global mv");

   /* 分段不启用：每段的参数与差值都是 0，三个开关都是 0。 */
   Pp.segmentation.enabled = 0u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter segments off");
   CHECK(REGVAL(Set, REG_SEG_FLAGS, SEGMENT_ENABLE) == 0u, "seg off enable");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, SEG_QUANT_SIGN) == 0u, "seg off sign");
   CHECK(REGVAL(Set, REG_LAST_ACTIVE_SEG, LAST_ACTIVE_SEG) == 0u,
         "seg off last active");
   CHECK(Set.Value[VDPU981_SEG_PARAM_REG(0u) >> 2] == 0xA0000000u,
         "seg off seg 0 word 0x%08X",
         Set.Value[VDPU981_SEG_PARAM_REG(0u) >> 2]);
   CHECK(Set.Value[VDPU981_SEG_DELTA_REG(0u) >> 2] == 0u,
         "seg off seg 0 delta");
}

/* 环路滤波：关闭位、基准级是否大于 32、锐度、四个基准级、参考与模式的调整。 */
static void
test_filter_lf (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FILTER Out;

   memset(&F, 0, sizeof(F));
   memset(S, 0, sizeof(S));
   make_filter_pp(&Pp);
   Pp.loop_filter.mode_ref_delta_enabled = 1u;
   Pp.loop_filter.ref_deltas[0] = 1;
   Pp.loop_filter.ref_deltas[1] = -2;
   Pp.loop_filter.ref_deltas[2] = 3;
   Pp.loop_filter.ref_deltas[3] = -4;
   Pp.loop_filter.ref_deltas[4] = 5;
   Pp.loop_filter.ref_deltas[5] = -6;
   Pp.loop_filter.ref_deltas[6] = 7;
   Pp.loop_filter.ref_deltas[7] = -8;
   Pp.loop_filter.mode_deltas[0] = -1;
   Pp.loop_filter.mode_deltas[1] = 2;
   Pp.loop_filter.delta_lf_present = 1u;
   Pp.loop_filter.delta_lf_multi = 0u;
   Pp.loop_filter.delta_lf_res = 2u;

   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter lf");

   /* 基准级 40、33、20、10：不关闭，亮度竖直那一级大于 32。 */
   CHECK(REGVAL(Set, REG_MODE, MODE_FILTER_OFF) == 0u, "lf not off");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_LF_BASE_GT32) == 1u, "lf gt32");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_SHARPNESS) == 5u, "lf sharpness");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(0u), SEG14_LF_LEVEL_Y_VERT) == 40u,
         "lf level y vert");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(1u), SEG15_LF_LEVEL_Y_HORZ) == 33u,
         "lf level y horz");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(2u), SEG16_LF_LEVEL_U) == 20u,
         "lf level u");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(3u), SEG17_LF_LEVEL_V) == 10u,
         "lf level v");
   CHECK(Out.FilteringDisabled == 0u, "out lf not off");

   /* 参考 0～3 在寄存器 59、4、5 在 30、6、7 在 49 的下半。 */
   CHECK(Set.Value[VDPU981_REG_LF_ADJ_REF0123 >> 2] == 0x003F81FCu,
         "lf ref0123 word 0x%08X",
         Set.Value[VDPU981_REG_LF_ADJ_REF0123 >> 2]);
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_REF_ADJ_4) == 5u, "lf ref adj 4");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_REF_ADJ_5) == 0x7Au, "lf ref adj 5");
   CHECK(REGVAL(Set, REG_QM_LEVEL_V, LF_REF_ADJ_6) == 7u, "lf ref adj 6");
   CHECK(REGVAL(Set, REG_QM_LEVEL_V, LF_REF_ADJ_7) == 0x78u, "lf ref adj 7");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_MODE_ADJ_0) == 0x7Fu, "lf mode adj 0");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_MODE_ADJ_1) == 2u, "lf mode adj 1");
   CHECK(Set.Value[VDPU981_REG_LF_ADJ >> 2] == 0x5FE082FAu,
         "lf adj word 0x%08X", Set.Value[VDPU981_REG_LF_ADJ >> 2]);
   CHECK(Out.LfDeltaApplied == 1u, "out lf delta applied");

   /* delta lf：开关、按平面分开、步长的对数 2。 */
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_DELTA_LF) == 1u, "delta lf");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_DELTA_LF_MULTI) == 0u,
         "delta lf multi");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, DELTA_LF_RES_LOG) == 2u, "delta lf res");

   /* 无损、允许帧内块复制、delta 未启用：三种情形都不写调整。 */
   F.CodedLossless = 1u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter lf lossless");
   CHECK(Set.Value[VDPU981_REG_LF_ADJ_REF0123 >> 2] == 0u, "lf lossless ref0123");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_REF_ADJ_4) == 0u, "lf lossless ref adj 4");
   CHECK(REGVAL(Set, REG_QM_LEVEL_V, LF_REF_ADJ_6) == 0u, "lf lossless ref adj 6");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_MODE_ADJ_0) == 0u, "lf lossless mode adj 0");
   CHECK(Out.LfDeltaApplied == 0u, "out lf lossless");

   F.CodedLossless = 0u;
   Pp.coding.intrabc = 1u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter lf intrabc");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_REF_ADJ_4) == 0u, "lf intrabc ref adj 4");
   CHECK(Out.LfDeltaApplied == 0u, "out lf intrabc");

   Pp.coding.intrabc = 0u;
   Pp.loop_filter.mode_ref_delta_enabled = 0u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter lf no delta");
   CHECK(REGVAL(Set, REG_QM_LEVEL_V, LF_REF_ADJ_7) == 0u, "lf no delta adj 7");
   CHECK(Out.LfDeltaApplied == 0u, "out lf no delta");

   /* 两个亮度基准级都是 0 时关闭滤波；32 不大于 32。 */
   Pp.loop_filter.mode_ref_delta_enabled = 1u;
   Pp.loop_filter.filter_level[0] = 0u;
   Pp.loop_filter.filter_level[1] = 0u;
   Pp.loop_filter.filter_level_u = 0u;
   Pp.loop_filter.filter_level_v = 0u;
   Pp.loop_filter.sharpness_level = 7u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter lf off");
   CHECK(REGVAL(Set, REG_MODE, MODE_FILTER_OFF) == 1u, "lf off bit");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_LF_BASE_GT32) == 0u, "lf off gt32");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_SHARPNESS) == 7u, "lf off sharpness");
   CHECK(Out.FilteringDisabled == 1u, "out lf off");

   Pp.loop_filter.filter_level[0] = 32u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter lf 32");
   CHECK(REGVAL(Set, REG_MODE, MODE_FILTER_OFF) == 0u, "lf 32 not off");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_LF_BASE_GT32) == 0u, "lf 32 gt32");

   Pp.loop_filter.filter_level[0] = 33u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter lf 33");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_LF_BASE_GT32) == 1u, "lf 33 gt32");
}

/* 段图读地址：primary ref 表面的 mv 区，以及 use_temporal3_mvs。 */
static void
test_filter_segmap (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FILTER Out;
   VCODEC_LAYOUT_ERROR E;

   memset(&F, 0, sizeof(F));
   memset(S, 0, sizeof(S));
   make_filter_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.primary_ref_frame = 3u;
   Pp.frame_refs[3].Index = 5u;
   Pp.RefFrameMapTextureIndex[5] = 21u;
   S[21].Valid = 1u;
   S[21].MvAddr = 0x12345000u;
   /* primary ref 与本帧同为 352×288：MI 网格 88 × 72。 */
   S[21].MiCols = 88u;
   S[21].MiRows = 72u;

   CHECK(run_filter(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_FILTER_OK,
         "filter segmap");
   CHECK(Out.SegMapUsed == 1u, "segmap used");
   CHECK(Out.SegMapAddr == 0x12345000u, "segmap addr 0x%llX",
         (unsigned long long)Out.SegMapAddr);
   CHECK(Out.SegMapZero == 0u, "segmap same grid");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 1u, "temporal3");

   /* 规范 6.8.2 的 load_previous_segment_ids：primary ref 的 MI 网格与本帧
    * 不同（列或行任一不同）时上一帧的段号全部为 0。不读该表面的 mv 区，
    * SegMapZero 置 1、地址留给入口填，use_temporal3_mvs 写 0。参考缩放的码流：上一帧 176×144（44 × 36）。 */
   S[21].MiCols = 44u;
   S[21].MiRows = 36u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_FILTER_OK,
         "filter segmap resized");
   CHECK(Out.SegMapUsed == 1u && Out.SegMapZero == 1u && Out.SegMapAddr == 0u,
         "segmap resized used %u zero %u addr 0x%llX", Out.SegMapUsed,
         Out.SegMapZero, (unsigned long long)Out.SegMapAddr);
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 0u, "temporal3 resized");
   S[21].MiCols = 88u;
   S[21].MiRows = 70u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_FILTER_OK &&
         Out.SegMapZero == 1u && REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 0u,
         "segmap rows differ");
   /* 超分辨率：本帧的 MI 列按编码宽算（放大宽 352、分母 16、编码宽 176 → 44）。 */
   Pp.coding.superres = 1u;
   Pp.superres_denom = 16u;
   S[21].MiCols = 44u;
   S[21].MiRows = 72u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_FILTER_OK &&
         Out.SegMapZero == 0u && Out.SegMapAddr == 0x12345000u,
         "segmap superres coded grid");
   Pp.coding.superres = 0u;
   Pp.superres_denom = 8u;
   S[21].MiCols = 88u;

   /* primary_ref_frame 为 7 与分段不启用时都不读段图。 */
   Pp.primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter segmap none");
   CHECK(Out.SegMapUsed == 0u && Out.SegMapAddr == 0u, "segmap none");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 0u, "temporal3 none");

   Pp.primary_ref_frame = 3u;
   Pp.segmentation.enabled = 0u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter segmap disabled");
   CHECK(Out.SegMapUsed == 0u, "segmap disabled");

   /* 主线的次序：写了地址之后，帧内帧与错误恢复帧把 use_temporal3_mvs 清 0。 */
   Pp.segmentation.enabled = 1u;
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter segmap intra");
   CHECK(Out.SegMapUsed == 1u, "segmap intra used");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 0u, "temporal3 intra");

   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_SWITCH;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter segmap switch");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 0u, "temporal3 switch");

   /* 表面没有提交过、mv 地址为 0、纹理号无效、槽号越界：按缺失参考拒绝，
    * 原因里写出纹理号或无效的那一项。 */
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_INTER;
   S[21].Valid = 0u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_MISSING_REF, "segmap invalid surface");
   CHECK(strcmp(E.Field, "surface.valid") == 0 && E.Value == 0u,
         "segmap invalid field");

   S[21].Valid = 1u;
   S[21].MvAddr = 0u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_MISSING_REF, "segmap zero mv");
   CHECK(strcmp(E.Field, "surface.mv_addr") == 0 && E.Value == 0u,
         "segmap zero mv field");

   S[21].MvAddr = 0x12345000u;
   Pp.RefFrameMapTextureIndex[5] = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_MISSING_REF, "segmap invalid texture");
   CHECK(strcmp(E.Field, "RefFrameMapTextureIndex") == 0 &&
         E.Value == VCODEC_AV1_INVALID_TEXTURE, "segmap invalid texture field");

   Pp.RefFrameMapTextureIndex[5] = 21u;
   Pp.frame_refs[3].Index = 8u;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_MISSING_REF, "segmap slot 8");
   CHECK(strcmp(E.Field, "frame_refs.index") == 0 && E.Value == 8u,
         "segmap slot field");
}

/* SDK 结构里“未定、未指定”一类取值与字段两端：逐个输入，结果落在字段的位上。 */
static void
test_filter_unspecified (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FILTER Out;
   uint32_t Res, Type;

   memset(&F, 0, sizeof(F));
   memset(S, 0, sizeof(S));
   make_filter_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[2].mask = 0xFFu;
   Pp.loop_filter.mode_ref_delta_enabled = 1u;

   /* delta_lf_res 0～3 原样写两位。 */
   for (Res = 0u; Res <= 3u; Res++) {
      Pp.loop_filter.delta_lf_res = (UCHAR)Res;
      CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
            "filter res %u", Res);
      CHECK(REGVAL(Set, REG_FRAME_FLAGS, DELTA_LF_RES_LOG) == Res,
            "delta lf res %u", Res);
   }

   /* feature_data 的两端：量化截到 0～255，滤波级差值截到 −63～63。 */
   Pp.segmentation.feature_data[2][VCODEC_AV1_SEG_LVL_ALT_Q] = -32768;
   Pp.segmentation.feature_data[2][VCODEC_AV1_SEG_LVL_ALT_LF_Y_V] = 32767;
   Pp.segmentation.feature_data[2][VCODEC_AV1_SEG_LVL_ALT_LF_Y_H] = -32768;
   Pp.segmentation.feature_data[2][VCODEC_AV1_SEG_LVL_ALT_LF_U] = 32767;
   Pp.segmentation.feature_data[2][VCODEC_AV1_SEG_LVL_ALT_LF_V] = -32768;
   Pp.segmentation.feature_data[2][VCODEC_AV1_SEG_LVL_REF_FRAME] = 32767;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter extremes");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(2u), SEG_QUANT) == 255u,
         "extreme quant 255");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(2u), SEG_LF_DELTA0) == 63u,
         "extreme delta0 63");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_DELTA_REG(2u), SEG_LF_DELTA1) == 0x41u,
         "extreme delta1 -63");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_DELTA_REG(2u), SEG_LF_DELTA2) == 63u,
         "extreme delta2 63");
   CHECK(REGVAL_AT(Set, VDPU981_SEG_DELTA_REG(2u), SEG_LF_DELTA3) == 0x41u,
         "extreme delta3 -63");
   CHECK(REGVAL(Set, REG_CB_LAYOUT, SEG_QUANT_SIGN) == 0x04u, "extreme sign");
   /* 参考帧 feature 的 32767 加 1 后截成四位，为 0。 */
   CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(2u), SEG_REF_FRAME) == 0u,
         "extreme ref frame");

   /* 参考与模式的调整两端：−128 截成七位的 0，127 原样。 */
   Pp.loop_filter.ref_deltas[0] = -128;
   Pp.loop_filter.ref_deltas[1] = 127;
   Pp.loop_filter.mode_deltas[0] = -128;
   Pp.loop_filter.mode_deltas[1] = 127;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter delta extremes");
   CHECK(REGVAL(Set, REG_LF_ADJ_REF0123, LF_REF_ADJ_0) == 0u, "ref adj -128");
   CHECK(REGVAL(Set, REG_LF_ADJ_REF0123, LF_REF_ADJ_1) == 127u, "ref adj 127");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_MODE_ADJ_0) == 0u, "mode adj -128");
   CHECK(REGVAL(Set, REG_LF_ADJ, LF_MODE_ADJ_1) == 127u, "mode adj 127");

   /* 帧类型 0～3：只有 KEY 不写参考帧 feature。 */
   Pp.segmentation.feature_data[2][VCODEC_AV1_SEG_LVL_REF_FRAME] = 4;
   for (Type = 0u; Type <= 3u; Type++) {
      Pp.format.frame_type = (UCHAR)Type;
      CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
            "filter type %u", Type);
      CHECK(REGVAL_AT(Set, VDPU981_SEG_PARAM_REG(2u), SEG_REF_FRAME) ==
            (Type == VCODEC_AV1_FRAME_TYPE_KEY ? 0u : 5u),
            "type %u ref frame", Type);
   }

   /* primary_ref_frame 0～6 都读段图，7 不读。参考与本帧同为 352×288（MI 网格
    * 88 × 72）。 */
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_INTER;
   for (Type = 0u; Type < VCODEC_AV1_REFS_PER_FRAME; Type++) {
      Pp.primary_ref_frame = (UCHAR)Type;
      Pp.frame_refs[Type].Index = (UCHAR)Type;
      Pp.RefFrameMapTextureIndex[Type] = (UCHAR)(20u + Type);
      S[20u + Type].Valid = 1u;
      S[20u + Type].MvAddr = 0x1000u * (Type + 1u);
      S[20u + Type].MiCols = 88u;
      S[20u + Type].MiRows = 72u;
      CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
            "filter primary %u", Type);
      CHECK(Out.SegMapUsed == 1u, "primary %u used", Type);
      CHECK(Out.SegMapAddr == 0x1000u * (Type + 1u), "primary %u addr", Type);
   }
   Pp.primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter primary 7");
   CHECK(Out.SegMapUsed == 0u, "primary 7 unused");
}

/* last_active_seg 与跨帧推导的 LastActiveSegId 是同一个值。 */
static void
test_filter_seg_ids (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FILTER Out;
   uint32_t Seg;

   memset(&F, 0, sizeof(F));
   memset(S, 0, sizeof(S));
   make_filter_pp(&Pp);
   Pp.segmentation.enabled = 1u;

   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK &&
         vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "filter seg ids");
   CHECK(Out.LastActiveSegId == F.LastActiveSegId, "seg ids empty");

   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++) {
      memset(Pp.segmentation.feature_mask, 0,
             sizeof(Pp.segmentation.feature_mask));
      Pp.segmentation.feature_mask[Seg].mask = 1u << VCODEC_AV1_SEG_LVL_ALT_Q;
      CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK &&
            vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
            "filter seg id %u", Seg);
      CHECK(Out.LastActiveSegId == Seg, "seg id %u last", Seg);
      CHECK(Out.LastActiveSegId == F.LastActiveSegId, "seg id %u derived", Seg);
      CHECK(REGVAL(Set, REG_LAST_ACTIVE_SEG, LAST_ACTIVE_SEG) == Seg,
            "seg id %u reg", Seg);
   }
}

/* 原因码的短名、空指针与出参的清 0。 */
static void
test_filter_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FILTER Out;
   VCODEC_LAYOUT_ERROR E;

   CHECK(strcmp(vcodec_av1_filter_reason_name(VCODEC_AV1_FILTER_OK), "OK") == 0,
         "filter OK name");
   CHECK(strcmp(vcodec_av1_filter_reason_name(VCODEC_AV1_FILTER_REJ_MISSING_REF),
                "MISSING_REF") == 0, "filter MISSING_REF name");
   CHECK(vcodec_av1_filter_reason_name(VCODEC_AV1_FILTER_REJ_TOTAL)[0] == '?',
         "filter unknown name");

   memset(&F, 0, sizeof(F));
   memset(S, 0, sizeof(S));
   make_filter_pp(&Pp);

   CHECK(run_filter(NULL, &F, S, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_POINTER, "filter null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "filter null pp field");
   CHECK(run_filter(&Pp, NULL, S, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_POINTER, "filter null frame");
   CHECK(strcmp(E.Field, "frame") == 0, "filter null frame field");
   CHECK(run_filter(&Pp, &F, NULL, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_POINTER, "filter null surfaces");
   CHECK(strcmp(E.Field, "surfaces") == 0, "filter null surfaces field");
   CHECK(run_filter(&Pp, &F, S, NULL, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_POINTER, "filter null set");
   CHECK(strcmp(E.Field, "set") == 0, "filter null set field");

   /* Err 与 Out 都可以省；返回原因码时 Out 清 0。 */
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "filter null err");
   CHECK(run_filter(&Pp, &F, S, &Set, NULL, NULL) == VCODEC_AV1_FILTER_OK,
         "filter null out");
   Pp.segmentation.enabled = 1u;
   Pp.primary_ref_frame = 3u;
   Pp.frame_refs[3].Index = 5u;
   Pp.RefFrameMapTextureIndex[5] = 21u;
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_REJ_MISSING_REF, "filter out cleared");
   CHECK(Out.SegMapUsed == 0u && Out.SegMapAddr == 0u &&
         Out.LastActiveSegId == 0u, "filter out cleared fields");
}

/*
 * CDEF、LR 与五类行缓冲的地址。CDEF 覆盖强度组数 0～3、阻尼 0～3、每组的两个
 * 强度（次级强度的编码值 3 表示规范里的 4）、启用条件与组数之外的组不读；LR
 * 覆盖三个平面的方式 0～3、单位 6～8 与越界；地址用 1.3 节的 64×64 布局的偏移。
 */
static void
test_filter_cdef_lr (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_DEC_BLOCK Dec;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_CDEF_LR Out;
   VCODEC_LAYOUT_ERROR E;
   uint32_t I;

   memset(&Dec, 0, sizeof(Dec));
   make_filter_pp(&Pp);

   /* 四组：亮度主强度 1～4、次级 0、1、2、3（3 表示 4）；色度主强度 5～8、次级 1、2、3、0。 */
   Pp.cdef.bits = 2u;
   Pp.cdef.damping = 3u;
   for (I = 0u; I < 8u; I++) {
      Pp.cdef.y_strengths[I].primary = 0u;
      Pp.cdef.y_strengths[I].secondary = 0u;
      Pp.cdef.uv_strengths[I].primary = 0u;
      Pp.cdef.uv_strengths[I].secondary = 0u;
   }
   Pp.cdef.y_strengths[0].primary = 1u;
   Pp.cdef.y_strengths[1].primary = 2u;
   Pp.cdef.y_strengths[2].primary = 3u;
   Pp.cdef.y_strengths[3].primary = 4u;
   Pp.cdef.y_strengths[1].secondary = 1u;
   Pp.cdef.y_strengths[2].secondary = 2u;
   Pp.cdef.y_strengths[3].secondary = 3u;
   Pp.cdef.uv_strengths[0].primary = 5u;
   Pp.cdef.uv_strengths[1].primary = 6u;
   Pp.cdef.uv_strengths[2].primary = 7u;
   Pp.cdef.uv_strengths[3].primary = 8u;
   Pp.cdef.uv_strengths[0].secondary = 1u;
   Pp.cdef.uv_strengths[1].secondary = 2u;
   Pp.cdef.uv_strengths[2].secondary = 3u;

   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_OK, "cdef ok");
   CHECK(Set.Value[VDPU981_REG_CDEF_LUMA_PRI >> 2] == 0x4321u,
         "cdef luma pri 0x%08X", Set.Value[VDPU981_REG_CDEF_LUMA_PRI >> 2]);
   CHECK(Set.Value[VDPU981_REG_CDEF_CHROMA_PRI >> 2] == 0x8765u,
         "cdef chroma pri 0x%08X",
         Set.Value[VDPU981_REG_CDEF_CHROMA_PRI >> 2]);
   CHECK(REGVAL(Set, REG_CDEF_SEC, CDEF_LUMA_SEC) == 0xE4u,
         "cdef luma sec 0x%X", REGVAL(Set, REG_CDEF_SEC, CDEF_LUMA_SEC));
   CHECK(REGVAL(Set, REG_CDEF_SEC, CDEF_CHROMA_SEC) == 0x39u,
         "cdef chroma sec 0x%X", REGVAL(Set, REG_CDEF_SEC, CDEF_CHROMA_SEC));
   CHECK(REGVAL(Set, REG_CDEF_GRAIN, CDEF_DAMPING) == 3u, "cdef damping");
   CHECK(REGVAL(Set, REG_CDEF_GRAIN, CDEF_BITS) == 2u, "cdef bits");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ENABLE_CDEF) == 1u, "cdef enabled");
   CHECK(Out.CdefEnabled == 1u, "out cdef enabled");

   /* 组数之外的组不读。 */
   Pp.cdef.y_strengths[4].primary = 15u;
   Pp.cdef.y_strengths[5].secondary = 3u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_OK, "cdef group limit");
   CHECK(Set.Value[VDPU981_REG_CDEF_LUMA_PRI >> 2] == 0x4321u,
         "cdef group limit word");

   /* 组数 0～3：最后一组被读到，组数之外的组不读。 */
   for (I = 0u; I < 4u; I++) {
      uint32_t Last = (1u << I) - 1u;
      uint32_t J;

      Pp.cdef.bits = (UCHAR)I;
      Pp.cdef.damping = 0u;
      for (J = 0u; J < 8u; J++) {
         Pp.cdef.y_strengths[J].primary = 0u;
         Pp.cdef.y_strengths[J].secondary = 0u;
         Pp.cdef.uv_strengths[J].primary = 0u;
         Pp.cdef.uv_strengths[J].secondary = 0u;
      }
      Pp.cdef.y_strengths[Last].primary = 9u;
      memset(&Set, 0, sizeof(Set));
      CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, NULL) ==
            VCODEC_AV1_FILTER_OK, "cdef bits %u", I);
      CHECK(Set.Value[VDPU981_REG_CDEF_LUMA_PRI >> 2] == (9u << (Last * 4u)),
            "cdef bits %u word 0x%08X", I,
            Set.Value[VDPU981_REG_CDEF_LUMA_PRI >> 2]);
   }

   /* 阻尼 0～3 原样写。 */
   for (I = 0u; I < 4u; I++) {
      Pp.cdef.damping = (UCHAR)I;
      memset(&Set, 0, sizeof(Set));
      CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, NULL) ==
            VCODEC_AV1_FILTER_OK, "cdef damping %u", I);
      CHECK(REGVAL(Set, REG_CDEF_GRAIN, CDEF_DAMPING) == I,
            "cdef damping %u field", I);
   }

   /* 一组：主强度 15，次级强度 3（表示 4）。 */
   Pp.cdef.bits = 0u;
   Pp.cdef.damping = 0u;
   Pp.cdef.y_strengths[0].primary = 15u;
   Pp.cdef.y_strengths[0].secondary = 3u;
   Pp.cdef.uv_strengths[0].primary = 0u;
   Pp.cdef.uv_strengths[0].secondary = 0u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_OK, "cdef one group");
   CHECK(Set.Value[VDPU981_REG_CDEF_LUMA_PRI >> 2] == 0xFu, "cdef one group pri");
   CHECK(REGVAL(Set, REG_CDEF_SEC, CDEF_LUMA_SEC) == 3u,
         "cdef secondary coded");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ENABLE_CDEF) == 1u,
         "cdef one group enabled");

   /* 组数、阻尼与第 0 组的四个强度全为 0 时关闭；阻尼非 0 时启用。 */
   Pp.cdef.y_strengths[0].primary = 0u;
   Pp.cdef.y_strengths[0].secondary = 0u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_OK, "cdef off");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ENABLE_CDEF) == 0u, "cdef off bit");
   CHECK(Out.CdefEnabled == 0u, "out cdef off");
   CHECK(Set.Value[VDPU981_REG_CDEF_GRAIN >> 2] == 0u, "cdef off word");

   Pp.cdef.damping = 1u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_OK, "cdef damping only");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ENABLE_CDEF) == 1u,
         "cdef damping enabled");

   /* LR：方式 2、1、3，单位 6、7、8 换成 1、2、3。 */
   Pp.loop_filter.frame_restoration_type[0] = 2u;
   Pp.loop_filter.frame_restoration_type[1] = 1u;
   Pp.loop_filter.frame_restoration_type[2] = 3u;
   Pp.loop_filter.log2_restoration_unit_size[0] = 6u;
   Pp.loop_filter.log2_restoration_unit_size[1] = 7u;
   Pp.loop_filter.log2_restoration_unit_size[2] = 8u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_OK, "lr ok");
   CHECK(REGVAL(Set, REG_LR_KIND, LR_KIND) == 0x36u, "lr type 0x%X",
         REGVAL(Set, REG_LR_KIND, LR_KIND));
   CHECK(REGVAL(Set, REG_LR_UNIT, LR_UNIT) == 0x39u, "lr unit 0x%X",
         REGVAL(Set, REG_LR_UNIT, LR_UNIT));
   CHECK(Out.LrType == 0x36u && Out.LrUnit == 0x39u, "out lr");

   /* 亮度单位 64、lr_uv_shift 为 1：色度单位 32（log2 5），色度两个平面写 0，
    * 与主线的 1 + lr_unit_shift − lr_uv_shift 相同。只有亮度用恢复时色度的单位
    * 照样按 log2 写。 */
   Pp.loop_filter.frame_restoration_type[0] = 1u;
   Pp.loop_filter.frame_restoration_type[1] = 0u;
   Pp.loop_filter.frame_restoration_type[2] = 2u;
   Pp.loop_filter.log2_restoration_unit_size[0] = 6u;
   Pp.loop_filter.log2_restoration_unit_size[1] = 5u;
   Pp.loop_filter.log2_restoration_unit_size[2] = 5u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_OK, "lr chroma 32");
   CHECK(REGVAL(Set, REG_LR_UNIT, LR_UNIT) == 0x01u, "lr chroma 32 unit 0x%X",
         REGVAL(Set, REG_LR_UNIT, LR_UNIT));
   CHECK(REGVAL(Set, REG_LR_KIND, LR_KIND) == 0x21u, "lr chroma 32 type 0x%X",
         REGVAL(Set, REG_LR_KIND, LR_KIND));

   /* 用恢复时单位 log2 不在 5～8：按原因拒绝，写出平面与取值，Set 不动。 */
   Pp.loop_filter.log2_restoration_unit_size[0] = 0u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_LR_UNIT &&
         strcmp(E.Field, "loop_filter.log2_restoration_unit_size[0]") == 0 &&
         E.Value == 0u, "lr unit 0 rejected");
   CHECK(Set.Value[VDPU981_REG_LR_UNIT >> 2] == 0u &&
         Set.Value[VDPU981_REG_FRAME_FLAGS >> 2] == 0u,
         "lr unit 0 leaves the set untouched");
   Pp.loop_filter.log2_restoration_unit_size[0] = 6u;
   Pp.loop_filter.log2_restoration_unit_size[2] = 9u;
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_LR_UNIT &&
         strcmp(E.Field, "loop_filter.log2_restoration_unit_size[2]") == 0 &&
         E.Value == 9u, "lr unit 9 rejected");
   Pp.loop_filter.log2_restoration_unit_size[2] = 4u;
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_LR_UNIT && E.Value == 4u, "lr unit 4 rejected");
   CHECK(strcmp(vcodec_av1_filter_reason_name(VCODEC_AV1_FILTER_REJ_LR_UNIT),
                "LR_UNIT") == 0, "lr unit reason name");

   /* 三个平面都不用恢复：方式写 0、单位都写 3，不看 log2（DXVA 这时给 8，也可能
    * 是 0）。 */
   Pp.loop_filter.frame_restoration_type[0] = 0u;
   Pp.loop_filter.frame_restoration_type[1] = 0u;
   Pp.loop_filter.frame_restoration_type[2] = 0u;
   Pp.loop_filter.log2_restoration_unit_size[0] = 0u;
   Pp.loop_filter.log2_restoration_unit_size[1] = 8u;
   Pp.loop_filter.log2_restoration_unit_size[2] = 9u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_OK, "lr none");
   CHECK(REGVAL(Set, REG_LR_KIND, LR_KIND) == 0u, "lr none type");
   CHECK(REGVAL(Set, REG_LR_UNIT, LR_UNIT) == 0x3Fu, "lr none unit 0x%X",
         REGVAL(Set, REG_LR_UNIT, LR_UNIT));

   /* 五类行缓冲的地址：64×64、8 位、tile 列 1 的块内偏移，起点 0x10000000。 */
   Dec.DbData.Offset = 0u;
   Dec.DbCtrl.Offset = 4096u;
   Dec.Cdef.Offset = 8192u;
   Dec.Sr.Offset = 12288u;
   Dec.Lr.Offset = 20480u;
   memset(&Set, 0, sizeof(Set));
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_OK, "row buffer addr");
   CHECK(Out.DbDataAddr == 0x10000000u, "db data addr 0x%llX",
         (unsigned long long)Out.DbDataAddr);
   CHECK(Out.DbCtrlAddr == 0x10001000u, "db ctrl addr 0x%llX",
         (unsigned long long)Out.DbCtrlAddr);
   CHECK(Out.CdefAddr == 0x10002000u, "cdef addr 0x%llX",
         (unsigned long long)Out.CdefAddr);
   CHECK(Out.SrAddr == 0x10003000u, "sr addr 0x%llX",
         (unsigned long long)Out.SrAddr);
   CHECK(Out.LrAddr == 0x10005000u, "lr addr 0x%llX",
         (unsigned long long)Out.LrAddr);

   /* 空指针、可省的出参与返回原因码时清 0。 */
   CHECK(vcodec_av1_filter_cdef_lr(NULL, &Dec, 0u, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_POINTER, "cdef lr null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "cdef lr null pp field");
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, NULL, 0u, &Set, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_POINTER, "cdef lr null dec");
   CHECK(strcmp(E.Field, "dec") == 0, "cdef lr null dec field");
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, NULL, &Out, &E) ==
         VCODEC_AV1_FILTER_REJ_POINTER, "cdef lr null set");
   CHECK(strcmp(E.Field, "set") == 0, "cdef lr null set field");
   CHECK(vcodec_av1_filter_cdef_lr(&Pp, &Dec, 0u, &Set, NULL, NULL) ==
         VCODEC_AV1_FILTER_OK, "cdef lr null out");
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(vcodec_av1_filter_cdef_lr(NULL, &Dec, 0u, &Set, &Out, NULL) ==
         VCODEC_AV1_FILTER_REJ_POINTER, "cdef lr out cleared");
   CHECK(Out.CdefEnabled == 0u && Out.LrType == 0u && Out.LrUnit == 0u &&
         Out.DbDataAddr == 0u && Out.LrAddr == 0u, "cdef lr out cleared fields");
}

/*
 * 错误恢复位与参考 6、7 的调整：两处都是与 MPP 的写表有差、凭入参推不出真值的地方。
 * 它们曾各留一个只供开发板 A/B 的环境变量（RK_VDEC_AV1_ERRRES=frame 与
 * RK_VDEC_AV1_QADJ=mpp）：板上对同一段码流各解一次，两段的整段 MD5 与逐帧分面摘要
 * 写 0 与写 1、按主线次序与按 MPP 次序完全相同，所以两处都不决定这两段的输出，
 * 开关与 vcodec_av1_test_switch 已删掉。这个用例锁住留在代码里的那一支：
 *   - 错误恢复位：规范能确定的三条（SWITCH 帧与显示的 KEY 帧恒为 1、不显示的 KEY 帧
 *     与 INTRA_ONLY 帧取 1、use_ref_frame_mvs 为 1 时为 0）与推断的那一条（帧间帧
 *     primary_ref_frame 为 7 时取 1、否则 0），帧头段与分段段共用同一推导。
 *   - 参考 6、7 的调整：按主线的次序，ref_deltas[6] 在 bit0～6、ref_deltas[7] 在
 *     bit7～13，整字 0x00003C07。
 */
static void
test_error_resilient_and_ref_adj (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_FILTER Out;

   memset(&F, 0, sizeof(F));
   memset(S, 0, sizeof(S));
   make_frame_pp(&Pp);
   Pp.coding.use_ref_frame_mvs = 0u;
   Pp.primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_INTER;

   /* 帧间帧 primary_ref_frame 为 7：推断写 1，同一推导也写进寄存器 5 的 bit2。 */
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 1u, "er inter primary 7");
   run_frame_params(&Pp, &F, &Set);
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT) == 1u &&
         REGVAL(Set, REG_FRAME_FLAGS, FLAG_TEMPORAL_MVP) == 0u,
         "er inter primary 7 reg 5 %08x", Set.Value[VDPU981_REG_FRAME_FLAGS >> 2]);

   /* 帧间帧有 primary_ref_frame（不是 7）：规范上两种取值都可能，按推断写 0。 */
   Pp.primary_ref_frame = 0u;
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 0u, "er inter primary 0");
   Pp.primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;

   /* 规范能确定的两种情形：SWITCH 帧与显示的 KEY 帧恒为 1；不显示的 KEY 帧与
    * INTRA_ONLY 帧按推断取 1。 */
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_SWITCH;
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 1u, "er switch frame");
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   Pp.format.show_frame = 1u;
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 1u, "er shown key");
   Pp.format.show_frame = 0u;
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 1u, "er hidden key");
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_INTRA_ONLY;
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 1u, "er intra only");

   /* use_ref_frame_mvs 为 1：规范令 error_resilient_mode 为 0（必然结论）。 */
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_INTER;
   Pp.coding.use_ref_frame_mvs = 1u;
   CHECK(vcodec_av1_frame_error_resilient(&Pp) == 0u, "er ref frame mvs");
   Pp.coding.use_ref_frame_mvs = 0u;

   /* 参考 6、7 的调整：按主线的次序写进量化矩阵级 V 的下半。 */
   make_filter_pp(&Pp);
   Pp.loop_filter.mode_ref_delta_enabled = 1u;
   Pp.loop_filter.ref_deltas[6] = 7;
   Pp.loop_filter.ref_deltas[7] = -8;
   CHECK(run_filter(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_FILTER_OK,
         "ref adj ok");
   CHECK(REGVAL(Set, REG_QM_LEVEL_V, LF_REF_ADJ_6) == 7u &&
         REGVAL(Set, REG_QM_LEVEL_V, LF_REF_ADJ_7) == 0x78u &&
         Set.Value[VDPU981_REG_QM_LEVEL_V >> 2] == 0x00003C07u,
         "ref adj 6=%u 7=0x%X word 0x%08X",
         REGVAL(Set, REG_QM_LEVEL_V, LF_REF_ADJ_6),
         REGVAL(Set, REG_QM_LEVEL_V, LF_REF_ADJ_7),
         Set.Value[VDPU981_REG_QM_LEVEL_V >> 2]);
}

int
main (void)
{
   test_frame_fixed();
   test_frame_flags();
   test_frame_quant();
   test_frame_superres();
   test_frame_unspecified();
   test_frame_reason();
   test_tile_info();
   test_tile_reason();
   test_tile_groups();
   test_tile_explicit_size();
   test_filter_segments();
   test_filter_lf();
   test_filter_segmap();
   test_filter_unspecified();
   test_filter_seg_ids();
   test_filter_reason();
   test_filter_cdef_lr();
   test_error_resilient_and_ref_adj();

   if (failures) {
      printf("vcodec_av1_frame: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_av1_frame: all passed\n");
   return 0;
}
