# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT

# 由 WDK 头与 SDK 头生成十张 DDI 表、十二份成员名单与一份视频永久桩名单
# 文档：D12-LOAD-DDI
# （模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
#
# 只读成员名，不解析函数原型：每张表的成员一行一个，取行内最后的标识符；DXGI
# 表写成 "HRESULT ( __stdcall * pfnX ) (参数)" 的形式，取 * 与 ) 之间的标识符。
# 命令队列表的 pfnUnused 与 pfnUnused2 是 void* 占位，仍然列进名单（桩把它们
# 置空，见 d3d12_ddi_stubs.cpp）。
#
# 用法：
#   python -I src/panfrost/d3d12/gen_ddi_members.py --wdk-um <WDK 的 um 目录> \
#       --sdk-um <SDK 的 um 目录>
#   python -I src/panfrost/d3d12/gen_ddi_members.py --check ...   与已提交的文件比对
# 退出码：0 生成成功或文件一致；1 有不一致（--check）；2 输入有错。

import argparse
import os
import re
import sys

# 生成的文件名与脚本同目录。
OUTPUT_NAME = "d3d12_ddi_members.h"

# 十张表、十二份成员名单：宏名前缀、结构名、头文件来源与说明。顺序即
# d3d12_ddi_areas.h 里 struct d3d12_ddi_tables 的成员顺序（DXGI 三版各一个
# 指针，扩展特性表一个指针，视频五张各一个指针）。DXGI 三版的槽位数与大小
# 是前缀关系，但槽 9、16、20 的成员名或原型不同，三版各生成一份名单。视频
# 队列表的解码、处理、编码三种表类型（11、13、22）共用一个结构，只生成一份
# 名单。
TABLES = (
    ("D3D12_DDI_DEVICE_CORE", "D3D12DDI_DEVICE_FUNCS_CORE_0109", "wdk",
     "设备核心表，0109 版"),
    ("D3D12_DDI_COMMAND_LIST", "D3D12DDI_COMMAND_LIST_FUNCS_3D_0108", "wdk",
     "命令列表表，0108 版"),
    ("D3D12_DDI_COMMAND_QUEUE", "D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001", "wdk",
     "命令队列表，0001 版"),
    ("D3D12_DDI_DXGI_1_4", "DXGI1_4_DDI_BASE_FUNCTIONS", "sdk",
     "DXGI 表，1.4 版"),
    ("D3D12_DDI_DXGI_1_5", "DXGI1_5_DDI_BASE_FUNCTIONS", "sdk",
     "DXGI 表，1.5 版"),
    ("D3D12_DDI_DXGI_1_6_1", "DXGI1_6_1_DDI_BASE_FUNCTIONS", "sdk",
     "DXGI 表，1.6.1 版"),
    ("D3D12_DDI_EXTENDED_FEATURES_0096", "D3D12DDI_EXTENDED_FEATURES_FUNCS_0096",
     "wdk", "扩展特性表，0096 版"),
    ("D3D12_DDI_VIDEO_DEVICE", "D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0", "wdk",
     "设备视频表，0082_0 版"),
    ("D3D12_DDI_VIDEO_DECODE_LIST", "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_DECODE_0094",
     "wdk", "视频解码命令列表表，0094 版"),
    ("D3D12_DDI_VIDEO_PROCESS_LIST",
     "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094", "wdk",
     "视频处理命令列表表，0094 版"),
    ("D3D12_DDI_VIDEO_ENCODE_LIST", "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094",
     "wdk", "视频编码命令列表表，0094 版"),
    ("D3D12_DDI_VIDEO_QUEUE", "D3D12DDI_COMMAND_QUEUE_FUNCS_VIDEO_0020", "wdk",
     "视频队列表，0020 版（解码、处理、编码三种表类型共用）"),
)

# 视频表的永久桩名单：运动估计、视频扩展命令与受保护会话的成员，能力一律报
# "不支持"，video 区与以后的包都不装它们，表里保持类型正确的桩。报出的表整
# 表都要填满可调用的函数（[参考: DirectX-Specs/d3d/D3D12_Video_Motion_Estimation.md:74]
# "all function tables must be fully populated"，只在不报某一类队列时才允许
# 整表放 nullptr）。规则按成员名的字样：运动估计
# 三样（MotionEstimator、MotionVector、EstimateMotion）、视频扩展命令
# （ExtensionCommand）与受保护会话（ProtectedResourceSession）。只对上面五张
# 视频表生效（3D 命令列表表也有 pfnSetProtectedResourceSession，但它归命令
# 区，不在本名单）。只输出名单不改各表的成员名单：桩的填法与其余成员相同。
VIDEO_PERMANENT_STUB_TABLES = (
    "D3D12_DDI_VIDEO_DEVICE",
    "D3D12_DDI_VIDEO_DECODE_LIST",
    "D3D12_DDI_VIDEO_PROCESS_LIST",
    "D3D12_DDI_VIDEO_ENCODE_LIST",
)
VIDEO_PERMANENT_STUB_RX = re.compile(
    r"MotionEstimator|MotionVector|EstimateMotion|ExtensionCommand|"
    r"ProtectedResourceSession")

