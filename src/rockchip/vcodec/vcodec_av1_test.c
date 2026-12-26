/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VDPU981 寄存器字段的主机单测。
 *
 * 核对四件事：
 *   - 寄存器偏移与字段的移位、宽度：每个字段的移位加宽度不超过 32，同一寄存器
 *     的字段互不重叠。
 *   - VDPU981_PACK 的取值：字段的边界值与 SDK 结构（dxva.h 的
 *     DXVA_PicParams_AV1）中各枚举的两端值，拼接结果落在字段的位上，宽度不足时
 *     截掉高位。
 *   - 段参数与段差值寄存器的换算：八个段各不相邻，段 4、5、6、7 与段 0～3 不
 *     同寄存器。
 *   - 地址寄存器的号：低半是奇数号、高半是偶数号（后处理器相反），参考 0～6 的
 *     三组地址各按 2 递增。
 *
 * 本程序（rkvcodec_av1）另有布局与写表入口两节。表面表与跨帧推导、参考帧段、
 * 运动矢量投影段在 vcodec_av1_state_test.c（rkvcodec_av1_state），序列与帧头
 * 参数段、tile 段、分段与环路滤波段在 vcodec_av1_frame_test.c
 * （rkvcodec_av1_frame），全局运动段与后处理器输出段在 vcodec_av1_gm_test.c
 * （rkvcodec_av1_gm）。四个程序各自链接、各自计数，共用的 failures、CHECK、
 * 取字段宏与两个底稿函数在 vcodec_av1_test.h。
 * 文档：VID-REG-AV1
 */

#include "vcodec_av1_test.h"

#define FIELD(Reg, Name) (Reg), VDPU981_##Name##_SHIFT, VDPU981_##Name##_WIDTH

/*
 * 头部每个字段的移位与宽度都在表里，同一寄存器的字段由下面的重叠检查核对。
 * 字段按使用它的寄存器逐项列出；重复使用的字段在每个寄存器上各列一次：段的
 * 参数与差值按八个段展开，参考的尺寸与缩放按七个参考展开，投影 3 的四个字段
 * 按七个参考展开。因此重叠检查覆盖头部的全部字段与用到字段的寄存器。
 */
