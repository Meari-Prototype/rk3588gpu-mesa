# Copyright (c) 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-ENC-H264、VID-ENC-HEVC、VID-ENC-JPEG
"""从 MPP 生成 venc_tables_data.c 与只放声明的 venc_tables_data.h。

导入的表：

H.264：

- `vepu580_540_h264_flat_scl_tab`（`hal/rkenc/common/vepu5xx_common.c`，576 个 32 位
  字）：编码器侧的缩放与量化表。前六组每组 64 个 16 位项对应 QP%6 = 0～5，首项依次
  13107、11916、10082、9362、8192、7282；前六组是 8×8 变换的正向量化系数，与由规范
  8-317、8-318 的 normAdjust8x8 和 8×8 反变换的基向量平方和推出的值逐项相同
  （`venc_test.c` 的 `test_flat_scl_spec`）。其后十二组是前六组按字节拆开的低 8 位与
  高 8 位（两组另置 bit 8，含义无资料），推不出来，所以整张原样导入。
- `vepu5xx_h264e_lambda_default_58`（同文件，58 项）：λ 表，第 QP + 6 项是 QP 的 λ。
- `h264_aq_tthd_default`、`h264_P_aq_step_default`、`h264_I_aq_step_default`、
  `h264e_klut_weight`（`hal/rkenc/h264e/hal_h264e_vepu580.c`，前三张各 16 项，后者
  30 个 32 位字）：AQ 的阈值与步长，以及色度 KLUT 的权重。模式偏置 `h264_mode_bias`
  不导入：厂商按它写的帧内权重随后被调优补丁整组覆盖，写表用不到它。
  KLUT 的权重表已按硬件的 18 位字段打包，`setup_vepu580_rdo_pred` 从第 0 项（I 片）
  或第 4 项（P 片）起取 24 个字整段拷进寄存器，所以整表原样导入。

HEVC（`hal/rkenc/h265e/hal_h265e_vepu580.c` 与 `hal/rkenc/common/vepu5xx_common.c`）：

- `vepu580_h265_scl_tab`（678 个 32 位字）：HEVC 的缩放表，写 RDO 段的
  0x2200～0x2C94。头 192 个字是六张 64 项的 16 位列表（帧内 Y、Cb、Cr 与帧间 Y、
  Cb、Cr），每项是正向量化里缩放值的定点倒数 round_half_up(2^16/m)，m 取规范的
  缺省缩放列表（Table 7-6 经 6.5.3 的 scan 与式 7-45 映射到栅格），与规范缺省列表
  逐值一致（384 项无一差异），整表照 MPP 原样导入。其后的字是 16×16 与 32×32 的
  正反量化数据，16 位项与字节混排，打包次序推不出来（同 H.264 一侧的字节段），
  整段原样导入。
- `klut_weight`（`vepu5xx_common.c`，24 个 32 位字）：色度 KLUT 的权重，已按硬件的
  18 位字段打包，`hal_h265e_v580_gen_regs` 从第 0 项起整段拷进 0x1084～0x10E0，
  I 片与 P 片同取这一段，整表原样导入。
- `lamd_satd_qp`、`lamd_moda_qp`、`lamd_modb_qp`（`vepu5xx_common.c`，各 52 个
  32 位字）：HEVC 的 λ 表。第一个写参数段的 0x1800（帧内预测的逐 QP 权重），与
  片类型无关；后两个写 0x1900（RDO 的逐 QP 权重），I 片取 moda、P 片取 modb
  （`vepu580_h265_global_cfg_set`）。
- `aq_thd_default`、`aq_qp_dealt_default`（`hal_h265e_vepu580.c`，各 16 项）：AQ
  的阈值与步长。厂商按片类型选 `hw->aq_thrd_i/_p` 与 `hw->aq_step_i/_p`，init
  缺省把两张表都填成这两张，写表时 I 片与 P 片同值；AQ 的步长写寄存器时按六位
  截断（负值按六位补码）。
  `h265e_mode_bias` 不导入：厂商按它写的 RDO 权重随后被调优补丁整组覆盖。

这些文件的许可是 Apache-2.0，生成的 `.c` 保留 MPP 的版权行与许可声明；本脚本、
标识符与注释按本库自写。同名的 `.h` 只有 13 张表的类型、名字与长度常量（不含 MPP
的数值），按本库 MIT 署名；`.c` 与使用方 `venc_tables.c` 都包含它，名字、类型或
长度不一致时编译报错。脚本对已知的落点做核对（H.264 的 QP%6 首项、第一组的六
个位类、KLUT 权重表的首末字与两段的起点；HEVC 的缩放表长度、帧内 (x=3,y=4) 与
(x=0,y=7) 两处的表项与帧间首末项、KLUT 首末字、三张 λ 表的首末项、AQ 两张表的
首末项），来源改了就报错而不是悄悄生成别的表。

用法：

  python venc_tables_import.py [-m MPP根] [-o 输出] [--check]

`-o` 给 `.c` 的路径，`.h` 写在它旁边、同名。`--check` 只比较生成的 `.c`、`.h` 与
现有文件，两个都相同返回 0，有不同返回 1 并报出是哪一个。
"""

