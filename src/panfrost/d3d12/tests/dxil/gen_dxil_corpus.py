# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT

# 由同目录的 HLSL 与开发板实测的十六进制文本生成 d3d12_dxil_corpus.h。
# 文档：D12-DXIL-CONT
# 手工运行，不进入构建。
#
# 用法（在 mesa 源码树的根目录）：
#   python -I src\panfrost\d3d12\tests\dxil\gen_dxil_corpus.py
#       --dxc <dxc.exe> --board-hex <cs1.hex> --out src\panfrost\d3d12\tests\d3d12_dxil_corpus.h
# cs1.hex 是开发板实测的内部计算着色器（848 字节），每行 16 字节、行首是 8 位
# 十六进制偏移。
#
# 语料用两个 dxc 生成，按程序版本分开：6.0～6.8 的条目用 Windows SDK
# 10.0.26100.0 的 dxc（Windows Kits 10\bin\10.0.26100.0\x64\dxc.exe，1.8.2502.11），
# 6.9 的条目用 Vulkan SDK 1.4.363.0 的 dxc（1.9.0.5512，--dxc69 给出）并加
# -enable-16bit-types（用到最小精度类型的条目；lib_6_9 的 SER 语料没有这类类型，
# 因此不带这一项）。两个编译器对同一份程序写出的字节不同（cs_empty 从 888 变
# 892 字节），因此 6.9 的条目只能用后者、其余条目只能用前者；换用会让已有条目的
# 字节全部改动，已有语料的下标与单测期望随之失效。缺 --dxc69 时 6.9 的条目跳过
# 编译，沿用输出头文件里已有的同名条目。
#
# dxc 写出的是 DXBC 容器。运行时传入驱动的是其中 DXIL 部分的数据，
# 从程序头开始。容器布局与 d3d12_shader_code_read_info 读取时相同：
# 32 字节头（FourCC、16 字节摘要、主次版本、总大小、部分数），随后是
# 每个部分的 4 字节偏移；部分头 8 字节（FourCC 与数据大小），其后是数据。
#
# 计算着色器在常量缓冲或只读结构化缓冲的加载结果没有写入 UAV 时，dxc 不在
# 程序里保留该项资源。因此这类着色器把结果写入 register(u0, space0) 的原始
# UAV。图形着色器按图形阶段的形状编：顶点着色器没有输入、只输出 SV_Position；
# 像素着色器输出 SV_Target0，带资源的几份分别读常量缓冲、纹理、UAV 与采样器；
# 几何着色器按输入的图元取顶点（三角形取三个、点取一个），输出三角形或三角形
# 带。编完后用 dxc -dumpbin 核对工作组（计算）、输入输出分量数、输入输出图元、
# 资源个数、波操作与 64 位运算。着色器模型 6.1 的重心坐标五份另核对签名条目数
# 与输入输出分量数。

import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

DXBC_MAGIC = b"DXBC"
DXIL_MAGIC = b"DXIL"
BITCODE_MAGIC = b"BC\xC0\xDE"
DXBC_HEADER_SIZE = 32
DXIL_PROGRAM_HEADER_SIZE = 24
BITCODE_HEADER_OFFSET = 8
CS_6_0 = 0x00050060
VS_6_0 = 0x00010060
VS_6_1 = 0x00010061
PS_6_0 = 0x00000060
PS_6_1 = 0x00000061
PS_6_5 = 0x00000065
GS_6_0 = 0x00020060
CS_6_2 = 0x00050062
CS_6_4 = 0x00050064
CS_6_5 = 0x00050065
CS_6_6 = 0x00050066
CS_6_7 = 0x00050067
CS_6_8 = 0x00050068
CS_6_9 = 0x00050069
LIB_6_9 = 0x00060069
HS_6_0 = 0x00030060
DS_6_0 = 0x00040060
VS_6_8 = 0x00010068
PS_6_7 = 0x00000067
VS_6_2 = 0x00010062
PS_6_2 = 0x00000062
MS_6_5 = 0x000D0065
AS_6_5 = 0x000E0065
PROFILE_VERSIONS = {
    "cs_6_0": CS_6_0,
    "vs_6_0": VS_6_0,
    "vs_6_1": VS_6_1,
    "ps_6_0": PS_6_0,
    "ps_6_1": PS_6_1,
    "ps_6_5": PS_6_5,
    "gs_6_0": GS_6_0,
    "cs_6_2": CS_6_2,
    "cs_6_4": CS_6_4,
    "cs_6_5": CS_6_5,
    "cs_6_6": CS_6_6,
    "cs_6_7": CS_6_7,
    "cs_6_8": CS_6_8,
    "cs_6_9": CS_6_9,
    "lib_6_9": LIB_6_9,
    "ps_6_7": PS_6_7,
    "vs_6_8": VS_6_8,
    "hs_6_0": HS_6_0,
    "ds_6_0": DS_6_0,
    "vs_6_2": VS_6_2,
    "ps_6_2": PS_6_2,
    "ms_6_5": MS_6_5,
    "as_6_5": AS_6_5,
}
# 程序版本高 16 位的种类：0 像素、1 顶点、2 几何、3 外壳、4 域、5 计算、13 网格、
# 14 放大。
PROFILE_KINDS = {
    "cs_6_0": 5,
    "vs_6_0": 1,
    "vs_6_1": 1,
    "ps_6_0": 0,
    "ps_6_1": 0,
    "ps_6_5": 0,
    "gs_6_0": 2,
    "cs_6_2": 5,
    "cs_6_4": 5,
    "cs_6_5": 5,
    "cs_6_6": 5,
    "cs_6_7": 5,
    "cs_6_8": 5,
    "cs_6_9": 5,
    "lib_6_9": 6,
    "ps_6_7": 0,
    "vs_6_8": 1,
    "hs_6_0": 3,
    "ds_6_0": 4,
    "vs_6_2": 1,
    "ps_6_2": 0,
    "ms_6_5": 13,
    "as_6_5": 14,
}
BOARD_BYTES = 848

COUNT_KEYS = (
    "srv",
    "srv_structured",
    "uav_raw",
    "uav_structured",
    "uav_typed",
    "cbv",
    "sampler",
    "unbounded",
    "uav_counter",
)

# 波操作与四元组操作在 DXIL 里的调用名。wave 一项的取值决定程序里必须出现哪些：
#   0 一项都没有；1 四项齐全（cs_wave 一类，波操作与四元组混写）；
#   2 波操作三项（WaveActiveOp、WavePrefixOp、WaveReadLaneAt），不含 QuadOp；
#   3 四元组两项（QuadOp 与 QuadReadLaneAt），不含波操作。
WAVE_MARKERS = (
    "dx.op.waveActiveOp",
    "dx.op.wavePrefixOp",
    "dx.op.waveReadLaneAt",
    "dx.op.quadOp",
)
WAVE_ONLY_MARKERS = (
    "dx.op.waveActiveOp",
    "dx.op.wavePrefixOp",
    "dx.op.waveReadLaneAt",
)
QUAD_MARKERS = (
    "dx.op.quadOp",
    "dx.op.quadReadLaneAt",
)
MARKERS_BY_WAVE = {
    0: (),
    1: WAVE_MARKERS,
    2: WAVE_ONLY_MARKERS,
    3: QUAD_MARKERS,
}
ALL_WAVE_MARKERS = WAVE_MARKERS + ("dx.op.quadReadLaneAt",)

# 图形阶段波操作的语料用到的 dumpbin 标记：wave 一项给出元组时，元组里的每一项都
# 必须出现。dumpbin 在每条 dx.op 调用后注释运算名，WavePrefixCountBits 与
# WaveActiveCountBits 分别发 wavePrefixOp 与 waveAllOp（操作码 136 与 135），按
# 注释里的运算名区分。
WAVE_ACTIVE_OP = "dx.op.waveActiveOp"
WAVE_PREFIX_BIT_COUNT = "WavePrefixBitCount(value)"
WAVE_READ_LANE_FIRST = "dx.op.waveReadLaneFirst"
WAVE_ALL_BIT_COUNT = "WaveAllBitCount(value)"

I64_OPS = ("add", "sub", "mul", "shl", "lshr", "ashr")

# atomic64 一项的取值与必须出现的 64 位原子：1 是两种都要（原始缓冲上的
# sm6_int64_atomic），"binop" 只要运算类原子，"cmpxchg" 只要比较交换。
ATOMIC64_MARKERS = {
    1: ("dx.op.atomicBinOp.i64", "dx.op.atomicCompareExchange.i64"),
    "binop": ("dx.op.atomicBinOp.i64",),
    "cmpxchg": ("dx.op.atomicCompareExchange.i64",),
}

# 类型化资源（类型化缓冲与纹理）上用了 64 位原子时 dumpbin 的着色器标志行。
# DXIL 里这类资源的分量类型仍写 u32（Resource Bindings 的 Format 一栏）。
TYPED_ATOMIC64_FLAG = "64-bit Atomics on Typed Resources"


def fail(message):
    print("corpus: " + message, file=sys.stderr)
    sys.exit(1)


def u32(buf, offset):
    return int.from_bytes(buf[offset:offset + 4], "little")


def shader(name, workgroup, profile="cs_6_0", signature=None, tess=None,
           args=(), entry="main", file=None, source_text=None, **counts):
    unknown = set(counts) - set(COUNT_KEYS) - {"wave", "int64", "atomic64",
                                               "typed_atomic64", "gs"}
    if unknown:
        fail("unknown count fields: " + ", ".join(sorted(unknown)))
    atomic64 = counts.get("atomic64", 0)
    if atomic64 and atomic64 not in ATOMIC64_MARKERS:
        fail(f"{name}: unknown atomic64 kind {atomic64!r}")
    if profile not in PROFILE_VERSIONS:
        fail(f"{name}: unknown profile {profile}")
    wave = counts.get("wave", 0)
    if not isinstance(wave, tuple) and wave not in MARKERS_BY_WAVE:
        fail(f"{name}: unknown wave marker set {counts.get('wave')}")
    gs = counts.get("gs")
    if (profile.startswith("gs_")) != (gs is not None):
        fail(f"{name}: the gs primitive pair does not match the profile")
    if gs is not None and (len(gs) != 2 or not all(isinstance(v, str) for v in gs)):
        fail(f"{name}: gs takes the input and output primitive names")
    # 细分段的 PSV 核对项：外壳是 (输入控制点数, 输出控制点数, 域, 输出图元)，
    # 域段是 (输入控制点数, None, None, None)。域与划分不进 PSV（域段的
    # dumpbin 不打印 Domain，划分 dumpbin 一律不打印），由单测从译出的
    # SPIR-V 执行模式核对。
    if (profile.startswith(("hs_", "ds_"))) != (tess is not None):
        fail(f"{name}: the tess PSV tuple does not match the profile")
    if tess is not None and len(tess) != 4:
        fail(f"{name}: tess takes input cps, output cps, domain and primitive")
    row = {key: counts.get(key, 0) for key in COUNT_KEYS}
    return {
        "name": name,
        "profile": profile,
        "workgroup": workgroup,
        "signature": signature,
        "tess": tess,
        "counts": row,
        "wave": counts.get("wave", 0),
        "int64": counts.get("int64", 0),
        "atomic64": atomic64,
        "typed_atomic64": counts.get("typed_atomic64", 0),
        "gs": gs,
        "entry": entry,
        "file": file,
        "source_text": source_text,
        "args": list(args),
    }


