# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT

# 由同目录的 HLSL 用 fxc 编出 DXBC 容器，生成 d3d12_dxbc_corpus.h。
# 文档：D12-GSH-DXBC
# 手工运行，不进入构建。
#
# 用法（在 mesa 源码树的根目录）：
#   python -I src\panfrost\d3d12\tests\dxbc\gen_dxbc_corpus.py
#       --fxc <fxc.exe> --out src\panfrost\d3d12\tests\d3d12_dxbc_corpus.h
#
# fxc 取 Windows SDK 10.0.26100.0 的 x64 fxc.exe。fxc 写出的是完整的 DXBC 容器：32 字节头（FourCC、16 字节
# 摘要、主次版本、总大小、部分数），随后是每个部分的 4 字节偏移；部分头
# 8 字节（FourCC 与数据大小），其后是数据。
#
# 语料的 DDI 形式取两样：
# - SHEX 部分的数据：SM 5 的令牌流，第 1 个双字是版本令牌，第 2 个双字是以
#   双字计的长度（含开头的两个双字）。运行时直接传令牌流时给的就是这一段。
# - ISGN/OSGN 部分的条目转成 D3D12DDIARG_SIGNATURE_ENTRY_0012：系统值、寄存器、
#   掩码、流号、分量类型与最小精度。ISGN/OSGN 的元素没有流号与最小精度字段，
#   两者记 0；fxc 10.0.26100.0 对 5.0 与 5.1 的程序都写 ISGN/OSGN（签名元素
#   24 字节，ISG1/OSG1 才是 32 字节）。签名条目的掩码是双字，位 0～3 是着色器
#   声明的分量，位 8～11 是使用掩码（dxbc-spirv 的 SignatureEntry 同一分法）；
#   DDI 的 Mask 只有一个字节（低 4 位是 xyzw），取低字节。
#
# 容器里的 RDEF 与 STAT 部分不进语料；完整容器另存一份，供容器形式的用例取
# 其中 SHEX 部分的令牌流。编完后核对：容器的总大小与文件长度相同；令牌流的
# 版本令牌与长度和目标着色器模型相同；签名条目的个数与各字段符合每份语料的
# 预期值。

import argparse
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

DXBC_MAGIC = b"DXBC"
SHEX_MAGIC = b"SHEX"
SHDR_MAGIC = b"SHDR"
DXBC_HEADER_SIZE = 32
CHUNK_HEADER_SIZE = 8

# 版本令牌：高 16 位种类、位 7:4 主版本、位 3:0 次版本。
PROFILE_VERSIONS = {
    "cs_5_0": 0x00050050,
    "cs_5_1": 0x00050051,
    "vs_5_0": 0x00010050,
    "ps_5_0": 0x00000050,
    "vs_5_1": 0x00010051,
    "gs_5_0": 0x00020050,
    "hs_5_0": 0x00030050,
    "ds_5_0": 0x00040050,
}
PROFILE_KINDS = {
    "cs_5_0": 5,
    "cs_5_1": 5,
    "vs_5_0": 1,
    "ps_5_0": 0,
    "vs_5_1": 1,
    "gs_5_0": 2,
    "hs_5_0": 3,
    "ds_5_0": 4,
}

# D3D10_SB_NAME 的名字（d3dcommon.h；只列语料会出现的，其余写数值）。
SYSTEM_VALUE_NAMES = {
    0: "UNDEFINED",
    1: "SV_Position",
    2: "SV_ClipDistance",
    3: "SV_CullDistance",
    4: "SV_RenderTargetArrayIndex",
    5: "SV_ViewportArrayIndex",
    6: "SV_VertexID",
    7: "SV_PrimitiveID",
    8: "SV_InstanceID",
    9: "SV_IsFrontFace",
    10: "SV_SampleIndex",
    64: "SV_Target",
    65: "SV_Depth",
    66: "SV_Coverage",
    67: "SV_DepthGreaterEqual",
    68: "SV_DepthLessEqual",
    69: "SV_StencilRef",
    70: "SV_InnerCoverage",
}
COMPONENT_TYPE_NAMES = {0: "UNKNOWN", 1: "UINT32", 2: "SINT32", 3: "FLOAT32"}
MIN_PRECISION_NAMES = {0: "DEFAULT", 1: "FLOAT_16", 2: "FLOAT_2_8", 3: "SINT_16",
                       4: "UINT_16"}

