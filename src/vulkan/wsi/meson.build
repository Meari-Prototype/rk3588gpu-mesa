# Copyright © 2017 Intel Corporation
# SPDX-License-Identifier: MIT

files_vulkan_wsi = files('wsi_common.c')
links_vulkan_wsi = []
platform_deps = []

# rk3588gpu-win：Windows 上 DRM/dma-buf 的呈现路径在 Windows 没有意义（wsi_image 的 drm_modifier/dma_buf_fd 在
# _WIN32 下根本不存在）：不编 wsi_common_drm.c，wsi_common.c 也按"没有 libdrm"编（-UHAVE_LIBDRM；头文件里没有
# 随 HAVE_LIBDRM 变的结构布局）。dep_libdrm 在 Windows 落 null_dep，
# HAVE_LIBDRM 由 pre_args 侧随 with_panthor_win 定义（vk_image 的 drm_format_mod 还要它），所以本目标无条件
# -UHAVE_LIBDRM——条件从"dep_libdrm found 而 Windows"简化成 host = windows。
_wsi_use_libdrm = dep_libdrm.found() and host_machine.system() != 'windows'
_wsi_args = []
if host_machine.system() == 'windows'
  _wsi_args += '-UHAVE_LIBDRM'
endif

if _wsi_use_libdrm
  files_vulkan_wsi += files('wsi_common_drm.c')
endif

if with_platform_x11
  files_vulkan_wsi += files('wsi_common_x11.c')
  links_vulkan_wsi += libloader_x11
endif

if with_platform_wayland
  files_vulkan_wsi += files('wsi_common_wayland.c')
  files_vulkan_wsi += wp_files['fifo-v1']
  files_vulkan_wsi += wp_files['commit-timing-v1']
  files_vulkan_wsi += wp_files['linux-dmabuf-unstable-v1']
  files_vulkan_wsi += wp_files['presentation-time']
  files_vulkan_wsi += wp_files['tearing-control-v1']
  links_vulkan_wsi += libloader_wayland_helper
  files_vulkan_wsi += wp_files['linux-drm-syncobj-v1']
  files_vulkan_wsi += wp_files['color-management-v1']
endif

if with_platform_windows
  files_vulkan_wsi += files('wsi_common_win32.cpp')
  # rk3588gpu-win：wsi_common_win32.cpp 的自有部分，与它同条件编入
  files_vulkan_wsi += files('wsi_win32_d3d11.cpp', 'wsi_win32_fse.cpp', 'wsi_win32_hdr.cpp',
                            'wsi_win32_pwait.cpp', 'wsi_win32_surface.cpp')
  platform_deps += dep_dxheaders
else
  files_vulkan_wsi += files('wsi_common_headless.c')
endif

if with_platform_macos
  files_vulkan_wsi += files('wsi_common_metal.c', 'wsi_common_metal_layer.m')
endif

if system_has_kms_drm and not with_platform_android
  files_vulkan_wsi += files('wsi_common_display.c')
endif

wsi_entrypoints = custom_target(
  'wsi_entrypoints',
  input : [vk_entrypoints_gen, vk_api_xml],
  output : ['wsi_common_entrypoints.h', 'wsi_common_entrypoints.c'],
  command : [
    prog_python, '@INPUT0@', '--xml', '@INPUT1@', '--proto', '--weak',
    '--out-h', '@OUTPUT0@', '--out-c', '@OUTPUT1@', '--prefix', 'wsi',
    '--beta', with_vulkan_beta.to_string()
  ],
  depend_files : vk_entrypoints_gen_depend_files,
)

libvulkan_wsi = static_library(
  'vulkan_wsi',
  [files_vulkan_wsi, wsi_entrypoints],
  include_directories : [inc_include, inc_src],
  dependencies : [
    vulkan_wsi_deps, _wsi_use_libdrm ? dep_libdrm : null_dep, dep_libudev, idep_vulkan_util_headers,
    idep_vulkan_runtime_headers, idep_xmlconfig, idep_mesautil, platform_deps,
    idep_blake3
  ],
  link_with: links_vulkan_wsi,
  c_args : _wsi_args,
  cpp_args : _wsi_args,
  gnu_symbol_visibility : 'hidden',
  build_by_default : false,
)

idep_vulkan_wsi_headers = declare_dependency(
  sources : wsi_entrypoints[0],
  dependencies : idep_vulkan_wsi_defines,
  include_directories : include_directories('.')
)

# This is likely a bug in the Meson VS backend, as MSVC with ninja works fine.
# See this discussion here:
# https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/10506
if get_option('backend').startswith('vs')
  idep_vulkan_wsi = declare_dependency(
    link_with : libvulkan_wsi,
    dependencies : idep_vulkan_wsi_headers
  )
else
  idep_vulkan_wsi = declare_dependency(
    # Instruct users of this library to link with --whole-archive.  Otherwise,
    # our weak function overloads may not resolve properly.
    link_whole : libvulkan_wsi,
    dependencies : [
      idep_vulkan_wsi_headers, dep_libudev
    ]
  )
endif