# 资源个数是程序里保留的绑定，不是根签名的参数种类。
# 图形着色器的工作组三维取 0：它们没有工作组。
SHADERS = [
    shader("cs_empty", (1, 1, 1)),
    shader("cs_root_uav_raw", (1, 1, 1), uav_raw=1),
    shader("cs_root_cbv", (1, 1, 1), cbv=1, uav_raw=1),
    shader("cs_root_constants", (1, 1, 1), cbv=1, uav_raw=1),
    shader("cs_table_structured", (1, 1, 1), srv_structured=1, uav_raw=1),
    shader("cs_table_raw", (1, 1, 1), uav_raw=1),
    shader("cs_table_typed", (1, 1, 1), uav_typed=1),
    shader("cs_table_unbounded", (1, 1, 1),
           srv_structured=1, uav_raw=1, unbounded=1),
    shader("cs_counter", (1, 1, 1), uav_structured=1, uav_counter=1),
    shader("cs_limits", (1024, 1, 1), uav_raw=1),
    shader("cs_wave", (8, 8, 1), uav_raw=1, wave=1),
    shader("cs_int64", (1, 1, 1), uav_raw=1, int64=1),
    shader("cs_static_sample", (1, 1, 1), srv=1, sampler=1, uav_raw=1),
    shader("gfx_vs_position", (0, 0, 0), profile="vs_6_0", signature=(0, 4)),
    shader("gfx_vs_cbv", (0, 0, 0), profile="vs_6_0", signature=(0, 4), cbv=1),
    shader("gfx_vs_uav", (0, 0, 0), profile="vs_6_0", signature=(0, 4),
           uav_raw=1),
    shader("gfx_ps_constant", (0, 0, 0), profile="ps_6_0", signature=(0, 4)),
    shader("gfx_ps_cbv", (0, 0, 0), profile="ps_6_0", signature=(0, 4), cbv=1),
    shader("gfx_ps_srv", (0, 0, 0), profile="ps_6_0", signature=(0, 4), srv=1),
    shader("gfx_ps_uav", (0, 0, 0), profile="ps_6_0", signature=(0, 4), uav_typed=1),
    shader("gfx_ps_sampler", (0, 0, 0), profile="ps_6_0", signature=(0, 4),
           srv=1, sampler=1),
    shader("gfx_ps_samplelevel", (0, 0, 0), profile="ps_6_0", signature=(0, 4),
           srv=1, sampler=1),
    shader("gfx_ps_samplebias", (0, 0, 0), profile="ps_6_0", signature=(0, 4),
           srv=1, sampler=1),
    shader("gfx_ps_samplegrad", (0, 0, 0), profile="ps_6_0", signature=(0, 4),
           srv=1, sampler=1),
    shader("gfx_ps_coverage", (0, 0, 0), profile="ps_6_0", signature=(0, 4)),
    shader("gfx_vs_interp_two", (0, 0, 0), profile="vs_6_0", signature=(0, 8)),
    shader("gfx_ps_read_one", (0, 0, 0), profile="ps_6_0", signature=(8, 4)),
    shader("gfx_ps_read_three", (0, 0, 0), profile="ps_6_0", signature=(10, 4)),
    shader("gfx_vs_clip", (0, 0, 0), profile="vs_6_0", signature=(0, 6)),
    shader("gfx_vs_interp_modes", (0, 0, 0), profile="vs_6_0", signature=(0, 22)),
    shader("gfx_ps_interp_modes", (0, 0, 0), profile="ps_6_0", signature=(22, 4)),
    # 像素系统值的语料（D12-GSH-PSSV）：放行的系统值各一份，SV_Coverage 的
    # 输入侧经 dx.op.coverage 取（签名元数据里没有名字），拒绝的两份像素输入
    # 在输入签名里。SV_InnerCoverage 与 SV_CullPrimitive 的像素输入被 dxc 丢弃
    # （签名元数据里没有名字），SV_Barycentrics、SV_ShadingRate 与 SV_ViewID
    # 要 SM 6.1 以上才编得出：三者进不了本语料，拒绝表在单测里按名字逐项核对。
    shader("gfx_ps_depth", (0, 0, 0), profile="ps_6_0", signature=(0, 4)),
    shader("gfx_ps_depth_ge", (0, 0, 0), profile="ps_6_0", signature=(0, 4)),
    shader("gfx_ps_depth_le", (0, 0, 0), profile="ps_6_0", signature=(0, 4)),
    shader("gfx_ps_coverage_in", (0, 0, 0), profile="ps_6_0", signature=(0, 4)),
    shader("gfx_ps_sampleindex", (0, 0, 0), profile="ps_6_0", signature=(0, 4)),
    shader("gfx_ps_stencilref", (0, 0, 0), profile="ps_6_0", signature=(0, 4)),
    shader("gfx_ps_earlydepth", (0, 0, 0), profile="ps_6_0", signature=(4, 4)),
    shader("gfx_ps_dualsrc", (0, 0, 0), profile="ps_6_0", signature=(4, 8)),
    shader("gfx_ps_discard", (0, 0, 0), profile="ps_6_0", signature=(0, 4)),
    shader("gfx_ps_rtai", (0, 0, 0), profile="ps_6_0", signature=(1, 4)),
    shader("gfx_ps_vai", (0, 0, 0), profile="ps_6_0", signature=(1, 4)),
    # 读裁剪距离的像素着色器：像素输入的 SV_ClipDistance 按 D3D 合法，仍然翻译。
    shader("gfx_ps_clip", (0, 0, 0), profile="ps_6_0", signature=(5, 4)),
    # 着色器模型 6.1～6.6 的语法：波内建函数（6.5）、原生 16 位类型（6.2，要按
    # -enable-16bit-types 编）、8 位点积（6.4）、64 位原子、[WaveSize]（6.6）。
    # 全部是计算着色器，结果写进原始 UAV。
    shader("sm6_wave_match", (8, 8, 1), profile="cs_6_5", uav_raw=1),
    shader("sm6_wave_multiprefix", (8, 8, 1), profile="cs_6_5", uav_raw=1),
    shader("sm6_fp16", (1, 1, 1), profile="cs_6_2", uav_raw=1,
           args=("-enable-16bit-types",)),
    shader("sm6_dot4add", (1, 1, 1), profile="cs_6_4", uav_raw=1),
    shader("sm6_int64_atomic", (1, 1, 1), profile="cs_6_6", uav_raw=1,
           atomic64=1),
    shader("sm6_wavesize16", (16, 1, 1), profile="cs_6_6", uav_raw=1),
    shader("sm6_wavesize32", (32, 1, 1), profile="cs_6_6", uav_raw=1),
    # 几何着色器的语料三份（D12-GTS-GEOM）：三角形原样输出、点扩成四边形、
    # 写 SV_ViewportArrayIndex。签名的两个数是输入与输出的分量数（dumpbin 的
    # "Number of inputs" 与 "outputs per stream" 第 0 项），gs 是输入与输出图元。
    shader("gfx_gs_passthrough", (0, 0, 0), profile="gs_6_0",
           signature=(8, 8), gs=("triangle", "triangle")),
    shader("gfx_gs_point_quad", (0, 0, 0), profile="gs_6_0",
           signature=(4, 6), gs=("point", "triangle")),
    shader("gfx_gs_viewport", (0, 0, 0), profile="gs_6_0",
           signature=(6, 9), gs=("triangle", "triangle")),
    # 顶点段写视口数组下标与渲染目标数组下标的语料：输出 SV_Position 与一个
    # 下标，不读顶点缓冲（下标取 SV_VertexID / 3），输入一项、输出五项。
    shader("gfx_vs_viewport", (0, 0, 0), profile="vs_6_0", signature=(1, 5)),
    shader("gfx_vs_layer", (0, 0, 0), profile="vs_6_0", signature=(1, 5)),
]

# 细分阶段的语料（D12-GTS-TESS，hs_6_0 与 ds_6_0）：外壳按域、划分与输出拓扑
# 各一份，每份的补丁常量除细分因子外都有两个用户量（USER0、USER1），配对的
# 域段把两个用户量读出来并输出 SV_ViewportArrayIndex。tess 是 PSV 的核对项
# （输入控制点数、输出控制点数、域与输出图元；域段没有输出图元与 PSV 的
# Domain 行）。signature 对细分段按签名条目的行数核对（dumpbin 的
# SigInputElements / SigOutputElements）。gfx_vs_patch 与各份外壳的控制点
# 输入对位。这几份排在 cs1（开发板实测）之后：既有的下标不变，只追加。
# dxc 拒绝 [outputcontrolpoints(0)]（"number of control points 0 is outside
# the valid range of [1..32]"），输出 0 个控制点的一份不进语料。
TESS_SHADERS = [
    shader("gfx_vs_patch", (0, 0, 0), profile="vs_6_0", signature=(0, 6)),
    shader("gfx_hs_tri_integer_cw", (0, 0, 0), profile="hs_6_0",
           signature=(2, 2), tess=(3, 3, "tri", "triangle_cw")),
    shader("gfx_ds_tri_integer_cw", (0, 0, 0), profile="ds_6_0",
           signature=(2, 3), tess=(3, None, None, None)),
    shader("gfx_hs_quad_fodd_ccw", (0, 0, 0), profile="hs_6_0",
           signature=(2, 2), tess=(4, 4, "quad", "triangle_ccw")),
    shader("gfx_ds_quad_fodd_ccw", (0, 0, 0), profile="ds_6_0",
           signature=(2, 3), tess=(4, None, None, None)),
    shader("gfx_hs_iso_feven_line", (0, 0, 0), profile="hs_6_0",
           signature=(2, 2), tess=(2, 2, "isoline", "line")),
    shader("gfx_ds_iso_feven_line", (0, 0, 0), profile="ds_6_0",
           signature=(2, 3), tess=(2, None, None, None)),
    shader("gfx_hs_tri_pow2_point", (0, 0, 0), profile="hs_6_0",
           signature=(2, 1), tess=(3, 1, "tri", "point")),
    shader("gfx_ds_tri_pow2_point", (0, 0, 0), profile="ds_6_0",
           signature=(1, 2), tess=(1, None, None, None)),
    shader("gfx_hs_cp32", (0, 0, 0), profile="hs_6_0",
           signature=(2, 2), tess=(32, 32, "quad", "triangle_cw")),
    shader("gfx_ds_cp32", (0, 0, 0), profile="ds_6_0",
           signature=(2, 3), tess=(32, None, None, None)),
    shader("gfx_hs_patch_consts", (0, 0, 0), profile="hs_6_0",
           signature=(2, 3), tess=(3, 3, "tri", "triangle_cw")),
    shader("gfx_ds_patch_consts", (0, 0, 0), profile="ds_6_0",
           signature=(3, 3), tess=(3, None, None, None)),
]

# 视图实例化的语料（vs_6_1，读 SV_ViewID）：gfx_vs_layer_viewid 在 gfx_vs_layer 的
# 形状上读视图号，gfx_vs_viewid 只读视图号、不写层号。这两份排在运行时转出的外壳
# 之后：既有的下标不变，只追加。
VINST_SHADERS = [
    shader("gfx_vs_layer_viewid", (0, 0, 0), profile="vs_6_1", signature=(1, 5)),
    shader("gfx_vs_viewid", (0, 0, 0), profile="vs_6_1", signature=(0, 4)),
]

# 未细分的补丁作几何段输入的语料（gs_6_0，InputPatch<VSOut, 3>）：
# gfx_gs_patch3 在 gfx_gs_passthrough 的形状上把输入换成 3 控制点的补丁，dumpbin
# 的输入图元是 patch3。排在视图实例化的两份之后：既有的下标不变，只追加。
PATCH_GS_SHADERS = [
    shader("gfx_gs_patch3", (0, 0, 0), profile="gs_6_0",
           signature=(8, 8), gs=("patch3", "triangle")),
]

# 着色器模型 6.6 的语料五份（cs_6_6）：一维与二维工作组的计算导数（二维的一份
# 8x8 工作组，同时用计算 LOD 与隐式 LOD 的采样）、线程数不是 4 的倍数的求导
# （-Vd 关掉 DXC 对工作组的形状校验才编得出，翻译库按假导数处理）、打包与解包
# （六个函数）、IsHelperLane。结果都写进 u0 的结构化缓冲。
SM66_SHADERS = [
    shader("sm66_deriv_1d", (64, 1, 1), profile="cs_6_6", uav_structured=1),
    shader("sm66_deriv_2d", (8, 8, 1), profile="cs_6_6", srv=1, sampler=1,
           uav_structured=1),
    shader("sm66_deriv_odd", (3, 1, 1), profile="cs_6_6", uav_structured=1,
           args=("-Vd",)),
    shader("sm66_pack", (64, 1, 1), profile="cs_6_6", uav_structured=1),
    shader("sm66_helper_cs", (64, 1, 1), profile="cs_6_6", uav_structured=1),
]

# 着色器模型 6.7 的语料四份：QuadAny 与 QuadAll（计算）、带
# [WaveOpsIncludeHelperLanes] 的像素段（WaveActiveCountBits、IsHelperLane 与
# QuadAny；输入是 SV_Position 的四个分量，输出 SV_Target 的两个分量）、高级纹理
# 操作（GatherRaw、SampleCmpLevel 与变量偏移的 Load）、多重采样纹理的 UAV 写。
# 这一版 DXC 对多重采样纹理做 InterlockedAdd 在汇编时崩溃（llvm::cast 参数类型
# 不符），原子操作因此放在结构化缓冲 u1 上，同一份语料仍覆盖多重采样 UAV 的写。
SM67_SHADERS = [
    shader("sm67_quad_vote", (64, 1, 1), profile="cs_6_7", uav_structured=1),
    shader("sm67_helper_ps", (0, 0, 0), profile="ps_6_7", signature=(4, 2)),
    shader("sm67_texops", (8, 8, 1), profile="cs_6_7", cbv=1, sampler=2, srv=2,
           uav_structured=1),
    shader("sm67_msaa_uav", (8, 8, 1), profile="cs_6_7", uav_typed=1,
           uav_structured=1),
]

