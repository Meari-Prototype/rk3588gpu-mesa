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
 * 文档：VID-REG-AV1
 */

#include <stdio.h>
#include <string.h>

#include "vdpu981_regs.h"
#include "vcodec_av1.h"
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

#define FIELD(Reg, Name) (Reg), VDPU981_##Name##_SHIFT, VDPU981_##Name##_WIDTH

/* 从写表的寄存器值里取回一个字段：Reg 是 VDPU981_REG_x 的字节偏移。 */
#define REGVAL(Set, Reg, Name)                                                 \
   (((Set).Value[(VDPU981_##Reg) >> 2] >> VDPU981_##Name##_SHIFT) &            \
    ((1u << VDPU981_##Name##_WIDTH) - 1u))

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

/* 算一份布局并检查成功。 */
static VCODEC_AV1_LAYOUT
layout_ok (uint32_t Width, uint32_t Height, uint32_t BitDepth,
           uint32_t TileCols, uint32_t Format, uint32_t Stride,
           uint32_t HeightAligned, uint32_t StreamLength)
{
   VCODEC_AV1_LAYOUT   L;
   VCODEC_LAYOUT_ERROR E;

   memset(&L, 0, sizeof(L));
   CHECK(vcodec_av1_layout(Width, Height, BitDepth, TileCols, Format, Stride,
                           HeightAligned, StreamLength, &L, &E) ==
         VCODEC_AV1_LAYOUT_OK,
         "%ux%u depth %u cols %u: rejected with %s (field %s, value %u)",
         Width, Height, BitDepth, TileCols,
         vcodec_av1_layout_reason_name(E.Code),
         E.Field != NULL ? E.Field : "(null)", E.Value);
   CHECK(E.Code == VCODEC_AV1_LAYOUT_OK, "out code %u", E.Code);
   return L;
}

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
 * 表面表与跨帧推导（vcodec_av1_state.c）的主机单测。期望值按 AV1 规范
 * 5.9.2、5.9.3、5.9.14、5.9.22 手算，覆盖 order_hint_bits 0、7、8、order
 * hint 回绕、skip mode 有与没有前后参考，以及 SDK 结构里“未定、未指定”一类
 * 取值逐个输入。
 * ------------------------------------------------------------------ */

/* 一份帧间帧：七个 frame_refs 的 Index 依次是 0～6，八个 DPB 槽的纹理号
 * 依次是 20～27，当前帧的纹理号是 10；order hint 与位数在用例里改。 */
static void
make_state_pp (DXVA_PicParams_AV1 *Pp)
{
   uint32_t i;

   memset(Pp, 0, sizeof(*Pp));
   Pp->width = 352u;
   Pp->height = 288u;
   Pp->bitdepth = VCODEC_AV1_BIT_DEPTH_8;
   Pp->CurrPicTextureIndex = 10u;
   Pp->format.frame_type = VCODEC_AV1_FRAME_TYPE_INTER;
   Pp->order_hint = 100u;
   Pp->order_hint_bits = 8u;
   Pp->coding.reference_mode = 1u;
   Pp->quantization.base_qindex = 40u;
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      Pp->frame_refs[i].Index = (UCHAR)i;
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp->RefFrameMapTextureIndex[i] = (UCHAR)(20u + i);
}

/* 把纹理号 Tex 的表面置成一份已提交、order hint 为 Hint 的有效表面。 */
static void
set_state_surface (VCODEC_AV1_SURFACE *Surfaces, uint32_t Tex,
                   uint32_t Hint)
{
   memset(&Surfaces[Tex], 0, sizeof(Surfaces[Tex]));
   Surfaces[Tex].Width = 352u;
   Surfaces[Tex].Height = 288u;
   Surfaces[Tex].BitDepth = VCODEC_AV1_BIT_DEPTH_8;
   Surfaces[Tex].OrderHint = Hint;
   Surfaces[Tex].Valid = 1u;
}

/* 规范 5.9.3 的 get_relative_dist：手算的回绕与不回绕取值。 */
static void
test_state_relative_dist (void)
{
   uint32_t Bits;

   CHECK(vcodec_av1_relative_dist(10u, 250u, 0u) == 0, "bits0 a");
   CHECK(vcodec_av1_relative_dist(250u, 10u, 0u) == 0, "bits0 b");

   CHECK(vcodec_av1_relative_dist(10u, 5u, 8u) == 5, "bits8 +5");
   CHECK(vcodec_av1_relative_dist(5u, 10u, 8u) == -5, "bits8 -5");
   CHECK(vcodec_av1_relative_dist(100u, 100u, 8u) == 0, "bits8 zero");
   CHECK(vcodec_av1_relative_dist(10u, 250u, 8u) == 16, "bits8 wrap +16");
   CHECK(vcodec_av1_relative_dist(250u, 10u, 8u) == -16, "bits8 wrap -16");
   CHECK(vcodec_av1_relative_dist(0u, 255u, 8u) == 1, "bits8 wrap +1");
   CHECK(vcodec_av1_relative_dist(255u, 0u, 8u) == -1, "bits8 wrap -1");

   CHECK(vcodec_av1_relative_dist(2u, 125u, 7u) == 5, "bits7 wrap +5");
   CHECK(vcodec_av1_relative_dist(125u, 2u, 7u) == -5, "bits7 wrap -5");
   CHECK(vcodec_av1_relative_dist(30u, 100u, 7u) == 58, "bits7 wrap +58");
   CHECK(vcodec_av1_relative_dist(100u, 30u, 7u) == -58, "bits7 wrap -58");

   /* 2～8 位：相邻两个 order hint 的差是 +1 与 −1。 */
   for (Bits = 2u; Bits <= VCODEC_AV1_ORDER_HINT_BITS_MAX; Bits++) {
      CHECK(vcodec_av1_relative_dist(1u, 0u, Bits) == 1, "bits%u +1", Bits);
      CHECK(vcodec_av1_relative_dist(0u, 1u, Bits) == -1, "bits%u -1", Bits);
   }
   /* 1 位时 m = 1，两个方向都是 −1，是规范的退化情形。 */
   CHECK(vcodec_av1_relative_dist(1u, 0u, 1u) == -1, "bits1 degenerate a");
   CHECK(vcodec_av1_relative_dist(0u, 1u, 1u) == -1, "bits1 degenerate b");
   /* 超出 0～8 的取值按 8 处理，位移不越界。 */
   CHECK(vcodec_av1_relative_dist(10u, 250u, 200u) == 16, "bits clamped");
}

/* 规范 5.9.2：七个参考的 OrderHints 与 RefFrameSignBias 手算组合。 */
static void
test_state_sign_bias (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   VCODEC_LAYOUT_ERROR E;
   static const uint32_t Hints[8] = {
      80u, 90u, 120u, 70u, 110u, 100u, 200u, 0u
   };
   /* dist(hint, 100)：−20、−10、+20、−30、+10、0、+100，故符号位是
    * 0、0、1、0、1、0、1。 */
   static const uint32_t Want[7] = { 0u, 0u, 1u, 0u, 1u, 0u, 1u };
   uint32_t i, j;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      set_state_surface(Surfaces, 20u + i, Hints[i]);

   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, &E) ==
         VCODEC_AV1_STATE_OK, "derive ok");
   CHECK(E.Code == VCODEC_AV1_STATE_OK && E.Field == NULL && E.Value == 0u,
         "err cleared on success");
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      CHECK(F.OrderHints[VCODEC_AV1_REF_LAST + i] == Hints[i],
            "orderhints[%u] = %u, want %u", VCODEC_AV1_REF_LAST + i,
            F.OrderHints[VCODEC_AV1_REF_LAST + i], Hints[i]);
      CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i] == Want[i],
            "bias[%u] = %u, want %u", VCODEC_AV1_REF_LAST + i,
            F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i], Want[i]);
   }
   CHECK(F.OrderHints[VCODEC_AV1_REF_INTRA] == 0u &&
         F.RefFrameSignBias[VCODEC_AV1_REF_INTRA] == 0u, "intra slot zero");
   CHECK(F.RefValidMask == 0xFFu, "all eight slots valid");
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      CHECK(F.RefOrderHints[i] == Hints[i], "reforderhints[%u]", i);

   /* order_hint_bits 为 0：符号位全 0，但参考的 order hint 仍从表面表读出。 */
   Pp.order_hint_bits = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "bits0 derive");
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i] == 0u,
            "bits0 bias[%u]", i);
      CHECK(F.OrderHints[VCODEC_AV1_REF_LAST + i] == Hints[i],
            "bits0 orderhints[%u]", i);
   }
   CHECK(F.SkipModeAllowed == 0u, "bits0 skip not allowed");

   /* 帧内帧（KEY 与 INTRA_ONLY）：符号位与 OrderHints 全 0。 */
   for (i = 0u; i < 2u; i++) {
      Pp.order_hint_bits = 8u;
      Pp.format.frame_type = i == 0u ? VCODEC_AV1_FRAME_TYPE_KEY
                                     : VCODEC_AV1_FRAME_TYPE_INTRA_ONLY;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "intra derive %u", i);
      CHECK(F.RefValidMask == 0xFFu, "intra still rebuilds DPB %u", i);
      for (j = 0u; j < VCODEC_AV1_REFS_PER_FRAME; j++) {
         CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + j] == 0u,
               "intra bias[%u]", j);
         CHECK(F.OrderHints[VCODEC_AV1_REF_LAST + j] == 0u,
               "intra orderhints[%u]", j);
      }
      CHECK(F.SkipModeAllowed == 0u, "intra skip not allowed %u", i);
   }
}

/* order hint 回绕：8 位与 7 位各一组，只放有效的参考槽。 */
static void
test_state_sign_bias_wrap (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   uint32_t i;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   Pp.order_hint = 10u;
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp.RefFrameMapTextureIndex[i] = VCODEC_AV1_INVALID_TEXTURE;
   Pp.RefFrameMapTextureIndex[0] = 20u;
   Pp.RefFrameMapTextureIndex[1] = 21u;
   set_state_surface(Surfaces, 20u, 250u);
   set_state_surface(Surfaces, 21u, 20u);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "wrap8 derive");
   /* dist(250, 10) = −16 是前向、dist(20, 10) = +10 是后向。 */
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST] == 0u, "wrap8 bias0");
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + 1u] == 1u, "wrap8 bias1");
   CHECK(F.OrderHints[VCODEC_AV1_REF_LAST] == 250u, "wrap8 hint0");
   CHECK(F.OrderHints[VCODEC_AV1_REF_LAST + 1u] == 20u, "wrap8 hint1");
   CHECK(F.RefValidMask == 0x03u, "wrap8 valid mask");
   for (i = 2u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i] == 0u,
            "wrap8 invalid bias[%u]", i);

   /* 7 位，当前 hint 100：hint 30 跨过 127 后是前进 58，符号位为 1。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   Pp.order_hint_bits = 7u;
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp.RefFrameMapTextureIndex[i] = VCODEC_AV1_INVALID_TEXTURE;
   Pp.RefFrameMapTextureIndex[0] = 20u;
   set_state_surface(Surfaces, 20u, 30u);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "wrap7 derive");
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST] == 1u, "wrap7 bias0");
   CHECK(F.OrderHints[VCODEC_AV1_REF_LAST] == 30u, "wrap7 hint0");
   CHECK(F.RefValidMask == 0x01u, "wrap7 valid mask");
   /* 无效槽的符号位必须是 0：hint 0 相对 100 在 7 位下 dist 为 +28，
    * 若不判有效会被错当成后向参考。 */
   for (i = 1u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + i] == 0u,
            "wrap7 invalid bias[%u]", i);

   /* 有效表面即使 order hint 为 0 也正常算：当前 hint 250 时 dist(0, 250)
    * 为 +6，符号位为 1，与无效参考区分开。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   Pp.order_hint = 250u;
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp.RefFrameMapTextureIndex[i] = VCODEC_AV1_INVALID_TEXTURE;
   Pp.RefFrameMapTextureIndex[0] = 20u;
   set_state_surface(Surfaces, 20u, 0u);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "valid zero hint derive");
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST] == 1u,
         "valid zero hint bias");
   CHECK(F.RefFrameSignBias[VCODEC_AV1_REF_LAST + 1u] == 0u,
         "invalid ref beside valid zero hint");
}

/* 把七个 DPB 槽置成 Hints，ValidBits 的位 i 表示槽 i 是否有效。 */
static void
skip_setup (DXVA_PicParams_AV1 *Pp, VCODEC_AV1_SURFACE *Surfaces,
            const uint32_t *Hints, uint32_t ValidBits)
{
   uint32_t i;

   make_state_pp(Pp);
   for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
      Pp->RefFrameMapTextureIndex[i] =
         (i < VCODEC_AV1_REFS_PER_FRAME && ((ValidBits >> i) & 1u) != 0u)
            ? (UCHAR)(20u + i) : (UCHAR)VCODEC_AV1_INVALID_TEXTURE;
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      if (((ValidBits >> i) & 1u) != 0u)
         set_state_surface(Surfaces, 20u + i, Hints[i]);
}

/* 一组 skip mode 用例：期望是否允许与两个 refFrame 值。 */
static void
check_skip (const char *Name, const uint32_t *Hints, uint32_t ValidBits,
            uint32_t WantAllowed, uint32_t Want0, uint32_t Want1)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;

   memset(Surfaces, 0, sizeof(Surfaces));
   skip_setup(&Pp, Surfaces, Hints, ValidBits);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "%s: derive", Name);
   CHECK(F.SkipModeAllowed == WantAllowed, "%s: allowed %u, want %u", Name,
         F.SkipModeAllowed, WantAllowed);
   CHECK(F.SkipModeFrame[0] == Want0, "%s: frame0 %u, want %u", Name,
         F.SkipModeFrame[0], Want0);
   CHECK(F.SkipModeFrame[1] == Want1, "%s: frame1 %u, want %u", Name,
         F.SkipModeFrame[1], Want1);
}

/* 规范 5.9.22：手算的前向与后向参考组合。 */
static void
test_state_skip_mode (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F, FBase;
   static const uint32_t A[7] = { 80u, 90u, 120u, 70u, 110u, 100u, 60u };
   static const uint32_t B[7] = { 80u, 90u, 0u, 0u, 0u, 0u, 0u };
   static const uint32_t C[7] = {
      110u, 120u, 130u, 140u, 150u, 160u, 170u
   };
   static const uint32_t G[7] = { 250u, 20u, 0u, 0u, 0u, 0u, 0u };
   static const uint32_t H[7] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u };
   uint32_t i;

   /* A：前向下标 1（hint 90）、后向下标 4（hint 110），两块是 LAST2 与
    * BWDREF，即 2 与 5。 */
   check_skip("forward+backward", A, 0x7Fu, 1u, 2u, 5u);
   /* B：只有两个前向参考，次近前向是下标 0，两块是 LAST 与 LAST2。 */
   check_skip("two forward", B, 0x03u, 1u, 1u, 2u);
   /* C：七个参考全是后向，没有前向，skip mode 不允许。 */
   check_skip("no forward", C, 0x7Fu, 0u, 0u, 0u);
   /* H：没有有效参考，不允许。 */
   check_skip("no valid refs", H, 0x00u, 0u, 0u, 0u);

   /* 帧内帧、reference_select 为 0、order_hint_bits 为 0 各一组。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   skip_setup(&Pp, Surfaces, A, 0x7Fu);
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "intra derive");
   CHECK(F.SkipModeAllowed == 0u, "intra skip not allowed");

   skip_setup(&Pp, Surfaces, A, 0x7Fu);
   Pp.coding.reference_mode = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "reference_select0 derive");
   CHECK(F.SkipModeAllowed == 0u, "reference_select0 skip not allowed");

   skip_setup(&Pp, Surfaces, A, 0x7Fu);
   Pp.order_hint_bits = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "bits0 derive");
   CHECK(F.SkipModeAllowed == 0u, "bits0 skip not allowed");

   /* coding.skip_mode 是块级的 skip_mode_present，不参与本推导。 */
   skip_setup(&Pp, Surfaces, A, 0x7Fu);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &FBase, NULL) ==
         VCODEC_AV1_STATE_OK, "base derive");
   for (i = 0u; i < 2u; i++) {
      Pp.coding.skip_mode = i;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "skip_mode%u derive", i);
      CHECK(memcmp(&F, &FBase, sizeof(F)) == 0,
            "skip_mode%u does not change derivation", i);
   }

   /* G：8 位回绕，当前 hint 10。hint 250 是前向（dist −16）、hint 20 是
    * 后向（dist +10），两块是 LAST 与 LAST2。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   skip_setup(&Pp, Surfaces, G, 0x03u);
   Pp.order_hint = 10u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "wrap derive");
   CHECK(F.SkipModeAllowed == 1u && F.SkipModeFrame[0] == 1u &&
         F.SkipModeFrame[1] == 2u, "wrap frames");
}

/* 规范 5.9.2 的 CodedLossless：手算的量化与分段组合。 */
static void
test_state_coded_lossless (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   uint32_t Seg;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);

