# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-REG-AV1

"""从主线 rockchip_av1_entropymode.c 的表段生成 vcodec_av1_cdf_data.c，同时生成
同名的 .h（只放 extern 声明）。

主线 Linux 的 drivers/media/platform/verisilicon/rockchip_av1_entropymode.c
第 1～15 行声明 BSD-2-Clause（AOM 2016）与 AOM 专利许可 1.0，第 60～4196 行
是默认 CDF 的数据表。这些数据表已经是本硬件（VDPU981）的布局：每个 CDF 只
存概率，不留 libaom 的末尾 0 与计数器；partition 的第 0 行打包了 LR 的三张
CDF，eob_extra 的上下文数与 libaom 不同。

本脚本只读该文件的表段，求值 AOM_CDFn / ICDF 宏后按本库自己的硬件事先声明的
维数展开，生成一份数值数组。生成的 .c 保留 AOM 的版权行、BSD-2 全文与专利
许可说明；本库的硬件布局结构在 vcodec_av1.h 里自写。同名的 .h 只有本脚本给出的
表名与维数（不含 AOM 的数值），.c 与使用方 vcodec_av1_cdf.c 都包含它，定义与
声明不一致时编译报错。

用法：
  python -I vcodec_av1_cdf_import.py --source <rockchip_av1_entropymode.c> \
      --output <vcodec_av1_cdf_data.c>
      同时在 --output 旁生成同名的 .h（只放 extern 声明）
  python -I vcodec_av1_cdf_import.py --source ... --check-mpp <av1d_entropy.c> \
      --check-mesa <ac_vcn_av1_default.h>

--check-mpp 逐表核对 MPP 的 codec/dec/av1/av1d_entropy.c（Apache-2.0 OR MIT，
同一硬件布局）；--check-mesa 核对 mesa 的 src/amd/common/ac_vcn_av1_default.h
（MIT，libaom 原始布局）：按名同表的组按多重集比较，另处理四种排法差异
（partition 第 0 行含 LR、intra_ext_tx 合成一张、palette 颜色索引的打包、
eob_extra 的上下文偏移）与 MV 上下文的逐值比较。两项都只读、只打印结论。
"""

import argparse
import collections
import hashlib
import math
import os
import re
import sys

# 源文件表段的首行与末行（含），只用于文件头与核对信息。
SOURCE_FIRST_LINE = 60
SOURCE_LAST_LINE = 4196

