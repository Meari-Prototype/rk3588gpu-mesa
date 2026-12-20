# Copyright © 2017 Intel Corporation
# SPDX-License-Identifier: MIT

opencl_version = '1'

rusticl_ld_args = []
rusticl_ld_depends = []

if with_ld_version_script
  rusticl_ld_args += ['-Wl,--version-script', join_paths(meson.current_source_dir(), 'rusticl.sym')]
  rusticl_ld_depends += files('rusticl.sym')
endif

# rk3588gpu-win：Windows 的 DLL 与其它平台差三处。
#   * 导出：没有版本脚本，改用模块定义文件 rusticl.def，导出同样三个函数（与 rusticl.sym 一致）。
#     ICD 加载器只按名字取 clGetExtensionFunctionAddress，另两个由它返回或由平台分派表给出。
#   * 版本资源：文件版本取 mesa VERSION 的三段加 0（26.0.8.0），不随构建变，与 D3D 用户态驱动一致。
#   * 名字：不带 soversion。Windows 上 meson 把 version 的第一段加进 DLL 名（RusticlOpenCL-1.dll），
#     而 ICD 的路径由调用方给，不需要版本后缀，产物要正好叫 RusticlOpenCL.dll。
# 三处都只由关键字参数表达，而 meson 不能按条件拼关键字参数，所以下面按平台各写一份 target；
# 共同的部分先算成变量，两份只差 objects、vs_module_defs 与 version 三项。
rusticl_incs = [
  inc_include,
  inc_src,
  inc_gallium,
  inc_gallium_aux,
  inc_gallium_drivers,
  inc_gallium_winsys,
]
rusticl_link_with = [
  libgalliumvl_stub,
  libpipe_loader_static,
  libswdri,
  libswkmsdri,
  libwsw,
  libws_null,
]
rusticl_deps = [
  driver_asahi,
  driver_freedreno,
  driver_iris,
  driver_nouveau,
  driver_r600,
  driver_panfrost,
  driver_radeonsi,
  driver_swrast,
  driver_v3d,
  driver_zink,
  # CLC 的 C 库（clc_*、writeSpirv）在这里补：Windows 上 librusticl 不带 idep_mesaclc，否则
  # rustc 命令行上出现重复的 -lstatic；上游是靠 libmesa_rust_gen 的 idep_mesaclc 带进来的。
  # 两处不能同时带，也不能两处都不带。
  idep_mesaclc,
  idep_nir,
  idep_vtn,
  idep_mesautil,
]
rusticl_link_args = [
  ld_args_build_id,
  ld_args_gc_sections,
  rusticl_ld_args,
]

# 32 位（x86）目标关掉 /safeseh。x86 的 lld-link 见到 /dynamicbase 就默认打开 /safeseh，而 rustc 打进
# librusticl.a 的 raw-dylib 导入成员（成员名形如 bcryptprimitives.dll）没有 SEH 记录，链接报
# `lld-link: error: /safeseh: bcryptprimitives.dll is not compatible with SEH`。这些成员只是导入描述，
# 不含代码；关掉 /safeseh 只是不写安全异常处理表，异常仍按 SEH 展开。
if host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86' and cc.get_argument_syntax() == 'msvc'
  rusticl_link_args += ['/safeseh:no']
endif

if host_machine.system() == 'windows'
  # 自动导出来自 LLVM 的 JIT 对象，链接器选项抑制不了：x64 档的 llvmpipe 引用 __jit_debug_descriptor，
  # 链接器把 LLVM 里带 /EXPORT: 指令的 JITLoaderGDB 目标文件拉进 DLL，两个名字就写进导出表。
  # /exclude-symbols 与 /exclude-all-symbols 实测两档都是空转（arm64 没有可排除的符号，x64 照样导出），
  # 所以不带抑制选项；不再带 ld_args_bsymbolic，Windows 链接器不认它，两档都报 unknown argument。
  rusticl_ver = meson.project_version().split('-')[0].split('.')
  rusticl_rc_conf = configuration_data()
  rusticl_rc_conf.set('VER_MAJOR', rusticl_ver[0])
  rusticl_rc_conf.set('VER_MINOR', rusticl_ver.length() > 1 ? rusticl_ver[1] : '0')
  rusticl_rc_conf.set('VER_PATCH', rusticl_ver.length() > 2 ? rusticl_ver[2] : '0')
  rusticl_rc_conf.set('VER_BUILD', '0')
  rusticl_rc_conf.set('MESA_VERSION', meson.project_version())
  rusticl_rc = configure_file(
    input : 'RusticlOpenCL.rc.in',
    output : 'RusticlOpenCL.rc',
    configuration : rusticl_rc_conf,
  )

  librusticl = shared_library(
    'RusticlOpenCL',
    'rusticl_target.c',
    objects : import('windows').compile_resources(rusticl_rc),
    vs_module_defs : 'rusticl.def',
    gnu_symbol_visibility : 'hidden',
    include_directories : rusticl_incs,
    link_whole : librusticl,
    link_with : rusticl_link_with,
    dependencies : rusticl_deps,
    link_args : rusticl_link_args,
    link_depends : rusticl_ld_depends,
    install : true,
  )
else
  librusticl = shared_library(
    'RusticlOpenCL',
    'rusticl_target.c',
    gnu_symbol_visibility : 'hidden',
    include_directories : rusticl_incs,
    link_whole : librusticl,
    link_with : rusticl_link_with,
    dependencies : rusticl_deps,
    link_args : rusticl_link_args + [ld_args_bsymbolic],
    link_depends : rusticl_ld_depends,
    version : '@0@.0.0'.format(opencl_version),
    install : true,
  )

  # ICD 清单：Windows 上没有 /etc/OpenCL/vendors，加载器也不读它（clprobe 直接载入 DLL），
  # 所以只在其它平台生成与安装。清单里的 .so 名在 Windows 上也不成立。
  _config = configuration_data()
  _config.set('OPENCL_VERSION', opencl_version)
  configure_file(
    configuration : _config,
    input : 'rusticl.icd.in',
    output : 'rusticl.icd',
    install : true,
    install_tag : 'runtime',
    install_dir : join_paths(get_option('sysconfdir'), 'OpenCL', 'vendors'),
  )

  # .so is hardcoded in the icd as well
  devenv.prepend(
    'OCL_ICD_VENDORS',
    meson.current_build_dir() / ''
  )
endif
