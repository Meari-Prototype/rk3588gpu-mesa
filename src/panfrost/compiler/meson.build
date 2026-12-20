# Copyright © 2025 Collabora, Ltd.
# SPDX-License-Identifier: MIT

libpanfrost_compiler_files = files(
  'pan_compiler.c',
  'pan_compiler.h',
  'pan_nir_collect_varyings.c',
  'pan_nir_dump.c',
  'pan_nir_dump.h',
  'pan_nir_lower_frag_coord_zw.c',
  'pan_nir_lower_framebuffer.c',
  'pan_nir_lower_fs_outputs.c',
  'pan_nir_lower_helper_invocation.c',
  'pan_nir_lower_image_index.c',
  'pan_nir_lower_image_64bit.c',
  'pan_nir_lower_image_ms.c',
  'pan_nir_lower_noperspective.c',
  'pan_nir_lower_sample_position.c',
  'pan_nir_lower_store_component.c',
  'pan_nir_lower_texel_buffer_index.c',
  'pan_nir_lower_vertex_id.c',
  'pan_nir_lower_viewport_index.c',
  'pan_nir_lower_xfb.c',
  'pan_nir_poly.c',
)

subdir('bifrost')
subdir('midgard')

libpanfrost_compiler = static_library(
  'panfrost_compiler',
  [libpanfrost_compiler_files],
  include_directories : [inc_include, inc_src],
  dependencies: [idep_nir, idep_mesautil],
  link_with: [libpanfrost_midgard, libpanfrost_bifrost],
  c_args : [no_override_init_args],
  gnu_symbol_visibility : 'hidden',
  build_by_default : false,
)

# rk3588gpu-win：这两组 C++ 测试在 Windows（clang-cl/MSVC ABI）编不过：用了 POSIX 的 open_memstream，且 MSVC ABI 的枚举
# 底层类型是 int，compiler.h 里 `.value = <枚举>` 在 C++ 里成了收窄错误。只在 Windows 上不编，测试本身不改。
if with_tests and host_machine.system() != 'windows'
  subdir('bifrost/test')
  subdir('bifrost/valhall/test')
endif

