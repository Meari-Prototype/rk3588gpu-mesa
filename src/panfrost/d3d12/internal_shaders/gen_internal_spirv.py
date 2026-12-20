# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT

# 由十九份 GLSL 内部计算着色器生成 SPIR-V 码流头 d3d12_internal_spirv.h（模块文档
# 文档：D12-CMD-DISP
# rk3588gpu-win/docs/d3d12/commands/dispatch/design.md 的"内部计算着色器"一节）。
#
# 每份 GLSL 经 glslangValidator 离线编成 SPIR-V：Vulkan 语义、目标环境
# vulkan1.3、入口名 main。生成的码流按字节写进一份 C 头，另从码流里读出
# push_constant 块各成员的字节偏移一并写进头里。推常量结构体与这份头的对应关系：
# 其余各份由单测 d3d12_internal_shader_test.c 逐成员核对；video_copy_words 一份
# 单测不核对，由 d3d12_internal_shader.h 里 struct d3d12_internal_video_copy_push
# 的 static_assert 钉住偏移 0、8、16 与总长 24 字节（调用侧
# d3d12_video_aux_copy_words_dispatch 填这个结构体），该份的偏移与 GLSL 是否一致
# 由本脚本的 --check 判定。
#
# 用法（在 mesa 源码树根目录；glslang 的路径按本机的 Vulkan SDK 写）：
#   python -I src/panfrost/d3d12/internal_shaders/gen_internal_spirv.py \
#       --glslang C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe \
#       --out src/panfrost/d3d12/d3d12_internal_spirv.h
# 校验已提交的文件与生成结果一致：同一命令加 --check。
# 退出码：0 生成成功或文件一致；1 有不一致（--check）；2 输入有错或编译失败。

import argparse
import os
import struct
import subprocess
import sys
import tempfile

# 生成文件与十九份 GLSL 都相对本脚本所在的目录。
OUTPUT_NAME = os.path.join("..", "d3d12_internal_spirv.h")