# 着色器模型 6.8 的语料两份：扩展的比较采样（SampleCmpGrad 与 SampleCmpBias，
# 计算）、起点顶点号与起点实例号（顶点；SV_VertexID 是输入签名的一项，输出是
# SV_Position 与一个 uint2）。
SM68_SHADERS = [
    shader("sm68_cmp", (8, 8, 1), profile="cs_6_8", sampler=1, srv=1,
           uav_structured=1),
    shader("sm68_start_vs", (0, 0, 0), profile="vs_6_8", signature=(1, 6)),
]

# 扩展比较采样在二维数组、立方体、偏移与 Clamp 参数上的变体（cs_6_8，四份写
# 在同一份 cs_cmp_ext.hlsl 里，入口名与条目名相同）：sm68_cmp_array 在
# Texture2DArray 上用 SampleCmpGrad 与 SampleCmpBias，sm68_cmp_cube 在
# TextureCube 上用同两条（立方体的梯度由 Panfrost 在 NIR 上降成显式 LOD），
# sm68_cmp_offset 在 Texture2D 上用常量偏移与按 b0 常量缓冲的变量偏移，
# sm68_cmp_clamp 带 Clamp 参数（翻译后声明 SPIR-V 能力 MinLod）。前三个的
# srv 个数都是 1（数组与立方体在 dumpbin 的 Dim 上仍是 srv），偏移的一份另计
# 一个 cbv。四份排在最后：既有的下标不变，只追加。
SM68_EXT_SHADERS = [
    shader("sm68_cmp_array", (8, 8, 1), profile="cs_6_8", srv=1, sampler=1,
           uav_structured=1, entry="sm68_cmp_array", file="cs_cmp_ext"),
    shader("sm68_cmp_cube", (8, 8, 1), profile="cs_6_8", srv=1, sampler=1,
           uav_structured=1, entry="sm68_cmp_cube", file="cs_cmp_ext"),
    shader("sm68_cmp_offset", (8, 8, 1), profile="cs_6_8", srv=1, sampler=1,
           uav_structured=1, cbv=1, entry="sm68_cmp_offset", file="cs_cmp_ext"),
    shader("sm68_cmp_clamp", (8, 8, 1), profile="cs_6_8", srv=1, sampler=1,
           uav_structured=1, entry="sm68_cmp_clamp", file="cs_cmp_ext"),
]

# 高级纹理操作的变体六份（cs_6_7，写在同一份 cs_texops_ext.hlsl 里，入口名与
# 条目名相同）：sm67_gather_raw16 与 sm67_gather_raw64 是 16 位与 64 位元素的原始
# gather（前者要 -enable-16bit-types 与 -DSM67_TEXOPS_16BIT，后者由翻译库拆成两次
# gather 再拼回 64 位），sm67_cmp_level_cube 与 sm67_cmp_level_array 是立方体与二维
# 数组的 SampleCmpLevel（显式 LOD 1.5），sm67_offset_3d 与 sm67_offset_array 是三维
# 纹理 Load 与二维数组 SampleLevel 的可编程偏移（偏移取 b0 的常量缓冲，两份另计
# 一个 cbv），sm67_int_sample_sint 是有符号整数纹理的采样（采样器在根签名里给整数
# 边框色，码流里没有边框色）。六份的 SRV 与 UAV 个数都是 1，除两份偏移以外各计
# 一个采样器。排在扩展比较采样的四份之后：既有的下标不变，只追加。
SM67_TEXOPS_EXT_SHADERS = [
    shader("sm67_gather_raw16", (8, 8, 1), profile="cs_6_7", srv=1, sampler=1,
           uav_structured=1, entry="sm67_gather_raw16", file="cs_texops_ext",
           args=("-enable-16bit-types", "-DSM67_TEXOPS_16BIT")),
    shader("sm67_gather_raw64", (8, 8, 1), profile="cs_6_7", srv=1, sampler=1,
           uav_structured=1, int64=2, entry="sm67_gather_raw64",
           file="cs_texops_ext"),
    shader("sm67_cmp_level_cube", (8, 8, 1), profile="cs_6_7", srv=1, sampler=1,
           uav_structured=1, entry="sm67_cmp_level_cube", file="cs_texops_ext"),
    shader("sm67_cmp_level_array", (8, 8, 1), profile="cs_6_7", srv=1, sampler=1,
           uav_structured=1, entry="sm67_cmp_level_array",
           file="cs_texops_ext"),
    shader("sm67_offset_3d", (8, 8, 1), profile="cs_6_7", srv=1, uav_structured=1,
           cbv=1, entry="sm67_offset_3d", file="cs_texops_ext"),
    shader("sm67_offset_array", (8, 8, 1), profile="cs_6_7", srv=1, sampler=1,
           uav_structured=1, cbv=1, entry="sm67_offset_array",
           file="cs_texops_ext"),
    shader("sm67_int_sample_sint", (8, 8, 1), profile="cs_6_7", srv=1, sampler=1,
           uav_structured=1, entry="sm67_int_sample_sint",
           file="cs_texops_ext"),
]

# 着色器模型 6.6 动态资源的语料四份（cs_6_6，工作组 16×1×1）：资源经
# ResourceDescriptorHeap 与 SamplerDescriptorHeap 取。这几份的资源只经
# dx.op.createHandleFromHeap 声明，dumpbin 的 Resource Bindings 表是空的，
# 四项资源个数都是 0；资源个数由翻译一侧的回调计数，在单测里核对。
SM66_HEAP_SHADERS = [
    shader("sm66_heap_srv_uav", (16, 1, 1), profile="cs_6_6"),
    shader("sm66_heap_cbv_typed", (16, 1, 1), profile="cs_6_6"),
    shader("sm66_heap_sampler", (16, 1, 1), profile="cs_6_6"),
    shader("sm66_heap_counter", (16, 1, 1), profile="cs_6_6"),
]

# 着色器模型 6.9 的语料三份（cs_6_9，工作组 16×1×1，三个程序版本 0x00050069，
# 只能用 Vulkan SDK 1.4.363.0 的 dxc 编并加 -enable-16bit-types）：
#   sm69_isspecial_f16：从 t0 读一个 half，isnan、isinf、isfinite、isnormal 四位
#     写进 u0 的一个 uint（dxc 发 dx.op.isSpecialFloat.f16，操作码 8～11）；
#   sm69_vec4_native：四分量原生向量经 dx.op.rawBufferVectorLoad.v4f32 读入，乘 2
#     加 1 后经 rawBufferVectorStore 写出（SPIR-V 是普通的四分量向量）；
#   sm69_long_vector8：八分量长向量同样进出，SPIR-V 声明能力 5425 与
#     SPV_EXT_long_vector，本驱动在 PanVK 一侧拒绝。
# 三份都从 t0 的 ByteAddressBuffer 读、写 u0 的 RWByteAddressBuffer。排在
# 动态资源的四份之后：既有的下标不变，只追加。
SM69_SHADERS = [
    shader("sm69_isspecial_f16", (16, 1, 1), profile="cs_6_9", srv=1, uav_raw=1,
           args=("-enable-16bit-types",)),
    shader("sm69_vec4_native", (16, 1, 1), profile="cs_6_9", srv=1, uav_raw=1,
           args=("-enable-16bit-types",)),
    shader("sm69_long_vector8", (16, 1, 1), profile="cs_6_9", srv=1, uav_raw=1,
           args=("-enable-16bit-types",)),
]

# 采样器反馈的语料两份（ps_6_5 与 cs_6_5）：反馈纹理在 DXIL 里是 UAV 的一种
# （dumpbin 的 Format 是 invalid、Dim 是 fbtex2d 或 fbtex2darray），翻译库把它
# 译成声明 Int64ImageEXT 的 R64ui 存储图像。像素的一份用 WriteSamplerFeedback
# 写 MinMip 的反馈纹理（坐标取自 TEXCOORD0，采样同一个纹理与采样器）；计算的
# 一份用 WriteSamplerFeedbackLevel 写 MipRegionUsed 的反馈纹理数组（层号与 mip
# 级别取自线程号，工作组 8×8×1）。两份都读一个 t0 的纹理与一个 s0 的采样器，
# 反馈纹理是 u0 的 UAV。排在最后：既有的下标不变，只追加。
FB_SHADERS = [
    shader("ps_feedback", (0, 0, 0), profile="ps_6_5", signature=(2, 4),
           srv=1, sampler=1, uav_typed=1),
    shader("cs_feedback_level", (8, 8, 1), profile="cs_6_5",
           srv=1, sampler=1, uav_typed=1),
]

# 类型化资源上 64 位原子的语料五份（cs_6_6，工作组 16×1×1）：D3D12 规定这类资源
# 的格式是 R32G32_UINT，HLSL 类型是 uint64_t。sm66_typed_i64_tex2d、_tex2darray、
# _tex3d 与 _buf 分别在 RWTexture2D、RWTexture2DArray、RWTexture3D 与 RWBuffer 上
# 做 InterlockedAdd、InterlockedMax、InterlockedOr 与 InterlockedXor（目标下标
# t % 16，按下标除以 4 选运算）；sm66_typed_i64_cmpxchg 在 RWTexture2D 上做
# InterlockedCompareExchange，原值写进 u1 的原始缓冲。dumpbin 里这几项 UAV 的
# 分量类型是 u32，着色器标志有 "64-bit Atomics on Typed Resources"。排在最后：
# 既有的下标不变，只追加。
TYPED_I64_SHADERS = [
    shader("sm66_typed_i64_tex2d", (16, 1, 1), profile="cs_6_6", uav_typed=1,
           atomic64="binop", typed_atomic64=1),
    shader("sm66_typed_i64_tex2darray", (16, 1, 1), profile="cs_6_6",
           uav_typed=1, atomic64="binop", typed_atomic64=1),
    shader("sm66_typed_i64_tex3d", (16, 1, 1), profile="cs_6_6", uav_typed=1,
           atomic64="binop", typed_atomic64=1),
    shader("sm66_typed_i64_buf", (16, 1, 1), profile="cs_6_6", uav_typed=1,
           atomic64="binop", typed_atomic64=1),
    shader("sm66_typed_i64_cmpxchg", (16, 1, 1), profile="cs_6_6", uav_typed=1,
           uav_raw=1, atomic64="cmpxchg", typed_atomic64=1),
]

# 16 位运算的语料六份，用于统计 16 位降低前后的编译产出：
#   fp16_vs_min16 与 fp16_ps_min16（vs_6_0、ps_6_0）：min16float4 的 COLOR0 从顶点
#     段写到像素段，像素段采样 Texture2D<min16float4>、乘加后写 min16float4 的目标；
#   fp16_vs_half 与 fp16_ps_half（vs_6_2、ps_6_2，按 -enable-16bit-types 编）：同样的
#     结构，类型是 float16_t4；
#   fp16_cs_packed（cs_6_2，同上）：结构化缓冲里 float16_t4 与 float16_t2 的乘加与
#     min、max，工作组 16×1×1；
#   fp16_ps_image（ps_6_2，同上）：RWTexture2D<float16_t4> 的读改写，输入与
#     gfx_vs_position 的输出对位。
# 顶点段的输入是 SV_VertexID（1 个分量），输出是 SV_Position、COLOR0 与 TEXCOORD0
# （10 个分量）。排在最后：既有的下标不变，只追加。
FP16_SHADERS = [
    shader("fp16_vs_min16", (0, 0, 0), profile="vs_6_0", signature=(1, 10)),
    shader("fp16_ps_min16", (0, 0, 0), profile="ps_6_0", signature=(10, 4),
           srv=1, sampler=1),
    shader("fp16_vs_half", (0, 0, 0), profile="vs_6_2", signature=(1, 10),
           args=("-enable-16bit-types",)),
    shader("fp16_ps_half", (0, 0, 0), profile="ps_6_2", signature=(10, 4),
           srv=1, sampler=1, args=("-enable-16bit-types",)),
    shader("fp16_cs_packed", (16, 1, 1), profile="cs_6_2", srv_structured=1,
           uav_structured=1, args=("-enable-16bit-types",)),
    shader("fp16_ps_image", (0, 0, 0), profile="ps_6_2", signature=(4, 4),
           uav_typed=1, args=("-enable-16bit-types",)),
]