#define LOSSLESS_IS(Want, Name)                                                \
   do {                                                                       \
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==               \
            VCODEC_AV1_STATE_OK, "%s: derive", Name);                         \
      CHECK(F.CodedLossless == (Want), "%s: lossless %u, want %u", Name,       \
            F.CodedLossless, (uint32_t)(Want));                                \
   } while (0)

   Pp.quantization.base_qindex = 0u;
   LOSSLESS_IS(1u, "base0");
   Pp.quantization.base_qindex = 1u;
   LOSSLESS_IS(0u, "base1");

   /* 五个 delta_q 逐个非零。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.y_dc_delta_q = 1;
   LOSSLESS_IS(0u, "y_dc_delta_q");
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.u_dc_delta_q = -1;
   LOSSLESS_IS(0u, "u_dc_delta_q");
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.u_ac_delta_q = 1;
   LOSSLESS_IS(0u, "u_ac_delta_q");
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.v_dc_delta_q = 1;
   LOSSLESS_IS(0u, "v_dc_delta_q");
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.quantization.v_ac_delta_q = 1;
   LOSSLESS_IS(0u, "v_ac_delta_q");

   /* 段 3 的 ALT_Q：base 0 + 5 得 5，不是无损；−32768 截断到 0，是无损。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[3].mask = 1u << VCODEC_AV1_SEG_LVL_ALT_Q;
   Pp.segmentation.feature_data[3][VCODEC_AV1_SEG_LVL_ALT_Q] = 5;
   LOSSLESS_IS(0u, "alt_q +5");
   Pp.segmentation.feature_data[3][VCODEC_AV1_SEG_LVL_ALT_Q] = -32768;
   LOSSLESS_IS(1u, "alt_q clipped to 0");
   Pp.segmentation.feature_data[3][VCODEC_AV1_SEG_LVL_ALT_Q] = 32767;
   LOSSLESS_IS(0u, "alt_q clipped to 255");

   /* 八段全开 ALT_Q：base 10 + (−10) 都得 0，是无损；一段 −9 得 1，不是。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 10u;
   Pp.segmentation.enabled = 1u;
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++) {
      Pp.segmentation.feature_mask[Seg].mask = 1u << VCODEC_AV1_SEG_LVL_ALT_Q;
      Pp.segmentation.feature_data[Seg][VCODEC_AV1_SEG_LVL_ALT_Q] = -10;
   }
   LOSSLESS_IS(1u, "all segments offset -10");
   Pp.segmentation.feature_data[5][VCODEC_AV1_SEG_LVL_ALT_Q] = -9;
   LOSSLESS_IS(0u, "one segment qindex 1");

   /* segmentation.enabled 为 0 时 feature_mask 不生效。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.segmentation.feature_mask[3].mask = 1u << VCODEC_AV1_SEG_LVL_ALT_Q;
   Pp.segmentation.feature_data[3][VCODEC_AV1_SEG_LVL_ALT_Q] = 5;
   LOSSLESS_IS(1u, "disabled segmentation ignored");

   /* 分段 feature 全开、feature_data 两端，且 base 为 0：仍然无损。 */
   make_state_pp(&Pp);
   Pp.quantization.base_qindex = 0u;
   Pp.segmentation.enabled = 1u;
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++)
      Pp.segmentation.feature_mask[Seg].mask = 0xFFu;
   LOSSLESS_IS(1u, "all features on, base0");

#undef LOSSLESS_IS
}

/* 规范 5.9.14 的 LastActiveSegId 与 SegIdPreSkip。 */
static void
test_state_seg_ids (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   uint32_t Seg;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);

#define SEG_IS(WantLast, WantPre, Name)                                        \
   do {                                                                       \
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==               \
            VCODEC_AV1_STATE_OK, "%s: derive", Name);                         \
      CHECK(F.LastActiveSegId == (WantLast), "%s: last %u, want %u", Name,     \
            F.LastActiveSegId, (uint32_t)(WantLast));                          \
      CHECK(F.SegIdPreSkip == (WantPre), "%s: preskip %u, want %u", Name,      \
            F.SegIdPreSkip, (uint32_t)(WantPre));                              \
   } while (0)

   SEG_IS(0u, 0u, "no features");

   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[3].mask = 1u << VCODEC_AV1_SEG_LVL_ALT_Q;
   SEG_IS(3u, 0u, "segment 3 alt_q");

   /* feature 号 5（SEG_LVL_REF_FRAME）按规范 >= 5 置 preskip。 */
   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[5].mask =
      1u << VCODEC_AV1_SEG_LVL_REF_FRAME;
   SEG_IS(5u, 1u, "segment 5 ref_frame");

   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[6].mask = 1u << 4u;   /* ALT_LF_V */
   SEG_IS(6u, 0u, "segment 6 feature 4");

   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   Pp.segmentation.feature_mask[7].mask = 1u << 7u;   /* GLOBALMV */
   SEG_IS(7u, 1u, "segment 7 globalmv");

   /* 号最大的段优先；全开时 last 为 7、preskip 为 1。 */
   make_state_pp(&Pp);
   Pp.segmentation.enabled = 1u;
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++)
      Pp.segmentation.feature_mask[Seg].mask = 0xFFu;
   SEG_IS(7u, 1u, "all features on");

   /* enabled 为 0：两个结果都是 0。 */
   make_state_pp(&Pp);
   for (Seg = 0u; Seg < VCODEC_AV1_MAX_SEGMENTS; Seg++)
      Pp.segmentation.feature_mask[Seg].mask = 0xFFu;
   SEG_IS(0u, 0u, "all features but disabled");

#undef SEG_IS
}

/* vcodec_av1_surface_commit：只写当前纹理号那一项，mi 尺寸手算。 */
static void
test_state_commit (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   uint8_t Cdf[VCODEC_AV1_CDF_COPY_SIZE];
   static const struct {
      uint32_t W, H, C, R;
   } MiCases[] = {
      { 64u, 64u, 16u, 16u },
      { 66u, 66u, 18u, 18u },
      { 196u, 196u, 50u, 50u },
      { 352u, 288u, 88u, 72u },
      { 1920u, 1080u, 480u, 270u },
      { 4096u, 2304u, 1024u, 576u },
   };
   uint32_t i;

   memset(Surfaces, 0, sizeof(Surfaces));
   memset(Cdf, 0x5A, sizeof(Cdf));
   make_state_pp(&Pp);
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      set_state_surface(Surfaces, 20u + i, 80u + i * 10u);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "derive before commit");

   vcodec_av1_surface_commit(&Pp, Surfaces, &F, 0x1000u, 0x2000u, 0x3000u,
                             Cdf);
   CHECK(Surfaces[10].LumaAddr == 0x1000u, "commit luma");
   CHECK(Surfaces[10].ChromaAddr == 0x2000u, "commit chroma");
   CHECK(Surfaces[10].MvAddr == 0x3000u, "commit mv");
   CHECK(Surfaces[10].Width == 352u && Surfaces[10].Height == 288u,
         "commit dims");
   CHECK(Surfaces[10].BitDepth == VCODEC_AV1_BIT_DEPTH_8, "commit depth");
   CHECK(Surfaces[10].FrameType == VCODEC_AV1_FRAME_TYPE_INTER,
         "commit frame type");
   CHECK(Surfaces[10].OrderHint == 100u, "commit order hint");
   CHECK(memcmp(Surfaces[10].OrderHints, F.OrderHints,
                sizeof(F.OrderHints)) == 0, "commit order hints");
   CHECK(Surfaces[10].MiCols == 88u && Surfaces[10].MiRows == 72u,
         "commit mi 352x288");
   CHECK(Surfaces[10].Valid == 1u, "commit valid");
   CHECK(Surfaces[10].Cdf == Cdf, "commit cdf pointer");
   /* 邻近表面与其它字段不动。 */
   CHECK(Surfaces[11].Valid == 0u && Surfaces[11].LumaAddr == 0u,
         "commit leaves other surface untouched");
   CHECK(Surfaces[20].OrderHint == 80u, "commit leaves reference untouched");

   /* mi 尺寸按规范 compute_image_size 手算的一组边界尺寸。 */
   for (i = 0u; i < sizeof(MiCases) / sizeof(MiCases[0]); i++) {
      memset(Surfaces, 0, sizeof(Surfaces));
      make_state_pp(&Pp);
      Pp.width = MiCases[i].W;
      Pp.height = MiCases[i].H;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "mi derive %u", i);
      vcodec_av1_surface_commit(&Pp, Surfaces, &F, 0u, 0u, 0u, NULL);
      CHECK(Surfaces[10].MiCols == MiCases[i].C,
            "mi cols %ux%u = %u, want %u", MiCases[i].W, MiCases[i].H,
            Surfaces[10].MiCols, MiCases[i].C);
      CHECK(Surfaces[10].MiRows == MiCases[i].R,
            "mi rows %ux%u = %u, want %u", MiCases[i].W, MiCases[i].H,
            Surfaces[10].MiRows, MiCases[i].R);
      CHECK(Surfaces[10].Cdf == NULL, "commit null cdf %u", i);
   }

   /* 超分辨率：表面宽记 DXVA 的 width（放大后的 352，硬件写 DPB 的宽）；高不受
    * 影响。MI 网格仍按编码宽 313 算。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   Pp.coding.superres = 1u;
   Pp.superres_denom = 9u;
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "derive before superres");
   vcodec_av1_surface_commit(&Pp, Surfaces, &F, 1u, 2u, 3u, Cdf);
   CHECK(Surfaces[10].Width == 352u, "commit superres width %u",
         Surfaces[10].Width);
   CHECK(Surfaces[10].Height == 288u, "commit superres height %u",
         Surfaces[10].Height);
   /* MI 网格也按编码宽算：313 宽是 2 × ceil(313 / 8) = 80 列，高不变。 */
   CHECK(Surfaces[10].MiCols == 80u, "commit superres mi cols %u",
         Surfaces[10].MiCols);
   CHECK(Surfaces[10].MiRows == 72u, "commit superres mi rows %u",
         Surfaces[10].MiRows);

   /* 无效纹理号、空指针：什么也不做。 */
   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "derive before no-ops");
   Pp.CurrPicTextureIndex = VCODEC_AV1_INVALID_TEXTURE;
   vcodec_av1_surface_commit(&Pp, Surfaces, &F, 1u, 2u, 3u, Cdf);
   CHECK(Surfaces[0].Valid == 0u, "invalid texture no-op");
   Pp.CurrPicTextureIndex = 200u;
   vcodec_av1_surface_commit(&Pp, Surfaces, &F, 1u, 2u, 3u, Cdf);
   CHECK(Surfaces[0].Valid == 0u, "out-of-range texture no-op");
   Pp.CurrPicTextureIndex = 10u;
   vcodec_av1_surface_commit(NULL, Surfaces, &F, 1u, 2u, 3u, Cdf);
   vcodec_av1_surface_commit(&Pp, NULL, &F, 1u, 2u, 3u, Cdf);
   vcodec_av1_surface_commit(&Pp, Surfaces, NULL, 1u, 2u, 3u, Cdf);
   CHECK(Surfaces[10].Valid == 0u, "null argument no-op");
}

/* 推导结果与一组手算的无关字段无关：SDK 里“未定、未指定”一类取值逐个输入。 */
static void
check_unspecified_same (const char *Name, const DXVA_PicParams_AV1 *Pp,
                        VCODEC_AV1_SURFACE *Surfaces,
                        const VCODEC_AV1_FRAME *Base)
{
   VCODEC_AV1_FRAME F;

   CHECK(vcodec_av1_state_derive(Pp, Surfaces, &F, NULL) ==
         VCODEC_AV1_STATE_OK, "%s: derive", Name);
   CHECK(memcmp(&F, Base, sizeof(F)) == 0, "%s: output changed", Name);
}

static void
test_state_unspecified (void)
{
   DXVA_PicParams_AV1 Pp, Base;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME FBase;
   uint32_t i, v;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++)
      set_state_surface(Surfaces, 20u + i, 80u + i * 10u);
   memcpy(&Base, &Pp, sizeof(Base));
   CHECK(vcodec_av1_state_derive(&Base, Surfaces, &FBase, NULL) ==
         VCODEC_AV1_STATE_OK, "base derive");

   /* 逐个把 推导不读的字段设成非缺省值，推导结果逐字节不变。 */
#define SAME(Name) check_unspecified_same(Name, &Pp, Surfaces, &FBase)
   memcpy(&Pp, &Base, sizeof(Pp));
   Pp.seq_profile = 2u;
   Pp.bitdepth = 12u;
   Pp.max_width = 4096u;
   Pp.max_height = 2304u;
   Pp.superres_denom = 16u;
   Pp.format.mono_chrome = 1u;
   Pp.format.subsampling_x = 0u;
   Pp.format.subsampling_y = 0u;
   Pp.format.show_frame = 1u;
   Pp.format.showable_frame = 1u;
   Pp.format.Reserved = 1u;
   Pp.coding.use_128x128_superblock = 1u;
   Pp.coding.screen_content_tools = 1u;
   Pp.coding.intrabc = 1u;
   Pp.coding.tx_mode = 3u;
   Pp.coding.disable_cdf_update = 1u;
   Pp.coding.skip_mode = 1u;
   Pp.coding.Reserved = 31u;
   Pp.CurrPicTextureIndex = 120u;
   Pp.tiles.cols = 64u;
   Pp.tiles.rows = 64u;
   Pp.tiles.context_update_id = 0xFFFFu;
   Pp.interp_filter = 4u;
   Pp.quantization.delta_q_present = 1u;
   Pp.quantization.delta_q_res = 3u;
   Pp.quantization.qm_y = 0xFFu;
   Pp.quantization.qm_u = 15u;
   Pp.quantization.qm_v = 0u;
   Pp.cdef.bits = 3u;
   Pp.cdef.damping = 3u;
   Pp.loop_filter.delta_lf_res = 3u;
   Pp.loop_filter.frame_restoration_type[0] = 3u;
   Pp.loop_filter.log2_restoration_unit_size[0] = 8u;
   Pp.segmentation.update_map = 1u;
   Pp.segmentation.update_data = 1u;
   Pp.segmentation.temporal_update = 1u;
   Pp.film_grain.apply_grain = 1u;
   Pp.film_grain.num_y_points = 14u;
   Pp.film_grain.ar_coeff_lag = 3u;
   Pp.Reserved32Bits = 0xDEADBEEFu;
   Pp.StatusReportFeedbackNumber = 0x12345678u;
   for (i = 0u; i < VCODEC_AV1_REFS_PER_FRAME; i++) {
      Pp.frame_refs[i].width = 1920u;
      Pp.frame_refs[i].height = 1080u;
      Pp.frame_refs[i].wmmat[0] = -12345;
      Pp.frame_refs[i].wminvalid = 1u;
      Pp.frame_refs[i].wmtype = 3u;
      Pp.frame_refs[i].Reserved16Bits = 0xFFFFu;
   }
   SAME("unrelated fields");