# 十九份着色器：GLSL 文件名、C 数组名、大小宏、推常量偏移数组名、码流头里的
# 注释说明。
SHADERS = (
    ("clear_buffer.comp", "d3d12_internal_spirv_clear_buffer",
     "D3D12_INTERNAL_SPIRV_CLEAR_BUFFER_SIZE",
     "d3d12_internal_spirv_clear_buffer_push_offsets",
     "缓冲 UAV 清除：把重复字图案写进目的缓冲，首尾不满一个字用原子与、或"),
    ("indirect_count.comp", "d3d12_internal_spirv_indirect_count",
     "D3D12_INTERNAL_SPIRV_INDIRECT_COUNT_SIZE",
     "d3d12_internal_spirv_indirect_count_push_offsets",
     "带计数缓冲的间接执行：按计数把参数改写成连续的 12 字节参数，其余写 0,0,0"),
    ("query_gather.comp", "d3d12_internal_spirv_query_gather",
     "D3D12_INTERNAL_SPIRV_QUERY_GATHER_SIZE",
     "d3d12_internal_spirv_query_gather_push_offsets",
     "遮挡查询的汇集：按汇集表把各段结果求和，覆盖写进堆缓冲的该下标"),
    ("query_binary.comp", "d3d12_internal_spirv_query_binary",
     "D3D12_INTERNAL_SPIRV_QUERY_BINARY_SIZE",
     "d3d12_internal_spirv_query_binary_push_offsets",
     "二值遮挡的解析：把堆缓冲按非 0 归一成 0 或 1 写进目的缓冲"),
    ("b10_convert.comp", "d3d12_internal_spirv_b10_convert",
     "D3D12_INTERNAL_SPIRV_B10_CONVERT_SIZE",
     "d3d12_internal_spirv_b10_convert_push_offsets",
     "10 位解码的紧凑面转 P010：一个调用转一行的一组 4 个样本"),
    ("vp_background.comp", "d3d12_internal_spirv_vp_background",
     "D3D12_INTERNAL_SPIRV_VP_BACKGROUND_SIZE",
     "d3d12_internal_spirv_vp_background_push_offsets",
     "视频处理的背景一趟：把背景色与 alpha 写进 RGBA16F 的中间缓冲"),
    ("vp_layer.comp", "d3d12_internal_spirv_vp_layer",
     "D3D12_INTERNAL_SPIRV_VP_LAYER_SIZE",
     "d3d12_internal_spirv_vp_layer_push_offsets",
     "视频处理的一层：按格式取样、颜色管线换算、按 As·Ap 混合进中间缓冲"),
    ("vp_output.comp", "d3d12_internal_spirv_vp_output",
     "D3D12_INTERNAL_SPIRV_VP_OUTPUT_SIZE",
     "d3d12_internal_spirv_vp_output_push_offsets",
     "视频处理的输出一趟：把中间缓冲换成输出格式（NV12 分亮度与色度两趟）"),
    ("predicate_resolve.comp", "d3d12_internal_spirv_predicate_resolve",
     "D3D12_INTERNAL_SPIRV_PREDICATE_RESOLVE_SIZE",
     "d3d12_internal_spirv_predicate_resolve_push_offsets",
     "谓词解析：把 64 位谓词值按操作解析成 32 位，0 表示其后的命令不执行"),
    ("video_copy_words.comp", "d3d12_internal_spirv_video_copy_words",
     "D3D12_INTERNAL_SPIRV_VIDEO_COPY_WORDS_SIZE",
     "d3d12_internal_spirv_video_copy_words_push_offsets",
     "视频列表谓词下的按整字拷贝：一个调用把一个 32 位字从源拷到目的"),
    ("dec_histogram.comp", "d3d12_internal_spirv_dec_histogram",
     "D3D12_INTERNAL_SPIRV_DEC_HISTOGRAM_SIZE",
     "d3d12_internal_spirv_dec_histogram_push_offsets",
     "解码直方图：清零 256 个分箱，或把一幅面的一个分量累计进分箱"),
    ("video_copy_rows.comp", "d3d12_internal_spirv_video_copy_rows",
     "D3D12_INTERNAL_SPIRV_VIDEO_COPY_ROWS_SIZE",
     "d3d12_internal_spirv_video_copy_rows_push_offsets",
     "视频解码的原生缓冲按行整字拷贝：一个调用把一个 32 位字从源的一块拷到目的"
     "的一块"),
    ("sfb_encode_min_mip.comp", "d3d12_internal_spirv_sfb_encode_min_mip",
     "D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_SIZE",
     "d3d12_internal_spirv_sfb_encode_min_mip_push_offsets",
     "采样器反馈 MinMip 编码（图像源）：读解码后的最小 mip 图，写反馈图的一个纹素"),
    ("sfb_encode_min_mip_buffer.comp",
     "d3d12_internal_spirv_sfb_encode_min_mip_buffer",
     "D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIN_MIP_BUFFER_SIZE",
     "d3d12_internal_spirv_sfb_encode_min_mip_buffer_push_offsets",
     "采样器反馈 MinMip 编码（缓冲源）：读紧排的 R8_UINT 缓冲，写反馈图的一个纹素"),
    ("sfb_encode_mip_used.comp", "d3d12_internal_spirv_sfb_encode_mip_used",
     "D3D12_INTERNAL_SPIRV_SFB_ENCODE_MIP_USED_SIZE",
     "d3d12_internal_spirv_sfb_encode_mip_used_push_offsets",
     "采样器反馈 MipRegionUsed 编码的一级：置或清自身 4 位并清邻居位"),
    ("sfb_decode_min_mip.comp", "d3d12_internal_spirv_sfb_decode_min_mip",
     "D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_SIZE",
     "d3d12_internal_spirv_sfb_decode_min_mip_push_offsets",
     "采样器反馈 MinMip 解码到图像：取四邻与逐级扩展，写 R8_UINT 存储图像"),
    ("sfb_decode_min_mip_buffer.comp",
     "d3d12_internal_spirv_sfb_decode_min_mip_buffer",
     "D3D12_INTERNAL_SPIRV_SFB_DECODE_MIN_MIP_BUFFER_SIZE",
     "d3d12_internal_spirv_sfb_decode_min_mip_buffer_push_offsets",
     "采样器反馈 MinMip 解码到缓冲：同上的解码算式，写紧排的 R8_UINT 字"),
    ("sfb_decode_mip_used.comp", "d3d12_internal_spirv_sfb_decode_mip_used",
     "D3D12_INTERNAL_SPIRV_SFB_DECODE_MIP_USED_SIZE",
     "d3d12_internal_spirv_sfb_decode_mip_used_push_offsets",
     "采样器反馈 MipRegionUsed 解码到图像：一级的一位写 0xFF 或 0"),
    ("indirect_rays_count.comp", "d3d12_internal_spirv_indirect_rays_count",
     "D3D12_INTERNAL_SPIRV_INDIRECT_RAYS_COUNT_SIZE",
     "d3d12_internal_spirv_indirect_rays_count_push_offsets",
     "带计数缓冲的间接光追派发：按计数把 104 字节的命令参数整份复制，其余条写 0"),
)