# 本库硬件布局的字段与源表的对应。次序就是 vcodec_av1.h 里结构体的字段次序；
# 维数按本库的结构写，不按源文件的声明写（两边的 CDF_SIZE 宏不同）。
TABLES = (
    ("default_partition_cdf", "partition", (13, 16)),
    ("default_kf_y_mode_cdf", "kf_y_mode", (5, 5, 12)),
    ("default_segment_pred_cdf", "segment_pred", (3,)),
    ("default_spatial_pred_seg_tree_cdf", "spatial_pred_seg_tree", (3, 7)),
    ("default_skip_cdfs", "mbskip", (3,)),
    ("default_delta_q_cdf", "delta_q", (3,)),
    ("default_delta_lf_multi_cdf", "delta_lf_multi", (4, 3)),
    ("default_delta_lf_cdf", "delta_lf", (3,)),
    ("default_skip_mode_cdfs", "skip_mode", (3,)),
    ("default_txfm_partition_cdf", "vartx_part", (22, 1)),
    ("default_tx_size_cdf", "tx_size", (4, 3, 2)),
    ("default_if_y_mode_cdf", "if_y_mode", (4, 12)),
    ("default_uv_mode_cdf", "uv_mode", (2, 13, 13)),
    ("default_intra_inter_cdf", "intra_inter", (4,)),
    ("default_comp_inter_cdf", "comp_inter", (5,)),
    ("default_single_ref_cdf", "single_ref", (3, 6)),
    ("default_comp_ref_type_cdf", "comp_ref_type", (5, 1)),
    ("default_uni_comp_ref_cdf", "uni_comp_ref", (3, 3, 1)),
    ("default_comp_ref_cdf", "comp_ref", (3, 3)),
    ("default_comp_bwdref_cdf", "comp_bwdref", (3, 2)),
    ("default_newmv_cdf", "newmv", (6,)),
    ("default_zeromv_cdf", "zeromv", (2,)),
    ("default_refmv_cdf", "refmv", (9,)),
    ("default_drl_cdf", "drl", (3,)),
    ("default_switchable_interp_cdf", "interp_filter", (16, 2)),
    # MV CDF：主表里的 MV 区，偏移 2192。
    ("default_joint_cdf", "mv_joint", (3,)),
    ("default_clsss_cdf", "mv_class", (2, 10)),
    ("default_clsss0_fp_cdf", "mv_class0_fp", (2, 2, 3)),
    ("default_fp_cdf", "mv_fp", (2, 3)),
    ("default_sign_cdf", "mv_sign", (2,)),
    ("default_class0_hp_cdf", "mv_class0_hp", (2,)),
    ("default_hp_cdf", "mv_hp", (2,)),
    ("default_class0_cdf", "mv_class0", (2,)),
    ("default_bits_cdf", "mv_bits", (2, 10)),
    ("default_obmc_cdf", "obmc", (22,)),
    ("default_motion_mode_cdf", "motion_mode", (22, 2)),
    ("default_inter_compound_mode_cdf", "inter_compound_mode", (15, 7)),
    ("default_compound_type_cdf", "compound_type", (22, 1)),
    ("default_interintra_cdf", "interintra", (4,)),
    ("default_interintra_mode_cdf", "interintra_mode", (4, 3)),
    ("default_wedge_interintra_cdf", "wedge_interintra", (22,)),
    ("default_wedge_idx_cdf", "wedge_idx", (22, 15)),
    ("default_palette_y_mode_cdf", "palette_y_mode", (7, 3, 1)),
    ("default_palette_uv_mode_cdf", "palette_uv_mode", (2, 1)),
    ("default_palette_y_size_cdf", "palette_y_size", (7, 6)),
    ("default_palette_uv_size_cdf", "palette_uv_size", (7, 6)),
    ("default_cfl_sign_cdf", "cfl_sign", (7,)),
    ("default_cfl_alpha_cdf", "cfl_alpha", (6, 15)),
    ("default_intrabc_cdf", "intrabc", (1,)),
    ("default_angle_delta_cdf", "angle_delta", (8, 6)),
    ("default_filter_intra_mode_cdf", "filter_intra_mode", (4,)),
    ("default_filter_intra_cdfs", "filter_intra", (22,)),
    ("default_comp_group_idx_cdfs", "comp_group_idx", (7, 1)),
    ("default_compound_idx_cdfs", "compound_idx", (6, 1)),
    # 14 个 u16 的保留区之后：色板颜色索引的 18 个上下文 × 8 个值。
    ("default_palette_y_color_index_cdf", "palette_y_color_index", (18, 8)),
    ("default_palette_uv_color_index_cdf", "palette_uv_color_index", (18, 8)),
    ("default_intra_ext_tx0_cdf", "tx_type_intra0", (4, 13, 8)),
    ("default_intra_ext_tx1_cdf", "tx_type_intra1", (4, 13, 4)),
    ("default_inter_ext_tx_cdf", "tx_type_inter", (2, 4, 16)),
    # 系数表按 base_q_idx 分四档。
    ("av1_default_txb_skip_cdfs", "txb_skip", (4, 5, 13, 1)),
    ("av1_default_eob_extra_cdfs", "eob_extra", (4, 5, 2, 9, 1)),
    ("av1_default_eob_multi16_cdfs", "eob16", (4, 2, 2, 4)),
    ("av1_default_eob_multi32_cdfs", "eob32", (4, 2, 2, 8)),
    ("av1_default_eob_multi64_cdfs", "eob64", (4, 2, 2, 8)),
    ("av1_default_eob_multi128_cdfs", "eob128", (4, 2, 2, 8)),
    ("av1_default_eob_multi256_cdfs", "eob256", (4, 2, 2, 8)),
    ("av1_default_eob_multi512_cdfs", "eob512", (4, 2, 2, 16)),
    ("av1_default_eob_multi1024_cdfs", "eob1024", (4, 2, 2, 16)),
    ("av1_default_coeff_base_eob_multi_cdfs", "coeff_base_eob", (4, 5, 2, 4, 2)),
    ("av1_default_coeff_base_multi_cdfs", "coeff_base", (4, 5, 2, 42, 4)),
    ("av1_default_dc_sign_cdfs", "dc_sign", (4, 2, 3, 1)),
    ("av1_default_coeff_lps_multi_cdfs", "coeff_br", (4, 5, 2, 21, 4)),
)

