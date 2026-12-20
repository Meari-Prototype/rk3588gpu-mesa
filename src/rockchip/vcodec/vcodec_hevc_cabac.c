/*
 * Copyright © 2026 Meari
 * Copyright (c) 2010-2026, ITU/ISO/IEC
 * SPDX-License-Identifier: MIT AND BSD-3-Clause
 *
 * 本项目写的函数按 MIT 发布；从 HM 导入的 initValue 表按 BSD-3-Clause
 * 发布，许可全文见下。
 */
// 文档：VID-REG-HEVC

/*
 * HEVC 的 CABAC 初始化值与硬件表。
 *
 * 下面的 initValue 表导入自 HM 参考软件的 ContextTables.h（HM-19.0）：
 * ext-src/hm-hevc/source/Lib/TLibCommon/ContextTables.h。该文件按
 * BSD-3-Clause 发布；原版权行与许可全文如下。
 *
 * The copyright in this software is being made available under the BSD
 * License, included below. This software may be subject to other third party
 * and contributor rights, including patent rights, and no such rights are
 * granted under this license.
 *
 * Copyright (c) 2010-2026, ITU/ISO/IEC
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 *  * Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *  * Neither the name of the ITU/ISO/IEC nor the names of its contributors may
 *    be used to endorse or promote products derived from this software without
 *    specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 *
 * HM 的表行按 B、P、I 三种 slice 排。硬件表是 3 种 initType × 52 个 QP ×
 * 176 字节，initType 0 为 I、1 为 P、2 为 B，按 initType、QP 依次排；每个字节
 * 是规范 9.3.2.2 的 (valMps << 6) | pStateIdx。initValue 到硬件表位置的对应按
 * MPP 的成品表（hal/rkdec/h265d/hal_h265d_com.c 的 cabac_table）反推，分段与
 * 依据见 rk3588gpu-win/docs/video/decode-regs/hevc/reference.md。位置 165～175 在每行末尾
 * 恒为 0；位置 39～41、126～127、158～164 在三种 initType 下都是 154（CNU，
 * 该槽位没有对应的上下文），MPP 的表分不出它们属于哪一个不用的上下文。
 *
 * CABAC_CNU 是 HM 的 CNU（Context model Not Used），CABAC_ZERO 是行末的 0。
 */

#include <string.h>

#include "vcodec_hevc.h"

#define CABAC_INIT_TYPES 3u
#define CABAC_INIT_QPS   52u
#define CABAC_SLOTS      176u

/* HM 的 CNU：不用的上下文模型的初始化值。 */
#define CABAC_CNU 154u

/* cu_transquant_bypass_flag */
static const uint8_t INIT_CU_TRANSQUANT_BYPASS_FLAG[3][1] = {
   { 154 },  /* B */
   { 154 },  /* P */
   { 154 },  /* I */
};

/* split_cu_flag */
static const uint8_t INIT_SPLIT_FLAG[3][3] = {
   { 107, 139, 126 },  /* B */
   { 107, 139, 126 },  /* P */
   { 139, 141, 157 },  /* I */
};

/* cu_skip_flag（I 列为 CNU） */
static const uint8_t INIT_SKIP_FLAG[3][3] = {
   { 197, 185, 201 },  /* B */
   { 197, 185, 201 },  /* P */
   { 154, 154, 154 },  /* I */
};

/* merge_flag（I 列为 CNU） */
static const uint8_t INIT_MERGE_FLAG_EXT[3][1] = {
   { 154 },  /* B */
   { 110 },  /* P */
   { 154 },  /* I */
};

/* merge_idx（I 列为 CNU） */
static const uint8_t INIT_MERGE_IDX_EXT[3][1] = {
   { 137 },  /* B */
   { 122 },  /* P */
   { 154 },  /* I */
};

/* part_mode（I 列只有第 0 项） */
static const uint8_t INIT_PART_SIZE[3][4] = {
   { 154, 139, 154, 154 },  /* B */
   { 154, 139, 154, 154 },  /* P */
   { 184, 154, 154, 154 },  /* I */
};

