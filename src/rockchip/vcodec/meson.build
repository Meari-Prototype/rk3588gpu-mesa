# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-REG

# VDPU381 解码寄存器库：纯 C，只含标准头、<windows.h>、<dxva.h> 与主仓库
# driver/ 的 rk3588gpu_wddm.h；输入 DXVA 结构，输出寄存器写表。D3D 用户态
# 驱动与 vdecprobe 共用这一份源码，不依赖 mesa 的 util/、gallium 与 panfrost。
#
# 共享头的目录取根 meson.build 的 rk3588gpu_drv_dir（选项 rk3588gpu-driver-dir，
# 缺省为主仓库 driver/）。
drv_dir = rk3588gpu_drv_dir
if not import('fs').is_file(drv_dir / 'rk3588gpu_wddm.h')
  error('rkvcodec: rk3588gpu_wddm.h not found in @0@ (the driver/ directory of the gpu-win repository)'.format(drv_dir))
endif

rkvcodec_inc = include_directories('.')
rkvcodec_extra_args = ['-I' + drv_dir]

# 本库的源文件表。
rkvcodec_sources = files(
  'vcodec_regs.c',
  'vcodec_wtab.c',
  'vcodec_layout.c',
  'vcodec_vp9_layout.c',
  'vcodec_vp9_probs.c',
  'vcodec_vp9_ctx.c',
  'vcodec_vp9_hdr.c',
  'vcodec_vp9_delta.c',
  'vcodec_vp9_state.c',
  'vcodec_vp9.c',
  'vcodec_h264_cabac.c',
  'vcodec_h264_pps.c',
  'vcodec_h264_scl.c',
  'vcodec_h264_rps.c',
  'vcodec_h264_slice.c',
  'vcodec_h264.c',
  'vcodec_hevc_layout.c',
  'vcodec_hevc_cabac.c',
  'vcodec_hevc_pps.c',
  'vcodec_hevc_scl.c',
  'vcodec_hevc_slice.c',
  'vcodec_hevc_rps.c',
  'vcodec_hevc_refs.c',
  'vcodec_hevc.c',
  'vcodec_av1_layout.c',
  'vcodec_av1_cdf_data.c',
  'vcodec_av1_cdf.c',
  'vcodec_av1_state.c',
  'vcodec_av1_frame.c',
  'vcodec_av1_tile.c',
  'vcodec_av1_filter.c',
  'vcodec_av1_refs.c',
  'vcodec_av1_mfmv.c',
  'vcodec_av1_gm.c',
  'vcodec_av1_fg_data.c',
  'vcodec_av1_fg.c',
  'vcodec_av1_pp.c',
  'vcodec_av1.c',
  'vcodec_vdpu121.c',
  # MPEG-1/2 解码的源文件
  'vcodec_mpeg2_qm.c',
  'vcodec_mpeg2.c',
  # MPEG-4 Part 2 解码的源文件
  'vcodec_mpeg4.c',
  # VP8 解码的源文件
  'vcodec_vp8_hdr.c',
  'vcodec_vp8_probs.c',
  'vcodec_vp8.c',
  # JPEG 解码的源文件
  'vcodec_jpeg_tbl.c',
  'vcodec_jpeg.c',
)

lib_rkvcodec = static_library(
  'rkvcodec',
  rkvcodec_sources,
  include_directories : [rkvcodec_inc],
  c_args : rkvcodec_extra_args,
  gnu_symbol_visibility : 'hidden',
  build_by_default : true,
)

idep_rkvcodec = declare_dependency(
  include_directories : [rkvcodec_inc],
  link_with : lib_rkvcodec,
  compile_args : rkvcodec_extra_args,
)

# 主机单测只在 x64 跑：arm64 是交叉档，meson test 要用 exe wrapper。写表与
# 寄存器字段的用例在主机上就能全部核对，不需要设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test('rkvcodec_regs',
    executable(
      'vcodec_regs_test',
      files('vcodec_regs_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_wtab',
    executable(
      'vcodec_wtab_test',
      files('vcodec_wtab_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_hevc',
    executable(
      'vcodec_hevc_test',
      files('vcodec_hevc_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_hevc_rps',
    executable(
      'vcodec_hevc_rps_test',
      files('vcodec_hevc_rps_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_hevc_vectors',
    executable(
      'vcodec_hevc_vectors_test',
      files('vcodec_hevc_vectors_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_av1',
    executable(
      'vcodec_av1_test',
      files('vcodec_av1_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_av1_state',
    executable(
      'vcodec_av1_state_test',
      files('vcodec_av1_state_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_av1_frame',
    executable(
      'vcodec_av1_frame_test',
      files('vcodec_av1_frame_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_av1_gm',
    executable(
      'vcodec_av1_gm_test',
      files('vcodec_av1_gm_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_av1_cdf',
    executable(
      'vcodec_av1_cdf_test',
      files('vcodec_av1_cdf_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_av1_fg',
    executable(
      'vcodec_av1_fg_test',
      files('vcodec_av1_fg_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_av1_vectors',
    executable(
      'vcodec_av1_vectors_test',
      files('vcodec_av1_vectors_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_layout',
    executable(
      'vcodec_layout_test',
      files('vcodec_layout_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_vp9',
    executable(
      'vcodec_vp9_test',
      files('vcodec_vp9_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_vp9_state',
    executable(
      'vcodec_vp9_state_test',
      files('vcodec_vp9_state_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_vp9_build',
    executable(
      'vcodec_vp9_build_test',
      files('vcodec_vp9_build_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_vp9_hdr',
    executable(
      'vcodec_vp9_hdr_test',
      files('vcodec_vp9_hdr_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_h264',
    executable(
      'vcodec_h264_test',
      files('vcodec_h264_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_h264_vectors',
    executable(
      'vcodec_h264_vectors_test',
      files('vcodec_h264_vectors_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_vp9_vectors',
    executable(
      'vcodec_vp9_vectors_test',
      files('vcodec_vp9_vectors_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )

  test('rkvcodec_vdpu121',
    executable(
      'vcodec_vdpu121_test',
      files('vcodec_vdpu121_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )
  # MPEG-1/2 解码的单测
  test('rkvcodec_mpeg2',
    executable(
      'vcodec_mpeg2_test',
      files('vcodec_mpeg2_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )
  # MPEG-4 Part 2 解码的单测
  test('rkvcodec_mpeg4',
    executable(
      'vcodec_mpeg4_test',
      files('vcodec_mpeg4_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )
  # VP8 解码的单测
  test('rkvcodec_vp8',
    executable(
      'vcodec_vp8_test',
      files('vcodec_vp8_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )
  # JPEG 解码的单测
  test('rkvcodec_jpeg',
    executable(
      'vcodec_jpeg_test',
      files('vcodec_jpeg_test.c'),
      include_directories : [rkvcodec_inc],
      c_args : rkvcodec_extra_args,
      link_with : [lib_rkvcodec],
    ),
    suite : ['rkvcodec'],
  )
endif
