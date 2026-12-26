# Copyright © 2018 Rob Clark
# Copyright © 2019 Collabora
# SPDX-License-Identifier: MIT

subdir('kmod')

pixel_format_versions = ['5', '6', '7', '9', '10', '12', '13']
libpanfrost_pixel_format = []

deps_for_libpanfrost = [dep_libdrm, idep_pan_packers, idep_mesautil, libpanfrost_model_dep]

foreach ver : pixel_format_versions
  libpanfrost_pixel_format += static_library(
    'pan-format-v' + ver,
    ['pan_format.c', pan_packers],
    include_directories : [inc_src, inc_include, inc_panfrost],
    c_args : ['-DPAN_ARCH=' + ver],
    gnu_symbol_visibility : 'hidden',
    dependencies : [deps_for_libpanfrost, dep_valgrind],
)
endforeach

libpanfrost_per_arch = []

foreach ver : ['4', '5', '6', '7', '9', '10', '12', '13']
  libpanfrost_per_arch += static_library(
    'pan-arch-v' + ver,
    [
      'pan_blend.c',
      'pan_desc.c',
      'pan_mod.c',
      'pan_texture.c',
    ],
    include_directories : [inc_include, inc_src, inc_panfrost],
    c_args : ['-DPAN_ARCH=' + ver],
    gnu_symbol_visibility : 'hidden',
    dependencies : [deps_for_libpanfrost, idep_nir],
  )
endforeach

libpanfrost_lib_files = files(
  'pan_encoder.h',
  'pan_driver_uuid.h', # 驱动 UUID 的串与取法，gallium（OpenCL）与 panvk 的 driverUUID 共用一份

  'pan_blend.c',
  'pan_clear.c',
  'pan_earlyzs.c',
  'pan_samples.c',
  'pan_tiler.c',
  'pan_layout.c',
  'pan_scratch.c',
  'pan_props.c',
  'pan_util.c',
  'pan_afbc.c',
  'pan_wddm_shared_layout.c',
)

libpanfrost_lib = static_library(
  'panfrost_lib',
  [libpanfrost_lib_files, pan_packers],
  include_directories : [inc_include, inc_src, inc_panfrost],
  c_args : [no_override_init_args],
  gnu_symbol_visibility : 'hidden',
  dependencies: [dep_libdrm, idep_nir, idep_mesautil, libpanfrost_model_dep],
  build_by_default : false,
  link_with: [libpanfrost_pixel_format, libpanfrost_per_arch, libpankmod_lib],
)

libpanfrost_dep = declare_dependency(
  link_with: [libpanfrost_lib, libpanfrost_decode, libpanfrost_compiler, libpanfrost_pixel_format, libpanfrost_per_arch],
  include_directories: [inc_include, inc_src, inc_panfrost],
  dependencies: [deps_for_libpanfrost, libpankmod_dep, idep_nir],
)

if with_tests
  test(
    'panfrost_attribute',
    executable(
      'panfrost_attribute_test',
      files('tests/test-attribute.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src],
      dependencies: [libpanfrost_dep],
    ),
    suite : ['panfrost'],
  )

  test(
    'panfrost_blend',
    executable(
      'panfrost_blend_test',
      files('tests/test-blend.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src],
      dependencies: [libpanfrost_dep],
    ),
    suite : ['panfrost'],
  )

  test(
    'panfrost_clear',
    executable(
      'panfrost_clear_test',
      files('tests/test-clear.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src],
      dependencies: [libpanfrost_dep],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：资源最小细节级别的换算（pan_min_lod.h：资源
  # 空间换视图 mip 空间、视图空间过描述符的编码域）纯逻辑单测。只
  # include 头文件不链库，注册原因同 d3d10umd/hosttest 的 d3d10umd_*（PC 上运行、
  # 不碰设备）。
  test(
    'panfrost_min_lod',
    executable(
      'panfrost_min_lod_test',
      files('tests/test-min-lod.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      include_directories : [inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：D3D 64 KiB 标准块形状表与首个打包 mip 判据
  # （pan_d3d_tile_shape.h，d3d10umd 的 TileLayout.h 与 d3d12 的 d3d12_tile_rules.h
  # 共用）纯逻辑单测。只 include 头文件不链库，注册原因同上一项。
  test(
    'pan_d3d_tile_shape',
    executable(
      'pan_d3d_tile_shape_test',
      files('tests/pan_d3d_tile_shape_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      include_directories : [inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：几何着色器直接绘制的光栅化段数量与 32 位判定
  # （pan_gs_draw.h，gallium 的 pan_gs.c 与 PanVK 的 panvk_cmd_gs_params.h 共用）
  # 纯逻辑单测。头文件带进 poly/geometry.h（要 inc_src），不链 panfrost 的库。
  test(
    'pan_gs_draw',
    executable(
      'pan_gs_draw_test',
      files('tests/pan_gs_draw_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      include_directories : [inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：WDDM 共享分配在两个前端共用的布局函数
  # （pan_wddm_shared_layout.h）。单测按 gallium 导入 WDDM 分配的同一组属性再调
  # 一次 pan_image_layout_init，与新函数逐字段对照；要链 libpanfrost_dep 才拿得到
  # 布局与修饰符处理表。主机上运行，不碰设备。
  test(
    'pan_wddm_shared_layout',
    executable(
      'pan_wddm_shared_layout_test',
      files('tests/pan_wddm_shared_layout_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost'],
  )

  # rk3588gpu-win：按共享句柄导入 D3D 共享分配的判定单测（源在
  # gallium/drivers/panfrost）。没有表面描述的一路要按共用布局函数算需要的字节
  # 数，所以与上面一样链 libpanfrost_dep；它在本目录的 meson.build 里声明，kmod
  # meson.build 运行在它前面，注册只能放在这里。开 gallium panfrost 的档由
  # gallium/drivers/panfrost/meson.build 注册，这里用 not with_gallium_panfrost
  # 避免同名测试注册两次。
  if not with_gallium_panfrost
    test(
      'pan_resource_ext_mem_win32',
      executable(
        'pan_resource_ext_mem_win32_test',
        files('../../gallium/drivers/panfrost/pan_resource_ext_mem_win32_test.c'),
        c_args : [c_msvc_compat_args, no_override_init_args],
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium,
          include_directories('../../gallium/drivers/panfrost'),
        ],
        dependencies : [libpanfrost_dep],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  test(
    'panfrost_tests',
    executable(
      'panfrost_tests',
      files(
        'tests/test-earlyzs.cpp',
        'tests/test-layout.cpp',
        'tests/test-layout-explicit.cpp',
        'tests/test-desc-64k.cpp',
        'tests/test-desc-64k-unpack.c',
      ),
      c_args : [c_msvc_compat_args, no_override_init_args],
      cpp_args : cpp_msvc_compat_args,
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_include, inc_src, inc_panfrost],
      dependencies: [idep_gtest, libpanfrost_dep],
    ),
    suite : ['panfrost'],
    protocol : 'gtest',
  )
endif