# 图形阶段波操作的语料五份（*_6_0，只用 6.0 的波内建函数），用于在真后端编出顶点、
# 外壳、域与几何段里的子组运算：
#   sm60_wave_vs：输入 SV_VertexID，WaveActiveSum、WavePrefixCountBits(true) 与
#     WaveReadLaneFirst 写进 TEXCOORD0 的三个分量；
#   sm60_wave_vs_uav：同上，另把三个值按顶点号写进 u0 的 RWByteAddressBuffer；
#   sm60_wave_hs：gfx_hs_tri_integer_cw 的形状，控制点段把 WaveActiveCountBits(true)
#     加进 TEXCOORD0；
#   sm60_wave_ds：gfx_ds_tri_integer_cw 的形状，WaveActiveMax(SV_PrimitiveID) 写进
#     TEXCOORD1（取代 SV_ViewportArrayIndex）；
#   sm60_wave_gs：gfx_gs_passthrough 的形状，WaveActiveSum(SV_PrimitiveID) 写进每个
#     发出顶点的 TEXCOORD2。
# 顶点段的签名是分量数（输入 1、输出 7），细分段是签名条目的行数，几何段是输入与
# 输出的分量数。排在最后：既有的下标不变，只追加。
GFX_WAVE_SHADERS = [
    shader("sm60_wave_vs", (0, 0, 0), profile="vs_6_0", signature=(1, 7),
           wave=(WAVE_ACTIVE_OP, WAVE_PREFIX_BIT_COUNT, WAVE_READ_LANE_FIRST)),
    shader("sm60_wave_hs", (0, 0, 0), profile="hs_6_0", signature=(2, 2),
           tess=(3, 3, "tri", "triangle_cw"), wave=(WAVE_ALL_BIT_COUNT,)),
    shader("sm60_wave_ds", (0, 0, 0), profile="ds_6_0", signature=(2, 3),
           tess=(3, None, None, None), wave=(WAVE_ACTIVE_OP,)),
    shader("sm60_wave_gs", (0, 0, 0), profile="gs_6_0", signature=(8, 9),
           gs=("triangle", "triangle"), wave=(WAVE_ACTIVE_OP,)),
    shader("sm60_wave_vs_uav", (0, 0, 0), profile="vs_6_0", signature=(1, 7),
           uav_raw=1,
           wave=(WAVE_ACTIVE_OP, WAVE_PREFIX_BIT_COUNT, WAVE_READ_LANE_FIRST)),
]

# 着色器缓存两段配对的语料三份：gfx_ps_uv_linear 与 gfx_ps_uv_noperspective
# （ps_6_0）只读 TEXCOORD0（2 个分量，在寄存器 1），输入签名逐项相同，只差插值方式
# （缺省与 noperspective），输入是 SV_Position 与 TEXCOORD0（6 个分量），输出
# SV_Target0；gfx_vs_uv_vertexid（vs_6_0）输入 SV_VertexID（1 个分量），输出随
# 顶点号变化的 SV_Position 与 TEXCOORD0（6 个分量），位置的 w 不是常量。
# 排在最后：既有的下标不变，只追加。
PAIR_SHADERS = [
    shader("gfx_ps_uv_linear", (0, 0, 0), profile="ps_6_0", signature=(6, 4)),
    shader("gfx_ps_uv_noperspective", (0, 0, 0), profile="ps_6_0",
           signature=(6, 4)),
    shader("gfx_vs_uv_vertexid", (0, 0, 0), profile="vs_6_0", signature=(1, 6)),
]

# 16 位 varying 配对的语料四份：
#   fp16_ps_float（ps_6_0）：与 fp16_ps_min16 的输入签名逐项对位（10 个分量），
#     COLOR0 是 float4，纹理与渲染目标也是 float4。同一个 fp16_vs_min16 分别与它和
#     fp16_ps_min16 一起编，顶点段的 COLOR0 一次按 32 位写、一次按 16 位写；
#   fp16_vs_min16_uv（vs_6_0）与 fp16_ps_min16_uv（ps_6_0）：一对，签名都是
#     SV_Position、min16float4 的 COLOR0、min16float2 的 TEXCOORD0、min16float4 的
#     COLOR1（dumpbin 记 16 个分量：TEXCOORD0 之后还有一行，它的一行按 4 个分量
#     计）；像素段把 TEXCOORD0 当采样坐标、按 noperspective 插值读 COLOR1；
#   fp16_gs_min16（gs_6_0）：原样转发三角形，输入输出都与 fp16_vs_min16 的输出对位
#     （10 个分量）。
# 排在最后：既有的下标不变，只追加。
VARY16_SHADERS = [
    shader("fp16_ps_float", (0, 0, 0), profile="ps_6_0", signature=(10, 4),
           srv=1, sampler=1),
    shader("fp16_vs_min16_uv", (0, 0, 0), profile="vs_6_0", signature=(1, 16)),
    shader("fp16_ps_min16_uv", (0, 0, 0), profile="ps_6_0", signature=(16, 4),
           srv=1, sampler=1),
    shader("fp16_gs_min16", (0, 0, 0), profile="gs_6_0", signature=(10, 10),
           gs=("triangle", "triangle")),
]

# 波操作与四元组操作的全集语料五份，五份写在同一份 cs_wave_ops.hlsl，入口名各
# 取自己的名字：32 位、16 位、64 位元素类型的波操作（cs_6_5），32 位与 16 位
# 一组、64 位一组的四元组操作（cs_6_6）。16 位的三种元素类型（uint16_t、
# int16_t、half）只在按 -enable-16bit-types 编时认得出，用到它们的两个入口
# （sm6_wave_ops16 与 sm6_quad_ops）由 -DSM6_WAVE_16BIT 把关，只有这两份加
# -enable-16bit-types 与该宏；同一份源文件里其余三份按不带这个选项编，编出的
# 字节与不带宏时相同。位运算的内建只有 32 位与 64 位的无符号重载，16 位一组
# 里的位运算按加宽后的 uint 做。
# 结果都写进 register(u0, space0) 的原始 UAV：结果不被写出时 dxc 会把这项内建
# 函数删掉。排在最后：既有的下标不变，只追加。
WAVE_SHADERS = [
    shader("sm6_wave_ops32", (8, 8, 1), profile="cs_6_5", uav_raw=1,
           entry="sm6_wave_ops32", file="cs_wave_ops", wave=2),
    shader("sm6_wave_ops16", (8, 8, 1), profile="cs_6_5", uav_raw=1,
           entry="sm6_wave_ops16", file="cs_wave_ops", wave=2,
           args=("-enable-16bit-types", "-DSM6_WAVE_16BIT")),
    shader("sm6_wave_ops64", (8, 8, 1), profile="cs_6_5", uav_raw=1, int64=2,
           entry="sm6_wave_ops64", file="cs_wave_ops", wave=2),
    shader("sm6_quad_ops", (8, 8, 1), profile="cs_6_6", uav_raw=1,
           entry="sm6_quad_ops", file="cs_wave_ops", wave=3,
           args=("-enable-16bit-types", "-DSM6_WAVE_16BIT")),
    shader("sm6_quad_ops64", (8, 8, 1), profile="cs_6_6", uav_raw=1, int64=2,
           entry="sm6_quad_ops64", file="cs_wave_ops", wave=3),
]

# 重心坐标的语料五份（ps_6_1 与配对的 vs_6_1，写在同一份 gfx_ps_bary.hlsl 里，
# 入口名与条目名相同）：sm61_bary_ps 读透视与线性两个 SV_Barycentrics 并按
# GetAttributeAtVertex 读三次平直属性（形状同 vkd3d-proton 的
# ps_barycentrics.ps_6_1.hlsl），sm61_bary_np_ps 只读线性的屏幕空间重心坐标，
# sm61_bary_centroid_ps 与 sm61_bary_sample_ps 分别带 centroid 与 sample 修饰
# （一个像素着色器最多声明两个 SV_Barycentrics，一个透视与一个线性，因此两种
# 插值方式各占一份），sm61_bary_vs 写三个属性与位置，与四个像素入口的输入对位。
# 像素入口都没有资源；sm61_bary_ps 的输入是位置与三个属性（dumpbin 按每项
# 四个分量计，共 16）加两个重心坐标（六个分量，SigInputElements 因此是 6），
# 其余像素入口的输入是 0。顶点入口的输入是 SV_VertexID 一分量，输出是四个
# 向量（位置与三个属性），dumpbin 的 Number of outputs 是 16。五份排在最后：
# 既有的下标不变，只追加。
BARY_SHADERS = [
    shader("sm61_bary_ps", (0, 0, 0), profile="ps_6_1", signature=(16, 4),
           entry="sm61_bary_ps", file="gfx_ps_bary"),
    shader("sm61_bary_np_ps", (0, 0, 0), profile="ps_6_1", signature=(0, 4),
           entry="sm61_bary_np_ps", file="gfx_ps_bary"),
    shader("sm61_bary_centroid_ps", (0, 0, 0), profile="ps_6_1",
           signature=(0, 4), entry="sm61_bary_centroid_ps",
           file="gfx_ps_bary"),
    shader("sm61_bary_sample_ps", (0, 0, 0), profile="ps_6_1",
           signature=(0, 4), entry="sm61_bary_sample_ps", file="gfx_ps_bary"),
    shader("sm61_bary_vs", (0, 0, 0), profile="vs_6_1", signature=(1, 16),
           entry="sm61_bary_vs", file="gfx_ps_bary"),
]

# 网格与放大段的语料六份（ms_6_5、as_6_5 与配对的 ps_6_5）：
#   ms_tri：4 个线程，4 个顶点 2 个三角形，每顶点写 SV_Position 与 COLOR0（顶点
#     输出 8 个分量，图元输出 0）；
#   ms_prim：同样的形状，顶点只写 SV_Position（4 个分量），每图元写
#     SV_PrimitiveID、SV_CullPrimitive 与 PRIMCOLOR0（dumpbin 记 8 个分量）；
#   as_basic：1 个线程，4 字节 payload，DispatchMesh(2, 1, 1)；
#   ms_payload：3 个线程，读 payload，输出 1 个三角形（顶点输出 8 个分量）；
#   ps_mesh_color：读 COLOR0（输入 8 个分量）；
#   ps_mesh_prim：读 PRIMCOLOR0 与 SV_PrimitiveID（输入 9 个分量）。
# 网格段的 signature 是 (顶点输出分量数, 图元输出分量数)。六份都没有资源。
# 排在最后：既有的下标不变，只追加。
MESH_SHADERS = [
    shader("ms_tri", (4, 1, 1), profile="ms_6_5", signature=(8, 0)),
    shader("ms_prim", (4, 1, 1), profile="ms_6_5", signature=(4, 8)),
    shader("as_basic", (1, 1, 1), profile="as_6_5"),
    shader("ms_payload", (3, 1, 1), profile="ms_6_5", signature=(8, 0)),
    shader("ps_mesh_color", (0, 0, 0), profile="ps_6_5", signature=(8, 4)),
    shader("ps_mesh_prim", (0, 0, 0), profile="ps_6_5", signature=(9, 4)),
]