import argparse
import os
import re
import sys

# MPP 的三份来源文件；相对 MPP 根。
COMMON_C = os.path.join('mpp', 'hal', 'rkenc', 'common', 'vepu5xx_common.c')
H264E_580_C = os.path.join('mpp', 'hal', 'rkenc', 'h264e', 'hal_h264e_vepu580.c')
H265E_580_C = os.path.join('mpp', 'hal', 'rkenc', 'h265e', 'hal_h265e_vepu580.c')

# 生成的声明头：数据 .c 与使用方 venc_tables.c 都包含它。
HEADER_NAME = 'venc_tables_data.h'
HEADER_GUARD = 'VENC_TABLES_DATA_H'

# 生成的 .c 里每张表的定义行：const <类型> <名字>[<长度常量>] = {
DECL_RE = re.compile(r'^const (u?int32_t) (\w+)\[(\w+)\] = \{$', re.M)

SCL_WORDS = 576
LAMBDA_COUNT = 58
AQ_COUNT = 16
KLUT_TABLE_WORDS = 30
KLUT_WORDS = 24

# 核对用的落点：QP%6 = 0～5 的首项，与第一组（QP%6 = 0）的六个位类。
QP_FIRST = (13107, 11916, 10082, 9362, 8192, 7282)
WEIGHT_CLASSES = (13107, 12222, 16777, 11428, 15481, 20972)
GROUP = 64

# KLUT 权重表的落点：首字、I 片一段（第 0～23 项）的末字、P 片一段（第 4～27 项）
# 的首字与末字。解出来的前三个权重是 16、20、25（I 片）与 64、80、101（P 片）。
KLUT_FIRST = 0x0A000010
KLUT_I_LAST = 0x32CBC050
KLUT_P_FIRST = 0x28000040
KLUT_P_LAST = 0xCC000142
KLUT_I_START = 0
KLUT_P_START = 4

# HEVC 的缩放表：678 个 32 位字；帧内栅格 (x=3,y=4) 与 (x=0,y=7) 的表项都是
# 2731（= 2^16/24）；帧内第一张的末项 570、帧间第一张的首末项 4096 与 720；末字
# 按半字拆开是两个 4112。
H265_SCL_WORDS = 678
H265_SCL_LANDMARK_CELLS = {35: 2731, 56: 2731}
H265_SCL_INTRA_LAST_CELL = 570
H265_SCL_INTER_FIRST_CELL = 4096
H265_SCL_INTER_LAST_CELL = 720
H265_SCL_LAST_WORD = 0x10101010