static void
test_field_table (void)
{
   static const struct {
      uint32_t    Reg;
      uint32_t    Shift;
      uint32_t    Width;
      const char *Name;
   } fields[] = {
      /* 公共与模式。 */
      { FIELD(VDPU981_REG_CONFIG, CFG_CLOCK_GATE), "config.clock-gate" },
      { FIELD(VDPU981_REG_MODE, MODE_CODEC), "mode.codec" },
      { FIELD(VDPU981_REG_MODE, MODE_OUT_UNCOMPRESSED), "mode.uncompressed" },
      { FIELD(VDPU981_REG_MODE, MODE_WRITE_MV), "mode.write-mv" },
      { FIELD(VDPU981_REG_MODE, MODE_FILTER_OFF), "mode.filter-off" },
      { FIELD(VDPU981_REG_MODE, MODE_OUTPUT_OFF), "mode.output-off" },
      { FIELD(VDPU981_REG_MODE, MODE_OUT_BYTE_WORD), "mode.byte-word" },
      { FIELD(VDPU981_REG_MODE, MODE_SKIP_MODE), "mode.skip-mode" },
      { FIELD(VDPU981_REG_MAX_WIDTH, MAX_WIDTH), "seq.max-width" },
      { FIELD(VDPU981_REG_MAX_WIDTH, SEQ_PROFILE), "seq.profile" },
      { FIELD(VDPU981_REG_MAX_HEIGHT, MAX_HEIGHT), "seq.max-height" },
      { FIELD(VDPU981_REG_AXI, AXI_MAX_BURST), "axi.max-burst" },
      { FIELD(VDPU981_REG_AXI, AXI_BUS_WIDTH), "axi.bus-width" },
      { FIELD(VDPU981_REG_AXI, AXI_MULTICORE_MODE), "axi.multicore-mode" },
      { FIELD(VDPU981_REG_AXI, AXI_WRITE_ID_ENABLE), "axi.write-id-enable" },
      { FIELD(VDPU981_REG_AXI, AXI_READ_ID_ENABLE), "axi.read-id-enable" },
      { FIELD(VDPU981_REG_AXI, AXI_MC_POLL_TIME), "axi.mc-poll-time" },
      { FIELD(VDPU981_REG_AXI, AXI_MC_POLL_MODE), "axi.mc-poll-mode" },
      { FIELD(VDPU981_REG_AXI_ID, AXI_READ_ID), "axi.read-id" },
      { FIELD(VDPU981_REG_AXI_ID, AXI_WRITE_ID), "axi.write-id" },
      { FIELD(VDPU981_REG_AXI_QOS, AXI_ARQOS), "axi.arqos" },
      { FIELD(VDPU981_REG_AXI_QOS, AXI_AWQOS), "axi.awqos" },
      { FIELD(VDPU981_REG_AXI_QOS, AXI_WRITE_OUTSTANDING), "axi.write-outstanding" },
      { FIELD(VDPU981_REG_AXI_QOS, AXI_READ_OUTSTANDING), "axi.read-outstanding" },
      { FIELD(VDPU981_REG_AXI_QOS, AXI_WRITE_4K_DISABLE), "axi.write-4k-disable" },
      { FIELD(VDPU981_REG_BUS_MODE, BUS_128BIT_MODE), "bus.128bit" },
      { FIELD(VDPU981_REG_BUS_MODE, BUS_WRITE_SHAPER_BYPASS), "bus.write-shaper-bypass" },
      { FIELD(VDPU981_REG_BUS_MODE, BUS_ERROR_CONCEAL), "bus.error-conceal" },
      { FIELD(VDPU981_REG_ALIGNMENT, ALIGNMENT), "alignment" },
      /* 序列与帧头标志。 */
      { FIELD(VDPU981_REG_PIC_INFO, PIC_REF_FRAMES), "pic.ref-frames" },
      { FIELD(VDPU981_REG_PIC_INFO, PIC_HEIGHT_CB), "pic.height-cb" },
      { FIELD(VDPU981_REG_PIC_INFO, PIC_WIDTH_CB), "pic.width-cb" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING), "flag.reference-scaling" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_LF_BASE_GT32), "flag.lf-base-gt32" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_ERROR_RESILIENT), "flag.error-resilient" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_FORCE_INTEGER_MV), "flag.force-integer-mv" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_ALLOW_INTRABC), "flag.allow-intrabc" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_ALLOW_SCREEN_CONTENT), "flag.allow-screen-content" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_REDUCED_TX_SET), "flag.reduced-tx-set" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_DUAL_FILTER), "flag.dual-filter" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_JOINT_COMPOUND), "flag.joint-compound" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_ALLOW_FILTER_INTRA), "flag.allow-filter-intra" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_INTRA_EDGE_FILTER), "flag.intra-edge-filter" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_TEMPORAL_MVP), "flag.temporal-mvp" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_ALLOW_INTERINTRA), "flag.allow-interintra" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_ALLOW_MASKED_COMPOUND), "flag.allow-masked-compound" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_ENABLE_CDEF), "flag.enable-cdef" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_SWITCHABLE_MOTION), "flag.switchable-motion" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_SHOW_FRAME), "flag.show-frame" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_SUPERRES_SCALED), "flag.superres-scaled" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_ALLOW_WARP), "flag.allow-warp" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_NO_CDF_UPDATE), "flag.no-cdf-update" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_PRESKIP_SEGID), "flag.preskip-segid" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_DELTA_LF), "flag.delta-lf" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, FLAG_DELTA_LF_MULTI), "flag.delta-lf-multi" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, DELTA_LF_RES_LOG), "flag.delta-lf-res" },
      { FIELD(VDPU981_REG_FRAME_FLAGS, STREAM_START_BIT), "stream.start-bit" },
      { FIELD(VDPU981_REG_STREAM_LEN, STREAM_LEN), "stream.len" },
      { FIELD(VDPU981_REG_CODING, COMP_PRED_MODE), "coding.comp-pred" },
      { FIELD(VDPU981_REG_CODING, HIGH_PRECISION_MV), "coding.high-precision-mv" },
      { FIELD(VDPU981_REG_CODING, INTERP_FILTER), "coding.interp-filter" },
      { FIELD(VDPU981_REG_CODING, TRANSFORM_MODE), "coding.transform-mode" },
      { FIELD(VDPU981_REG_CB_LAYOUT, SEG_QUANT_SIGN), "cb.seg-quant-sign" },
      { FIELD(VDPU981_REG_CB_LAYOUT, MAX_CB_SIZE), "cb.max-size" },
      { FIELD(VDPU981_REG_CB_LAYOUT, MIN_CB_SIZE), "cb.min-size" },
      { FIELD(VDPU981_REG_CB_LAYOUT, COMP_PRED_FIXED_REF), "cb.fixed-ref" },
      { FIELD(VDPU981_REG_CB_LAYOUT, PIC_HEIGHT_PAD), "cb.height-pad" },
      { FIELD(VDPU981_REG_CB_LAYOUT, PIC_WIDTH_PAD), "cb.width-pad" },
      /* 量化与量化矩阵。 */
      { FIELD(VDPU981_REG_DELTA_Q, DELTA_Q_PRESENT), "delta-q.present" },
      { FIELD(VDPU981_REG_DELTA_Q, DELTA_Q_RES_LOG), "delta-q.res" },
      { FIELD(VDPU981_REG_DEPTH_Q, DEPTH_CHROMA_MINUS8), "depth.chroma" },
      { FIELD(VDPU981_REG_DEPTH_Q, DEPTH_LUMA_MINUS8), "depth.luma" },
      { FIELD(VDPU981_REG_DEPTH_Q, BASE_QINDEX), "depth.base-qindex" },
      { FIELD(VDPU981_REG_DEPTH_Q, IDR_PIC), "depth.idr" },
      { FIELD(VDPU981_REG_SEG_FLAGS, SEGMENT_ENABLE), "seg.enable" },
      { FIELD(VDPU981_REG_SEG_FLAGS, SEGMENT_UPDATE), "seg.update" },
      { FIELD(VDPU981_REG_SEG_FLAGS, SEGMENT_TEMPORAL_UPDATE), "seg.temporal" },
      { FIELD(VDPU981_REG_SEG_FLAGS, LOSSLESS), "seg.lossless" },
      { FIELD(VDPU981_REG_SEG_FLAGS, QP_DELTA_CHROMA_AC), "seg.qp-delta-chroma-ac" },
      { FIELD(VDPU981_REG_SEG_FLAGS, QP_DELTA_CHROMA_DC), "seg.qp-delta-chroma-dc" },
      { FIELD(VDPU981_REG_SEG_FLAGS, QP_DELTA_LUMA_DC), "seg.qp-delta-luma-dc" },
      { FIELD(VDPU981_REG_QM_LEVEL_Y, QM_LEVEL_Y), "qm.level-y" },
      { FIELD(VDPU981_REG_QM_LEVEL_U, QM_LEVEL_U), "qm.level-u" },
      { FIELD(VDPU981_REG_QM_LEVEL_V, QM_LEVEL_V), "qm.level-v" },
      { FIELD(VDPU981_REG_QP_DELTA_V_DC, QP_DELTA_V_DC), "qm.qp-delta-v-dc" },
      { FIELD(VDPU981_REG_QP_DELTA_V_AC, QP_DELTA_V_AC), "qm.qp-delta-v-ac" },
      /* 分段：八个段的参数各一组字段，段 0～3 的 bit26～31 是滤波级，段 4、5 是
       * 环路恢复的方式与单位，段 6、7 是 skip 模式的两个参考。 */
      { FIELD(VDPU981_SEG_PARAM_REG(0u), SEG_QUANT), "seg0.quant" },
      { FIELD(VDPU981_SEG_PARAM_REG(0u), SEG_LF_LEVEL), "seg0.lf-level" },
      { FIELD(VDPU981_SEG_PARAM_REG(0u), SEG_SKIP), "seg0.skip" },
      { FIELD(VDPU981_SEG_PARAM_REG(0u), SEG_REF_FRAME), "seg0.ref-frame" },
      { FIELD(VDPU981_SEG_PARAM_REG(0u), SEG_LF_DELTA0), "seg0.lf-delta0" },
      { FIELD(VDPU981_SEG_PARAM_REG(0u), SEG14_LF_LEVEL_Y_VERT), "seg0.lf-level-y-vert" },
      { FIELD(VDPU981_SEG_PARAM_REG(1u), SEG_QUANT), "seg1.quant" },
      { FIELD(VDPU981_SEG_PARAM_REG(1u), SEG_LF_LEVEL), "seg1.lf-level" },
      { FIELD(VDPU981_SEG_PARAM_REG(1u), SEG_SKIP), "seg1.skip" },
      { FIELD(VDPU981_SEG_PARAM_REG(1u), SEG_REF_FRAME), "seg1.ref-frame" },
      { FIELD(VDPU981_SEG_PARAM_REG(1u), SEG_LF_DELTA0), "seg1.lf-delta0" },
      { FIELD(VDPU981_SEG_PARAM_REG(1u), SEG15_LF_LEVEL_Y_HORZ), "seg1.lf-level-y-horz" },
      { FIELD(VDPU981_SEG_PARAM_REG(2u), SEG_QUANT), "seg2.quant" },
      { FIELD(VDPU981_SEG_PARAM_REG(2u), SEG_LF_LEVEL), "seg2.lf-level" },
      { FIELD(VDPU981_SEG_PARAM_REG(2u), SEG_SKIP), "seg2.skip" },
      { FIELD(VDPU981_SEG_PARAM_REG(2u), SEG_REF_FRAME), "seg2.ref-frame" },
      { FIELD(VDPU981_SEG_PARAM_REG(2u), SEG_LF_DELTA0), "seg2.lf-delta0" },
      { FIELD(VDPU981_SEG_PARAM_REG(2u), SEG16_LF_LEVEL_U), "seg2.lf-level-u" },
      { FIELD(VDPU981_SEG_PARAM_REG(3u), SEG_QUANT), "seg3.quant" },
      { FIELD(VDPU981_SEG_PARAM_REG(3u), SEG_LF_LEVEL), "seg3.lf-level" },
      { FIELD(VDPU981_SEG_PARAM_REG(3u), SEG_SKIP), "seg3.skip" },
      { FIELD(VDPU981_SEG_PARAM_REG(3u), SEG_REF_FRAME), "seg3.ref-frame" },
      { FIELD(VDPU981_SEG_PARAM_REG(3u), SEG_LF_DELTA0), "seg3.lf-delta0" },
      { FIELD(VDPU981_SEG_PARAM_REG(3u), SEG17_LF_LEVEL_V), "seg3.lf-level-v" },
      { FIELD(VDPU981_SEG_PARAM_REG(4u), SEG_QUANT), "seg4.quant" },
      { FIELD(VDPU981_SEG_PARAM_REG(4u), SEG_LF_LEVEL), "seg4.lf-level" },
      { FIELD(VDPU981_SEG_PARAM_REG(4u), SEG_SKIP), "seg4.skip" },
      { FIELD(VDPU981_SEG_PARAM_REG(4u), SEG_REF_FRAME), "seg4.ref-frame" },
      { FIELD(VDPU981_SEG_PARAM_REG(4u), SEG_LF_DELTA0), "seg4.lf-delta0" },
      { FIELD(VDPU981_SEG_PARAM_REG(4u), LR_KIND), "lr.kind" },
      { FIELD(VDPU981_SEG_PARAM_REG(5u), SEG_QUANT), "seg5.quant" },
      { FIELD(VDPU981_SEG_PARAM_REG(5u), SEG_LF_LEVEL), "seg5.lf-level" },
      { FIELD(VDPU981_SEG_PARAM_REG(5u), SEG_SKIP), "seg5.skip" },
      { FIELD(VDPU981_SEG_PARAM_REG(5u), SEG_REF_FRAME), "seg5.ref-frame" },
      { FIELD(VDPU981_SEG_PARAM_REG(5u), SEG_LF_DELTA0), "seg5.lf-delta0" },
      { FIELD(VDPU981_SEG_PARAM_REG(5u), LR_UNIT), "lr.unit" },
      { FIELD(VDPU981_SEG_PARAM_REG(6u), SEG_QUANT), "seg6.quant" },
      { FIELD(VDPU981_SEG_PARAM_REG(6u), SEG_LF_LEVEL), "seg6.lf-level" },
      { FIELD(VDPU981_SEG_PARAM_REG(6u), SEG_SKIP), "seg6.skip" },
      { FIELD(VDPU981_SEG_PARAM_REG(6u), SEG_REF_FRAME), "seg6.ref-frame" },
      { FIELD(VDPU981_SEG_PARAM_REG(6u), SEG_LF_DELTA0), "seg6.lf-delta0" },
      { FIELD(VDPU981_SEG_PARAM_REG(6u), SKIP_REF0), "skip.ref0" },
      { FIELD(VDPU981_SEG_PARAM_REG(7u), SEG_QUANT), "seg7.quant" },
      { FIELD(VDPU981_SEG_PARAM_REG(7u), SEG_LF_LEVEL), "seg7.lf-level" },
      { FIELD(VDPU981_SEG_PARAM_REG(7u), SEG_SKIP), "seg7.skip" },
      { FIELD(VDPU981_SEG_PARAM_REG(7u), SEG_REF_FRAME), "seg7.ref-frame" },
      { FIELD(VDPU981_SEG_PARAM_REG(7u), SEG_LF_DELTA0), "seg7.lf-delta0" },
      { FIELD(VDPU981_SEG_PARAM_REG(7u), SKIP_REF1), "skip.ref1" },
      /* 分段：八个段的差值各一组字段，投影 1 的七个偏移在段 0～6 上，投影 2 的 last 偏移在段 7 上。 */
      { FIELD(VDPU981_SEG_DELTA_REG(0u), SEG_LF_DELTA1), "seg0.lf-delta1" },
      { FIELD(VDPU981_SEG_DELTA_REG(0u), SEG_LF_DELTA2), "seg0.lf-delta2" },
      { FIELD(VDPU981_SEG_DELTA_REG(0u), SEG_LF_DELTA3), "seg0.lf-delta3" },
      { FIELD(VDPU981_SEG_DELTA_REG(0u), SEG_GLOBAL_MV), "seg0.global-mv" },
      { FIELD(VDPU981_SEG_DELTA_REG(0u), MF1_OFFSET), "seg0.mf1-offset" },
      { FIELD(VDPU981_SEG_DELTA_REG(1u), SEG_LF_DELTA1), "seg1.lf-delta1" },
      { FIELD(VDPU981_SEG_DELTA_REG(1u), SEG_LF_DELTA2), "seg1.lf-delta2" },
      { FIELD(VDPU981_SEG_DELTA_REG(1u), SEG_LF_DELTA3), "seg1.lf-delta3" },
      { FIELD(VDPU981_SEG_DELTA_REG(1u), SEG_GLOBAL_MV), "seg1.global-mv" },
      { FIELD(VDPU981_SEG_DELTA_REG(1u), MF1_OFFSET), "seg1.mf1-offset" },
      { FIELD(VDPU981_SEG_DELTA_REG(2u), SEG_LF_DELTA1), "seg2.lf-delta1" },
      { FIELD(VDPU981_SEG_DELTA_REG(2u), SEG_LF_DELTA2), "seg2.lf-delta2" },
      { FIELD(VDPU981_SEG_DELTA_REG(2u), SEG_LF_DELTA3), "seg2.lf-delta3" },
      { FIELD(VDPU981_SEG_DELTA_REG(2u), SEG_GLOBAL_MV), "seg2.global-mv" },
      { FIELD(VDPU981_SEG_DELTA_REG(2u), MF1_OFFSET), "seg2.mf1-offset" },
      { FIELD(VDPU981_SEG_DELTA_REG(3u), SEG_LF_DELTA1), "seg3.lf-delta1" },
      { FIELD(VDPU981_SEG_DELTA_REG(3u), SEG_LF_DELTA2), "seg3.lf-delta2" },
      { FIELD(VDPU981_SEG_DELTA_REG(3u), SEG_LF_DELTA3), "seg3.lf-delta3" },
      { FIELD(VDPU981_SEG_DELTA_REG(3u), SEG_GLOBAL_MV), "seg3.global-mv" },
      { FIELD(VDPU981_SEG_DELTA_REG(3u), MF1_OFFSET), "seg3.mf1-offset" },
      { FIELD(VDPU981_SEG_DELTA_REG(4u), SEG_LF_DELTA1), "seg4.lf-delta1" },
      { FIELD(VDPU981_SEG_DELTA_REG(4u), SEG_LF_DELTA2), "seg4.lf-delta2" },
      { FIELD(VDPU981_SEG_DELTA_REG(4u), SEG_LF_DELTA3), "seg4.lf-delta3" },
      { FIELD(VDPU981_SEG_DELTA_REG(4u), SEG_GLOBAL_MV), "seg4.global-mv" },
      { FIELD(VDPU981_SEG_DELTA_REG(4u), MF1_OFFSET), "seg4.mf1-offset" },
      { FIELD(VDPU981_SEG_DELTA_REG(5u), SEG_LF_DELTA1), "seg5.lf-delta1" },
      { FIELD(VDPU981_SEG_DELTA_REG(5u), SEG_LF_DELTA2), "seg5.lf-delta2" },
      { FIELD(VDPU981_SEG_DELTA_REG(5u), SEG_LF_DELTA3), "seg5.lf-delta3" },
      { FIELD(VDPU981_SEG_DELTA_REG(5u), SEG_GLOBAL_MV), "seg5.global-mv" },
      { FIELD(VDPU981_SEG_DELTA_REG(5u), MF1_OFFSET), "seg5.mf1-offset" },
      { FIELD(VDPU981_SEG_DELTA_REG(6u), SEG_LF_DELTA1), "seg6.lf-delta1" },
      { FIELD(VDPU981_SEG_DELTA_REG(6u), SEG_LF_DELTA2), "seg6.lf-delta2" },
      { FIELD(VDPU981_SEG_DELTA_REG(6u), SEG_LF_DELTA3), "seg6.lf-delta3" },
      { FIELD(VDPU981_SEG_DELTA_REG(6u), SEG_GLOBAL_MV), "seg6.global-mv" },
      { FIELD(VDPU981_SEG_DELTA_REG(6u), MF1_OFFSET), "seg6.mf1-offset" },
      { FIELD(VDPU981_SEG_DELTA_REG(7u), SEG_LF_DELTA1), "seg7.lf-delta1" },
      { FIELD(VDPU981_SEG_DELTA_REG(7u), SEG_LF_DELTA2), "seg7.lf-delta2" },
      { FIELD(VDPU981_SEG_DELTA_REG(7u), SEG_LF_DELTA3), "seg7.lf-delta3" },
      { FIELD(VDPU981_SEG_DELTA_REG(7u), SEG_GLOBAL_MV), "seg7.global-mv" },
      { FIELD(VDPU981_SEG_DELTA_REG(7u), MF2_LAST), "seg7.mf2-last" },
      /* 分段：当前帧最后使用的段号。 */
      { FIELD(VDPU981_REG_LAST_ACTIVE_SEG, LAST_ACTIVE_SEG), "seg.last-active" },
      /* 环路滤波的调整与锐度。 */
      { FIELD(VDPU981_REG_LF_ADJ, LF_REF_ADJ_5), "lf.ref-adj-5" },
      { FIELD(VDPU981_REG_LF_ADJ, LF_REF_ADJ_4), "lf.ref-adj-4" },
      { FIELD(VDPU981_REG_LF_ADJ, LF_MODE_ADJ_1), "lf.mode-adj-1" },
      { FIELD(VDPU981_REG_LF_ADJ, LF_MODE_ADJ_0), "lf.mode-adj-0" },
      { FIELD(VDPU981_REG_LF_ADJ, LF_SHARPNESS), "lf.sharpness" },
      { FIELD(VDPU981_REG_LF_ADJ_REF0123, LF_REF_ADJ_3), "lf.ref-adj-3" },
      { FIELD(VDPU981_REG_LF_ADJ_REF0123, LF_REF_ADJ_2), "lf.ref-adj-2" },
      { FIELD(VDPU981_REG_LF_ADJ_REF0123, LF_REF_ADJ_1), "lf.ref-adj-1" },
      { FIELD(VDPU981_REG_LF_ADJ_REF0123, LF_REF_ADJ_0), "lf.ref-adj-0" },
      { FIELD(VDPU981_REG(49), LF_REF_ADJ_6), "lf.ref-adj-6" },
      { FIELD(VDPU981_REG(49), LF_REF_ADJ_7), "lf.ref-adj-7" },
      /* CDEF 与胶片颗粒。 */
      { FIELD(VDPU981_REG_CDEF_GRAIN, CDEF_DAMPING), "cdef.damping" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, CDEF_BITS), "cdef.bits" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, GRAIN_APPLY), "grain.apply" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, GRAIN_Y_POINTS), "grain.y-points" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, GRAIN_CB_POINTS), "grain.cb-points" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, GRAIN_CR_POINTS), "grain.cr-points" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, GRAIN_OVERLAP), "grain.overlap" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, GRAIN_CLIP), "grain.clip" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, GRAIN_SCALING_FROM_LUMA), "grain.scaling-from-luma" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, GRAIN_SEED), "grain.seed" },
      { FIELD(VDPU981_REG_CDEF_GRAIN, GRAIN_BLACK_WHITE), "grain.black-white" },
      { FIELD(VDPU981_REG_GRAIN_CB, GRAIN_CB_OFFSET), "grain.cb-offset" },
      { FIELD(VDPU981_REG_GRAIN_CB, GRAIN_CB_LUMA_MULT), "grain.cb-luma-mult" },
      { FIELD(VDPU981_REG_GRAIN_CB, GRAIN_CB_MULT), "grain.cb-mult" },
      { FIELD(VDPU981_REG_GRAIN_CR, GRAIN_CR_OFFSET), "grain.cr-offset" },
      { FIELD(VDPU981_REG_GRAIN_CR, GRAIN_CR_LUMA_MULT), "grain.cr-luma-mult" },
      { FIELD(VDPU981_REG_GRAIN_CR, GRAIN_CR_MULT), "grain.cr-mult" },
      /* 位深、超分辨率与缩放。 */
      { FIELD(VDPU981_REG_SCALING, SCALING_SHIFT), "scaling.shift" },
      { FIELD(VDPU981_REG_SCALING, SUPERRES_WIDTH), "scaling.superres-width" },
      { FIELD(VDPU981_REG_FRAME_REFS, SIGN_BIAS_REF4), "refs.sign-bias-4" },
      { FIELD(VDPU981_REG_FRAME_REFS, SIGN_BIAS_REF5), "refs.sign-bias-5" },
      { FIELD(VDPU981_REG_FRAME_REFS, SIGN_BIAS_REF6), "refs.sign-bias-6" },
      { FIELD(VDPU981_REG_FRAME_REFS, MF1_KIND), "refs.mf1-kind" },
      { FIELD(VDPU981_REG_FRAME_REFS, MF2_KIND), "refs.mf2-kind" },
      { FIELD(VDPU981_REG_FRAME_REFS, MF3_KIND), "refs.mf3-kind" },
      { FIELD(VDPU981_REG_FRAME_REFS, SCALE_DENOM_MINUS9), "refs.scale-denom" },
      { FIELD(VDPU981_REG_FRAME_REFS, CONTEXT_TILE), "refs.context-tile" },
      { FIELD(VDPU981_REG_SR_STEP, SR_CHROMA_STEP), "superres.chroma-step" },
      { FIELD(VDPU981_REG_SR_STEP, SR_LUMA_STEP), "superres.luma-step" },
      { FIELD(VDPU981_REG_SR_INIT, SR_CHROMA_INIT), "superres.chroma-init" },
      { FIELD(VDPU981_REG_SR_INIT, SR_LUMA_INIT), "superres.luma-init" },
      { FIELD(VDPU981_REG_SR_STEP_INV, SR_CHROMA_STEP_INV), "superres.chroma-step-inv" },
      { FIELD(VDPU981_REG_SR_STEP_INV, SR_LUMA_STEP_INV), "superres.luma-step-inv" },
      /* CDEF 的强度。 */
      { FIELD(VDPU981_REG_CDEF_SEC, CDEF_CHROMA_SEC), "cdef.chroma-sec" },
      { FIELD(VDPU981_REG_CDEF_SEC, CDEF_LUMA_SEC), "cdef.luma-sec" },
      { FIELD(VDPU981_REG_CDEF_LUMA_PRI, CDEF_LUMA_PRI), "cdef.luma-pri" },
      { FIELD(VDPU981_REG_CDEF_CHROMA_PRI, CDEF_CHROMA_PRI), "cdef.chroma-pri" },
      /* 参考帧的尺寸与缩放。 */
      { FIELD(VDPU981_REF_DIM_REG(0u), REF_HEIGHT), "ref0.height" },
      { FIELD(VDPU981_REF_DIM_REG(0u), REF_WIDTH), "ref0.width" },
      { FIELD(VDPU981_REF_DIM_REG(1u), REF_HEIGHT), "ref1.height" },
      { FIELD(VDPU981_REF_DIM_REG(1u), REF_WIDTH), "ref1.width" },
      { FIELD(VDPU981_REF_DIM_REG(2u), REF_HEIGHT), "ref2.height" },
      { FIELD(VDPU981_REF_DIM_REG(2u), REF_WIDTH), "ref2.width" },
      { FIELD(VDPU981_REF_DIM_REG(3u), REF_HEIGHT), "ref3.height" },
      { FIELD(VDPU981_REF_DIM_REG(3u), REF_WIDTH), "ref3.width" },
      { FIELD(VDPU981_REF_DIM_REG(4u), REF_HEIGHT), "ref4.height" },
      { FIELD(VDPU981_REF_DIM_REG(4u), REF_WIDTH), "ref4.width" },
      { FIELD(VDPU981_REF_DIM_REG(5u), REF_HEIGHT), "ref5.height" },
      { FIELD(VDPU981_REF_DIM_REG(5u), REF_WIDTH), "ref5.width" },
      { FIELD(VDPU981_REF_DIM_REG(6u), REF_HEIGHT), "ref6.height" },
      { FIELD(VDPU981_REF_DIM_REG(6u), REF_WIDTH), "ref6.width" },
      { FIELD(VDPU981_REF_SCALE_REG(0u), REF_VER_SCALE), "ref0.ver-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(0u), REF_HOR_SCALE), "ref0.hor-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(1u), REF_VER_SCALE), "ref1.ver-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(1u), REF_HOR_SCALE), "ref1.hor-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(2u), REF_VER_SCALE), "ref2.ver-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(2u), REF_HOR_SCALE), "ref2.hor-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(3u), REF_VER_SCALE), "ref3.ver-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(3u), REF_HOR_SCALE), "ref3.hor-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(4u), REF_VER_SCALE), "ref4.ver-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(4u), REF_HOR_SCALE), "ref4.hor-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(5u), REF_VER_SCALE), "ref5.ver-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(5u), REF_HOR_SCALE), "ref5.hor-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(6u), REF_VER_SCALE), "ref6.ver-scale" },
      { FIELD(VDPU981_REF_SCALE_REG(6u), REF_HOR_SCALE), "ref6.hor-scale" },
      /* 参考的符号与复合预测。 */
      { FIELD(VDPU981_REG_COMP_VAR, COMP_VAR_REF0), "comp.var-ref0" },
      { FIELD(VDPU981_REG_COMP_VAR, COMP_VAR_REF1), "comp.var-ref1" },
      { FIELD(VDPU981_REG_SIGN_BIAS_LO, SIGN_BIAS_REF0), "refs.sign-bias-0" },
      { FIELD(VDPU981_REG_SIGN_BIAS_LO, SIGN_BIAS_REF1), "refs.sign-bias-1" },
      { FIELD(VDPU981_REG_SIGN_BIAS_LO, SIGN_BIAS_REF2), "refs.sign-bias-2" },
      { FIELD(VDPU981_REG_SIGN_BIAS_LO, SIGN_BIAS_REF3), "refs.sign-bias-3" },
      /* 运动矢量投影与全局运动的方式。 */
      { FIELD(VDPU981_REG_MV_MODE, TEMPORAL_REF0), "mv.temporal-0" },
      { FIELD(VDPU981_REG_MV_MODE, TEMPORAL_REF1), "mv.temporal-1" },
      { FIELD(VDPU981_REG_MV_MODE, TEMPORAL_REF2), "mv.temporal-2" },
      { FIELD(VDPU981_REG_MV_MODE, TEMPORAL_REF3), "mv.temporal-3" },
      { FIELD(VDPU981_REG_MV_MODE, CONTEXT_UPDATE), "tile.context-update" },
      { FIELD(VDPU981_REG_MV_MODE, TILE_SB_OFFSET), "tile.sb-offset" },
      { FIELD(VDPU981_REG_MV_MODE, TILE_COL), "tile.col" },
      { FIELD(VDPU981_REG_MV_MODE, TILE_SIZE_MAG), "tile.size-mag" },
      { FIELD(VDPU981_REG(47), MF2_LAST2), "mv.mf2-last2" },
      { FIELD(VDPU981_REG(47), MF2_LAST3), "mv.mf2-last3" },
      { FIELD(VDPU981_REG(47), MF2_GOLDEN), "mv.mf2-golden" },
      { FIELD(VDPU981_REG(48), MF2_BWDREF), "mv.mf2-bwdref" },
      { FIELD(VDPU981_REG(48), MF2_ALTREF2), "mv.mf2-altref2" },
      { FIELD(VDPU981_REG(48), MF2_ALTREF), "mv.mf2-altref" },
      /* 投影 3 与全局运动方式：七个参考各一组，寄存器 184～188 与 257、262。 */
      { FIELD(VDPU981_REG_MV_LAST, CUR_ROFFSET), "mv.last.cur-roffset" },
      { FIELD(VDPU981_REG_MV_LAST, CUR_OFFSET), "mv.last.cur-offset" },
      { FIELD(VDPU981_REG_MV_LAST, MF3_OFFSET), "mv.last.mf3-offset" },
      { FIELD(VDPU981_REG_MV_LAST, GM_MODE), "mv.last.gm-mode" },
      { FIELD(VDPU981_REG_MV_LAST2, CUR_ROFFSET), "mv.last2.cur-roffset" },
      { FIELD(VDPU981_REG_MV_LAST2, CUR_OFFSET), "mv.last2.cur-offset" },
      { FIELD(VDPU981_REG_MV_LAST2, MF3_OFFSET), "mv.last2.mf3-offset" },
      { FIELD(VDPU981_REG_MV_LAST2, GM_MODE), "mv.last2.gm-mode" },
      { FIELD(VDPU981_REG_MV_LAST3, CUR_ROFFSET), "mv.last3.cur-roffset" },
      { FIELD(VDPU981_REG_MV_LAST3, CUR_OFFSET), "mv.last3.cur-offset" },
      { FIELD(VDPU981_REG_MV_LAST3, MF3_OFFSET), "mv.last3.mf3-offset" },
      { FIELD(VDPU981_REG_MV_LAST3, GM_MODE), "mv.last3.gm-mode" },
      { FIELD(VDPU981_REG_MV_GOLDEN, CUR_ROFFSET), "mv.golden.cur-roffset" },
      { FIELD(VDPU981_REG_MV_GOLDEN, CUR_OFFSET), "mv.golden.cur-offset" },
      { FIELD(VDPU981_REG_MV_GOLDEN, MF3_OFFSET), "mv.golden.mf3-offset" },
      { FIELD(VDPU981_REG_MV_GOLDEN, GM_MODE), "mv.golden.gm-mode" },
      { FIELD(VDPU981_REG_MV_BWDREF, CUR_ROFFSET), "mv.bwdref.cur-roffset" },
      { FIELD(VDPU981_REG_MV_BWDREF, CUR_OFFSET), "mv.bwdref.cur-offset" },
      { FIELD(VDPU981_REG_MV_BWDREF, MF3_OFFSET), "mv.bwdref.mf3-offset" },
      { FIELD(VDPU981_REG_MV_BWDREF, GM_MODE), "mv.bwdref.gm-mode" },
      { FIELD(VDPU981_REG_MV_ALTREF2, CUR_ROFFSET), "mv.altref2.cur-roffset" },
      { FIELD(VDPU981_REG_MV_ALTREF2, CUR_OFFSET), "mv.altref2.cur-offset" },
      { FIELD(VDPU981_REG_MV_ALTREF2, MF3_OFFSET), "mv.altref2.mf3-offset" },
      { FIELD(VDPU981_REG_MV_ALTREF2, GM_MODE), "mv.altref2.gm-mode" },
      { FIELD(VDPU981_REG_MV_ALTREF, CUR_ROFFSET), "mv.altref.cur-roffset" },
      { FIELD(VDPU981_REG_MV_ALTREF, CUR_OFFSET), "mv.altref.cur-offset" },
      { FIELD(VDPU981_REG_MV_ALTREF, MF3_OFFSET), "mv.altref.mf3-offset" },
      { FIELD(VDPU981_REG_MV_ALTREF, GM_MODE), "mv.altref.gm-mode" },
      /* tile。 */
      { FIELD(VDPU981_REG_TILE, TILE_TRANSPOSE), "tile.transpose" },
      { FIELD(VDPU981_REG_TILE, TILE_ENABLE), "tile.enable" },
      { FIELD(VDPU981_REG_TILE, TILE_FULL_WIDTH), "tile.full-width" },
      { FIELD(VDPU981_REG_TILE, TILE_ROWS), "tile.rows" },
      { FIELD(VDPU981_REG_TILE, TILE_COLS), "tile.cols" },
      { FIELD(VDPU981_REG_TILE, TILE_START_X), "tile.start-x" },
      { FIELD(VDPU981_REG_CB_LAYOUT, TILE_WIDTH), "tile.width" },
      { FIELD(VDPU981_REG_STREAM_BUF_LEN, STREAM_BUF_LEN), "stream.buf-len" },
      { FIELD(VDPU981_REG_STREAM_START, STREAM_START), "stream.start" },
      /* 后处理器。 */
      { FIELD(VDPU981_REG_PP_CTRL, PP_ENABLE), "pp.enable" },
      { FIELD(VDPU981_REG_PP_CTRL, PP_DOWN_LEVEL), "pp.down-level" },
      { FIELD(VDPU981_REG_PP_CTRL, PP_UP_LEVEL), "pp.up-level" },
      { FIELD(VDPU981_REG_PP_CTRL, PP_CROP), "pp.crop" },
      { FIELD(VDPU981_REG_PP_CTRL, PP_FORMAT_CUSTOM1), "pp.format-custom1" },
      { FIELD(VDPU981_REG_PP_CTRL, PP_FORMAT_P010), "pp.format-p010" },
      { FIELD(VDPU981_REG_PP_CTRL, PP_ABLEND_CROP), "pp.ablend-crop" },
      { FIELD(VDPU981_REG_PP_CTRL, PP_DITHER), "pp.dither" },
      { FIELD(VDPU981_REG_PP_CTRL, PP_BLEND), "pp.blend" },
      { FIELD(VDPU981_REG_PP_OUT, PP_OUT_ENABLE), "pp.out-enable" },
      { FIELD(VDPU981_REG_PP_OUT, PP_CR_FIRST), "pp.cr-first" },
      { FIELD(VDPU981_REG_PP_OUT, PP_OUT_MODE), "pp.out-mode" },
      { FIELD(VDPU981_REG_PP_OUT, PP_OUT_TILE), "pp.out-tile" },
      { FIELD(VDPU981_REG_PP_OUT, PP_STATUS), "pp.status" },
      { FIELD(VDPU981_REG_PP_OUT, PP_IN_BLK), "pp.in-blk" },
      { FIELD(VDPU981_REG_PP_OUT, PP_OUT_P010), "pp.out-p010" },
      { FIELD(VDPU981_REG_PP_OUT, PP_OUT_RGB), "pp.out-rgb" },
      { FIELD(VDPU981_REG_PP_OUT, PP_RGB_MAX), "pp.rgb-max" },
      { FIELD(VDPU981_REG_PP_OUT, PP_RGB_PLANAR), "pp.rgb-planar" },
      { FIELD(VDPU981_REG_PP_FORMAT, PP_HRATIO), "pp.hratio" },
      { FIELD(VDPU981_REG_PP_FORMAT, PP_OUT_FORMAT), "pp.out-format" },
      { FIELD(VDPU981_REG_PP_FORMAT, PP_VER_SCALE_MODE), "pp.ver-scale-mode" },
      { FIELD(VDPU981_REG_PP_FORMAT, PP_HOR_SCALE_MODE), "pp.hor-scale-mode" },
      { FIELD(VDPU981_REG_PP_FORMAT, PP_IN_FORMAT), "pp.in-format" },
      { FIELD(VDPU981_REG_PP_STRIDE, PP_C_STRIDE), "pp.c-stride" },
      { FIELD(VDPU981_REG_PP_STRIDE, PP_Y_STRIDE), "pp.y-stride" },
      { FIELD(VDPU981_REG_PP_IN_DIM, PP_IN_HEIGHT), "pp.in-height" },
      { FIELD(VDPU981_REG_PP_IN_DIM, PP_IN_WIDTH), "pp.in-width" },
      { FIELD(VDPU981_REG_PP_OUT_DIM, PP_OUT_HEIGHT), "pp.out-height" },
      { FIELD(VDPU981_REG_PP_OUT_DIM, PP_OUT_WIDTH), "pp.out-width" },
      { FIELD(VDPU981_REG_PP_DUP, PP1_DUP_VER), "pp.pp1-dup-ver" },
      { FIELD(VDPU981_REG_PP_DUP, PP1_DUP_HOR), "pp.pp1-dup-hor" },
      { FIELD(VDPU981_REG_PP_DUP, PP0_DUP_VER), "pp.pp0-dup-ver" },
      { FIELD(VDPU981_REG_PP_DUP, PP0_DUP_HOR), "pp.pp0-dup-hor" },
      /* 自适应滤波与超时。 */
      { FIELD(VDPU981_REG_APF, APF_THRESHOLD), "apf.threshold" },
      { FIELD(VDPU981_REG_APF, APF_SINGLE), "apf.single" },
      { FIELD(VDPU981_REG_APF, APF_OFF), "apf.off" },
      { FIELD(VDPU981_REG_TIMEOUT_EXT, TIMEOUT_EXT_CYCLES), "timeout.ext-cycles" },
      { FIELD(VDPU981_REG_TIMEOUT_EXT, TIMEOUT_EXT_OVERRIDE), "timeout.ext-override" },
      { FIELD(VDPU981_REG_TIMEOUT, TIMEOUT_CYCLES), "timeout.cycles" },
      { FIELD(VDPU981_REG_TIMEOUT, TIMEOUT_OVERRIDE), "timeout.override" },
   };
   uint32_t I;
   uint32_t J;

   for (I = 0u; I < sizeof(fields) / sizeof(fields[0]); I++) {
      CHECK(fields[I].Width >= 1u && fields[I].Width <= 32u,
            "%s: width %u", fields[I].Name, fields[I].Width);
      CHECK(fields[I].Shift + fields[I].Width <= 32u,
            "%s: shift %u + width %u overflows", fields[I].Name,
            fields[I].Shift, fields[I].Width);

      for (J = 0u; J < I; J++) {
         uint32_t EndI = fields[I].Shift + fields[I].Width;
         uint32_t EndJ = fields[J].Shift + fields[J].Width;

         if (fields[I].Reg != fields[J].Reg)
            continue;
         CHECK(fields[I].Shift >= EndJ || EndI <= fields[J].Shift,
               "%s overlaps %s on register 0x%x", fields[I].Name,
               fields[J].Name, fields[I].Reg);
      }
   }
}

