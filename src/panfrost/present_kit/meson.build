# Copyright © 2026 Meari
# 文档：D3D-PRES-BLT、D12-PRES-FLIP
# SPDX-License-Identifier: MIT

# rk3588gpu-win：两个前端（D3D10/11 用户态驱动 d3d10umd、D3D12 用户态驱动）共用的
# Blt 呈现拷贝程序：三个计算着色器变体的 NIR 与编译、SHADER_PROGRAM /
# LOCAL_STORAGE 两个描述符、三段模板流的排版与登记载荷（pan_present_kit.c）。
# 只编一份静态库 libpanfrost_present_kit：libgallium_d3d10.dll（经 libd3d10umd 的
# 依赖）、rk3588gpu_umd12.dll（经 d3d12_panvk_dev_link）与它们的单测都链这一份
# 目标文件。本库只含 pan_present_kit.c 一个目标文件：依赖里的 NIR、mesautil 与
# model 库经 meson 传进链它的目标的链接行（两个 DLL 本来就链这几份）；panfrost
# 编译器（libpanfrost_compiler）不在依赖里，由链它的 DLL 与单测各自链。
# 不加 with_panthor_win 条件：build_by_default 关着，只有链它的目标才编，各档的
# 编译结果与原来分进两个前端时相同。头文件要主仓库的共享契约头
# （rk3588gpu_uapi.h、rk3588gpu_wddm.h），目录取根 meson.build 的 rk3588gpu_drv_dir，
# 照 kmod 的写法走 -I。
libpanfrost_present_kit = static_library(
  'panfrost_present_kit',
  files('pan_present_kit.c'),
  include_directories : [inc_include, inc_src, inc_panfrost],
  c_args : [no_override_init_args, '-I' + rk3588gpu_drv_dir],
  gnu_symbol_visibility : 'hidden',
  dependencies : [idep_nir, idep_pan_packers, idep_mesautil, libpanfrost_model_dep],
  build_by_default : false,
)
idep_panfrost_present_kit = declare_dependency(link_with : libpanfrost_present_kit)

if with_tests and host_machine.cpu_family() == 'x86_64'
  # 两个前端共用的拷贝程序（pan_present_kit.c）按开发板的 gpu_id 与 CSIF 取值
  # 编译三个变体、在本地缓冲里排版，核对排版规则、三段模板流的长度与派生地址、
  # 登记载荷，以及四种放弃建的情形。链 panfrost 编译器，依赖是
  # src/gallium/frontends/d3d10umd/hosttest/meson.build 里 d3d10umd_present_kit_nir
  # 与 d3d10umd_present_kit_cs 两项的并集，另链本库：
  # 核的就是两个 DLL 用的那份目标文件，不再把 pan_present_kit.c 编第二遍。
  test('pan_present_kit',
    executable(
      'pan_present_kit_test',
      files('pan_present_kit_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : ['-I' + rk3588gpu_drv_dir],
      link_with : [libpanfrost_present_kit, libpanfrost_compiler],
      dependencies : [idep_nir, idep_pan_packers, idep_mesautil,
                      libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11', 'd3d12', 'd3d12-pres'],
  )
endif