# HEVC 的 KLUT 与三张 λ 表、AQ 两张表的首末项。
H265_KLUT_WORDS = 24
H265_KLUT_FIRST = 0x50800080
H265_KLUT_LAST = 0x000001FF
H265_LAMBDA_COUNT = 52
H265_LAMBDA_SATD = (0x00000183, 0x000222AB)
H265_LAMBDA_MODA = (0x00000049, 0x0091EB85)
H265_LAMBDA_MODB = (0x00000070, 0x00E00000)
H265_AQ_THD = (0, 35)
H265_AQ_STEP = (-8, 9)


def fail(message):
    sys.stderr.write('venc_tables_import: %s\n' % message)
    raise SystemExit(1)


def read_source(path):
    try:
        with open(path, 'r', encoding='utf-8') as src:
            return src.read()
    except OSError as exc:
        fail('cannot read %s: %s' % (path, exc))


def declaration_body(text, name):
    """取出 `name[...] = { ... };` 的花括号之间的内容，去注释。只处理一层花括号。"""
    pattern = r'\b' + re.escape(name) + r'\s*\[[^\]]*\]\s*=\s*\{(.*?)\n\s*\};'
    match = re.search(pattern, text, re.S)
    if match is None:
        fail('array %s not found' % name)
    body = re.sub(r'/\*.*?\*/', '', match.group(1), flags=re.S)
    body = re.sub(r'//[^\n]*', '', body)
    return body


def parse_hex_words(text, name):
    return [int(tok, 16)
            for tok in re.findall(r'0x[0-9a-fA-F]+', declaration_body(text, name))]


def parse_int_values(text, name):
    body = declaration_body(text, name)
    # 只接受十进制整数；十六进制要是有就说明来源改了写法，报错。
    if re.search(r'0[xX]', body):
        fail('%s has non-decimal values; update this script for the new form'
             % name)
    return [int(tok) for tok in re.findall(r'-?\d+', body)]


def format_words(name, values, comment, dim):
    rows = []
    for i in range(0, len(values), 8):
        chunk = values[i:i + 8]
        rows.append('    ' + ', '.join('0x%08xu' % v for v in chunk) + ',')
    return ('%s\nconst uint32_t %s[%s] = {\n%s\n};'
            % (comment, name, dim, '\n'.join(rows)))


def format_hex_signed(name, values, comment, dim):
    rows = []
    for i in range(0, len(values), 8):
        chunk = values[i:i + 8]
        rows.append('    ' + ', '.join('%d' % v for v in chunk) + ',')
    return ('%s\nconst int32_t %s[%s] = {\n%s\n};'
            % (comment, name, dim, '\n'.join(rows)))


def format_hex_unsigned(name, values, comment, dim):
    rows = []
    for i in range(0, len(values), 8):
        chunk = values[i:i + 8]
        rows.append('    ' + ', '.join('%d' % v for v in chunk) + ',')
    return ('%s\nconst uint32_t %s[%s] = {\n%s\n};'
            % (comment, name, dim, '\n'.join(rows)))