/* 字段的拼接：值落在字段的位上，宽度不足时截掉高位。 */
static void
test_pack (void)
{
   /* 解码方式取 17，与格式号 17 同号。 */
   CHECK(VDPU981_CODEC_AV1 == 17u, "codec constant is %u", VDPU981_CODEC_AV1);
   CHECK(VDPU981_CODEC_AV1 == VCODEC_WTAB_FMT_AV1,
         "codec %u vs format %u", VDPU981_CODEC_AV1, VCODEC_WTAB_FMT_AV1);
   CHECK(VDPU981_PACK(VDPU981_CODEC_AV1, VDPU981_MODE_CODEC_SHIFT,
                      VDPU981_MODE_CODEC_WIDTH) == 0x88000000u,
         "codec 17 packs to 0x%x",
         VDPU981_PACK(VDPU981_CODEC_AV1, VDPU981_MODE_CODEC_SHIFT,
                      VDPU981_MODE_CODEC_WIDTH));

   /* 8 位与 10 位：两个位深字段都写 minus8，SDK 的 12 位取 4 放不进两位。 */
   CHECK(VDPU981_PACK(0u, VDPU981_DEPTH_LUMA_MINUS8_SHIFT,
                      VDPU981_DEPTH_LUMA_MINUS8_WIDTH) == 0u, "8-bit luma");
   CHECK(VDPU981_PACK(2u, VDPU981_DEPTH_LUMA_MINUS8_SHIFT,
                      VDPU981_DEPTH_LUMA_MINUS8_WIDTH) == 0x0080u, "10-bit luma");
   CHECK(VDPU981_PACK(4u, VDPU981_DEPTH_LUMA_MINUS8_SHIFT,
                      VDPU981_DEPTH_LUMA_MINUS8_WIDTH) == 0u,
         "12-bit luma is truncated");

   /* 基础量化指数取两端 0 与 255。 */
   CHECK(VDPU981_PACK(0u, VDPU981_BASE_QINDEX_SHIFT,
                      VDPU981_BASE_QINDEX_WIDTH) == 0u, "qindex 0");
   CHECK(VDPU981_PACK(255u, VDPU981_BASE_QINDEX_SHIFT,
                      VDPU981_BASE_QINDEX_WIDTH) == 0x0000FF00u, "qindex 255");

   /* 每个段的量化指数取两端，段号 0～7 的寄存器各不同。 */
   CHECK(VDPU981_PACK(255u, VDPU981_SEG_QUANT_SHIFT,
                      VDPU981_SEG_QUANT_WIDTH) == 0x000000FFu, "seg quant 255");
   CHECK(VDPU981_PACK(0u, VDPU981_SEG_QUANT_SHIFT,
                      VDPU981_SEG_QUANT_WIDTH) == 0u, "seg quant 0");

   /* 量化矩阵级取 SDK 的“不用”值 0xFF 与最大有效值 15 两个端点。 */
   CHECK(VDPU981_PACK(15u, VDPU981_QM_LEVEL_Y_SHIFT,
                      VDPU981_QM_LEVEL_Y_WIDTH) == 0x78000000u, "qm y 15");
   CHECK(VDPU981_PACK(0xFFu, VDPU981_QM_LEVEL_Y_SHIFT,
                      VDPU981_QM_LEVEL_Y_WIDTH) == 0x78000000u,
         "qm y 0xff truncated to 15");
   CHECK(VDPU981_PACK(15u, VDPU981_QM_LEVEL_U_SHIFT,
                      VDPU981_QM_LEVEL_U_WIDTH) == 0x78000000u, "qm u 15");
   CHECK(VDPU981_PACK(15u, VDPU981_QM_LEVEL_V_SHIFT,
                      VDPU981_QM_LEVEL_V_WIDTH) == 0x0003C000u, "qm v 15");

   /* 最后使用的段号取 0～7，三位。 */
   CHECK(VDPU981_PACK(7u, VDPU981_LAST_ACTIVE_SEG_SHIFT,
                      VDPU981_LAST_ACTIVE_SEG_WIDTH) == 0x000E0000u,
         "last active seg 7");

   /* 码流起始位取 0 与 127，七位。 */
   CHECK(VDPU981_PACK(0u, VDPU981_STREAM_START_BIT_SHIFT,
                      VDPU981_STREAM_START_BIT_WIDTH) == 0u, "start bit 0");
   CHECK(VDPU981_PACK(127u, VDPU981_STREAM_START_BIT_SHIFT,
                      VDPU981_STREAM_START_BIT_WIDTH) == 0xFE000000u,
         "start bit 127");

   /* 码流长度是整寄存器宽，取 0 与 0xFFFFFFFF。 */
   CHECK(VDPU981_PACK(0u, VDPU981_STREAM_LEN_SHIFT,
                      VDPU981_STREAM_LEN_WIDTH) == 0u, "stream len 0");
   CHECK(VDPU981_PACK(0xFFFFFFFFu, VDPU981_STREAM_LEN_SHIFT,
                      VDPU981_STREAM_LEN_WIDTH) == 0xFFFFFFFFu,
         "stream len all ones");

   /* SDK 的差值分辨率与 delta q 的端点 0～3，两位。 */
   CHECK(VDPU981_PACK(3u, VDPU981_DELTA_Q_RES_LOG_SHIFT,
                      VDPU981_DELTA_Q_RES_LOG_WIDTH) == 0x00000006u,
         "delta q res 3");
   CHECK(VDPU981_PACK(3u, VDPU981_DELTA_LF_RES_LOG_SHIFT,
                      VDPU981_DELTA_LF_RES_LOG_WIDTH) == 0x01800000u,
         "delta lf res 3");

   /* SDK 的插值滤波与变换方式取两端。 */
   CHECK(VDPU981_PACK(4u, VDPU981_INTERP_FILTER_SHIFT,
                      VDPU981_INTERP_FILTER_WIDTH) == 0x00000400u,
         "interp filter 4");
   CHECK(VDPU981_PACK(3u, VDPU981_TRANSFORM_MODE_SHIFT,
                      VDPU981_TRANSFORM_MODE_WIDTH) == 0x18000000u,
         "transform mode 3");

   /* 最大与最小块尺寸取三位两端 0 与 7；块尺寸从 4×4 到 128×128。 */
   CHECK(VDPU981_PACK(7u, VDPU981_MAX_CB_SIZE_SHIFT,
                      VDPU981_MAX_CB_SIZE_WIDTH) == 0x00001C00u,
         "max cb size 7");
   CHECK(VDPU981_PACK(0u, VDPU981_MIN_CB_SIZE_SHIFT,
                      VDPU981_MIN_CB_SIZE_WIDTH) == 0u, "min cb size 0");

   /* 环路滤波的锐度取 0～7，参考调整取 0 与 63。 */
   CHECK(VDPU981_PACK(7u, VDPU981_LF_SHARPNESS_SHIFT,
                      VDPU981_LF_SHARPNESS_WIDTH) == 0x70000000u,
         "lf sharpness 7");
   CHECK(VDPU981_PACK(63u, VDPU981_LF_REF_ADJ_0_SHIFT,
                      VDPU981_LF_REF_ADJ_0_WIDTH) == 0x07E00000u,
         "lf ref adj 63");
}

/* 后半几个字段的拼接：每组取边界值，核对落在字段的位上、宽度不足时截掉高位。 */
static void
test_pack_second_half (void)
{
   /* CDEF 的阻尼与强度组数各两位，最大 3。 */
   CHECK(VDPU981_PACK(3u, VDPU981_CDEF_DAMPING_SHIFT,
                      VDPU981_CDEF_DAMPING_WIDTH) == 0x00000018u,
         "cdef damping 3");
   CHECK(VDPU981_PACK(3u, VDPU981_CDEF_BITS_SHIFT,
                      VDPU981_CDEF_BITS_WIDTH) == 0x00000060u,
         "cdef bits 3");

   /* 颗粒：随机种子取 1 与 0xFFFF，黑白颗粒一位。 */
   CHECK(VDPU981_PACK(1u, VDPU981_GRAIN_SEED_SHIFT,
                      VDPU981_GRAIN_SEED_WIDTH) == 0x00004000u,
         "grain seed 1");
   CHECK(VDPU981_PACK(0xFFFFu, VDPU981_GRAIN_SEED_SHIFT,
                      VDPU981_GRAIN_SEED_WIDTH) == 0x3FFFC000u,
         "grain seed 0xffff");
   CHECK(VDPU981_PACK(1u, VDPU981_GRAIN_BLACK_WHITE_SHIFT,
                      VDPU981_GRAIN_BLACK_WHITE_WIDTH) == 0x40000000u,
         "grain black-white");

   /* 颗粒的色度偏移与两个乘数取三位、八位的两端。 */
   CHECK(VDPU981_PACK(0x1FFu, VDPU981_GRAIN_CB_OFFSET_SHIFT,
                      VDPU981_GRAIN_CB_OFFSET_WIDTH) == 0x000001FFu,
         "grain cb offset 0x1ff");
   CHECK(VDPU981_PACK(0xFFu, VDPU981_GRAIN_CB_LUMA_MULT_SHIFT,
                      VDPU981_GRAIN_CB_LUMA_MULT_WIDTH) == 0x0001FE00u,
         "grain cb luma mult 0xff");
   CHECK(VDPU981_PACK(0xFFu, VDPU981_GRAIN_CR_MULT_SHIFT,
                      VDPU981_GRAIN_CR_MULT_WIDTH) == 0x01FE0000u,
         "grain cr mult 0xff");

   /* 颗粒的缩放移位数取 0 与 15；超分辨率宽度是 15 位，取 1920。 */
   CHECK(VDPU981_PACK(15u, VDPU981_SCALING_SHIFT_SHIFT,
                      VDPU981_SCALING_SHIFT_WIDTH) == 0x0000000Fu,
         "scaling shift 15");
   CHECK(VDPU981_PACK(1920u, VDPU981_SUPERRES_WIDTH_SHIFT,
                      VDPU981_SUPERRES_WIDTH_WIDTH) == 0x0F000000u,
         "superres width 1920");

   /* 超分辨率的步长与初始位置各 14 位，反向步长各 16 位。 */
   CHECK(VDPU981_PACK(0x3FFFu, VDPU981_SR_LUMA_STEP_SHIFT,
                      VDPU981_SR_LUMA_STEP_WIDTH) == 0x0FFFC000u,
         "superres luma step");
   CHECK(VDPU981_PACK(0xFFFFu, VDPU981_SR_LUMA_STEP_INV_SHIFT,
                      VDPU981_SR_LUMA_STEP_INV_WIDTH) == 0xFFFF0000u,
         "superres luma step inv");

   /* 运动投影的参考类型三位，参考号从 0 起，最大 4；上下文更新的 tile 号 12 位。 */
   CHECK(VDPU981_PACK(4u, VDPU981_MF1_KIND_SHIFT,
                      VDPU981_MF1_KIND_WIDTH) == 0x00000080u, "mf1 kind 4");
   CHECK(VDPU981_PACK(0xFFFu, VDPU981_CONTEXT_TILE_SHIFT,
                      VDPU981_CONTEXT_TILE_WIDTH) == 0xFFF00000u,
         "context tile 0xfff");

   /* CDEF 的强度：次级强度各 16 位，主强度是整字。 */
   CHECK(VDPU981_PACK(0xFFFFu, VDPU981_CDEF_LUMA_SEC_SHIFT,
                      VDPU981_CDEF_LUMA_SEC_WIDTH) == 0xFFFF0000u,
         "cdef luma sec");
   CHECK(VDPU981_PACK(0xFFFFFFFFu, VDPU981_CDEF_LUMA_PRI_SHIFT,
                      VDPU981_CDEF_LUMA_PRI_WIDTH) == 0xFFFFFFFFu,
         "cdef luma pri");

   /* 环路恢复：三个平面各两位，方式与单位都取 0x3F。 */
   CHECK(VDPU981_PACK(0x3Fu, VDPU981_LR_KIND_SHIFT,
                      VDPU981_LR_KIND_WIDTH) == 0xFC000000u, "lr kind 0x3f");
   CHECK(VDPU981_PACK(0x3Fu, VDPU981_LR_UNIT_SHIFT,
                      VDPU981_LR_UNIT_WIDTH) == 0xFC000000u, "lr unit 0x3f");

   /* 参考的高与宽各 16 位，两个字段拼满整字。 */
   CHECK((VDPU981_PACK(0xFFFFu, VDPU981_REF_HEIGHT_SHIFT,
                       VDPU981_REF_HEIGHT_WIDTH) |
          VDPU981_PACK(0xFFFFu, VDPU981_REF_WIDTH_SHIFT,
                       VDPU981_REF_WIDTH_WIDTH)) == 0xFFFFFFFFu,
         "ref height and width");

   /* 参考的缩放各 16 位，放大一倍时是 16384。 */
   CHECK((VDPU981_PACK(16384u, VDPU981_REF_VER_SCALE_SHIFT,
                       VDPU981_REF_VER_SCALE_WIDTH) |
          VDPU981_PACK(16384u, VDPU981_REF_HOR_SCALE_SHIFT,
                       VDPU981_REF_HOR_SCALE_WIDTH)) == 0x40004000u,
         "ref scale 16384");

   /* 复合预测的两个参考三位；参考的符号一位。 */
   CHECK(VDPU981_PACK(7u, VDPU981_COMP_VAR_REF0_SHIFT,
                      VDPU981_COMP_VAR_REF0_WIDTH) == 0x00000038u,
         "comp var ref0 7");
   CHECK(VDPU981_PACK(7u, VDPU981_COMP_VAR_REF1_SHIFT,
                      VDPU981_COMP_VAR_REF1_WIDTH) == 0x000001C0u,
         "comp var ref1 7");
   CHECK(VDPU981_PACK(1u, VDPU981_SIGN_BIAS_REF0_SHIFT,
                      VDPU981_SIGN_BIAS_REF0_WIDTH) == 0x10000000u,
         "sign bias ref0");
   CHECK(VDPU981_PACK(1u, VDPU981_SIGN_BIAS_REF3_SHIFT,
                      VDPU981_SIGN_BIAS_REF3_WIDTH) == 0x80000000u,
         "sign bias ref3");

   /* 投影开关一位；三组偏移各九位，取最大值 0x1FF。 */
   CHECK(VDPU981_PACK(1u, VDPU981_TEMPORAL_REF0_SHIFT,
                      VDPU981_TEMPORAL_REF0_WIDTH) == 0x00000008u,
         "temporal ref0");
   CHECK(VDPU981_PACK(0x1FFu, VDPU981_MF1_OFFSET_SHIFT,
                      VDPU981_MF1_OFFSET_WIDTH) == 0x7FC00000u,
         "mf1 offset 0x1ff");
   CHECK(VDPU981_PACK(0x1FFu, VDPU981_MF2_ALTREF_SHIFT,
                      VDPU981_MF2_ALTREF_WIDTH) == 0x07FC0000u,
         "mf2 altref offset 0x1ff");
   /* 投影 2 的 last 偏移在段 7 差值寄存器的 bit22～30，九位。 */
   CHECK(VDPU981_PACK(0x1FFu, VDPU981_MF2_LAST_SHIFT,
                      VDPU981_MF2_LAST_WIDTH) == 0x7FC00000u,
         "mf2 last offset 0x1ff");
   CHECK(VDPU981_PACK(0x1FFu, VDPU981_CUR_OFFSET_SHIFT,
                      VDPU981_CUR_OFFSET_WIDTH) == 0x0003FE00u,
         "cur offset 0x1ff");
   CHECK(VDPU981_PACK(2u, VDPU981_GM_MODE_SHIFT,
                      VDPU981_GM_MODE_WIDTH) == 0x10000000u, "gm mode 2");

   /* tile：行数、列数与单个 tile 宽度取 127；起点取 255；tile 大小位数最大 3。 */
   CHECK(VDPU981_PACK(127u, VDPU981_TILE_ROWS_SHIFT,
                      VDPU981_TILE_ROWS_WIDTH) == 0x0001FC00u,
         "tile rows 127");
   CHECK(VDPU981_PACK(127u, VDPU981_TILE_COLS_SHIFT,
                      VDPU981_TILE_COLS_WIDTH) == 0x00FE0000u,
         "tile cols 127");
   CHECK(VDPU981_PACK(127u, VDPU981_TILE_WIDTH_SHIFT,
                      VDPU981_TILE_WIDTH_WIDTH) == 0x03F80000u,
         "tile width 127");
   CHECK(VDPU981_PACK(255u, VDPU981_TILE_START_X_SHIFT,
                      VDPU981_TILE_START_X_WIDTH) == 0xFF000000u,
         "tile start x 255");
   CHECK(VDPU981_PACK(3u, VDPU981_TILE_SIZE_MAG_SHIFT,
                      VDPU981_TILE_SIZE_MAG_WIDTH) == 0xC0000000u,
         "tile size mag 3");

   /* 码流缓冲的长度与起点是整字。 */
   CHECK(VDPU981_PACK(0xFFFFFFFFu, VDPU981_STREAM_BUF_LEN_SHIFT,
                      VDPU981_STREAM_BUF_LEN_WIDTH) == 0xFFFFFFFFu,
         "stream buffer len");

   /* 后处理器：开关与输出的 P010 格式各一位，输出格式五位。 */
   CHECK(VDPU981_PACK(1u, VDPU981_PP_ENABLE_SHIFT,
                      VDPU981_PP_ENABLE_WIDTH) == 0x80000000u, "pp enable");
   CHECK(VDPU981_PACK(1u, VDPU981_PP_FORMAT_P010_SHIFT,
                      VDPU981_PP_FORMAT_P010_WIDTH) == 0x02000000u,
         "pp p010 format");
   CHECK(VDPU981_PACK(3u, VDPU981_PP_OUT_FORMAT_SHIFT,
                      VDPU981_PP_OUT_FORMAT_WIDTH) == 0x000C0000u,
         "pp out format nv12");
   CHECK(VDPU981_PACK(0xFFFFu, VDPU981_PP_Y_STRIDE_SHIFT,
                      VDPU981_PP_Y_STRIDE_WIDTH) == 0xFFFF0000u,
         "pp y stride");
   CHECK(VDPU981_PACK(255u, VDPU981_PP0_DUP_HOR_SHIFT,
                      VDPU981_PP0_DUP_HOR_WIDTH) == 0xFF000000u,
         "pp dup hor 255");

   /* 自适应滤波的阈值取主线写的 8；关闭位与超时的覆盖位都是一位。 */
   CHECK(VDPU981_PACK(8u, VDPU981_APF_THRESHOLD_SHIFT,
                      VDPU981_APF_THRESHOLD_WIDTH) == 0x00000008u,
         "apf threshold 8");
   CHECK(VDPU981_PACK(0x7FFFFFFFu, VDPU981_TIMEOUT_EXT_CYCLES_SHIFT,
                      VDPU981_TIMEOUT_EXT_CYCLES_WIDTH) == 0x7FFFFFFFu,
         "timeout ext cycles");
   CHECK(VDPU981_PACK(1u, VDPU981_TIMEOUT_OVERRIDE_SHIFT,
                      VDPU981_TIMEOUT_OVERRIDE_WIDTH) == 0x80000000u,
         "timeout override");

   /* 故障用例的超时阈值写 1。 */
   CHECK(VDPU981_PACK(1u, VDPU981_TIMEOUT_CYCLES_SHIFT,
                      VDPU981_TIMEOUT_CYCLES_WIDTH) == 0x00000001u,
         "timeout cycles 1");
}

/* 段参数与段差值寄存器的换算：八个段各得一个寄存器，除段 4、5、6、7 的例外
 * 之外与段号同间距。 */
static void
test_segment_regs (void)
{
   static const uint32_t params[8] = {
      VDPU981_REG(14), VDPU981_REG(15), VDPU981_REG(16), VDPU981_REG(17),
      VDPU981_REG(18), VDPU981_REG(19), VDPU981_REG(31), VDPU981_REG(32),
   };
   uint32_t Seg;

   for (Seg = 0u; Seg < 8u; Seg++) {
      CHECK(VDPU981_SEG_PARAM_REG(Seg) == params[Seg],
            "seg %u param reg 0x%x vs 0x%x", Seg, VDPU981_SEG_PARAM_REG(Seg),
            params[Seg]);
      CHECK(VDPU981_SEG_DELTA_REG(Seg) == VDPU981_REG(20) + Seg * 4u,
            "seg %u delta reg 0x%x", Seg, VDPU981_SEG_DELTA_REG(Seg));
   }
   CHECK(VDPU981_SEG_PARAM_REG(0u) == 0x038u, "seg 0 at 0x038");
   CHECK(VDPU981_SEG_PARAM_REG(7u) == 0x080u, "seg 7 at 0x080");
   CHECK(VDPU981_SEG_DELTA_REG(7u) == 0x06Cu, "seg 7 delta at 0x06c");
}

/* 地址寄存器：45 条低半的偏移与内核的地址表逐项相同，每条的高半在低半之前 4
 * 字节。组 64～183 的偶数号是高半、奇数号是低半；后处理器的 325～328 相反。表按
 * 偏移升序，左列缓冲的五条（0x15C、0x174、0x184、0x1CC、0x1D4）主线不用，照内核
 * 的地址表列出。 */