/* pred_mode_flag（I 列为 CNU） */
static const uint8_t INIT_PRED_MODE[3][1] = {
   { 134 },  /* B */
   { 149 },  /* P */
   { 154 },  /* I */
};

/* prev_intra_luma_pred_flag */
static const uint8_t INIT_INTRA_PRED_MODE[3][1] = {
   { 183 },  /* B */
   { 154 },  /* P */
   { 184 },  /* I */
};

/* intra_chroma_pred_mode（HM 每行有第 2 项 139，规范只有第 1 项） */
static const uint8_t INIT_CHROMA_PRED_MODE[3][2] = {
   { 152, 139 },  /* B */
   { 152, 139 },  /* P */
   {  63, 139 },  /* I */
};

/* inter_pred_idc（I 列为 CNU） */
static const uint8_t INIT_INTER_DIR[3][5] = {
   {  95,  79,  63,  31,  31 },  /* B */
   {  95,  79,  63,  31,  31 },  /* P */
   { 154, 154, 154, 154, 154 },  /* I */
};

/* abs_mvd_greater0_flag 与 abs_mvd_greater1_flag（I 列为 CNU） */
static const uint8_t INIT_MVD[3][2] = {
   { 169, 198 },  /* B */
   { 140, 198 },  /* P */
   { 154, 154 },  /* I */
};

/* ref_idx_l0 与 ref_idx_l1（I 列为 CNU） */
static const uint8_t INIT_REF_PIC[3][2] = {
   { 153, 153 },  /* B */
   { 153, 153 },  /* P */
   { 154, 154 },  /* I */
};

/* cbf_luma与 cbf_cb、cbf_cr：前 5 列是亮度，后 5 列是色度 */
static const uint8_t INIT_QT_CBF[3][10] = {
   { 153, 111, 154, 154, 154, 149,  92, 167, 154, 154 },  /* B */
   { 153, 111, 154, 154, 154, 149, 107, 167, 154, 154 },  /* P */
   { 111, 141, 154, 154, 154,  94, 138, 182, 154, 154 },  /* I */
};

/* rqt_root_cbf（I 列为 CNU） */
static const uint8_t INIT_QT_ROOT_CBF[3][1] = {
   {  79 },  /* B */
   {  79 },  /* P */
   { 154 },  /* I */
};

/* last_sig_coeff_x_prefix 与 last_sig_coeff_y_prefix：前 15 列是亮度，后 15 列是色度 */
static const uint8_t INIT_LAST[3][30] = {
   { 125, 110, 124, 110,  95,  94, 125, 111, 111,  79, 125, 126, 111, 111,  79, 108, 123,  93, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154 },  /* B */
   { 125, 110,  94, 110,  95,  79, 125, 111, 110,  78, 110, 111, 111,  95,  94, 108, 123, 108, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154 },  /* P */
   { 110, 110, 124, 125, 140, 153, 125, 127, 140, 109, 111, 143, 127, 111,  79, 108, 123,  63, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154, 154 },  /* I */
};

/* coded_sub_block_flag */
static const uint8_t INIT_SIG_CG_FLAG[3][4] = {
   { 121, 140,  61, 154 },  /* B */
   { 121, 140,  61, 154 },  /* P */
   {  91, 171, 134, 141 },  /* I */
};

/* sig_coeff_flag：前 28 列是亮度，后 16 列是色度 */
static const uint8_t INIT_SIG_FLAG[3][44] = {
   { 170, 154, 139, 153, 139, 123, 123,  63, 124, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154, 140, 170, 153, 138, 138, 122, 121, 122, 121, 167, 151, 183, 140, 151, 183, 140, 140 },  /* B */
   { 155, 154, 139, 153, 139, 123, 123,  63, 153, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154, 140, 170, 153, 123, 123, 107, 121, 107, 121, 167, 151, 183, 140, 151, 183, 140, 140 },  /* P */
   { 111, 111, 125, 110, 110,  94, 124, 108, 124, 107, 125, 141, 179, 153, 125, 107, 125, 141, 179, 153, 125, 107, 125, 141, 179, 153, 125, 141, 140, 139, 182, 182, 152, 136, 152, 136, 153, 136, 139, 111, 136, 139, 111, 111 },  /* I */
};