#undef SAME

   /* Reserved 与 StatusReportFeedbackNumber 取 0 与非 0，输出都不变。 */
   memcpy(&Pp, &Base, sizeof(Pp));
   Pp.Reserved32Bits = 0u;
   Pp.StatusReportFeedbackNumber = 0u;
   check_unspecified_same("reserved zero", &Pp, Surfaces, &FBase);
   Pp.Reserved32Bits = 0xFFFFFFFFu;
   Pp.StatusReportFeedbackNumber = 0xFFFFFFFFu;
   check_unspecified_same("reserved nonzero", &Pp, Surfaces, &FBase);

   /* SDK 枚举逐个输入：这些字段在推导中不读，推导结果不变，且不产生拒绝。 */
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.coding.tx_mode = v;
      check_unspecified_same("tx_mode", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 4u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.interp_filter = (UCHAR)v;
      check_unspecified_same("interp_filter", &Pp, Surfaces, &FBase);
   }
   for (v = 8u; v <= 17u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.superres_denom = (UCHAR)v;
      check_unspecified_same("superres_denom", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.seq_profile = (UCHAR)v;
      check_unspecified_same("seq_profile", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 7u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.primary_ref_frame = (UCHAR)v;
      check_unspecified_same("primary_ref_frame", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.quantization.delta_q_res = v;
      check_unspecified_same("delta_q_res", &Pp, Surfaces, &FBase);
   }

   /* 建议：下面这些字段 推导不读，同样逐个输入一遍，判据是
    * 输出逐字节不变。 */
   for (v = 0u; v <= 1u; v++) {
      uint32_t y;

      for (y = 0u; y <= 1u; y++) {
         memcpy(&Pp, &Base, sizeof(Pp));
         Pp.format.subsampling_x = (UCHAR)v;
         Pp.format.subsampling_y = (UCHAR)y;
         check_unspecified_same("subsampling", &Pp, Surfaces, &FBase);
      }
   }
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.cdef.bits = (UCHAR)v;
      check_unspecified_same("cdef.bits", &Pp, Surfaces, &FBase);
   }
   for (v = 0u; v <= 3u; v++) {
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.loop_filter.frame_restoration_type[0] = (UCHAR)v;
      Pp.loop_filter.frame_restoration_type[1] = (UCHAR)v;
      Pp.loop_filter.frame_restoration_type[2] = (UCHAR)v;
      check_unspecified_same("restoration_type", &Pp, Surfaces, &FBase);
   }
   for (v = 6u; v <= 8u; v++) {
      uint32_t i2;

      memcpy(&Pp, &Base, sizeof(Pp));
      for (i2 = 0u; i2 < 3u; i2++)
         Pp.loop_filter.log2_restoration_unit_size[i2] = (USHORT)v;
      check_unspecified_same("lr_unit_size", &Pp, Surfaces, &FBase);
   }
   /* 颗粒的亮点数取 0 与越界值（规范的上限是 14）。 */
   memcpy(&Pp, &Base, sizeof(Pp));
   Pp.film_grain.num_y_points = 0u;
   check_unspecified_same("num_y_points 0", &Pp, Surfaces, &FBase);
   Pp.film_grain.num_y_points = 15u;
   check_unspecified_same("num_y_points 15", &Pp, Surfaces, &FBase);
   Pp.film_grain.num_y_points = 255u;
   check_unspecified_same("num_y_points 255", &Pp, Surfaces, &FBase);

   /* 推导读的字段也逐个输入一遍，只要求通过且结果确定，重点是不崩溃、
    * 不写越界：frame_type 0～3、order_hint_bits 0～8、frame_refs[i].Index
    * 0～7 与越界、RefFrameMapTextureIndex 0xFF。 */
   for (v = 0u; v <= 3u; v++) {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.format.frame_type = v;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "frame_type %u derive", v);
   }
   for (v = 0u; v <= VCODEC_AV1_ORDER_HINT_BITS_MAX; v++) {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.order_hint_bits = (UCHAR)v;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "order_hint_bits %u derive", v);
   }
   /* order_hint_bits 大于 8 时按 8 处理：从推导入口再核一次，两个取值的结果
    * 逐字节相同（skip mode 等字段都不变）。 */
   {
      VCODEC_AV1_FRAME F8, F200;

      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.order_hint_bits = VCODEC_AV1_ORDER_HINT_BITS_MAX;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F8, NULL) ==
            VCODEC_AV1_STATE_OK, "bits 8 derive");
      Pp.order_hint_bits = 200u;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F200, NULL) ==
            VCODEC_AV1_STATE_OK, "bits 200 derive");
      CHECK(memcmp(&F8, &F200, sizeof(F8)) == 0, "bits 200 differs from bits 8");
      CHECK(F200.SkipModeAllowed == F8.SkipModeAllowed, "bits 200 skip mode");
   }
   for (v = 0u; v <= 9u; v++) {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.frame_refs[0].Index = (UCHAR)v;   /* 8、9 越界 */
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "frame_refs index %u derive", v);
   }
   for (v = 200u; v <= 255u; v++) {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      Pp.frame_refs[0].Index = (UCHAR)v;   /* 200～255 越界 */
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "frame_refs index %u derive", v);
   }
   {
      VCODEC_AV1_FRAME F;
      memcpy(&Pp, &Base, sizeof(Pp));
      for (i = 0u; i < VCODEC_AV1_NUM_REF_FRAMES; i++)
         Pp.RefFrameMapTextureIndex[i] = VCODEC_AV1_INVALID_TEXTURE;
      CHECK(vcodec_av1_state_derive(&Pp, Surfaces, &F, NULL) ==
            VCODEC_AV1_STATE_OK, "all 0xFF refs derive");
      CHECK(F.RefValidMask == 0u, "all 0xFF refs valid mask");
      CHECK(F.SkipModeAllowed == 0u, "all 0xFF refs skip not allowed");
   }
}

/* 原因码与空指针：给出对象、字段与取值。 */
static void
test_state_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE Surfaces;
   VCODEC_AV1_FRAME F;
   VCODEC_LAYOUT_ERROR E;

   memset(Surfaces, 0, sizeof(Surfaces));
   make_state_pp(&Pp);

   CHECK(strcmp(vcodec_av1_state_reason_name(VCODEC_AV1_STATE_OK), "OK") == 0,
         "OK name");
   CHECK(strcmp(vcodec_av1_state_reason_name(VCODEC_AV1_STATE_REJ_POINTER),
                "POINTER") == 0, "POINTER name");
   CHECK(vcodec_av1_state_reason_name(VCODEC_AV1_STATE_REJ_TOTAL)[0] == '?',
         "unknown name");

   CHECK(vcodec_av1_state_derive(NULL, Surfaces, &F, &E) ==
         VCODEC_AV1_STATE_REJ_POINTER, "null pp");
   CHECK(E.Code == VCODEC_AV1_STATE_REJ_POINTER &&
         strcmp(E.Field, "pp") == 0 && E.Value == 0u, "null pp reason");
   CHECK(vcodec_av1_state_derive(&Pp, NULL, &F, &E) ==
         VCODEC_AV1_STATE_REJ_POINTER, "null surfaces");
   CHECK(E.Code == VCODEC_AV1_STATE_REJ_POINTER &&
         strcmp(E.Field, "surfaces") == 0 && E.Value == 0u,
         "null surfaces reason");
   /* Out 可省，省时只做核对。 */
   CHECK(vcodec_av1_state_derive(&Pp, Surfaces, NULL, &E) ==
         VCODEC_AV1_STATE_OK, "null out ok");
   CHECK(E.Code == VCODEC_AV1_STATE_OK, "null out err cleared");
}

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

/* 从写表的寄存器值里取回一个字段：Reg 可以是算出来的寄存器偏移。 */
#define REGVAL_AT(Set, Reg, Name)                                              \
   (((Set).Value[(Reg) >> 2] >> VDPU981_##Name##_SHIFT) &                      \
    ((1u << VDPU981_##Name##_WIDTH) - 1u))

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

/* ------------------------------------------------------------------ *
 * 参考帧段（vcodec_av1_refs.c）的主机单测。期望值按规范 5.9.9 的编码宽与
 * 主线 set_reference_frames 的算式手算，覆盖七个参考、缺失参考、帧内块复制、
 * 超分辨率（352/9）、符号位与 skip 模式的两个参考。
 * ------------------------------------------------------------------ */

/* 一份帧间帧与它的表面表：七个参考依次用槽 0～6，槽的纹理号 20～27，每个参考
 * 表面 352×288、三个地址按纹理号区分；当前帧的纹理号 10，三个地址已写好，
 * 元数据仍是上一帧的（Valid 为 0）。 */
static void
make_refs_pp (DXVA_PicParams_AV1 *Pp, VCODEC_AV1_SURFACE *Surfaces)
{
   uint32_t I;

   make_state_pp(Pp);
   memset(Surfaces, 0, sizeof(VCODEC_AV1_SURFACE_TABLE));
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++)
      set_state_surface(Surfaces, 20u + I, 80u + I * 10u);
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++) {
      Surfaces[20u + I].LumaAddr = 0x10000000u + (uint64_t)(20u + I) * 0x10000u;
      Surfaces[20u + I].ChromaAddr = Surfaces[20u + I].LumaAddr + 0x8000u;
      Surfaces[20u + I].MvAddr = Surfaces[20u + I].LumaAddr + 0xC000u;
   }
   Surfaces[10].LumaAddr = 0x20000000u;
   Surfaces[10].ChromaAddr = 0x20008000u;
   Surfaces[10].MvAddr = 0x2000C000u;
   Surfaces[10].Valid = 0u;
}

/* 运行一次参考帧段。Set 由调用方清 0，与入口的做法相同。 */
static uint32_t
run_refs (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_FRAME *Frame,
          const VCODEC_AV1_SURFACE *Surfaces, VCODEC_AV1_REG_SET *Set,
          VCODEC_AV1_REFS *Out, VCODEC_LAYOUT_ERROR *Err)
{
   memset(Set, 0, sizeof(*Set));
   return vcodec_av1_refs_params(Pp, Frame, Surfaces, Set, Out, Err);
}

/* 七个参考都有效：参考帧数、宽高、1 倍的缩放、地址、符号位与 skip 参考。 */
static void
test_refs_basic (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I;

   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "refs derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "refs ok");

   CHECK(Out.RefFrames == 7u, "ref frames %u", Out.RefFrames);
   CHECK(Out.MissingMask == 0u, "no missing ref");
   CHECK(Out.Intrabc == 0u, "not intrabc");
   /* 七个参考都没缩放，但这是帧间帧：缩放的开关按硬件的缺陷恒写 1（见
    * vcodec_av1_refs.c 文件头），与缩放值本身是否为 1 倍无关。 */
   CHECK(Out.ScaleEnabled == 1u, "inter scaling switch on");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES) == 7u, "reg ref frames");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING) == 1u,
         "reg scaling switch on");

   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(I), REF_HEIGHT) == 288u,
            "ref %u height", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(I), REF_WIDTH) == 352u,
            "ref %u width", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(I), REF_VER_SCALE) ==
            VCODEC_AV1_REF_SCALE_ONE, "ref %u ver scale", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(I), REF_HOR_SCALE) ==
            VCODEC_AV1_REF_SCALE_ONE, "ref %u hor scale", I);
      CHECK(Out.LumaAddr[I] == 0x10000000u + (uint64_t)(20u + I) * 0x10000u,
            "ref %u luma addr", I);
      CHECK(Out.ChromaAddr[I] == Out.LumaAddr[I] + 0x8000u,
            "ref %u chroma addr", I);
      CHECK(Out.MvAddr[I] == Out.LumaAddr[I] + 0xC000u, "ref %u mv addr", I);
   }

   /* 符号位：七个槽的 order hint 是 80、90、100、110、120、130、140，当前
    * 100，8 位；比当前大的四个槽是 3～6。 */
   CHECK(REGVAL(Set, REG_SIGN_BIAS_LO, SIGN_BIAS_REF0) == 0u, "bias 0");
   CHECK(REGVAL(Set, REG_SIGN_BIAS_LO, SIGN_BIAS_REF1) == 0u, "bias 1");
   CHECK(REGVAL(Set, REG_SIGN_BIAS_LO, SIGN_BIAS_REF2) == 0u, "bias 2");
   CHECK(REGVAL(Set, REG_SIGN_BIAS_LO, SIGN_BIAS_REF3) == 1u, "bias 3");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SIGN_BIAS_REF4) == 1u, "bias 4");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SIGN_BIAS_REF5) == 1u, "bias 5");
   CHECK(REGVAL(Set, REG_FRAME_REFS, SIGN_BIAS_REF6) == 1u, "bias 6");
   CHECK(Set.Value[VDPU981_REG_SIGN_BIAS_LO >> 2] == 0x80000000u,
         "sign bias word 0x%08X", Set.Value[VDPU981_REG_SIGN_BIAS_LO >> 2]);
   CHECK(Set.Value[VDPU981_REG_FRAME_REFS >> 2] == 0x1Cu,
         "sign bias high word 0x%08X",
         Set.Value[VDPU981_REG_FRAME_REFS >> 2]);

   /* skip 模式的两个参考：最近前向是槽 1、最近后向是槽 3，得 2 与 4。 */
   CHECK(REGVAL(Set, REG_SKIP_REF0, SKIP_REF0) == 2u, "skip ref 0");
   CHECK(REGVAL(Set, REG_SKIP_REF1, SKIP_REF1) == 4u, "skip ref 1");
   CHECK(Set.Value[VDPU981_REG_SKIP_REF0 >> 2] == 0x08000000u,
         "skip ref 0 word");
   CHECK(Set.Value[VDPU981_REG_SKIP_REF1 >> 2] == 0x10000000u,
         "skip ref 1 word");
}

/* 无效的参考填当前帧并记进缺失位图：表面未提交、地址为 0、纹理号无效、槽号
 * 越界各一例；当前帧的地址为 0 时按原因拒绝。 */
static void
test_refs_missing (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   VCODEC_LAYOUT_ERROR E;

   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "missing derive");

   /* 参考 2 的表面没有提交过。 */
   S[22].Valid = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "missing one");
   CHECK(Out.RefFrames == 6u, "missing one ref frames %u", Out.RefFrames);
   CHECK(Out.MissingMask == (1u << 2), "missing one mask 0x%X",
         Out.MissingMask);
   CHECK(Out.LumaAddr[2] == 0x20000000u, "missing luma is current");
   CHECK(Out.ChromaAddr[2] == 0x20008000u, "missing chroma is current");
   CHECK(Out.MvAddr[2] == 0x2000C000u, "missing mv is current");
   CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(2u), REF_WIDTH) == 352u,
         "missing width is current");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(2u), REF_HOR_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "missing no scaling");

   /* 参考 3 的表面已提交但亮度地址为 0。 */
   S[23].LumaAddr = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "missing zero addr");
   CHECK(Out.MissingMask == ((1u << 2) | (1u << 3)), "missing zero mask 0x%X",
         Out.MissingMask);
   CHECK(Out.RefFrames == 5u, "missing zero ref frames %u", Out.RefFrames);

   /* 参考 4 的槽映射到无效纹理号。 */
   Pp.RefFrameMapTextureIndex[4] = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "missing texture");
   CHECK(Out.MissingMask == ((1u << 2) | (1u << 3) | (1u << 4)),
         "missing texture mask 0x%X", Out.MissingMask);
   CHECK(Out.RefFrames == 4u, "missing texture ref frames %u", Out.RefFrames);

   /* 参考 5 的槽号是 0xFF，参考 6 的槽号是 8。 */
   Pp.frame_refs[5].Index = VCODEC_AV1_INVALID_TEXTURE;
   Pp.frame_refs[6].Index = 8u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "missing slot");
   CHECK(Out.MissingMask == 0x7Cu, "missing slot mask 0x%X", Out.MissingMask);
   CHECK(Out.RefFrames == 2u, "missing slot ref frames %u", Out.RefFrames);

   /* 当前帧的亮度地址为 0：缺失参考填不了，按原因拒绝并清 0 出参。 */
   S[10].LumaAddr = 0u;
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_CUR_ADDR,
         "no current luma");
   CHECK(strcmp(E.Field, "surface.luma_addr") == 0, "no current luma field %s",
         E.Field);
   CHECK(E.Value == 0u, "no current luma value");
   CHECK(Out.RefFrames == 0u && Out.LumaAddr[0] == 0u, "reject clears out");

   S[10].LumaAddr = 0x20000000u;
   S[10].ChromaAddr = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_CUR_ADDR,
         "no current chroma");
   CHECK(strcmp(E.Field, "surface.chroma_addr") == 0,
         "no current chroma field %s", E.Field);
   S[10].ChromaAddr = 0x20008000u;
   S[10].MvAddr = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_CUR_ADDR,
         "no current mv");
   CHECK(strcmp(E.Field, "surface.mv_addr") == 0, "no current mv field %s",
         E.Field);
}