static void
test_address_regs (void)
{
   static const struct {
      uint32_t    Lo;
      uint32_t    Hi;
      uint32_t    Expect;
      const char *Name;
   } addrs[] = {
      { VDPU981_ADDR_CUR_LUMA_LO,       VDPU981_ADDR_CUR_LUMA_HI,       0x104u, "cur luma" },
      { VDPU981_ADDR_REF_LUMA_LO(0),    VDPU981_ADDR_REF_LUMA_HI(0),    0x10Cu, "ref0 luma" },
      { VDPU981_ADDR_REF_LUMA_LO(1),    VDPU981_ADDR_REF_LUMA_HI(1),    0x114u, "ref1 luma" },
      { VDPU981_ADDR_REF_LUMA_LO(2),    VDPU981_ADDR_REF_LUMA_HI(2),    0x11Cu, "ref2 luma" },
      { VDPU981_ADDR_REF_LUMA_LO(3),    VDPU981_ADDR_REF_LUMA_HI(3),    0x124u, "ref3 luma" },
      { VDPU981_ADDR_REF_LUMA_LO(4),    VDPU981_ADDR_REF_LUMA_HI(4),    0x12Cu, "ref4 luma" },
      { VDPU981_ADDR_REF_LUMA_LO(5),    VDPU981_ADDR_REF_LUMA_HI(5),    0x134u, "ref5 luma" },
      { VDPU981_ADDR_REF_LUMA_LO(6),    VDPU981_ADDR_REF_LUMA_HI(6),    0x13Cu, "ref6 luma" },
      { VDPU981_ADDR_SEG_MAP_LO,        VDPU981_ADDR_SEG_MAP_HI,        0x144u, "segment map" },
      { VDPU981_ADDR_GLOBAL_MODEL_LO,   VDPU981_ADDR_GLOBAL_MODEL_HI,   0x14Cu, "global model" },
      { VDPU981_ADDR_CDEF_COL_LO,       VDPU981_ADDR_CDEF_COL_HI,       0x154u, "cdef column" },
      { VDPU981_ADDR_CDEF_LEFT_LO,      VDPU981_ADDR_CDEF_LEFT_HI,      0x15Cu, "cdef left" },
      { VDPU981_ADDR_SR_COL_LO,         VDPU981_ADDR_SR_COL_HI,         0x164u, "superres column" },
      { VDPU981_ADDR_LR_COL_LO,         VDPU981_ADDR_LR_COL_HI,         0x16Cu, "lr column" },
      { VDPU981_ADDR_SR_LEFT_LO,        VDPU981_ADDR_SR_LEFT_HI,        0x174u, "superres left" },
      { VDPU981_ADDR_GRAIN_LO,          VDPU981_ADDR_GRAIN_HI,          0x17Cu, "grain" },
      { VDPU981_ADDR_LR_LEFT_LO,        VDPU981_ADDR_LR_LEFT_HI,        0x184u, "lr left" },
      { VDPU981_ADDR_CUR_CHROMA_LO,     VDPU981_ADDR_CUR_CHROMA_HI,     0x18Cu, "cur chroma" },
      { VDPU981_ADDR_REF_CHROMA_LO(0),  VDPU981_ADDR_REF_CHROMA_HI(0),  0x194u, "ref0 chroma" },
      { VDPU981_ADDR_REF_CHROMA_LO(1),  VDPU981_ADDR_REF_CHROMA_HI(1),  0x19Cu, "ref1 chroma" },
      { VDPU981_ADDR_REF_CHROMA_LO(2),  VDPU981_ADDR_REF_CHROMA_HI(2),  0x1A4u, "ref2 chroma" },
      { VDPU981_ADDR_REF_CHROMA_LO(3),  VDPU981_ADDR_REF_CHROMA_HI(3),  0x1ACu, "ref3 chroma" },
      { VDPU981_ADDR_REF_CHROMA_LO(4),  VDPU981_ADDR_REF_CHROMA_HI(4),  0x1B4u, "ref4 chroma" },
      { VDPU981_ADDR_REF_CHROMA_LO(5),  VDPU981_ADDR_REF_CHROMA_HI(5),  0x1BCu, "ref5 chroma" },
      { VDPU981_ADDR_REF_CHROMA_LO(6),  VDPU981_ADDR_REF_CHROMA_HI(6),  0x1C4u, "ref6 chroma" },
      { VDPU981_ADDR_LEFT_FILTER_LO,    VDPU981_ADDR_LEFT_FILTER_HI,    0x1CCu, "left filter" },
      { VDPU981_ADDR_LEFT_BSD_LO,       VDPU981_ADDR_LEFT_BSD_HI,       0x1D4u, "left bsd" },
      { VDPU981_ADDR_CUR_MV_LO,         VDPU981_ADDR_CUR_MV_HI,         0x214u, "cur mv" },
      { VDPU981_ADDR_REF_MV_LO(0),      VDPU981_ADDR_REF_MV_HI(0),      0x21Cu, "ref0 mv" },
      { VDPU981_ADDR_REF_MV_LO(1),      VDPU981_ADDR_REF_MV_HI(1),      0x224u, "ref1 mv" },
      { VDPU981_ADDR_REF_MV_LO(2),      VDPU981_ADDR_REF_MV_HI(2),      0x22Cu, "ref2 mv" },
      { VDPU981_ADDR_REF_MV_LO(3),      VDPU981_ADDR_REF_MV_HI(3),      0x234u, "ref3 mv" },
      { VDPU981_ADDR_REF_MV_LO(4),      VDPU981_ADDR_REF_MV_HI(4),      0x23Cu, "ref4 mv" },
      { VDPU981_ADDR_REF_MV_LO(5),      VDPU981_ADDR_REF_MV_HI(5),      0x244u, "ref5 mv" },
      { VDPU981_ADDR_REF_MV_LO(6),      VDPU981_ADDR_REF_MV_HI(6),      0x24Cu, "ref6 mv" },
      { VDPU981_ADDR_TILE_INFO_LO,      VDPU981_ADDR_TILE_INFO_HI,      0x29Cu, "tile info" },
      { VDPU981_ADDR_STREAM_LO,         VDPU981_ADDR_STREAM_HI,         0x2A4u, "stream" },
      { VDPU981_ADDR_CDF_OUT_LO,        VDPU981_ADDR_CDF_OUT_HI,        0x2ACu, "cdf out" },
      { VDPU981_ADDR_CDF_IN_LO,         VDPU981_ADDR_CDF_IN_HI,         0x2B4u, "cdf in" },
      { VDPU981_ADDR_MC_SYNC_CUR_LO,    VDPU981_ADDR_MC_SYNC_CUR_HI,    0x2BCu, "mc sync cur" },
      { VDPU981_ADDR_MC_SYNC_LEFT_LO,   VDPU981_ADDR_MC_SYNC_LEFT_HI,   0x2C4u, "mc sync left" },
      { VDPU981_ADDR_DB_DATA_LO,        VDPU981_ADDR_DB_DATA_HI,        0x2CCu, "db data" },
      { VDPU981_ADDR_DB_CTRL_LO,        VDPU981_ADDR_DB_CTRL_HI,        0x2DCu, "db control" },
      { VDPU981_ADDR_PP_OUT_LUMA_LO,    VDPU981_ADDR_PP_OUT_LUMA_HI,    0x518u, "pp luma" },
      { VDPU981_ADDR_PP_OUT_CHROMA_LO,  VDPU981_ADDR_PP_OUT_CHROMA_HI,  0x520u, "pp chroma" },
   };
   uint32_t I;

   CHECK(sizeof(addrs) / sizeof(addrs[0]) == 45u,
         "address entries %u", (uint32_t)(sizeof(addrs) / sizeof(addrs[0])));
   for (I = 0u; I < sizeof(addrs) / sizeof(addrs[0]); I++) {
      CHECK(addrs[I].Lo == addrs[I].Expect, "%s: low half 0x%x",
            addrs[I].Name, addrs[I].Lo);
      CHECK(addrs[I].Hi + 4u == addrs[I].Lo, "%s: high half 0x%x",
            addrs[I].Name, addrs[I].Hi);
   }

   /* 参考的尺寸与缩放寄存器：参考 0～2 与 3～6 分两组，缩放连续。 */
   CHECK(VDPU981_REF_DIM_REG(0) == 0x084u, "ref0 dim 0x%x",
         VDPU981_REF_DIM_REG(0));
   CHECK(VDPU981_REF_DIM_REG(3) == 0x0ACu, "ref3 dim 0x%x",
         VDPU981_REF_DIM_REG(3));
   CHECK(VDPU981_REF_SCALE_REG(0) == 0x090u, "ref0 scale 0x%x",
         VDPU981_REF_SCALE_REG(0));
   CHECK(VDPU981_REF_SCALE_REG(6) == 0x0A8u, "ref6 scale 0x%x",
         VDPU981_REF_SCALE_REG(6));

   /* tile 输出的基址：本库不用，只核号与高、低半的次序。 */
   CHECK(VDPU981_ADDR_TILE_Y_HI == 0x2F4u, "tile y hi 0x%x",
         VDPU981_ADDR_TILE_Y_HI);
   CHECK(VDPU981_ADDR_TILE_Y_LO == 0x2F8u, "tile y lo 0x%x",
         VDPU981_ADDR_TILE_Y_LO);
   CHECK(VDPU981_ADDR_TILE_Y_REF_LO(6) == 0x330u, "tile y ref6 lo 0x%x",
         VDPU981_ADDR_TILE_Y_REF_LO(6));
   CHECK(VDPU981_ADDR_TILE_C_HI == 0x37Cu, "tile c hi 0x%x",
         VDPU981_ADDR_TILE_C_HI);
   CHECK(VDPU981_ADDR_TILE_C_REF_LO(6) == 0x3B8u, "tile c ref6 lo 0x%x",
         VDPU981_ADDR_TILE_C_REF_LO(6));
}

/* 常量与内核头的关系：单元号 1 与内核相同；单元号 2 与格式号 17 由本库自带，
 * 内核还未定义时只能核本库的固定值。 */
static void
test_constants (void)
{
   CHECK(VCODEC_WTAB_UNIT_VDPU381 == RKG_VID_SUB_UNIT_VDPU381,
         "unit 1 %u vs kernel %u", VCODEC_WTAB_UNIT_VDPU381,
         RKG_VID_SUB_UNIT_VDPU381);
   CHECK(VCODEC_WTAB_UNIT_VDPU981 == 2u, "unit 2 is %u",
         VCODEC_WTAB_UNIT_VDPU981);
   CHECK(VCODEC_WTAB_FMT_AV1 == 17u, "av1 format is %u",
         VCODEC_WTAB_FMT_AV1);
   CHECK(VDPU981_REG(3) == 0x00Cu, "mode register at 0x%x", VDPU981_REG(3));
   CHECK(VDPU981_REG(394) == 0x628u, "last register at 0x%x",
         VDPU981_REG(394));
}

/*
 * 布局（vcodec_av1_layout.c）的用例。
 *
 * 参考表面：亮度 = 宽 × 高 × 位深 / 8，色度是亮度的一半，mv 区从
 * align(亮度加色度, 64) 开始；mv 区取 MPP 的加大算式（每个方向的超块数多算
 * 一个），整块按 4 KiB 对齐。后处理器输出：亮度一行的字节宽、行距与对齐高度
 * 由调用方给，色度起点 = 行距 × 对齐高度。解码器级块的五类行缓冲按 tile 列数
 * 放大，其余各段定长。尺寸有三档是尺寸界：64×64 为下限、7680×4320 为上限（手册
 * 5.4.6 节表 5-16），另加 4096×2304（主线登记的上限）一档作对照；其余取下载清单
 * 的向量（66×66、196×196、352×288、640×360、1920×1080）。超上限一档在
 * test_layout_reject 里。
 */

/* 检查内部参考表面：亮度、色度、mv 区的起点与大小，整块的对齐与总长。 */
static void
check_ref (const char *Name, const VCODEC_AV1_LAYOUT *L, uint64_t LumaSize,
           uint64_t MvOffset, uint64_t MvSize, uint64_t Total)
{
   CHECK(L->Ref.LumaSize == LumaSize, "%s: luma %llu, expected %llu", Name,
         (unsigned long long)L->Ref.LumaSize,
         (unsigned long long)LumaSize);
   CHECK(L->Ref.ChromaOffset == LumaSize, "%s: chroma offset %llu", Name,
         (unsigned long long)L->Ref.ChromaOffset);
   CHECK(L->Ref.ChromaSize == LumaSize / 2u, "%s: chroma %llu", Name,
         (unsigned long long)L->Ref.ChromaSize);
   CHECK(L->Ref.ChromaOffset % 256u == 0u, "%s: chroma offset %llu not 256-aligned",
         Name, (unsigned long long)L->Ref.ChromaOffset);
   CHECK(L->Ref.MvOffset == MvOffset, "%s: mv offset %llu, expected %llu",
         Name, (unsigned long long)L->Ref.MvOffset,
         (unsigned long long)MvOffset);
   CHECK(L->Ref.MvOffset >= L->Ref.LumaSize + L->Ref.ChromaSize,
         "%s: mv region overlaps chroma", Name);
   CHECK(L->Ref.MvOffset % 64u == 0u, "%s: mv offset %llu not 64-aligned",
         Name, (unsigned long long)L->Ref.MvOffset);
   CHECK(L->Ref.MvSize == MvSize, "%s: mv %llu, expected %llu", Name,
         (unsigned long long)L->Ref.MvSize, (unsigned long long)MvSize);
   CHECK(L->Ref.MvSize % 16u == 0u, "%s: mv %llu not 16-aligned", Name,
         (unsigned long long)L->Ref.MvSize);
   CHECK(L->Ref.Size == Total, "%s: ref size %llu, expected %llu", Name,
         (unsigned long long)L->Ref.Size, (unsigned long long)Total);
   CHECK(L->Ref.Size % 4096u == 0u, "%s: ref size %llu not 4 KiB-aligned",
         Name, (unsigned long long)L->Ref.Size);
}

/* 检查后处理器输出。 */
static void
check_pp (const char *Name, const VCODEC_AV1_LAYOUT *L, uint32_t Format,
          uint32_t ByteWidth, uint32_t Stride, uint32_t HeightAligned,
          uint64_t YSize)
{
   CHECK(L->Pp.Format == Format, "%s: format %u, expected %u", Name,
         L->Pp.Format, Format);
   CHECK(L->Pp.ByteWidth == ByteWidth, "%s: byte width %u, expected %u",
         Name, L->Pp.ByteWidth, ByteWidth);
   CHECK(L->Pp.Stride == Stride, "%s: stride %u, expected %u", Name,
         L->Pp.Stride, Stride);
   CHECK(L->Pp.HeightAligned == HeightAligned, "%s: height %u, expected %u",
         Name, L->Pp.HeightAligned, HeightAligned);
   CHECK(L->Pp.YSize == YSize, "%s: y size %llu, expected %llu", Name,
         (unsigned long long)L->Pp.YSize, (unsigned long long)YSize);
   CHECK(L->Pp.ChromaOffset == YSize, "%s: chroma offset %llu", Name,
         (unsigned long long)L->Pp.ChromaOffset);
   CHECK(L->Pp.ChromaSize == (uint64_t)Stride * (HeightAligned / 2u),
         "%s: chroma size %llu", Name,
         (unsigned long long)L->Pp.ChromaSize);
   CHECK(L->Pp.Size == L->Pp.YSize + L->Pp.ChromaSize, "%s: size %llu",
         Name, (unsigned long long)L->Pp.Size);
}

/*
 * 检查解码器级块：各段 4 KiB 对齐、偏移依次累加、定长段的大小，以及整块的
 * 总长。总长含最后的全 0 段图区（与 mv 区一样大，按 4 KiB 取整）：64×64 加
 * 4096、66×66 加 8192、352×288 加 32,768、1920×1080 加 430,080。
 */
static void
check_dec (const char *Name, const VCODEC_AV1_LAYOUT *L, uint64_t DbDataSize,
           uint64_t DbCtrlSize, uint64_t CdefSize, uint64_t SrSize,
           uint64_t LrSize, uint64_t Total)
{
   CHECK(L->Dec.DbData.Offset == 0u, "%s: db data offset %llu", Name,
         (unsigned long long)L->Dec.DbData.Offset);
   CHECK(L->Dec.DbData.Size == DbDataSize, "%s: db data %llu, expected %llu",
         Name, (unsigned long long)L->Dec.DbData.Size,
         (unsigned long long)DbDataSize);
   CHECK(L->Dec.DbCtrl.Size == DbCtrlSize, "%s: db ctrl %llu, expected %llu",
         Name, (unsigned long long)L->Dec.DbCtrl.Size,
         (unsigned long long)DbCtrlSize);
   CHECK(L->Dec.Cdef.Size == CdefSize, "%s: cdef %llu, expected %llu", Name,
         (unsigned long long)L->Dec.Cdef.Size,
         (unsigned long long)CdefSize);
   CHECK(L->Dec.Sr.Size == SrSize, "%s: sr %llu, expected %llu", Name,
         (unsigned long long)L->Dec.Sr.Size, (unsigned long long)SrSize);
   CHECK(L->Dec.Lr.Size == LrSize, "%s: lr %llu, expected %llu", Name,
         (unsigned long long)L->Dec.Lr.Size, (unsigned long long)LrSize);

   CHECK(L->Dec.DbCtrl.Offset == (uint64_t)((L->Dec.DbData.Size + 4095u) &
                                           ~4095u),
         "%s: db ctrl offset does not follow db data", Name);
   CHECK(L->Dec.Cdef.Offset == (uint64_t)((L->Dec.DbCtrl.Offset +
                                           L->Dec.DbCtrl.Size + 4095u) &
                                          ~4095u),
         "%s: cdef offset does not follow db ctrl", Name);
   CHECK(L->Dec.Sr.Offset == (uint64_t)((L->Dec.Cdef.Offset +
                                         L->Dec.Cdef.Size + 4095u) & ~4095u),
         "%s: sr offset does not follow cdef", Name);
   CHECK(L->Dec.Lr.Offset == (uint64_t)((L->Dec.Sr.Offset +
                                         L->Dec.Sr.Size + 4095u) & ~4095u),
         "%s: lr offset does not follow sr", Name);

   CHECK(L->Dec.GlobalModel.Offset % 4096u == 0u &&
         L->Dec.TileInfo.Offset % 4096u == 0u &&
         L->Dec.FilmGrain.Offset % 4096u == 0u &&
         L->Dec.McSync.Offset % 4096u == 0u,
         "%s: a fixed segment is not 4 KiB-aligned", Name);
   CHECK(L->Dec.GlobalModel.Offset == (uint64_t)((L->Dec.Lr.Offset +
                                                  L->Dec.Lr.Size + 4095u) &
                                                 ~4095u),
         "%s: global model does not follow lr", Name);
   CHECK(L->Dec.GlobalModel.Size == VCODEC_AV1_GLOBAL_MODEL_SIZE,
         "%s: global model %llu", Name,
         (unsigned long long)L->Dec.GlobalModel.Size);
   CHECK(L->Dec.TileInfo.Size == VCODEC_AV1_TILE_INFO_SIZE,
         "%s: tile info %llu", Name,
         (unsigned long long)L->Dec.TileInfo.Size);
   CHECK(L->Dec.FilmGrain.Size == VCODEC_AV1_FILM_GRAIN_SIZE,
         "%s: film grain %llu", Name,
         (unsigned long long)L->Dec.FilmGrain.Size);
   CHECK(L->Dec.McSync.Size == VCODEC_AV1_MC_SYNC_SIZE, "%s: mc sync %llu",
         Name, (unsigned long long)L->Dec.McSync.Size);
   /* 全 0 段图区紧接 MC 同步、按 4 KiB 对齐，与同一布局的 mv 区一样大，排在最后。 */
   CHECK(L->Dec.SegMapZero.Offset ==
            L->Dec.McSync.Offset + VCODEC_AV1_MC_SYNC_SIZE &&
         L->Dec.SegMapZero.Size == L->Ref.MvSize &&
         L->Dec.Size == ((L->Dec.SegMapZero.Offset + L->Dec.SegMapZero.Size +
                          4095u) & ~(uint64_t)4095u),
         "%s: zero segment map at %llu size %llu (mv %llu)", Name,
         (unsigned long long)L->Dec.SegMapZero.Offset,
         (unsigned long long)L->Dec.SegMapZero.Size,
         (unsigned long long)L->Ref.MvSize);
   CHECK(L->Dec.Size == Total, "%s: dec size %llu, expected %llu", Name,
         (unsigned long long)L->Dec.Size, (unsigned long long)Total);
   CHECK(L->Dec.Size % 4096u == 0u, "%s: dec size %llu not 4 KiB-aligned",
         Name, (unsigned long long)L->Dec.Size);
}

/* 参考表面：尺寸界的两档与下载清单的向量各取 8 位与 10 位。亮度按 16 对齐的
 * 宽高算（一行的位数再按 128 对齐）：66×66 是 80 × 80 = 6400（10 位 112 × 80）、
 * 1920×1080 是 1920 × 1088，开发板上第一帧的色度起点因此不再是亮度后 4356 字节
 * （0x1104，只按 4 字节对齐）。 */
static void
test_layout_ref (void)
{
   static const struct {
      uint32_t    W;
      uint32_t    H;
      uint32_t    Depth;
      uint64_t    Luma;
      uint64_t    MvOffset;
      uint64_t    MvSize;
      uint64_t    Total;
   } cases[] = {
      {   64u,   64u,  8u,     4096u,     6144u,     3584u,    12288u },
      {   64u,   64u, 10u,     5120u,     7680u,     3584u,    12288u },
      {   66u,   66u,  8u,     6400u,     9600u,     7424u,    20480u },
      {   66u,   66u, 10u,     8960u,    13440u,     7424u,    24576u },
      {  196u,  196u,  8u,    43264u,    64896u,    19712u,    86016u },
      {  196u,  196u, 10u,    56576u,    84864u,    19712u,   106496u },
      {  352u,  288u,  8u,   101376u,   152064u,    32768u,   188416u },
      {  352u,  288u, 10u,   129024u,   193536u,    32768u,   229376u },
      {  640u,  360u,  8u,   235520u,   353280u,    59648u,   413696u },
      {  640u,  360u, 10u,   294400u,   441600u,    59648u,   503808u },
      { 1920u, 1080u,  8u,  2088960u,  3133440u,   429056u,  3563520u },
      { 1920u, 1080u, 10u,  2611200u,  3916800u,   429056u,  4345856u },
      { 4096u, 2304u,  8u,  9437184u, 14155776u,  1847552u, 16007168u },
      { 4096u, 2304u, 10u, 11796480u, 17694720u,  1847552u, 19546112u },
      { 7680u, 4320u,  8u, 33177600u, 49766400u,  6412544u, 56180736u },
      { 7680u, 4320u, 10u, 41472000u, 62208000u,  6412544u, 68624384u },
   };
   uint32_t Stride;
   uint32_t Aligned;
   uint32_t Format;
   uint32_t ByteWidth;
   uint32_t i;

   for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
      Format = (cases[i].Depth == 10u) ? VCODEC_AV1_PP_FORMAT_P010
                                       : VCODEC_AV1_PP_FORMAT_NV12;
      ByteWidth = (cases[i].Depth == 10u) ? cases[i].W * 2u : cases[i].W;
      Stride = (ByteWidth + 15u) & ~15u;
      Aligned = (cases[i].H + 7u) & ~7u;
      {
         VCODEC_AV1_LAYOUT L = layout_ok(cases[i].W, cases[i].H,
                                         cases[i].Depth, 1u, Format, Stride,
                                         Aligned, 0u);
         check_ref("ref", &L, cases[i].Luma, cases[i].MvOffset,
                   cases[i].MvSize, cases[i].Total);
         check_pp("ref", &L, Format, ByteWidth, Stride, Aligned,
                  (uint64_t)Stride * Aligned);
      }
   }
}