# 着色器执行重排（SER）的语料一份（lib_6_9，三个入口：光线生成 ser_rgen、未命中
# ser_miss 与最近命中 ser_chit）：光线生成里用命中对象的遍历（HitObject::TraceRay）、
# 重排提示（MaybeReorderThread）与执行（HitObject::Invoke），另各用一处 MakeMiss、
# MakeNop、FromRayQuery、GetShaderTableIndex 与 LoadLocalRootTableConstant；两个
# 命中着色器写载荷，调用才不会被 dxc 删掉。绑定点与探针库同形：加速结构在根 SRV
# t2，记录缓冲在描述符表的 u0。三个入口都写进载荷或记录缓冲，库因此保留它们。
#
# 源码写在本文件的 SER_LIB_HLSL 里，不另放 .hlsl：语料目录的 .hlsl 一份对一份
# 条目，这一份是库的源码，内联在脚本里。要挪成独立文件时把那段
# 文本原样存成 ser_lib.hlsl、把这里的 source_text 换成 file="ser_lib" 即可。
#
# 只有 Vulkan SDK 1.4.363.0 的 dxc 1.9.0.5512 能编（lib_6_9 与 dx::HitObject 都在
# 这一档），排在最后：既有的下标不变，只追加。
SER_LIB_HLSL = """\
RaytracingAccelerationStructure Scene : register(t2, space0);
RWByteAddressBuffer Out : register(u0, space0);

struct [raypayload] SerPayload {
   uint rec[8] : read(caller) : write(caller, closesthit, miss);
   uint depth : read(caller) : write(caller, closesthit, miss);
};

struct SerAttr {
   float2 bary;
};

[shader("raygeneration")]
void ser_rgen()
{
   SerPayload payload = (SerPayload)0;
   RayDesc ray;
   ray.Origin = float3(0.0, 0.0, 0.0);
   ray.TMin = 0.001;
   ray.Direction = float3(0.0, 0.0, 1.0);
   ray.TMax = 1000.0;

   dx::HitObject hit = dx::HitObject::TraceRay(Scene, RAY_FLAG_NONE, 0xff, 0, 1, 0, ray, payload);
   dx::MaybeReorderThread(hit);
   uint index = hit.GetShaderTableIndex();
   dx::HitObject::Invoke(hit, payload);

   dx::HitObject miss = dx::HitObject::MakeMiss(RAY_FLAG_NONE, 1, ray);
   dx::HitObject::Invoke(miss, payload);

   dx::HitObject nop = dx::HitObject::MakeNop();
   dx::HitObject::Invoke(nop, payload);

   RayQuery<RAY_FLAG_NONE> query;
   query.TraceRayInline(Scene, RAY_FLAG_NONE, 0xff, ray);
   query.Proceed();
   dx::HitObject from_query = dx::HitObject::FromRayQuery(query);
   dx::HitObject::Invoke(from_query, payload);

   uint constant = hit.LoadLocalRootTableConstant(0);

   Out.Store(0, index);
   Out.Store(4, constant);
   Out.Store(8, payload.rec[0]);
   Out.Store(12, payload.depth);
}

[shader("miss")]
void ser_miss(inout SerPayload payload)
{
   payload.rec[0] = 1;
}

[shader("closesthit")]
void ser_chit(inout SerPayload payload, in SerAttr attr)
{
   payload.rec[1] = 2;
}
"""

# 库语料在 dumpbin 里必须出现的 DXIL 操作：命中对象的五条构造与执行各一处，
# 另加重排提示、着色器表下标与局部根表常量。dxc 把 GetShaderTableIndex 编成
# HitObject_StateScalar.i32（操作码 286），dumpbin 在调用行后注释运算名。
SER_LIB_MARKERS = (
    "dx.op.hitObject_TraceRay.",
    "dx.op.maybeReorderThread",
    "dx.op.hitObject_Invoke.",
    "dx.op.hitObject_MakeMiss",
    "dx.op.hitObject_MakeNop",
    "dx.op.hitObject_FromRayQuery",
    "HitObject_ShaderTableIndex(hitObject)",
    "dx.op.hitObject_LoadLocalRootTableConstant",
)

SER_LIB_SHADERS = [
    shader("ser_lib", (0, 0, 0), profile="lib_6_9", srv=1, uav_raw=1,
           entry="ser_rgen", source_text=SER_LIB_HLSL),
]


def parse_hex_dump(path):
    data = bytearray()
    expected = 0
    text = path.read_text(encoding="utf-8-sig")
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line:
            continue
        if ":" not in line:
            fail(f"{path}:{lineno}: missing offset")
        off_text, rest = line.split(":", 1)
        try:
            offset = int(off_text, 16)
        except ValueError:
            fail(f"{path}:{lineno}: bad offset {off_text}")
        if offset != expected:
            fail(f"{path}:{lineno}: offset {offset:#x}, expected {expected:#x}")
        chunk = []
        for token in rest.split():
            if len(token) != 2:
                fail(f"{path}:{lineno}: token {token} is not one byte")
            try:
                chunk.append(int(token, 16))
            except ValueError:
                fail(f"{path}:{lineno}: token {token} is not hex")
        data.extend(chunk)
        expected += len(chunk)
    if not data:
        fail(f"{path}: empty hex dump")
    return bytes(data)


def dxil_program_from_part(name, part, expected_version):
    """DXIL 部分的数据。运行时按程序头里的双字长度传入，不含容器填充。"""
    if len(part) < DXIL_PROGRAM_HEADER_SIZE:
        fail(f"{name}: DXIL part is {len(part)} bytes, shorter than the program header")
    if part[8:12] != DXIL_MAGIC:
        fail(f"{name}: dword 2 is {part[8:12]!r}, expected DXIL")
    version = u32(part, 0)
    if version != expected_version:
        fail(f"{name}: program version {version:#010x}, expected {expected_version:#010x}")
    dwords = u32(part, 4)
    nbytes = dwords * 4
    if nbytes < DXIL_PROGRAM_HEADER_SIZE or nbytes > len(part):
        fail(f"{name}: program length {nbytes} bytes does not fit the {len(part)}-byte part")
    if nbytes != len(part):
        fail(f"{name}: part is {len(part)} bytes, program header says {nbytes}")
    bitcode_offset = u32(part, 16)
    bitcode_size = u32(part, 20)
    bitcode_at = BITCODE_HEADER_OFFSET + bitcode_offset
    if bitcode_at + bitcode_size > nbytes:
        fail(f"{name}: bitcode offset {bitcode_offset} size {bitcode_size} outside the program")
    if part[bitcode_at:bitcode_at + 4] != BITCODE_MAGIC:
        fail(f"{name}: bitcode magic is {part[bitcode_at:bitcode_at + 4]!r}")
    return part[:nbytes]


def extract_dxil_program(name, container, expected_version):
    if len(container) < DXBC_HEADER_SIZE or container[:4] != DXBC_MAGIC:
        fail(f"{name}: output is not a DXBC container")
    total = u32(container, 24)
    part_count = u32(container, 28)
    if total != len(container):
        fail(f"{name}: container size {total} != file length {len(container)}")
    if total < DXBC_HEADER_SIZE or part_count > (total - DXBC_HEADER_SIZE) // 4:
        fail(f"{name}: part count {part_count} does not fit the container")
    found = None
    for index in range(part_count):
        offset = u32(container, DXBC_HEADER_SIZE + 4 * index)
        if offset > total - 8:
            fail(f"{name}: part {index} header outside the container")
        fourcc = container[offset:offset + 4]
        size = u32(container, offset + 4)
        if size > total - offset - 8:
            fail(f"{name}: part {index} data exceeds the container")
        if fourcc == DXIL_MAGIC:
            if found is not None:
                fail(f"{name}: more than one DXIL part")
            found = container[offset + 8:offset + 8 + size]
    if found is None:
        fail(f"{name}: container has no DXIL part")
    return dxil_program_from_part(name, found, expected_version)


def run_dxc(dxc, args):
    try:
        result = subprocess.run(
            [str(dxc), *args],
            capture_output=True,
            timeout=60,
        )
    except subprocess.TimeoutExpired:
        fail("dxc timed out")
    if result.returncode != 0:
        err = result.stderr.decode("utf-8", "replace").strip()
        out = result.stdout.decode("utf-8", "replace").strip()
        fail(f"dxc exit {result.returncode}: {err or out}")
    return result.stdout


def binding_rows(text, name):
    lines = text.splitlines()
    start = None
    for index, line in enumerate(lines):
        if "Resource Bindings:" in line:
            start = index
            break
    if start is None:
        fail(f"{name}: dumpbin has no Resource Bindings section")
    rows = []
    seen_header = False
    for line in lines[start + 1:]:
        if not line.startswith(";"):
            break
        body = line[1:].strip()
        if not body:
            continue
        if body.startswith("Name") or body.startswith("-"):
            seen_header = True
            continue
        # 绑定表之后的段落（ViewId state、shader hash 等）不以 ';' 之外的形式
        # 与资源行区分，遇到即结束。没有资源的着色器只有这些段落。
        if body.startswith("ViewId") or body.startswith("shader hash"):
            break
        if seen_header:
            rows.append(body)
    if not seen_header:
        fail(f"{name}: dumpbin binding table has no header")
    return rows


def counts_from_dump(text, name):
    counts = {key: 0 for key in COUNT_KEYS}
    for body in binding_rows(text, name):
        parts = body.split()
        if len(parts) < 6:
            fail(f"{name}: short binding row: {body}")
        _bind_name, type_, fmt, dim = parts[:4]
        rest = parts[5:]
        if len(rest) == 1 and "unbounded" in rest[0]:
            count_text = "unbounded"
        elif rest and (rest[-1].isdigit() or rest[-1] == "unbounded"):
            count_text = rest[-1]
        else:
            fail(f"{name}: unrecognized binding count: {body}")
        counter = 0
        if "+cnt" in dim:
            counter = 1
            dim = dim.replace("+cnt", "")
        if count_text == "unbounded":
            number = 1
            counts["unbounded"] += 1
        else:
            number = int(count_text)
        if type_ == "cbuffer":
            key = "cbv"
        elif type_ == "sampler":
            key = "sampler"
        elif type_ == "UAV" and fmt == "byte":
            key = "uav_raw"
        elif type_ == "UAV" and fmt == "struct":
            key = "uav_structured"
        elif type_ == "UAV" and fmt == "u32" and dim == "buf":
            key = "uav_typed"
        elif type_ == "UAV":
            key = "uav_typed"
        elif type_ == "texture" and fmt == "byte" and dim == "r/o":
            key = "srv"
        elif type_ == "texture" and fmt == "struct" and dim == "r/o":
            key = "srv_structured"
        elif type_ == "texture" and dim == "ras":
            # 加速结构（RaytracingAccelerationStructure）：dumpbin 的格式栏是 i32、
            # Dim 栏是 ras，按一个 SRV 计。
            key = "srv"
        elif type_ == "texture" and dim in ("1d", "2d", "3d", "cube", "2darray"):
            key = "srv"
        else:
            fail(f"{name}: unrecognized binding type={type_} format={fmt} dim={dim}")
        counts[key] += number
        counts["uav_counter"] += counter
    return counts


def i64_ops(text):
    found = set()
    for line in text.splitlines():
        if "target datalayout" in line:
            continue
        match = re.search(r"\b(add|sub|mul|shl|lshr|ashr)\b.*\bi64\b", line)
        if match:
            found.add(match.group(1))
    return found