/* coeff_abs_level_greater1_flag：前 16 列是亮度，后 8 列是色度 */
static const uint8_t INIT_ONE_FLAG[3][24] = {
   { 154, 196, 167, 167, 154, 152, 167, 182, 182, 134, 149, 136, 153, 121, 136, 122, 169, 208, 166, 167, 154, 152, 167, 182 },  /* B */
   { 154, 196, 196, 167, 154, 152, 167, 182, 182, 134, 149, 136, 153, 121, 136, 137, 169, 194, 166, 167, 154, 167, 137, 182 },  /* P */
   { 140,  92, 137, 138, 140, 152, 138, 139, 153,  74, 149,  92, 139, 107, 122, 152, 140, 179, 166, 182, 140, 227, 122, 197 },  /* I */
};

/* coeff_abs_level_greater2_flag：前 4 列是亮度，后 2 列是色度 */
static const uint8_t INIT_ABS_FLAG[3][6] = {
   { 107, 167,  91, 107, 107, 167 },  /* B */
   { 107, 167,  91, 122, 107, 167 },  /* P */
   { 138, 153, 136, 167, 152, 152 },  /* I */
};

/* mvp_l0_flag 与 mvp_l1_flag（I 列为 CNU） */
static const uint8_t INIT_MVP_IDX[3][1] = {
   { 168 },  /* B */
   { 168 },  /* P */
   { 154 },  /* I */
};

/* sao_merge_left_flag 与 sao_merge_up_flag */
static const uint8_t INIT_SAO_MERGE_FLAG[3][1] = {
   { 153 },  /* B */
   { 153 },  /* P */
   { 153 },  /* I */
};

/* sao_type_idx_luma 与 sao_type_idx_chroma */
static const uint8_t INIT_SAO_TYPE_IDX[3][1] = {
   { 160 },  /* B */
   { 185 },  /* P */
   { 200 },  /* I */
};

/* split_transform_flag */
static const uint8_t INIT_TRANS_SUBDIV_FLAG[3][3] = {
   { 224, 167, 122 },  /* B */
   { 124, 138,  94 },  /* P */
   { 153, 138, 138 },  /* I */
};

/* transform_skip_flag（2 列） */
static const uint8_t INIT_TRANSFORMSKIP_FLAG[3][2] = {
   { 139, 139 },  /* B */
   { 139, 139 },  /* P */
   { 139, 139 },  /* I */
};

/*
 * 上表的编号。行按 HM 的 B、P、I 三种 slice 排；一项取 Type 为 0、1、2（I、
 * P、B）时是第 2 - Type 行。
 */
enum cabac_source {
   CABAC_SRC_CU_TRANSQUANT_BYPASS_FLAG,
   CABAC_SRC_SPLIT_FLAG,
   CABAC_SRC_SKIP_FLAG,
   CABAC_SRC_MERGE_FLAG_EXT,
   CABAC_SRC_MERGE_IDX_EXT,
   CABAC_SRC_PART_SIZE,
   CABAC_SRC_PRED_MODE,
   CABAC_SRC_INTRA_PRED_MODE,
   CABAC_SRC_CHROMA_PRED_MODE,
   CABAC_SRC_INTER_DIR,
   CABAC_SRC_MVD,
   CABAC_SRC_REF_PIC,
   CABAC_SRC_QT_CBF,
   CABAC_SRC_QT_ROOT_CBF,
   CABAC_SRC_LAST,
   CABAC_SRC_SIG_CG_FLAG,
   CABAC_SRC_SIG_FLAG,
   CABAC_SRC_ONE_FLAG,
   CABAC_SRC_ABS_FLAG,
   CABAC_SRC_MVP_IDX,
   CABAC_SRC_SAO_MERGE_FLAG,
   CABAC_SRC_SAO_TYPE_IDX,
   CABAC_SRC_TRANS_SUBDIV_FLAG,
   CABAC_SRC_TRANSFORMSKIP_FLAG,
   CABAC_SRC_CNU,
   CABAC_SRC_ZERO,
   CABAC_SRC_COUNT
};