/* 后处理器输出：NV12 与 P010 的字节宽、行距与对齐高度，以及色度的起点。 */
static void
test_layout_pp (void)
{
   VCODEC_AV1_LAYOUT L;

   /* 66×66 的宽不是 16 的倍数：NV12 的行距至少 80，P010 至少 144。 */
   L = layout_ok(66u, 66u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 80u, 72u, 0u);
   check_pp("66x66 nv12", &L, VCODEC_AV1_PP_FORMAT_NV12, 66u, 80u, 72u,
            5760u);

   L = layout_ok(66u, 66u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 144u, 72u,
                 0u);
   check_pp("66x66 p010", &L, VCODEC_AV1_PP_FORMAT_P010, 132u, 144u, 72u,
            10368u);

   L = layout_ok(1920u, 1080u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 1920u,
                 1088u, 0u);
   check_pp("1920x1080 nv12", &L, VCODEC_AV1_PP_FORMAT_NV12, 1920u, 1920u,
            1088u, 2088960u);

   L = layout_ok(1920u, 1080u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 3840u,
                 1088u, 0u);
   check_pp("1920x1080 p010", &L, VCODEC_AV1_PP_FORMAT_P010, 3840u, 3840u,
            1088u, 4177920u);

   L = layout_ok(4096u, 2304u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 8192u,
                 2304u, 0u);
   check_pp("4096x2304 p010", &L, VCODEC_AV1_PP_FORMAT_P010, 8192u, 8192u,
            2304u, 18874368u);

   /* 单独的后处理器布局与 vcodec_av1_layout 给出的同一份逐项相同。 */
   {
      VCODEC_AV1_PP_OUT P;
      VCODEC_LAYOUT_ERROR E;

      L = layout_ok(66u, 66u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 80u, 72u, 0u);
      CHECK(vcodec_av1_pp_layout(66u, 66u, VCODEC_AV1_PP_FORMAT_NV12, 80u, 72u,
                                 &P, &E) == VCODEC_AV1_LAYOUT_OK &&
            memcmp(&P, &L.Pp, sizeof(P)) == 0, "pp layout 66x66 same");
      /* 超分辨率时后处理器按放大宽写：352 宽的 NV12 行距 336 不够，352 够。 */
      CHECK(vcodec_av1_pp_layout(352u, 288u, VCODEC_AV1_PP_FORMAT_NV12, 336u,
                                 288u, &P, &E) ==
            VCODEC_AV1_LAYOUT_REJ_STRIDE_SMALL &&
            strcmp(E.Field, "stride") == 0 && E.Value == 336u,
            "pp layout stride 336");
      CHECK(vcodec_av1_pp_layout(352u, 288u, VCODEC_AV1_PP_FORMAT_P010, 704u,
                                 288u, &P, &E) == VCODEC_AV1_LAYOUT_OK &&
            P.ByteWidth == 704u && P.ChromaOffset == 704u * 288u,
            "pp layout p010 352");
      CHECK(vcodec_av1_pp_layout(352u, 288u, 0u, 352u, 288u, NULL, NULL) ==
            VCODEC_AV1_LAYOUT_REJ_PP_FORMAT, "pp layout format 0");
      CHECK(vcodec_av1_stream_size(0u) == 0u &&
            vcodec_av1_stream_size(17u) == 32u &&
            vcodec_av1_stream_size(0xFFFFFFFFu) == 0x100000000ull,
            "stream size");
   }
}

/* 解码器级块：位深与 tile 列数。tile 列 1、2、64 各一档。 */
static void
test_layout_dec (void)
{
   VCODEC_AV1_LAYOUT L;

   L = layout_ok(64u, 64u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 64u, 64u, 0u);
   check_dec("64x64 cols1", &L, 768u, 512u, 768u, 4352u, 3072u, 57344u);

   L = layout_ok(66u, 66u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 144u, 72u,
                 0u);
   check_dec("66x66 10bit cols1", &L, 1920u, 1024u, 1792u, 8704u, 5760u,
             69632u);

   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 0u);
   check_dec("352x288 cols1", &L, 3840u, 2560u, 3584u, 21632u, 9216u,
             110592u);

   L = layout_ok(352u, 288u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 704u, 288u,
                 0u);
   check_dec("352x288 10bit cols1", &L, 4864u, 2560u, 4480u, 21632u, 11520u,
             118784u);

   L = layout_ok(1920u, 1080u, 8u, 2u, VCODEC_AV1_PP_FORMAT_NV12, 1920u,
                 1088u, 0u);
   check_dec("1920x1080 cols2", &L, 26112u, 17408u, 24064u, 146944u, 55296u,
             737280u);

   L = layout_ok(1920u, 1080u, 8u, 64u, VCODEC_AV1_PP_FORMAT_NV12, 1920u,
                 1088u, 0u);
   check_dec("1920x1080 cols64", &L, 835584u, 557056u, 770048u, 4702208u,
             1769472u, 9093120u);

   L = layout_ok(64u, 64u, 8u, 64u, VCODEC_AV1_PP_FORMAT_NV12, 64u, 64u, 0u);
   check_dec("64x64 cols64", &L, 49152u, 32768u, 49152u, 278528u, 196608u,
             638976u);
}

/* 每作业块：CDF 输入表与输出表各 12,288 字节。 */
static void
test_layout_job (void)
{
   VCODEC_AV1_LAYOUT L;

   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 0u);
   CHECK(L.Job.CdfIn.Offset == 0u, "cdf in offset %llu",
         (unsigned long long)L.Job.CdfIn.Offset);
   CHECK(L.Job.CdfIn.Size == 12288u, "cdf in size %llu",
         (unsigned long long)L.Job.CdfIn.Size);
   CHECK(L.Job.CdfOut.Offset == 12288u, "cdf out offset %llu",
         (unsigned long long)L.Job.CdfOut.Offset);
   CHECK(L.Job.CdfOut.Size == 12288u, "cdf out size %llu",
         (unsigned long long)L.Job.CdfOut.Size);
   CHECK(L.Job.Size == 24576u, "job size %llu",
         (unsigned long long)L.Job.Size);
}

/* 码流长度：按 16 字节向上对齐，原长原样带回。 */
static void
test_layout_stream (void)
{
   VCODEC_AV1_LAYOUT L;

   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 0u);
   CHECK(L.StreamLength == 0u && L.StreamSize == 0u, "stream 0 %llu",
         (unsigned long long)L.StreamSize);
   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 16u);
   CHECK(L.StreamLength == 16u && L.StreamSize == 16u, "stream 16 %llu",
         (unsigned long long)L.StreamSize);
   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 17u);
   CHECK(L.StreamLength == 17u && L.StreamSize == 32u, "stream 17 %llu",
         (unsigned long long)L.StreamSize);
   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 241u);
   CHECK(L.StreamLength == 241u && L.StreamSize == 256u, "stream 241 %llu",
         (unsigned long long)L.StreamSize);

   /* Out 与 Err 都可省：只做核对也返回 OK。 */
   CHECK(vcodec_av1_layout(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                           352u, 288u, 0u, NULL, NULL) ==
         VCODEC_AV1_LAYOUT_OK, "out and err null");
}

/* 检查一个拒绝：返回码、字段名与取值。 */
static void
check_reject (const char *Name, uint32_t Width, uint32_t Height,
              uint32_t BitDepth, uint32_t TileCols, uint32_t Format,
              uint32_t Stride, uint32_t HeightAligned, uint32_t Code,
              const char *Field, uint32_t Value)
{
   VCODEC_AV1_LAYOUT   L;
   VCODEC_LAYOUT_ERROR E;
   uint32_t            Got;

   memset(&L, 0, sizeof(L));
   memset(&E, 0, sizeof(E));
   Got = vcodec_av1_layout(Width, Height, BitDepth, TileCols, Format, Stride,
                           HeightAligned, 0u, &L, &E);
   CHECK(Got == Code, "%s: code %u (%s), expected %u (%s)", Name, Got,
         vcodec_av1_layout_reason_name(Got), Code,
         vcodec_av1_layout_reason_name(Code));
   CHECK(E.Code == Code, "%s: out code %u", Name, E.Code);
   CHECK(E.Field != NULL && Field != NULL && strcmp(E.Field, Field) == 0,
         "%s: field '%s', expected '%s'", Name,
         E.Field != NULL ? E.Field : "(null)",
         Field != NULL ? Field : "(null)");
   CHECK(E.Value == Value, "%s: value %u, expected %u", Name, E.Value, Value);
   CHECK(L.Ref.Size == 0u && L.Dec.Size == 0u && L.Job.Size == 0u,
         "%s: output not cleared on rejection", Name);
}

/* 尺寸、位深、tile 列数、输出格式、行距与对齐高度的边界逐值；超上限一档。 */
static void
test_layout_reject (void)
{
   check_reject("width 63", 63u, 64u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                64u, 64u, VCODEC_AV1_LAYOUT_REJ_SIZE_MIN, "width", 63u);
   check_reject("height 63", 64u, 63u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                64u, 64u, VCODEC_AV1_LAYOUT_REJ_SIZE_MIN, "height", 63u);
   check_reject("width 7681", 7681u, 64u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                7696u, 64u, VCODEC_AV1_LAYOUT_REJ_SIZE_MAX, "width", 7681u);
   check_reject("height 4321", 64u, 4321u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                64u, 4328u, VCODEC_AV1_LAYOUT_REJ_SIZE_MAX, "height", 4321u);
   check_reject("depth 0", 352u, 288u, 0u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                352u, 288u, VCODEC_AV1_LAYOUT_REJ_BIT_DEPTH, "bit_depth", 0u);
   check_reject("depth 12", 352u, 288u, 12u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                352u, 288u, VCODEC_AV1_LAYOUT_REJ_BIT_DEPTH, "bit_depth",
                12u);
   check_reject("tile cols 0", 352u, 288u, 8u, 0u, VCODEC_AV1_PP_FORMAT_NV12,
                352u, 288u, VCODEC_AV1_LAYOUT_REJ_TILE_COLS, "tile_cols", 0u);
   check_reject("tile cols 65", 352u, 288u, 8u, 65u,
                VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                VCODEC_AV1_LAYOUT_REJ_TILE_COLS, "tile_cols", 65u);
   check_reject("format 0", 352u, 288u, 8u, 1u, 0u, 352u, 288u,
                VCODEC_AV1_LAYOUT_REJ_PP_FORMAT, "pp_format", 0u);
   check_reject("format 2", 352u, 288u, 8u, 1u, 2u, 352u, 288u,
                VCODEC_AV1_LAYOUT_REJ_PP_FORMAT, "pp_format", 2u);
   check_reject("format nv15", 352u, 288u, 10u, 1u, 10u, 704u, 288u,
                VCODEC_AV1_LAYOUT_REJ_PP_FORMAT, "pp_format", 10u);
   check_reject("format 0xffff", 352u, 288u, 8u, 1u, 0xFFFFu, 352u, 288u,
                VCODEC_AV1_LAYOUT_REJ_PP_FORMAT, "pp_format", 0xFFFFu);
   check_reject("stride 100", 352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                100u, 288u, VCODEC_AV1_LAYOUT_REJ_STRIDE, "stride", 100u);
   check_reject("stride small", 66u, 66u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                64u, 72u, VCODEC_AV1_LAYOUT_REJ_STRIDE_SMALL, "stride", 64u);
   check_reject("stride small p010", 66u, 66u, 10u, 1u,
                VCODEC_AV1_PP_FORMAT_P010, 128u, 72u,
                VCODEC_AV1_LAYOUT_REJ_STRIDE_SMALL, "stride", 128u);
   check_reject("height 70", 352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12,
                352u, 70u, VCODEC_AV1_LAYOUT_REJ_HEIGHT_ALIGN,
                "aligned_height", 70u);
   check_reject("height small", 66u, 66u, 8u, 1u,
                VCODEC_AV1_PP_FORMAT_NV12, 80u, 64u,
                VCODEC_AV1_LAYOUT_REJ_HEIGHT_SMALL, "aligned_height", 64u);

   /* 原因码的短名。 */
   CHECK(strcmp(vcodec_av1_layout_reason_name(VCODEC_AV1_LAYOUT_OK),
                "OK") == 0, "OK name");
   CHECK(strcmp(vcodec_av1_layout_reason_name(
                   VCODEC_AV1_LAYOUT_REJ_TILE_COLS),
                "TILE_COLS") == 0, "TILE_COLS name");
   CHECK(strcmp(vcodec_av1_layout_reason_name(
                   VCODEC_AV1_LAYOUT_REJ_PP_FORMAT),
                "PP_FORMAT") == 0, "PP_FORMAT name");
   CHECK(strcmp(vcodec_av1_layout_reason_name(
                   VCODEC_AV1_LAYOUT_REJ_HEIGHT_SMALL),
                "HEIGHT_SMALL") == 0, "HEIGHT_SMALL name");
   CHECK(vcodec_av1_layout_reason_name(VCODEC_AV1_LAYOUT_REJ_TOTAL)[0] ==
         '?', "unknown name");
}

/* ------------------------------------------------------------------ *
 * 入口（vcodec_av1.c）的主机单测。期望值按主线的写入次序与各段的算式手算：
 * 352×288、8 位、tile 1×1 的关键帧与第一个帧间帧，逐条核对写表的偏移、值与
 * 地址标志；另核对码流补零、超时的固定值与覆盖值、出参与各类拒绝。
 * ------------------------------------------------------------------ */

/* 入口写的解码器级块：352×288、tile 列 1 时布局给出 65,536 字节。用静态数组，
 * 避免把几十 KB 放在栈上。 */
static uint8_t build_dec[65536];
static uint8_t build_stream[4096];

/* 入口的解码器级布局（DecoderLayout 不能为空）：按 In 当前的编码宽、高、位深、tile
 * 列数、后处理器输出与码流长度算一份，即调用方按同一尺寸建解码器的情形。改了
 * 尺寸的用例在调入口之前重算。 */
static VCODEC_AV1_LAYOUT build_layout;

static void
build_fit_layout (VCODEC_AV1_BUILD_IN *In)
{
   VCODEC_LAYOUT_ERROR LE;

   memset(&LE, 0, sizeof(LE));
   CHECK(vcodec_av1_layout(vcodec_av1_coded_width(In->Pp), In->Pp->height,
                           In->Pp->bitdepth, In->Pp->tiles.cols, In->OutputFormat,
                           In->OutputStride, In->OutputHeightAligned,
                           In->StreamLength, &build_layout, &LE) ==
         VCODEC_AV1_LAYOUT_OK, "build layout %ux%u: %s %u", In->Pp->width,
         In->Pp->height, LE.Field != NULL ? LE.Field : "(null)", LE.Value);
   In->DecoderLayout = &build_layout;
}

/* 352×288、tile 1×1 的一份输入。FrameType 取 KEY 或 INTER；关键帧的
 * primary_ref_frame 为 7。当前帧的纹理号是 10，七个参考的纹理号是 20～26。 */
static void
make_build (VCODEC_AV1_BUILD_IN *In, DXVA_PicParams_AV1 *Pp,
            DXVA_Tile_AV1 *Tiles, VCODEC_AV1_SURFACE *Surfaces,
            RKG_VID_SUB_PRIV *Priv, uint32_t FrameType)
{
   uint32_t i;

   memset(In, 0, sizeof(*In));
   memset(Pp, 0, sizeof(*Pp));
   memset(Tiles, 0, sizeof(*Tiles));
   memset(Surfaces, 0,
          sizeof(VCODEC_AV1_SURFACE) * VCODEC_AV1_SURFACE_COUNT);

   Pp->width = 352u;
   Pp->height = 288u;
   Pp->max_width = 4096u;
   Pp->max_height = 2304u;
   Pp->bitdepth = VCODEC_AV1_BIT_DEPTH_8;
   Pp->seq_profile = 0u;
   Pp->superres_denom = 8u;
   Pp->CurrPicTextureIndex = 10u;
   Pp->format.frame_type = FrameType;
   Pp->format.subsampling_x = 1u;
   Pp->format.subsampling_y = 1u;
   Pp->format.show_frame = 1u;
   Pp->order_hint = 100u;
   Pp->order_hint_bits = 8u;
   Pp->coding.reference_mode = 1u;
   Pp->quantization.base_qindex = 40u;
   Pp->tiles.cols = 1u;
   Pp->tiles.rows = 1u;
   Pp->tiles.context_update_id = 0u;
   Pp->tiles.widths[0] = 6u;   /* ceil(352 / 64) */
   Pp->tiles.heights[0] = 5u;  /* ceil(288 / 64) */
   Pp->primary_ref_frame = (FrameType == VCODEC_AV1_FRAME_TYPE_KEY)
                              ? VCODEC_AV1_PRIMARY_REF_NONE : 0u;
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      Pp->frame_refs[i].Index = (UCHAR)i;
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp->RefFrameMapTextureIndex[i] = (UCHAR)(20u + i);

   /* 当前帧与七个参考的表面：地址互不相同，宽高都是 352×288。 */
   Surfaces[10].LumaAddr = 0x10000000u;
   Surfaces[10].ChromaAddr = 0x10020000u;
   Surfaces[10].MvAddr = 0x10040000u;
   Surfaces[10].Width = 352u;
   Surfaces[10].Height = 288u;
   Surfaces[10].BitDepth = VCODEC_AV1_BIT_DEPTH_8;
   Surfaces[10].FrameType = FrameType;
   Surfaces[10].Valid = 1u;
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      VCODEC_AV1_SURFACE *S = &Surfaces[20u + i];

      S->LumaAddr = 0x11000000u + (uint64_t)i * 0x00100000u;
      S->ChromaAddr = S->LumaAddr + 0x00020000u;
      S->MvAddr = S->LumaAddr + 0x00040000u;
      S->Width = 352u;
      S->Height = 288u;
      S->BitDepth = VCODEC_AV1_BIT_DEPTH_8;
      S->FrameType = VCODEC_AV1_FRAME_TYPE_INTER;
      S->OrderHint = 80u + i * 10u;
      S->MiCols = 88u;
      S->MiRows = 72u;
      S->Valid = 1u;
   }

   Tiles[0].DataOffset = 0u;
   Tiles[0].DataSize = 1000u;
   Tiles[0].anchor_frame = 0u;

   In->Pp = Pp;
   In->Tiles = Tiles;
   In->TileCount = 1u;
   In->StreamGpu = 0x20000000u;
   In->StreamCpu = build_stream;
   In->StreamLength = 1000u;
   In->StreamCapacity = (uint32_t)sizeof(build_stream);
   In->Surfaces = Surfaces;
   In->OutputAddr = 0x30000000u;
   In->OutputStride = 352u;
   In->OutputHeightAligned = 288u;
   In->OutputFormat = VCODEC_AV1_PP_FORMAT_NV12;
   In->DecGpu = 0x40000000u;
   In->DecCpu = build_dec;
   In->CdfInGpu = 0x50000000u;
   In->CdfOutGpu = 0x50010000u;
   In->Priv = Priv;
   In->ResvStart = 0u;
   In->ResvSize = 0u;
   In->TimeoutThreshold = 0u;
   build_fit_layout(In);
}

/* 在写表里按偏移找条目；找不到返回 NULL。 */
static const RKG_VID_REG_ENTRY *
build_find (const RKG_VID_SUB_PRIV *Priv, uint32_t Reg)
{
   uint32_t i;

   for (i = 0u; i < Priv->Count; i++) {
      if (Priv->Entry[i].Reg == Reg)
         return &Priv->Entry[i];
   }
   return NULL;
}

typedef struct BUILD_ENTRY {
   uint16_t     Reg;
   uint16_t     Flags;
   uint32_t     Value;
} BUILD_ENTRY;

#define BENV(reg, value) { (reg), 0u, (value) }
#define BEVA(reg, value) { (reg), RKG_VID_REG_F_IOVA, (value) }

/* 关键帧 352×288、8 位、tile 1×1：218 条，地址条目 17 条。当前帧的三个地址
 * 标地址标志；七个参考填当前帧地址，按普通值写。 */
