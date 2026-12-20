# Copyright © 2017 Dylan Baker
# SPDX-License-Identifier: MIT

files_pipe_loader = files(
  'pipe_loader.c',
  'pipe_loader.h',
  'pipe_loader_priv.h',
  'pipe_loader_sw.c',
  'driinfo_gallium.h',
)

libpipe_loader_defines = []
libpipe_loader_links = []
# 各档都要的 include 目录；WDDM 后端另加 inc_panfrost
libpipe_loader_inc = [
  inc_util, inc_loader, inc_gallium, inc_include, inc_src, inc_gallium_aux,
  inc_gallium_winsys, inc_gallium_drivers,
]

if dep_libdrm.found()
  files_pipe_loader += files('pipe_loader_drm.c')
  libpipe_loader_links += libloader
  # pipe_loader.c 只在这份文件编进来时才引用 pipe_loader_drm_probe 与
  # pipe_loader_drm_get_driconf_by_name。不能按 HAVE_LIBDRM 判断：Windows arm64 档由 panthor-win
  # 全局定义 HAVE_LIBDRM，却没有 dep_libdrm，按它判断会留下未定义符号。
  libpipe_loader_defines += '-DHAVE_PIPE_LOADER_DRM'
endif

# Windows 上没有 libdrm，设备从 WDDM 适配器来（pipe_loader_wddm.c）。除了 panthor-win 还要
# gallium panfrost：那份文件引用 panfrost_wddm_screen_create（winsys/panfrost）与
# pan_wddm_kmod_*（lib/kmod），没有这个驱动的话链接期会留下未定义符号。条件与 galsmoke、
# d3d10_panfrost.c 的相同（meson.build 已把 panthor-win 钉在 Windows 上）。
if with_panthor_win and with_gallium_panfrost
  files_pipe_loader += files('pipe_loader_wddm.c', 'pipe_loader_wddm.h')
  libpipe_loader_defines += '-DHAVE_PIPE_LOADER_WDDM'
  libpipe_loader_inc += inc_panfrost   # lib/kmod/pan_wddm_kmod.h
endif

renderonly_drivers_c_args = []
if with_gallium_etnaviv
  renderonly_drivers_c_args += '-DGALLIUM_ETNAVIV'
endif
if with_gallium_lima
  renderonly_drivers_c_args += '-DGALLIUM_LIMA'
endif
if with_gallium_v3d
  renderonly_drivers_c_args += '-DGALLIUM_V3D'
endif
if with_gallium_vc4
  renderonly_drivers_c_args += '-DGALLIUM_VC4'
endif
if with_gallium_freedreno
  renderonly_drivers_c_args += '-DGALLIUM_FREEDRENO'
endif
if with_gallium_panfrost
  renderonly_drivers_c_args += '-DGALLIUM_PANFROST'
endif
if with_gallium_asahi
  renderonly_drivers_c_args += '-DGALLIUM_ASAHI'
endif
if with_gallium_rocket
  renderonly_drivers_c_args += '-DGALLIUM_ROCKET'
endif
if with_gallium_ethosu
  renderonly_drivers_c_args += '-DGALLIUM_ETHOSU'
endif

libpipe_loader_static = static_library(
  'pipe_loader_static',
  files_pipe_loader,
  include_directories : libpipe_loader_inc,
  c_args : [libpipe_loader_defines, renderonly_drivers_c_args],
  gnu_symbol_visibility : 'hidden',
  link_with : [libpipe_loader_links],
  dependencies : [dep_libdrm, idep_xmlconfig, idep_mesautil],
  build_by_default : false,
)

# 设备探测里能脱离 Windows 的那部分单测（pipe_loader_wddm.h 的 static inline：驱动名过滤、
# 步骤名、失败日志行的格式）。只包含那个头，不链 lib/kmod 与 panfrost winsys，所以
# panthor-win 关着的 x64 档也能编、能运行；arm64 交叉档的路 needs_exe_wrapper，meson test
# 运行不了，所以只 x64 host（写法照 src/panfrost/lib/kmod/meson.build 的 test()）。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'pipe_loader_wddm',
    executable(
      'pipe_loader_wddm_test',
      files('pipe_loader_wddm_test.c'),
    ),
    suite : ['gallium'],
  )
endif
