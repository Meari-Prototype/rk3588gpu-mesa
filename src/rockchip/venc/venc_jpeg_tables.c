/*
 * Copyright 2015 Rockchip Electronics Co. LTD
 * Copyright 2020 Rockchip Electronics Co. LTD
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * 本文件经本项目修改：由 venc_jpeg_tables_import.py 从 MPP 源码抽取数值表
 * 生成，数值照原样，排列、命名与注释由本项目改写。
 */

/*
 * JPEG 编码的数值表：由同目录的 venc_jpeg_tables_import.py 从 MPP 生成，
 * 不要手改。数据是 T.81 附录 K 的标准表与图 A.6 的 Z 字形次序，来源是
 * mpp/hal/common/jpeg/hal_jpege_hdr.c（量化表、Z 字形、霍夫曼表）与
 * mpp/hal/vpu/jpege/hal_jpege_base.c（qp_reorder_table）；出处另见
 * rk3588gpu-win/docs/video/encode/jpeg/design.md 的标准表一节。两张量化表存光栅次序，
 * 写 DQT 时按 venc_jpeg_zigzag 换序，写量化表寄存器时按
 * venc_jpeg_hw_reorder 换序。
 */

#include <stdint.h>

/* K.1：亮度基准量化表，64 项，光栅次序（hal_jpege_hdr.c 的
 * jpege_luma_quantizer）。质量换算的基数：实际表 = 截断到 1～255 的
 * (K.1 × 系数 + 50) / 100，见 venc_jpeg_qtable。 */
const uint8_t venc_jpeg_k1[64] = {
    16, 11, 10, 16, 24, 40, 51, 61,
    12, 12, 14, 19, 26, 58, 60, 55,
    14, 13, 16, 24, 40, 57, 69, 56,
    14, 17, 22, 29, 51, 87, 80, 62,
    18, 22, 37, 56, 68, 109, 103, 77,
    24, 35, 55, 64, 81, 104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103, 99,
};

/* K.2：色度基准量化表，64 项，光栅次序（hal_jpege_hdr.c 的
 * jpege_chroma_quantizer）。 */
const uint8_t venc_jpeg_k2[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
};

/* Z 字形序号到光栅序号：第 i 项是 Z 字形第 i 个系数在 8×8 块里的光栅
 * 序号（T.81 图 A.6；hal_jpege_hdr.c 的 zigzag）。写 DQT 段的 64 项时
 * 按它从光栅次序的表取数。 */
const uint8_t venc_jpeg_zigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10,
    17, 24, 32, 25, 18, 11, 4, 5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

/* 硬件重排表：光栅序号到量化表寄存器 4 项装填序号的映射
 * （hal_jpege_base.c 的 qp_reorder_table）。寄存器字
 * R[i] = q[本表[4i]] << 24 | q[本表[4i+1]] << 16 | q[本表[4i+2]] << 8
 * | q[本表[4i+3]]，亮度写 0x000 起、色度写 0x040 起，各 16 个字。 */
const uint8_t venc_jpeg_hw_reorder[64] = {
    0, 8, 16, 24, 1, 9, 17, 25,
    32, 40, 48, 56, 33, 41, 49, 57,
    2, 10, 18, 26, 3, 11, 19, 27,
    34, 42, 50, 58, 35, 43, 51, 59,
    4, 12, 20, 28, 5, 13, 21, 29,
    36, 44, 52, 60, 37, 45, 53, 61,
    6, 14, 22, 30, 7, 15, 23, 31,
    38, 46, 54, 62, 39, 47, 55, 63,
};

/* 亮度 DC 的 BITS：16 个长度各 1～16 位的前缀码个数（T.81 表 K.3；
 * hal_jpege_hdr.c 的 dc_li 的 val_c 列）。和为 12，等于对应的
 * HUFFVAL 项数。 */
const uint8_t venc_jpeg_dc_l_bits[16] = {
    0, 1, 5, 1, 1, 1, 1, 1,
    1, 0, 0, 0, 0, 0, 0, 0,
};

/* 亮度 DC 的 HUFFVAL：12 个前缀码对应的值（T.81 表 K.3；
 * hal_jpege_hdr.c 的 dc_vij 的 val_c 列）。 */
const uint8_t venc_jpeg_dc_l_vals[12] = {
    0, 1, 2, 3, 4, 5, 6, 7,
    8, 9, 10, 11,
};

/* 亮度 AC 的 BITS：16 个长度各 1～16 位的前缀码个数（T.81 表 K.5；
 * hal_jpege_hdr.c 的 ac_li 的 val_c 列）。和为 162，等于对应的
 * HUFFVAL 项数。 */
