# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT

# 用途：从 WDK 的 d3d10umddi.h 生成 DdiTable26.h。
#
# 读 D3DWDDM2_6DDI_DEVICEFUNCS 的成员表（成员名与 PFN 类型），按 WDK 的
# "Excluding DDI Functions for Deferred Contexts" 与 "Using Context-Local DDI
# Handles" 两页的规则把每个成员分类，输出一张 X 宏表：
#
#   X(<成员名>, <PFN 类型>, <分类>)
#
# 分类：
#   EXCLUDE  延迟上下文表里填 NULL（排除清单里的入口）
#   LOCAL    上下文本地句柄的建立与销毁
#   CMDLIST  命令列表与延迟上下文自身的入口
#   RECORD   延迟上下文录制的入口
#   DEVICE   设备级入口：在延迟上下文上不出现，录制也不该发生（填原因桩）
#
# 生成的 DdiTable26.h 提交进树，构建不运行本脚本；改脚本后要重新运行一次。
# 头里的成员数是延迟上下文表的填写、录制与加锁转发共用的依据，脚本在写出前核对
# 三项，任何一项不符就退出（错误码 2）并不写文件：
#   1. 成员数为 178；
#   2. 分类计数为 EXCLUDE 33、LOCAL 32、CMDLIST 9、RECORD 92、DEVICE 12；
#   3. 成员名序列以 D3D11_1DDI_DEVICEFUNCS 的成员表为前缀（名字逐项相同）。
#
# 用法：python -I gen_ddi_table.py <d3d10umddi.h> <输出路径>
# 文档：D3D-LOAD-D111

import re
import sys

TABLE = "D3DWDDM2_6DDI_DEVICEFUNCS"
PREFIX_TABLE = "D3D11_1DDI_DEVICEFUNCS"

# 排除清单照 dc_table.py：learn "Excluding DDI Functions for Deferred Contexts"
# 的 D3D11_1DDI_DEVICEFUNCS 一段（页面写 fnOpenResource，结构体成员名是
# pfnOpenResource）；页面另写以 pfnCalcPrivate 或 pfnCheck 开头的入口不参与
# （"Functions that start with pfnCalcPrivate or pfnCheck are not leveraged"）。
# pfnResourceMap / pfnResourceUnmap 不排除：延迟上下文要它们（只收 WRITE_DISCARD
# 与 NO_OVERWRITE）。
EXCLUDE_LIST = """
pfnStagingResourceMap pfnStagingResourceUnmap pfnQueryGetData pfnFlush
pfnResourceIsStagingBusy pfnCalcPrivateResourceSize pfnCalcPrivateOpenedResourceSize
pfnOpenResource pfnCalcPrivateShaderResourceViewSize pfnCalcPrivateRenderTargetViewSize
pfnCalcPrivateDepthStencilViewSize pfnCalcPrivateElementLayoutSize
pfnCalcPrivateBlendStateSize pfnCalcPrivateDepthStencilStateSize
pfnCalcPrivateRasterizerStateSize pfnCalcPrivateShaderSize
pfnCalcPrivateGeometryShaderWithStreamOutput pfnCalcPrivateSamplerSize
pfnCalcPrivateQuerySize pfnCheckFormatSupport pfnCheckMultisampleQualityLevels
pfnCheckCounterInfo pfnCheckCounter pfnCheckDeferredContextHandleSizes
pfnCalcDeferredContextHandleSize pfnCalcPrivateDeferredContextSize
pfnCreateDeferredContext pfnCalcPrivateCommandListSize
pfnCalcPrivateTessellationShaderSize pfnCalcPrivateUnorderedAccessViewSize
pfnSetResourceMinLOD pfnCheckDirectFlipSupport pfnCalcPrivateShaderCacheSessionSize
""".split()

# 命令列表与延迟上下文自身的入口，以及设备销毁（它是设备级入口，但在 2.6 表里
# 与命令列表一组：既不是录制，也不是本地句柄）。逐条照 dc_table.py。
CMDLIST_LIST = [
    "pfnDestroyDevice",
    "pfnCommandListExecute",
    "pfnAbandonCommandList",
    "pfnCreateCommandList",
    "pfnDestroyCommandList",
    "pfnRecycleCommandList",
    "pfnRecycleCreateCommandList",
    "pfnRecycleCreateDeferredContext",
    "pfnRecycleDestroyCommandList",
]

