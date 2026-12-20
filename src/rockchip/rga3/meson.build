# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-D11V-RGA

# RGA3 写表库：纯 C，只含 C 标准头与主仓库 driver/ 的契约头 rk3588gpu_wddm.h、
# video_wtab.h；输入一次二维处理请求，输出命令段的 48 个寄存器值。D3D11、
# D3D9 与 D3D12 的用户态驱动共用这一份源码，不依赖 mesa 的 util/、gallium
# 与 panfrost。
#
# 契约头的目录取根 meson.build 的 rk3588gpu_drv_dir（选项 rk3588gpu-driver-dir，
# 缺省为主仓库 driver/）。
rga3_drv_dir = rk3588gpu_drv_dir
if not import('fs').is_file(rga3_drv_dir / 'rk3588gpu_wddm.h')
  error('rkrga3: rk3588gpu_wddm.h not found in @0@ (the driver/ directory of the gpu-win repository)'.format(rga3_drv_dir))
endif

rkrga3_inc = include_directories('.')
rkrga3_extra_args = ['-I' + rga3_drv_dir]

# RGA3 写表库的六个源文件。
rkrga3_sources = files(
  'rga3_format.c',
  'rga3_table.c',
  'rga3_win.c',
  'rga3_ovlp.c',
  'rga3_wr.c',
  'rga3_build.c',
)

lib_rkrga3 = static_library(
  'rkrga3',
  rkrga3_sources,
  include_directories : [rkrga3_inc],
  c_args : rkrga3_extra_args,
  gnu_symbol_visibility : 'hidden',
  build_by_default : true,
)

idep_rkrga3 = declare_dependency(
  include_directories : [rkrga3_inc],
  link_with : lib_rkrga3,
  compile_args : rkrga3_extra_args,
)

# 主机单测只在 x64 跑：arm64 是交叉档，meson test 要用 exe wrapper。格式表、
# 表面核对与写表的用例在主机上就能全部核对，不需要设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test('rkrga3_format',
    executable(
      'rga3_format_test',
      files('rga3_format_test.c'),
      include_directories : [rkrga3_inc],
      c_args : rkrga3_extra_args,
      link_with : [lib_rkrga3],
    ),
    suite : ['rkrga3'],
  )

  test('rkrga3_table',
    executable(
      'rga3_table_test',
      files('rga3_table_test.c'),
      include_directories : [rkrga3_inc],
      c_args : rkrga3_extra_args,
      link_with : [lib_rkrga3],
    ),
    suite : ['rkrga3'],
  )

  test('rkrga3_win',
    executable(
      'rga3_win_test',
      files('rga3_win_test.c'),
      include_directories : [rkrga3_inc],
      c_args : rkrga3_extra_args,
      link_with : [lib_rkrga3],
    ),
    suite : ['rkrga3'],
  )

  test('rkrga3_ovlp',
    executable(
      'rga3_ovlp_test',
      files('rga3_ovlp_test.c'),
      include_directories : [rkrga3_inc],
      c_args : rkrga3_extra_args,
      link_with : [lib_rkrga3],
    ),
    suite : ['rkrga3'],
  )

  test('rkrga3_build',
    executable(
      'rga3_build_test',
      files('rga3_build_test.c'),
      include_directories : [rkrga3_inc],
      c_args : rkrga3_extra_args,
      link_with : [lib_rkrga3],
    ),
    suite : ['rkrga3'],
  )
endif
