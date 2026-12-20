# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-D11V-RGA

# IEP2 去隔行写表库：纯 C，只含 C 标准头与主仓库 driver/ 的契约头
# rk3588gpu_wddm.h、video_wtab.h；输入一次 I5O2 作业，输出 60 条寄存器写表。
# D3D11、D3D9 与 D3D12 的用户态驱动共用这一份源码，不依赖 mesa 的 util/、
# gallium 与 panfrost。
#
# 契约头的目录取根 meson.build 的 rk3588gpu_drv_dir（选项 rk3588gpu-driver-dir，
# 缺省为主仓库 driver/）。
drv_dir = rk3588gpu_drv_dir
if not import('fs').is_file(drv_dir / 'rk3588gpu_wddm.h')
  error('rkiep2: rk3588gpu_wddm.h not found in @0@ (the driver/ directory of the gpu-win repository)'.format(drv_dir))
endif

rkiep2_inc = include_directories('.')
rkiep2_extra_args = ['-I' + drv_dir]

# 库的源文件：写表与会话。
rkiep2_sources = files(
  'iep2_wtab.c',
  'iep2_session.c',
)

lib_rkiep2 = static_library(
  'rkiep2',
  rkiep2_sources,
  include_directories : [rkiep2_inc],
  c_args : rkiep2_extra_args,
  gnu_symbol_visibility : 'hidden',
  build_by_default : true,
)

idep_rkiep2 = declare_dependency(
  include_directories : [rkiep2_inc],
  link_with : lib_rkiep2,
  compile_args : rkiep2_extra_args,
)

# 主机单测只在 x64 跑：arm64 是交叉档，meson test 要用 exe wrapper。写表与会话的用例
# 在主机上就能全部核对，不需要设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test('rkiep2_wtab',
    executable(
      'rkiep2_wtab_test',
      files('iep2_wtab_test.c'),
      include_directories : [rkiep2_inc],
      c_args : rkiep2_extra_args,
      link_with : [lib_rkiep2],
    ),
    suite : ['rkiep2'],
  )

  test('rkiep2_session',
    executable(
      'rkiep2_session_test',
      files('iep2_session_test.c'),
      include_directories : [rkiep2_inc],
      c_args : rkiep2_extra_args,
      link_with : [lib_rkiep2],
    ),
    suite : ['rkiep2'],
  )
endif
