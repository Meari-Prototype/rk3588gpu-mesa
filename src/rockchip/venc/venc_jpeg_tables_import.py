# Copyright (c) 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-ENC-JPEG
"""从 MPP 生成 venc_jpeg_tables.c。

导入的表（JPEG 编码，T.81 附录 K 的标准表与 Z 字形次序）：

- `jpege_luma_quantizer`、`jpege_chroma_quantizer`（`hal/common/jpeg/
  hal_jpege_hdr.c`，各 64 项，光栅次序）：K.1、K.2 的基准量化表，质量换算的
  基数；写 DQT 时按 Z 字形表换序，写量化表寄存器时按硬件重排表换序。
- `zigzag`（同文件，64 项）：Z 字形序号到光栅序号的映射，脚本按 T.81 图 A.6
  自行生成同样的次序来核对。
- `dc_li`、`dc_vij`、`ac_li`、`ac_vij`（同文件，每项 `{val_y, val_c}` 两列）：
  四张霍夫曼表的 BITS 与 HUFFVAL，即 K.3（亮度 DC）、K.5（亮度 AC）、K.4（色
  度 DC）、K.6（色度 AC）；亮度取 val_y 列、色度取 val_c 列。
- `qp_reorder_table`（`hal/vpu/jpege/hal_jpege_base.c`，64 项）：光栅序号到寄
  存器 4 项装填序号的映射（venc_jpeg_hw_reorder）。

这些文件的许可是 Apache-2.0，生成的 `.c` 保留 MPP 的版权行与许可声明；本脚本、
标识符与注释按本库自写。MPP 的霍夫曼表与 T.81 K.3.3 一节、libjpeg 写出的 DHT
三方一致、`zigzag` 与按图 A.6 生成的次序一致；本脚本不读 PDF、不依赖 PyMuPDF，
只做"做法"一节的结构自检，来源改了就报错而不是悄悄生成别的表。

用法：

  python venc_jpeg_tables_import.py [-m MPP根] [-o 输出] [--check]

`--check` 只比较生成的内容与现有文件，相同返回 0，不同返回 1。
"""

import argparse
import os
import re
import sys

# MPP 的两份来源文件；相对 MPP 根。
HDR_C = os.path.join('mpp', 'hal', 'common', 'jpeg', 'hal_jpege_hdr.c')
BASE_C = os.path.join('mpp', 'hal', 'vpu', 'jpege', 'hal_jpege_base.c')

# 核对用的落点：K.1 与 K.2 的首末项。
K1_FIRST, K1_LAST = 16, 99
K2_FIRST, K2_LAST = 17, 99

# 硬件重排表前 16 项的落点（整表再核它是 0～63 的一个排列）。
REORDER_FIRST16 = (0, 8, 16, 24, 1, 9, 17, 25, 32, 40, 48, 56, 33, 41, 49, 57)

# 四张霍夫曼表的 BITS 之和（等于对应 HUFFVAL 的项数）。
BITS_SUMS = {'dc_l': 12, 'ac_l': 162, 'dc_c': 12, 'ac_c': 162}

# T.81 的表号与内容。
TABLE_NAMES = {'dc_l': 'K.3 亮度 DC', 'ac_l': 'K.5 亮度 AC',
               'dc_c': 'K.4 色度 DC', 'ac_c': 'K.6 色度 AC'}


def fail(message):
    sys.stderr.write('venc_jpeg_tables_import: %s\n' % message)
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


def parse_values(text, name):
    """取数组全部元素的数值；十进制与十六进制都收，MPP 的两处写法不一致。"""
    return [int(tok, 0)
            for tok in re.findall(r'0x[0-9a-fA-F]+|\d+',
                                  declaration_body(text, name))]


def parse_pairs(text, name):
    """取 {val_y, val_c} 两列的表：奇数位是亮度列，偶数位是色度列。"""
    values = parse_values(text, name)
    if len(values) % 2 != 0:
        fail('%s has %d values, not a {val_y, val_c} pair table'
             % (name, len(values)))
    return values[0::2], values[1::2]


def zigzag_spec():
    """Z 字形序号到光栅序号：按 T.81 图 A.6 生成。第 s 条反对角线（s = 0～14）
    的行号 r 从 max(0, s-7) 到 min(s, 7)；s 为偶数时行号从大到小走。"""
    out = []
    for s in range(15):
        rows = range(max(0, s - 7), min(s, 7) + 1)
        if s % 2 == 0:
            rows = reversed(list(rows))
        for r in rows:
            out.append(r * 8 + (s - r))
    return out