/* 帧内块复制：七个参考都是当前帧，参考帧数为 1，缺失位图为 0。 */
static void
test_refs_intrabc (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I;

   make_refs_pp(&Pp, S);
   Pp.coding.intrabc = 1u;
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      Pp.frame_refs[I].Index = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "intrabc derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "intrabc ok");

   CHECK(Out.Intrabc == 1u, "intrabc flag");
   CHECK(Out.RefFrames == 1u, "intrabc ref frames %u", Out.RefFrames);
   CHECK(Out.MissingMask == 0u, "intrabc no missing");
   CHECK(Out.ScaleEnabled == 1u, "intrabc scaling switch on");
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES) == 1u, "intrabc reg frames");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING) == 1u,
         "intrabc reg scaling switch");
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(Out.LumaAddr[I] == 0x20000000u, "intrabc ref %u luma", I);
      CHECK(Out.ChromaAddr[I] == 0x20008000u, "intrabc ref %u chroma", I);
      CHECK(Out.MvAddr[I] == 0x2000C000u, "intrabc ref %u mv", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(I), REF_WIDTH) == 352u,
            "intrabc ref %u width", I);
      CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(I), REF_HOR_SCALE) ==
            VCODEC_AV1_REF_SCALE_ONE, "intrabc ref %u scale", I);
   }
   CHECK(Set.Value[VDPU981_REG_SIGN_BIAS_LO >> 2] == 0u, "intrabc bias low");
   CHECK(Set.Value[VDPU981_REG_FRAME_REFS >> 2] == 0u, "intrabc bias high");
   CHECK(REGVAL(Set, REG_SKIP_REF0, SKIP_REF0) == 1u, "intrabc skip ref 0");
   CHECK(REGVAL(Set, REG_SKIP_REF1, SKIP_REF1) == 1u, "intrabc skip ref 1");
}

/* 超分辨率：当前帧 352 宽、分母 9，编码宽 313；参考的宽高按编码宽算缩放，
 * 缺失的参考填当前帧的编码宽。 */
static void
test_refs_superres (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I;

   make_refs_pp(&Pp, S);
   Pp.coding.superres = 1u;
   Pp.superres_denom = 9u;
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++)
      S[20u + I].Width = 313u;
   S[21].Width = 352u;    /* 槽 1 的表面是放大后的宽 */
   S[23].Height = 144u;   /* 槽 3 的表面是半个高 */
   S[22].Valid = 0u;      /* 槽 2 缺失，填当前帧 */
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "superres derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "superres ok");

   CHECK(Out.ScaleEnabled == 1u, "superres scaling on");
   CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING) == 1u,
         "superres reg scaling");

   /* 参考 0 的编码宽与当前帧相同：1 倍。 */
   CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(0u), REF_WIDTH) == 313u,
         "superres ref0 width");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(0u), REF_HOR_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "superres ref0 scale");
   /* 参考 1 是 352 宽：(352 << 14 + 313 / 2) / 313 = 18425。 */
   CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(1u), REF_WIDTH) == 352u,
         "superres ref1 width");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(1u), REF_HOR_SCALE) == 18425u,
         "superres ref1 hor scale %u",
         REGVAL_AT(Set, VDPU981_REF_SCALE_REG(1u), REF_HOR_SCALE));
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(1u), REF_VER_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "superres ref1 ver scale");
   /* 参考 3 是半个高：(144 << 14 + 288 / 2) / 288 = 8192。 */
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(3u), REF_VER_SCALE) == 8192u,
         "superres ref3 ver scale %u",
         REGVAL_AT(Set, VDPU981_REF_SCALE_REG(3u), REF_VER_SCALE));
   /* 缺失的参考 2 填当前帧的编码宽 313，缩放 1 倍。 */
   CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(2u), REF_WIDTH) == 313u,
         "superres missing width");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(2u), REF_HOR_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "superres missing scale");
}

/*
 * 参考帧数按不同纹理号计，不按不同槽计。第一例是探针内置段
 * av1-1-b8-01-size-66x66 第 1 帧（关键帧之后第 1 帧）的实测输入：七个参考的
 * Index 依次是 0～6，八个槽的 RefFrameMapTextureIndex 都是 0（vdecprobe -dump
 * 的 "ref[i] slot=i tex=0" 七行），只计 1。MPP 对同一输入写 1。
 */
static void
test_refs_texture_count (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I;

   /* 七个槽、同一个纹理号 0：参考帧数 1，七个参考都取纹理号 0 的地址。 */
   make_refs_pp(&Pp, S);
   set_state_surface(S, 0u, 80u);
   S[0].LumaAddr = 0x30000000u;
   S[0].ChromaAddr = 0x30008000u;
   S[0].MvAddr = 0x3000C000u;
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++)
      Pp.RefFrameMapTextureIndex[I] = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "tex count derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "tex count same ok");
   CHECK(Out.RefFrames == 1u, "tex count same ref frames %u", Out.RefFrames);
   CHECK(REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES) == 1u,
         "tex count same reg %u", REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES));
   CHECK(Out.MissingMask == 0u, "tex count same no missing");
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      CHECK(Out.LumaAddr[I] == 0x30000000u, "tex count same ref %u luma", I);

   /* 七个槽的纹理号两两不同（20～26）：参考帧数 7。 */
   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "tex count distinct derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "tex count distinct ok");
   CHECK(Out.RefFrames == 7u, "tex count distinct ref frames %u",
         Out.RefFrames);

   /* 两两不同、其中参考 2 的表面没有提交过：不可用的不计，参考帧数 6。 */
   S[22].Valid = 0u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "tex count unusable ok");
   CHECK(Out.RefFrames == 6u, "tex count unusable ref frames %u",
         Out.RefFrames);
   CHECK(Out.MissingMask == (1u << 2), "tex count unusable mask 0x%X",
         Out.MissingMask);

   /* 混合：槽 0～6 的纹理号是 20、20、20、21、21、22、23，纹理号 23 不可用：
    * 可用的不同纹理号是 20、21、22，参考帧数 3，参考 6 缺失。 */
   make_refs_pp(&Pp, S);
   Pp.RefFrameMapTextureIndex[0] = 20u;
   Pp.RefFrameMapTextureIndex[1] = 20u;
   Pp.RefFrameMapTextureIndex[2] = 20u;
   Pp.RefFrameMapTextureIndex[3] = 21u;
   Pp.RefFrameMapTextureIndex[4] = 21u;
   Pp.RefFrameMapTextureIndex[5] = 22u;
   Pp.RefFrameMapTextureIndex[6] = 23u;
   S[23].Valid = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "tex count mixed derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "tex count mixed ok");
   CHECK(Out.RefFrames == 3u, "tex count mixed ref frames %u", Out.RefFrames);
   CHECK(Out.MissingMask == (1u << 6), "tex count mixed mask 0x%X",
         Out.MissingMask);
}

/* SDK 里“未定、未指定”一类取值：槽号 0～7 与越界、纹理号 0xFF、当前纹理号
 * 0xFF、skip 模式的两个参考取两端。 */
static void
test_refs_unspecified (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t Slot, I;

   /* 七个参考都指向同一个槽：参考帧数为 1，地址是该槽的表面。 */
   for (Slot = 0u; Slot < VCODEC_AV1_NUM_REF_FRAMES; Slot++) {
      make_refs_pp(&Pp, S);
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
         Pp.frame_refs[I].Index = (UCHAR)Slot;
      CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
            "slot %u derive", Slot);
      CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
            "slot %u ok", Slot);
      CHECK(Out.RefFrames == 1u, "slot %u ref frames %u", Slot, Out.RefFrames);
      CHECK(Out.MissingMask == 0u, "slot %u no missing", Slot);
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
         CHECK(Out.LumaAddr[I] ==
               0x10000000u + (uint64_t)(20u + Slot) * 0x10000u,
               "slot %u ref %u luma", Slot, I);
      }
   }

   /* 当前纹理号是 0xFF、七个参考都有效：不读当前帧，通过。 */
   make_refs_pp(&Pp, S);
   Pp.CurrPicTextureIndex = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "no current derive");
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "no current ok");
   CHECK(Out.RefFrames == 7u && Out.MissingMask == 0u, "no current refs");
   CHECK(Out.LumaAddr[0] == 0x10000000u + 20u * 0x10000u, "no current luma");

   /* skip 模式的两个参考取两端：{7, 1}；不允许时写 1。 */
   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "skip derive");
   F.SkipModeAllowed = 1u;
   F.SkipModeFrame[0] = 7u;
   F.SkipModeFrame[1] = 1u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "skip ends ok");
   CHECK(REGVAL(Set, REG_SKIP_REF0, SKIP_REF0) == 7u, "skip end 7");
   CHECK(REGVAL(Set, REG_SKIP_REF1, SKIP_REF1) == 1u, "skip end 1");
   F.SkipModeAllowed = 0u;
   F.SkipModeFrame[0] = 7u;
   F.SkipModeFrame[1] = 1u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
         "skip not allowed ok");
   CHECK(REGVAL(Set, REG_SKIP_REF0, SKIP_REF0) == 1u, "skip not allowed 0");
   CHECK(REGVAL(Set, REG_SKIP_REF1, SKIP_REF1) == 1u, "skip not allowed 1");
}

/* 空指针、可省的出参、返回原因码时清 0，以及原因码的短名。 */
static void
test_refs_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   VCODEC_LAYOUT_ERROR E;

   make_refs_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "reason derive");

   CHECK(vcodec_av1_refs_params(NULL, &F, S, &Set, &Out, &E) ==
         VCODEC_AV1_REFS_REJ_POINTER, "null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "null pp field %s", E.Field);
   CHECK(vcodec_av1_refs_params(&Pp, NULL, S, &Set, &Out, &E) ==
         VCODEC_AV1_REFS_REJ_POINTER, "null frame");
   CHECK(strcmp(E.Field, "frame") == 0, "null frame field %s", E.Field);
   CHECK(vcodec_av1_refs_params(&Pp, &F, NULL, &Set, &Out, &E) ==
         VCODEC_AV1_REFS_REJ_POINTER, "null surfaces");
   CHECK(strcmp(E.Field, "surfaces") == 0, "null surfaces field %s", E.Field);
   CHECK(vcodec_av1_refs_params(&Pp, &F, S, NULL, &Out, &E) ==
         VCODEC_AV1_REFS_REJ_POINTER, "null set");
   CHECK(strcmp(E.Field, "set") == 0, "null set field %s", E.Field);

   CHECK(run_refs(&Pp, &F, S, &Set, NULL, NULL) == VCODEC_AV1_REFS_OK,
         "null out");
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(vcodec_av1_refs_params(NULL, &F, S, &Set, &Out, NULL) ==
         VCODEC_AV1_REFS_REJ_POINTER, "out cleared");
   CHECK(Out.RefFrames == 0u && Out.ScaleEnabled == 0u && Out.MissingMask == 0u &&
         Out.MvAddr[6] == 0u, "out cleared fields");

   CHECK(strcmp(vcodec_av1_refs_reason_name(VCODEC_AV1_REFS_OK), "OK") == 0,
         "reason name ok");
   CHECK(strcmp(vcodec_av1_refs_reason_name(VCODEC_AV1_REFS_REJ_POINTER),
                "POINTER") == 0, "reason name pointer");
   CHECK(strcmp(vcodec_av1_refs_reason_name(VCODEC_AV1_REFS_REJ_CUR_ADDR),
                "CUR_ADDR") == 0, "reason name cur addr");
   CHECK(strcmp(vcodec_av1_refs_reason_name(99u), "?") == 0,
         "reason name unknown");
}

/* ------------------------------------------------------------------ *
 * 参考帧段的帧内帧与缩放上限（vcodec_av1_refs.c）。
 * ------------------------------------------------------------------ */

/* 帧内帧（KEY、INTRA_ONLY）不用参考：七个参考都按无效处理，参考帧数为 0、
 * 缺失位图为 0，地址与宽高填当前帧；frame_refs 填无效值与填乱值结果相同。 */
static void
test_refs_intra (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   uint32_t I, Type;

   for (Type = 0u; Type < 2u; Type++) {
      uint32_t FrameType = (Type == 0u) ? VCODEC_AV1_FRAME_TYPE_KEY :
                                          VCODEC_AV1_FRAME_TYPE_INTRA_ONLY;

      /* 七个参考全无效（槽号 0xFF）。 */
      make_refs_pp(&Pp, S);
      Pp.format.frame_type = FrameType;
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
         Pp.frame_refs[I].Index = VCODEC_AV1_INVALID_TEXTURE;
      CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
            "intra %u derive", FrameType);
      CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
            "intra %u ok", FrameType);
      CHECK(Out.RefFrames == 0u, "intra %u ref frames %u", FrameType,
            Out.RefFrames);
      CHECK(Out.MissingMask == 0u, "intra %u no missing", FrameType);
      CHECK(Out.Intrabc == 0u, "intra %u not intrabc", FrameType);
      CHECK(REGVAL(Set, REG_PIC_INFO, PIC_REF_FRAMES) == 0u,
            "intra %u reg frames", FrameType);
      for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
         CHECK(Out.LumaAddr[I] == 0x20000000u, "intra %u ref %u luma",
               FrameType, I);
         CHECK(REGVAL_AT(Set, VDPU981_REF_DIM_REG(I), REF_WIDTH) == 352u,
               "intra %u ref %u width", FrameType, I);
         CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(I), REF_HOR_SCALE) ==
               VCODEC_AV1_REF_SCALE_ONE, "intra %u ref %u scale", FrameType, I);
      }
      CHECK(REGVAL(Set, REG_FRAME_FLAGS, FLAG_REFERENCE_SCALING) == 0u,
            "intra %u no scaling", FrameType);

      /* 七个参考填乱值（槽号 0～6、表面都有效）：结果不变。 */
      make_refs_pp(&Pp, S);
      Pp.format.frame_type = FrameType;
      CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
            "intra garbage %u derive", FrameType);
      CHECK(run_refs(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_REFS_OK,
            "intra garbage %u ok", FrameType);
      CHECK(Out.RefFrames == 0u && Out.MissingMask == 0u,
            "intra garbage %u refs", FrameType);
      CHECK(Out.LumaAddr[0] == 0x20000000u, "intra garbage %u luma",
            FrameType);
   }
}

/* 缩放上限：参考与当前帧的尺寸比超过 4 倍时 16 位字段装不下，按原因拒绝；
 * 4 倍以内正常写。 */
static void
test_refs_scale_limit (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_REFS Out;
   VCODEC_LAYOUT_ERROR E;
   uint32_t I;

   /* 当前帧 64×64、参考 352×288：(352 << 14 + 32) / 64 = 90112。 */
   make_refs_pp(&Pp, S);
   Pp.width = 64u;
   Pp.height = 64u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "scale derive");
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_SCALE,
         "scale reject");
   CHECK(strcmp(E.Field, "ref.hor_scale") == 0, "scale field %s", E.Field);
   CHECK(E.Value == 90112u, "scale value %u", E.Value);
   CHECK(Out.RefFrames == 0u && Out.LumaAddr[0] == 0u, "scale clears out");

   /* 宽 64 与当前帧相同、高 288：(288 << 14 + 32) / 64 = 73728，竖直超上限。 */
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++)
      S[20u + I].Width = 64u;
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_REJ_SCALE,
         "scale vert reject");
   CHECK(strcmp(E.Field, "ref.ver_scale") == 0, "scale vert field %s", E.Field);
   CHECK(E.Value == 73728u, "scale vert value %u", E.Value);

   /* 参考 255×64：(255 << 14 + 32) / 64 = 65280，在上限内。 */
   for (I = 0u; I < VCODEC_AV1_NUM_REF_FRAMES; I++) {
      S[20u + I].Width = 255u;
      S[20u + I].Height = 64u;
   }
   CHECK(run_refs(&Pp, &F, S, &Set, &Out, &E) == VCODEC_AV1_REFS_OK,
         "scale under limit ok");
   CHECK(Out.ScaleEnabled == 1u, "scale under limit enabled");
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(0u), REF_HOR_SCALE) == 65280u,
         "scale under limit hor %u",
         REGVAL_AT(Set, VDPU981_REF_SCALE_REG(0u), REF_HOR_SCALE));
   CHECK(REGVAL_AT(Set, VDPU981_REF_SCALE_REG(0u), REF_VER_SCALE) ==
         VCODEC_AV1_REF_SCALE_ONE, "scale under limit ver");

   /* 原因码的短名。 */
   CHECK(strcmp(vcodec_av1_refs_reason_name(VCODEC_AV1_REFS_REJ_SCALE),
                "SCALE") == 0, "scale reason name");
}