# rk3588gpu-win：Valhall 子组 shuffle 编法的单测（16 位与 32 位、常数与逐车道不同的下标、
# 子组 16 与子组 8）。C 写成，Windows 主机上也编，与上面两组 C++ 测试分开注册。
if with_tests
  test(
    'bifrost_shuffle',
    executable(
      'bifrost_shuffle_test',
      files('bifrost/test/test-shuffle-clper.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：纹理与图像结果 16 位折叠的单测。用 nir_builder 建计算程序，编出二进制
  # 后反汇编，核对纹理与图像指令的结果宽度、寄存器格式与剩下的 16/32 位转换。
  test(
    'bifrost_16bit_tex_image',
    executable(
      'bifrost_16bit_tex_image_test',
      files('bifrost/test/test-16bit-tex-image.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：同位宽浮点/整数转换消除（bi_optimize_nir 的 nir_lower_pack 后
  # 代数优化不动点循环）与指令选择兜底（bi_emit_alu f2f32/f2f16/i2i16/u2u16）的单测。
  test(
    'bifrost_same_bitsize_cast',
    executable(
      'bifrost_same_bitsize_cast_test',
      files('bifrost/test/test-same-bitsize-cast.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：循环计数调度（bi_iterator_schedule）的单测。用 bi_builder 直接造一个
  # 循环体的块，调度之后按指令在块里的位置核对。
  test(
    'bifrost_iterator_schedule',
    executable(
      'bifrost_iterator_schedule_test',
      files('bifrost/test/test-iterator-schedule.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_valhall],
      dependencies : [idep_nir, idep_mesautil, idep_bi_opcodes_h, idep_bi_builder_h, idep_valhall_enums_h],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：压力调度（bi_pressure_schedule）访存依赖的单测。用 bi_builder 直接
  # 造一个块，按依赖图的可达关系核对读、写、原子操作与屏障的先后，并核对调度
  # 之后的次序。
  test(
    'bifrost_pressure_schedule',
    executable(
      'bifrost_pressure_schedule_test',
      files('bifrost/test/test-pressure-schedule.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_valhall],
      dependencies : [idep_nir, idep_mesautil, idep_bi_opcodes_h, idep_bi_builder_h, idep_valhall_enums_h],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：出 SSA 时 phi 的块内替换的单测。用 bi_builder 直接造中间表示，调
  # bi_out_of_ssa 之后逐条指令核对操作数。
  test(
    'bifrost_out_of_ssa',
    executable(
      'bifrost_out_of_ssa_test',
      files('bifrost/test/test-out-of-ssa.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_valhall],
      dependencies : [idep_nir, idep_mesautil, idep_bi_opcodes_h, idep_bi_builder_h, idep_valhall_enums_h],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：活跃性分析的结果不影响其后各步的单测（调试构建里 bi_validate 会多做
  # 几次活跃性分析）。用 bi_builder 直接造中间表示，核 ssa_max_live 每次从头求，
  # CSE、双纹理合并与取优的剪枝都不看源上的 kill_ssa。
  test(
    'bifrost_liveness_state',
    executable(
      'bifrost_liveness_state_test',
      files('bifrost/test/test-liveness-state.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_valhall],
      dependencies : [idep_nir, idep_mesautil, idep_bi_opcodes_h, idep_bi_builder_h, idep_valhall_enums_h],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：SSA 预溢出（bi_spill_ssa）的单测。用 bi_builder 直接造寄存器需求
  # 高于上限的中间表示，预溢出之后逐条指令核对存与取，并用溢出自检核一遍。
  test(
    'bifrost_spill_ssa',
    executable(
      'bifrost_spill_ssa_test',
      files('bifrost/test/test-spill-ssa.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_valhall],
      dependencies : [idep_nir, idep_mesautil, idep_bi_opcodes_h, idep_bi_builder_h, idep_valhall_enums_h],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：Valhall 拆分 64 位源降级（va_lower_split_64bit）在 SSA 预溢出之后的
  # 单测。用 bi_builder 直接造带线程栈 phi 的中间表示，核这种 phi 的目的不进按
  # SSA 编号取下标的写出指令表，地址两半的配对仍然判。
  test(
    'bifrost_lower_split_64bit',
    executable(
      'bifrost_lower_split_64bit_test',
      files('bifrost/test/test-lower-split-64bit.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_valhall],
      dependencies : [idep_nir, idep_mesautil, idep_bi_opcodes_h, idep_bi_builder_h, idep_valhall_enums_h],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：Valhall 线程栈溢出偏移（含 >= 0x8000 的 32 KB 以上偏移）的单测。
  # 构造 0x7ff0、0x8000、0x10000 下的直接存取、SSA 预溢出与 LCRA 逐次溢出，
  # 经寄存器分配与 Valhall 打包核对指令与立即数，并核 bi_spill_check 自检。
  test(
    'bifrost_spill_offset',
    executable(
      'bifrost_spill_offset_test',
      files('bifrost/test/test-spill-offset.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_valhall],
      dependencies : [idep_nir, idep_mesautil, idep_bi_opcodes_h, idep_bi_builder_h, idep_valhall_enums_h],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：着色器转储（环境变量 PAN_NIR_DUMP_DIR）的重放工具。在电脑上重编开发板
  # 取回的 .pnir 文件，核对二进制散列并把编译统计写成 CSV。
  pan_nir_replay = executable(
    'pan_nir_replay',
    files('pan_nir_replay.c'),
    c_args : [c_msvc_compat_args, no_override_init_args],
    gnu_symbol_visibility : 'hidden',
    include_directories : [inc_include, inc_src],
    dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    link_with : [libpanfrost_compiler],
  )

  # rk3588gpu-win：转储写入、读回与重放的单测。样本写在构建目录下；第二个参数让它
  # 另核对上面这个工具的输出与退出码；第三个参数是源码树里的一份真实样本
  # （驱动的编译路径写出的转储，文件名是造转储时的散列）其后的两份转储与真实
  # 样本一起核 IR 验证开与关时编出的二进制相同（一个不溢出、一个溢出的着色器，
  # 编译器改掉这一处缺陷之前两种情况下都不同）。
  pan_nir_replay_test = executable(
    'pan_nir_replay_test',
    files('bifrost/test/test-nir-replay.c'),
    c_args : [c_msvc_compat_args, no_override_init_args],
    gnu_symbol_visibility : 'hidden',
    include_directories : [inc_include, inc_src],
    dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    link_with : [libpanfrost_compiler],
  )
  test(
    'pan_nir_replay',
    pan_nir_replay_test,
    args : [
      meson.current_build_dir() / 'pan_nir_replay_samples',
      pan_nir_replay,
      files('bifrost/test/57df1c268176fb3f.pnir'),
      files('bifrost/test/818285f6ef8a606c.pnir'),
      files('bifrost/test/bc0106038c478877.pnir'),
    ],
    suite : ['panfrost'],
  )

  # rk3588gpu-win：同一支单测在关掉 SSA 预溢出时再运行一次，只核对溢出的细分统计。
  # 编译器在一个进程里只读一次 BIFROST_MESA_DEBUG，所以另注册一条。
  test(
    'pan_nir_replay_nossara',
    pan_nir_replay_test,
    env : ['BIFROST_MESA_DEBUG=nossara'],
    suite : ['panfrost'],
  )

  # rk3588gpu-win：暂存区大小与对齐（pan_scratch_layout.h，nir_lower_vars_to_scratch
  # 的 size/align 回调）的单测。开发板 llama.cpp 的 mul_mat_vecq 把 uint[2048] 的查表
  # 放进局部变量，按 vec4 的 16 字节步长排正好 32 KiB，一次溢出就让每线程栈进位到
  # 64 KiB、整块 TLS 0x98000000 字节；这里按开发板那几张表核对自然步长，同时核对不能
  # 放宽的类型（vec3 的 12 字节、结构体、64 位元素的向量）没有被放宽或截断。
  test(
    'bifrost_scratch_layout',
    executable(
      'bifrost_scratch_layout_test',
      files('bifrost/test/test-scratch-layout.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_valhall],
      dependencies : [idep_nir, idep_mesautil],
      link_with : [libpanfrost_compiler],
    ),
    suite : ['panfrost'],
  )
endif