DATA_PREFIX = "vcodec_av1_cdf_data_"

DECL_RE = re.compile(
    r"static\s+const\s+(?:u16|RK_U16|uint16_t)[ \t]*(?:\r?\n[ \t]*)?"
    r"([A-Za-z_][A-Za-z0-9_]*)"
)
MACRO_RE = re.compile(r"(AOM_CDF\d+|CDF\d+|AOM_ICDF|ICDF)\(")


class Group:
    """初始化式里的一个花括号组。"""

    __slots__ = ("items",)

    def __init__ (self, items):
        self.items = items


def read_text(path):
    with open(path, "rb") as f:
        raw = f.read()
    if raw.startswith(b"\xef\xbb\xbf"):
        raw = raw[3:]
    return raw.decode("utf-8"), raw


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def eval_arith(expr):
    """只接受数字与 + - * / ( ) 的算术式。"""
    expr = expr.strip()
    if not expr or any(c not in "0123456789+-*/() " for c in expr):
        raise ValueError("unsupported expression: %r" % expr)
    return int(eval(expr, {"__builtins__": {}}, {}))


def split_args(text):
    parts = []
    depth = 0
    cur = ""
    for ch in text:
        if ch == "," and depth == 0:
            parts.append(cur)
            cur = ""
            continue
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        cur += ch
    parts.append(cur)
    return [p.strip() for p in parts]


def expand_macros(text):
    """把 AOM_CDFn / ICDF 换成一个标记段，段内是求值后的概率。"""
    out = []
    pos = 0
    while True:
        m = MACRO_RE.search(text, pos)
        if m is None:
            out.append(text[pos:])
            return "".join(out)
        out.append(text[pos:m.start()])
        name = m.group(1)
        depth = 1
        end = m.end()
        while depth:
            if text[end] == "(":
                depth += 1
            elif text[end] == ")":
                depth -= 1
            end += 1
        args = [eval_arith(a) for a in split_args(text[m.end():end - 1])]
        if name in ("AOM_ICDF", "ICDF"):
            values = [32768 - args[0]]
        else:
            count = int(name[7:] if name.startswith("AOM_CDF") else name[3:])
            if count != len(args) + 1:
                raise ValueError("%s takes %d arguments, got %d" %
                                 (name, count - 1, len(args)))
            values = [32768 - a for a in args]
        out.append("\x01" + ",".join(str(v) for v in values) + "\x02")
        pos = end


def parse_group(text, start):
    """从 text[start] 的 '{' 解析一个组，返回 (Group, 结束下标)。"""
    assert text[start] == "{"
    i = start + 1
    items = []
    while True:
        while i < len(text) and text[i] in " \t\r\n,":
            i += 1
        if text[i] == "}":
            return Group(items), i + 1
        if text[i] == "{":
            item, i = parse_group(text, i)
            items.append(item)
        elif text[i] == "\x01":
            end = text.index("\x02", i)
            items.append(("macro", [int(x) for x in text[i + 1:end].split(",")]))
            i = end + 1
        else:
            m = re.match(r"[0-9]+", text[i:])
            if m is None:
                raise ValueError("unexpected token at %r" % text[i:i + 20])
            items.append(("num", int(m.group(0))))
            i += m.end()


def parse_tables(path):
    """解析路径下从第一张 static const u16 表到文件末尾的全部表。"""
    text, _ = read_text(path)
    text = strip_comments(text)
    first = DECL_RE.search(text)
    if first is None:
        raise ValueError("no u16 table found in %s" % path)
    text = expand_macros(text[first.start():])
    tables = {}
    for m in DECL_RE.finditer(text):
        name = m.group(1)
        eq = text.find("=", m.end())
        if eq < 0:
            raise ValueError("no initializer for %s" % name)
        brace = text.find("{", eq)
        depth = 0
        end = brace
        while end < len(text):
            if text[end] == "{":
                depth += 1
            elif text[end] == "}":
                depth -= 1
                if depth == 0:
                    break
            end += 1
        group, _ = parse_group(text, brace)
        tables[name] = group
    return tables