/* ------------------------------------------------------------------ *
 * 运动矢量投影段（vcodec_av1_mfmv.c）的主机单测。期望值按主线 set_other_frames
 * 的挑选次序与 get_relative_dist 手算，覆盖三组都选中、叠加帧、帧内参考、mi
 * 尺寸不同、距离超上限、参考缺失、order hint 关闭、帧内帧与原因码。
 * ------------------------------------------------------------------ */

/* 9 位有符号字段的期望值：负数取低 9 位。 */
#define MF9(v) ((uint32_t)(v) & 0x1FFu)

/* 投影 1 的七个偏移各占一个寄存器，号从 20 起。 */
#define MF1REG(I) (VDPU981_REG_MF1_LAST + (uint32_t)(I) * 4u)

/* 投影 3 的七个偏移与两个距离的寄存器：184～188，再到 257、262。 */
static const uint32_t MvReg[7] = {
   VDPU981_REG_MV_LAST, VDPU981_REG_MV_LAST2, VDPU981_REG_MV_LAST3,
   VDPU981_REG_MV_GOLDEN, VDPU981_REG_MV_BWDREF, VDPU981_REG_MV_ALTREF2,
   VDPU981_REG_MV_ALTREF,
};

/* 一份帧间帧与它的表面表：七个参考依次用槽 0～6、纹理号 20～26，当前帧纹理号
 * 10；参考表面的 order hint、OrderHints、mi 尺寸与帧类型由各用例改。 */
static void
make_mfmv_pp (DXVA_PicParams_AV1 *Pp, VCODEC_AV1_SURFACE_TABLE S)
{
   uint32_t I;

   make_state_pp(Pp);
   Pp->coding.use_ref_frame_mvs = 1u;
   memset(S, 0, sizeof(VCODEC_AV1_SURFACE_TABLE));
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      S[20u + I].Width = 352u;
      S[20u + I].Height = 288u;
      S[20u + I].MiCols = 88u;
      S[20u + I].MiRows = 72u;
      S[20u + I].BitDepth = VCODEC_AV1_BIT_DEPTH_8;
      S[20u + I].FrameType = VCODEC_AV1_FRAME_TYPE_INTER;
      S[20u + I].OrderHint = 90u;
      S[20u + I].Valid = 1u;
      S[20u + I].LumaAddr = 0x10000000u + (uint64_t)(20u + I) * 0x10000u;
      S[20u + I].ChromaAddr = S[20u + I].LumaAddr + 0x8000u;
      S[20u + I].MvAddr = S[20u + I].LumaAddr + 0xC000u;
   }
   S[10].LumaAddr = 0x20000000u;
   S[10].ChromaAddr = 0x20008000u;
   S[10].MvAddr = 0x2000C000u;
}

/* 写一个参考表面的 order hint 与它解码时七个参考的 order hint。 */
static void
set_mfmv_hint (VCODEC_AV1_SURFACE *S, uint32_t Hint, const uint32_t *Hints)
{
   S->OrderHint = Hint;
   memcpy(S->OrderHints, Hints, sizeof(S->OrderHints));
}

/* 运行一次运动矢量投影段。Set 由调用方清 0，与入口的做法相同。 */
static uint32_t
run_mfmv (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_FRAME *Frame,
          const VCODEC_AV1_SURFACE *Surfaces, VCODEC_AV1_REG_SET *Set,
          VCODEC_AV1_MFMV *Out, VCODEC_LAYOUT_ERROR *Err)
{
   memset(Set, 0, sizeof(*Set));
   return vcodec_av1_mfmv_params(Pp, Frame, Surfaces, Set, Out, Err);
}

/* 三组都选中：当前 hint 100、8 位，七个参考的 hint 是 90、80、70、110、120、
 * 130、60；LAST、BWDREF、ALTREF2 入选，三组偏移与两个距离逐项手算。 */
static void
test_mfmv_basic (void)
{
   static const uint32_t Hint[7] = { 90u, 80u, 70u, 110u, 120u, 130u, 60u };
   static const uint32_t OhLast[8] = { 0u, 85u, 75u, 65u, 105u, 115u, 125u, 55u };
   static const uint32_t OhBwd[8] = { 0u, 110u, 100u, 90u, 130u, 140u, 150u, 80u };
   static const uint32_t OhAlt2[8] = { 0u, 120u, 110u, 100u, 140u, 150u, 160u, 90u };
   static const int32_t Mf1[7] = { 5, 15, 25, -15, -25, -35, 35 };
   static const int32_t Mf2[7] = { 10, 20, 30, -10, -20, -30, 40 };
   static const int32_t Mf3[7] = { 10, 20, 30, -10, -20, -30, 40 };
   static const int32_t Cur[7] = { 10, 20, 30, -10, -20, -30, 40 };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   set_mfmv_hint(&S[20], Hint[0], OhLast);
   set_mfmv_hint(&S[24], Hint[4], OhBwd);
   set_mfmv_hint(&S[25], Hint[5], OhAlt2);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "mfmv derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "mfmv ok");

   /* 三组选中 LAST（1）、BWDREF（5）、ALTREF2（6），开关全开。 */
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 1u, "mfmv use %u %u %u", Out.UseTemporal[0],
         Out.UseTemporal[1], Out.UseTemporal[2]);
   CHECK(Out.MfKind[0] == VCODEC_AV1_REF_LAST, "mfmv kind0 %u", Out.MfKind[0]);
   CHECK(Out.MfKind[1] == 5u, "mfmv kind1 %u", Out.MfKind[1]);
   CHECK(Out.MfKind[2] == 6u, "mfmv kind2 %u", Out.MfKind[2]);
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF0) == 1u, "mfmv reg use0");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF1) == 1u, "mfmv reg use1");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF2) == 1u, "mfmv reg use2");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 0u, "mfmv reg use3");

   /* 参考类型：LAST 写 0、BWDREF 写 4、ALTREF2 写 5。 */
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 0u, "mfmv reg kind0");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 4u, "mfmv reg kind1");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 5u, "mfmv reg kind2");

   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(REGVAL_AT(Set, MF1REG(I), MF1_OFFSET) == MF9(Mf1[I]),
            "mfmv mf1 %u = %u", I, REGVAL_AT(Set, MF1REG(I), MF1_OFFSET));
      CHECK(Out.MfOffset[0][I] == Mf1[I], "mfmv out mf1 %u", I);
      CHECK(Out.MfOffset[1][I] == Mf2[I], "mfmv out mf2 %u", I);
      CHECK(Out.MfOffset[2][I] == Mf3[I], "mfmv out mf3 %u", I);
      CHECK(Out.CurOffset[I] == Cur[I], "mfmv out cur %u", I);
      CHECK(Out.CurROffset[I] == -Cur[I], "mfmv out rcur %u", I);
      CHECK(REGVAL_AT(Set, MvReg[I], CUR_OFFSET) == MF9(Cur[I]),
            "mfmv cur %u", I);
      CHECK(REGVAL_AT(Set, MvReg[I], CUR_ROFFSET) == MF9(-Cur[I]),
            "mfmv rcur %u", I);
      CHECK(REGVAL_AT(Set, MvReg[I], MF3_OFFSET) == MF9(Mf3[I]),
            "mfmv mf3 %u", I);
   }

   /* 投影 2 的七个偏移分在三个寄存器：27 的 bit22 是 last，47 的三段是 last2、
    * last3、golden，48 的三段是 bwdref、交替参考 2、交替参考。 */
   CHECK(REGVAL(Set, REG_MF2_LAST, MF2_LAST) == MF9(Mf2[0]),
         "mfmv mf2 last");
   CHECK(REGVAL(Set, REG_MF2_LAST2, MF2_LAST2) == MF9(Mf2[1]),
         "mfmv mf2 last2");
   CHECK(REGVAL(Set, REG_MF2_LAST2, MF2_LAST3) == MF9(Mf2[2]),
         "mfmv mf2 last3");
   CHECK(REGVAL(Set, REG_MF2_LAST2, MF2_GOLDEN) == MF9(Mf2[3]),
         "mfmv mf2 golden");
   CHECK(REGVAL(Set, REG_MF2_BWDREF, MF2_BWDREF) == MF9(Mf2[4]),
         "mfmv mf2 bwdref");
   CHECK(REGVAL(Set, REG_MF2_BWDREF, MF2_ALTREF2) == MF9(Mf2[5]),
         "mfmv mf2 altref2");
   CHECK(REGVAL(Set, REG_MF2_BWDREF, MF2_ALTREF) == MF9(Mf2[6]),
         "mfmv mf2 altref");

   /* 本段不写 use_temporal3 与 tile 的字段：Set 里原有的位保留。 */
   memset(&Set, 0, sizeof(Set));
   Set.Value[VDPU981_REG_MV_MODE >> 2] = 0x00001001u;   /* bit0 与 bit12 */
   CHECK(vcodec_av1_mfmv_params(&Pp, &F, S, &Set, &Out, NULL) ==
         VCODEC_AV1_MFMV_OK, "mfmv keep ok");
   CHECK(REGVAL(Set, REG_MV_MODE, TEMPORAL_REF3) == 1u, "mfmv keeps use3");
   CHECK((Set.Value[VDPU981_REG_MV_MODE >> 2] & 0x1000u) != 0u,
         "mfmv keeps tile field");
}

/* 叠加帧：LAST 自己记下的 ALTREF 的 order hint 等于本帧 GOLDEN 的 hint 时跳过
 * LAST；计数照减一次（LAST 存在就减），第二、三组是 BWDREF 与 ALTREF2，第三组
 * 之后计数为负，ALTREF 与 LAST2 都不参选。 */
static void
test_mfmv_overlay (void)
{
   static const uint32_t Hint[7] = { 90u, 80u, 70u, 110u, 120u, 130u, 60u };
   static const uint32_t OhLast[8] = { 0u, 85u, 75u, 65u, 105u, 115u, 125u, 110u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   set_mfmv_hint(&S[20], Hint[0], OhLast);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "overlay derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "overlay ok");

   CHECK(Out.MfKind[0] == 5u && Out.MfKind[1] == 6u && Out.MfKind[2] == 0u,
         "overlay kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 0u, "overlay use");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 4u, "overlay reg kind0");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 5u, "overlay reg kind1");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 7u, "overlay reg kind2");
   /* 第三组没选中：偏移全 0，投影 3 的偏移也是 0。 */
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(REGVAL_AT(Set, MvReg[I], MF3_OFFSET) == 0u, "overlay mf3 %u", I);
      CHECK(Out.MfOffset[2][I] == 0, "overlay out mf3 %u", I);
   }
}

/* LAST 选中、BWDREF 不入选，ALTREF2 与 ALTREF 都在本帧之后：三组依次是 LAST、
 * ALTREF2、ALTREF。BWDREF 的 order hint 在本帧之前，因此不参选。 */
static void
test_mfmv_altref_groups (void)
{
   static const uint32_t Hint[7] = { 90u, 60u, 70u, 110u, 80u, 120u, 130u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "altref groups derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "altref groups ok");

   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 6u && Out.MfKind[2] == 7u,
         "altref groups kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 1u, "altref groups use");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 0u &&
         REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 5u &&
         REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 6u,
         "altref groups reg kinds");
}

/* 参考不能当投影源：帧内参考、mi 尺寸不同、表面缺失、槽号越界、纹理号 0xFF
 * 各一例；SWITCH 按帧间处理。 */
static void
test_mfmv_reject_refs (void)
{
   static const uint32_t Hint[7] = { 90u, 80u, 70u, 110u, 120u, 130u, 60u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   /* LAST 是帧内帧：不入选，但计数照减，第二、三组是 BWDREF 与 ALTREF2。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   S[20].FrameType = VCODEC_AV1_FRAME_TYPE_KEY;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "intra ref derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "intra ref ok");
   CHECK(Out.MfKind[0] == 5u && Out.MfKind[1] == 6u && Out.MfKind[2] == 0u,
         "intra ref kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);

   /* BWDREF 的 mi 尺寸与本帧不同：跳过它，LAST、ALTREF2 入选；ALTREF 不在本帧
    * 之后，LAST2 作为第三组入选。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   S[24].MiCols = 176u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "mi derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "mi ok");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 6u && Out.MfKind[2] == 2u,
         "mi kinds %u %u %u", Out.MfKind[0], Out.MfKind[1], Out.MfKind[2]);

   /* LAST 的槽号越界（8）：LAST 不可用，BWDREF、ALTREF2、LAST2 入选。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.frame_refs[0].Index = 8u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "slot derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "slot ok");
   CHECK(Out.MfKind[0] == 5u && Out.MfKind[1] == 6u && Out.MfKind[2] == 2u,
         "slot kinds %u %u %u", Out.MfKind[0], Out.MfKind[1], Out.MfKind[2]);

   /* 槽 0 的纹理号是 0xFF：LAST 不可用，结果与槽号越界相同。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.RefFrameMapTextureIndex[0] = VCODEC_AV1_INVALID_TEXTURE;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "texture derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "texture ok");
   CHECK(Out.MfKind[0] == 5u && Out.MfKind[1] == 6u && Out.MfKind[2] == 2u,
         "texture kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);

   /* 当前帧是 SWITCH（3）：按帧间处理，三组正常选 LAST、BWDREF、ALTREF2。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_SWITCH;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "switch derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "switch ok");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 5u && Out.MfKind[2] == 6u,
         "switch kinds %u %u %u", Out.MfKind[0], Out.MfKind[1], Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 1u, "switch use");

   /* 只有 LAST 与 GOLDEN 可用：其余五个参考的表面未提交，距离写 0，第二、三组
    * 不选。GOLDEN 保持可用，否则它的 order hint 按 0 比，会把 LAST 当成叠加帧。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   S[21].Valid = 0u;
   S[22].Valid = 0u;
   S[24].Valid = 0u;
   S[25].Valid = 0u;
   S[26].Valid = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "missing derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "missing ok");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 0u && Out.MfKind[2] == 0u,
         "missing kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);
   CHECK(Out.CurOffset[0] == 10 && Out.CurOffset[1] == 0,
         "missing cur %d %d", Out.CurOffset[0], Out.CurOffset[1]);
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 7u &&
         REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 7u, "missing reg kinds");

   /* GOLDEN 也不可用：它的 order hint 按 0 比，而 LAST 记下的 ALTREF 的 order
    * hint 也是 0，LAST 被当成叠加帧跳过，三组都不选。 */
   S[23].Valid = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "golden missing derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "golden missing ok");
   CHECK(Out.MfKind[0] == 0u && Out.MfKind[1] == 0u && Out.MfKind[2] == 0u,
         "golden missing kinds %u %u %u", Out.MfKind[0], Out.MfKind[1],
         Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 0u && Out.UseTemporal[1] == 0u,
         "golden missing use");

   /* 帧内帧：三组都不选，类型写 7、开关全 0，距离也全 0。 */
   make_mfmv_pp(&Pp, S);
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "intra frame derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "intra frame ok");
   CHECK(Out.MfKind[0] == 0u && Out.MfKind[1] == 0u && Out.MfKind[2] == 0u,
         "intra frame kinds");
   CHECK(Out.UseTemporal[0] == 0u && Out.UseTemporal[1] == 0u &&
         Out.UseTemporal[2] == 0u, "intra frame use");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 7u &&
         REGVAL(Set, REG_FRAME_REFS, MF2_KIND) == 7u &&
         REGVAL(Set, REG_FRAME_REFS, MF3_KIND) == 7u, "intra frame reg kinds");
   CHECK(Out.CurOffset[0] == 0 && Out.CurROffset[0] == 0,
         "intra frame cur");
}

/* 开关与距离的两端：use_ref_frame_mvs 为 0、order hint 关闭、距离超过 ±31。 */
static void
test_mfmv_switch (void)
{
   static const uint32_t Hint[7] = { 90u, 80u, 70u, 110u, 120u, 130u, 60u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   uint32_t I;

   /* use_ref_frame_mvs 为 0：三组开关全 0，参考类型照写，偏移全 0。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.coding.use_ref_frame_mvs = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "off derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "off ok");
   CHECK(Out.UseTemporal[0] == 0u && Out.UseTemporal[1] == 0u &&
         Out.UseTemporal[2] == 0u, "off use");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 5u && Out.MfKind[2] == 6u,
         "off kinds");
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      CHECK(Out.MfOffset[0][I] == 0 && Out.MfOffset[1][I] == 0 &&
            Out.MfOffset[2][I] == 0, "off offsets %u", I);
      CHECK(REGVAL_AT(Set, MF1REG(I), MF1_OFFSET) == 0u, "off reg mf1 %u", I);
   }

   /* order hint 关闭：距离全 0，BWDREF 等不算在本帧之后，LAST 与 LAST2 入选
    * （计数在 LAST 之后还剩 1，即 2 − 1），两组的距离都是 0，开关都为 1。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   Pp.order_hint_bits = 0u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "bits0 derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "bits0 ok");
   CHECK(Out.MfKind[0] == 1u && Out.MfKind[1] == 2u && Out.MfKind[2] == 0u,
         "bits0 kinds %u %u %u", Out.MfKind[0], Out.MfKind[1], Out.MfKind[2]);
   CHECK(Out.UseTemporal[0] == 1u && Out.UseTemporal[1] == 1u &&
         Out.UseTemporal[2] == 0u, "bits0 use");
   CHECK(Out.CurOffset[0] == 0 && Out.CurROffset[0] == 0, "bits0 cur");

   /* LAST 的当前距离是 +40，超过 ±31：第一组开关为 0，类型仍写 0。 */
   make_mfmv_pp(&Pp, S);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      S[20u + I].OrderHint = Hint[I];
   S[20].OrderHint = 60u;
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "far derive");
   CHECK(run_mfmv(&Pp, &F, S, &Set, &Out, NULL) == VCODEC_AV1_MFMV_OK,
         "far ok");
   CHECK(Out.CurOffset[0] == 40, "far cur %d", Out.CurOffset[0]);
   CHECK(Out.UseTemporal[0] == 0u, "far use0");
   CHECK(Out.MfKind[0] == 1u, "far kind0");
   CHECK(REGVAL(Set, REG_FRAME_REFS, MF1_KIND) == 0u, "far reg kind0");
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++)
      CHECK(REGVAL_AT(Set, MF1REG(I), MF1_OFFSET) == 0u, "far mf1 %u", I);
}

