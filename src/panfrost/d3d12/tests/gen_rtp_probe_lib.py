# 由 rk3588gpu-win 仓库的探针头文件 d3d12probe_rtp_dxil.h 生成 d3d12_rtp_probe_lib.h。
# 文档：D12-ADV-RT
# 手工运行，不进入构建。
#
# 用法（在 mesa 源码树的根目录）：
#   python -I src\panfrost\d3d12\tests\gen_rtp_probe_lib.py
#       --probe <rk3588gpu-win>\mesa\tests\d3d12probe\d3d12probe_rtp_dxil.h
#       --out src\panfrost\d3d12\tests\d3d12_rtp_probe_lib.h
#
# 探针头里的 d12p_rtp_dxil_rtp_lib 是 dxc -T lib_6_3 写出的 DXBC 容器全文。本脚本
# 逐字节照抄它，核对容器头与部分表，找出 DXIL 部分，打印部分表与 DXIL 程序头，并把
# DXIL 部分数据的偏移与长度写成宏，单测据此核对驱动自己的容器读法取出的位置。运行时
# 经 DDI 交给状态对象的就是这一段（以程序头开头）。容器布局与
# d3d12_shader_code_read_info 读取时相同：32 字节头（FourCC、16 字节摘要、主次版本、
# 总大小、部分数），随后是每个部分的 4 字节偏移；部分头 8 字节（FourCC 与数据
# 大小），其后是数据。程序头 24 字节：程序版本、以双字计的长度、'DXIL'、DXIL 版本、
# 位码偏移（从位码头起算）与位码大小。

import argparse
import re
import struct
import sys


def fail(msg):
    print("gen_rtp_probe_lib: " + msg, file=sys.stderr)
    sys.exit(1)


def read_container(path):
    text = open(path, encoding="utf-8").read()
    m = re.search(r"d12p_rtp_dxil_rtp_lib\[\]\s*=\s*\{(.*?)\};", text, re.S)
    if m is None:
        fail(f"{path}: no d12p_rtp_dxil_rtp_lib array")
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", m.group(1)))


def find_dxil(data):
    if data[:4] != b"DXBC":
        fail(f"the container begins with {data[:4]!r}, not DXBC")
    total, count = struct.unpack_from("<II", data, 24)
    if total != len(data):
        fail(f"container size {total} != array length {len(data)}")
    parts = []
    dxil = None
    for i in range(count):
        off = struct.unpack_from("<I", data, 32 + 4 * i)[0]
        fourcc = data[off:off + 4].decode("ascii", "replace")
        size = struct.unpack_from("<I", data, off + 4)[0]
        if off + 8 + size > total:
            fail(f"part {fourcc} at {off} with {size} bytes exceeds the container")
        parts.append((fourcc, off, size))
        if fourcc == "DXIL" and dxil is None:
            dxil = (off + 8, size)
    if dxil is None:
        fail("the container has no DXIL part")
    return parts, dxil


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--probe", required=True, help="d3d12probe_rtp_dxil.h")
    ap.add_argument("--out", required=True, help="d3d12_rtp_probe_lib.h")
    args = ap.parse_args()

    data = read_container(args.probe)
    parts, (dxil_off, dxil_size) = find_dxil(data)
    ver, dwords, magic, dxil_ver, bc_off, bc_size = struct.unpack_from("<IIIIII", data, dxil_off)
    if magic != 0x4C495844 or dwords * 4 != dxil_size:
        fail(f"the DXIL part is not one program: magic 0x{magic:08x}, {dwords} dwords, "
             f"part {dxil_size} bytes")
    print("container", len(data), "bytes, parts", parts)
    print(f"DXIL part at {dxil_off}, {dxil_size} bytes: program version 0x{ver:08x}, "
          f"{dwords} dwords, DXIL version 0x{dxil_ver:08x}, bitcode offset {bc_off} "
          f"size {bc_size}")

    names = "、".join(name for name, _, _ in parts)
    out = [
        "/*",
        " * Copyright © 2026 Meari",
        " * SPDX-License-Identifier: MIT",
        " */",
        "",
        "/*",
        " * 探针 d3d12probe 的 -rtp 组内嵌的光线追踪库：rk3588gpu-win 仓库",
        " * mesa/tests/d3d12probe/d3d12probe_rtp_dxil.h 的 d12p_rtp_dxil_rtp_lib 逐字节照抄，",
        " * 由 dxc -T lib_6_3 编 mesa/tests/d3d12probe/hlsl/rtp_lib.hlsl 得到，十一个导出。",
        f" * 这是应用交给 API 的 DXBC 容器全文（{len(data)} 字节，{len(parts)} 个部分：{names}）。",
        " *",
        f" * DXIL 部分的数据从第 {dxil_off} 字节起、长 {dxil_size} 字节：程序头 0x{ver:08x}"
        "（种类 6 的库、着色器",
        f" * 模型 6.3），以双字计的长度 {dwords}，DXIL 版本 0x{dxil_ver:08x}，位码 {bc_size} 字节。"
        "运行时经 DDI 交给",
        " * 状态对象的正是这一段（开发板实测：DXIL_LIBRARY 子对象的首个双字 0x00060063）。",
        " * 用例用驱动自己的容器读法（d3d12_shader_code_read_info 与 d3d12_dxil_find_part）",
        " * 从容器里取出这一段作为程序形态的输入，不另存一份。",
        " *",
        " * 本文件由同目录的 gen_rtp_probe_lib.py 生成；探针库重新生成之后，用它重新生成本文件。",
        " */",
        "",
        "#ifndef D3D12_RTP_PROBE_LIB_H",
        "#define D3D12_RTP_PROBE_LIB_H",
        "",
        "/* 容器全文的字节数、DXIL 部分数据的偏移与字节数（用例核对取出的位置）。 */",
        f"#define RTP_PROBE_CONTAINER_BYTES {len(data)}u",
        f"#define RTP_PROBE_DXIL_OFFSET {dxil_off}u",
        f"#define RTP_PROBE_DXIL_BYTES {dxil_size}u",
        "",
        "static const unsigned char rtp_probe_container[RTP_PROBE_CONTAINER_BYTES] = {",
    ]
    for i in range(0, len(data), 16):
        out.append("   " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",")
    out += ["};", "", "#endif /* D3D12_RTP_PROBE_LIB_H */"]
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
