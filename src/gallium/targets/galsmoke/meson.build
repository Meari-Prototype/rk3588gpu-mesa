# SPDX-License-Identifier: MIT

# rk3588gpu-win：galsmoke——gallium panfrost 在 Windows 上的冒烟工具。
# 只在 Windows + panthor-win + gallium panfrost 都开时建：with_panthor_win 在根 meson.build
# 里用 .require(host_machine.system() == 'windows') 固定，非 Windows 恒为 false，本目标不进。
# 整库链接：panfrost / 各 arch 版本 / winsys / lib/kmod 用 link_whole（meson 对 lld-link 展成
# /WHOLEARCHIVE:<lib>），今天没人引用的 obj 也进链接——d3d10umd 以后引用到它们时不会冒出未解析符号。
# 文档：CMP
if with_panthor_win and with_gallium_panfrost
  galsmoke = executable(
    'galsmoke',
    'galsmoke.c',
    include_directories : [
      inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_gallium_winsys,
      inc_gallium_drivers, inc_panfrost,
    ],
    c_args : [c_msvc_compat_args],
    link_whole : [libpanfrost, libpanfrost_versions, libpanfrostwinsys, libpankmod_lib],
    link_with : [libgallium],
    dependencies : [driver_panfrost, idep_nir, idep_mesautil, idep_xmlconfig],
    install : false,
  )
endif