/* 空指针、可省的出参、返回原因码时清 0，以及原因码的短名。 */
static void
test_mfmv_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_SURFACE_TABLE S;
   VCODEC_AV1_FRAME F;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_MFMV Out;
   VCODEC_LAYOUT_ERROR E;

   make_mfmv_pp(&Pp, S);
   CHECK(vcodec_av1_state_derive(&Pp, S, &F, NULL) == VCODEC_AV1_STATE_OK,
         "mfmv reason derive");

   CHECK(vcodec_av1_mfmv_params(NULL, &F, S, &Set, &Out, &E) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "mfmv null pp field %s", E.Field);
   CHECK(vcodec_av1_mfmv_params(&Pp, NULL, S, &Set, &Out, &E) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv null frame");
   CHECK(strcmp(E.Field, "frame") == 0, "mfmv null frame field %s", E.Field);
   CHECK(vcodec_av1_mfmv_params(&Pp, &F, NULL, &Set, &Out, &E) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv null surfaces");
   CHECK(strcmp(E.Field, "surfaces") == 0, "mfmv null surfaces field %s",
         E.Field);
   CHECK(vcodec_av1_mfmv_params(&Pp, &F, S, NULL, &Out, &E) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv null set");
   CHECK(strcmp(E.Field, "set") == 0, "mfmv null set field %s", E.Field);

   CHECK(run_mfmv(&Pp, &F, S, &Set, NULL, NULL) == VCODEC_AV1_MFMV_OK,
         "mfmv null out");
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(vcodec_av1_mfmv_params(NULL, &F, S, &Set, &Out, NULL) ==
         VCODEC_AV1_MFMV_REJ_POINTER, "mfmv out cleared");
   CHECK(Out.MfKind[0] == 0u && Out.CurOffset[6] == 0, "mfmv out cleared fields");

   CHECK(strcmp(vcodec_av1_mfmv_reason_name(VCODEC_AV1_MFMV_OK), "OK") == 0,
         "mfmv reason name ok");
   CHECK(strcmp(vcodec_av1_mfmv_reason_name(VCODEC_AV1_MFMV_REJ_POINTER),
                "POINTER") == 0, "mfmv reason name pointer");
   CHECK(strcmp(vcodec_av1_mfmv_reason_name(99u), "?") == 0,
         "mfmv reason name unknown");
}

/* ------------------------------------------------------------------ *
 * 全局运动段（vcodec_av1_gm.c）的主机单测。期望值按规范 7.11.3.6、7.11.3.7 的
 * 算式手算，覆盖恒等、平移、旋转缩放、仿射、shear 无效、Div_Lut 与原因码。
 * ------------------------------------------------------------------ */

/* 七个参考的运动方式寄存器：184～188，再到 257、262。 */
static const uint32_t GmReg[7] = {
   VDPU981_REG_MV_LAST, VDPU981_REG_MV_LAST2, VDPU981_REG_MV_LAST3,
   VDPU981_REG_MV_GOLDEN, VDPU981_REG_MV_BWDREF, VDPU981_REG_MV_ALTREF2,
   VDPU981_REG_MV_ALTREF,
};

/* 缓冲里第 Ref 项的偏移。 */
#define GM_ENTRY(Ref) ((uint32_t)(Ref) * VCODEC_AV1_GM_ENTRY_SIZE)

static int32_t
gm_get_s32 (const uint8_t *Src)
{
   int32_t V;

   memcpy(&V, Src, sizeof(V));
   return V;
}

static int16_t
gm_get_s16 (const uint8_t *Src)
{
   int16_t V;

   memcpy(&V, Src, sizeof(V));
   return V;
}

/* 一份帧间帧，七个参考的全局运动参数先写成恒等；各用例只改自己关心的字段。 */
static void
make_gm_pp (DXVA_PicParams_AV1 *Pp)
{
   uint32_t I;

   make_state_pp(Pp);
   for (I = 0u; I < VCODEC_AV1_REFS_PER_FRAME; I++) {
      Pp->frame_refs[I].wmmat[0] = 0;
      Pp->frame_refs[I].wmmat[1] = 0;
      Pp->frame_refs[I].wmmat[2] = 1 << 16;
      Pp->frame_refs[I].wmmat[3] = 0;
      Pp->frame_refs[I].wmmat[4] = 0;
      Pp->frame_refs[I].wmmat[5] = 1 << 16;
      Pp->frame_refs[I].wmtype = 0u;
   }
}

/* 运行一次全局运动段。Set 由调用方清 0，与入口的做法相同。 */
static uint32_t
run_gm (const DXVA_PicParams_AV1 *Pp, uint8_t *GlobalModel,
        VCODEC_AV1_REG_SET *Set, VCODEC_AV1_GM *Out,
        VCODEC_LAYOUT_ERROR *Err)
{
   memset(Set, 0, sizeof(*Set));
   return vcodec_av1_gm_params(Pp, GlobalModel, Set, Out, Err);
}

/* Div_Lut 的首尾项与规范 7.11.3.7 的表相同，257 项按算式生成且不增。 */
static void
test_gm_div_lut (void)
{
   static const uint16_t Spec[5] = { 16384u, 16320u, 16257u, 16194u, 16132u };
   uint32_t I;

   for (I = 0u; I < 5u; I++)
      CHECK(vcodec_av1_gm_div_lut(I) == Spec[I], "gm lut %u = %u", I,
            vcodec_av1_gm_div_lut(I));
   CHECK(vcodec_av1_gm_div_lut(253u) == 8240u, "gm lut 253");
   CHECK(vcodec_av1_gm_div_lut(254u) == 8224u, "gm lut 254");
   CHECK(vcodec_av1_gm_div_lut(255u) == 8208u, "gm lut 255");
   CHECK(vcodec_av1_gm_div_lut(256u) == 8192u, "gm lut 256");
   for (I = 1u; I < VCODEC_AV1_GM_DIV_LUT_NUM; I++)
      CHECK(vcodec_av1_gm_div_lut(I) <= vcodec_av1_gm_div_lut(I - 1u),
            "gm lut order %u", I);
}

/* 恒等：六个参数是 0、0、1<<16、0、0、1<<16，四个 shear 参数为 0，运动方式 0；
 * 七项之后到 2048 字节清 0；寄存器里原有的其它字段保留。 */
static void
test_gm_identity (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   memset(Buf, 0xA5, sizeof(Buf));
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK, "gm id ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm id mat 0/1 ref %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 0 && gm_get_s32(E + 12u) == 65536,
            "gm id mat 3/2 ref %u", Ref);
      CHECK(gm_get_s32(E + 16u) == 0 && gm_get_s32(E + 20u) == 65536,
            "gm id mat 4/5 ref %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
            gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
            "gm id shear ref %u", Ref);
      CHECK(Out.WmType[Ref] == 0u && Out.ShearValid[Ref] == 1u,
            "gm id out ref %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 0u, "gm id mode ref %u",
            Ref);
   }
   CHECK(Buf[GM_ENTRY(7)] == 0u && Buf[sizeof(Buf) - 1u] == 0u, "gm id tail");

   /* 寄存器 184 的 bit18 是第三组投影的偏移：本段只按位或 bit27～28。 */
   memset(&Set, 0, sizeof(Set));
   Set.Value[VDPU981_REG_MV_LAST >> 2] = 0x00040000u;
   CHECK(vcodec_av1_gm_params(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm keep ok");
   CHECK((Set.Value[VDPU981_REG_MV_LAST >> 2] & 0x00040000u) != 0u,
         "gm keeps mf3");
}

/*
 * 恒等方式归一为单位矩阵，不读 wmmat。输入是探针内置段第 0 帧（关键帧）的实测
 * 填法：七个参考 Index 为 0xFF、wmtype 为 0、wmmat 全 0（vdecprobe 的
 * VpaFillPicParams 对无效参考只写 Index）。期望与 MPP 写出的缓冲相同：每项第
 * 12～15、20～23 字节是 00 00 01 00，其余 24 字节为 0；shear 算出且为 0。
 * 另一例 wmtype 为 1、wmmat 全 0（设想值）：只对恒等归一，其余方式照原样写 0。
 */
static void
test_gm_identity_zero (void)
{
   static const uint8_t One[4] = { 0x00u, 0x00u, 0x01u, 0x00u };
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref, B;

   make_gm_pp(&Pp);
   Pp.format.frame_type = VCODEC_AV1_FRAME_TYPE_KEY;
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      memset(Pp.frame_refs[Ref].wmmat, 0, sizeof(Pp.frame_refs[Ref].wmmat));
      Pp.frame_refs[Ref].Index = VCODEC_AV1_INVALID_TEXTURE;
      Pp.frame_refs[Ref].wmtype = 0u;
   }
   memset(Buf, 0xA5, sizeof(Buf));
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm id zero ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(memcmp(E + 12u, One, sizeof(One)) == 0, "gm id zero byte 12 ref %u",
            Ref);
      CHECK(memcmp(E + 20u, One, sizeof(One)) == 0, "gm id zero byte 20 ref %u",
            Ref);
      for (B = 0u; B < VCODEC_AV1_GM_ENTRY_SIZE; B++) {
         if ((B >= 12u && B < 16u) || (B >= 20u && B < 24u))
            continue;
         CHECK(E[B] == 0u, "gm id zero ref %u byte %u = 0x%02X", Ref, B, E[B]);
      }
      CHECK(Out.WmMat[Ref][0] == 0 && Out.WmMat[Ref][1] == 0 &&
            Out.WmMat[Ref][2] == 0 && Out.WmMat[Ref][3] == 65536 &&
            Out.WmMat[Ref][4] == 0 && Out.WmMat[Ref][5] == 65536,
            "gm id zero out mat ref %u", Ref);
      CHECK(Out.ShearValid[Ref] == 1u && Out.Alpha[Ref] == 0 &&
            Out.Beta[Ref] == 0 && Out.Gamma[Ref] == 0 && Out.Delta[Ref] == 0,
            "gm id zero shear ref %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 0u, "gm id zero mode ref %u",
            Ref);
   }

   /* 平移方式、wmmat 全 0：不归一，六个参数照原样写 0，shear 不算。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++)
      Pp.frame_refs[Ref].wmtype = 1u;
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm trans zero ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      for (B = 0u; B < VCODEC_AV1_GM_ENTRY_SIZE; B++)
         CHECK(E[B] == 0u, "gm trans zero ref %u byte %u = 0x%02X", Ref, B,
               E[B]);
      CHECK(Out.ShearValid[Ref] == 0u, "gm trans zero shear ref %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 1u,
            "gm trans zero mode ref %u", Ref);
   }
}

/* 平移：wmmat[0]、wmmat[1] 非 0，wmmat[2] 与 wmmat[5] 是 1<<16，四个 shear 参数
 * 仍为 0，运动方式 1。 */
static void
test_gm_translation (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[0] = 1000 + (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmmat[1] = -2000 - (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmtype = 1u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm trans ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 1000 + (int32_t)Ref * 16, "gm trans tx %u",
            Ref);
      CHECK(gm_get_s32(E + 4u) == -2000 - (int32_t)Ref * 16, "gm trans ty %u",
            Ref);
      CHECK(gm_get_s32(E + 8u) == 0 && gm_get_s32(E + 12u) == 65536,
            "gm trans mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == 0 && gm_get_s32(E + 20u) == 65536,
            "gm trans mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
            gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
            "gm trans shear %u", Ref);
      CHECK(Out.WmType[Ref] == 1u && Out.ShearValid[Ref] == 1u,
            "gm trans out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 1u, "gm trans mode %u",
            Ref);
   }
}

/* 旋转缩放：wmmat 为 0、0、73728、4096、-4096、73728，按规范 7.11.3.6 手算
 * alpha 8192、beta 4096、gamma -3648、delta 8448，运动方式 2。 */
static void
test_gm_rotzoom (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = 73728;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 73728;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm rotzoom ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 73728,
            "gm rotzoom mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 73728,
            "gm rotzoom mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 8192, "gm rotzoom alpha %u", Ref);
      CHECK(gm_get_s16(E + 26u) == 4096, "gm rotzoom beta %u", Ref);
      CHECK(gm_get_s16(E + 28u) == -3648, "gm rotzoom gamma %u", Ref);
      CHECK(gm_get_s16(E + 30u) == 8448, "gm rotzoom delta %u", Ref);
      CHECK(Out.Alpha[Ref] == 8192 && Out.Beta[Ref] == 4096 &&
            Out.Gamma[Ref] == -3648 && Out.Delta[Ref] == 8448,
            "gm rotzoom out %u", Ref);
      CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 1u,
            "gm rotzoom out type/valid %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u, "gm rotzoom mode %u",
            Ref);
   }
}

/* 仿射：wmmat 为 0、0、57344、-2048、3072、66560，手算 alpha -8192、
 * beta -2048、gamma 3520、delta 1152，运动方式 3。 */
