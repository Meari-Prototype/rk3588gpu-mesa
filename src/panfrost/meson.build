# Copyright © 2018 Rob Clark
# Copyright © 2019 Collabora
# SPDX-License-Identifier: MIT

inc_panfrost = include_directories([
   '.', 'shared', 'compiler', 'lib', 'libpan', 'model',
])

compile_args_panfrost = [
  '-Wno-pointer-arith'
]

subdir('shared')
subdir('model')
subdir('compiler')

if with_gallium_panfrost or with_panfrost_vk or with_tools.contains('panfrost')
   subdir('genxml')
   subdir('lib')
   subdir('present_kit')  # rk3588gpu-win：两个前端共用的 Blt 呈现拷贝程序（见该目录 meson.build）
   subdir('clc')
endif

if with_gallium_panfrost or with_panfrost_vk
   subdir('libpan')
   # rk3588gpu-win：perf/pan_perf.c 用的是 JM 内核的 DRM_IOCTL_PANFROST_PERFCNT_*，Windows 上没有（13 、7.8 节）
   # Linux 来宾档也没有 DRM 节点（pan_perf.c 直接包含 xf86drm.h），一并不编。
   if host_machine.system() != 'windows' and not with_panthor_linux_guest
      subdir('perf')
   endif
endif

files_bifrost = files(
  'compiler/bifrost/cmdline.c',
)

bifrost_compiler = executable(
  'bifrost_compiler',
  [files_bifrost],
  include_directories : [
    inc_include,
    inc_src,
    inc_panfrost,
 ],
  dependencies : [
    idep_nir,
    idep_mesautil,
    idep_bi_opcodes_h,
    dep_libdrm,
  ],
  link_with : [
    libpanfrost_compiler,
  ],
  build_by_default : with_tools.contains('panfrost')
)

if with_panfrost_vk
  subdir('vulkan')
endif

# rk3588gpu-win（D12-LOAD-BUILD）D3D12 用户态驱动 rk3588gpu_umd12.dll 的前端（适配器
# 入口 OpenAdapter12 等）。独立 DLL 目标；主档加 -Dpanfrost-d3d12=true 时才进本
# 子目录，选项关闭时构建结果与没有本目录时相同。对 PanVK 静态库的依赖来自设备
# 创建：建设备要建 PanVK 一侧的对象（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/），
# 同一配置编出 Vulkan 驱动（libpanvk 存在）时 DLL 一并链接它，导出仍只有
# OpenAdapter12；没编 Vulkan 驱动（-Dvulkan-drivers 不含 panfrost）时不带，见
# d3d12/meson.build。
if get_option('panfrost-d3d12')
  subdir('d3d12')
endif

if with_perfetto and (with_datasources.contains('panfrost') or with_datasources.contains('auto'))
  subdir('ds')
endif

if with_tools.contains('drm-shim')
  subdir('drm-shim')
endif

if with_tools.contains('panfrost')
   subdir('tools')
endif