# 新版表清单：除上面十张基表外，还要记录新版表相对基表的三类名单（同型、
# 换型、新增，判法见下面的 new_lists）。每项是（表宏名, 新版结构名, 基表
# 结构名, 说明）；来源都是 WDK 的 d3d12umddi.h。清单为空时生成结果与不放这项
# 时逐行相同。加新版表时在清单里加自己那一版；同一张基表可以有多版新版表。
NEW_VERSION_TABLES = (
    ("D3D12_DDI_DEVICE_CORE_0111", "D3D12DDI_DEVICE_FUNCS_CORE_0111",
     "D3D12DDI_DEVICE_FUNCS_CORE_0109", "设备核心表，0111 版"),
    ("D3D12_DDI_DEVICE_CORE_0112", "D3D12DDI_DEVICE_FUNCS_CORE_0112",
     "D3D12DDI_DEVICE_FUNCS_CORE_0109", "设备核心表，0112 版"),
    ("D3D12_DDI_DEVICE_CORE_0113", "D3D12DDI_DEVICE_FUNCS_CORE_0113",
     "D3D12DDI_DEVICE_FUNCS_CORE_0109", "设备核心表，0113 版"),
    ("D3D12_DDI_DEVICE_CORE_0116", "D3D12DDI_DEVICE_FUNCS_CORE_0116",
     "D3D12DDI_DEVICE_FUNCS_CORE_0109", "设备核心表，0116 版"),
    ("D3D12_DDI_COMMAND_LIST_0114", "D3D12DDI_COMMAND_LIST_FUNCS_3D_0114",
     "D3D12DDI_COMMAND_LIST_FUNCS_3D_0108", "命令列表表，0114 版"),
    ("D3D12_DDI_VIDEO_DEVICE_0110", "D3D12DDI_DEVICE_FUNCS_VIDEO_0110",
     "D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0", "设备视频表，0110 版"),
    ("D3D12_DDI_VIDEO_PROCESS_LIST_0106",
     "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0106",
     "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_PROCESS_0094",
     "视频处理命令列表表，0106 版"),
    ("D3D12_DDI_VIDEO_ENCODE_LIST_0103",
     "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0103",
     "D3D12DDI_COMMAND_LIST_FUNCS_VIDEO_ENCODE_0094",
     "视频编码命令列表表，0103 版"),
)


def read_text(path):
    """按 latin-1 读入：头文件里有非 UTF-8 的注释字节，只匹配 ASCII 标识符。"""
    try:
        with open(path, "rb") as f:
            return f.read().decode("latin-1")
    except OSError as e:
        raise SystemExit("error: cannot read %s: %s" % (path, e))


def struct_body(text, name, path):
    """取 typedef struct NAME { ... } NAME; 的花括号内文字。"""
    pattern = (r"typedef\s+struct\s+" + re.escape(name) + r"\s*\{(.*?)\}\s*"
               + re.escape(name) + r"\s*;")
    m = re.search(pattern, text, re.S)
    if m is None:
        raise SystemExit("error: %s: struct %s not found" % (path, name))
    return m.group(1)