def check_landmarks(words):
    """按核定的事实核对落点：QP%6 首项与第一组的六个位类。"""
    if len(words) != SCL_WORDS:
        fail('scaling table has %d 32-bit words, expected %d'
             % (len(words), SCL_WORDS))

    def cell(index):
        word = words[index // 2]
        return (word >> 16) if index % 2 else (word & 0xFFFF)

    for qp in range(6):
        got = cell(qp * GROUP)
        if got != QP_FIRST[qp]:
            fail('first entry of QP%%6=%d is %d, expected %d'
                 % (qp, got, QP_FIRST[qp]))
    group0 = sorted(set(cell(i) for i in range(GROUP)))
    if tuple(group0) != tuple(sorted(WEIGHT_CLASSES)):
        fail('weight classes of group 0 are %s, expected %s'
             % (group0, sorted(WEIGHT_CLASSES)))


def check_klut_landmarks(words):
    """KLUT 权重表：30 个字，两段的起点与末字与厂商的用法一致。"""
    if len(words) != KLUT_TABLE_WORDS:
        fail('klut weight table has %d words, expected %d'
             % (len(words), KLUT_TABLE_WORDS))
    for name, index, want in (('first', 0, KLUT_FIRST),
                              ('I window last', KLUT_I_START + KLUT_WORDS - 1,
                               KLUT_I_LAST),
                              ('P window first', KLUT_P_START, KLUT_P_FIRST),
                              ('P window last', KLUT_P_START + KLUT_WORDS - 1,
                               KLUT_P_LAST)):
        if words[index] != want:
            fail('klut %s word (index %d) is 0x%08X, expected 0x%08X'
                 % (name, index, words[index], want))


def check_h265_scl_landmarks(words):
    """HEVC 缩放表：长度、帧内两处的表项、帧内与帧间首末项、末字与厂商的表一致。"""
    if len(words) != H265_SCL_WORDS:
        fail('hevc scaling table has %d 32-bit words, expected %d'
             % (len(words), H265_SCL_WORDS))

    def cell(index):
        word = words[index // 2]
        return (word >> 16) if index % 2 else (word & 0xFFFF)

    for index, want in sorted(H265_SCL_LANDMARK_CELLS.items()):
        got = cell(index)
        if got != want:
            fail('hevc scaling landmark cell %d is %d, expected %d'
                 % (index, got, want))
    checks = (('intra last cell', 63, H265_SCL_INTRA_LAST_CELL),
              ('inter first cell', 192, H265_SCL_INTER_FIRST_CELL),
              ('inter last cell', 255, H265_SCL_INTER_LAST_CELL))
    for name, index, want in checks:
        got = cell(index)
        if got != want:
            fail('hevc scaling %s (cell %d) is %d, expected %d'
                 % (name, index, got, want))
    if words[-1] != H265_SCL_LAST_WORD:
        fail('hevc scaling last word is 0x%08X, expected 0x%08X'
             % (words[-1], H265_SCL_LAST_WORD))


def check_first_last(name, values, want_first, want_last):
    if not values:
        fail('%s is empty' % name)
    if values[0] != want_first or values[-1] != want_last:
        fail('%s first/last are %s/%s, expected %s/%s'
             % (name, values[0], values[-1], want_first, want_last))


def build(mpp_root):
    common = read_source(os.path.join(mpp_root, COMMON_C))
    h264e = read_source(os.path.join(mpp_root, H264E_580_C))
    h265e = read_source(os.path.join(mpp_root, H265E_580_C))

    scl = parse_hex_words(common, 'vepu580_540_h264_flat_scl_tab')
    check_landmarks(scl)

    lam = parse_hex_words(common, 'vepu5xx_h264e_lambda_default_58')
    if len(lam) != LAMBDA_COUNT:
        fail('lambda table has %d entries, expected %d'
             % (len(lam), LAMBDA_COUNT))

    tthd = parse_int_values(h264e, 'h264_aq_tthd_default')
    step_p = parse_int_values(h264e, 'h264_P_aq_step_default')
    step_i = parse_int_values(h264e, 'h264_I_aq_step_default')
    for name, table in (('h264_aq_tthd_default', tthd),
                        ('h264_P_aq_step_default', step_p),
                        ('h264_I_aq_step_default', step_i)):
        if len(table) != AQ_COUNT:
            fail('%s has %d entries, expected %d'
                 % (name, len(table), AQ_COUNT))

    klut = parse_hex_words(h264e, 'h264e_klut_weight')
    check_klut_landmarks(klut)

    h265_scl = parse_hex_words(h265e, 'vepu580_h265_scl_tab')
    check_h265_scl_landmarks(h265_scl)

    h265_klut = parse_hex_words(common, 'klut_weight')
    if len(h265_klut) != H265_KLUT_WORDS:
        fail('hevc klut table has %d words, expected %d'
             % (len(h265_klut), H265_KLUT_WORDS))
    check_first_last('hevc klut table', h265_klut,
                     H265_KLUT_FIRST, H265_KLUT_LAST)

    h265_satd = parse_hex_words(common, 'lamd_satd_qp')
    h265_moda = parse_hex_words(common, 'lamd_moda_qp')
    h265_modb = parse_hex_words(common, 'lamd_modb_qp')
    for name, table, first, last in (('lamd_satd_qp', h265_satd,
                                      H265_LAMBDA_SATD[0], H265_LAMBDA_SATD[1]),
                                     ('lamd_moda_qp', h265_moda,
                                      H265_LAMBDA_MODA[0], H265_LAMBDA_MODA[1]),
                                     ('lamd_modb_qp', h265_modb,
                                      H265_LAMBDA_MODB[0], H265_LAMBDA_MODB[1])):
        if len(table) != H265_LAMBDA_COUNT:
            fail('%s has %d entries, expected %d'
                 % (name, len(table), H265_LAMBDA_COUNT))
        check_first_last(name, table, first, last)

    h265_aq_thd = parse_int_values(h265e, 'aq_thd_default')
    h265_aq_step = parse_int_values(h265e, 'aq_qp_dealt_default')
    if len(h265_aq_thd) != AQ_COUNT or len(h265_aq_step) != AQ_COUNT:
        fail('hevc aq tables have %d/%d entries, expected %d'
             % (len(h265_aq_thd), len(h265_aq_step), AQ_COUNT))
    check_first_last('aq_thd_default', h265_aq_thd,
                     H265_AQ_THD[0], H265_AQ_THD[1])
    check_first_last('aq_qp_dealt_default', h265_aq_step,
                     H265_AQ_STEP[0], H265_AQ_STEP[1])

    parts = []
    parts.append(
        '/*\n'
        ' * Copyright 2022 Rockchip Electronics Co. LTD\n'
        ' * Copyright 2021 Rockchip Electronics Co. LTD\n'
        ' *\n'
        ' * Licensed under the Apache License, Version 2.0 (the "License");\n'
        ' * you may not use this file except in compliance with the License.\n'
        ' * You may obtain a copy of the License at\n'
        ' *\n'
        ' *      http://www.apache.org/licenses/LICENSE-2.0\n'
        ' *\n'
        ' * Unless required by applicable law or agreed to in writing, software\n'
        ' * distributed under the License is distributed on an "AS IS" BASIS,\n'
        ' * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.\n'
        ' * See the License for the specific language governing permissions and\n'
        ' * limitations under the License.\n'
        ' *\n'
        ' * SPDX-License-Identifier: Apache-2.0\n'
        ' *\n'
        ' * 本文件经本项目修改：由 venc_tables_import.py 从 MPP 源码抽取数值表\n'
        ' * 生成，数值照原样，排列、命名与注释由本项目改写。\n'
        ' */\n'
        '\n'
        '/*\n'
        ' * 数值表的数据：由同目录的 venc_tables_import.py 从 MPP 生成，不要手改。\n'
        ' * 数据的来源与出处见生成脚本与 rk3588gpu-win/docs/video/encode/h264-regs/design.md 的\n'
        ' * 许可一节：缩放与量化表、λ 表、色度 KLUT 的权重表、AQ 的三张表都照 MPP\n'
        ' * 原样导入，出处是 mpp/hal/rkenc/common/vepu5xx_common.c、\n'
        ' * mpp/hal/rkenc/h264e/hal_h264e_vepu580.c 与\n'
        ' * mpp/hal/rkenc/h265e/hal_h265e_vepu580.c（HEVC 的缩放表、λ 表与 AQ 的\n'
        ' * 两张表；出处另见 rk3588gpu-win/docs/video/encode/hevc-regs/design.md 的许可一节）。\n'
        ' */\n'
        '\n'
        '#include <stdint.h>\n'
        '\n'
        '#include "%s"' % HEADER_NAME)

    parts.append(format_words(
        'venc_h264_flat_scl_data', scl,
        '/* 缩放与量化：576 个 32 位字，覆盖缩放段的 0x2200～0x2AFF。\n'
        ' * 前 192 个字（0x2200～0x24FF）是六个 64 项的 16 位列表，在 MPP 的结构\n'
        ' * 里依次是 intra8_y、intra8_u、intra8_v、inter8_y、inter8_u、inter8_v。\n'
        ' * 每组 64 项按取值判断为 QP%6 = 0～5 中的一档，第一组的六个位类是 8×8\n'
        ' * 变换的正向量化归一化。16 位项按小端放在 32 位字里，偶数项在低半字。\n'
        ' * 后 384 个字（0x2500～0x2AFF）是这 384 项的高、低字节各存一遍，在 MPP\n'
        ' * 的结构里是 q_iq_16_32 的前 384 项。项号按列表顺序从 0 数起，每项放一\n'
        ' * 个字节值：\n'
        ' *   0x2500～0x27FF：第 0～383 项的低字节，共 384 项；\n'
        ' *   0x2800～0x28FF：第 0～127 项的高字节，共 128 项；\n'
        ' *   0x2900～0x29FF：第 128～255 项（intra8_v、inter8_y）的高字节加\n'
        ' *     0x100，即 bit8，共 128 项；\n'
        ' *   0x2A00～0x2AFF：第 256～383 项的高字节，共 128 项。\n'
        ' * 同段其后的 q_dc_*、iq_dc_* 与 scal_clk_sel 不在表内。 */',
        'VENC_H264_FLAT_SCL_WORDS'))
    parts.append(format_words(
        'venc_h264_klut_weight_data', klut,
        '/* 色度 KLUT 的权重：%d 个 32 位字，已按硬件的 18 位字段打包。\n'
        ' * 一帧取 24 个字：I 片从第 %d 项起、P 片从第 %d 项起，两者的窗口相差\n'
        ' * 四个字。第 0 项的低 18 位是权重 0、23 位起是权重 1 的低九位，第 1 项\n'
        ' * 的低九位是权重 1 的高九位、14 位起是权重 2；其余项按同一位序排下去，\n'
        ' * 第 23 项只有权重 34 的高九位。 */'
        % (KLUT_TABLE_WORDS, KLUT_I_START, KLUT_P_START),
        'VENC_H264_KLUT_TABLE_WORDS'))
    parts.append(format_hex_unsigned(
        'venc_h264_lambda_data', lam,
        '/* λ：%d 项，第 QP + 6 项是 QP 的 λ（参数段的 0x1900 起取第 6～57 项）。\n'
        ' * 前 6 项给厂商按偏移取表的其它用法，本库不用。 */' % LAMBDA_COUNT,
        'VENC_H264_LAMBDA_COUNT'))
    parts.append(format_hex_signed(
        'venc_h264_aq_threshold_data', tthd,
        '/* AQ 的阈值：%d 档。 */' % AQ_COUNT, 'VENC_H264_AQ_COUNT'))
    parts.append(format_hex_signed(
        'venc_h264_aq_step_p_data', step_p,
        '/* AQ 的步长，P 片：%d 档。 */' % AQ_COUNT, 'VENC_H264_AQ_COUNT'))
    parts.append(format_hex_signed(
        'venc_h264_aq_step_i_data', step_i,
        '/* AQ 的步长，I 片：%d 档。 */' % AQ_COUNT, 'VENC_H264_AQ_COUNT'))

    parts.append(format_words(
        'venc_h265_scl_data', h265_scl,
        '/* HEVC 的缩放表：678 个 32 位字，覆盖缩放段的 0x2200～0x2C94；0x2C98\n'
        ' * 由调优段补一个 0。头 192 个字（0x2200～0x22FF）是六张 64 项的 16 位\n'
        ' * 列表（帧内 Y、Cb、Cr 与帧间 Y、Cb、Cr），在 MPP 的结构里是\n'
        ' * scaling_list_reg[0..191]，每项是正向量化的缩放值定点倒数\n'
        ' * round_half_up(2^16/m)，m 取规范的缺省缩放列表（Table 7-6 经 6.5.3\n'
        ' * 的 scan 与式 7-45 映射到栅格）。表与规范缺省列表逐值一致（384 项），\n'
        ' * 整表照 MPP 原样导入。\n'
        ' * 16 位项按小端放在 32 位字里，偶数项在低半字。其后的字（0x2300～\n'
        ' * 0x2C94）是 16×16 与 32×32 的正反量化数据，在 MPP 的结构里是\n'
        ' * scaling_list_reg[192..677]，16 位项与字节混排，打包次序无资料，整段\n'
        ' * 原样导入，取值方式与 H.264 缩放段的字节部分相同。 */',
        'VENC_H265_SCL_WORDS'))
    parts.append(format_words(
        'venc_h265_klut_data', h265_klut,
        '/* HEVC 色度 KLUT 的权重：%d 个 32 位字，已按硬件的 18 位字段打包。\n'
        ' * 每帧整段写 0x1084～0x10E0，I 片与 P 片同取第 0 项起的 24 个字（与\n'
        ' * H.264 的两段窗口不同）。位序与 H.264 的一张相同：第 0 项的低 18 位是\n'
        ' * 权重 0、23 位起是权重 1 的低九位，第 1 项的低九位是权重 1 的高九位、\n'
        ' * 14 位起是权重 2；其余项按同一位序排下去，第 23 项只有权重 34 的高\n'
        ' * 九位。 */' % H265_KLUT_WORDS,
        'VENC_H265_KLUT_WORDS'))
    parts.append(format_hex_unsigned(
        'venc_h265_lambda_satd_data', h265_satd,
        '/* HEVC 帧内预测的逐 QP 权重（参数段 0x1800～0x18CC）：%d 项，第 q 项\n'
        ' * 是 QP 为 q 的块的 λ（lamd_satd_qp），与片类型无关。 */'
        % H265_LAMBDA_COUNT,
        'VENC_H265_LAMBDA_COUNT'))
    parts.append(format_hex_unsigned(
        'venc_h265_lambda_mode_i_data', h265_moda,
        '/* HEVC RDO 的逐 QP 权重（参数段 0x1900～0x19CC），I 片：%d 项，第 q 项\n'
        ' * 是 QP 为 q 的块的 λ（lamd_moda_qp）。 */' % H265_LAMBDA_COUNT,
        'VENC_H265_LAMBDA_COUNT'))
    parts.append(format_hex_unsigned(
        'venc_h265_lambda_mode_p_data', h265_modb,
        '/* HEVC RDO 的逐 QP 权重（参数段 0x1900～0x19CC），P 片：%d 项，第 q 项\n'
        ' * 是 QP 为 q 的块的 λ（lamd_modb_qp）。 */' % H265_LAMBDA_COUNT,
        'VENC_H265_LAMBDA_COUNT'))
    parts.append(format_hex_unsigned(
        'venc_h265_aq_threshold_data', h265_aq_thd,
        '/* HEVC AQ 的阈值：%d 档（aq_thd_default）。厂商按片类型选 I/P 两张表，\n'
        ' * init 缺省把两张都填成这一张，写表时 I 片与 P 片同值。 */' % AQ_COUNT,
        'VENC_H265_AQ_COUNT'))
    parts.append(format_hex_signed(
        'venc_h265_aq_step_data', h265_aq_step,
        '/* HEVC AQ 的步长：%d 档（aq_qp_dealt_default）。I 片与 P 片同值；写\n'
        ' * 寄存器时按六位截断，负值按六位补码（写值先按 0x3F 截断）。 */'
        % AQ_COUNT,
        'VENC_H265_AQ_COUNT'))
    return '\n\n'.join(parts) + '\n', build_header(parts[1:])


def build_header(tables):
    """按各表的定义行（类型、名字、长度常量，次序同 .c）拼出只放声明的头。"""
    decls = []
    for part in tables:
        found = DECL_RE.findall(part)
        if len(found) != 1:
            fail('cannot find the definition line of a generated table')
        decls.append('extern const %s %s[%s];' % found[0])
    return (
        '/*\n'
        ' * Copyright © 2026 Meari\n'
        ' * SPDX-License-Identifier: MIT\n'
        ' */\n'
        '// 文档：VID-ENC-H264、VID-ENC-HEVC\n'
        '\n'
        '/*\n'
        ' * 本文件由 venc_tables_import.py 生成，不要手改。\n'
        ' * venc_tables_data.c 里 %d 张数值表的声明；数组长度取 venc_h264.h 与 venc_h265.h 的常量。\n'
        ' * venc_tables_data.c 与 venc_tables.c 都包含本头，名字、类型或长度不一致时编译报错。'
        '只有声明，不含数据。\n'
        ' */\n'
        '\n'
        '#ifndef %s\n'
        '#define %s\n'
        '\n'
        '#include <stdint.h>\n'
        '\n'
        '#include "venc_h264.h"\n'
        '#include "venc_h265.h"\n'
        '\n'
        '%s\n'
        '\n'
        '#endif /* %s */\n'
        % (len(decls), HEADER_GUARD, HEADER_GUARD, '\n'.join(decls), HEADER_GUARD))


def default_mpp_root():
    """先在环境变量里找，再按本仓库的目录布局找 ext-src/rockchip-mpp。"""
    env = os.environ.get('ROCKCHIP_MPP')
    if env:
        return env
    here = os.path.dirname(os.path.abspath(__file__))
    # 本文件在 mesa/src/<槽位>/src/rockchip/venc，上六级是主仓库根，再上一级是同级的
    # ext-src/rockchip-mpp。
    root = here
    for _ in range(6):
        root = os.path.dirname(root)
    return os.path.join(os.path.dirname(root), 'ext-src', 'rockchip-mpp')


def main():
    parser = argparse.ArgumentParser(
        description='generate venc_tables_data.c from MPP')
    parser.add_argument('-m', '--mpp', default=None,
                        help='MPP source root (default: ROCKCHIP_MPP or the '
                             'repository layout)')
    parser.add_argument('-o', '--out', default=None,
                        help='output .c file (default: venc_tables_data.c next to '
                             'this script); the declaration header .h is written '
                             'next to it')
    parser.add_argument('--check', action='store_true',
                        help='compare only, do not write the files')
    args = parser.parse_args()

    mpp_root = args.mpp or default_mpp_root()
    out = args.out or os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                   'venc_tables_data.c')

    header = os.path.join(os.path.dirname(out), HEADER_NAME)
    text, header_text = build(mpp_root)
    outputs = ((out, text), (header, header_text))

    if args.check:
        differ = []
        for path, want in outputs:
            try:
                with open(path, 'r', encoding='utf-8') as cur:
                    old = cur.read()
            except OSError as exc:
                fail('cannot read %s: %s' % (path, exc))
            if old != want:
                differ.append(path)
            else:
                print('%s: identical to the content regenerated from MPP' % path)
        if differ:
            fail('%s differs from the content regenerated from MPP'
                 % ', '.join(differ))
        return 0

    for path, want in outputs:
        try:
            with open(path, 'w', encoding='utf-8', newline='\n') as dst:
                dst.write(want)
        except OSError as exc:
            fail('cannot write %s: %s' % (path, exc))
        print('%s: generated, %d lines' % (path, want.count('\n')))
    return 0


if __name__ == '__main__':
    sys.exit(main())