static const BUILD_ENTRY build_key_expected[] = {
   BENV(0x008, 0x00000400u), BENV(0x00C, 0x88005100u), BENV(0x010, 0x01600900u), BENV(0x014, 0x0001000Cu),
   BENV(0x018, 0x000003E8u), BENV(0x01C, 0x00000000u), BENV(0x020, 0x02C12800u), BENV(0x024, 0x00003FE0u),
   BENV(0x028, 0x00020401u), BENV(0x02C, 0xC0000820u), BENV(0x030, 0x00007800u), BENV(0x034, 0x00000000u),
   BENV(0x038, 0x00000000u), BENV(0x03C, 0x00000000u), BENV(0x040, 0x00000000u), BENV(0x044, 0x00000000u),
   BENV(0x048, 0x00000000u), BENV(0x04C, 0xFC000000u), BENV(0x050, 0x00000000u), BENV(0x054, 0x00000000u),
   BENV(0x058, 0x00000000u), BENV(0x05C, 0x00000000u), BENV(0x060, 0x00000000u), BENV(0x064, 0x00000000u),
   BENV(0x068, 0x00000000u), BENV(0x06C, 0x00000000u), BENV(0x070, 0x00000000u), BENV(0x074, 0x00000000u),
   BENV(0x078, 0x00000000u), BENV(0x07C, 0x04000000u), BENV(0x080, 0x04000000u), BENV(0x084, 0x01600120u),
   BENV(0x088, 0x01600120u), BENV(0x08C, 0x01600120u), BENV(0x090, 0x40004000u), BENV(0x094, 0x40004000u),
   BENV(0x098, 0x40004000u), BENV(0x09C, 0x40004000u), BENV(0x0A0, 0x40004000u), BENV(0x0A4, 0x40004000u),
   BENV(0x0A8, 0x40004000u), BENV(0x0AC, 0x01600120u), BENV(0x0B0, 0x01600120u), BENV(0x0B4, 0x01600120u),
   BENV(0x0B8, 0x01600120u), BENV(0x0BC, 0x00000000u), BENV(0x0C0, 0x00000000u), BENV(0x0C4, 0x00000000u),
   BENV(0x0C8, 0x00000000u), BENV(0x0CC, 0x0003800Eu), BENV(0x0D0, 0x00000000u), BENV(0x0D4, 0x00000000u),
   BENV(0x0D8, 0x00000000u), BENV(0x0DC, 0x00000008u), BENV(0x0E0, 0x00000000u), BENV(0x0E4, 0x00000000u),
   BENV(0x0E8, 0x00000210u), BENV(0x0EC, 0x00000000u), BENV(0x0F0, 0x00000000u), BENV(0x0F4, 0x00000000u),
   BENV(0x0F8, 0x00000000u), BENV(0x0FC, 0x00000000u), BEVA(0x104, 0x10000000u), BENV(0x10C, 0x10000000u),
   BENV(0x114, 0x10000000u), BENV(0x11C, 0x10000000u), BENV(0x124, 0x10000000u), BENV(0x12C, 0x10000000u),
   BENV(0x134, 0x10000000u), BENV(0x13C, 0x10000000u), BENV(0x144, 0x00000000u), BEVA(0x14C, 0x4000C000u),
   BEVA(0x154, 0x40002000u), BENV(0x15C, 0x00000000u), BEVA(0x164, 0x40003000u), BEVA(0x16C, 0x40009000u),
   BENV(0x174, 0x00000000u), BENV(0x17C, 0x00000000u), BENV(0x184, 0x00000000u), BEVA(0x18C, 0x10020000u),
   BENV(0x194, 0x10020000u), BENV(0x19C, 0x10020000u), BENV(0x1A4, 0x10020000u), BENV(0x1AC, 0x10020000u),
   BENV(0x1B4, 0x10020000u), BENV(0x1BC, 0x10020000u), BENV(0x1C4, 0x10020000u), BENV(0x1CC, 0x00000000u),
   BENV(0x1D4, 0x00000000u), BEVA(0x214, 0x10040000u), BENV(0x21C, 0x10040000u), BENV(0x224, 0x10040000u),
   BENV(0x22C, 0x10040000u), BENV(0x234, 0x10040000u), BENV(0x23C, 0x10040000u), BENV(0x244, 0x10040000u),
   BENV(0x24C, 0x10040000u), BEVA(0x29C, 0x4000D000u), BEVA(0x2A4, 0x20000000u), BEVA(0x2AC, 0x50010000u),
   BEVA(0x2B4, 0x50000000u), BEVA(0x2BC, 0x40012000u), BEVA(0x2C4, 0x40012000u), BEVA(0x2CC, 0x40000000u),
   BEVA(0x2DC, 0x40001000u), BENV(0x2E0, 0x00000000u), BENV(0x2E4, 0x00000000u), BENV(0x2E8, 0x00000000u),
   BENV(0x2EC, 0x00000000u), BENV(0x2F0, 0x00000000u), BENV(0x2F8, 0x00000000u), BENV(0x300, 0x00000000u),
   BENV(0x308, 0x00000000u), BENV(0x310, 0x00000000u), BENV(0x318, 0x00000000u), BENV(0x320, 0x00000000u),
   BENV(0x328, 0x00000000u), BENV(0x330, 0x00000000u), BENV(0x380, 0x00000000u), BENV(0x388, 0x00000000u),
   BENV(0x390, 0x00000000u), BENV(0x398, 0x00000000u), BENV(0x3A0, 0x00000000u), BENV(0x3A8, 0x00000000u),
   BENV(0x3B0, 0x00000000u), BENV(0x3B8, 0x00000000u), BENV(0x404, 0x00000000u), BENV(0x408, 0x000003F0u),
   BENV(0x40C, 0x00000000u), BENV(0x410, 0x00000000u), BENV(0x414, 0x00000000u), BENV(0x418, 0x00000000u),
   BENV(0x41C, 0x00000000u), BENV(0x420, 0x00000000u), BENV(0x424, 0x01004000u), BENV(0x428, 0x00000000u),
   BENV(0x4A8, 0x000E000Eu), BENV(0x4AC, 0x00000000u), BENV(0x4B0, 0x00000000u), BENV(0x4B4, 0x00000000u),
   BENV(0x4B8, 0x00000000u), BENV(0x4BC, 0x00000000u), BENV(0x4C0, 0x00000000u), BENV(0x4C4, 0x00000000u),
   BENV(0x4C8, 0x00000000u), BENV(0x4CC, 0x00000000u), BENV(0x4D0, 0x00000000u), BENV(0x4D4, 0x00000000u),
   BENV(0x4D8, 0x00000000u), BENV(0x4DC, 0x00000000u), BENV(0x4E0, 0x00000000u), BENV(0x4E4, 0x00000000u),
   BENV(0x4E8, 0x00000040u), BENV(0x4EC, 0x00000000u), BENV(0x4F4, 0x00000000u), BENV(0x4F8, 0x8FFFFFFFu),
   BENV(0x4FC, 0x8FFFFFFFu), BENV(0x500, 0x00000001u), BENV(0x504, 0x00000000u), BENV(0x508, 0x000C0000u),
   BENV(0x50C, 0x00000000u), BENV(0x510, 0x00000000u), BEVA(0x518, 0x30000000u), BEVA(0x520, 0x30018C00u),
   BENV(0x524, 0x01600160u), BENV(0x528, 0x00000000u), BENV(0x52C, 0x00B00090u), BENV(0x530, 0x01600120u),
   BENV(0x538, 0x00000000u), BENV(0x53C, 0x00000000u), BENV(0x540, 0x00000000u), BENV(0x544, 0x00000000u),
   BENV(0x54C, 0x00000000u), BENV(0x554, 0x00000000u), BENV(0x558, 0x00000000u), BENV(0x55C, 0x00000000u),
   BENV(0x560, 0x00000000u), BENV(0x564, 0x00000000u), BENV(0x568, 0x00000000u), BENV(0x570, 0x00000000u),
   BENV(0x578, 0x00000000u), BENV(0x57C, 0x00000000u), BENV(0x580, 0x00000000u), BENV(0x584, 0x00000000u),
   BENV(0x588, 0x00000000u), BENV(0x590, 0x00000000u), BENV(0x594, 0x00000000u), BENV(0x598, 0x00000000u),
   BENV(0x59C, 0x00000000u), BENV(0x5A0, 0x00000000u), BENV(0x5A4, 0x00000000u), BENV(0x5A8, 0x00000000u),
   BENV(0x5AC, 0x00000000u), BENV(0x5B4, 0x00000000u), BENV(0x5BC, 0x00000000u), BENV(0x5C0, 0x00000000u),
   BENV(0x5C4, 0x00000000u), BENV(0x5C8, 0x00000000u), BENV(0x5CC, 0x00000000u), BENV(0x5D4, 0x00000000u),
   BENV(0x5D8, 0x00000000u), BENV(0x5DC, 0x00000000u), BENV(0x5E0, 0x00000000u), BENV(0x5E4, 0x00000000u),
   BENV(0x5E8, 0x00000000u), BENV(0x5EC, 0x00000000u), BENV(0x5F0, 0x00000000u), BENV(0x5F8, 0x00000000u),
   BENV(0x600, 0x00000000u), BENV(0x604, 0x00000000u), BENV(0x608, 0x00000000u), BENV(0x60C, 0x00000000u),
   BENV(0x610, 0x00000000u), BENV(0x618, 0x00000000u), BENV(0x61C, 0x00000000u), BENV(0x620, 0x00000000u),
   BENV(0x624, 0x00000000u), BENV(0x628, 0x01010000u),
};

/* 第一个帧间帧 352×288、8 位、tile 1×1：218 条，地址条目 38 条。七个参考
 * 的三组地址都标地址标志；当前帧的三个地址也标。reg005 的 bit0（参考缩放的开关）
 * 在用到参考的帧上恒为 1，七个参考都不缩放也是 1，见 vcodec_av1_refs.c 文件头。 */
static const BUILD_ENTRY build_inter_expected[] = {
   BENV(0x008, 0x00000400u), BENV(0x00C, 0x88005100u), BENV(0x010, 0x01600907u), BENV(0x014, 0x00010001u),
   BENV(0x018, 0x000003E8u), BENV(0x01C, 0x00000000u), BENV(0x020, 0x02C02800u), BENV(0x024, 0x00002C1Cu),
   BENV(0x028, 0x00020401u), BENV(0x02C, 0xC0000820u), BENV(0x030, 0x00007800u), BENV(0x034, 0x00000000u),
   BENV(0x038, 0x00000000u), BENV(0x03C, 0x00000000u), BENV(0x040, 0x00000000u), BENV(0x044, 0x00000000u),
   BENV(0x048, 0x00000000u), BENV(0x04C, 0xFC000000u), BENV(0x050, 0x00000000u), BENV(0x054, 0x00000000u),
   BENV(0x058, 0x00000000u), BENV(0x05C, 0x00000000u), BENV(0x060, 0x00000000u), BENV(0x064, 0x00000000u),
   BENV(0x068, 0x00000000u), BENV(0x06C, 0x00000000u), BENV(0x070, 0x00000000u), BENV(0x074, 0x00000000u),
   BENV(0x078, 0x00000000u), BENV(0x07C, 0x08000000u), BENV(0x080, 0x10000000u), BENV(0x084, 0x01600120u),
   BENV(0x088, 0x01600120u), BENV(0x08C, 0x01600120u), BENV(0x090, 0x40004000u), BENV(0x094, 0x40004000u),
   BENV(0x098, 0x40004000u), BENV(0x09C, 0x40004000u), BENV(0x0A0, 0x40004000u), BENV(0x0A4, 0x40004000u),
   BENV(0x0A8, 0x40004000u), BENV(0x0AC, 0x01600120u), BENV(0x0B0, 0x01600120u), BENV(0x0B4, 0x01600120u),
   BENV(0x0B8, 0x01600120u), BENV(0x0BC, 0x00000000u), BENV(0x0C0, 0x00000000u), BENV(0x0C4, 0x00000000u),
   BENV(0x0C8, 0x00000000u), BENV(0x0CC, 0x0003800Eu), BENV(0x0D0, 0x00000000u), BENV(0x0D4, 0x00000000u),
   BENV(0x0D8, 0x00000000u), BENV(0x0DC, 0x00000008u), BENV(0x0E0, 0x00000000u), BENV(0x0E4, 0x00000000u),
   BENV(0x0E8, 0x00000210u), BENV(0x0EC, 0x80000000u), BENV(0x0F0, 0x00000000u), BENV(0x0F4, 0x00000000u),
   BENV(0x0F8, 0x00000000u), BENV(0x0FC, 0x00000000u), BEVA(0x104, 0x10000000u), BEVA(0x10C, 0x11000000u),
   BEVA(0x114, 0x11100000u), BEVA(0x11C, 0x11200000u), BEVA(0x124, 0x11300000u), BEVA(0x12C, 0x11400000u),
   BEVA(0x134, 0x11500000u), BEVA(0x13C, 0x11600000u), BENV(0x144, 0x00000000u), BEVA(0x14C, 0x4000C000u),
   BEVA(0x154, 0x40002000u), BENV(0x15C, 0x00000000u), BEVA(0x164, 0x40003000u), BEVA(0x16C, 0x40009000u),
   BENV(0x174, 0x00000000u), BENV(0x17C, 0x00000000u), BENV(0x184, 0x00000000u), BEVA(0x18C, 0x10020000u),
   BEVA(0x194, 0x11020000u), BEVA(0x19C, 0x11120000u), BEVA(0x1A4, 0x11220000u), BEVA(0x1AC, 0x11320000u),
   BEVA(0x1B4, 0x11420000u), BEVA(0x1BC, 0x11520000u), BEVA(0x1C4, 0x11620000u), BENV(0x1CC, 0x00000000u),
   BENV(0x1D4, 0x00000000u), BEVA(0x214, 0x10040000u), BEVA(0x21C, 0x11040000u), BEVA(0x224, 0x11140000u),
   BEVA(0x22C, 0x11240000u), BEVA(0x234, 0x11340000u), BEVA(0x23C, 0x11440000u), BEVA(0x244, 0x11540000u),
   BEVA(0x24C, 0x11640000u), BEVA(0x29C, 0x4000D000u), BEVA(0x2A4, 0x20000000u), BEVA(0x2AC, 0x50010000u),
   BEVA(0x2B4, 0x50000000u), BEVA(0x2BC, 0x40012000u), BEVA(0x2C4, 0x40012000u), BEVA(0x2CC, 0x40000000u),
   BEVA(0x2DC, 0x40001000u), BENV(0x2E0, 0x000029ECu), BENV(0x2E4, 0x000015F6u), BENV(0x2E8, 0x00000000u),
   BENV(0x2EC, 0x0003EC0Au), BENV(0x2F0, 0x0003D814u), BENV(0x2F8, 0x00000000u), BENV(0x300, 0x00000000u),
   BENV(0x308, 0x00000000u), BENV(0x310, 0x00000000u), BENV(0x318, 0x00000000u), BENV(0x320, 0x00000000u),
   BENV(0x328, 0x00000000u), BENV(0x330, 0x00000000u), BENV(0x380, 0x00000000u), BENV(0x388, 0x00000000u),
   BENV(0x390, 0x00000000u), BENV(0x398, 0x00000000u), BENV(0x3A0, 0x00000000u), BENV(0x3A8, 0x00000000u),
   BENV(0x3B0, 0x00000000u), BENV(0x3B8, 0x00000000u), BENV(0x404, 0x0003C41Eu), BENV(0x408, 0x000003F0u),
   BENV(0x40C, 0x00000000u), BENV(0x410, 0x00000000u), BENV(0x414, 0x00000000u), BENV(0x418, 0x0003B028u),
   BENV(0x41C, 0x00000000u), BENV(0x420, 0x00000000u), BENV(0x424, 0x01004000u), BENV(0x428, 0x00000000u),
   BENV(0x4A8, 0x000E000Eu), BENV(0x4AC, 0x00000000u), BENV(0x4B0, 0x00000000u), BENV(0x4B4, 0x00000000u),
   BENV(0x4B8, 0x00000000u), BENV(0x4BC, 0x00000000u), BENV(0x4C0, 0x00000000u), BENV(0x4C4, 0x00000000u),
   BENV(0x4C8, 0x00000000u), BENV(0x4CC, 0x00000000u), BENV(0x4D0, 0x00000000u), BENV(0x4D4, 0x00000000u),
   BENV(0x4D8, 0x00000000u), BENV(0x4DC, 0x00000000u), BENV(0x4E0, 0x00000000u), BENV(0x4E4, 0x00000000u),
   BENV(0x4E8, 0x00000040u), BENV(0x4EC, 0x00000000u), BENV(0x4F4, 0x00000000u), BENV(0x4F8, 0x8FFFFFFFu),
   BENV(0x4FC, 0x8FFFFFFFu), BENV(0x500, 0x00000001u), BENV(0x504, 0x00000000u), BENV(0x508, 0x000C0000u),
   BENV(0x50C, 0x00000000u), BENV(0x510, 0x00000000u), BEVA(0x518, 0x30000000u), BEVA(0x520, 0x30018C00u),
   BENV(0x524, 0x01600160u), BENV(0x528, 0x00000000u), BENV(0x52C, 0x00B00090u), BENV(0x530, 0x01600120u),
   BENV(0x538, 0x00000000u), BENV(0x53C, 0x00000000u), BENV(0x540, 0x00000000u), BENV(0x544, 0x00000000u),
   BENV(0x54C, 0x00000000u), BENV(0x554, 0x00000000u), BENV(0x558, 0x00000000u), BENV(0x55C, 0x00000000u),
   BENV(0x560, 0x00000000u), BENV(0x564, 0x00000000u), BENV(0x568, 0x00000000u), BENV(0x570, 0x00000000u),
   BENV(0x578, 0x00000000u), BENV(0x57C, 0x00000000u), BENV(0x580, 0x00000000u), BENV(0x584, 0x00000000u),
   BENV(0x588, 0x00000000u), BENV(0x590, 0x00000000u), BENV(0x594, 0x00000000u), BENV(0x598, 0x00000000u),
   BENV(0x59C, 0x00000000u), BENV(0x5A0, 0x00000000u), BENV(0x5A4, 0x00000000u), BENV(0x5A8, 0x00000000u),
   BENV(0x5AC, 0x00000000u), BENV(0x5B4, 0x00000000u), BENV(0x5BC, 0x00000000u), BENV(0x5C0, 0x00000000u),
   BENV(0x5C4, 0x00000000u), BENV(0x5C8, 0x00000000u), BENV(0x5CC, 0x00000000u), BENV(0x5D4, 0x00000000u),
   BENV(0x5D8, 0x00000000u), BENV(0x5DC, 0x00000000u), BENV(0x5E0, 0x00000000u), BENV(0x5E4, 0x00000000u),
   BENV(0x5E8, 0x00000000u), BENV(0x5EC, 0x00000000u), BENV(0x5F0, 0x00000000u), BENV(0x5F8, 0x00000000u),
   BENV(0x600, 0x00000000u), BENV(0x604, 0x00000000u), BENV(0x608, 0x00000000u), BENV(0x60C, 0x00000000u),
   BENV(0x610, 0x00000000u), BENV(0x618, 0x00000000u), BENV(0x61C, 0x00000000u), BENV(0x620, 0x00000000u),
   BENV(0x624, 0x00000000u), BENV(0x628, 0x01010000u),
};

#undef BENV
#undef BEVA

/* 逐条核对写表的偏移、值、地址标志与升序；地址条数按期望表统计。 */
static void
check_entries (const char *Name, const RKG_VID_SUB_PRIV *Priv,
               const BUILD_ENTRY *Exp, uint32_t Count)
{
   uint32_t i, AddrCount = 0u, ExpAddr = 0u;

   CHECK(Priv->Magic == RKG_VID_SUB_PRIV_MAGIC, "%s: magic 0x%08X", Name,
         Priv->Magic);
   CHECK(Priv->Version == RKG_VID_SUB_PRIV_VERSION, "%s: version %u", Name,
         Priv->Version);
   CHECK(Priv->Unit == VCODEC_WTAB_UNIT_VDPU981, "%s: unit %u", Name,
         Priv->Unit);
   CHECK(Priv->Format == VCODEC_WTAB_FMT_AV1, "%s: format %u", Name,
         Priv->Format);
   CHECK(Priv->Flags == 0u, "%s: flags %u", Name, Priv->Flags);
   CHECK(Priv->Count == Count, "%s: count %u, expected %u", Name, Priv->Count,
         Count);

   for (i = 0u; i < Count; i++) {
      CHECK(Priv->Entry[i].Reg == Exp[i].Reg,
            "%s: entry %u reg 0x%03X, expected 0x%03X", Name, i,
            Priv->Entry[i].Reg, Exp[i].Reg);
      CHECK(Priv->Entry[i].Flags == Exp[i].Flags,
            "%s: entry %u reg 0x%03X flags 0x%04X, expected 0x%04X", Name, i,
            Priv->Entry[i].Reg, Priv->Entry[i].Flags, Exp[i].Flags);
      CHECK(Priv->Entry[i].Value == Exp[i].Value,
            "%s: entry %u reg 0x%03X value 0x%08X, expected 0x%08X", Name, i,
            Priv->Entry[i].Reg, Priv->Entry[i].Value, Exp[i].Value);
      if ((Priv->Entry[i].Flags & RKG_VID_REG_F_IOVA) != 0u)
         AddrCount++;
      if ((Exp[i].Flags & RKG_VID_REG_F_IOVA) != 0u)
         ExpAddr++;
      if (i != 0u)
         CHECK(Priv->Entry[i].Reg > Priv->Entry[i - 1u].Reg,
               "%s: entry %u reg 0x%03X not ascending", Name, i,
               Priv->Entry[i].Reg);
   }

   CHECK(AddrCount == ExpAddr, "%s: address entries %u, expected %u", Name,
         AddrCount, ExpAddr);
}

