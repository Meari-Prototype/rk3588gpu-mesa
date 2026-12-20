# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VK-CMD-RAYQ

# 编码、头部、拷贝、更新与可视化解码五份计算着色器在构建时由 glslang 编成
# *.spv.h，生成的头由 C 一侧的构建操作表包含。结构照 Turnip 的同名文件
# （mesa:src/freedreno/vulkan/bvh/meson.build）：非 AMD 驱动从公共运行时的
# vk_bvh_include_dir、vk_bvh_includes 与 vk_glsl_shader_preamble 取中间表示的头、
# 依赖与扩展声明，自己只多给一份包含方向。公共运行时的那几个变量由
# src/vulkan/runtime/bvh/meson.build 在本目录之前定义。
#
# 与 RADV 的同名文件不同处：不传 glslang 的 --depfile（Turnip 也不传，改由
# depend_files 列出全部头），也不传 -I 到 src/compiler/spirv（本驱动的五份着色器
# 不用 MesaInternal 的 spirv 指令）。

# 源文件，输出名
bvh_shaders = [
  ['encode.comp', 'encode'],
  ['header.comp', 'header'],
  ['copy.comp', 'copy'],
  ['update.comp', 'update'],
  ['decode.comp', 'decode'],
  ['omm_build.comp', 'omm_build'],
]

pan_bvh_include_dir = dir_source_root + '/src/panfrost/vulkan/bvh'

pan_bvh_includes = files(
  'pan_bvh.h',
  'pan_build_interface.h',
  'pan_omm.h',
)

bvh_spv = []
foreach s : bvh_shaders
  command = [
    prog_glslang, '-V', '-I' + vk_bvh_include_dir, '-I' + pan_bvh_include_dir,
    '--target-env', 'spirv1.5', '-x', '-o', '@OUTPUT@', '@INPUT@',
  ]
  command += glslang_quiet
  command += vk_glsl_shader_preamble

  bvh_spv += custom_target(
    s[1] + '.spv.h',
    input : s[0],
    output : s[1] + '.spv.h',
    command : command,
    depend_files : [vk_bvh_includes, pan_bvh_includes],
  )
endforeach