static void
test_gm_affine (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = 57344;
      Pp.frame_refs[Ref].wmmat[3] = -2048;
      Pp.frame_refs[Ref].wmmat[4] = 3072;
      Pp.frame_refs[Ref].wmmat[5] = 66560;
      Pp.frame_refs[Ref].wmtype = 3u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm affine ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 8u) == -2048 && gm_get_s32(E + 12u) == 57344,
            "gm affine mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == 3072 && gm_get_s32(E + 20u) == 66560,
            "gm affine mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -8192, "gm affine alpha %u", Ref);
      CHECK(gm_get_s16(E + 26u) == -2048, "gm affine beta %u", Ref);
      CHECK(gm_get_s16(E + 28u) == 3520, "gm affine gamma %u", Ref);
      CHECK(gm_get_s16(E + 30u) == 1152, "gm affine delta %u", Ref);
      CHECK(Out.Alpha[Ref] == -8192 && Out.Beta[Ref] == -2048 &&
            Out.Gamma[Ref] == 3520 && Out.Delta[Ref] == 1152,
            "gm affine out %u", Ref);
      CHECK(Out.WmType[Ref] == 3u && Out.ShearValid[Ref] == 1u,
            "gm affine out type/valid %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 3u, "gm affine mode %u",
            Ref);
   }
}

/* wmmat[2] 为 0 与负数各一例：shear 算不出，旋转缩放与仿射保留方式（2/3）与
 * GlobalModel 原 wmmat[0..5]，四个 shear 参数写 -32768（0x8000）哨兵，
 * ShearValid 置 0；Mode 绝不降级为 0。 */
static void
test_gm_shear_invalid (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = 0;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 65536;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm shear zero ok");

   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm shear zero mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 0,
            "gm shear zero mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 65536,
            "gm shear zero mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm shear zero sentinel %u", Ref);
      CHECK(E[24] == 0x00u && E[25] == 0x80u && E[26] == 0x00u &&
            E[27] == 0x80u && E[28] == 0x00u && E[29] == 0x80u &&
            E[30] == 0x00u && E[31] == 0x80u,
            "gm shear zero sentinel bytes %u", Ref);
      CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
            Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
            "gm shear zero out sentinel %u", Ref);
      CHECK(Out.ShearValid[Ref] == 0u, "gm shear zero valid %u", Ref);
      CHECK(Out.WmType[Ref] == 2u, "gm shear zero out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
            "gm shear zero mode %u", Ref);
   }

   /* wmmat[2] 为负：同样写哨兵，方式 3 保持，GlobalModel 保留原 wmmat。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = -65536;
      Pp.frame_refs[Ref].wmtype = 3u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm shear neg ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm shear neg mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == -65536,
            "gm shear neg mat 3/2 %u", Ref);
      CHECK(gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 65536,
            "gm shear neg mat 4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm shear neg sentinel %u", Ref);
      CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
            Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
            "gm shear neg out sentinel %u", Ref);
      CHECK(Out.ShearValid[Ref] == 0u, "gm shear neg valid %u", Ref);
      CHECK(Out.WmType[Ref] == 3u, "gm shear neg out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 3u,
            "gm shear neg mode %u", Ref);
   }
}

/* shear 的四个参数超出范围：wmmat 仍是可算的模型（wmmat[2] 大于 0），但
 * 4|α| + 7|β| >= 2^16，规范 5.9.24 的 is_shear_params_valid 不成立。旋转缩放与
 * 仿射保留方式 2 与原 wmmat[0..5]，四个 shear 参数改写为 -32768 哨兵、
 * ShearValid 置 0；同一帧里平移的参考保持方式 1 与算出的 0 shear。
 * wmmat[2] = 1 << 16 + 8192 时 alpha0 为 8192，wmmat[3] = 8192 给出 beta0 8192：
 * 4 × 8192 + 7 × 8192 = 90112 >= 65536。 */
static void
test_gm_shear_range (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = (1 << 16) + 8192;
      Pp.frame_refs[Ref].wmmat[3] = 8192;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   /* 参考 4 是平移：不看 shear，照原样写。 */
   Pp.frame_refs[4].wmmat[2] = 1 << 16;
   Pp.frame_refs[4].wmmat[3] = 0;
   Pp.frame_refs[4].wmmat[0] = 1234;
   Pp.frame_refs[4].wmtype = 1u;

   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm shear range ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      if (Ref == 4u) {
         CHECK(gm_get_s32(E + 0u) == 1234, "gm shear range trans tx");
         CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
               gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
               "gm shear range trans params");
         CHECK(REGVAL_AT(Set, GmReg[4], GM_MODE) == 1u,
               "gm shear range trans mode");
         CHECK(Out.ShearValid[4] == 1u, "gm shear range trans valid");
         continue;
      }
      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm shear range mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 12u) == 73728, "gm shear range mat 2 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 8192 && gm_get_s32(E + 16u) == 0 &&
            gm_get_s32(E + 20u) == 65536,
            "gm shear range mat 3/4/5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm shear range sentinel %u", Ref);
      CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
            Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
            "gm shear range out sentinel %u", Ref);
      CHECK(Out.ShearValid[Ref] == 0u, "gm shear range valid %u", Ref);
      CHECK(Out.WmType[Ref] == 2u, "gm shear range out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
            "gm shear range mode %u", Ref);
   }
}

/* DXVA 的 wminvalid 为 1：规范说这个参考的全局运动参数无效，参考解码因此不用
 * warped prediction；硬件没有对应的位，旋转缩放与仿射保留方式（2）与原
 * wmmat[0..5]，把四个 shear 参数写 -32768 哨兵、ShearValid 置 0。平移（方式 1）
 * 绝不置哨兵：wminvalid 为 1 时方式与缓冲都保持 1 与原 wmmat。 */
static void
test_gm_wminvalid (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[2] = 73728;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 73728;
      Pp.frame_refs[Ref].wmtype = 2u;
      Pp.frame_refs[Ref].wminvalid = 1u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm invalid ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0 &&
            gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 73728 &&
            gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 73728,
            "gm invalid mat %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm invalid sentinel %u", Ref);
      CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
            Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
            "gm invalid out sentinel %u", Ref);
      CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 0u,
            "gm invalid out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u, "gm invalid mode %u",
            Ref);
   }

   /* 平移（1）在 wminvalid 为 1 时保持 1u，GlobalModel 保留原平移 wmmat，
    * shear 仍按算出的 0 写。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].wmmat[0] = 1000 + (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmmat[1] = -2000 - (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmmat[2] = 1 << 16;
      Pp.frame_refs[Ref].wmmat[3] = 0;
      Pp.frame_refs[Ref].wmmat[4] = 0;
      Pp.frame_refs[Ref].wmmat[5] = 1 << 16;
      Pp.frame_refs[Ref].wmtype = 1u;
      Pp.frame_refs[Ref].wminvalid = 1u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm invalid trans ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 1000 + (int32_t)Ref * 16 &&
            gm_get_s32(E + 4u) == -2000 - (int32_t)Ref * 16,
            "gm invalid trans mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 0 && gm_get_s32(E + 12u) == 65536 &&
            gm_get_s32(E + 16u) == 0 && gm_get_s32(E + 20u) == 65536,
            "gm invalid trans mat 2..5 %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
            gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
            "gm invalid trans params %u", Ref);
      CHECK(Out.WmType[Ref] == 1u && Out.ShearValid[Ref] == 1u,
            "gm invalid trans out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 1u,
            "gm invalid trans mode %u", Ref);
   }
}

/* 参考被缩放（规范 5.9.8 的 is_scaled）：DXVA 的 frame_refs[].width 是参考放大后
 * 的宽，本帧取缩小后的编码宽。旋转缩放与仿射在参考被缩放时保留方式 2 与原
 * wmmat[0..5]，把四个 shear 参数写 -32768 哨兵、ShearValid 置 0；同尺寸的参考
 * 保持方式 2 与按规范算出的 shear。宽高为 0 视为前端未填、不缩放，只有高不同仍
 * 判被缩放；平移（方式 1）在参考被缩放下保持 1u 且 shear 不受影响。 */
static void
test_gm_ref_scaled (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   uint32_t Ref;

   make_gm_pp(&Pp);
   /* 参考 0～3 与当前帧同尺寸，参考 4～6 宽高不同（1920 × 1080 对 352 × 288）。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 352u;
      Pp.frame_refs[Ref].height = 288u;
      Pp.frame_refs[Ref].wmmat[2] = 73728;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 73728;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   for (Ref = 4u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 1920u;
      Pp.frame_refs[Ref].height = 1080u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm scaled ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 0 && gm_get_s32(E + 4u) == 0,
            "gm scaled mat 0/1 %u", Ref);
      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 73728 &&
            gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 73728,
            "gm scaled mat %u", Ref);
      if (Ref < 4u) {
         CHECK(gm_get_s16(E + 24u) == 8192 && gm_get_s16(E + 26u) == 4096 &&
               gm_get_s16(E + 28u) == -3648 && gm_get_s16(E + 30u) == 8448,
               "gm scaled params %u", Ref);
         CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 1u,
               "gm scaled out %u", Ref);
         CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
               "gm scaled mode %u", Ref);
      } else {
         CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
               gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
               "gm scaled sentinel %u", Ref);
         CHECK(Out.Alpha[Ref] == -32768 && Out.Beta[Ref] == -32768 &&
               Out.Gamma[Ref] == -32768 && Out.Delta[Ref] == -32768,
               "gm scaled out sentinel %u", Ref);
         CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 0u,
               "gm scaled out %u", Ref);
         CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
               "gm scaled mode %u", Ref);
      }
   }

   /* 宽高都是 0 视为前端未填、按未缩放处理（方式 2 与正常 shear）；只有高度不同
    * （289 对 288）仍判被缩放，方式 2 不变但 shear 写哨兵。 */
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 0u;
      Pp.frame_refs[Ref].height = 0u;
   }
   Pp.frame_refs[1].height = 289u;
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm scaled zero ok");
   CHECK(REGVAL_AT(Set, GmReg[1], GM_MODE) == 2u, "gm scaled height only");
   CHECK(Out.WmType[1] == 2u && Out.ShearValid[1] == 0u &&
         gm_get_s16(Buf + GM_ENTRY(1) + 24u) == -32768,
         "gm scaled height only sentinel");
   CHECK(REGVAL_AT(Set, GmReg[0], GM_MODE) == 2u, "gm scaled unknown size");
   CHECK(Out.WmType[0] == 2u && Out.ShearValid[0] == 1u &&
         gm_get_s16(Buf + GM_ENTRY(0) + 24u) == 8192,
         "gm scaled unknown size shear");

   /* 本帧超分时 DXVA 的 width 是放大宽（704），编码宽是 469，参考宽 704 与编码宽
    * 不同，按 gm_ref_scaled 判被缩放：方式 2 保持，原 wmmat 保留，四个 shear 参数
    * 写 -32768 哨兵。 */
   make_gm_pp(&Pp);
   Pp.width = 704u;
   Pp.height = 288u;
   Pp.coding.superres = 1u;
   Pp.superres_denom = 12u;
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 704u;
      Pp.frame_refs[Ref].height = 288u;
      Pp.frame_refs[Ref].wmmat[2] = 73728;
      Pp.frame_refs[Ref].wmmat[3] = 4096;
      Pp.frame_refs[Ref].wmmat[4] = -4096;
      Pp.frame_refs[Ref].wmmat[5] = 73728;
      Pp.frame_refs[Ref].wmtype = 2u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm scaled superres ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 8u) == 4096 && gm_get_s32(E + 12u) == 73728 &&
            gm_get_s32(E + 16u) == -4096 && gm_get_s32(E + 20u) == 73728,
            "gm scaled superres mat %u", Ref);
      CHECK(gm_get_s16(E + 24u) == -32768 && gm_get_s16(E + 26u) == -32768 &&
            gm_get_s16(E + 28u) == -32768 && gm_get_s16(E + 30u) == -32768,
            "gm scaled superres sentinel %u", Ref);
      CHECK(Out.WmType[Ref] == 2u && Out.ShearValid[Ref] == 0u,
            "gm scaled superres out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 2u,
            "gm scaled superres mode %u", Ref);
   }

   /* 平移（方式 1）在参考被缩放下保持 1u、原平移 wmmat 与算出的 0 shear。 */
   make_gm_pp(&Pp);
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 352u;
      Pp.frame_refs[Ref].height = 288u;
      Pp.frame_refs[Ref].wmmat[0] = 1000 + (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmmat[1] = -2000 - (int32_t)Ref * 16;
      Pp.frame_refs[Ref].wmtype = 1u;
   }
   for (Ref = 4u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      Pp.frame_refs[Ref].width = 1920u;
      Pp.frame_refs[Ref].height = 1080u;
   }
   CHECK(run_gm(&Pp, Buf, &Set, &Out, NULL) == VCODEC_AV1_GM_OK,
         "gm scaled trans ok");
   for (Ref = 0u; Ref < VCODEC_AV1_REFS_PER_FRAME; Ref++) {
      const uint8_t *E = Buf + GM_ENTRY(Ref);

      CHECK(gm_get_s32(E + 0u) == 1000 + (int32_t)Ref * 16 &&
            gm_get_s32(E + 4u) == -2000 - (int32_t)Ref * 16 &&
            gm_get_s32(E + 12u) == 65536 && gm_get_s32(E + 20u) == 65536,
            "gm scaled trans mat %u", Ref);
      CHECK(gm_get_s16(E + 24u) == 0 && gm_get_s16(E + 26u) == 0 &&
            gm_get_s16(E + 28u) == 0 && gm_get_s16(E + 30u) == 0,
            "gm scaled trans params %u", Ref);
      CHECK(Out.WmType[Ref] == 1u && Out.ShearValid[Ref] == 1u,
            "gm scaled trans out %u", Ref);
      CHECK(REGVAL_AT(Set, GmReg[Ref], GM_MODE) == 1u,
            "gm scaled trans mode %u", Ref);
   }
}

/* 空指针、可省的出参、返回原因码时清 0，以及原因码的短名。 */
static void
test_gm_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_GM Out;
   uint8_t Buf[VCODEC_AV1_GLOBAL_MODEL_SIZE];
   VCODEC_LAYOUT_ERROR E;

   make_gm_pp(&Pp);

   CHECK(vcodec_av1_gm_params(NULL, Buf, &Set, &Out, &E) ==
         VCODEC_AV1_GM_REJ_POINTER, "gm null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "gm null pp field %s", E.Field);
   CHECK(vcodec_av1_gm_params(&Pp, NULL, &Set, &Out, &E) ==
         VCODEC_AV1_GM_REJ_POINTER, "gm null buf");
   CHECK(strcmp(E.Field, "global_model") == 0, "gm null buf field %s",
         E.Field);
   CHECK(vcodec_av1_gm_params(&Pp, Buf, NULL, &Out, &E) ==
         VCODEC_AV1_GM_REJ_POINTER, "gm null set");
   CHECK(strcmp(E.Field, "set") == 0, "gm null set field %s", E.Field);

   CHECK(run_gm(&Pp, Buf, &Set, NULL, NULL) == VCODEC_AV1_GM_OK,
         "gm null out");
   memset(&Out, 0xFF, sizeof(Out));
   CHECK(vcodec_av1_gm_params(NULL, Buf, &Set, &Out, NULL) ==
         VCODEC_AV1_GM_REJ_POINTER, "gm out cleared");
   CHECK(Out.WmType[0] == 0u && Out.Alpha[6] == 0, "gm out cleared fields");

   CHECK(strcmp(vcodec_av1_gm_reason_name(VCODEC_AV1_GM_OK), "OK") == 0,
         "gm reason name ok");
   CHECK(strcmp(vcodec_av1_gm_reason_name(VCODEC_AV1_GM_REJ_POINTER),
                "POINTER") == 0, "gm reason name pointer");
   CHECK(strcmp(vcodec_av1_gm_reason_name(99u), "?") == 0,
         "gm reason name unknown");
}

/* ------------------------------------------------------------------ *
 * 后处理器输出段（vcodec_av1_pp.c）的主机单测。期望值按主线的写法手算：
 * 寄存器 322 的输出格式（P010 1、NV12 3）与输入格式 0，寄存器 329 的两个
 * 行距，寄存器 331 的输入宽高（图像宽高的一半，向上取整），寄存器 332 的输出
 * 宽高（输入的两倍），寄存器
 * 394 的重复次数，以及色度地址 = 输出起点 + 行距 × 对齐高度。
 * ------------------------------------------------------------------ */