static void
test_build_key (void)
{
   VCODEC_AV1_BUILD_IN In;
   VCODEC_AV1_BUILD_OUT Out;
   VCODEC_AV1_ERROR E;
   VCODEC_WTAB_ERROR W;
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[1];
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   RKG_VID_SUB_PRIV Priv;
   const RKG_VID_REG_ENTRY *Ent;
   uint32_t i;

   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_KEY);
   memset(build_stream, 0xCD, sizeof(build_stream));
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "build key ok: %s %s %u", vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(Priv.Magic == RKG_VID_SUB_PRIV_MAGIC, "build key magic");
   CHECK(Priv.Version == RKG_VID_SUB_PRIV_VERSION, "build key version");
   CHECK(Priv.Unit == VCODEC_WTAB_UNIT_VDPU981, "build key unit %u",
         Priv.Unit);
   CHECK(Priv.Format == VCODEC_WTAB_FMT_AV1, "build key format %u",
         Priv.Format);
   CHECK(Priv.Count == 218u, "build key count %u", Priv.Count);
   CHECK(vcodec_wtab_check(&Priv, 0u, 0u, &W) == VCODEC_WTAB_OK,
         "build key check %s %s", vcodec_wtab_reason_name(W.Code),
         W.Field != NULL ? W.Field : "(null)");

   /* 条目按偏移升序、没有重复：218 条与可写表的条数相同，核对通过即覆盖了
    * 全部可写偏移。 */
   for (i = 1u; i < Priv.Count; i++) {
      CHECK(Priv.Entry[i - 1u].Reg < Priv.Entry[i].Reg,
            "build key order at %u: 0x%03x then 0x%03x", i,
            Priv.Entry[i - 1u].Reg, Priv.Entry[i].Reg);
   }

   check_entries("build key", &Priv, build_key_expected,
                 (uint32_t)(sizeof(build_key_expected) /
                            sizeof(build_key_expected[0])));

   /* 码流补零：1000 到 align(1000, 16) = 1008 的 8 个字节清 0，前一个字节不动。 */
   for (i = 1000u; i < 1008u; i++)
      CHECK(build_stream[i] == 0u, "build key pad %u = %u", i, build_stream[i]);
   CHECK(build_stream[999] == 0xCDu, "build key pad keeps payload");

   /* 入口负责的寄存器。 */
   Ent = build_find(&Priv, VDPU981_REG_STREAM_LEN);
   CHECK(Ent != NULL && Ent->Value == 1000u, "build key stream len");
   Ent = build_find(&Priv, VDPU981_REG_STREAM_BUF_LEN);
   CHECK(Ent != NULL && Ent->Value == 1008u, "build key buffer len");
   Ent = build_find(&Priv, VDPU981_REG_STREAM_START);
   CHECK(Ent != NULL && Ent->Value == 0u, "build key stream start");
   /* 超时：周期数 0xfffffff、覆盖位 1，出自主线
    * rockchip_vpu981_hw_av1_dec.c 与 MPP hal_av1d_vdpu.c。 */
   Ent = build_find(&Priv, VDPU981_REG_TIMEOUT_EXT);
   CHECK(Ent != NULL && Ent->Value == 0x8FFFFFFFu, "build key timeout ext %08x",
         Ent != NULL ? Ent->Value : 0u);
   Ent = build_find(&Priv, VDPU981_REG_TIMEOUT);
   CHECK(Ent != NULL && Ent->Value == 0x8FFFFFFFu, "build key timeout %08x",
         Ent != NULL ? Ent->Value : 0u);

   /* 参数段的固定值与尺寸：解码方式 17、输出不压缩、写运动矢量；参考帧数 0；
    * 宽高以 8 像素为单位是 44 与 36。 */
   Ent = build_find(&Priv, VDPU981_REG_MODE);
   CHECK(Ent != NULL && ((Ent->Value >> VDPU981_MODE_CODEC_SHIFT) & 0x1Fu) ==
         VDPU981_CODEC_AV1, "build key dec mode");
   CHECK(Ent != NULL &&
         ((Ent->Value >> VDPU981_MODE_OUT_UNCOMPRESSED_SHIFT) & 1u) == 1u,
         "build key uncompressed");
   CHECK(Ent != NULL &&
         ((Ent->Value >> VDPU981_MODE_WRITE_MV_SHIFT) & 1u) == 1u,
         "build key write mv");
   Ent = build_find(&Priv, VDPU981_REG_PIC_INFO);
   CHECK(Ent != NULL &&
         (Ent->Value & 0xFu) == 0u, "build key ref frames");
   CHECK(Ent != NULL &&
         ((Ent->Value >> VDPU981_PIC_WIDTH_CB_SHIFT) & 0x1FFFu) == 44u,
         "build key width cb");
   CHECK(Ent != NULL &&
         ((Ent->Value >> VDPU981_PIC_HEIGHT_CB_SHIFT) & 0x1FFFu) == 36u,
         "build key height cb");

   /* 后处理器的字段与寄存器 260 全 0。 */
   Ent = build_find(&Priv, VDPU981_REG_PP_CTRL);
   CHECK(Ent != NULL && Ent->Value == 0u, "build key pp ctrl");
   Ent = build_find(&Priv, VDPU981_REG_PP_OUT);
   CHECK(Ent != NULL && (Ent->Value & 1u) == 1u, "build key pp out");
   Ent = build_find(&Priv, VDPU981_REG_PP_FORMAT);
   CHECK(Ent != NULL &&
         ((Ent->Value >> VDPU981_PP_OUT_FORMAT_SHIFT) & 0x1Fu) ==
         VCODEC_AV1_PP_FORMAT_NV12, "build key pp format");
   Ent = build_find(&Priv, VDPU981_REG_PP_STRIDE);
   CHECK(Ent != NULL && (Ent->Value & 0xFFFFu) == 352u &&
         (Ent->Value >> 16) == 352u, "build key pp stride");
   Ent = build_find(&Priv, VDPU981_REG_PP_IN_DIM);
   CHECK(Ent != NULL && (Ent->Value & 0xFFFFu) == 144u &&
         (Ent->Value >> 16) == 176u, "build key pp in dim");
   Ent = build_find(&Priv, VDPU981_REG_PP_OUT_DIM);
   CHECK(Ent != NULL && (Ent->Value & 0xFFFFu) == 288u &&
         (Ent->Value >> 16) == 352u, "build key pp out dim");

   /* 当前帧的三个地址标地址标志；帧内帧的七个参考按普通值写当前帧地址。 */
   Ent = build_find(&Priv, VDPU981_ADDR_CUR_LUMA_LO);
   CHECK(Ent != NULL && Ent->Value == 0x10000000u &&
         (Ent->Flags & RKG_VID_REG_F_IOVA) != 0u, "build key cur luma");
   Ent = build_find(&Priv, VDPU981_ADDR_REF_LUMA_LO(0u));
   CHECK(Ent != NULL && Ent->Value == 0x10000000u &&
         (Ent->Flags & RKG_VID_REG_F_IOVA) == 0u, "build key ref0 luma");
   Ent = build_find(&Priv, VDPU981_ADDR_REF_CHROMA_LO(0u));
   CHECK(Ent != NULL && Ent->Value == 0x10020000u &&
         (Ent->Flags & RKG_VID_REG_F_IOVA) == 0u, "build key ref0 chroma");
   Ent = build_find(&Priv, VDPU981_ADDR_REF_MV_LO(0u));
   CHECK(Ent != NULL && Ent->Value == 0x10040000u &&
         (Ent->Flags & RKG_VID_REG_F_IOVA) == 0u, "build key ref0 mv");
   Ent = build_find(&Priv, VDPU981_ADDR_SEG_MAP_LO);
   CHECK(Ent != NULL && Ent->Value == 0u &&
         (Ent->Flags & RKG_VID_REG_F_IOVA) == 0u, "build key seg map");
   Ent = build_find(&Priv, VDPU981_ADDR_GRAIN_LO);
   CHECK(Ent != NULL && Ent->Value == 0u &&
         (Ent->Flags & RKG_VID_REG_F_IOVA) == 0u, "build key grain");

   /* 出参。 */
   CHECK(Out.PrimaryRefTexture == VCODEC_AV1_INVALID_TEXTURE,
         "build key primary ref %u", Out.PrimaryRefTexture);
   CHECK(Out.DefaultCdf == 1u, "build key default cdf");
   CHECK(Out.MissingRefs == 0u, "build key missing %u", Out.MissingRefs);
   CHECK(Out.TileCount == 1u, "build key tile count");
   CHECK(Out.TileSizeBytes == 4u, "build key tile size bytes");
   CHECK(Out.ApplyGrain == 0u, "build key grain");

   /* 出参可省。 */
   CHECK(vcodec_av1_build_ex(&In, NULL, NULL) == VCODEC_AV1_BUILD_OK,
         "build key null out");
}

/* 入口把 In->TileSizeBytes 透传给 tile 段：test1019 形状（2×2、4 个独立单 tile
 * 组、码流无大小字段前缀，帧头 tile_size_bytes_minus_1 = 1）显式 2 写 TileSizeBytes=2
 * 与寄存器 TILE_SIZE_MAG=1；显式 0 仍回退 4；大于 4 以 REJ_TILE 拒绝。 */
static void
test_build_tile_size_bytes (void)
{
   VCODEC_AV1_BUILD_IN In;
   VCODEC_AV1_BUILD_OUT Out;
   VCODEC_AV1_ERROR E;
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[4];
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   RKG_VID_SUB_PRIV Priv;
   const RKG_VID_REG_ENTRY *Ent;
   uint32_t i;

   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_KEY);
   Pp.width = 110u;
   Pp.height = 1082u;
   Pp.bitdepth = VCODEC_AV1_BIT_DEPTH_10;
   Pp.tiles.cols = 2u;
   Pp.tiles.rows = 2u;
   Pp.tiles.context_update_id = 0u;
   Pp.tiles.widths[0] = 1u;
   Pp.tiles.widths[1] = 1u;
   Pp.tiles.heights[0] = 9u;
   Pp.tiles.heights[1] = 8u;
   memset(Tiles, 0, sizeof(Tiles));
   for (i = 0u; i < 4u; i++) {
      Tiles[i].DataOffset = 7u + i * 27u;
      Tiles[i].DataSize = 20u;
      Tiles[i].anchor_frame = VCODEC_AV1_ANCHOR_NONE;
   }
   In.TileCount = 4u;
   In.StreamLength = 108u;
   In.OutputFormat = VCODEC_AV1_PP_FORMAT_P010;
   In.OutputStride = 224u;
   In.OutputHeightAligned = 1088u;
   memset(build_stream, 0, sizeof(build_stream));
   In.TileSizeBytes = 2u;
   build_fit_layout(&In);

   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "build tile size explicit 2: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(Out.TileCount == 4u && Out.TileSizeBytes == 2u,
         "build tile size explicit 2 out %u/%u", Out.TileCount,
         Out.TileSizeBytes);
   Ent = build_find(&Priv, VDPU981_REG_CODING);
   CHECK(Ent != NULL &&
         ((Ent->Value >> VDPU981_TILE_SIZE_MAG_SHIFT) &
          ((1u << VDPU981_TILE_SIZE_MAG_WIDTH) - 1u)) == 1u,
         "build tile size explicit 2 mag %u",
         Ent != NULL ? (Ent->Value >> VDPU981_TILE_SIZE_MAG_SHIFT) & 3u : 0u);

   In.TileSizeBytes = 0u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "build tile size fallback: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(Out.TileSizeBytes == 4u, "build tile size fallback out %u",
         Out.TileSizeBytes);
   Ent = build_find(&Priv, VDPU981_REG_CODING);
   CHECK(Ent != NULL &&
         ((Ent->Value >> VDPU981_TILE_SIZE_MAG_SHIFT) &
          ((1u << VDPU981_TILE_SIZE_MAG_WIDTH) - 1u)) == 3u,
         "build tile size fallback mag %u",
         Ent != NULL ? (Ent->Value >> VDPU981_TILE_SIZE_MAG_SHIFT) & 3u : 0u);

   In.TileSizeBytes = 5u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_TILE,
         "build tile size 5 reject");
   CHECK(E.Code == VCODEC_AV1_BUILD_REJ_TILE && E.Field != NULL &&
         strcmp(E.Field, "tile_size_bytes") == 0 && E.Value == 5u,
         "build tile size 5 reason %s %u",
         E.Field != NULL ? E.Field : "(null)", E.Value);
}

static void
test_build_inter (void)
{
   VCODEC_AV1_BUILD_IN In;
   VCODEC_AV1_BUILD_OUT Out;
   VCODEC_AV1_ERROR E;
   VCODEC_WTAB_ERROR W;
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[1];
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   RKG_VID_SUB_PRIV Priv;
   const RKG_VID_REG_ENTRY *Ent;
   uint32_t i;

   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_INTER);
   memset(build_stream, 0xCD, sizeof(build_stream));
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "build inter ok: %s %s %u", vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);

   CHECK(Priv.Count == 218u, "build inter count %u", Priv.Count);
   CHECK(vcodec_wtab_check(&Priv, 0u, 0u, &W) == VCODEC_WTAB_OK,
         "build inter check %s %s", vcodec_wtab_reason_name(W.Code),
         W.Field != NULL ? W.Field : "(null)");
   check_entries("build inter", &Priv, build_inter_expected,
                 (uint32_t)(sizeof(build_inter_expected) /
                            sizeof(build_inter_expected[0])));

   /* 参考帧数 7；七个参考的亮度地址是 0x11000000 + i × 0x100000。 */
   Ent = build_find(&Priv, VDPU981_REG_PIC_INFO);
   CHECK(Ent != NULL && (Ent->Value & 0xFu) == 7u, "build inter ref frames %u",
         Ent != NULL ? (Ent->Value & 0xFu) : 0u);
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      Ent = build_find(&Priv, VDPU981_ADDR_REF_LUMA_LO(i));
      CHECK(Ent != NULL && Ent->Value == 0x11000000u + i * 0x00100000u &&
            (Ent->Flags & RKG_VID_REG_F_IOVA) != 0u,
            "build inter ref%u luma %08x", i, Ent != NULL ? Ent->Value : 0u);
      Ent = build_find(&Priv, VDPU981_ADDR_REF_CHROMA_LO(i));
      CHECK(Ent != NULL && Ent->Value == 0x11020000u + i * 0x00100000u,
            "build inter ref%u chroma %08x", i,
            Ent != NULL ? Ent->Value : 0u);
      Ent = build_find(&Priv, VDPU981_ADDR_REF_MV_LO(i));
      CHECK(Ent != NULL && Ent->Value == 0x11040000u + i * 0x00100000u,
            "build inter ref%u mv %08x", i, Ent != NULL ? Ent->Value : 0u);
   }

   /* 出参：primary ref 是槽 0 的纹理号 20，不用默认 CDF。 */
   CHECK(Out.PrimaryRefTexture == 20u, "build inter primary ref %u",
         Out.PrimaryRefTexture);
   CHECK(Out.DefaultCdf == 0u, "build inter default cdf");
   CHECK(Out.MissingRefs == 0u, "build inter missing %u", Out.MissingRefs);
   CHECK(Out.TileCount == 1u, "build inter tile count");
   CHECK(Out.TileSizeBytes == 4u, "build inter tile size bytes");

   /* 缺失参考：把参考 3 的表面置为无效，参考帧数减为 6，缺失位图的 bit3 置位，
    * 参考 3 的地址填当前帧但仍标地址标志（硬件会读这七个寄存器）。 */
   Surfaces[23].Valid = 0u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "build inter missing ok");
   CHECK(Out.MissingRefs == (1u << 3), "build inter missing mask %u",
         Out.MissingRefs);
   Ent = build_find(&Priv, VDPU981_REG_PIC_INFO);
   CHECK(Ent != NULL && (Ent->Value & 0xFu) == 6u, "build inter ref frames 6");
   Ent = build_find(&Priv, VDPU981_ADDR_REF_LUMA_LO(3u));
   CHECK(Ent != NULL && Ent->Value == 0x10000000u &&
         (Ent->Flags & RKG_VID_REG_F_IOVA) != 0u,
         "build inter missing ref3 luma %08x", Ent != NULL ? Ent->Value : 0u);

   /* 故障用例：超时阈值写 1，两个超时寄存器的周期字段是 1、覆盖位仍为 1。 */
   In.TimeoutThreshold = 1u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "build inter fault ok");
   Ent = build_find(&Priv, VDPU981_REG_TIMEOUT_EXT);
   CHECK(Ent != NULL && Ent->Value == 0x80000001u, "build inter fault timeout ext");
   Ent = build_find(&Priv, VDPU981_REG_TIMEOUT);
   CHECK(Ent != NULL && Ent->Value == 0x80000001u, "build inter fault timeout");
}

/* 超时的两种写法。
 *
 * TimeoutThreshold 为 0 时，318、319 两个寄存器都写周期数 0xfffffff 并置覆盖位，
 * 合成 0x8fffffff，与像素数无关。期望值出自主线
 * rockchip_vpu981_hw_av1_dec.c（av1_ext_timeout_cycles 与
 * av1_timeout_cycles 写 0xfffffff，两个 override_e 写 1）与 MPP
 * hal_av1d_vdpu.c（swreg318、swreg319 同样写 0xfffffff 与 1）。取
 * 1856×1088、1920×1088（VDPU381 四档里 1080P 档的上界两侧）、2048×1152 与
 * 4096×2304（布局的上限）四种尺寸，核对都写同一个值。
 *
 * TimeoutThreshold 非 0 时原样写周期数：写 1 时为 0x80000001；写 0xffffffff 时
 * 31 位的周期字段截成 0x7fffffff，覆盖位仍为 1，合成 0xffffffff。 */
static void
test_build_timeout (void)
{
   static uint8_t BigDec[1u << 20];
   static const struct {
      uint32_t Width, Height, TileW, TileH;
   } Sizes[] = {
      { 1856u, 1088u, 29u, 17u },
      { 1920u, 1088u, 30u, 17u },
      { 2048u, 1152u, 32u, 18u },
      { 4096u, 2304u, 64u, 36u },
   };
   static const struct {
      uint32_t Override, Value;
   } Overrides[] = {
      { 1u,          0x80000001u },
      { 0xFFFFFFFFu, 0xFFFFFFFFu },
   };
   VCODEC_AV1_BUILD_IN In;
   VCODEC_AV1_BUILD_OUT Out;
   VCODEC_AV1_ERROR E;
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[1];
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   RKG_VID_SUB_PRIV Priv;
   const RKG_VID_REG_ENTRY *Ent;
   uint32_t i;

   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_KEY);
   In.DecCpu = BigDec;

   for (i = 0u; i < sizeof(Sizes) / sizeof(Sizes[0]); i++) {
      Pp.width = Sizes[i].Width;
      Pp.height = Sizes[i].Height;
      Pp.tiles.widths[0] = Sizes[i].TileW;
      Pp.tiles.heights[0] = Sizes[i].TileH;
      In.OutputStride = Sizes[i].Width;
      In.OutputHeightAligned = Sizes[i].Height;
      In.TimeoutThreshold = 0u;
      build_fit_layout(&In);
      CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
            "build timeout %ux%u ok: %s %s %u", Sizes[i].Width,
            Sizes[i].Height, vcodec_av1_build_reason_name(E.Code),
            E.Field != NULL ? E.Field : "(null)", E.Value);
      Ent = build_find(&Priv, VDPU981_REG_TIMEOUT_EXT);
      CHECK(Ent != NULL && Ent->Value == 0x8FFFFFFFu,
            "build timeout %ux%u ext %08x", Sizes[i].Width, Sizes[i].Height,
            Ent != NULL ? Ent->Value : 0u);
      Ent = build_find(&Priv, VDPU981_REG_TIMEOUT);
      CHECK(Ent != NULL && Ent->Value == 0x8FFFFFFFu,
            "build timeout %ux%u %08x", Sizes[i].Width, Sizes[i].Height,
            Ent != NULL ? Ent->Value : 0u);
   }

   for (i = 0u; i < sizeof(Overrides) / sizeof(Overrides[0]); i++) {
      In.TimeoutThreshold = Overrides[i].Override;
      CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
            "build timeout override %08x ok: %s %s %u", Overrides[i].Override,
            vcodec_av1_build_reason_name(E.Code),
            E.Field != NULL ? E.Field : "(null)", E.Value);
      Ent = build_find(&Priv, VDPU981_REG_TIMEOUT_EXT);
      CHECK(Ent != NULL && Ent->Value == Overrides[i].Value,
            "build timeout override %08x ext %08x", Overrides[i].Override,
            Ent != NULL ? Ent->Value : 0u);
      Ent = build_find(&Priv, VDPU981_REG_TIMEOUT);
      CHECK(Ent != NULL && Ent->Value == Overrides[i].Value,
            "build timeout override %08x %08x", Overrides[i].Override,
            Ent != NULL ? Ent->Value : 0u);
   }
}