# 每份语料的预期签名条目：方向、系统值、寄存器、掩码低字节、分量类型。
# 个数与字段由下面的 check 函数逐项核对，生成后语料变了会在这里报错。
# 寄存器 -1 的条目（oDepth、oMask、oStencilRef 等专有输出）在 OSGN 里
# 记 0xFFFFFFFF（UNDEFINED 系统值，见 design.md 的"查证：像素输出"）。
EXPECTED_SIGNATURES = {
    "cs_5_0": [],
    "cs_5_0_uav_raw": [],
    "cs_5_0_structured": [],
    "cs_5_0_typed": [],
    "cs_5_0_root_constants": [],
    "cs_5_0_root_cbv": [],
    "cs_5_1_space1": [],
    "vs_5_0": [("output", 1, 0, 0xF, 3)],
    "ps_5_0": [("input", 1, 0, 0xF, 3), ("output", 0, 0, 0xF, 3)],
    "vs_5_1": [("output", 1, 0, 0xF, 3)],
    "ps_5_0_interp_linear": [("input", 0, 0, 0xF, 3), ("output", 0, 0, 0xF, 3)],
    "ps_5_0_interp_none": [("input", 0, 0, 0xF, 3), ("output", 0, 0, 0xF, 3)],
    "ps_5_0_interp_centroid": [("input", 0, 0, 0xF, 3), ("output", 0, 0, 0xF, 3)],
    "ps_5_0_interp_noperspective": [("input", 0, 0, 0xF, 3), ("output", 0, 0, 0xF, 3)],
    "ps_5_0_interp_sample": [("input", 0, 0, 0xF, 3), ("output", 0, 0, 0xF, 3)],
    "ps_5_0_depth": [("input", 1, 0, 0xF, 3), ("output", 0, 0xFFFFFFFF, 0x1, 3)],
    "ps_5_0_depth_ge": [("input", 1, 0, 0xF, 3), ("output", 0, 0xFFFFFFFF, 0x1, 3)],
    "ps_5_0_depth_le": [("input", 1, 0, 0xF, 3), ("output", 0, 0xFFFFFFFF, 0x1, 3)],
    "ps_5_0_coverage": [("input", 1, 0, 0xF, 3), ("output", 0, 0xFFFFFFFF, 0x1, 1)],
    "ps_5_0_stencilref": [("input", 1, 0, 0xF, 3), ("output", 0, 0xFFFFFFFF, 0x1, 1)],
    "ps_5_0_earlydepth": [("input", 1, 0, 0xF, 3), ("output", 0, 0, 0xF, 3)],
    "ps_5_0_res": [("input", 1, 0, 0xF, 3), ("output", 0, 0, 0xF, 3)],
    # 图形阶段的语料：常量颜色的像素（没有输入）、输出两个插值量的顶点与只读
    # 其中一项的像素（两侧的签名形状相同，fxc 把两个 float2 打进同一寄存器）。
    "ps_5_0_const": [("output", 0, 0, 0xF, 3)],
    "vs_5_0_interp_two": [("output", 1, 0, 0xF, 3), ("output", 0, 1, 0x3, 3),
                          ("output", 0, 1, 0xC, 3)],
    "ps_5_0_read_one": [("input", 1, 0, 0xF, 3), ("input", 0, 1, 0x3, 3),
                        ("input", 0, 1, 0xC, 3), ("output", 0, 0, 0xF, 3)],
    # 几何阶段：三角形原样输出，输入与输出两组签名的形状相同。
    "gs_5_0": [("input", 1, 0, 0xF, 3), ("input", 0, 1, 0x3, 3),
               ("input", 0, 1, 0xC, 3), ("output", 1, 0, 0xF, 3),
               ("output", 0, 1, 0x3, 3), ("output", 0, 1, 0xC, 3)],
    # 未细分的补丁作几何段输入：签名形状与 gs_5_0 相同。
    "gs_5_0_patch3": [("input", 1, 0, 0xF, 3), ("input", 0, 1, 0x3, 3),
                      ("input", 0, 1, 0xC, 3), ("output", 1, 0, 0xF, 3),
                      ("output", 0, 1, 0x3, 3), ("output", 0, 1, 0xC, 3)],
    # 外壳与域（D12-GTS-TESS）：四边形域、分数偶、顺时针三角。补丁常量一组
    # 8 条（外壳是输出、域是输入）：4 条 SV_TessFactor（寄存器 0～3、掩码 x）、
    # 2 条 SV_InsideTessFactor（寄存器 4～5、掩码 x），fxc 把 USER0 与 USER1
    # 两个用户量塞进寄存器 0 与 1 的 y 分量。fxc 10.0.26100.0 实测。
    "hs_5_0": [("input", 1, 0, 0xF, 3), ("input", 0, 1, 0x3, 3),
               ("output", 1, 0, 0xF, 3), ("output", 0, 1, 0x3, 3),
               ("patch", 11, 0, 0x1, 3), ("patch", 0, 0, 0x2, 3),
               ("patch", 11, 1, 0x1, 3), ("patch", 0, 1, 0x2, 3),
               ("patch", 11, 2, 0x1, 3), ("patch", 11, 3, 0x1, 3),
               ("patch", 12, 4, 0x1, 3), ("patch", 12, 5, 0x1, 3)],
    "ds_5_0": [("input", 1, 0, 0xF, 3), ("input", 0, 1, 0x3, 3),
               ("patch", 11, 0, 0x1, 3), ("patch", 0, 0, 0x2, 3),
               ("patch", 11, 1, 0x1, 3), ("patch", 0, 1, 0x2, 3),
               ("patch", 11, 2, 0x1, 3), ("patch", 11, 3, 0x1, 3),
               ("patch", 12, 4, 0x1, 3), ("patch", 12, 5, 0x1, 3),
               ("output", 1, 0, 0xF, 3), ("output", 0, 1, 0x3, 3),
               ("output", 5, 2, 0x1, 1)],
}