const uint8_t venc_jpeg_ac_l_bits[16] = {
    0, 2, 1, 3, 3, 2, 4, 3,
    5, 5, 4, 4, 0, 0, 1, 125,
};

/* 亮度 AC 的 HUFFVAL：162 个前缀码对应的值（T.81 表 K.5；
 * hal_jpege_hdr.c 的 ac_vij 的 val_c 列）。 */
const uint8_t venc_jpeg_ac_l_vals[162] = {
    1, 2, 3, 0, 4, 17, 5, 18,
    33, 49, 65, 6, 19, 81, 97, 7,
    34, 113, 20, 50, 129, 145, 161, 8,
    35, 66, 177, 193, 21, 82, 209, 240,
    36, 51, 98, 114, 130, 9, 10, 22,
    23, 24, 25, 26, 37, 38, 39, 40,
    41, 42, 52, 53, 54, 55, 56, 57,
    58, 67, 68, 69, 70, 71, 72, 73,
    74, 83, 84, 85, 86, 87, 88, 89,
    90, 99, 100, 101, 102, 103, 104, 105,
    106, 115, 116, 117, 118, 119, 120, 121,
    122, 131, 132, 133, 134, 135, 136, 137,
    138, 146, 147, 148, 149, 150, 151, 152,
    153, 154, 162, 163, 164, 165, 166, 167,
    168, 169, 170, 178, 179, 180, 181, 182,
    183, 184, 185, 186, 194, 195, 196, 197,
    198, 199, 200, 201, 202, 210, 211, 212,
    213, 214, 215, 216, 217, 218, 225, 226,
    227, 228, 229, 230, 231, 232, 233, 234,
    241, 242, 243, 244, 245, 246, 247, 248,
    249, 250,
};

/* 色度 DC 的 BITS：16 个长度各 1～16 位的前缀码个数（T.81 表 K.4；
 * hal_jpege_hdr.c 的 dc_li 的 val_c 列）。和为 12，等于对应的
 * HUFFVAL 项数。 */
const uint8_t venc_jpeg_dc_c_bits[16] = {
    0, 3, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 0, 0, 0, 0, 0,
};

/* 色度 DC 的 HUFFVAL：12 个前缀码对应的值（T.81 表 K.4；
 * hal_jpege_hdr.c 的 dc_vij 的 val_c 列）。 */
const uint8_t venc_jpeg_dc_c_vals[12] = {
    0, 1, 2, 3, 4, 5, 6, 7,
    8, 9, 10, 11,
};

/* 色度 AC 的 BITS：16 个长度各 1～16 位的前缀码个数（T.81 表 K.6；
 * hal_jpege_hdr.c 的 ac_li 的 val_c 列）。和为 162，等于对应的
 * HUFFVAL 项数。 */
const uint8_t venc_jpeg_ac_c_bits[16] = {
    0, 2, 1, 2, 4, 4, 3, 4,
    7, 5, 4, 4, 0, 1, 2, 119,
};

/* 色度 AC 的 HUFFVAL：162 个前缀码对应的值（T.81 表 K.6；
 * hal_jpege_hdr.c 的 ac_vij 的 val_c 列）。 */
const uint8_t venc_jpeg_ac_c_vals[162] = {
    0, 1, 2, 3, 17, 4, 5, 33,
    49, 6, 18, 65, 81, 7, 97, 113,
    19, 34, 50, 129, 8, 20, 66, 145,
    161, 177, 193, 9, 35, 51, 82, 240,
    21, 98, 114, 209, 10, 22, 36, 52,
    225, 37, 241, 23, 24, 25, 26, 38,
    39, 40, 41, 42, 53, 54, 55, 56,
    57, 58, 67, 68, 69, 70, 71, 72,
    73, 74, 83, 84, 85, 86, 87, 88,
    89, 90, 99, 100, 101, 102, 103, 104,
    105, 106, 115, 116, 117, 118, 119, 120,
    121, 122, 130, 131, 132, 133, 134, 135,
    136, 137, 138, 146, 147, 148, 149, 150,
    151, 152, 153, 154, 162, 163, 164, 165,
    166, 167, 168, 169, 170, 178, 179, 180,
    181, 182, 183, 184, 185, 186, 194, 195,
    196, 197, 198, 199, 200, 201, 202, 210,
    211, 212, 213, 214, 215, 216, 217, 218,
    226, 227, 228, 229, 230, 231, 232, 233,
    234, 242, 243, 244, 245, 246, 247, 248,
    249, 250,
};
