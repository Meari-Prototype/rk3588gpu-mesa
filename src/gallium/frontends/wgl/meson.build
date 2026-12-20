# Copyright © 2018 Intel Corporation
# SPDX-License-Identifier: MIT

inc_wgl = include_directories('.')

_wgl_deps = [idep_xmlconfig, driver_zink, idep_mesautilformat]
if with_gallium_zink
  _wgl_deps += idep_vulkan_wsi_defines
endif

files_libwgl = files(
  'stw_context.c',
  'stw_device.c',
  'stw_dxinterop_copy.c',
  'stw_dxinterop_rules.h',
  'stw_dxinterop_staging.c',
  'stw_dxinterop_sync.c',
  'stw_ext_context.c',
  'stw_ext_dxinterop.c',
  'stw_ext_dxinterop.h',
  'stw_ext_extensionsstring.c',
  'stw_ext_interop.c',
  'stw_ext_pbuffer.c',
  'stw_ext_pixelformat.c',
  'stw_ext_rendertexture.c',
  'stw_ext_swapinterval.c',
  'stw_framebuffer.c',
  'stw_getprocaddress.c',
  'stw_image.c',
  'stw_nopfuncs.c',
  'stw_nopfuncs.h',
  'stw_pixelformat.c',
  'stw_st.c',
  'stw_tls.c',
)

if target_machine.system().startswith('Gaming.Xbox')
  files_libwgl += files('stw_gdishim.c')
endif

libwgl = static_library(
  'wgl',
  files_libwgl,
  c_args : [
    '-D_GDI32_',             # prevent wgl* being declared __declspec(dllimport)
  ],
  include_directories : [
    inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_mesa,
  ],
  dependencies : _wgl_deps,
)

# WGL_NV_DX_interop 的判定单测。只编判定头，不链接 D3D 与 GL。判定头包含
# windows.h，只能在 Windows 上编；单测是可执行文件，只在 x64 构建里登记。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'stw_dxinterop_rules',
    executable(
      'stw_dxinterop_rules_test',
      files('tests/stw_dxinterop_rules_test.c'),
      include_directories : [inc_include, include_directories('.')],
      dependencies : [idep_mesautilformat],
    ),
    suite : ['wgl'],
  )
endif