static const uint8_t *const CabacInitSource[CABAC_SRC_COUNT] = {
   &INIT_CU_TRANSQUANT_BYPASS_FLAG[0][0],
   &INIT_SPLIT_FLAG[0][0],
   &INIT_SKIP_FLAG[0][0],
   &INIT_MERGE_FLAG_EXT[0][0],
   &INIT_MERGE_IDX_EXT[0][0],
   &INIT_PART_SIZE[0][0],
   &INIT_PRED_MODE[0][0],
   &INIT_INTRA_PRED_MODE[0][0],
   &INIT_CHROMA_PRED_MODE[0][0],
   &INIT_INTER_DIR[0][0],
   &INIT_MVD[0][0],
   &INIT_REF_PIC[0][0],
   &INIT_QT_CBF[0][0],
   &INIT_QT_ROOT_CBF[0][0],
   &INIT_LAST[0][0],
   &INIT_SIG_CG_FLAG[0][0],
   &INIT_SIG_FLAG[0][0],
   &INIT_ONE_FLAG[0][0],
   &INIT_ABS_FLAG[0][0],
   &INIT_MVP_IDX[0][0],
   &INIT_SAO_MERGE_FLAG[0][0],
   &INIT_SAO_TYPE_IDX[0][0],
   &INIT_TRANS_SUBDIV_FLAG[0][0],
   &INIT_TRANSFORMSKIP_FLAG[0][0],
   NULL,
   NULL,
};

/* 每个来源一项有几个上下文（一行有几列）。 */
static const uint8_t CabacInitLength[CABAC_SRC_COUNT] = {
   1, 3, 3, 1, 1, 4, 1, 1, 2, 5, 2, 2, 10, 1, 30, 4, 44, 24, 6, 1, 1, 1, 3, 2,
   0, 0,
};

/* 硬件表一行的一个位置：Source 是 initValue 的来源，Index 是它在来源里的
 * 列号。CNU 与 ZERO 不看 Index。位置按 MPP 的成品表反推，分段见
 * rk3588gpu-win/docs/video/decode-regs/hevc/reference.md。 */
struct cabac_slot {
   uint8_t Source;
   uint8_t Index;
};