def strip_comments(text):
    """去掉块注释与行尾的 // 注释，保留行结构（换行仍在）。0114 版命令列表表
    的 pfnOmSetAlphaBlendFactor 一行带 "// unused"。"""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def member_rows(body, struct_name, path):
    """逐行取（第一个标识符即函数指针类型名, 成员名）。每行必须以分号结尾，
    否则说明成员跨行，脚本拒绝生成。"""
    rows = []
    names = []
    for raw in strip_comments(body).splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if not line.endswith(";"):
            raise SystemExit(
                "error: %s: %s: member declaration spans lines: %s"
                % (path, struct_name, line))
        # 第一个标识符是 PFND 风格行的函数指针类型名；DXGI 的行是
        # "HRESULT ( __stdcall * pfnX ) (参数)"，第一个标识符只是返回值类型，
        # 新版表清单只收 WDK 的 PFND 风格行，不比较 DXGI 的类型。
        m = re.match(r"[A-Za-z_]\w*", line)
        type_name = m.group(0) if m else ""
        # DXGI 的写法：HRESULT ( __stdcall * pfnX ) (参数);
        m = re.search(r"\*\s*([A-Za-z_]\w*)\s*\)\s*\(", line)
        name = m.group(1) if m else re.findall(r"[A-Za-z_]\w*", line[:-1])[-1]
        if not name.startswith("pfn"):
            raise SystemExit(
                "error: %s: %s: not a member name: %s"
                % (path, struct_name, line))
        if name in names:
            raise SystemExit(
                "error: %s: %s: duplicate member %s"
                % (path, struct_name, name))
        names.append(name)
        rows.append((type_name, name))
    if not rows:
        raise SystemExit("error: %s: %s: no members" % (path, struct_name))
    return rows


def member_names(body, struct_name, path):
    """逐行取成员名。"""
    return [name for _type, name in member_rows(body, struct_name, path)]


def render(wdk_dir, sdk_dir):
    paths = {
        "wdk": os.path.join(wdk_dir, "d3d12umddi.h"),
        "sdk": os.path.join(sdk_dir, "dxgiddi.h"),
    }
    texts = {key: read_text(path) for key, path in paths.items()}

    found = []
    stubs = []
    for macro, struct_name, source, note in TABLES:
        names = member_names(struct_body(texts[source], struct_name,
                                         paths[source]),
                             struct_name, paths[source])
        found.append((macro, struct_name, note, names))
        if macro in VIDEO_PERMANENT_STUB_TABLES:
            for i, name in enumerate(names):
                if VIDEO_PERMANENT_STUB_RX.search(name):
                    stubs.append((macro, name, i))

    # 新版表相对基表的三类名单：同一下标上成员名与函数指针类型名都相同的是
    # 同型；成员名相同而类型名不同的是换型；基表没有这个下标的是新增。清单
    # 为空时下面一行输出也不加。
    new_lists = []
    for macro, struct_name, base_name, note in NEW_VERSION_TABLES:
        rows = member_rows(struct_body(texts["wdk"], struct_name,
                                       paths["wdk"]), struct_name,
                           paths["wdk"])
        base = member_rows(struct_body(texts["wdk"], base_name, paths["wdk"]),
                           base_name, paths["wdk"])
        same = []
        changed = []
        new = []
        for i, (type_name, name) in enumerate(rows):
            if i >= len(base):
                new.append((name, i))
            elif (name == base[i][1] and type_name == base[i][0]):
                same.append((name, i))
            else:
                changed.append((name, i))
        new_lists.append((macro, note, same, changed, new))

    out = []
    w = out.append
    w("/*")
    w(" * Copyright © 2026 Meari")
    w(" * SPDX-License-Identifier: MIT")
    w(" */")
    w("")
    w("/*")
    w(" * 十张 DDI 表、十二份成员名单（DXGI 三版各一份，视频五张各一份）与一份")
    w(" * 视频永久桩名单（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。")
    w(" *")
    w(" * 由脚本生成，不要手改。生成命令（在 mesa 工作树根执行）：")
    w(" *   python -I src/panfrost/d3d12/gen_ddi_members.py \\")
    w(" *       --wdk-um <WDK 的 um 目录> --sdk-um <SDK 的 um 目录>")
    w(" * 校验已提交的文件与生成结果一致：同一命令加 --check。")
    w(" *")
    w(" * 来源（只读成员名，不解析函数原型）：")
    for macro, struct_name, note, names in found:
        w(" *   %-48s %s，%d 项" % (struct_name, note, len(names)))
    w(" *")
    w(" * 每份名单一个 X 宏，每项是\"成员名, 表内序号\"。DXGI 三版的槽位数与大小")
    w(" * 是前缀关系，但槽 9、16、20 的成员名或原型不同，三版各一份名单。命令")
    w(" * 队列表的 pfnUnused 与 pfnUnused2 是 void* 占位（WDK 头里该表的两个")
    w(" * 占位项），仍列在名单里：桩把它们置空，不写日志、不计数。视频队列表的")
    w(" * 解码、处理、编码三种表类型（11、13、22）共用一个结构，一份名单。")
    w(" *")
    w(" * 五张视频表另有一份永久桩名单 D3D12_DDI_VIDEO_PERMANENT_STUBS：运动估计、")
    w(" * 视频扩展命令与受保护会话的 %d 项，能力报\"不支持\"，video 区与以后的" % len(stubs))
    w(" * 包都不装它们，表里保持类型正确的桩。每项是\"表宏名, 成员名\"（无序号，")
    w(" * 表宏名可与 _MEMBERS 拼出该表的名单），按表的次序、表内按成员序号排。")
    w(" */")
    w("")
    w("#ifndef D3D12_DDI_MEMBERS_H")
    w("#define D3D12_DDI_MEMBERS_H")
    for macro, struct_name, note, names in found:
        w("")
        w("#define %s_MEMBERS(X) \\" % macro)
        for i, name in enumerate(names):
            tail = " \\" if i + 1 < len(names) else ""
            w("   X(%s, %d)%s" % (name, i, tail))
        w("")
        w("#define %s_MEMBER_COUNT %d" % (macro, len(names)))
    for macro, note, same, changed, new in new_lists:
        w("")
        w("/* %s：%s。同型、换型、新增三类按同一下标比较（成员名与函数指针" % (macro, note))
        w(" * 类型名都相同是同型；成员名相同而类型名不同是换型；基表没有的下标")
        w(" * 是新增）。换型项由所在模块的入口装：设备核心表与视频表的入口名按")
        w(" * d3d12_ddi_<档>_<成员名> 约定，名单里有而入口没写时编译失败；命令列")
        w(" * 表 0114 版的入口由 d3d12_ddi_bypass.cpp 的函数模板按成员类型生成。 */")
        for suffix, rows in (("SAME", same), ("CHANGED", changed),
                             ("NEW", new)):
            if not rows:
                # 一类名单为空（例如 0114 版没有新增项）时写成一个空的 X 宏：
                # 不带续行符，否则下一行的注释会被并进宏的定义。
                w("#define %s_%s(X)" % (macro, suffix))
                continue
            w("#define %s_%s(X) \\" % (macro, suffix))
            for i, (name, index) in enumerate(rows):
                tail = " \\" if i + 1 < len(rows) else ""
                w("   X(%s, %d)%s" % (name, index, tail))
    w("")
    w("#define D3D12_DDI_VIDEO_PERMANENT_STUBS(X) \\")
    for i, (macro, name, index) in enumerate(stubs):
        tail = " \\" if i + 1 < len(stubs) else ""
        w("   X(%s, %s)%s" % (macro, name, tail))
    w("")
    w("#define D3D12_DDI_VIDEO_PERMANENT_STUB_COUNT %d" % len(stubs))
    w("")
    w("#endif /* D3D12_DDI_MEMBERS_H */")
    w("")
    return "\n".join(out)