/* 运行一次后处理器输出段。Set 由调用方清 0，与入口的做法相同。 */
static uint32_t
run_pp (const DXVA_PicParams_AV1 *Pp, const VCODEC_AV1_PP_OUT *PpLayout,
        uint64_t Addr, VCODEC_AV1_REG_SET *Set, VCODEC_AV1_PP *Out,
        VCODEC_LAYOUT_ERROR *Err)
{
   memset(Set, 0, sizeof(*Set));
   return vcodec_av1_pp_params(Pp, PpLayout, Addr, Set, Out, Err);
}

/* 后处理器寄存器的字段：输出开关、两个格式、两个行距、两个尺寸与重复次数。 */
static void
check_pp_regs (const char *Name, const VCODEC_AV1_REG_SET *Set,
               uint32_t Format, uint32_t Stride, uint32_t InW, uint32_t InH,
               uint32_t OutW, uint32_t OutH)
{
   CHECK(REGVAL(*Set, REG_PP_OUT, PP_OUT_ENABLE) == 1u, "%s: out enable",
         Name);
   CHECK(REGVAL(*Set, REG_PP_FORMAT, PP_OUT_FORMAT) == Format,
         "%s: out format %u", Name,
         REGVAL(*Set, REG_PP_FORMAT, PP_OUT_FORMAT));
   CHECK(REGVAL(*Set, REG_PP_FORMAT, PP_IN_FORMAT) == 0u, "%s: in format",
         Name);
   CHECK(REGVAL(*Set, REG_PP_STRIDE, PP_Y_STRIDE) == Stride,
         "%s: y stride %u", Name, REGVAL(*Set, REG_PP_STRIDE, PP_Y_STRIDE));
   CHECK(REGVAL(*Set, REG_PP_STRIDE, PP_C_STRIDE) == Stride,
         "%s: c stride %u", Name, REGVAL(*Set, REG_PP_STRIDE, PP_C_STRIDE));
   CHECK(REGVAL(*Set, REG_PP_IN_DIM, PP_IN_WIDTH) == InW,
         "%s: in width %u", Name, REGVAL(*Set, REG_PP_IN_DIM, PP_IN_WIDTH));
   CHECK(REGVAL(*Set, REG_PP_IN_DIM, PP_IN_HEIGHT) == InH,
         "%s: in height %u", Name, REGVAL(*Set, REG_PP_IN_DIM, PP_IN_HEIGHT));
   CHECK(REGVAL(*Set, REG_PP_OUT_DIM, PP_OUT_WIDTH) == OutW,
         "%s: out width %u", Name, REGVAL(*Set, REG_PP_OUT_DIM, PP_OUT_WIDTH));
   CHECK(REGVAL(*Set, REG_PP_OUT_DIM, PP_OUT_HEIGHT) == OutH,
         "%s: out height %u", Name,
         REGVAL(*Set, REG_PP_OUT_DIM, PP_OUT_HEIGHT));
   CHECK(REGVAL(*Set, REG_PP_DUP, PP0_DUP_HOR) == 1u, "%s: pp0 dup hor",
         Name);
   CHECK(REGVAL(*Set, REG_PP_DUP, PP0_DUP_VER) == 1u, "%s: pp0 dup ver",
         Name);
   CHECK(REGVAL(*Set, REG_PP_DUP, PP1_DUP_HOR) == 0u, "%s: pp1 dup hor",
         Name);
   CHECK(REGVAL(*Set, REG_PP_DUP, PP1_DUP_VER) == 0u, "%s: pp1 dup ver",
         Name);
   /* 寄存器 260 的九个字段全部为 0：总开关、上下变换、裁剪、混合、抖动与 P010
    * 格式位。 */
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_ENABLE) == 0u, "%s: pp enable", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_DOWN_LEVEL) == 0u, "%s: pp down level",
         Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_UP_LEVEL) == 0u, "%s: pp up level", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_CROP) == 0u, "%s: pp crop", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_FORMAT_CUSTOM1) == 0u,
         "%s: pp format custom1", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_FORMAT_P010) == 0u, "%s: pp p010", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_ABLEND_CROP) == 0u, "%s: pp ablend crop",
         Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_DITHER) == 0u, "%s: pp dither", Name);
   CHECK(REGVAL(*Set, REG_PP_CTRL, PP_BLEND) == 0u, "%s: pp blend", Name);
   CHECK(Set->Value[VDPU981_REG_PP_CTRL >> 2] == 0u, "%s: pp ctrl zero", Name);
}

/* 352×288 的 NV12：行距 352、对齐高度 288，色度起点是 352 × 288 = 101,376。 */
static void
test_pp_nv12 (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp nv12 ok");
   check_pp_regs("pp nv12", &Set, VCODEC_AV1_PP_FORMAT_NV12, 352u, 176u, 144u,
                 352u, 288u);
   CHECK(Out.LumaAddr == 0x10000000u, "pp nv12 luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x10018C00u, "pp nv12 chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 66×66 的 P010：行距 144、对齐高度 72，色度起点是 144 × 72 = 10,368；
 * 输出起点取 4 GiB 以上，核对地址按 64 位原样带回。 */
static void
test_pp_p010 (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 66u;
   Pp.height = 66u;
   L = layout_ok(66u, 66u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 144u, 72u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x123456789ull, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp p010 ok");
   check_pp_regs("pp p010", &Set, VCODEC_AV1_PP_FORMAT_P010, 144u, 33u, 33u,
                 66u, 66u);
   CHECK(Out.LumaAddr == 0x123456789ull, "pp p010 luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x123459009ull, "pp p010 chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 1920×1080 的 P010：行距 3840、对齐高度 1088，色度起点是 3840 × 1088 =
 * 4,177,920，不用可见高度 1080。 */
static void
test_pp_1080 (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 1920u;
   Pp.height = 1080u;
   L = layout_ok(1920u, 1080u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 3840u,
                 1088u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x20000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp 1080 ok");
   check_pp_regs("pp 1080", &Set, VCODEC_AV1_PP_FORMAT_P010, 3840u, 960u, 540u,
                 1920u, 1080u);
   CHECK(Out.ChromaAddr == 0x203FC000u, "pp 1080 chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 64×64 的 NV12：尺寸下限。行距 64、对齐高度 64，色度起点是 64 × 64 = 4096；
 * 输入宽高是 32 × 32，四个 16 位字段都不溢出。 */
static void
test_pp_min (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 64u;
   Pp.height = 64u;
   L = layout_ok(64u, 64u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 64u, 64u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp min ok");
   check_pp_regs("pp min", &Set, VCODEC_AV1_PP_FORMAT_NV12, 64u, 32u, 32u,
                 64u, 64u);
   CHECK(Out.LumaAddr == 0x10000000u, "pp min luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x10001000u, "pp min chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 4096×2304 的 P010：尺寸上限。行距 8192、对齐高度 2304，色度起点是
 * 8192 × 2304 = 18,874,368；输入宽高是 2048 × 1152，输出宽高 4096 × 2304 都
 * 落在 16 位字段内。 */
static void
test_pp_max (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 4096u;
   Pp.height = 2304u;
   L = layout_ok(4096u, 2304u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 8192u,
                 2304u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x30000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp max ok");
   check_pp_regs("pp max", &Set, VCODEC_AV1_PP_FORMAT_P010, 8192u, 2048u,
                 1152u, 4096u, 2304u);
   CHECK(Out.LumaAddr == 0x30000000u, "pp max luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x31200000u, "pp max chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 奇数宽高：后处理器只输出输入宽高两倍的像素，输入
 * 宽高向上取整，输出宽高是它的两倍。Argon test1115 的 142×67 P010（行距 288、
 * 对齐高度 72）按向下取整写 71 × 33、142 × 66 时，开发板输出的第 66 行亮度与
 * 第 33 行色度是填充值；应写 71 × 34、142 × 68。165×123 的 NV12（行距 176、
 * 对齐高度 128）宽高都是奇数，应写 83 × 62、166 × 124。多出的一列一行落在
 * 行距与对齐高度之内，色度起点仍是行距 × 对齐高度。 */
static void
test_pp_odd (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   Pp.width = 142u;
   Pp.height = 67u;
   L = layout_ok(142u, 67u, 10u, 1u, VCODEC_AV1_PP_FORMAT_P010, 288u, 72u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp odd height ok");
   check_pp_regs("pp odd height", &Set, VCODEC_AV1_PP_FORMAT_P010, 288u, 71u,
                 34u, 142u, 68u);
   CHECK(68u <= L.Pp.HeightAligned, "pp odd height: rows %u",
         L.Pp.HeightAligned);
   CHECK(Out.LumaAddr == 0x10000000u, "pp odd height luma %llx",
         (unsigned long long)Out.LumaAddr);
   CHECK(Out.ChromaAddr == 0x10005100u, "pp odd height chroma %llx",
         (unsigned long long)Out.ChromaAddr);

   make_state_pp(&Pp);
   Pp.width = 165u;
   Pp.height = 123u;
   L = layout_ok(165u, 123u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 176u, 128u, 0u);
   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp odd both ok");
   check_pp_regs("pp odd both", &Set, VCODEC_AV1_PP_FORMAT_NV12, 176u, 83u,
                 62u, 166u, 124u);
   CHECK(166u <= L.Pp.Stride && 124u <= L.Pp.HeightAligned,
         "pp odd both: stride %u rows %u", L.Pp.Stride, L.Pp.HeightAligned);
   CHECK(Out.ChromaAddr == 0x10005800u, "pp odd both chroma %llx",
         (unsigned long long)Out.ChromaAddr);
}

/* 只按位或：寄存器 322 的水平缩放比与寄存器 260 的混合位由别的用途预先写入，
 * 本段不动它们。 */
static void
test_pp_keep (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;

   make_state_pp(&Pp);
   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 0u);
   memset(&Set, 0, sizeof(Set));
   Set.Value[VDPU981_REG_PP_FORMAT >> 2] = 0x00012345u;
   Set.Value[VDPU981_REG_PP_CTRL >> 2] = 0x00200000u;
   CHECK(vcodec_av1_pp_params(&Pp, &L.Pp, 0x10000000u, &Set, &Out, NULL) ==
         VCODEC_AV1_PP_OK, "pp keep ok");
   CHECK((Set.Value[VDPU981_REG_PP_FORMAT >> 2] & 0x0003FFFFu) == 0x00012345u,
         "pp keep hratio");
   CHECK((Set.Value[VDPU981_REG_PP_CTRL >> 2] & 0x00200000u) != 0u,
         "pp keep blend");
}

/* 空指针、地址为 0、格式不在范围、可省的出参、返回原因码时 Out 清 0 而 Set
 * 不动，以及原因码的短名。 */
static void
test_pp_reason (void)
{
   DXVA_PicParams_AV1 Pp;
   VCODEC_AV1_LAYOUT L;
   VCODEC_AV1_REG_SET Set;
   VCODEC_AV1_PP Out;
   VCODEC_LAYOUT_ERROR E;
   uint32_t Bad;

   make_state_pp(&Pp);
   L = layout_ok(352u, 288u, 8u, 1u, VCODEC_AV1_PP_FORMAT_NV12, 352u, 288u,
                 0u);

   CHECK(vcodec_av1_pp_params(NULL, &L.Pp, 0x10000000u, &Set, &Out, &E) ==
         VCODEC_AV1_PP_REJ_POINTER, "pp null pp");
   CHECK(strcmp(E.Field, "pp") == 0, "pp null pp field %s", E.Field);
   CHECK(vcodec_av1_pp_params(&Pp, NULL, 0x10000000u, &Set, &Out, &E) ==
         VCODEC_AV1_PP_REJ_POINTER, "pp null layout");
   CHECK(strcmp(E.Field, "pp_layout") == 0, "pp null layout field %s", E.Field);
   CHECK(vcodec_av1_pp_params(&Pp, &L.Pp, 0x10000000u, NULL, &Out, &E) ==
         VCODEC_AV1_PP_REJ_POINTER, "pp null set");
   CHECK(strcmp(E.Field, "set") == 0, "pp null set field %s", E.Field);

   CHECK(run_pp(&Pp, &L.Pp, 0u, &Set, &Out, &E) == VCODEC_AV1_PP_REJ_ADDR,
         "pp addr zero");
   CHECK(strcmp(E.Field, "output_addr") == 0 && E.Value == 0u,
         "pp addr zero reason");

   /* 格式不在范围：0、2、10（NV15）与 0xFFFF 各一例。 */
   for (Bad = 0u; Bad < 4u; Bad++) {
      VCODEC_AV1_PP_OUT PpLayout = L.Pp;
      uint32_t Format = (Bad == 0u) ? 0u : (Bad == 1u) ? 2u
                        : (Bad == 2u) ? 10u : 0xFFFFu;

      PpLayout.Format = Format;
      memset(&Set, 0, sizeof(Set));
      Set.Value[VDPU981_REG_PP_OUT >> 2] = 0x000000FFu;
      memset(&Out, 0xFF, sizeof(Out));
      CHECK(vcodec_av1_pp_params(&Pp, &PpLayout, 0x10000000u, &Set, &Out,
                                 &E) == VCODEC_AV1_PP_REJ_FORMAT,
            "pp format %u", Format);
      CHECK(E.Field != NULL && strcmp(E.Field, "pp_format") == 0 &&
            E.Value == Format, "pp format %u reason", Format);
      CHECK(Set.Value[VDPU981_REG_PP_OUT >> 2] == 0x000000FFu,
            "pp format %u set untouched", Format);
      CHECK(Out.LumaAddr == 0u && Out.ChromaAddr == 0u,
            "pp format %u out cleared", Format);
   }

   CHECK(run_pp(&Pp, &L.Pp, 0x10000000u, &Set, NULL, NULL) ==
         VCODEC_AV1_PP_OK, "pp null out");

   CHECK(strcmp(vcodec_av1_pp_reason_name(VCODEC_AV1_PP_OK), "OK") == 0,
         "pp reason name ok");
   CHECK(strcmp(vcodec_av1_pp_reason_name(VCODEC_AV1_PP_REJ_POINTER),
                "POINTER") == 0, "pp reason name pointer");
   CHECK(strcmp(vcodec_av1_pp_reason_name(VCODEC_AV1_PP_REJ_ADDR), "ADDR") == 0,
         "pp reason name addr");
   CHECK(strcmp(vcodec_av1_pp_reason_name(VCODEC_AV1_PP_REJ_FORMAT),
                "FORMAT") == 0, "pp reason name format");
   CHECK(strcmp(vcodec_av1_pp_reason_name(99u), "?") == 0,
         "pp reason name unknown");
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
   test_state_relative_dist();
   test_state_sign_bias();
   test_state_sign_bias_wrap();
   test_state_skip_mode();
   test_state_coded_lossless();
   test_state_seg_ids();
   test_state_commit();
   test_state_unspecified();
   test_state_reason();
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
   test_refs_basic();
   test_refs_missing();
   test_refs_intrabc();
   test_refs_superres();
   test_refs_unspecified();
   test_refs_texture_count();
   test_refs_reason();
   test_refs_intra();
   test_refs_scale_limit();
   test_mfmv_basic();
   test_mfmv_overlay();
   test_mfmv_altref_groups();
   test_mfmv_reject_refs();
   test_mfmv_switch();
   test_mfmv_reason();
   test_gm_div_lut();
   test_gm_identity();
   test_gm_identity_zero();
   test_gm_translation();
   test_gm_rotzoom();
   test_gm_affine();
   test_gm_shear_invalid();
   test_gm_shear_range();
   test_gm_wminvalid();
   test_gm_ref_scaled();
   test_gm_reason();
   test_pp_nv12();
   test_pp_p010();
   test_pp_1080();
   test_pp_min();
   test_pp_max();
   test_pp_odd();
   test_pp_keep();
   test_pp_reason();
   test_build_key();
   test_build_tile_size_bytes();
   test_build_inter();
   test_build_timeout();
   test_build_reason();
   test_build_decoder_layout();
   test_build_segmap_er();
   test_error_resilient_and_ref_adj();

   if (failures) {
      printf("vcodec_av1: %d failure(s)\n", failures);
      return 1;
   }
   printf("vcodec_av1: all passed\n");
   return 0;
}