static const struct cabac_slot CabacSlots[CABAC_SLOTS] = {
   [  0] = { CABAC_SRC_SAO_MERGE_FLAG          ,  0 },
   [  1] = { CABAC_SRC_SAO_TYPE_IDX            ,  0 },
   [  2] = { CABAC_SRC_SPLIT_FLAG              ,  0 },
   [  3] = { CABAC_SRC_SPLIT_FLAG              ,  1 },
   [  4] = { CABAC_SRC_SPLIT_FLAG              ,  2 },
   [  5] = { CABAC_SRC_CU_TRANSQUANT_BYPASS_FLAG,  0 },
   [  6] = { CABAC_SRC_SKIP_FLAG               ,  0 },
   [  7] = { CABAC_SRC_SKIP_FLAG               ,  1 },
   [  8] = { CABAC_SRC_SKIP_FLAG               ,  2 },
   [  9] = { CABAC_SRC_PRED_MODE               ,  0 },
   [ 10] = { CABAC_SRC_PART_SIZE               ,  0 },
   [ 11] = { CABAC_SRC_PART_SIZE               ,  1 },
   [ 12] = { CABAC_SRC_PART_SIZE               ,  2 },
   [ 13] = { CABAC_SRC_PART_SIZE               ,  3 },
   [ 14] = { CABAC_SRC_INTRA_PRED_MODE         ,  0 },
   [ 15] = { CABAC_SRC_CHROMA_PRED_MODE        ,  0 },
   [ 16] = { CABAC_SRC_CHROMA_PRED_MODE        ,  1 },
   [ 17] = { CABAC_SRC_QT_ROOT_CBF             ,  0 },
   [ 18] = { CABAC_SRC_MERGE_FLAG_EXT          ,  0 },
   [ 19] = { CABAC_SRC_MERGE_IDX_EXT           ,  0 },
   [ 20] = { CABAC_SRC_INTER_DIR               ,  0 },
   [ 21] = { CABAC_SRC_INTER_DIR               ,  1 },
   [ 22] = { CABAC_SRC_INTER_DIR               ,  2 },
   [ 23] = { CABAC_SRC_INTER_DIR               ,  3 },
   [ 24] = { CABAC_SRC_INTER_DIR               ,  4 },
   [ 25] = { CABAC_SRC_REF_PIC                 ,  0 },
   [ 26] = { CABAC_SRC_REF_PIC                 ,  1 },
   [ 27] = { CABAC_SRC_MVP_IDX                 ,  0 },
   [ 28] = { CABAC_SRC_TRANS_SUBDIV_FLAG       ,  0 },
   [ 29] = { CABAC_SRC_TRANS_SUBDIV_FLAG       ,  1 },
   [ 30] = { CABAC_SRC_TRANS_SUBDIV_FLAG       ,  2 },
   [ 31] = { CABAC_SRC_QT_CBF                  ,  0 },
   [ 32] = { CABAC_SRC_QT_CBF                  ,  1 },
   [ 33] = { CABAC_SRC_QT_CBF                  ,  5 },
   [ 34] = { CABAC_SRC_QT_CBF                  ,  6 },
   [ 35] = { CABAC_SRC_QT_CBF                  ,  7 },
   [ 36] = { CABAC_SRC_QT_CBF                  ,  8 },
   [ 37] = { CABAC_SRC_MVD                     ,  0 },
   [ 38] = { CABAC_SRC_MVD                     ,  1 },
   [ 39] = { CABAC_SRC_CNU                     ,  0 },
   [ 40] = { CABAC_SRC_CNU                     ,  1 },
   [ 41] = { CABAC_SRC_CNU                     ,  2 },
   [ 42] = { CABAC_SRC_TRANSFORMSKIP_FLAG      ,  0 },
   [ 43] = { CABAC_SRC_TRANSFORMSKIP_FLAG      ,  1 },
   [ 44] = { CABAC_SRC_LAST                    ,  0 },
   [ 45] = { CABAC_SRC_LAST                    ,  1 },
   [ 46] = { CABAC_SRC_LAST                    ,  2 },
   [ 47] = { CABAC_SRC_LAST                    ,  3 },
   [ 48] = { CABAC_SRC_LAST                    ,  4 },
   [ 49] = { CABAC_SRC_LAST                    ,  5 },
   [ 50] = { CABAC_SRC_LAST                    ,  6 },
   [ 51] = { CABAC_SRC_LAST                    ,  7 },
   [ 52] = { CABAC_SRC_LAST                    ,  8 },
   [ 53] = { CABAC_SRC_LAST                    ,  9 },
   [ 54] = { CABAC_SRC_LAST                    , 10 },
   [ 55] = { CABAC_SRC_LAST                    , 11 },
   [ 56] = { CABAC_SRC_LAST                    , 12 },
   [ 57] = { CABAC_SRC_LAST                    , 13 },
   [ 58] = { CABAC_SRC_LAST                    , 14 },
   [ 59] = { CABAC_SRC_LAST                    , 15 },
   [ 60] = { CABAC_SRC_LAST                    , 16 },
   [ 61] = { CABAC_SRC_LAST                    , 17 },
   [ 62] = { CABAC_SRC_LAST                    ,  0 },
   [ 63] = { CABAC_SRC_LAST                    ,  1 },
   [ 64] = { CABAC_SRC_LAST                    ,  2 },
   [ 65] = { CABAC_SRC_LAST                    ,  3 },
   [ 66] = { CABAC_SRC_LAST                    ,  4 },
   [ 67] = { CABAC_SRC_LAST                    ,  5 },
   [ 68] = { CABAC_SRC_LAST                    ,  6 },
   [ 69] = { CABAC_SRC_LAST                    ,  7 },
   [ 70] = { CABAC_SRC_LAST                    ,  8 },
   [ 71] = { CABAC_SRC_LAST                    ,  9 },
   [ 72] = { CABAC_SRC_LAST                    , 10 },
   [ 73] = { CABAC_SRC_LAST                    , 11 },
   [ 74] = { CABAC_SRC_LAST                    , 12 },
   [ 75] = { CABAC_SRC_LAST                    , 13 },
   [ 76] = { CABAC_SRC_LAST                    , 14 },
   [ 77] = { CABAC_SRC_LAST                    , 15 },
   [ 78] = { CABAC_SRC_LAST                    , 16 },
   [ 79] = { CABAC_SRC_LAST                    , 17 },
   [ 80] = { CABAC_SRC_SIG_CG_FLAG             ,  0 },
   [ 81] = { CABAC_SRC_SIG_CG_FLAG             ,  1 },
   [ 82] = { CABAC_SRC_SIG_CG_FLAG             ,  2 },
   [ 83] = { CABAC_SRC_SIG_CG_FLAG             ,  3 },
   [ 84] = { CABAC_SRC_SIG_FLAG                ,  0 },
   [ 85] = { CABAC_SRC_SIG_FLAG                ,  1 },
   [ 86] = { CABAC_SRC_SIG_FLAG                ,  2 },
   [ 87] = { CABAC_SRC_SIG_FLAG                ,  3 },
   [ 88] = { CABAC_SRC_SIG_FLAG                ,  4 },
   [ 89] = { CABAC_SRC_SIG_FLAG                ,  5 },
   [ 90] = { CABAC_SRC_SIG_FLAG                ,  6 },
   [ 91] = { CABAC_SRC_SIG_FLAG                ,  7 },
   [ 92] = { CABAC_SRC_SIG_FLAG                ,  8 },
   [ 93] = { CABAC_SRC_SIG_FLAG                ,  9 },
   [ 94] = { CABAC_SRC_SIG_FLAG                , 10 },
   [ 95] = { CABAC_SRC_SIG_FLAG                , 11 },
   [ 96] = { CABAC_SRC_SIG_FLAG                , 12 },
   [ 97] = { CABAC_SRC_SIG_FLAG                , 13 },
   [ 98] = { CABAC_SRC_SIG_FLAG                , 14 },
   [ 99] = { CABAC_SRC_SIG_FLAG                , 15 },
   [100] = { CABAC_SRC_SIG_FLAG                , 16 },
   [101] = { CABAC_SRC_SIG_FLAG                , 17 },
   [102] = { CABAC_SRC_SIG_FLAG                , 18 },
   [103] = { CABAC_SRC_SIG_FLAG                , 19 },
   [104] = { CABAC_SRC_SIG_FLAG                , 20 },
   [105] = { CABAC_SRC_SIG_FLAG                , 21 },
   [106] = { CABAC_SRC_SIG_FLAG                , 22 },
   [107] = { CABAC_SRC_SIG_FLAG                , 23 },
   [108] = { CABAC_SRC_SIG_FLAG                , 24 },
   [109] = { CABAC_SRC_SIG_FLAG                , 25 },
   [110] = { CABAC_SRC_SIG_FLAG                , 26 },
   [111] = { CABAC_SRC_SIG_FLAG                , 28 },
   [112] = { CABAC_SRC_SIG_FLAG                , 29 },
   [113] = { CABAC_SRC_SIG_FLAG                , 30 },
   [114] = { CABAC_SRC_SIG_FLAG                , 31 },
   [115] = { CABAC_SRC_SIG_FLAG                , 32 },
   [116] = { CABAC_SRC_SIG_FLAG                , 33 },
   [117] = { CABAC_SRC_SIG_FLAG                , 34 },
   [118] = { CABAC_SRC_SIG_FLAG                , 35 },
   [119] = { CABAC_SRC_SIG_FLAG                , 36 },
   [120] = { CABAC_SRC_SIG_FLAG                , 37 },
   [121] = { CABAC_SRC_SIG_FLAG                , 38 },
   [122] = { CABAC_SRC_SIG_FLAG                , 39 },
   [123] = { CABAC_SRC_SIG_FLAG                , 40 },
   [124] = { CABAC_SRC_SIG_FLAG                , 41 },
   [125] = { CABAC_SRC_SIG_FLAG                , 42 },
   [126] = { CABAC_SRC_CNU                     ,  0 },
   [127] = { CABAC_SRC_CNU                     ,  1 },
   [128] = { CABAC_SRC_ONE_FLAG                ,  0 },
   [129] = { CABAC_SRC_ONE_FLAG                ,  1 },
   [130] = { CABAC_SRC_ONE_FLAG                ,  2 },
   [131] = { CABAC_SRC_ONE_FLAG                ,  3 },
   [132] = { CABAC_SRC_ONE_FLAG                ,  4 },
   [133] = { CABAC_SRC_ONE_FLAG                ,  5 },
   [134] = { CABAC_SRC_ONE_FLAG                ,  6 },
   [135] = { CABAC_SRC_ONE_FLAG                ,  7 },
   [136] = { CABAC_SRC_ONE_FLAG                ,  8 },
   [137] = { CABAC_SRC_ONE_FLAG                ,  9 },
   [138] = { CABAC_SRC_ONE_FLAG                , 10 },
   [139] = { CABAC_SRC_ONE_FLAG                , 11 },
   [140] = { CABAC_SRC_ONE_FLAG                , 12 },
   [141] = { CABAC_SRC_ONE_FLAG                , 13 },
   [142] = { CABAC_SRC_ONE_FLAG                , 14 },
   [143] = { CABAC_SRC_ONE_FLAG                , 15 },
   [144] = { CABAC_SRC_ONE_FLAG                , 16 },
   [145] = { CABAC_SRC_ONE_FLAG                , 17 },
   [146] = { CABAC_SRC_ONE_FLAG                , 18 },
   [147] = { CABAC_SRC_ONE_FLAG                , 19 },
   [148] = { CABAC_SRC_ONE_FLAG                , 20 },
   [149] = { CABAC_SRC_ONE_FLAG                , 21 },
   [150] = { CABAC_SRC_ONE_FLAG                , 22 },
   [151] = { CABAC_SRC_ONE_FLAG                , 23 },
   [152] = { CABAC_SRC_ABS_FLAG                ,  0 },
   [153] = { CABAC_SRC_ABS_FLAG                ,  1 },
   [154] = { CABAC_SRC_ABS_FLAG                ,  2 },
   [155] = { CABAC_SRC_ABS_FLAG                ,  3 },
   [156] = { CABAC_SRC_ABS_FLAG                ,  4 },
   [157] = { CABAC_SRC_ABS_FLAG                ,  5 },
   [158] = { CABAC_SRC_CNU                     ,  0 },
   [159] = { CABAC_SRC_CNU                     ,  1 },
   [160] = { CABAC_SRC_CNU                     ,  2 },
   [161] = { CABAC_SRC_CNU                     ,  3 },
   [162] = { CABAC_SRC_CNU                     ,  4 },
   [163] = { CABAC_SRC_CNU                     ,  5 },
   [164] = { CABAC_SRC_CNU                     ,  6 },
   [165] = { CABAC_SRC_ZERO                    ,  0 },
   [166] = { CABAC_SRC_ZERO                    ,  1 },
   [167] = { CABAC_SRC_ZERO                    ,  2 },
   [168] = { CABAC_SRC_ZERO                    ,  3 },
   [169] = { CABAC_SRC_ZERO                    ,  4 },
   [170] = { CABAC_SRC_ZERO                    ,  5 },
   [171] = { CABAC_SRC_ZERO                    ,  6 },
   [172] = { CABAC_SRC_ZERO                    ,  7 },
   [173] = { CABAC_SRC_ZERO                    ,  8 },
   [174] = { CABAC_SRC_ZERO                    ,  9 },
   [175] = { CABAC_SRC_ZERO                    , 10 },
};