static void
test_build_reason (void)
{
   VCODEC_AV1_BUILD_IN In;
   VCODEC_AV1_BUILD_OUT Out;
   VCODEC_AV1_ERROR E;
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[1];
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   RKG_VID_SUB_PRIV Priv;
   VCODEC_AV1_BUILD_IN Bad;

   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_INTER);

   CHECK(vcodec_av1_build_ex(NULL, &Out, &E) == VCODEC_AV1_BUILD_REJ_POINTER,
         "build null in");
   CHECK(strcmp(E.Field, "in") == 0, "build null in field %s", E.Field);

   Bad = In;
   Bad.Pp = NULL;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_POINTER &&
         strcmp(E.Field, "pp") == 0, "build null pp");
   Bad = In;
   Bad.Priv = NULL;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_POINTER &&
         strcmp(E.Field, "priv") == 0, "build null priv");
   Bad = In;
   Bad.Surfaces = NULL;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_POINTER &&
         strcmp(E.Field, "surfaces") == 0, "build null surfaces");
   Bad = In;
   Bad.Tiles = NULL;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_POINTER &&
         strcmp(E.Field, "tiles") == 0, "build null tiles");
   Bad = In;
   Bad.StreamCpu = NULL;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_POINTER &&
         strcmp(E.Field, "stream.cpu") == 0, "build null stream");
   Bad = In;
   Bad.DecCpu = NULL;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_POINTER &&
         strcmp(E.Field, "dec.cpu") == 0, "build null dec");
   Bad = In;
   Bad.DecoderLayout = NULL;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_POINTER &&
         strcmp(E.Field, "decoder_layout") == 0 && E.Value == 0u,
         "build null decoder layout");

   /* 不支持的取值：profile 1、位深 12、单色、4:2:2、当前纹理号无效、
    * 超分辨率分母 7。 */
   Pp.seq_profile = 1u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_PROFILE &&
         strcmp(E.Field, "seq_profile") == 0 && E.Value == 1u,
         "build profile");
   Pp.seq_profile = 0u;
   Pp.bitdepth = 12u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_BIT_DEPTH &&
         strcmp(E.Field, "bitdepth") == 0 && E.Value == 12u,
         "build bit depth");
   Pp.bitdepth = VCODEC_AV1_BIT_DEPTH_8;
   Pp.format.mono_chrome = 1u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_CHROMA &&
         strcmp(E.Field, "mono_chrome") == 0, "build mono");
   Pp.format.mono_chrome = 0u;
   Pp.format.subsampling_x = 0u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_CHROMA &&
         strcmp(E.Field, "subsampling_x") == 0, "build subsampling x");
   Pp.format.subsampling_x = 1u;
   Pp.CurrPicTextureIndex = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_CUR_PIC &&
         strcmp(E.Field, "CurrPicTextureIndex") == 0 &&
         E.Value == VCODEC_AV1_INVALID_TEXTURE, "build cur pic");
   Pp.CurrPicTextureIndex = 10u;
   Pp.superres_denom = 7u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_SUPER_RES &&
         strcmp(E.Field, "superres_denom") == 0 && E.Value == 7u,
         "build superres");
   Pp.superres_denom = 8u;

   /* 地址为 0。 */
   Bad = In;
   Bad.StreamGpu = 0u;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_ADDR &&
         strcmp(E.Field, "stream.gpu") == 0, "build stream addr");
   Bad = In;
   Bad.DecGpu = 0u;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_ADDR &&
         strcmp(E.Field, "dec.gpu") == 0, "build dec addr");
   Bad = In;
   Bad.CdfInGpu = 0u;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_ADDR &&
         strcmp(E.Field, "cdf_in.gpu") == 0, "build cdf in addr");
   Bad = In;
   Bad.CdfOutGpu = 0u;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_ADDR &&
         strcmp(E.Field, "cdf_out.gpu") == 0, "build cdf out addr");

   /* 当前帧的三个地址无条件核对：帧间帧的七个参考全部有效时，参考帧段不会
    * 回填当前帧，入口仍须拦住 0 地址，否则会以地址标志把 0 写进 65/99/133。
    * 原因码是"GPU 地址为 0"的 ADDR，不是参考帧段的 REFS。 */
   Surfaces[10].LumaAddr = 0u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_ADDR &&
         strcmp(E.Field, "surface.luma_addr") == 0 && E.Value == 0u,
         "build current luma zero");
   Surfaces[10].LumaAddr = 0x10000000u;
   Surfaces[10].ChromaAddr = 0u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_ADDR &&
         strcmp(E.Field, "surface.chroma_addr") == 0 && E.Value == 0u,
         "build current chroma zero");
   Surfaces[10].ChromaAddr = 0x10020000u;
   Surfaces[10].MvAddr = 0u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_ADDR &&
         strcmp(E.Field, "surface.mv_addr") == 0 && E.Value == 0u,
         "build current mv zero");
   Surfaces[10].MvAddr = 0x10040000u;

   /* 布局、码流容量、tile 与后处理器的拒绝。 */
   Bad = In;
   Bad.OutputStride = 0u;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_LAYOUT &&
         strcmp(E.Field, "stride") == 0, "build layout");
   Bad = In;
   Bad.StreamCapacity = 1000u;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) ==
         VCODEC_AV1_BUILD_REJ_STREAM_CAP &&
         strcmp(E.Field, "stream.capacity") == 0, "build stream cap");
   Bad = In;
   Bad.TileCount = 2u;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_TILE,
         "build tile count");
   Tiles[0].anchor_frame = 1u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_TILE &&
         strcmp(E.Field, "tile.anchor_frame") == 0 && E.Value == 1u,
         "build tile anchor");
   /* 开发板实测的取值：Edge 给非大尺度 tile 写 255，入口正常建表并提交。 */
   Tiles[0].anchor_frame = VCODEC_AV1_ANCHOR_NONE;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "build tile anchor 255");
   Tiles[0].anchor_frame = 0u;
   Bad = In;
   Bad.OutputAddr = 0u;
   CHECK(vcodec_av1_build_ex(&Bad, &Out, &E) == VCODEC_AV1_BUILD_REJ_PP &&
         strcmp(E.Field, "output_addr") == 0, "build pp addr");

   /* 写表核对层的拒绝：预留区盖住解码器级块 0x40000000～0x400FFFFF，按偏移升序
    * 第一条落进区内的地址条目是全局运动（寄存器 83，偏移 0x14C，地址
    * 0x4000C000）。出错结果带该条目的偏移与核对层的原因码 IOVA_RESV。其它结果下
    * 两项都是入口清的 0。 */
   {
      VCODEC_AV1_ERROR X;

      memset(&X, 0xA5, sizeof(X));
      CHECK(vcodec_av1_build_ex(&In, &Out, &X) == VCODEC_AV1_BUILD_OK &&
            X.Code == VCODEC_AV1_BUILD_OK && X.Reg == 0u &&
            X.SubCode == 0u, "build ex ok: reg 0x%x sub %u", X.Reg,
            X.SubCode);
      Bad = In;
      Bad.ResvStart = 0x40000000u;
      Bad.ResvSize = 0x00100000u;
      CHECK(vcodec_av1_build_ex(&Bad, &Out, &X) == VCODEC_AV1_BUILD_REJ_WTAB &&
            X.Code == VCODEC_AV1_BUILD_REJ_WTAB &&
            X.Reg == VDPU981_ADDR_GLOBAL_MODEL_LO &&
            X.SubCode == VCODEC_WTAB_REJ_IOVA_RESV && X.Value == 0x4000C000u &&
            X.Field != NULL && strcmp(X.Field, "entry.value") == 0,
            "build ex wtab: reg 0x%x sub %u value 0x%x", X.Reg, X.SubCode,
            X.Value);
      /* 写表以外的原因码：Reg 与 SubCode 都是 0。 */
      Bad = In;
      Bad.StreamGpu = 0u;
      CHECK(vcodec_av1_build_ex(&Bad, &Out, &X) == VCODEC_AV1_BUILD_REJ_ADDR &&
            X.Reg == 0u && X.SubCode == 0u,
            "build ex addr: reg 0x%x sub %u", X.Reg, X.SubCode);
   }

   /* 原因码的短名。 */
   CHECK(strcmp(vcodec_av1_build_reason_name(VCODEC_AV1_BUILD_OK), "OK") == 0,
         "build reason ok");
   CHECK(strcmp(vcodec_av1_build_reason_name(VCODEC_AV1_BUILD_REJ_POINTER),
                "POINTER") == 0, "build reason pointer");
   CHECK(strcmp(vcodec_av1_build_reason_name(VCODEC_AV1_BUILD_REJ_WTAB),
                "WTAB") == 0, "build reason wtab");
   CHECK(strcmp(vcodec_av1_build_reason_name(VCODEC_AV1_BUILD_REJ_DECODER),
                "DECODER") == 0, "build reason decoder");
   CHECK(strcmp(vcodec_av1_build_reason_name(VCODEC_AV1_BUILD_REJ_TOTAL),
                "?") == 0, "build reason total");
   CHECK(strcmp(vcodec_av1_build_reason_name(99u), "?") == 0,
         "build reason unknown");
}

/*
 * 解码器级布局（DecoderLayout）：
 *   - 352×288、8 位、tile 列 1 建解码器，同尺寸的关键帧与帧间帧出的写表与上面
 *     两例的期望表逐条相同。
 *   - 不给布局（DecoderLayout 为 NULL）：以 POINTER 拒绝，字段 decoder_layout。
 *   - 本帧的高、放大后的宽、位深或 tiles.cols 大于建解码器时的取值时以 DECODER
 *     拒绝，字段与取值写出本帧的那一项。
 *   - 640×480、tile 列 2 建解码器、送 352×288 的帧：通过，行缓冲与定长段的地址取
 *     解码器布局的偏移，不按本帧另算。
 *   - 超分辨率帧（放大宽 352、分母 16、编码宽 176）：后处理器按放大宽写出，行距
 *     192 不小于编码宽、小于放大宽，以 LAYOUT 拒绝 stride。
 *   - primary ref 的表面 Valid 为 0：出参按缺失处理，用默认 CDF（与调用方取 CDF
 *     副本的判定 vcodec_av1_primary_ref_texture 相同）。
 */
static void
test_build_decoder_layout (void)
{
   static uint8_t BigDec[1u << 20];
   VCODEC_AV1_BUILD_IN In;
   VCODEC_AV1_BUILD_OUT Out;
   VCODEC_AV1_ERROR E;
   VCODEC_LAYOUT_ERROR LE;
   VCODEC_AV1_LAYOUT L, Big;
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[1];
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   RKG_VID_SUB_PRIV Priv;
   const RKG_VID_REG_ENTRY *Ent;

   CHECK(vcodec_av1_layout(352u, 288u, VCODEC_AV1_BIT_DEPTH_8, 1u,
                           VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u, 4096u, &L,
                           &LE) == VCODEC_AV1_LAYOUT_OK, "decoder layout 352x288");

   /* 同尺寸：写表与上面两例的期望表相同。 */
   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_KEY);
   In.DecoderLayout = &L;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "decoder layout key ok: %s %s %u", vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   check_entries("decoder layout key", &Priv, build_key_expected,
                 (uint32_t)(sizeof(build_key_expected) /
                            sizeof(build_key_expected[0])));
   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_INTER);
   In.DecoderLayout = &L;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "decoder layout inter ok: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   check_entries("decoder layout inter", &Priv, build_inter_expected,
                 (uint32_t)(sizeof(build_inter_expected) /
                            sizeof(build_inter_expected[0])));

   /* 本帧大于建解码器时的取值：逐项拒绝。行距与对齐高度随帧放大，避免先被后处理
    * 器的核对拦下。 */
   Pp.height = 296u;
   In.OutputHeightAligned = 296u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_DECODER &&
         strcmp(E.Field, "height") == 0 && E.Value == 296u,
         "decoder layout height: %s %s %u", vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Pp.height = 288u;
   In.OutputHeightAligned = 288u;
   Pp.width = 368u;
   In.OutputStride = 368u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_DECODER &&
         strcmp(E.Field, "width") == 0 && E.Value == 368u,
         "decoder layout width: %s %s %u", vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Pp.width = 352u;
   Pp.bitdepth = VCODEC_AV1_BIT_DEPTH_10;
   In.OutputFormat = VCODEC_AV1_PP_FORMAT_P010;
   In.OutputStride = 704u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_DECODER &&
         strcmp(E.Field, "bitdepth") == 0 && E.Value == 10u,
         "decoder layout bitdepth: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Pp.bitdepth = VCODEC_AV1_BIT_DEPTH_8;
   In.OutputFormat = VCODEC_AV1_PP_FORMAT_NV12;
   In.OutputStride = 352u;
   Pp.tiles.cols = 2u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_DECODER &&
         strcmp(E.Field, "tiles.cols") == 0 && E.Value == 2u,
         "decoder layout tile cols: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Pp.tiles.cols = 1u;
   /* 逐帧编码宽的下界放宽到 VCODEC_AV1_FRAME_MIN_DIM（16）：15×424 按布局拒绝。 */
   Pp.width = 15u;
   Pp.height = 424u;
   In.OutputStride = 16u;
   In.OutputHeightAligned = 424u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_LAYOUT &&
         strcmp(E.Field, "coded_width") == 0 && E.Value == 15u,
         "decoder layout min width: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Pp.width = 352u;
   Pp.height = 288u;
   In.OutputStride = 352u;
   In.OutputHeightAligned = 288u;

   /* 大解码器、小帧：地址取解码器布局的偏移。 */
   CHECK(vcodec_av1_layout(640u, 480u, VCODEC_AV1_BIT_DEPTH_8, 2u,
                           VCODEC_AV1_PP_FORMAT_NV12, 640u, 480u, 4096u, &Big,
                           &LE) == VCODEC_AV1_LAYOUT_OK, "decoder layout 640x480");
   CHECK(Big.Dec.Size <= sizeof(BigDec), "decoder layout 640x480 size %llu",
         (unsigned long long)Big.Dec.Size);
   CHECK(Big.Dec.Cdef.Offset != L.Dec.Cdef.Offset &&
         Big.Dec.TileInfo.Offset != L.Dec.TileInfo.Offset,
         "decoder layout 640x480 offsets differ from 352x288");
   In.DecoderLayout = &Big;
   In.DecCpu = BigDec;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "decoder layout big ok: %s %s %u", vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Ent = build_find(&Priv, VDPU981_ADDR_CDEF_COL_LO);
   CHECK(Ent != NULL && Ent->Value == 0x40000000u + Big.Dec.Cdef.Offset,
         "decoder layout big cdef %08x", Ent != NULL ? Ent->Value : 0u);
   Ent = build_find(&Priv, VDPU981_ADDR_LR_COL_LO);
   CHECK(Ent != NULL && Ent->Value == 0x40000000u + Big.Dec.Lr.Offset,
         "decoder layout big lr %08x", Ent != NULL ? Ent->Value : 0u);
   Ent = build_find(&Priv, VDPU981_ADDR_TILE_INFO_LO);
   CHECK(Ent != NULL && Ent->Value == 0x40000000u + Big.Dec.TileInfo.Offset,
         "decoder layout big tile info %08x", Ent != NULL ? Ent->Value : 0u);
   Ent = build_find(&Priv, VDPU981_ADDR_MC_SYNC_CUR_LO);
   CHECK(Ent != NULL && Ent->Value == 0x40000000u + Big.Dec.McSync.Offset,
         "decoder layout big mc sync %08x", Ent != NULL ? Ent->Value : 0u);
   /* tile 信息块写在解码器布局的偏移处：第 0 项的宽 6、高 5 个超块。 */
   CHECK(BigDec[Big.Dec.TileInfo.Offset] == 6u &&
         BigDec[Big.Dec.TileInfo.Offset + 4u] == 5u,
         "decoder layout big tile info entry %u %u",
         BigDec[Big.Dec.TileInfo.Offset], BigDec[Big.Dec.TileInfo.Offset + 4u]);
   /* 后处理器仍按本帧写：输出宽高 352×288。 */
   Ent = build_find(&Priv, VDPU981_REG_PP_OUT_DIM);
   CHECK(Ent != NULL && (Ent->Value & 0xFFFFu) == 288u &&
         (Ent->Value >> 16) == 352u, "decoder layout big pp out dim");

   /* 逐帧 55×424（argon_filmgrain_10_test1019 的尺寸）：宽小于 64 也放行，逐帧
    * 下界是 16；解码器布局取上面 640×480 的 Big。 */
   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_KEY);
   Pp.width = 55u;
   Pp.height = 424u;
   Pp.tiles.widths[0] = 1u;   /* ceil(55 / 64) */
   Pp.tiles.heights[0] = 7u;  /* ceil(424 / 64) */
   Surfaces[10].Width = 55u;
   Surfaces[10].Height = 424u;
   In.OutputStride = 64u;
   In.OutputHeightAligned = 424u;
   In.DecoderLayout = &Big;
   In.DecCpu = BigDec;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "decoder layout 55x424 ok: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Ent = build_find(&Priv, VDPU981_REG_PP_OUT_DIM);
   /* 奇数宽 55 的后处理器输出宽按 2 × ceil(55 / 2) = 56 写。 */
   CHECK(Ent != NULL && (Ent->Value & 0xFFFFu) == 424u &&
         (Ent->Value >> 16) == 56u, "decoder layout 55x424 pp out dim");

   /* 超分辨率：后处理器按放大宽核对行距。 */
   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_KEY);
   Pp.coding.superres = 1u;
   Pp.superres_denom = 16u;
   CHECK(vcodec_av1_coded_width(&Pp) == 176u, "superres coded width %u",
         vcodec_av1_coded_width(&Pp));
   In.OutputStride = 192u;
   In.DecoderLayout = NULL;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_POINTER &&
         strcmp(E.Field, "decoder_layout") == 0,
         "superres without decoder layout: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   In.DecoderLayout = &L;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_REJ_LAYOUT &&
         strcmp(E.Field, "stride") == 0 && E.Value == 192u,
         "superres stride with decoder layout: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   In.OutputStride = 352u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "superres stride 352 ok: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);

   /* primary ref 的表面已作废：按缺失处理，用默认 CDF。 */
   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_INTER);
   In.DecoderLayout = &L;
   Surfaces[20].Valid = 0u;
   CHECK(vcodec_av1_primary_ref_texture(&Pp, Surfaces) ==
         VCODEC_AV1_INVALID_TEXTURE, "primary ref invalid surface");
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "primary ref invalid build ok: %s %s %u",
         vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(Out.PrimaryRefTexture == VCODEC_AV1_INVALID_TEXTURE &&
         Out.DefaultCdf == 1u, "primary ref invalid out %u %u",
         Out.PrimaryRefTexture, Out.DefaultCdf);
   Surfaces[20].Valid = 1u;
   CHECK(vcodec_av1_primary_ref_texture(&Pp, Surfaces) == 20u,
         "primary ref valid surface");
   Pp.frame_refs[0].Index = 8u;
   CHECK(vcodec_av1_primary_ref_texture(&Pp, Surfaces) ==
         VCODEC_AV1_INVALID_TEXTURE, "primary ref slot 8");
   Pp.frame_refs[0].Index = 0u;
   Pp.RefFrameMapTextureIndex[0] = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(vcodec_av1_primary_ref_texture(&Pp, Surfaces) ==
         VCODEC_AV1_INVALID_TEXTURE, "primary ref texture 0xFF");
   Pp.RefFrameMapTextureIndex[0] = 20u;
   Pp.primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;
   CHECK(vcodec_av1_primary_ref_texture(&Pp, Surfaces) ==
         VCODEC_AV1_INVALID_TEXTURE, "primary ref none");
}

/*
 * 段图读地址与错误恢复位经入口的结果（352×288 帧间帧，解码器级布局 352×288）：
 *   - 分段启用、primary ref（纹理号 20）与本帧网格相同：寄存器 81 是该表面的 mv
 *     区，标地址标志，use_temporal3_mvs 为 1，全 0 段图区不动。
 *   - primary ref 的 MI 网格是 176×144 的 44 × 36：寄存器 81 指向解码器级块的全 0
 *     段图区并标地址标志，这一区被清 0，区外的字节不动，use_temporal3_mvs 为 0。
 *   - 帧间帧 primary_ref_frame 为 7、use_ref_frame_mvs 为 1：错误恢复位为 0，
 *     时间运动矢量位为 1。
 */
static void
test_build_segmap_er (void)
{
   static uint8_t BigDec[1u << 20];
   VCODEC_AV1_BUILD_IN In;
   VCODEC_AV1_BUILD_OUT Out;
   VCODEC_AV1_ERROR E;
   VCODEC_LAYOUT_ERROR LE;
   VCODEC_AV1_LAYOUT L;
   VCODEC_WTAB_ERROR W;
   DXVA_PicParams_AV1 Pp;
   DXVA_Tile_AV1 Tiles[1];
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   RKG_VID_SUB_PRIV Priv;
   const RKG_VID_REG_ENTRY *Ent;
   uint64_t i, Zeros;

   CHECK(vcodec_av1_layout(352u, 288u, VCODEC_AV1_BIT_DEPTH_8, 1u,
                           VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u, 4096u, &L,
                           &LE) == VCODEC_AV1_LAYOUT_OK, "segmap layout");
   CHECK(L.Dec.SegMapZero.Size == 32768u &&
         L.Dec.SegMapZero.Offset + L.Dec.SegMapZero.Size == L.Dec.Size &&
         L.Dec.Size < sizeof(BigDec), "segmap layout zero area %llu at %llu",
         (unsigned long long)L.Dec.SegMapZero.Size,
         (unsigned long long)L.Dec.SegMapZero.Offset);

   make_build(&In, &Pp, Tiles, Surfaces, &Priv, VCODEC_AV1_FRAME_TYPE_INTER);
   In.DecoderLayout = &L;
   In.DecCpu = BigDec;
   memset(BigDec, 0xCD, sizeof(BigDec));
   Pp.segmentation.enabled = 1u;

   /* 网格相同：读 primary ref 的 mv 区。 */
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "segmap same ok: %s %s %u", vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Ent = build_find(&Priv, VDPU981_ADDR_SEG_MAP_LO);
   CHECK(Ent != NULL && Ent->Value == 0x11040000u &&
         (Ent->Flags & RKG_VID_REG_F_IOVA) != 0u, "segmap same reg81 %08x",
         Ent != NULL ? Ent->Value : 0u);
   Ent = build_find(&Priv, VDPU981_REG_MV_MODE);
   CHECK(Ent != NULL && ((Ent->Value >> VDPU981_TEMPORAL_REF3_SHIFT) & 1u) == 1u,
         "segmap same temporal3");
   CHECK(BigDec[L.Dec.SegMapZero.Offset] == 0xCDu,
         "segmap same leaves the zero area alone");

   /* 网格不同：读全 0 段图区。 */
   Surfaces[20].MiCols = 44u;
   Surfaces[20].MiRows = 36u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "segmap resized ok: %s %s %u", vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(vcodec_wtab_check(&Priv, 0u, 0u, &W) == VCODEC_WTAB_OK,
         "segmap resized wtab %s", vcodec_wtab_reason_name(W.Code));
   Ent = build_find(&Priv, VDPU981_ADDR_SEG_MAP_LO);
   CHECK(Ent != NULL && Ent->Value == 0x40000000u + L.Dec.SegMapZero.Offset &&
         (Ent->Flags & RKG_VID_REG_F_IOVA) != 0u, "segmap resized reg81 %08x",
         Ent != NULL ? Ent->Value : 0u);
   Ent = build_find(&Priv, VDPU981_REG_MV_MODE);
   CHECK(Ent != NULL && ((Ent->Value >> VDPU981_TEMPORAL_REF3_SHIFT) & 1u) == 0u,
         "segmap resized temporal3");
   Zeros = 0u;
   for (i = 0u; i < L.Dec.SegMapZero.Size; i++) {
      if (BigDec[L.Dec.SegMapZero.Offset + i] == 0u)
         Zeros++;
   }
   CHECK(Zeros == L.Dec.SegMapZero.Size, "segmap zero area %llu of %llu",
         (unsigned long long)Zeros, (unsigned long long)L.Dec.SegMapZero.Size);
   CHECK(BigDec[L.Dec.SegMapZero.Offset - 1u] == 0xCDu &&
         BigDec[L.Dec.SegMapZero.Offset + L.Dec.SegMapZero.Size] == 0xCDu,
         "segmap zero area bounds");
   Surfaces[20].MiCols = 88u;
   Surfaces[20].MiRows = 72u;
   Pp.segmentation.enabled = 0u;

   /* 帧间帧、primary_ref_frame 为 7、use_ref_frame_mvs 为 1：不是错误恢复帧。 */
   Pp.primary_ref_frame = VCODEC_AV1_PRIMARY_REF_NONE;
   Pp.coding.use_ref_frame_mvs = 1u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "er build ok: %s %s %u", vcodec_av1_build_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   Ent = build_find(&Priv, VDPU981_REG_FRAME_FLAGS);
   CHECK(Ent != NULL &&
         ((Ent->Value >> VDPU981_FLAG_ERROR_RESILIENT_SHIFT) & 1u) == 0u &&
         ((Ent->Value >> VDPU981_FLAG_TEMPORAL_MVP_SHIFT) & 1u) == 1u,
         "er primary 7 with ref frame mvs %08x", Ent != NULL ? Ent->Value : 0u);
   Pp.coding.use_ref_frame_mvs = 0u;
   CHECK(vcodec_av1_build_ex(&In, &Out, &E) == VCODEC_AV1_BUILD_OK,
         "er build without mvs ok");
   Ent = build_find(&Priv, VDPU981_REG_FRAME_FLAGS);
   CHECK(Ent != NULL &&
         ((Ent->Value >> VDPU981_FLAG_ERROR_RESILIENT_SHIFT) & 1u) == 1u,
         "er primary 7 without ref frame mvs %08x",
         Ent != NULL ? Ent->Value : 0u);
}

int
main (void)
{
   test_field_table();
   test_pack();
   test_pack_second_half();
   test_segment_regs();
   test_address_regs();
   test_constants();
   test_layout_ref();
   test_layout_pp();
   test_layout_dec();
   test_layout_job();
   test_layout_stream();
   test_layout_reject();
   test_build_key();
   test_build_tile_size_bytes();
   test_build_inter();
   test_build_timeout();
   test_build_reason();
   test_build_decoder_layout();
   test_build_segmap_er();

   if (failures) {
      printf("vcodec_av1: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_av1: all passed\n");
   return 0;
}
