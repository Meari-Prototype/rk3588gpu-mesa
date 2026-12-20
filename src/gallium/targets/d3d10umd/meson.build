# Copyright © 2021 VMware, Inc
# Copyright © 2018 Intel Corporation
# SPDX-License-Identifier: MIT

libgallium_d3d10_def = custom_target(
  'd3d10.def',
  input: 'd3d10.def.in',
  output : 'd3d10.def',
  command : gen_vs_module_defs_normal_command,
)

gallium_d3d10_name = get_option('gallium-d3d10-dll-name')

# panfrost 版建屏（每个 D3D 设备一个 screen）。只在
# with_gallium_panfrost and with_panthor_win 时编 d3d10_panfrost.c 并定义
# D3D10UMD_HAVE_PANFROST（d3d10_gdi.c 据此缺省走 panfrost，RK_D3D10_SW=1 切
# 软件版）。driver_panfrost 带 libpanfrost / winsys / libpanfrost_lib（传递
# libpankmod_lib：from_rt 与回调传输在里头）；静态库引用即拉入，不需要
# /WHOLEARCHIVE。软件版（panfrost 没开）两列表为空，
# DLL 组成不变。
d3d10_sources = ['d3d10_gdi.c']
d3d10_extra_c_args = []
d3d10_extra_deps = []
d3d10_extra_inc = []
if with_gallium_panfrost and with_panthor_win
  d3d10_sources += ['d3d10_panfrost.c']
  d3d10_extra_c_args += ['-DD3D10UMD_HAVE_PANFROST']
  d3d10_extra_deps += [driver_panfrost, idep_xmlconfig]
  d3d10_extra_inc += [inc_panfrost]
endif

# D3D 用户态驱动带 VS_VERSION_INFO 资源节。DXGI 的 CheckInterfaceSupport(IDXGIDevice) 与 DXGI
# 适配器缓存（HKLM\SOFTWARE\Microsoft\DirectX\{GUID}）的 UMDVersion 读的是 D3D 用户态驱动文件版本——PC 上 WARP 那条
# UMDVersion 是 d3d10warp.dll 的文件版本，随系统升级变化，不是 basicrender.inf 的 DriverVer；没有资源节时
# 开发板上的缓存记 0。版本 = mesa VERSION 三段 + 0（如 26.0.8.0），不随构建变。
# 只是资源节，代码与导出表不变（dwm / probe 套的行为不受影响）。只在交叉档编：上板件都出自 x64 → ARM64 交叉
# （cross\aarch64-clangcl.txt 的 windres = llvm-rc）；PC 的 x64 原生测试档（win-x64-clangcl.ini 没写 windres）会退到
# meson 的 rc.exe 包装，它把 clang-cl 的 --target=... 当成 rc.exe 的参数（RC1106 invalid option，实测），
# 测试用的 x64 DLL 不需要版本资源，跳过。
d3d10_objects = []
if host_machine.system() == 'windows' and meson.is_cross_build()
  d3d10_ver = meson.project_version().split('-')[0].split('.')
  d3d10_rc_conf = configuration_data()
  d3d10_rc_conf.set('VER_MAJOR', d3d10_ver[0])
  d3d10_rc_conf.set('VER_MINOR', d3d10_ver.length() > 1 ? d3d10_ver[1] : '0')
  d3d10_rc_conf.set('VER_PATCH', d3d10_ver.length() > 2 ? d3d10_ver[2] : '0')
  d3d10_rc_conf.set('VER_BUILD', '0')
  d3d10_rc_conf.set('MESA_VERSION', meson.project_version())
  d3d10_rc = configure_file(
    input : 'rk3588gpu_umd.rc.in',
    output : 'rk3588gpu_umd.rc',
    configuration : d3d10_rc_conf,
  )
  d3d10_objects += import('windows').compile_resources(d3d10_rc)
endif

libgallium_d3d10 = shared_library(
  gallium_d3d10_name,
  d3d10_sources,
  objects : d3d10_objects,
  vs_module_defs : libgallium_d3d10_def,
  include_directories : [
    inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_d3d10umd, inc_gallium_winsys, inc_gallium_winsys_sw, inc_gallium_drivers, inc_winddk
  ] + d3d10_extra_inc,
  link_whole : [libd3d10umd],
  link_with : [
    # 视频处理器的绘制用 gallium vl 的合成器与颜色矩阵，libgalliumvl 提供
    # vl_compositor / vl_csc / vl_video_buffer 的实现。
    libgalliumvl, libgallium, libwsgdi
  ],
  dependencies : [
    dep_ws2_32, idep_nir, driver_swrast, idep_mesautil
  ] + d3d10_extra_deps,
  c_args : d3d10_extra_c_args,
  name_prefix: '',
  install : true,
)

if with_tests
  test(
    'd3d10',
    executable(
      'test_d3d10',
      files('tests/tri.cpp'),
      cpp_args : [cpp_msvc_compat_args],
      dependencies : [cpp.find_library('d3d11')],
      link_with : [libgallium_d3d10],
    ),
    suite : ['d3d10'],
  )
endif