/* 取一个槽位在 initType Type（0 为 I、1 为 P、2 为 B）下的 initValue。 */
static uint8_t
cabac_init_value (const struct cabac_slot *Slot, uint32_t Type)
{
   if (Slot->Source == CABAC_SRC_CNU)
      return CABAC_CNU;

   return CabacInitSource[Slot->Source][(2u - Type) * CabacInitLength[Slot->Source] +
                                       Slot->Index];
}

/*
 * 规范 9.3.2.2 的式 (9-4)、(9-5) 与 (9-6)：由 initValue 与 QP 得到
 * (valMps << 6) | pStateIdx。QP 已限在 0～51。m × QP 为负时按算术右移
 * （向下取整）计算；这里用等价的除法写出，不依赖编译器的移位实现。
 */
static uint8_t
cabac_state (uint8_t InitValue, uint32_t Qp)
{
   int32_t  Slope  = ((int32_t)InitValue >> 4) * 5 - 45;
   int32_t  Offset = ((int32_t)(InitValue & 15u) << 3) - 16;
   int32_t  Product = Slope * (int32_t)Qp;
   int32_t  Shift;
   int32_t  PreCtxState;
   uint32_t ValMps;
   uint32_t PStateIdx;

   if (Product >= 0)
      Shift = Product >> 4;
   else
      Shift = -((-Product + 15) >> 4);

   PreCtxState = Shift + Offset;
   if (PreCtxState < 1)
      PreCtxState = 1;
   if (PreCtxState > 126)
      PreCtxState = 126;

   ValMps    = PreCtxState > 63 ? 1u : 0u;
   PStateIdx = ValMps ? (uint32_t)(PreCtxState - 64)
                      : (uint32_t)(63 - PreCtxState);
   return (uint8_t)((ValMps << 6) | PStateIdx);
}

