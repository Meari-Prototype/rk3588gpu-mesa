# Copyright © 2024 Collabora
# SPDX-License-Identifier: MIT


libpan_shader_files = files(
  'query_pool.cl',
  'draw_helper.cl',
  'indirect_dispatch.cl',
  # rk3588gpu-win：几何着色器用的 poly 包装（v10+）
  'geometry.cl',
  # rk3588gpu-win：管线统计与按字节数绘制用的内核（v10+）
  'statistics.cl',
  # rk3588gpu-win：细分器、细分前缀和与细分间接绘制 setup 的内核（v10 及以上）
  'tessellation.cl',
  # rk3588gpu-win：间接内存拷贝的内核（v10 及以上）。放在最后，已有内核的程序表编号不变
  'libpan_copy.cl',
)

idep_libpan_per_arch = {}

# rk3588gpu-win：-Dpan-precomp-dir 非空时直接用预生成的产物（每架构 libpan_vN.cpp/.h + libpan_shaders_vN.c/.h，
# 由同版源码在 Linux 容器里运行本文件下面的 3 步得到），不需要 mesa_clc（LLVM）、vtn_bindgen2、panfrost_compile。
# 产物与源码版本严格对应（13 、7.8 节；rk3588gpu-win/mesa/pregen/pregen-info.txt）。由 rk3588gpu-win
# 提交生成（pregen/regen.sh），改了本目录的 .cl 就要重出。
pan_precomp_dir = get_option('pan-precomp-dir')
if pan_precomp_dir != ''
  foreach ver : ['4', '5', '6', '7', '9', '10', '12', '13']
    _pregen = []
    foreach f : ['libpan_v' + ver + '.cpp', 'libpan_v' + ver + '.h',
                 'libpan_shaders_v' + ver + '.c', 'libpan_shaders_v' + ver + '.h']
      if not import('fs').is_file(pan_precomp_dir / f)
        error('pan-precomp-dir：缺 @0@'.format(pan_precomp_dir / f))
      endif
      _pregen += files(pan_precomp_dir / f)
    endforeach
    idep_libpan_per_arch += {ver: declare_dependency(
      sources : _pregen,
      include_directories : include_directories('.', pan_precomp_dir),
    )}
  endforeach
endif

foreach ver : pan_precomp_dir != '' ? [] : ['4', '5', '6', '7', '9', '10', '12', '13']
  libpan_spv = custom_target(
    input : libpan_shader_files,
    output : 'libpan_v' + ver + '.spv',
    command : [
        prog_mesa_clc, '-o', '@OUTPUT@',  '--depfile', '@DEPFILE@',
        libpan_shader_files, '--',
        '-DPAN_ARCH=@0@'.format(ver),
        '-I' + join_paths(meson.project_source_root(), 'include'),
        '-I' + join_paths(meson.project_source_root(), 'src/compiler/libcl'),
        '-I' + join_paths(meson.current_source_dir(), '.'),
        '-I' + join_paths(meson.current_source_dir(), '../../'),
        '-I' + join_paths(meson.current_source_dir(), '../'),
        '-I' + join_paths(meson.current_build_dir(), '../'),
        cl_args,
        ],
    depends : [pan_packers],
    depfile : 'libpan_shaders_v' + ver + '.h.d',
  )

  libpan_nir_cur_ver = custom_target(
    input : libpan_spv,
    output : ['libpan_v' + ver + '.cpp', 'libpan_v' + ver + '.h'],
    command : [prog_vtn_bindgen2, libpan_spv, '@OUTPUT@'],
  )

  libpan_shaders_cur_ver = custom_target(
    input : libpan_spv,
    output : ['libpan_shaders_v' + ver + '.h', 'libpan_shaders_v' + ver + '.c'],
    command : [prog_panfrost_compile, 'libpan_shaders', ver, '@INPUT0@', '@OUTPUT@'],
  )

  idep_libpan_cur_ver = declare_dependency(
    sources: [libpan_shaders_cur_ver, libpan_nir_cur_ver],
    include_directories : include_directories('.'),
  )
  idep_libpan_per_arch += {ver: idep_libpan_cur_ver}
endforeach