def check_dump(spec, text):
    name = spec["name"]
    if spec["profile"].startswith("lib_"):
        # 库语料没有单个入口、工作组与输入输出签名：按 dumpbin 里的 DXIL 操作核对
        # 每条 SER 指令都在，另核资源个数与三个入口的名字。
        for marker in SER_LIB_MARKERS:
            if marker not in text:
                fail(f"{name}: missing {marker}")
        got_counts = counts_from_dump(text, name)
        for key in COUNT_KEYS:
            if got_counts[key] != spec["counts"][key]:
                fail(f"{name}: {key} is {got_counts[key]}, "
                     f"expected {spec['counts'][key]}")
        for entry in ("ser_rgen", "ser_miss", "ser_chit"):
            if f'!"\\01?{entry}@' not in text:
                fail(f"{name}: dumpbin does not list the entry {entry}")
        if "NumThreads=" in text:
            fail(f"{name}: a library has NumThreads")
        return
    if spec["profile"].startswith("cs_"):
        match = re.search(r"NumThreads=\((\d+),(\d+),(\d+)\)", text)
        if match is None:
            fail(f"{name}: dumpbin has no NumThreads")
        got = tuple(int(match.group(i)) for i in range(1, 4))
        if got != spec["workgroup"]:
            fail(f"{name}: workgroup {got[0]}x{got[1]}x{got[2]}, "
                 f"expected {spec['workgroup'][0]}x{spec['workgroup'][1]}x{spec['workgroup'][2]}")
    elif spec["profile"].startswith(("ms_", "as_")):
        # 网格与放大段有工作组。网格段的签名按 dumpbin 的分量数核对：
        # "Number of inputs: 0, outputs: <顶点输出>, primitive outputs: <图元输出>"；
        # 放大段没有输入输出签名，dumpbin 不打印这一行。
        match = re.search(r"NumThreads=\((\d+),(\d+),(\d+)\)", text)
        if match is None:
            fail(f"{name}: dumpbin has no NumThreads")
        got = tuple(int(match.group(i)) for i in range(1, 4))
        if got != spec["workgroup"]:
            fail(f"{name}: workgroup {got[0]}x{got[1]}x{got[2]}, "
                 f"expected {spec['workgroup'][0]}x{spec['workgroup'][1]}x{spec['workgroup'][2]}")
        if spec["profile"].startswith("ms_"):
            match = re.search(r"Number of inputs: (\d+), outputs: (\d+), "
                              r"primitive outputs: (\d+)", text)
            if match is None:
                fail(f"{name}: dumpbin has no mesh output component counts")
            got = (int(match.group(2)), int(match.group(3)))
            if int(match.group(1)) != 0 or got != spec["signature"]:
                fail(f"{name}: mesh signature is inputs={match.group(1)} "
                     f"vertex outputs={got[0]} primitive outputs={got[1]}, "
                     f"expected inputs=0 vertex outputs={spec['signature'][0]} "
                     f"primitive outputs={spec['signature'][1]}")
            if "; Mesh Shader" not in text:
                fail(f"{name}: dumpbin does not say Mesh Shader")
        else:
            if spec["signature"] is not None:
                fail(f"{name}: an amplification shader has no signature")
            if "; Amplification Shader" not in text:
                fail(f"{name}: dumpbin does not say Amplification Shader")
            if "dx.op.dispatchMesh" not in text:
                fail(f"{name}: missing dx.op.dispatchMesh")
    elif spec["profile"].startswith(("hs_", "ds_")):
        # 细分段的 PSV：控制点数、外壳的域与输出图元，签名按条目的行数核对。
        input_cps, output_cps, domain, primitive = spec["tess"]
        match = re.search(r"InputControlPointCount=(\d+)", text)
        if match is None:
            fail(f"{name}: dumpbin has no InputControlPointCount")
        if int(match.group(1)) != input_cps:
            fail(f"{name}: input control points {match.group(1)}, "
                 f"expected {input_cps}")
        if output_cps is not None:
            match = re.search(r"OutputControlPointCount=(\d+)", text)
            if match is None:
                fail(f"{name}: dumpbin has no OutputControlPointCount")
            if int(match.group(1)) != output_cps:
                fail(f"{name}: output control points {match.group(1)}, "
                     f"expected {output_cps}")
        if domain is not None:
            match = re.search(r"Domain=(\w+)", text)
            if match is None or match.group(1) != domain:
                fail(f"{name}: Domain is {match.group(1) if match else 'missing'}, "
                     f"expected {domain}")
        if primitive is not None:
            match = re.search(r"OutputPrimitive=(\w+)", text)
            if match is None or match.group(1) != primitive:
                fail(f"{name}: OutputPrimitive is "
                     f"{match.group(1) if match else 'missing'}, expected {primitive}")
        match = re.search(r"SigInputElements: (\d+)", text)
        if match is None:
            fail(f"{name}: dumpbin has no SigInputElements")
        if int(match.group(1)) != spec["signature"][0]:
            fail(f"{name}: SigInputElements is {match.group(1)}, "
                 f"expected {spec['signature'][0]}")
        match = re.search(r"SigOutputElements: (\d+)", text)
        if match is None:
            fail(f"{name}: dumpbin has no SigOutputElements")
        if int(match.group(1)) != spec["signature"][1]:
            fail(f"{name}: SigOutputElements is {match.group(1)}, "
                 f"expected {spec['signature'][1]}")
        if "NumThreads=" in text:
            fail(f"{name}: a graphics shader has NumThreads")
    else:
        mirror = r"Number of inputs: (\d+), outputs(?: per stream: \{ |: )(\d+)"
        match = re.search(mirror, text)
        if match is None:
            fail(f"{name}: dumpbin has no input/output component counts")
        got = (int(match.group(1)), int(match.group(2)))
        if got != spec["signature"]:
            fail(f"{name}: signature is inputs={got[0]} outputs={got[1]}, "
                 f"expected inputs={spec['signature'][0]} outputs={spec['signature'][1]}")
        if spec["gs"] is not None:
            want_input, want_output = spec["gs"]
            match = re.search(r"InputPrimitive=(\w+)", text)
            if match is None or match.group(1) != want_input:
                fail(f"{name}: InputPrimitive is {match.group(1) if match else 'missing'}, "
                     f"expected {want_input}")
            match = re.search(r"OutputTopology=(\w+)", text)
            if match is None or match.group(1) != want_output:
                fail(f"{name}: OutputTopology is {match.group(1) if match else 'missing'}, "
                     f"expected {want_output}")
            if "OutputStreamMask=1" not in text:
                fail(f"{name}: the rasterized stream is not stream 0 alone")
        if "NumThreads=" in text:
            fail(f"{name}: a graphics shader has NumThreads")
    if f"EntryFunctionName: {spec['entry']}" not in text:
        fail(f"{name}: entry is not {spec['entry']}")
    got_counts = counts_from_dump(text, name)
    for key in COUNT_KEYS:
        if got_counts[key] != spec["counts"][key]:
            fail(f"{name}: {key} is {got_counts[key]}, expected {spec['counts'][key]}")
    # wave 为整数时按 MARKERS_BY_WAVE 核对：要求的标记必须出现，其余标记一项都
    # 不能有；为元组时（图形阶段的语料）要求元组里的各项都出现。
    wave = spec["wave"]
    if isinstance(wave, tuple):
        for marker in wave:
            if marker not in text:
                fail(f"{name}: missing {marker}")
    else:
        required = MARKERS_BY_WAVE[wave]
        for marker in ALL_WAVE_MARKERS:
            present = marker in text
            if marker in required and not present:
                fail(f"{name}: missing {marker}")
            if marker not in required and present:
                fail(f"{name}: unexpected {marker}")
    ops = i64_ops(text)
    if spec.get("typed_atomic64") and TYPED_ATOMIC64_FLAG not in text:
        fail(f"{name}: dumpbin has no '{TYPED_ATOMIC64_FLAG}' shader flag")
    if spec["atomic64"]:
        for marker in ATOMIC64_MARKERS[spec["atomic64"]]:
            if marker not in text:
                fail(f"{name}: missing {marker}")
    elif spec["int64"] == 1:
        missing = [op for op in ("add", "mul") if op not in ops]
        if missing or not ({"shl", "lshr", "ashr"} & ops):
            fail(f"{name}: uint64 ops are {sorted(ops)}, expected add, mul and a shift")
    elif spec["int64"] == 2:
        # 64 位元素类型上的波操作与四元组操作：程序里出现 64 位整数是目的本身，
        # 具体的算术项由 HLSL 的写法决定，这里不核对。
        pass
    elif ops:
        fail(f"{name}: unexpected uint64 ops {sorted(ops)}")
    shared = "[8192 x i32]" in text
    if name == "cs_limits" and not shared:
        fail(f"{name}: groupshared is not [8192 x i32]")
    if name != "cs_limits" and shared:
        fail(f"{name}: unexpected [8192 x i32] groupshared")


def c_ident(name):
    return "d3d12_dxil_corpus_" + re.sub(r"[^0-9A-Za-z]+", "_", name) + "_code"


def enum_ident(name):
    return "D3D12_DXIL_CORPUS_" + re.sub(r"[^0-9A-Za-z]+", "_", name).upper()


def c_bytes(ident, data):
    lines = [f"static const unsigned char {ident}[] = {{"]
    for offset in range(0, len(data), 16):
        chunk = ", ".join(f"0x{byte:02x}" for byte in data[offset:offset + 16])
        lines.append(f"   {chunk},")
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


def c_entry(spec, ident):
    counts = spec["counts"]
    wx, wy, wz = spec["workgroup"]
    return "\n".join([
        "   {",
        f'      .name = "{spec["name"]}",',
        f"      .kind = {PROFILE_KINDS[spec['profile']]},",
        f"      .code = {ident},",
        f"      .size = sizeof({ident}),",
        f"      .workgroup_x = {wx},",
        f"      .workgroup_y = {wy},",
        f"      .workgroup_z = {wz},",
        f"      .srv = {counts['srv']},",
        f"      .srv_structured = {counts['srv_structured']},",
        f"      .uav_raw = {counts['uav_raw']},",
        f"      .uav_structured = {counts['uav_structured']},",
        f"      .uav_typed = {counts['uav_typed']},",
        f"      .cbv = {counts['cbv']},",
        f"      .sampler = {counts['sampler']},",
        f"      .unbounded = {counts['unbounded']},",
        f"      .uav_counter = {counts['uav_counter']},",
        f"      .needs_wave_ops = {1 if spec['wave'] else 0},",
        f"      .needs_int64_ops = {1 if spec['int64'] else 0},",
        "   },",
    ])