def fail(message):
    print("corpus: " + message, file=sys.stderr)
    sys.exit(1)


def u32(buf, offset):
    return int.from_bytes(buf[offset:offset + 4], "little")


def run_fxc(fxc, profile, hlsl, out_path):
    try:
        result = subprocess.run(
            [str(fxc), "/nologo", "/T", profile, "/E", "main",
             "/Fo", str(out_path), str(hlsl)],
            capture_output=True,
            timeout=60,
        )
    except subprocess.TimeoutExpired:
        fail("fxc timed out")
    if result.returncode != 0:
        err = result.stderr.decode("utf-8", "replace").strip()
        out = result.stdout.decode("utf-8", "replace").strip()
        fail(f"fxc exit {result.returncode}: {err or out}")
    if not out_path.is_file() or out_path.stat().st_size == 0:
        fail(f"fxc did not write {out_path}")
    return result.stdout.decode("utf-8", "replace")


def parts_of(container, name):
    if len(container) < DXBC_HEADER_SIZE or container[:4] != DXBC_MAGIC:
        fail(f"{name}: output is not a DXBC container")
    total = u32(container, 24)
    part_count = u32(container, 28)
    if total != len(container):
        fail(f"{name}: container size {total} != file length {len(container)}")
    parts = []
    for index in range(part_count):
        offset = u32(container, DXBC_HEADER_SIZE + 4 * index)
        if offset > total - CHUNK_HEADER_SIZE:
            fail(f"{name}: part {index} header outside the container")
        fourcc = container[offset:offset + 4]
        size = u32(container, offset + 4)
        if size > total - offset - CHUNK_HEADER_SIZE:
            fail(f"{name}: part {index} data exceeds the container")
        parts.append((fourcc, container[offset + CHUNK_HEADER_SIZE:
                                        offset + CHUNK_HEADER_SIZE + size]))
    return parts


