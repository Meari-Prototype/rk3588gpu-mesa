# Copyright 2024 Valve Corporation
# Copyright © 2025 Collabora Ltd.
# SPDX-License-Identifier: MIT

libpoly_shader_files = files(
  'geometry.cl',
  'tessellation.cl',
)

# rk3588gpu-win：指定 -Dpan-precomp-dir（Windows 构建）时照 libpan 的做法，不跑 mesa_clc / vtn_bindgen2，
# 用 Linux 容器里由同一提交生成的 libpoly.cpp/.h（rk3588gpu-win/mesa/pregen/pregen-info.txt、regen.sh）。拷进本目录的
# 构建目录，与下面生成时的位置相同，"poly/cl/libpoly.h" 仍然找得到。
_poly_precomp_dir = get_option('pan-precomp-dir')
if _poly_precomp_dir != ''
  libpoly_shaders = []
  foreach f : ['libpoly.cpp', 'libpoly.h']
    if not fs.is_file(_poly_precomp_dir / f)
      error('pan-precomp-dir：缺 @0@'.format(_poly_precomp_dir / f))
    endif
    libpoly_shaders += fs.copyfile(_poly_precomp_dir / f, f)
  endforeach
else
  libpoly_shaders_spv = custom_target(
    input : libpoly_shader_files,
    output : 'libpoly.spv',
    command : [
      prog_mesa_clc, '-o', '@OUTPUT@', '--depfile', '@DEPFILE@',
      libpoly_shader_files, '--',
      '-I' + join_paths(meson.project_source_root(), 'include'),
      '-I' + join_paths(meson.project_source_root(), 'src/compiler/libcl'),
      '-I' + join_paths(meson.current_source_dir(), '.'),
      '-I' + join_paths(meson.current_source_dir(), '../../'),
      cl_args,
      ],
    depends : [],
    depfile : 'libpoly_shaders.h.d',
  )

  libpoly_shaders = custom_target(
    input : libpoly_shaders_spv,
    output : ['libpoly.cpp', 'libpoly.h'],
    command : [prog_vtn_bindgen2, libpoly_shaders_spv, '@OUTPUT0@', '@OUTPUT1@'],
  )
endif

idep_libpoly = declare_dependency(
  sources : [libpoly_shaders],
  include_directories : include_directories('.'),
)