def emit_header(entries):
    enum_lines = ["enum d3d12_dxil_corpus_id {"]
    for index, spec in enumerate(entries):
        suffix = " = 0" if index == 0 else ""
        enum_lines.append(f"   {enum_ident(spec['name'])}{suffix},")
    enum_lines.append("   D3D12_DXIL_CORPUS_COUNT")
    enum_lines.append("};")
    parts = [
        "/*",
        " * Copyright © 2026 Meari",
        " * SPDX-License-Identifier: MIT",
        " */",
        "",
        "/*",
        " * 单测用的 DXIL 程序。",
        " *",
        " * 每一项从程序头开始，是运行时传入驱动的形状，不是 DXBC 容器。",
        " * src/panfrost/d3d12/tests/dxil/gen_dxil_corpus.py 从 DXBC 容器的 DXIL 部分取出这些字节。",
        " * 该脚本手工运行，不进入构建。",
        " *",
        " * 计算着色器在常量缓冲或只读结构化缓冲的加载结果没有写入 UAV 时，dxc 不在",
        " * 程序里保留该项资源。因此这类着色器把结果写入 register(u0, space0) 的原始 UAV。",
        " *",
        " * 根描述符与描述符表由配对的根签名决定，程序里没有这一差别。",
        " *",
        " * cs1 是开发板实测的内部计算着色器：848 字节，程序版本 0x00050060，",
        " * 入口名 cs，工作组 1×1×1，没有资源。其余计算着色器的入口名是 main。",
        " *",
        " * gfx_vs_position 是图形阶段的同形顶点着色器：vs_6_0、没有输入、只输出",
        " * SV_Position（4 个分量），与开发板实测的内部着色器同形；gfx_vs_cbv 在它",
        " * 的形状上读 register(b0, space0) 的常量缓冲；gfx_vs_uav 写",
        " * register(u0, space0) 的原始 UAV 并做一次原子加（写内存的顶点着色器）。",
        " * gfx_ps_* 是像素着色器：没有",
        " * 输入、只输出 SV_Target0；带资源的四份分别读常量缓冲、纹理、UAV 与采样",
        " * 器。图形着色器的工作组三维都是 0。",
        " *",
        " * 阶段链接与插值的语料：gfx_vs_interp_two 输出两个插值量，gfx_ps_read_one",
        " * 声明两项只读一项，gfx_ps_read_three 多出一项顶点着色器没写的输入；",
        " * gfx_vs_clip 输出 SV_ClipDistance 与 SV_CullDistance；gfx_vs_interp_modes",
        " * 与 gfx_ps_interp_modes 各有五种插值方式的一项。",
        " *",
        " * 像素系统值的语料（D12-GSH-PSSV）：放行的系统值各一份（深度三向、",
        " * SV_Coverage 的输入侧、SV_SampleIndex、SV_StencilRef）、[earlydepthstencil]、",
        " * 双源混合的形状与 discard；拒绝的两份像素输入（SV_RenderTargetArrayIndex、",
        " * SV_ViewportArrayIndex）在输入签名里。dumpbin 的 inputs/outputs 按向量",
        " * 计，专有输出（深度、覆盖掩码、模板参考值）不计入 outputs。",
        " * gfx_ps_clip 读一个分量的 SV_ClipDistance0（与 gfx_vs_clip 的裁剪距离同形）。",
        " *",
        " * 着色器模型 6.1～6.6 的语料：sm6_wave_match 与 sm6_wave_multiprefix 用",
        " * WaveMatch 与 WaveMultiPrefixSum（cs_6_5）；sm6_fp16 用 float16_t 的乘、",
        " * 加与比较（cs_6_2，按 -enable-16bit-types 编）；sm6_dot4add 用",
        " * dot4add_u8packed（cs_6_4）；sm6_int64_atomic 在原始缓冲上做 64 位的",
        " * InterlockedAdd 与 InterlockedCompareExchange（cs_6_6）；sm6_wavesize16",
        " * 与 sm6_wavesize32 声明 [WaveSize]（cs_6_6），后者的波宽与本驱动的固定",
        " * 子组宽不同，翻译时拒绝。七份都是计算着色器，结果写进原始 UAV。",
        " *",
        " * 几何着色器的语料三份（gs_6_0，最大输出顶点数由 HLSL 的 maxvertexcount",
        " * 定）：gfx_gs_passthrough 把输入的三角形原样输出（3 个顶点），",
        " * gfx_gs_point_quad 把点扩成四边形（4 个顶点，输出三角形带），",
        " * gfx_gs_viewport 另写 SV_ViewportArrayIndex。gfx_gs_passthrough 与",
        " * gfx_gs_viewport 的输入与 gfx_vs_interp_two 的输出对位，两份的输出与",
        " * gfx_ps_read_one 的输入对位；gfx_gs_point_quad 的输出是 SV_Position 与",
        " * TEXCOORD0，比 gfx_ps_read_one 的输入少一项 TEXCOORD1。",
        " *",
        " * kind 是程序头高 16 位的种类：0 像素、1 顶点、2 几何、5 计算。",
        " *",
        " * 细分阶段的语料（D12-GTS-TESS）排在 cs1 之后：gfx_vs_patch 与各份",
        " * 外壳的控制点输入对位；外壳 gfx_hs_tri_integer_cw（三角、整数、顺时针、",
        " * 3 进 3 出）、gfx_hs_quad_fodd_ccw（四边形、分数奇、逆时针、4 进 4 出）、",
        " * gfx_hs_iso_feven_line（等值线、分数偶、线、2 进 2 出；dxc 对等值线的",
        " * 写法是 SV_TessFactor 数组带两项，没有 SV_InsideTessFactor）、",
        " * gfx_hs_tri_pow2_point（三角、2 的幂、点、3 进 1 出）、gfx_hs_cp32",
        " * （四边形、整数、顺时针、32 进 32 出）与 gfx_hs_patch_consts（三角、",
        " * 整数、顺时针、3 进 3 出，控制点输出多一个寄存器）；每份外壳的补丁常量",
        " * 除细分因子外都有两个用户量（USER0、USER1），对应的域段 gfx_ds_* 把",
        " * 两个用户量读出来并输出 SV_ViewportArrayIndex。dxc 拒绝",
        " * [outputcontrolpoints(0)]（number of control points 0 is outside the",
        " * valid range of [1..32]），输出 0 个控制点的一份不进语料。",
        " *",
        " * gfx_hs_fxc_passthrough 排在最后：fxc 按 hs_5_0 编、运行时经 dxilconv",
        " * 转成的 hs_6_0 外壳（四边形、整数、顺时针、4 进 4 出，1216 字节，与开发板",
        " * 上驱动收到的程序同长、前 64 字节相同）。fxc 省掉只原样传递控制点的控制点",
        " * 阶段，入口元数据是 !{null, !\"\", ...}：没有控制点函数、入口名为空串。",
        " *",
        " * 视图实例化的两份（vs_6_1，读 SV_ViewID）排在它之后：gfx_vs_layer_viewid",
        " * 在 gfx_vs_layer 的形状上读视图号，gfx_vs_viewid 只读视图号、不写层号。",
        " *",
        " * gfx_gs_patch3 排在最后：以未细分的 3 控制点补丁为输入的几何着色器",
        " * （InputPatch<VSOut, 3>，gs_6_0），在 gfx_gs_passthrough 的形状上只换输入图元。",
        " *",
        " * 着色器模型 6.6～6.8 的语料十一份排在最后：sm66_deriv_1d、sm66_deriv_2d 与",
        " * sm66_deriv_odd 用计算导数（64x1 的一维组、8x8 的二维组与 3x1 的非 4 倍数",
        " * 组，后者由 -Vd 关掉 DXC 的形状校验编出），sm66_pack 用打包与解包的六个",
        " * 函数，sm66_helper_cs 用 IsHelperLane；sm67_quad_vote 用 QuadAny 与",
        " * QuadAll，sm67_helper_ps 带 [WaveOpsIncludeHelperLanes] 并读",
        " * IsHelperLane，sm67_texops 用 GatherRaw、SampleCmpLevel 与变量偏移的",
        " * Load，sm67_msaa_uav 写多重采样纹理并在结构化缓冲上做原子加；",
        " * sm68_cmp 用 SampleCmpGrad 与 SampleCmpBias，sm68_start_vs 读",
        " * SV_StartVertexLocation 与 SV_StartInstanceLocation。",
        " *",
        " * 动态资源的四份排在最后：sm66_heap_srv_uav 的 SRV 与 UAV 都取自",
        " * ResourceDescriptorHeap（读出用非均匀下标），sm66_heap_cbv_typed 的常量",
        " * 缓冲与类型化 UAV 取自同一个堆，sm66_heap_sampler 的纹理取自",
        " * ResourceDescriptorHeap、采样器取自 SamplerDescriptorHeap，",
        " * sm66_heap_counter 的带计数器结构化 UAV 取自堆并调 IncrementCounter。",
        " * 这四份的资源只经 dx.op.createHandleFromHeap 声明，Resource Bindings",
        " * 表是空的，资源个数都是 0。",
        " *",
        " * 着色器模型 6.9 的三份排在最后：sm69_isspecial_f16 用 16 位的 isnan、isinf、",
        " * isfinite 与 isnormal（dxc 发 dx.op.isSpecialFloat.f16，操作码 8～11），",
        " * sm69_vec4_native 用四分量的原生向量，sm69_long_vector8 用八分量长向量",
        " * （SPIR-V 声明能力 5425 与 SPV_EXT_long_vector）。三份由 Vulkan SDK 1.4.363.0",
        " * 的 dxc 1.9.0.5512 加 -enable-16bit-types 编出，程序版本 0x00050069、DXIL",
        " * 版本 0x109；其余条目由 Windows SDK 的 dxc 1.8.2502.11 编出。",
        " *",
        " * 采样器反馈的两份排在最后：ps_feedback 用 WriteSamplerFeedback 写",
        " * MinMip 的反馈纹理（ps_6_5，输入 TEXCOORD0 的两个分量，输出 SV_Target0",
        " * 的四个分量），cs_feedback_level 用 WriteSamplerFeedbackLevel 写",
        " * MipRegionUsed 的反馈纹理数组（cs_6_5，工作组 8x8x1）。反馈纹理在",
        " * dumpbin 里是 Format 为 invalid、Dim 为 fbtex2d 或 fbtex2darray 的",
        " * UAV，两份各计一个 uav_typed；纹理与采样器各计一个 srv 与 sampler。",
        " *",
        " * 类型化资源上 64 位原子的五份排在最后（cs_6_6，工作组 16x1x1，资源格式",
        " * 按 D3D12 的规定是 R32G32_UINT）：sm66_typed_i64_tex2d、",
        " * sm66_typed_i64_tex2darray、sm66_typed_i64_tex3d 与 sm66_typed_i64_buf",
        " * 在 RWTexture2D、RWTexture2DArray、RWTexture3D 与 RWBuffer 的 uint64_t 上做",
        " * InterlockedAdd、InterlockedMax、InterlockedOr 与 InterlockedXor；",
        " * sm66_typed_i64_cmpxchg 在 RWTexture2D<uint64_t> 上做",
        " * InterlockedCompareExchange，原值写进 u1 的原始 UAV。",
        " *",
        " * 16 位运算的六份排在最后：fp16_vs_min16 与 fp16_ps_min16（vs_6_0、ps_6_0）",
        " * 用 min16float4 的 varying、Texture2D<min16float4> 的采样与乘加，",
        " * fp16_vs_half 与 fp16_ps_half（vs_6_2、ps_6_2）是同样结构的 float16_t4 版本，",
        " * fp16_cs_packed（cs_6_2，工作组 16x1x1）在结构化缓冲上做 float16_t4 与",
        " * float16_t2 的乘加与 min、max，fp16_ps_image（ps_6_2）读改写",
        " * RWTexture2D<float16_t4>。6.2 的四份按 -enable-16bit-types 编。",
        " *",
        " * 图形阶段波操作的五份排在最后（*_6_0，只用 6.0 的波内建函数）：sm60_wave_vs",
        " * 把 WaveActiveSum(SV_VertexID)、WavePrefixCountBits(true) 与 WaveReadLaneFirst",
        " * 写进 TEXCOORD0，sm60_wave_vs_uav 另把三个值写进 u0 的原始 UAV；sm60_wave_hs",
        " * 在控制点段用 WaveActiveCountBits(true)（gfx_hs_tri_integer_cw 的形状），",
        " * sm60_wave_ds 把 WaveActiveMax(SV_PrimitiveID) 写进 TEXCOORD1",
        " * （gfx_ds_tri_integer_cw 的形状），sm60_wave_gs 把 WaveActiveSum(SV_PrimitiveID)",
        " * 写进每个发出顶点的 TEXCOORD2（gfx_gs_passthrough 的形状）。",
        " *",
        " * 着色器缓存两段配对的三份排在最后：gfx_ps_uv_linear 与",
        " * gfx_ps_uv_noperspective（ps_6_0）只读 TEXCOORD0，输入签名逐项相同，后者",
        " * 把它声明为 noperspective；gfx_vs_uv_vertexid（vs_6_0）读 SV_VertexID，写",
        " * 随顶点号变化的 SV_Position（w 不是常量）与 TEXCOORD0，与两份像素段对位。",
        " *",
        " * 16 位 varying 配对的四份排在最后：fp16_ps_float（ps_6_0）与 fp16_ps_min16",
        " * 的输入签名逐项对位，COLOR0、纹理与渲染目标都是 float4；fp16_vs_min16_uv",
        " * （vs_6_0）与 fp16_ps_min16_uv（ps_6_0）一对，三个 varying 都是最小精度，",
        " * 像素段把 TEXCOORD0 当采样坐标、按 noperspective 插值读 COLOR1；",
        " * fp16_gs_min16（gs_6_0）原样转发三角形，输入输出与 fp16_vs_min16 的输出对位。",
        " * 波与四元组操作的五份排在最后（cs_wave_ops.hlsl 一份源文件的五个入口，",
        " * 入口名与条目名相同）：sm6_wave_ops32、sm6_wave_ops16、sm6_wave_ops64",
        " * 覆盖 32 位、16 位、64 位元素类型的波操作（cs_6_5），sm6_quad_ops 与",
        " * sm6_quad_ops64 覆盖 32 位与 16 位一组、64 位一组的四元组操作",
        " * （cs_6_6）。五份的节点都写进 register(u0, space0) 的原始 UAV，各计一个",
        " * uav_raw。16 位的三种元素类型要 -enable-16bit-types，用到它们的两个入口",
        " * （sm6_wave_ops16、sm6_quad_ops）另加 -DSM6_WAVE_16BIT 才编；其余三份",
        " * 不加这个选项与宏。位运算的内建只有 32 位与 64 位的无符号重载，16 位",
        " * 一组里的位运算按加宽后的 uint 做。",
        " *",
        " * 扩展比较采样在二维数组、立方体、偏移与 Clamp 参数上的四份排在最后",
        " * （cs_6_8，同一份 cs_cmp_ext.hlsl 的四个入口）：sm68_cmp_array 与",
        " * sm68_cmp_cube 各用 SampleCmpGrad 与 SampleCmpBias（数组层是坐标的第 3",
        " * 分量，立方体的梯度在 Panfrost 的 NIR 上降成显式 LOD），",
        " * sm68_cmp_offset 用常量偏移与按 b0 常量缓冲的变量偏移（另计一个 cbv），",
        " * sm68_cmp_clamp 带 Clamp 参数，翻译后声明 SPIR-V 能力 MinLod，内部设备",
        " * 不启用它，编译单测核对拒绝。三份不带 Clamp 的由 PanVK 编成非空的 Mali",
        " * 二进制。",
        " *",
        " * 高级纹理操作的六份排在最后（cs_6_7，同一份 cs_texops_ext.hlsl 的六个",
        " * 入口，入口名与条目名相同）：sm67_gather_raw16 与 sm67_gather_raw64 是",
        " * 16 位与 64 位元素的原始 gather（前者要 -enable-16bit-types 与",
        " * -DSM67_TEXOPS_16BIT，后者由翻译库拆成两次 OpImageGather 再按 32 位的两半",
        " * 拼返回 64 位），sm67_cmp_level_cube 与 sm67_cmp_level_array 是立方体与二维",
        " * 数组的 SampleCmpLevel（显式 LOD 1.5，带 Lod 操作数），sm67_offset_3d 与",
        " * sm67_offset_array 是三维纹理 Load 与二维数组 SampleLevel 的可编程偏移",
        " * （偏移取 b0 的常量缓冲，两份另计一个 cbv），sm67_int_sample_sint 是有符号",
        " * 整数纹理的采样。六份的资源都是 1 个 SRV 与 1 个结构化 UAV，除两份偏移",
        " * 以外各计一个采样器。",
        " *",
        " * 重心坐标的五份排在最后（ps_6_1 与配对的 vs_6_1，同一份",
        " * gfx_ps_bary.hlsl 的五个入口）：sm61_bary_ps 读透视与线性两个",
        " * SV_Barycentrics 并按 GetAttributeAtVertex 读三次平直属性，",
        " * sm61_bary_np_ps 只读线性的屏幕空间重心坐标，sm61_bary_centroid_ps 与",
        " * sm61_bary_sample_ps 分别带 centroid 与 sample 修饰，sm61_bary_vs 写三个",
        " * 属性与位置。像素入口都没有资源。",
        " *",
        " * 网格与放大段的六份排在最后（ms_6_5、as_6_5 与配对的 ps_6_5）：ms_tri",
        " * 输出 4 个顶点 2 个三角形，每顶点写 SV_Position 与 COLOR0；ms_prim 另写",
        " * 每图元的 SV_PrimitiveID、SV_CullPrimitive 与 PRIMCOLOR0；as_basic 把 4 字节",
        " * 的 payload 交给 DispatchMesh(2, 1, 1)；ms_payload 读 payload；",
        " * ps_mesh_color 读 COLOR0，ps_mesh_prim 读 PRIMCOLOR0 与 SV_PrimitiveID。",
        " * 网格与放大段的工作组是 numthreads 的三维。kind 13 是网格、14 是放大。",
        " *",
        " * 着色器执行重排的库一份排在最后（lib_6_9，kind 6）：ser_rgen 用命中对象的",
        " * 遍历、重排提示与执行，另各用一处 MakeMiss、MakeNop、FromRayQuery、",
        " * GetShaderTableIndex 与 LoadLocalRootTableConstant，ser_miss 与 ser_chit 写",
        " * 载荷；加速结构在根 SRV t2、记录缓冲在描述符表的 u0。这一份由 Vulkan SDK",
        " * 1.4.363.0 的 dxc 1.9.0.5512 编出，程序版本 0x00060069。",
        " *",
        " * 数组下标与 enum d3d12_dxil_corpus_id 的取值相同。",
        " * 文档：D12-DXIL-CONT",
        " */",
        "",
        "#ifndef D3D12_DXIL_CORPUS_H",
        "#define D3D12_DXIL_CORPUS_H",
        "",
        "\n".join(enum_lines),
        "",
        "struct d3d12_dxil_corpus_entry {",
        "   const char *name;",
        "   unsigned kind;",
        "   const unsigned char *code;",
        "   unsigned size;",
        "   unsigned workgroup_x;",
        "   unsigned workgroup_y;",
        "   unsigned workgroup_z;",
        "   unsigned srv;",
        "   unsigned srv_structured;",
        "   unsigned uav_raw;",
        "   unsigned uav_structured;",
        "   unsigned uav_typed;",
        "   unsigned cbv;",
        "   unsigned sampler;",
        "   unsigned unbounded;",
        "   unsigned uav_counter;",
        "   int needs_wave_ops;",
        "   int needs_int64_ops;",
        "};",
        "",
    ]
    for spec in entries:
        parts.append(c_bytes(c_ident(spec["name"]), spec["code"]))
    parts.append("static const struct d3d12_dxil_corpus_entry")
    parts.append("d3d12_dxil_corpus[D3D12_DXIL_CORPUS_COUNT] = {")
    for spec in entries:
        parts.append(c_entry(spec, c_ident(spec["name"])))
    parts.append("};")
    parts.append("")
    parts.append("#endif /* D3D12_DXIL_CORPUS_H */")
    parts.append("")
    return "\n".join(parts)