def parse_signature(name, tag, body):
    """ISGN/OSGN（24 字节元素）、ISG1/OSG1/PSG1（32 字节元素）或 OSG5（28 字节
    元素）的条目。返回 (system_value, register, mask, stream, component_type,
    min_precision)。OSG5 是 SM 5.0 几何着色器的流输出签名：元素以流号开头，
    没有最小精度字段（vkd3d-proton 的 dxbc.c shader_parse_signature 同一分法）。"""
    has_stream = tag in (b"ISG1", b"OSG1", b"PSG1", b"OSG5")
    has_precision = tag in (b"ISG1", b"OSG1", b"PSG1")
    if tag == b"OSG5":
        stride = 28
    else:
        stride = 32 if has_stream else 24
    count = u32(body, 0)
    if len(body) < 8 + stride * count:
        fail(f"{name}: {tag} chunk is shorter than {count} entries")
    entries = []
    for index in range(count):
        pos = 8 + stride * index
        stream = u32(body, pos) if has_stream else 0
        base = pos + (4 if has_stream else 0)
        # 元素：名字偏移、语义号、系统值、分量类型、寄存器、掩码，
        # ISG1/OSG1/PSG1 另有最小精度。名字留在部件里，DDI 条目不带名字。
        _name_offset, _semantic_index = u32(body, base), u32(body, base + 4)
        system_value = u32(body, base + 8)
        component_type = u32(body, base + 12)
        register = u32(body, base + 16)
        mask = u32(body, base + 20)
        precision = u32(body, base + 24) if has_precision else 0
        entries.append((system_value, register, mask & 0xFF, stream,
                        component_type, precision))
    return entries


def check_signature(name, direction, entries, expected):
    want_count = sum(1 for item in expected if item[0] == direction)
    if len(entries) != want_count:
        fail(f"{name}: {direction} signature has {len(entries)} entries, "
             f"expected {want_count}")
    for entry, item in zip(entries, [e for e in expected if e[0] == direction]):
        _, system_value, register, mask, component_type = item
        got = entry
        if (got[0], got[1], got[2], got[4]) != (system_value, register, mask,
                                                component_type):
            fail(f"{name}: {direction} entry {got}, expected system value "
                 f"{system_value}, register {register}, mask 0x{mask:x}, "
                 f"component type {component_type}")


def c_ident(name, suffix):
    return "d3d12_dxbc_corpus_" + re.sub(r"[^0-9A-Za-z]+", "_", name) + suffix


def enum_ident(name):
    return "D3D12_DXBC_CORPUS_" + re.sub(r"[^0-9A-Za-z]+", "_", name).upper()


def c_bytes(ident, data):
    lines = [f"static const unsigned char {ident}[] = {{"]
    for offset in range(0, len(data), 16):
        chunk = ", ".join(f"0x{byte:02x}" for byte in data[offset:offset + 16])
        lines.append(f"   {chunk},")
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


def c_entries(ident, entries, direction):
    if not entries:
        return ""
    lines = [f"static const D3D12DDIARG_SIGNATURE_ENTRY_0012 {ident}[] = {{"]
    for system_value, register, mask, stream, component_type, precision in entries:
        sv_name = SYSTEM_VALUE_NAMES.get(system_value, f"name {system_value}")
        ct_name = COMPONENT_TYPE_NAMES.get(component_type,
                                           f"type {component_type}")
        mp_name = MIN_PRECISION_NAMES.get(precision, f"precision {precision}")
        mask_text = "".join("xyzw"[i] for i in range(4) if mask & (1 << i))
        lines.append(f"   /* {sv_name}: register {register}, mask "
                     f"{mask_text or 'none'}, {ct_name}, min precision "
                     f"{mp_name} */")
        lines.append(f"   {{ {system_value}, {register}, 0x{mask:02x}, "
                     f"{stream}, {component_type}, {precision} }},")
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