# 设备级入口：在延迟上下文上不该出现（设备级的资源布局、扫描输出、调试二进制、
# 硬件保护、着色器缓存会话与资源让出）。填原因桩，不当录制。
DEVICE_LEVEL = [
    "pfnRelocateDeviceFuncs",
    "pfnGetMipPacking",
    "pfnGetResourceLayout",
    "pfnRetrieveShaderComment",
    "pfnAssignDebugBinary",
    "pfnSetHardwareProtection",
    "pfnSetHardwareProtectionState",
    "pfnAcquireResource",
    "pfnReleaseResource",
    "pfnSetShaderCacheSession",
    "pfnQueryScanoutCaps",
    "pfnPrepareScanoutTransformation",
]

KINDS = ["EXCLUDE", "LOCAL", "CMDLIST", "RECORD", "DEVICE"]
EXPECTED_COUNTS = {"EXCLUDE": 33, "LOCAL": 32, "CMDLIST": 9, "RECORD": 92,
                   "DEVICE": 12}
EXPECTED_MEMBERS = 178

MEMBER_RE = re.compile(r"\s*(PFN\w+|VOID\*|void\*)\s+(\w+)\s*;")


def fail(message):
    sys.stderr.write("gen_ddi_table: %s\n" % message)
    sys.exit(2)


def read_lines(path):
    # 头文件是 ASCII 往上的混合编码，注释里有非 ASCII 字符；按替换模式读，只要
    # 成员行与类型名，不保留原文。
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read().splitlines()


def find_table(lines, name):
    starts = [i for i, l in enumerate(lines)
              if l.startswith("typedef struct " + name)]
    if len(starts) != 1:
        fail("%s 的定义有 %d 处，本脚本要求恰好 1 处" % (name, len(starts)))
    end = [i for i in range(starts[0], len(lines))
           if lines[i].startswith("} " + name)]
    if not end:
        fail("%s 的定义没有结束行" % name)
    members = []
    for l in lines[starts[0]:end[0]]:
        m = MEMBER_RE.match(l)
        if m:
            members.append((m.group(1), m.group(2)))
    return members


def find_pfn_typedefs(text):
    # PFN 类型都是函数指针：typedef <返回类型> ( APIENTRY* <名字> )(<参数…>);
    pfn = {}
    for m in re.finditer(
            r"typedef[^;]*?\(\s*(?:APIENTRY|CALLBACK)\s*\*\s*(PFN\w+)\s*\)"
            r"\s*\(([^;]*)\)\s*;", text, re.S):
        pfn[m.group(1)] = m.group(2)
    return pfn


def classify(name):
    if name in DEVICE_LEVEL:
        return "DEVICE"
    if name in CMDLIST_LIST:
        return "CMDLIST"
    if name in EXCLUDE_LIST:
        return "EXCLUDE"
    if name.startswith("pfnCalcPrivate") or name.startswith("pfnCheck"):
        return "EXCLUDE"
    if re.match(r"pfn(Create|Open|Destroy)", name):
        return "LOCAL"
    return "RECORD"