def scalar_values(group):
    out = []
    for item in group.items:
        if isinstance(item, Group):
            out.extend(scalar_values(item))
        elif item[0] == "macro":
            out.extend(item[1])
        else:
            out.append(item[1])
    return out


def fill_group(group, dims):
    """按 C 的聚合初始化规则把组展开成定长列表，缺的补 0。"""
    total = math.prod(dims)
    result = [0] * total

    def fill(node, dims, base):
        if len(dims) == 1:
            pos = 0
            for item in node.items:
                if isinstance(item, Group):
                    values = scalar_values(item)
                elif item[0] == "macro":
                    values = item[1]
                else:
                    values = [item[1]]
                for v in values:
                    if pos >= dims[0]:
                        raise ValueError("too many values for %r" % (dims,))
                    result[base + pos] = v
                    pos += 1
            return
        sub = math.prod(dims[1:])
        pos = 0
        for item in node.items:
            if isinstance(item, Group):
                if pos % sub:
                    pos = (pos // sub + 1) * sub
                fill(item, dims[1:], base + pos)
                pos += sub
            else:
                values = item[1] if item[0] == "macro" else [item[1]]
                for v in values:
                    result[base + pos] = v
                    pos += 1
                    if pos > total:
                        raise ValueError("too many values for %r" % (dims,))

    fill(group, dims, 0)
    return result


def format_values(values, dims, indent):
    """按维数生成嵌套的花括号，每行最多 10 个值。"""
    pad = " " * indent

    def one_row(row, pad):
        if not row:
            return pad + "{ }"
        lines = []
        for i in range(0, len(row), 10):
            lines.append(pad + ", ".join(str(v) for v in row[i:i + 10]))
        body = ",\n".join(lines)
        if len(row) <= 10:
            return pad + "{ " + ", ".join(str(v) for v in row) + " }"
        return pad + "{\n" + body + ",\n" + pad + "}"

    def nested(vals, dims, indent):
        pad = " " * indent
        if len(dims) == 1:
            return one_row(vals, pad)
        sub = math.prod(dims[1:])
        parts = [nested(vals[i * sub:(i + 1) * sub], dims[1:], indent + 3)
                 for i in range(dims[0])]
        return pad + "{\n" + ",\n".join(parts) + "\n" + pad + "}"

    return nested(values, dims, indent)


LICENSE_HEADER = """\
/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2016, Alliance for Open Media. All rights reserved
 *
 * This source code is subject to the terms of the BSD 2 Clause License and
 * the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
 * was not distributed with this source code in the LICENSE file, you can
 * obtain it at www.aomedia.org/license/software. If the Alliance for Open
 * Media Patent License 1.0 was not distributed with this source code in the
 * PATENTS file, you can obtain it at www.aomedia.org/license/patent.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 * 本文件由 vcodec_av1_cdf_import.py 生成，不要手改。来源：
 *   linux-mainline-video/drivers/media/platform/verisilicon/
 *     rockchip_av1_entropymode.c 第 {first}～{last} 行
 *   源文件 SHA-256：{sha256}
 * 生成的数据是 AOM 的默认概率，只有数值，没有本库的结构与逻辑；硬件布局的
 * 结构体在 vcodec_av1.h 里自写。
 */

"""


# 同名声明头的文件头：只有本脚本给出的表名与维数，不含 AOM 的数值，按本库 MIT 署名。
DECL_HEADER = """/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * 本文件由 vcodec_av1_cdf_import.py 生成，不要手改。
 * {data_c} 里 {count} 张默认 CDF 表的声明。维数按 vcodec_av1.h 的硬件布局结构体写：
 * {data_c} 与 vcodec_av1_cdf.c 都包含本头，定义与声明不一致时编译报错；
 * 每张表与结构体字段的大小由 vcodec_av1_cdf.c 的 _Static_assert 核对。只有声明，不含数据。
 */

#ifndef {guard}
#define {guard}

#include <stdint.h>

"""


def generate(source_path, output_path):
    text, raw = read_text(source_path)
    sha256 = hashlib.sha256(raw).hexdigest()
    tables = parse_tables(source_path)
    header_path = os.path.splitext(output_path)[0] + ".h"
    header_name = os.path.basename(header_path)
    guard = re.sub(r"[^0-9A-Za-z]", "_", header_name).upper()

    lines = []
    lines.append(LICENSE_HEADER.format(first=SOURCE_FIRST_LINE,
                                       last=SOURCE_LAST_LINE, sha256=sha256))
    lines.append("#include <stdint.h>\n")
    lines.append("#include \"%s\"\n" % header_name)
    hlines = [DECL_HEADER.format(data_c=os.path.basename(output_path),
                                 count=len(TABLES), guard=guard)]
    total_values = 0
    for source_name, suffix, dims in TABLES:
        if source_name not in tables:
            raise ValueError("table %s not found in %s" %
                             (source_name, source_path))
        values = fill_group(tables[source_name], dims)
        if any(v < 0 or v > 32768 for v in values):
            raise ValueError("value out of range in %s" % source_name)
        total_values += len(values)
        decl = "const uint16_t %s%s%s" % (
            DATA_PREFIX, suffix, "".join("[%d]" % d for d in dims))
        lines.append("\n/* %s：%s */\n" % (
            source_name, " × ".join(str(d) for d in dims)))
        lines.append(decl + " = " + format_values(values, dims, 0) + ";\n")
        hlines.append("extern %s;\n" % decl)
    hlines.append("\n#endif /* %s */\n" % guard)
    with open(output_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("".join(lines))
    with open(header_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("".join(hlines))
    print("generated %s: %d tables, %d values" %
          (output_path, len(TABLES), total_values))
    print("generated %s: %d declarations" % (header_path, len(TABLES)))


def cdf_groups(group):
    """按宏项切成 CDF 组，行内裸数字合成一组，去掉全 0 组。"""
    out = []

    def walk(node):
        raw = []
        for item in node.items:
            if isinstance(item, Group):
                if raw:
                    out.append(tuple(raw))
                    raw = []
                walk(item)
            elif item[0] == "macro":
                if raw:
                    out.append(tuple(raw))
                    raw = []
                out.append(tuple(item[1]))
            else:
                raw.append(item[1])
        if raw:
            out.append(tuple(raw))

    walk(group)
    return [g for g in out if any(g)]


def check_mpp(source_path, mpp_path):
    source = parse_tables(source_path)
    mpp = parse_tables(mpp_path)
    bad = 0
    for name, _, _ in TABLES:
        if name not in mpp:
            print("check-mpp: missing table %s" % name)
            bad += 1
            continue
        if cdf_groups(source[name]) != cdf_groups(mpp[name]):
            print("check-mpp: values differ in %s" % name)
            bad += 1
    print("check-mpp: %d/%d tables identical" % (len(TABLES) - bad, len(TABLES)))
    return bad


RESTORE_NAMES = ("default_switchable_restore_cdf", "default_wiener_restore_cdf",
                 "default_sgrproj_restore_cdf")


def mesa_nmv_values(mesa_path):
    text, _ = read_text(mesa_path)
    text = strip_comments(text)
    first = text.find("static const av1_nmv_context default_nmv_context")
    if first < 0:
        raise ValueError("no default_nmv_context in %s" % mesa_path)
    brace = text.find("{", first)
    depth = 0
    end = brace
    while end < len(text):
        if text[end] == "{":
            depth += 1
        elif text[end] == "}":
            depth -= 1
            if depth == 0:
                break
        end += 1
    group, _ = parse_group(expand_macros(text[brace:end + 1]), 0)
    return [v for v in scalar_values(group) if v]


def check_mesa(source_path, mesa_path):
    source = parse_tables(source_path)
    mesa = parse_tables(mesa_path)
    bad = 0
    checked = 0
    special = {
        "default_partition_cdf",
        "default_intra_ext_tx0_cdf",
        "default_intra_ext_tx1_cdf",
        "default_inter_ext_tx_cdf",
        "default_palette_y_color_index_cdf",
        "default_palette_uv_color_index_cdf",
        "av1_default_eob_extra_cdfs",
    }
    mv_names = {name for name, suffix, _ in TABLES if suffix.startswith("mv_")}
    for name, _, _ in TABLES:
        if name in special or name in mv_names:
            continue
        if name not in mesa:
            print("check-mesa: missing table %s" % name)
            bad += 1
            continue
        checked += 1
        if collections.Counter(cdf_groups(source[name])) != \
           collections.Counter(cdf_groups(mesa[name])):
            print("check-mesa: values differ in %s" % name)
            bad += 1

    # partition 的第 0 行含 LR 的三张 CDF；mesa 把三张单列。
    partition = cdf_groups(source["default_partition_cdf"])
    lr = [(32768 - 11570,), (32768 - 16855,), (32768 - 9413, 32768 - 22581)]
    rest = [g for g in partition if g not in lr]
    mesa_lr = collections.Counter()
    for name in RESTORE_NAMES:
        mesa_lr.update(cdf_groups(mesa[name]))
    ok = (collections.Counter(rest) ==
          collections.Counter(cdf_groups(mesa["default_partition_cdf"])) and
          collections.Counter([g for g in partition if g in lr]) == mesa_lr)
    print("check-mesa: partition + LR %s" % ("identical" if ok else "DIFFER"))
    if not ok:
        bad += 1

    # intra_ext_tx：mesa 把 intra0 与 intra1 合成一张，前一组全 0。
    ia = collections.Counter(cdf_groups(source["default_intra_ext_tx0_cdf"])) + \
         collections.Counter(cdf_groups(source["default_intra_ext_tx1_cdf"]))
    ib = collections.Counter(cdf_groups(mesa["default_intra_ext_tx_cdf"]))
    ok = ia == ib
    print("check-mesa: intra_ext_tx %s (%d groups)" %
          ("identical" if ok else "DIFFER", sum(ia.values())))
    if not ok:
        bad += 1

    for name in ("default_inter_ext_tx_cdf", "default_palette_y_color_index_cdf",
                 "default_palette_uv_color_index_cdf"):
        ok = collections.Counter(cdf_groups(source[name])) == \
             collections.Counter(cdf_groups(mesa[name]))
        print("check-mesa: %s %s" % (name, "identical" if ok else "DIFFER"))
        if not ok:
            bad += 1

    # eob_extra：mesa 每个 (q, tx, plane) 的 22 个上下文里，硬件用 3～11。
    gsource = cdf_groups(source["av1_default_eob_extra_cdfs"])
    gmesa = cdf_groups(mesa["av1_default_eob_extra_cdfs"])
    picked = []
    for q in range(4):
        for tx in range(5):
            for plane in range(2):
                base = ((q * 5 + tx) * 2 + plane) * 22
                picked.extend(gmesa[base + 3:base + 12])
    ok = collections.Counter(gsource) == collections.Counter(picked)
    print("check-mesa: eob_extra %s (%d groups)" %
          ("identical" if ok else "DIFFER", len(gsource)))
    if not ok:
        bad += 1

    # MV：主线的 9 张表与 mesa 的 default_nmv_context 逐值比较。
    source_values = []
    for name, suffix, _ in TABLES:
        if suffix.startswith("mv_"):
            source_values.extend(v for v in scalar_values(source[name]) if v)
    mesa_values = mesa_nmv_values(mesa_path)
    ok = collections.Counter(source_values) == collections.Counter(mesa_values)
    print("check-mesa: MV context %s (%d values)" %
          ("identical" if ok else "DIFFER", len(source_values)))
    if not ok:
        bad += 1

    print("check-mesa: %d directly named tables compared" % checked)
    if "default_seg_tree_cdf" in mesa:
        print("check-mesa: mesa default_seg_tree_cdf is not in the hardware "
              "layout (uniform default; the hardware uses the spatial rows)")
    return bad


def main(argv=None):
    parser = argparse.ArgumentParser(description="generate AV1 default CDF data")
    parser.add_argument("--source", required=True,
                        help="rockchip_av1_entropymode.c")
    parser.add_argument("--output", help="generated vcodec_av1_cdf_data.c "
                        "(the declaration header .h is written next to it)")
    parser.add_argument("--check-mpp", help="MPP av1d_entropy.c")
    parser.add_argument("--check-mesa", help="mesa ac_vcn_av1_default.h")
    args = parser.parse_args(argv)
    bad = 0
    if args.check_mpp:
        bad += check_mpp(args.source, args.check_mpp)
    if args.check_mesa:
        bad += check_mesa(args.source, args.check_mesa)
    if args.output:
        generate(args.source, args.output)
    if not args.output and not args.check_mpp and not args.check_mesa:
        parser.error("need --output or a check option")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