# glslangValidator 的参数：Vulkan 语义（-V）加目标环境 vulkan1.3；入口名用
# GLSL 默认的 main。
GLSLANG_ARGS = ["-V", "--target-env", "vulkan1.3"]

# 编码条数：码流数组每行 8 个 32 位字（32 字节）。

# SPIR-V 码流里本脚本要读的指令：OpTypePointer、OpTypeStruct、OpVariable、
# OpMemberDecorate；偏移装饰与推常量存储类。
OP_TYPE_POINTER = 32
OP_TYPE_STRUCT = 30
OP_VARIABLE = 59
OP_MEMBER_DECORATE = 72
DECORATION_OFFSET = 35
STORAGE_PUSH_CONSTANT = 9


def compile_shader(glslang, source):
    """把一份 GLSL 编成 SPIR-V，返回码流字节。编译失败时抛 RuntimeError。"""
    fd, spv_path = tempfile.mkstemp(suffix=".spv")
    os.close(fd)
    try:
        cmd = [glslang] + GLSLANG_ARGS + ["-o", spv_path, source]
        try:
            run = subprocess.run(cmd, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE)
        except OSError as e:
            raise RuntimeError("cannot run %s: %s" % (glslang, e))
        if run.returncode != 0:
            raise RuntimeError("%s failed on %s (exit %d):\n%s%s" % (
                glslang, source, run.returncode,
                run.stdout.decode("utf-8", "replace"),
                run.stderr.decode("utf-8", "replace")))
        with open(spv_path, "rb") as f:
            return f.read()
    finally:
        os.remove(spv_path)