def format_bytes(name, values, comment, dim):
    rows = []
    for i in range(0, len(values), 8):
        chunk = values[i:i + 8]
        rows.append('    ' + ', '.join('%d' % v for v in chunk) + ',')
    return ('%s\nconst uint8_t %s[%s] = {\n%s\n};'
            % (comment, name, dim, '\n'.join(rows)))


def build(mpp_root):
    hdr = read_source(os.path.join(mpp_root, HDR_C))
    base = read_source(os.path.join(mpp_root, BASE_C))

    k1 = parse_values(hdr, 'jpege_luma_quantizer')
    if len(k1) != 64:
        fail('luma quantizer has %d entries, expected 64' % len(k1))
    if k1[0] != K1_FIRST or k1[-1] != K1_LAST:
        fail('luma quantizer first/last are %d/%d, expected %d/%d'
             % (k1[0], k1[-1], K1_FIRST, K1_LAST))

    k2 = parse_values(hdr, 'jpege_chroma_quantizer')
    if len(k2) != 64:
        fail('chroma quantizer has %d entries, expected 64' % len(k2))
    if k2[0] != K2_FIRST or k2[-1] != K2_LAST:
        fail('chroma quantizer first/last are %d/%d, expected %d/%d'
             % (k2[0], k2[-1], K2_FIRST, K2_LAST))

    zz = parse_values(hdr, 'zigzag')
    if len(zz) != 64:
        fail('zigzag has %d entries, expected 64' % len(zz))
    if sorted(zz) != list(range(64)):
        fail('zigzag is not a permutation of 0..63')
    spec = zigzag_spec()
    if zz != spec:
        fail('zigzag differs from the order generated from T.81 figure A.6')

    reorder = parse_values(base, 'qp_reorder_table')
    if len(reorder) != 64:
        fail('qp_reorder_table has %d entries, expected 64' % len(reorder))
    if sorted(reorder) != list(range(64)):
        fail('qp_reorder_table is not a permutation of 0..63')
    if tuple(reorder[:16]) != REORDER_FIRST16:
        fail('qp_reorder_table first 16 entries are %s, expected %s'
             % (tuple(reorder[:16]), REORDER_FIRST16))

    tables = {}
    for key, bits_name, vals_name in (('dc_l', 'dc_li', 'dc_vij'),
                                      ('ac_l', 'ac_li', 'ac_vij'),
                                      ('dc_c', 'dc_li', 'dc_vij'),
                                      ('ac_c', 'ac_li', 'ac_vij')):
        bits_all = parse_pairs(hdr, bits_name)
        vals_all = parse_pairs(hdr, vals_name)
        if key == 'dc_l' or key == 'ac_l':
            bits, vals = bits_all[0], vals_all[0]
        else:
            bits, vals = bits_all[1], vals_all[1]
        if len(bits) != 16:
            fail('%s BITS has %d entries, expected 16' % (bits_name, len(bits)))
        want = BITS_SUMS[key]
        if sum(bits) != want:
            fail('%s BITS sum is %d, expected %d'
                 % (TABLE_NAMES[key], sum(bits), want))
        if len(vals) != want:
            fail('%s HUFFVAL has %d entries, expected %d'
                 % (TABLE_NAMES[key], len(vals), want))
        if key == 'dc_l' or key == 'dc_c':
            if sorted(vals) != list(range(12)):
                fail('%s HUFFVAL is not 0..11' % TABLE_NAMES[key])
        tables[key] = (bits, vals)

    parts = []
    parts.append(
        '/*\n'
        ' * Copyright 2015 Rockchip Electronics Co. LTD\n'
        ' * Copyright 2020 Rockchip Electronics Co. LTD\n'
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
        ' * 本文件经本项目修改：由 venc_jpeg_tables_import.py 从 MPP 源码抽取数值表\n'
        ' * 生成，数值照原样，排列、命名与注释由本项目改写。\n'
        ' */\n'
        '\n'
        '/*\n'
        ' * JPEG 编码的数值表：由同目录的 venc_jpeg_tables_import.py 从 MPP 生成，\n'
        ' * 不要手改。数据是 T.81 附录 K 的标准表与图 A.6 的 Z 字形次序，来源是\n'
        ' * mpp/hal/common/jpeg/hal_jpege_hdr.c（量化表、Z 字形、霍夫曼表）与\n'
        ' * mpp/hal/vpu/jpege/hal_jpege_base.c（qp_reorder_table）；出处另见\n'
        ' * rk3588gpu-win/docs/video/encode/jpeg/design.md 的标准表一节。两张量化表存光栅次序，\n'
        ' * 写 DQT 时按 venc_jpeg_zigzag 换序，写量化表寄存器时按\n'
        ' * venc_jpeg_hw_reorder 换序。\n'
        ' */\n'
        '\n'
        '#include <stdint.h>')

    parts.append(format_bytes(
        'venc_jpeg_k1', k1,
        '/* K.1：亮度基准量化表，64 项，光栅次序（hal_jpege_hdr.c 的\n'
        ' * jpege_luma_quantizer）。质量换算的基数：实际表 = 截断到 1～255 的\n'
        ' * (K.1 × 系数 + 50) / 100，见 venc_jpeg_qtable。 */',
        '64'))
    parts.append(format_bytes(
        'venc_jpeg_k2', k2,
        '/* K.2：色度基准量化表，64 项，光栅次序（hal_jpege_hdr.c 的\n'
        ' * jpege_chroma_quantizer）。 */',
        '64'))
    parts.append(format_bytes(
        'venc_jpeg_zigzag', zz,
        '/* Z 字形序号到光栅序号：第 i 项是 Z 字形第 i 个系数在 8×8 块里的光栅\n'
        ' * 序号（T.81 图 A.6；hal_jpege_hdr.c 的 zigzag）。写 DQT 段的 64 项时\n'
        ' * 按它从光栅次序的表取数。 */',
        '64'))
    parts.append(format_bytes(
        'venc_jpeg_hw_reorder', reorder,
        '/* 硬件重排表：光栅序号到量化表寄存器 4 项装填序号的映射\n'
        ' * （hal_jpege_base.c 的 qp_reorder_table）。寄存器字\n'
        ' * R[i] = q[本表[4i]] << 24 | q[本表[4i+1]] << 16 | q[本表[4i+2]] << 8\n'
        ' * | q[本表[4i+3]]，亮度写 0x000 起、色度写 0x040 起，各 16 个字。 */',
        '64'))

    seg_names = {'dc_l': '亮度 DC', 'ac_l': '亮度 AC',
                 'dc_c': '色度 DC', 'ac_c': '色度 AC'}
    for key, prefix in (('dc_l', 'dc_l'), ('ac_l', 'ac_l'),
                        ('dc_c', 'dc_c'), ('ac_c', 'ac_c')):
        bits, vals = tables[key]
        mpp_bits, mpp_vals = (('dc_li', 'dc_vij') if key[0] == 'd'
                              else ('ac_li', 'ac_vij'))
        column = 'val_y' if key[1] == 'l' else 'val_c'
        parts.append(format_bytes(
            'venc_jpeg_%s_bits' % prefix, bits,
            '/* %s 的 BITS：16 个长度各 1～16 位的前缀码个数（T.81 表 %s；\n'
            ' * hal_jpege_hdr.c 的 %s 的 %s 列）。和为 %d，等于对应的\n'
            ' * HUFFVAL 项数。 */'
            % (seg_names[key], TABLE_NAMES[key].split(' ')[0], mpp_bits,
               column, sum(bits)),
            '16'))
        parts.append(format_bytes(
            'venc_jpeg_%s_vals' % prefix, vals,
            '/* %s 的 HUFFVAL：%d 个前缀码对应的值（T.81 表 %s；\n'
            ' * hal_jpege_hdr.c 的 %s 的 %s 列）。 */'
            % (seg_names[key], len(vals), TABLE_NAMES[key].split(' ')[0],
               mpp_vals, column),
            '%d' % len(vals)))

    return '\n\n'.join(parts) + '\n'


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
        description='generate venc_jpeg_tables.c from MPP')
    parser.add_argument('-m', '--mpp', default=None,
                        help='MPP source root (default: ROCKCHIP_MPP or the '
                             'repository layout)')
    parser.add_argument('-o', '--out', default=None,
                        help='output file (default: venc_jpeg_tables.c next '
                             'to this script)')
    parser.add_argument('--check', action='store_true',
                        help='compare only, do not write the file')
    args = parser.parse_args()

    mpp_root = args.mpp or default_mpp_root()
    out = args.out or os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                   'venc_jpeg_tables.c')

    text = build(mpp_root)

    if args.check:
        try:
            with open(out, 'r', encoding='utf-8') as cur:
                old = cur.read()
        except OSError as exc:
            fail('cannot read %s: %s' % (out, exc))
        if old != text:
            fail('%s differs from the content regenerated from MPP' % out)
        print('%s: identical to the content regenerated from MPP' % out)
        return 0

    try:
        with open(out, 'w', encoding='utf-8', newline='\n') as dst:
            dst.write(text)
    except OSError as exc:
        fail('cannot write %s: %s' % (out, exc))
    print('%s: generated, %d lines' % (out, text.count('\n')))
    return 0


if __name__ == '__main__':
    sys.exit(main())