def main(argv):
    parser = argparse.ArgumentParser(
        description="Generate the member lists of the D3D12 DDI tables.")
    parser.add_argument("--wdk-um", required=True,
                        help="directory holding d3d12umddi.h")
    parser.add_argument("--sdk-um", required=True,
                        help="directory holding dxgiddi.h")
    parser.add_argument("--check", action="store_true",
                        help="compare with the committed file, do not write")
    parser.add_argument("--output",
                        help="output file (default: next to this script)")
    args = parser.parse_args(argv)

    target = args.output or os.path.join(os.path.dirname(os.path.abspath(
        __file__)), OUTPUT_NAME)
    text = render(args.wdk_um, args.sdk_um)

    if args.check:
        try:
            with open(target, "rb") as f:
                current = f.read().decode("utf-8")
        except OSError as e:
            print("error: cannot read %s: %s" % (target, e))
            return 2
        except UnicodeDecodeError as e:
            print("error: %s is not UTF-8: %s" % (target, e))
            return 2
        # 按行比较：工作树里提交的文件是 CRLF（检出的行尾），生成结果是 LF，
        # 内容逐行相同即通过（--output 仍写 LF）。
        want = text.splitlines()
        have = current.splitlines()
        if want != have:
            # 只报行号：内容可能是中文，控制台的编码不一定能写出来。
            print("error: %s differs from the generated content" % target)
            for i in range(min(len(want), len(have))):
                if want[i] != have[i]:
                    print("first difference at line %d" % (i + 1))
                    break
            else:
                print("line count differs: generated %d, committed %d"
                      % (len(want), len(have)))
            return 1
        print("ok: %s matches the generated content" % target)
        return 0

    try:
        with open(target, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    except OSError as e:
        print("error: cannot write %s: %s" % (target, e))
        return 2
    print("generated %s" % target)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