def c_entry(spec):
    # 签名条目数为 0 时不生成数组，指针写 0（头文件不引入 NULL 的声明）。
    input_ident = (c_ident(spec["name"], "_input")
                   if spec["input"] else "0")
    output_ident = (c_ident(spec["name"], "_output")
                    if spec["output"] else "0")
    patch_ident = (c_ident(spec["name"], "_patch")
                   if spec["patch"] else "0")
    return "\n".join([
        "   {",
        f'      .name = "{spec["name"]}",',
        f'      .kind = {PROFILE_KINDS[spec["profile"]]},',
        f'      .program_version = 0x{spec["program_version"]:08x},',
        f'      .container = {c_ident(spec["name"], "_container")},',
        f'      .container_size = sizeof({c_ident(spec["name"], "_container")}),',
        f'      .token = {c_ident(spec["name"], "_token")},',
        f'      .token_size = sizeof({c_ident(spec["name"], "_token")}),',
        f'      .input_signature = {input_ident},',
        f'      .input_count = {len(spec["input"])},',
        f'      .output_signature = {output_ident},',
        f'      .output_count = {len(spec["output"])},',
        f'      .patch_signature = {patch_ident},',
        f'      .patch_count = {len(spec["patch"])},',
        "   },",
    ])


def emit_header(specs):
    enum_lines = ["enum d3d12_dxbc_corpus_id {"]
    for index, spec in enumerate(specs):
        suffix = " = 0" if index == 0 else ""
        enum_lines.append(f"   {enum_ident(spec['name'])}{suffix},")
    enum_lines.append("   D3D12_DXBC_CORPUS_COUNT")
    enum_lines.append("};")
    parts = [
        "/*",
        " * Copyright © 2026 Meari",
        " * SPDX-License-Identifier: MIT",
        " *",
        " * 单测用的 DXBC 语料（fxc 编出的容器与它的 DDI 形式）。",
        " *",
        " * tests/dxbc/gen_dxbc_corpus.py 从 fxc 的输出取出两样：完整容器，以及",
        " * DDI 形式——SHEX 部分的数据（令牌流，运行时直接传令牌流时的形状）与",
        " * ISGN/OSGN 条目转成的 D3D12DDIARG_SIGNATURE_ENTRY_0012。容器里的",
        " * RDEF 与 STAT 部分不进语料。该脚本手工运行，不进入构建。",
        " *",
        " * 基础四份：cs_5_0 是空计算着色器，两组签名都是 0 项；vs_5_0 与 vs_5_1",
        " * 没有输入、只输出 SV_Position；ps_5_0 输入 SV_Position、输出 SV_Target0",
        " * （fxc 对 SV_Target 记系统值 0 UNDEFINED，目标寄存器由 Register 区分）。",
        " * fxc 10.0.26100.0 对 5.0 与 5.1 都写 ISGN/OSGN。",
        " *",
        " * 像素语料十二份：插值模式 2、1、3、4、6 各一份（TEXCOORD0 输入，修饰符",
        " * 无、nointerpolation、centroid、noperspective、sample）；oDepth、",
        " * oDepthGE、oDepthLE、oMask、oStencilRef 五种专有输出各一份（OSGN 条目",
        " * 系统值 0、寄存器 -1、掩码 x；fxc 规定 oDepthGE/oDepthLE 的 SV_Position",
        " * 输入须带 centroid，插值模式 5）；强制提前深度一份（全局标志位 13）；",
        " * 资源声明一份（CBV b0、SRV t0、采样器 s0）。fxc 10.0.26100.0 实测，",
        " * 取值见 dxbc-container/testing.md。",
        " *",
        " * 计算语料六份：原始 UAV、结构化 SRV、类型化 UAV、根常量、根 CBV 各一份，",
        " * 另加一份 SM 5.1 用资源空间 1（register(u0, space1) 与 register(b0, space1)）。",
        " * 与 tests/dxil 的同名计算语料同形；计算着色器的两组签名都是 0 项。",
        " *",
        " * 图形阶段的语料三份：ps_5_0_const 没有输入、输出常量颜色；",
        " * vs_5_0_interp_two 输出 SV_Position 与两个插值量，ps_5_0_read_one 声明",
        " * 同样三项只读其中一项（两侧的签名形状相同，两个 float2 落在同一寄存器的",
        " * xy 与 zw）。",
        " *",
        " * 几何阶段的语料一份：gs_5_0 把输入的三角形原样输出（maxvertexcount(3)），",
        " * 输入与输出的签名形状都与 vs_5_0_interp_two、ps_5_0_read_one 对位。",
        " * gs_5_0_patch3 排在最后：同一形状，输入换成未细分的 3 控制点补丁",
        " * （InputPatch<VSOut, 3>，dcl_inputprimitive patch3）。",
        " *",
        " * 细分阶段的语料两份（D12-GTS-TESS）：hs_5_0（四边形域、分数偶、顺时针",
        " * 三角、4 进 4 出，含控制点阶段与分叉阶段）与 ds_5_0（四边形域，读两个",
        " * 补丁常量用户量、输出 SV_ViewportArrayIndex）。两份的补丁常量一组 8 条",
        " * （4 条 SV_TessFactor、2 条 SV_InsideTessFactor，USER0 与 USER1 塞在",
        " * 寄存器 0 与 1 的 y 分量），外壳是补丁常量输出、域是补丁常量输入，",
        " * 数组 hs_5_0_patch、ds_5_0_patch 由各自条目的 patch_signature 与",
        " * patch_count 指出（其余阶段两项为 0），单测按条目取用，经着色器对象的",
        " * patch_signature 交给容器合成。",
        " *",
        " * kind 是版本令牌高 16 位的种类：0 像素、1 顶点、2 几何、5 计算。",
        " * 外壳与域是 3 与 4（上面两份）。",
        " * 数组下标与 enum d3d12_dxbc_corpus_id 的取值相同。",
        " * 包含本文件之前须已包含 D3D12DDIARG_SIGNATURE_ENTRY_0012 的声明",
        " * （d3d12_adapter.h）。",
        " * 文档：D12-GSH-DXBC",
        " */",
        "",
        "#ifndef D3D12_DXBC_CORPUS_H",
        "#define D3D12_DXBC_CORPUS_H",
        "",
        "\n".join(enum_lines),
        "",
        "struct d3d12_dxbc_corpus_entry {",
        "   const char *name;",
        "   unsigned kind;",
        "   unsigned program_version;",
        "   const unsigned char *container; /* fxc 编出的完整 DXBC 容器 */",
        "   unsigned container_size;",
        "   const unsigned char *token; /* SHEX 部分的数据（令牌流） */",
        "   unsigned token_size;",
        "   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *input_signature;",
        "   unsigned input_count;",
        "   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *output_signature;",
        "   unsigned output_count;",
        "   /* 补丁常量一组（DDI 的第三组签名）：外壳是输出、域是输入；",
        "    * 其余阶段为 0。 */",
        "   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *patch_signature;",
        "   unsigned patch_count;",
        "};",
        "",
    ]
    for spec in specs:
        parts.append(c_bytes(c_ident(spec["name"], "_container"),
                             spec["container"]))
        parts.append(c_bytes(c_ident(spec["name"], "_token"), spec["token"]))
        for direction in ("input", "output"):
            text = c_entries(c_ident(spec["name"], "_" + direction),
                             spec[direction], direction)
            if text:
                parts.append(text)
    # 细分语料的补丁常量条目（fxc 的 PSG1/PCSG）：数组排在签名数组之后、条目
    # 表之前，条目的 patch_signature 指向它。
    for spec in specs:
        if not spec["patch"]:
            continue
        ident = c_ident(spec["name"], "_patch")
        parts.append(f"/* {spec['name']} 的补丁常量条目：外壳是补丁常量输出，")
        parts.append(" * 域是补丁常量输入（DDI 的第三组签名）。 */")
        parts.append(f"static const unsigned {ident}_count = {len(spec['patch'])};")
        parts.append(c_entries(ident, spec["patch"], "patch"))
    parts.append("static const struct d3d12_dxbc_corpus_entry")
    parts.append("d3d12_dxbc_corpus[D3D12_DXBC_CORPUS_COUNT] = {")
    for spec in specs:
        parts.append(c_entry(spec))
    parts.append("};")
    parts.append("")
    parts.append("#endif /* D3D12_DXBC_CORPUS_H */")
    parts.append("")
    return "\n".join(parts)