def push_constant_offsets(spirv, source):
    """读码流里 push_constant 块各成员的 Offset 装饰，返回偏移列表。

    块的定位：码流里恰有一个存储类为 PushConstant 的 OpVariable，它的结果
    类型是 OpTypePointer，指向的结构体就是推常量块；成员偏移取指向该结构体
    的 OpMemberDecorate。码流不合式（变量多于一个、类型对不上、装饰不全）
    时抛 RuntimeError：这是生成侧与 GLSL 的一致性问题，宁可不生成。
    """
    words = struct.unpack("<%dI" % (len(spirv) // 4), spirv)
    pointers = {}   # OpTypePointer 的结果 id -> 指向的类型 id
    structs = {}    # OpTypeStruct 的结果 id -> 成员类型 id 列表
    members = {}    # 结构体 id -> [(成员序号, Offset 装饰值)]
    push_type = None

    i = 5  # 跳过 5 个字的码流头
    while i < len(words):
        op = words[i] & 0xFFFF
        wc = words[i] >> 16
        # 一条指令至少占 1 个字（OpReturn 这类只有操作码）；字数为 0 或越过
        # 码流末尾才是不合式。
        if wc == 0 or i + wc > len(words):
            raise RuntimeError("%s: malformed SPIR-V instruction at word %d"
                               % (source, i))
        if op == OP_TYPE_POINTER and wc >= 4:
            # OpTypePointer：结果 id、存储类、指向的类型。
            pointers[words[i + 1]] = words[i + 3]
        elif op == OP_TYPE_STRUCT:
            structs[words[i + 1]] = list(words[i + 2:i + wc])
        elif op == OP_VARIABLE and wc >= 4 and words[i + 3] == STORAGE_PUSH_CONSTANT:
            if push_type is not None:
                raise RuntimeError("%s: more than one push constant variable"
                                   % source)
            push_type = words[i + 1]
        elif op == OP_MEMBER_DECORATE and wc >= 5 and words[i + 3] == DECORATION_OFFSET:
            members.setdefault(words[i + 1], []).append((words[i + 2],
                                                         words[i + 4]))
        i += wc

    if push_type is None:
        raise RuntimeError("%s: no push constant variable in the module"
                           % source)
    pointee = pointers.get(push_type)
    if pointee is None or pointee not in structs:
        raise RuntimeError("%s: the push constant variable's type is not a "
                           "pointer to a struct" % source)
    offsets = sorted(members.get(pointee, []))
    if len(offsets) != len(structs[pointee]) or \
            [m for m, _ in offsets] != list(range(len(structs[pointee]))):
        raise RuntimeError("%s: the push constant block is missing Offset "
                           "decorations" % source)
    values = [o for _, o in offsets]
    if any(b <= a for a, b in zip(values, values[1:])):
        raise RuntimeError("%s: the push constant offsets are not increasing"
                           % source)
    return values


def word_lines(data, per_line=8, indent="   "):
    """把码流按小端拼成 32 位字，排成 C 初始化器的各行。

    SPIR-V 码流按 32 位字解析（vk_spirv_to_nir 收 const uint32_t *）；数组
    声明为 uint32_t，C 保证它按 4 字节对齐，按字节数组存放时不保证。码流的
    字节数不是 4 的倍数说明 glslang 的输出不合式，抛 RuntimeError。
    """
    if len(data) % 4 != 0:
        raise RuntimeError("SPIR-V size %u is not a multiple of 4" % len(data))
    words = struct.unpack("<%dI" % (len(data) // 4), data)
    lines = []
    for start in range(0, len(words), per_line):
        chunk = words[start:start + per_line]
        lines.append(indent + ", ".join("0x%08x" % w for w in chunk) + ",")
    return "\n".join(lines)


def generate(glslang):
    """编译十九份 GLSL，返回整份头文件的文本。"""
    out = []
    out.append("""/*
 * Copyright © 2026 Meari
 * Copyright 2016-2024 the vkd3d-proton project authors (see the file AUTHORS for a
 * complete list)
 * SPDX-License-Identifier: MIT AND LGPL-2.1-or-later
 */""")
    out.append("")
    out.append("""/*
 * 十九份内部计算着色器的 SPIR-V 码流（模块文档
 * rk3588gpu-win/docs/d3d12/commands/dispatch/design.md 的"内部计算着色器"一节；
 * GLSL 源在同目录 internal_shaders/）。
 *
 * 由脚本生成，不要手改。重新生成的命令（在 mesa 源码树根执行；glslang 的
 * 路径按本机的 Vulkan SDK 写）：
 *   python -I src/panfrost/d3d12/internal_shaders/gen_internal_spirv.py \\
 *       --glslang C:\\VulkanSDK\\1.4.363.0\\Bin\\glslangValidator.exe \\
 *       --out src/panfrost/d3d12/d3d12_internal_spirv.h
 * 校验已提交的文件与生成结果一致：同一命令加 --check。
 *
 * 每份码流由 glslangValidator -V --target-env vulkan1.3 从 GLSL 编出，入口名
 * main；数组按 32 位字给出（码流按小端拼字，uint32_t 数组保证 4 字节对齐），
 * 大小宏按字节，运行时交后端表的 shader_compile（推常量字节数取
 * d3d12_internal_shader.h 对应结构体的大小）。每份另附 push_constant 块各
 * 成员的字节偏移（从码流的 OpMemberDecorate 读出）：除 video_copy_words 外，
 * 各份与 d3d12_internal_shader.h 的结构体由单测 d3d12_internal_shader_test.c
 * 逐成员核对；video_copy_words 一份由 d3d12_internal_shader.h 中 struct
 * d3d12_internal_video_copy_push 的 static_assert 与本脚本的 --check 核对。
 *
 * 许可：sfb_ 开头的六份由移植自 vkd3d-proton 的 GLSL 编出（来源与版权见
 * internal_shaders/sfb_common.glsl 的文件头），这六个数组按 SPDX 行的后一项
 * 发布；其余各份按 MIT。
 */""")
    out.append("")
    out.append("#ifndef D3D12_INTERNAL_SPIRV_H")
    out.append("#define D3D12_INTERNAL_SPIRV_H")
    out.append("")
    out.append("#include <stdint.h>")
    out.append("")
    out.append("#define D3D12_INTERNAL_SPIRV_ENTRY_POINT \"main\"")
    out.append("")
    for source, array, size_macro, offsets_name, note in SHADERS:
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), source)
        spirv = compile_shader(glslang, path)
        offsets = push_constant_offsets(spirv, source)
        out.append("/* %s（%s，%u 字节）。 */" % (note, source, len(spirv)))
        out.append("#define %s %uu" % (size_macro, len(spirv)))
        out.append("static const uint32_t %s[%s / 4u] = {" % (array,
                                                            size_macro))
        out.append(word_lines(spirv))
        out.append("};")
        out.append("")
        out.append("/* %s 的推常量块成员偏移（%u 个成员，按码流抄录）。 */"
                   % (source, len(offsets)))
        out.append("static const uint16_t %s[%u] = {" % (offsets_name,
                                                         len(offsets)))
        out.append("   " + ", ".join("%u" % o for o in offsets) + ",")
        out.append("};")
        out.append("")
    out.append("#endif /* D3D12_INTERNAL_SPIRV_H */")
    return "\n".join(out) + "\n"


def main():
    parser = argparse.ArgumentParser(
        description="生成 d3d12_internal_spirv.h（--check 与已提交的文件比对）")
    parser.add_argument("--glslang", required=True,
                        help="glslangValidator.exe 的路径")
    parser.add_argument("--out", default=None,
                        help="生成的头文件路径（缺省为本脚本目录的上级）")
    parser.add_argument("--check", action="store_true",
                        help="不写文件，只与 --out 指向的文件比对")
    args = parser.parse_args()

    if not os.path.isfile(args.glslang):
        print("gen_internal_spirv.py: glslang not found: %s" % args.glslang,
              file=sys.stderr)
        return 2
    out_path = args.out
    if out_path is None:
        out_path = os.path.join(
            os.path.dirname(os.path.abspath(__file__)), OUTPUT_NAME)

    try:
        text = generate(args.glslang)
    except RuntimeError as e:
        print("gen_internal_spirv.py: %s" % e, file=sys.stderr)
        return 2

    if args.check:
        try:
            with open(out_path, "rb") as f:
                have = f.read().decode("utf-8")
        except OSError as e:
            print("gen_internal_spirv.py: cannot read %s: %s"
                  % (out_path, e), file=sys.stderr)
            return 2
        if have != text:
            print("gen_internal_spirv.py: %s does not match the generated "
                  "content; regenerate it with the command in the file header"
                  % out_path, file=sys.stderr)
            return 1
        print("gen_internal_spirv.py: %s matches the generated content"
              % out_path)
        return 0

    with open(out_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print("gen_internal_spirv.py: wrote %s" % out_path)
    return 0


if __name__ == "__main__":
    sys.exit(main())