def compile_shader(dxc, hlsl_dir, spec, work):
    source = spec["file"] if spec["file"] is not None else spec["name"]
    if spec.get("source_text") is not None:
        # 源码内嵌在 spec 里（SER_LIB_HLSL）：写进临时目录再编，不依赖语料目录里
        # 有同名 .hlsl。
        hlsl = work / f"{spec['name']}.hlsl"
        hlsl.write_text(spec["source_text"], encoding="utf-8", newline="\n")
    else:
        hlsl = hlsl_dir / f"{source}.hlsl"
    if not hlsl.is_file():
        fail(f"missing {hlsl}")
    dxo = work / f"{spec['name']}.dxo"
    run_dxc(dxc, ["-T", spec["profile"], "-E", spec["entry"], "-Fo", str(dxo),
                  *spec["args"], str(hlsl)])
    program = extract_dxil_program(spec["name"], dxo.read_bytes(),
                                   PROFILE_VERSIONS[spec["profile"]])
    dump = run_dxc(dxc, ["-dumpbin", str(dxo)]).decode("utf-8", "replace")
    check_dump(spec, dump)
    spec["code"] = program
    return spec


def board_entry(path):
    program = dxil_program_from_part("cs1", parse_hex_dump(path), CS_6_0)
    if len(program) != BOARD_BYTES:
        fail(f"cs1 is {len(program)} bytes, expected {BOARD_BYTES}")
    if program[:4] == DXBC_MAGIC:
        fail("cs1 starts with DXBC; the runtime passes a DXIL program")
    return {
        "name": "cs1",
        "profile": "cs_6_0",
        "workgroup": (1, 1, 1),
        "signature": None,
        "counts": {key: 0 for key in COUNT_KEYS},
        "wave": 0,
        "int64": 0,
        "code": program,
    }


# 运行时转出的外壳：fxc 按 hs_5_0 编、D3D12 运行时经 dxilconv 转成的 hs_6_0 程序
# （d3d12probe 的 gts_tess_fxc_hs，四边形域、整数划分、顺时针三角形、4 进 4 出）。
# fxc 把只原样传递控制点的控制点阶段省掉，dxilconv 转出的入口元数据是
# !{null, !"", ...}：没有控制点函数、入口名为空串，只有补丁常量函数 pc_main。
# 字节由同目录的 gfx_hs_fxc_passthrough.hex 给出：用 Windows 的 dxilconv.dll
# （IDxbcConverter::Convert）离线转出，长度 1216 字节与前 64 字节同开发板驱动
# 日志里 pfnCreateHullShader 收到的程序一致。dxc 编不出这种形状，不进 SHADERS。
FXC_HS_NAME = "gfx_hs_fxc_passthrough"
FXC_HS_BYTES = 1216


def fxc_hs_entry(hlsl_dir):
    path = hlsl_dir / f"{FXC_HS_NAME}.hex"
    if not path.is_file():
        fail(f"missing {path}")
    program = dxil_program_from_part(FXC_HS_NAME, parse_hex_dump(path), HS_6_0)
    if len(program) != FXC_HS_BYTES:
        fail(f"{FXC_HS_NAME} is {len(program)} bytes, expected {FXC_HS_BYTES}")
    return {
        "name": FXC_HS_NAME,
        "profile": "hs_6_0",
        "workgroup": (0, 0, 0),
        "signature": None,
        "counts": {key: 0 for key in COUNT_KEYS},
        "wave": 0,
        "int64": 0,
        "code": program,
    }


def stored_arrays(path):
    """输出头文件里已有的字节数组，按 C 标识符取值。缺 --dxc69 时 6.9 的条目沿用它。"""
    if not path.is_file():
        return {}
    arrays = {}
    text = path.read_text(encoding="utf-8-sig")
    for match in re.finditer(
            r"static const unsigned char (\w+)\[\] = \{(.*?)\};", text, re.S):
        tokens = re.findall(r"0x([0-9a-f]{2})", match.group(2))
        arrays[match.group(1)] = bytes(int(token, 16) for token in tokens)
    return arrays


def main():
    parser = argparse.ArgumentParser(
        description="Generate d3d12_dxil_corpus.h from HLSL and a board hex dump.")
    parser.add_argument("--dxc", required=True, type=Path)
    parser.add_argument("--dxc69", type=Path, default=None,
                        help="dxc for the cs_6_9 entries (Vulkan SDK 1.4.363.0); "
                             "without it the entries already in --out are kept")
    parser.add_argument("--board-hex", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    if not args.dxc.is_file():
        fail(f"dxc not found: {args.dxc}")
    if args.dxc69 is not None and not args.dxc69.is_file():
        fail(f"dxc not found: {args.dxc69}")
    if not args.board_hex.is_file():
        fail(f"board hex not found: {args.board_hex}")
    if not args.out.parent.is_dir():
        fail(f"output directory does not exist: {args.out.parent}")
    hlsl_dir = Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-") as temp:
        work = Path(temp)
        entries = [compile_shader(args.dxc, hlsl_dir, spec, work) for spec in SHADERS]
    entries.append(board_entry(args.board_hex))
    # 细分语料排在 cs1 之后：既有的下标不变，这几项只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-tess-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in TESS_SHADERS]
    # 运行时转出的外壳排在最后：既有的下标不变。
    entries.append(fxc_hs_entry(hlsl_dir))
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-vinst-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in VINST_SHADERS]
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-patch-gs-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in PATCH_GS_SHADERS]
    # 着色器模型 6.6～6.8 的语料排在最后：既有的下标不变，这几项只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-sm66-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in SM66_SHADERS]
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-sm67-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in SM67_SHADERS]
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-sm68-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in SM68_SHADERS]
    # 动态资源的四份排在最后：既有的下标不变，这几项只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-sm66-heap-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in SM66_HEAP_SHADERS]
    # 着色器模型 6.9 的三份排在最后：既有的下标不变，这几项只追加。缺 --dxc69 时
    # 不编译，沿用输出头文件里已有的同名条目，还没有的跳过。
    if args.dxc69 is not None:
        with tempfile.TemporaryDirectory(prefix="dxil-corpus-sm69-") as temp:
            work = Path(temp)
            entries += [compile_shader(args.dxc69, hlsl_dir, spec, work)
                        for spec in SM69_SHADERS]
    else:
        stored = stored_arrays(args.out)
        kept = 0
        for spec in SM69_SHADERS:
            code = stored.get(c_ident(spec["name"]))
            if code is None:
                continue
            spec["code"] = code
            entries.append(spec)
            kept += 1
        print(f"corpus: --dxc69 not given, kept {kept} of "
              f"{len(SM69_SHADERS)} cs_6_9 entries from {args.out}")
    # 采样器反馈的两份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-fb-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in FB_SHADERS]
    # 类型化资源上 64 位原子的五份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-typed-i64-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in TYPED_I64_SHADERS]
    # 16 位运算的六份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-fp16-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in FP16_SHADERS]
    # 图形阶段波操作的五份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-gfx-wave-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in GFX_WAVE_SHADERS]
    # 两段配对的三份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-pair-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in PAIR_SHADERS]
    # 16 位 varying 配对的四份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-vary16-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in VARY16_SHADERS]
    # 波与四元组操作的五份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-wave-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in WAVE_SHADERS]
    # 扩展比较采样的四份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-sm68-ext-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in SM68_EXT_SHADERS]
    # 高级纹理操作的六份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-sm67-texops-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in SM67_TEXOPS_EXT_SHADERS]
    # 重心坐标的五份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-bary-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in BARY_SHADERS]
    # 网格与放大段的六份排在最后：既有的下标不变，只追加。
    with tempfile.TemporaryDirectory(prefix="dxil-corpus-mesh-") as temp:
        work = Path(temp)
        entries += [compile_shader(args.dxc, hlsl_dir, spec, work)
                    for spec in MESH_SHADERS]
    # 着色器执行重排的库一份排在最后：既有的下标不变，只追加。只有 --dxc69 的
    # 1.9.0.5512 能编 lib_6_9；缺它时不编译，沿用输出头文件里已有的同名条目，
    # 还没有的跳过。
    if args.dxc69 is not None:
        with tempfile.TemporaryDirectory(prefix="dxil-corpus-ser-") as temp:
            work = Path(temp)
            entries += [compile_shader(args.dxc69, hlsl_dir, spec, work)
                        for spec in SER_LIB_SHADERS]
    else:
        stored = stored_arrays(args.out)
        kept = 0
        for spec in SER_LIB_SHADERS:
            code = stored.get(c_ident(spec["name"]))
            if code is None:
                continue
            spec["code"] = code
            entries.append(spec)
            kept += 1
        print(f"corpus: --dxc69 not given, kept {kept} of "
              f"{len(SER_LIB_SHADERS)} lib_6_9 entries from {args.out}")
    args.out.write_text(emit_header(entries), encoding="utf-8", newline="\n")
    print(f"corpus ok: {len(entries)} entries, cs1 {BOARD_BYTES} bytes")
    for spec in entries:
        wx, wy, wz = spec["workgroup"]
        print(f"  {spec['name']}: {len(spec['code'])} bytes, workgroup {wx}x{wy}x{wz}")


if __name__ == "__main__":
    main()