def minor_version(lines):
    for l in lines:
        m = re.match(r"#define D3D11DDI_MINOR_HEADER_VERSION\s+(\d+)", l)
        if m:
            return m.group(1)
    return "?"


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: gen_ddi_table.py <d3d10umddi.h> <output.h>\n")
        sys.exit(1)
    header_path, out_path = sys.argv[1], sys.argv[2]
    lines = read_lines(header_path)
    text = "\n".join(lines)

    table = find_table(lines, TABLE)
    prefix = find_table(lines, PREFIX_TABLE)

    # 核对一：成员数。
    if len(table) != EXPECTED_MEMBERS:
        fail("%s 的成员数是 %d，应为 %d" % (TABLE, len(table), EXPECTED_MEMBERS))

    # 核对二：分类计数。
    kinds = [(n, t, classify(n)) for t, n in table]
    counts = {k: 0 for k in KINDS}
    for _n, _t, k in kinds:
        counts[k] += 1
    if counts != EXPECTED_COUNTS:
        fail("分类计数是 %s，应为 %s"
             % (counts, EXPECTED_COUNTS))

    # 核对三：前缀。2.6 表的前 len(prefix) 项与 11.1 表的成员名逐项相同。
    if len(prefix) >= len(table):
        fail("%s 有 %d 项，不比 %s 的 %d 项短"
             % (PREFIX_TABLE, len(prefix), TABLE, len(table)))
    for i, (_t, name) in enumerate(prefix):
        if table[i][1] != name:
            fail("前缀第 %d 项是 %s，%s 的同一项是 %s"
                 % (i, table[i][1], PREFIX_TABLE, name))

    # 转发按"第一个参数是设备句柄"从参数里取设备；逐项核对 PFN 类型的第一个参数。
    pfns = find_pfn_typedefs(text)
    for t, name in table:
        if t not in pfns:
            fail("%s 的类型 %s 在头里找不到函数指针 typedef" % (name, t))
        first = pfns[t].split(",")[0]
        if "D3D10DDI_HDEVICE" not in first:
            fail("%s 的类型 %s 的第一个参数是 %s，不是 D3D10DDI_HDEVICE"
                 % (name, t, first.strip()))

    out = []
    out.append("/*")
    out.append(" * Copyright © 2026 Meari")
    out.append(" * SPDX-License-Identifier: MIT")
    out.append(" */")
    out.append("")
    out.append("/* 本文件由 src/gallium/frontends/d3d10umd/common/gen_ddi_table.py 生成，")
    out.append(" * 不要手改；改生成规则或换输入头之后重新运行脚本。")
    out.append(" *")
    out.append(" * 生成方法：")
    out.append(" *   python -I gen_ddi_table.py <WDK 的 um/d3d10umddi.h> DdiTable26.h")
    out.append(" * 输入头：d3d10umddi.h（D3D11DDI_MINOR_HEADER_VERSION = %s）的"
               % minor_version(lines))
    out.append(" *   D3DWDDM2_6DDI_DEVICEFUNCS，共 %d 个成员。" % len(table))
    out.append(" *")
    out.append(" * 每个成员一行 X(成员名, PFN 类型, 分类)，次序与结构体相同。分类：")
    out.append(" *   EXCLUDE  延迟上下文表里填 NULL（排除清单里的入口）")
    out.append(" *   LOCAL    上下文本地句柄的建立与销毁")
    out.append(" *   CMDLIST  命令列表与延迟上下文自身的入口")
    out.append(" *   RECORD   延迟上下文的录制入口")
    out.append(" *   DEVICE   设备级入口，延迟上下文上填原因桩")
    out.append(" *")
    out.append(" * 计数：EXCLUDE %d、LOCAL %d、CMDLIST %d、RECORD %d、DEVICE %d。"
               % (counts["EXCLUDE"], counts["LOCAL"], counts["CMDLIST"],
                  counts["RECORD"], counts["DEVICE"]))
    out.append(" * 成员名以 D3D11_1DDI_DEVICEFUNCS 的 %d 项为前缀。" % len(prefix))
    out.append(" * 文档：D11-OPT-DDI2X")
    out.append(" */")
    out.append("")
    out.append("#ifndef D3D10UMD_DDI_TABLE26_H")
    out.append("#define D3D10UMD_DDI_TABLE26_H")
    out.append("")
    out.append("/* 2.6 表的成员表。X 宏由使用者定义（加锁的转发、延迟上下文表的填写"
               "与录制都")
    out.append(" * 展开它）。Pfn 是本驱动实现该入口时用的函数指针类型名，不是"
               "结构体成员的")
    out.append(" * 声明类型（2.6 表的成员类型就是它）。 */")
    out.append("#define D3D10UMD_DDI_TABLE26(X) \\")
    for i, (n, t, k) in enumerate(kinds):
        tail = " \\" if i + 1 < len(kinds) else ""
        out.append("   X(%s, %s, %s)%s" % (n, t, k, tail))
    out.append("")
    out.append("/* 成员数与分类计数：单测与延迟上下文表的填写按它核对。 */")
    out.append("#define D3D10UMD_DDI_TABLE26_MEMBERS %d" % len(kinds))
    for k in KINDS:
        out.append("#define D3D10UMD_DDI_TABLE26_%s %d" % (k, counts[k]))
    out.append("")
    out.append("#endif /* D3D10UMD_DDI_TABLE26_H */")
    out.append("")

    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))

    print("members %d" % len(kinds))
    for k in KINDS:
        print("%-8s %3d" % (k, counts[k]))
    print("prefix %d (D3D11_1DDI_DEVICEFUNCS)" % len(prefix))
    print("written %s" % out_path)


if __name__ == "__main__":
    main()