uint32_t
vcodec_hevc_priv_init (void *Cpu, uint32_t Size, VCODEC_HEVC_ERROR *Err)
{
   uint8_t *Cabac;
   uint32_t Type;
   uint32_t Qp;
   uint32_t Pos;

   if (Cpu == NULL) {
      if (Err != NULL) {
         Err->Code  = VCODEC_HEVC_REJ_PRIV_NULL;
         Err->Field = "priv.cpu";
         Err->Value = 0;
      }
      return VCODEC_HEVC_REJ_PRIV_NULL;
   }

   if (Size < VCODEC_HEVC_PRIV_SIZE) {
      if (Err != NULL) {
         Err->Code  = VCODEC_HEVC_REJ_PRIV_SIZE;
         Err->Field = "priv.size";
         Err->Value = Size;
      }
      return VCODEC_HEVC_REJ_PRIV_SIZE;
   }

   memset(Cpu, 0, Size);

   Cabac = (uint8_t *)Cpu + VCODEC_HEVC_PRIV_CABAC_OFFSET;
   for (Type = 0u; Type < CABAC_INIT_TYPES; Type++) {
      for (Qp = 0u; Qp < CABAC_INIT_QPS; Qp++) {
         for (Pos = 0u; Pos < CABAC_SLOTS; Pos++) {
            const struct cabac_slot *Slot = &CabacSlots[Pos];
            uint8_t *Byte = &Cabac[(Type * CABAC_INIT_QPS + Qp) *
                                   CABAC_SLOTS + Pos];

            if (Slot->Source == CABAC_SRC_ZERO)
               *Byte = 0u;
            else
               *Byte = cabac_state(cabac_init_value(Slot, Type), Qp);
         }
      }
   }

   if (Err != NULL) {
      Err->Code  = VCODEC_HEVC_OK;
      Err->Field = NULL;
      Err->Value = 0;
   }
   return VCODEC_HEVC_OK;
}