def compile_shader(fxc, hlsl_dir, spec, work):
    name = spec["name"]
    hlsl = hlsl_dir / f"{name}.hlsl"
    if not hlsl.is_file():
        fail(f"missing {hlsl}")
    out = work / f"{name}.dxc"
    run_fxc(fxc, spec["profile"], hlsl, out)
    container = out.read_bytes()
    parts = parts_of(container, name)

    code = None
    for tag in (SHEX_MAGIC, SHDR_MAGIC):
        found = [body for fourcc, body in parts if fourcc == tag]
        if found:
            code = found[0]
            break
    if code is None:
        fail(f"{name}: container has no SHEX or SHDR part")
    version = u32(code, 0)
    dwords = u32(code, 4)
    if version != PROFILE_VERSIONS[spec["profile"]]:
        fail(f"{name}: token version 0x{version:08x}, expected "
             f"0x{PROFILE_VERSIONS[spec['profile']]:08x}")
    if dwords * 4 != len(code):
        fail(f"{name}: token length {dwords} dwords does not fill the "
             f"{len(code)}-byte part")

    input_entries = []
    output_entries = []
    patch_entries = []
    for tag, body in parts:
        if tag in (b"ISGN", b"ISG1"):
            input_entries = parse_signature(name, tag, body)
        elif tag in (b"OSGN", b"OSG1", b"OSG5"):
            output_entries = parse_signature(name, tag, body)
        elif tag in (b"PCSG", b"PSG1"):
            # 补丁常量一组：外壳是补丁常量的输出，域是补丁常量的输入。
            patch_entries = parse_signature(name, tag, body)
    check_signature(name, "input", input_entries, EXPECTED_SIGNATURES[name])
    check_signature(name, "output", output_entries, EXPECTED_SIGNATURES[name])
    check_signature(name, "patch", patch_entries, EXPECTED_SIGNATURES[name])

    spec["program_version"] = version
    spec["container"] = container
    spec["token"] = code
    spec["input"] = input_entries
    spec["output"] = output_entries
    spec["patch"] = patch_entries
    return spec


def main():
    parser = argparse.ArgumentParser(
        description="Generate d3d12_dxbc_corpus.h from HLSL with fxc.")
    parser.add_argument("--fxc", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    if not args.fxc.is_file():
        fail(f"fxc not found: {args.fxc}")
    if not args.out.parent.is_dir():
        fail(f"output directory does not exist: {args.out.parent}")
    hlsl_dir = Path(__file__).resolve().parent
    specs = [
        {"name": "cs_5_0", "profile": "cs_5_0"},
        {"name": "vs_5_0", "profile": "vs_5_0"},
        {"name": "ps_5_0", "profile": "ps_5_0"},
        {"name": "vs_5_1", "profile": "vs_5_1"},
        # 像素语料：插值模式 2、1、3、4、6 各一份（d3d10TokenizedProgramFormat.hpp
        # 的 D3D10_SB_INTERPOLATION_MODE，变体键的五种插值），加上三种深度输出、
        # oMask、oStencilRef、强制提前深度与资源声明各一份。
        {"name": "ps_5_0_interp_linear", "profile": "ps_5_0"},
        {"name": "ps_5_0_interp_none", "profile": "ps_5_0"},
        {"name": "ps_5_0_interp_centroid", "profile": "ps_5_0"},
        {"name": "ps_5_0_interp_noperspective", "profile": "ps_5_0"},
        {"name": "ps_5_0_interp_sample", "profile": "ps_5_0"},
        {"name": "ps_5_0_depth", "profile": "ps_5_0"},
        {"name": "ps_5_0_depth_ge", "profile": "ps_5_0"},
        {"name": "ps_5_0_depth_le", "profile": "ps_5_0"},
        {"name": "ps_5_0_coverage", "profile": "ps_5_0"},
        {"name": "ps_5_0_stencilref", "profile": "ps_5_0"},
        {"name": "ps_5_0_earlydepth", "profile": "ps_5_0"},
        {"name": "ps_5_0_res", "profile": "ps_5_0"},
        # 计算语料六份：原始 UAV、结构化 SRV、类型化 UAV、根常量、根 CBV，
        # 另加一份 SM 5.1 用资源空间 1。与 tests/dxil 的同名计算语料同形，
        # 配对的根签名由单测给。既有语料的下标不变，这六项排在末尾。
        {"name": "cs_5_0_uav_raw", "profile": "cs_5_0"},
        {"name": "cs_5_0_structured", "profile": "cs_5_0"},
        {"name": "cs_5_0_typed", "profile": "cs_5_0"},
        {"name": "cs_5_0_root_constants", "profile": "cs_5_0"},
        {"name": "cs_5_0_root_cbv", "profile": "cs_5_0"},
        {"name": "cs_5_1_space1", "profile": "cs_5_1"},
        # 图形阶段的语料三份：常量颜色的像素（没有输入）、输出两个插值量的
        # 顶点、声明两项只读一项的像素。既有的下标不变，这三项排在末尾。
        {"name": "ps_5_0_const", "profile": "ps_5_0"},
        {"name": "vs_5_0_interp_two", "profile": "vs_5_0"},
        {"name": "ps_5_0_read_one", "profile": "ps_5_0"},
        # 几何阶段的语料一份：三角形原样输出，输入与输出两组签名的形状相同。
        {"name": "gs_5_0", "profile": "gs_5_0"},
        # 细分阶段的语料两份（D12-GTS-TESS）：四边形域、分数偶、顺时针三角的
        # 外壳与域。外壳的控制点阶段重排控制点、补丁常量函数逐个读控制点
        # （fxc 因此写出控制点阶段与分叉阶段；fxc 10.0.26100.0 对七种补丁常量
        # 写法都只写分叉阶段，不写合并阶段）。补丁常量除因子外有两个用户量
        # （USER0、USER1），配对的域段把它们读出来并输出 SV_ViewportArrayIndex。
        # 既有的下标不变，这两项排在末尾。
        {"name": "hs_5_0", "profile": "hs_5_0"},
        {"name": "ds_5_0", "profile": "ds_5_0"},
        # 未细分的补丁作几何段输入的一份：gs_5_0 的形状，输入换成 3 控制点的补丁。
        # 既有的下标不变，排在末尾。
        {"name": "gs_5_0_patch3", "profile": "gs_5_0"},
    ]
    with tempfile.TemporaryDirectory(prefix="dxbc-corpus-") as temp:
        work = Path(temp)
        for spec in specs:
            compile_shader(args.fxc, hlsl_dir, spec, work)
    args.out.write_text(emit_header(specs), encoding="utf-8", newline="\n")
    print(f"corpus ok: {len(specs)} entries")
    for spec in specs:
        print(f"  {spec['name']}: container {len(spec['container'])} bytes, "
              f"token {len(spec['token'])} bytes (version "
              f"0x{spec['program_version']:08x}), in {len(spec['input'])} "
              f"out {len(spec['output'])} patch {len(spec['patch'])}")


if __name__ == "__main__":
    main()
