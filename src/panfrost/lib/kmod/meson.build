# Copyright © 2023 Collabora
# SPDX-License-Identifier: MIT

# rk3588gpu-win （③）Windows 上 panthor/panfrost 的 DRM 后端不编，唯一的
# kmod 后端是 pan_wddm_kmod.c（panthor_kmod.h 的两个私有导出 get_flush_id /
# get_csif_props 由它提供，panvk 调用点不用改）。pan_wddm_kmod.c 还要主仓库的
# 共享契约头（rk3588gpu_wddm.h / rk3588gpu_uapi.h，ABI 4）——driver/ 与
# w1/ 同层级（meson.project_source_root()/../..）。
libpankmod_lib_files = files(
  'pan_kmod.c',
)

libpankmod_extra_deps = []
if with_panthor_win
  # 契约头目录取根 meson.build 的 rk3588gpu_drv_dir（选项 rk3588gpu-driver-dir，
  # 缺省为主仓库 driver/）
  drv_dir = rk3588gpu_drv_dir
  if not import('fs').is_file(drv_dir / 'rk3588gpu_wddm.h')
    error('pan_wddm：在 @0@ 找不到 rk3588gpu_wddm.h（主仓库 driver/）'.format(drv_dir))
  endif

  # pan_wddm_kmod_submit.c = 提交层（组/提交/组状态/tiler heap），
  # 与 pan_wddm_kmod.c 经 pan_wddm_kmod_priv.h 共用设备结构；
  # pan_wddm_xport_kmt.c = KMT 传输（本目录唯一直接调 D3DKMT* 的文件）
  # pan_wddm_fence.c = monitored fence 原语（建/毁/读/CPU 等/信号/GPU 等/信号，
  # 经 xport 进内核——vk_wddm_sync 与 pipe_fence 共用）
  # pan_wddm_xport_d3dddi.c = 回调传输（D3DDDI 运行时回调， UMD 用；
  # 不 include WDK 头——誊写布局，见该文件头注；主档没有 WDK 头也能编）
  # pan_wddm_umdetw.c = 分配日志（provider Microsoft-Windows-D3DUmdLogging）
  # 注册计数、开关回调、全进程登记表、事件 1/2/3 与 rundown。不 include WDK 头
  # （描述符按 umdetw.h 誊写），ETW 入口 EventRegister/EventWrite/EventUnregister
  # 从系统库 advapi32 来（不是 WDK 的库）。kmod 的分配挂点（建、导入、释放、
  # 改标签）调它。
  # D12-PVK-XPORT：pan_wddm_xport_d3d12.c = D3D12 的回调传输（核心层回调表 +
  # 回调传输的转发，模块文档 rk3588gpu-win/docs/d3d12/backend/transport/）。同样不 include WDK
  # 头（按 d3d12umddi.h 誊写布局，见该文件头注），主档与 -D3d12 档都编。
  # D12-CACH：pan_wddm_offline.c = 不连适配器的传输（编译器插件与离线编译用：
  # 分配是主机内存、GPU 地址按固定区间递增、提交只计数）。
  # pan_wddm_rt_version.c = D3D12Core.dll 的文件版本（系统目录与本进程装载的
  # 两份，进程内各读一次）运行时私有数据只对核实过的版本写与读。
  libpankmod_lib_files += files('pan_wddm_kmod.c', 'pan_wddm_kmod_submit.c',
                                'pan_wddm_diag.c',
                                'pan_wddm_bo.c',
                                'pan_wddm_vm.c',
                                'pan_wddm_offer.c',
                                'pan_wddm_tiled.c',
                                'pan_wddm_adapter.c',
                                'pan_wddm_rt_version.c',
                                'pan_wddm_kmod_video.c',
                                'pan_wddm_kmod_video_core.c',
                                'pan_wddm_kmod_resid.c',
                                'pan_wddm_xport_kmt.c',
                                'pan_wddm_xport_enum.c',
                                'pan_wddm_xport_d3dddi.c',
                                'pan_wddm_xport_d3d12.c',
                                'pan_wddm_offline.c',
                                'pan_wddm_umdetw.c')
  libpankmod_extra_args = ['-I' + drv_dir]
  # D3DKMT* 的导入库（kmtsmoke 同款）advapi32 = ETW 的三个入口
  libpankmod_extra_deps += cc.find_library('gdi32')
  libpankmod_extra_deps += cc.find_library('advapi32')

  # pan_wddm_fence.c 单独成库、只给它加 /EHa（= cc1 的 -fasync-exceptions）。
  # clang-cl 无 /EHa 时 __try 体内只有 volatile load（无调用）的 SEH 作用域整个不生成
  # （函数无 .pdata、无 __C_specific_handler），__except 不存在，fence 页异常直接杀进程；
  # MSVC 无此差异（kmtsmoke 的 ReadU64 同写法可接，出处据此随意）。/EHa 只影响带
  # __try 的函数：热路径多帧建立与两次 home/reload（反汇编对照见），
  # 其余函数逐指令不变。x64 与 arm64 的 clang-cl 都要它（两架构都实测/看表确认）。
  libpankmod_fence_lib = static_library(
    'pankmod_fence_lib',
    files('pan_wddm_fence.c'),
    include_directories : [inc_include, inc_src, inc_panfrost],
    c_args : [no_override_init_args] + libpankmod_extra_args + ['/EHa'],
    gnu_symbol_visibility : 'hidden',
    dependencies: [dep_libdrm, idep_mesautil, idep_pan_packers, libpanfrost_model_dep]
                  + libpankmod_extra_deps,
    build_by_default : false,
  )
  libpankmod_fence_link = [libpankmod_fence_lib]
elif with_panthor_linux_guest
  # Linux 来宾档：与 Windows 档共用的 WDDM 代码编进来，DRM 后端、KMT 传输、
  # 回调传输与 ETW 都不编。传输换成 libdxcore（dlopen/dlsym 调宿主的
  # D3DKMT*，见 pan_wddm_xport_dxcore.c）。主仓库的契约头与 Windows 档同源，
  # 目录也取 rk3588gpu_drv_dir。
  drv_dir = rk3588gpu_drv_dir
  if not import('fs').is_file(drv_dir / 'rk3588gpu_wddm.h')
    error('pan_wddm：在 @0@ 找不到 rk3588gpu_wddm.h（主仓库 driver/）'.format(drv_dir))
  endif

  # fence 原语没有 __try/__except，gcc 不需要 /EHa；直接进主库。
  # xport_d3dddi.c（D3DDDI 回调）在来宾里没有运行时，xport_kmt.c（直调 D3DKMT*）
  # 要由 dxcore 转发，umdetw.c（ETW）在 Linux 没有对应机制，三者都不编。
  libpankmod_lib_files += files('pan_wddm_kmod.c', 'pan_wddm_kmod_submit.c',
                                'pan_wddm_diag.c',
                                'pan_wddm_bo.c',
                                'pan_wddm_vm.c',
                                'pan_wddm_offer.c',
                                'pan_wddm_tiled.c',
                                'pan_wddm_adapter.c',
                                'pan_wddm_kmod_video.c',
                                'pan_wddm_kmod_video_core.c',
                                'pan_wddm_kmod_resid.c',
                                'pan_wddm_fence.c',
                                'pan_wddm_xport_dxcore.c',
                                'pan_wddm_xport_enum.c')
  # 契约头的魔数用四字符常量写（RKG_*_PRIV_MAGIC = 'AKGR' 一类），这是 Windows 一侧
  # 通行写法。gcc 对这些常量报 -Wmultichar（缺省打开），clang-cl 与 MSVC 不报；
  # 三种编译器取值相同——首字符在最高字节，头里的 RKGPU_W_STATIC_ASSERT 逐条钉住，
  # pan_wddm_kmod.c 另有一条同样的断言。契约头是内核与用户态共用的头，不改写法，
  # 来宾档在这里压掉这条告警；Windows 档本来就收不到它。
  libpankmod_extra_args = ['-I' + drv_dir, '-Wno-multichar']
  libpankmod_fence_link = []
else
  libpankmod_lib_files += files(
    'panfrost_kmod.c',
    'panthor_kmod.c',
  )
  libpankmod_extra_args = []
  libpankmod_fence_link = []
endif

libpankmod_lib = static_library(
  'pankmod_lib',
  [libpankmod_lib_files],
  include_directories : [inc_include, inc_src, inc_panfrost],
  c_args : [no_override_init_args] + libpankmod_extra_args,
  gnu_symbol_visibility : 'hidden',
  dependencies: [dep_libdrm, idep_mesautil, idep_pan_packers, libpanfrost_model_dep]
                + libpankmod_extra_deps,
  link_with : libpankmod_fence_link,   # fence 原语在 /EHa 单库里（非 wddm 档为空表）
  build_by_default : false,
)

libpankmod_dep = declare_dependency(
  include_directories: [inc_include, inc_src],
  dependencies: [dep_libdrm] + libpankmod_extra_deps,
)

# rk3588gpu-win：回调传输的 PC 单测——假 D3DDDI 回调表记录收到的参数、按用例
# 回给定的 HRESULT，验参数搬运 / 返回码折算 / 组句柄映射 / 建拆 5 入口 NULL
# 建毁路径。只在 x64 host 运行（arm64 交叉档 needs_exe_wrapper，meson test 不可用）
# 直接 #include 传输 .c——假回调表与传输共用同一份誊写布局（偏移一致由编译保证）。
#
# 本文件登记的单测都在 panfrost 套件里，另按被测代码所在目录各加一个套件，
# 改动只涉及一处时用 meson test --suite 只运行这一套：本目录（kmod）的进 kmod；
# gallium/drivers/panfrost 的进 pan-gallium；gallium/frontends/d3d10umd 的进
# d3d10umd，并按文件归入 d3d10umd-d3d9（D3D9*）、d3d10umd-video（Video*、
# D3D9Video*）、d3d10umd-shader（着色器翻译）、d3d10umd-common（两侧共用的
# 日志、开关与共享资源）或 d3d10umd-d3d11（其余）。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'pan_wddm_xport_d3dddi',
    executable(
      'pan_wddm_xport_d3dddi_test',
      files('pan_wddm_xport_d3dddi_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # 未打开的整结构比对要 RKG_CTX_PRIV / RKG_SUB_PRIV
      # （主仓库 driver/；libpankmod 的 -I 只对它自己）
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # D12-PVK-XPORT：D3D12 回调传输的 PC 单测——假设备回调表与假核心层回调表，
  # 四个协商版本各输入一遍、回调指针为 NULL 与版本非法各拒绝一次、十个入口与
  # 其余入口走了哪套回调按调用记录核对。直接 #include 两份传输 .c（假回调表与
  # 传输共用同一份誊写布局）。只 x64
  test('pan_wddm_xport_d3d12',
    executable(
      'pan_wddm_xport_d3d12_test',
      files('pan_wddm_xport_d3d12_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # KMT 与 dxcore 两个传输共用的两段式适配器枚举：假的 EnumAdapters3 与
  # EnumAdapters2 按用例回给定的 NTSTATUS 与个数，核对改用 EnumAdapters2 的条件、
  # 两段之间个数变化与各段失败时的返回值和原因计数。直接 #include 被测 .c
  # （读它的原因计数器），不链接 libpankmod_lib。只 x64
  test('pan_wddm_xport_enum',
    executable(
      'pan_wddm_xport_enum_test',
      files('pan_wddm_xport_enum_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : libpankmod_extra_args,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：VM 时间线的 PC 单测（复用  假回调表写法，fence CPU VA 用真内存）。
  # UMC-KMOD-HWQ还带设备结构（pan_wddm_kmod_priv.h 与主仓库 driver/ 的
  # 私有数据）打开时的用例要读写 RKG_SUB_PRIV 与硬件调度状态。只 x64
  test('pan_wddm_kmod_vm_sync',
    executable(
      'pan_wddm_kmod_vm_sync_test',
      files('pan_wddm_kmod_vm_sync_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：WDDM 分配句柄导入的 PC 单测（同 / 假回调写法；
  # libpankmod_lib 提供 pan_kmod.c / pan_wddm_kmod.c 真实现）。只 x64
  test('pan_wddm_kmod_bo_import',
    executable(
      'pan_wddm_kmod_bo_import_test',
      files('pan_wddm_kmod_bo_import_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：分页 fence 不再 CPU 等（vm_bind 记账 + 查询 + GPU 等 +
  # wait_from_cpu 超时早退）的 PC 单测（同上假回调写法）。UMC-KMOD-HWQ
  # 同样带设备结构与主仓库 driver/ 的私有数据。只 x64
  test('pan_wddm_kmod_paging',
    executable(
      'pan_wddm_kmod_paging_test',
      files('pan_wddm_kmod_paging_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib, libpankmod_fence_link],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：共享资源按 NT 句柄打开（Query → Open → 核对两级私有数据 →
  # 导入为不拥有的 BO）。假传输表在测试里自己造（KMT 传输的这两步要真句柄，
  # PC 上拿不到），入参用开发板 dwm 建 / 开共享纹理时的私有数据原文。只 x64
  test('pan_wddm_kmod_share_open',
    executable(
      'pan_wddm_kmod_share_open_test',
      files('pan_wddm_kmod_share_open_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # RKG_SURF_PRIV / RKG_ALLOC_PRIV2 在主仓库 driver/（libpankmod 的 -I 只对它自己）
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 共享资源按全局共享句柄打开（D3D10/D3D9Ex 的旧式句柄）Query → Open → 核
  # 对两级私有数据 → 导入为不拥有的 BO。假传输表在测试里自己造，入参用开发板
  # D3D11 与 D3D9Ex 两份查询结果与运行时私有数据原文。只 x64
  test('pan_wddm_kmod_share_global',
    executable(
      'pan_wddm_kmod_share_global_test',
      files('pan_wddm_kmod_share_global_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # RKG_SURF_PRIV / RKG_ALLOC_PRIV2 在主仓库 driver/（libpankmod 的 -I 只对它自己）
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 可共享分配的建、导出与键控互斥原语（CreateResource | CreateShared[|
  # NtSecuritySharing]、资源级私有数据、按资源销毁；D3DKMTShareObjects 与
  # Acquire/ReleaseKeyedMutex2 走假传输）。入参用开发板 km_fact 与共享纹理的读数。
  # 只 x64
  test('pan_wddm_kmod_share_export',
    executable(
      'pan_wddm_kmod_share_export_test',
      files('pan_wddm_kmod_share_export_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # RKG_SURF_PRIV / RKG_ALLOC_PRIV2 在主仓库 driver/（libpankmod 的 -I 只对它自己）
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 共享描述块（pan_wddm_shared_desc.h，两个前端共用的那一份）的纯逻辑单测：
  # 打包后的头部 56 字节与描述块 144 字节逐字节、check 对标识、堆、资源与布局
  # 各字段的合格值、边界值与越界值逐个核。头只含标准头；测试另包含主仓库的
  # 契约头，用编译期断言把头部与 RKG_SURF_PRIV 的布局钉在一起（c_args 同上面
  # 几个带 driver/ 的单测）。另有一份 .cpp 证明 C++ 也能包含、调用同一份头。
  test('pan_wddm_shared_desc',
    executable(
      'pan_wddm_shared_desc_test',
      files('pan_wddm_shared_desc_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : libpankmod_extra_args,
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 运行时私有数据（pan_wddm_rt_priv.h）的纯逻辑单测：导出时按描述块写的 0x118
  # 字节逐字段核，并按 D3D12 运行时的读法读回判定打开成堆还是资源；按全局句柄
  # 打开时取键控互斥，入参用开发板实测的 D3D11、D3D9Ex 运行时私有数据原文。
  test('pan_wddm_rt_priv',
    executable(
      'pan_wddm_rt_priv_test',
      files('pan_wddm_rt_priv_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'kmod'],
  )

  test('pan_wddm_shared_desc (c++)',
    executable(
      'pan_wddm_shared_desc_test_cpp',
      files('pan_wddm_shared_desc_test.cpp'),
      include_directories : [inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # D3D 用户态驱动打开 D3D12 建的资源共享资源时描述块一段的换算与核对
  # （SharedDesc.h，纯逻辑；PC 单测见 SharedDesc_test.cpp）。
  #
  # 单测要按两个前端共用的 pan_wddm_shared_layout 算行距与总长（与创建方同一份
  # 函数，不手工推演），并核 AFBC 0x51 带显式行距时按 strict 落位（1366 宽的
  # 5504 是开发板实测）。那份函数所在的 libpanfrost_dep 在 subdir('kmod') 之后
  # 才定义，这个目录看不到，所以把它与它引的源文件直接编进本目标（与
  # libpanfrost_lib、libpanfrost_per_arch、libpanfrost_pixel_format 编的是同一
  # 份文件、同一组依赖）。PAN_ARCH 取开发板的 v10（G610）。
  test('d3d10umd_shared_desc',
    executable(
      'd3d10umd_shared_desc_test',
      files('../../../gallium/frontends/d3d10umd/SharedDesc_test.cpp',
            '../../../panfrost/lib/pan_wddm_shared_layout.c',
            '../../../panfrost/lib/pan_layout.c',
            '../../../panfrost/lib/pan_afbc.c',
            '../../../panfrost/lib/pan_format.c',
            '../../../panfrost/lib/pan_blend.c',
            '../../../panfrost/lib/pan_desc.c',
            '../../../panfrost/lib/pan_mod.c',
            '../../../panfrost/lib/pan_props.c',
            '../../../panfrost/lib/pan_scratch.c',
            '../../../panfrost/lib/pan_texture.c',
            '../../../panfrost/lib/pan_util.c'),
      c_args : ['-DPAN_ARCH=10'],
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('../../../gallium/frontends/d3d10umd'),
      ],
      link_with : [libpanfrost_compiler],
      dependencies : [dep_libdrm, idep_mesautil, idep_pan_packers,
                      libpanfrost_model_dep, idep_nir],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-common'],
  )

  # D3D9 打开 D3D12 建的共享资源时描述块一段的 D3D9 部分判定
  # （D3D9SharedDesc.h，纯逻辑；PC 单测见 D3D9SharedDesc_test.cpp）来源判定
  # 含四种视频格式退回头部、D3D9 特有的四条拒绝、格式换算与各级子资源的自然
  # 几何。
  #
  # 源文件表、包含目录与依赖照上面 d3d10umd_shared_desc 一项（同一份共用布局
  # 函数、同一个 -DPAN_ARCH=10 的理由）除 d3d10umd 目录外不另加包含目录，被测
  # 两个纯头按相对路径包含 pan_wddm_shared_desc.h 与 rockchip/vcore/
  # VideoFormat.h。
  test('d3d10umd_d3d9_shared_desc',
    executable(
      'd3d10umd_d3d9_shared_desc_test',
      files('../../../gallium/frontends/d3d10umd/D3D9SharedDesc_test.cpp',
            '../../../panfrost/lib/pan_wddm_shared_layout.c',
            '../../../panfrost/lib/pan_layout.c',
            '../../../panfrost/lib/pan_afbc.c',
            '../../../panfrost/lib/pan_format.c',
            '../../../panfrost/lib/pan_blend.c',
            '../../../panfrost/lib/pan_desc.c',
            '../../../panfrost/lib/pan_mod.c',
            '../../../panfrost/lib/pan_props.c',
            '../../../panfrost/lib/pan_scratch.c',
            '../../../panfrost/lib/pan_texture.c',
            '../../../panfrost/lib/pan_util.c'),
      c_args : ['-DPAN_ARCH=10'],
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('../../../gallium/frontends/d3d10umd'),
      ],
      link_with : [libpanfrost_compiler],
      dependencies : [dep_libdrm, idep_mesautil, idep_pan_packers,
                      libpanfrost_model_dep, idep_nir],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # 共享栅栏（建可共享的 monitored fence、按 NT 句柄打开、导出 NT
  # 句柄）的 PC 单测。假传输表 + 两个换名的 SDK 入口——D3DKMTShareObjects 与
  # D3DKMTOpenSyncObjectFromNtHandle2 没进 xport 表（由 pan_wddm_fence.c 直接调），
  # 所以测试把 pan_wddm_fence.c 带进 TU、只换这两个符号。
  # 因此不再链 fence 单库（符号由测试自己提供）。只 x64
  test('pan_wddm_fence_share',
    executable(
      'pan_wddm_fence_share_test',
      files('pan_wddm_fence_share_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # 测试带进 pan_wddm_fence.c，它引 pan_wddm_kmod_priv.h（主仓库 driver/ 的两个
      # 契约头），与 libpankmod 同款 -I
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 自管 GPU VA 区间向 VidMm 预留：假传输表演一个进程的地址空间，两个 kmod 设备
  # （Vulkan 逻辑设备与 WSI 建的 D3D11 设备）共用它，按开发板 vkswap 的映射序列重放。
  # 只 x64
  test('pan_wddm_kmod_va_resv',
    executable(
      'pan_wddm_kmod_va_resv_test',
      files('pan_wddm_kmod_va_resv_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 页表更新（平铺资源的 GPU 地址更新）回调路与 KMT 路两套记录形状、
  # 回调为空与回错时的立即映射退路、128 项分块（127/128/129）、按段组、
  # 重复块映射、栅栏次序（N 之后执行、N+1 之后下一批）与非法参数。真实输入
  # 用开发板实测的 GPU 号 / 纹理特性与 kmtsmoke -UpdateVa 的六项形状。只 x64
  test('pan_wddm_kmod_update_va',
    executable(
      'pan_wddm_kmod_update_va_test',
      files('pan_wddm_kmod_update_va_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # rk3588gpu_uapi.h 与 rk3588gpu_wddm.h 在主仓库 driver/（DEV_QUERY 应答）
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 认适配器时先排除间接显示适配器（KMTQAITYPE_ADAPTERTYPE 的 IndirectDisplayDevice）
  # 纯判定单测：四个输入按开发板原值传入（虚拟显示器适配器 type=0x342、GPU 0x10B、
  # 类型查询失败 0xC0000001），判定函数不发 D3DKMT 调用。只 x64
  test('pan_wddm_kmod_adapter',
    executable(
      'pan_wddm_kmod_adapter_test',
      files('pan_wddm_kmod_adapter_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # RKG_QAI_PRIV_MAGIC 在主仓库 driver/（libpankmod 的 -I 只对它自己）
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 设备被系统置成错误态时补读 D3DKMTGetDeviceState 的日志拼行（纯函数）单测：
  # pan_wddm_kmod.c 的 pan_wddm_kmod_note_nt 在第一次 0xC01E0200 时用它拼行。测试
  # 按 SDK 枚举（d3dkmthk.h 的 D3DKMT_DEVICEEXECUTION_STATE）的全部取值各拼一遍，
  # 页错误读数用开发板实测的 flags 0x1 与 va 0x10005d000，另核查询失败时 nt 照原值
  # 与最长行不截断。头不含 Windows 类型，不需要 driver/ 的契约头。只 x64
  test('pan_wddm_devstate_log',
    executable(
      'pan_wddm_devstate_log_test',
      files('pan_wddm_devstate_log_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # Win32 命名对象的名字换成对象管理器完整路径（pan_wddm_nt_name.h，纯函数）单测：
  # KMT 传输与共享栅栏在调 D3DKMTShareObjects / D3DKMTOpenNtHandleFromName /
  # D3DKMTOpenSyncObjectNtHandleFromName 前用它换名字。输入用开发板按名字导入
  # 失败那次的名字 "Local\vkinterop-9292"，核会话 0 与会话 n 两种目录、前缀、
  # 长度上限与缓冲边界。头不含 Windows 类型。只 x64
  test('pan_wddm_nt_name',
    executable(
      'pan_wddm_nt_name_test',
      files('pan_wddm_nt_name_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 建设备途中失败时的返回值：建 tiler 堆的内层状态取开发板实测的 0xC000009A
  # 等几种，核对 kmod 的返回值与 PanVK 换成的 VkResult；分配器按 PanVK 的约定
  # 逐次失败，核对建 kmod 设备、VM、BO 各自返回空指针且不留对象；枚举回调对
  # 主机内存不足的处理；tiler 堆初始块数与每进程内核对象地址预留区。只 x64
  test('pan_wddm_kmod_create_fail',
    executable(
      'pan_wddm_kmod_create_fail_test',
      files('pan_wddm_kmod_create_fail_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # rk3588gpu_wddm.h 的 Escape 信封与 rk3588gpu_uapi.h 的建堆参数在主仓库 driver/
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 硬件队列共用部分的 PC 单测（能力查询、建上下文带
  # HwQueueSupported、队列随上下文建毁）。假传输表记录收到的 D3DKMT 结构；
  # 未打开时整结构 memcmp 证明与改动前逐字节相同。只 x64
  test('pan_wddm_kmod_hwq',
    executable(
      'pan_wddm_kmod_hwq_test',
      files('pan_wddm_kmod_hwq_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # RKG_CTX_PRIV / RKG_HWQ_PRIV 在主仓库 driver/（libpankmod 的 -I 只对它自己）
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 离线传输两个公开入口的传输类型核对：交 KMT 传输的常量表时 counts 不写出参、
  # destroy 不释放；真的离线传输仍然取计数与释放；空指针什么都不做。只 x64
  test('pan_wddm_offline',
    executable(
      'pan_wddm_offline_test',
      files('pan_wddm_offline_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：d3d10umd Rotate 真轮换的纯逻辑单测（身份循环前移 + 销毁句柄
  # 跟着槽走，不依赖 D3D / gallium，只 #include 前端目录里的 RotateIdentity.h）。
  # 注册在这里而不是 d3d10umd 自己的 meson.build，原因：后者只在 -Dgallium-d3d10umd
  # 档里才被处理，而那些档（build.ps1 -D3d10umd 是 build-tests=false，
  # x4-panfrost.ps1 -D3d10umd 是 arm64 交叉）都运行不了 meson test；`meson test`
  # 实际运行得到的只有这个目录所在的 x64 主档。
  test('d3d10umd_rotate_identity',
    executable(
      'd3d10umd_rotate_identity_test',
      files('../../../gallium/frontends/d3d10umd/RotateIdentity_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 共享表面同步的纯逻辑单测（SharedSync.h：实验开关解析、
  # 要不要屏障、限频与累计）。注册在这里的原因同上一项。
  test('d3d10umd_shared_sync',
    executable(
      'd3d10umd_shared_sync_test',
      files('../../../gallium/frontends/d3d10umd/SharedSync_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-common'],
  )

  # rk3588gpu-win：d3d10umd 顶点缓冲越界取数的兜底口径的纯逻辑单测
  # （VbRobustPolicy.h：零尾巴的字数、交给屏的资源宽度、一次绘制最远取到哪、
  # 判定三档）。用例的数字取自 WebGL CTS 的 out-of-bounds-array-buffers 那一页
  # 与它的板上读数，见测试文件头。注册在这里的原因同上面几项。
  test('d3d10umd_vb_robust',
    executable(
      'd3d10umd_vb_robust_test',
      files('../../../gallium/frontends/d3d10umd/VbRobustPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 放行名单（`*` / `!name` / `!*` / 总开关的语法与次序）和
  # 日志口径（采样、文件大小上限）的纯逻辑单测（UmdPolicy.h，不依赖 windows.h /
  # D3D / gallium）。注册在这里的原因同  /  两项。
  # UmdPolicy_test.cpp是 BitBlt 交换链多重采样呈现的选路（D3D11 与 DXGI 一侧），
  # 因此这一项同时进 d3d10umd-d3d11：改呈现选路的工作流运行
  # `meson test --suite d3d10umd-d3d11` 就能核到它。
  test('d3d10umd_umd_policy',
    executable(
      'd3d10umd_umd_policy_test',
      files('../../../gallium/frontends/d3d10umd/UmdPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-common', 'd3d10umd-d3d11'],
  )

  # d3d10umd 自由线程与延迟上下文的纯逻辑单测（ThreadPolicy.h：能力字、开关的
  # 来源与取值、20 项上下文本地句柄的大小表、录制流的块分配、延迟上下文上 Map 的
  # 切片规则与延迟上下文的状态机）。不依赖 windows.h / WDK / D3D / gallium。
  # 注册在这里的原因同上面几项。
  test('d3d10umd_thread_policy',
    executable(
      'd3d10umd_thread_policy_test',
      files('../../../gallium/frontends/d3d10umd/ThreadPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-common'],
  )

  # d3d10umd 设备锁与加锁的转发的单测（DeviceLock.h 与生成的 DdiTable26.h：成员表
  # 项数与分类、装转发后指针改为转发、不加锁的入口与空槽不变、单线程标志或开关
  # 关时不装、锁可重入、两个线程各调 10000 次转发）。用假的表与假的设备，不依赖
  # WDK 头、D3D 与 gallium；注册在这里的原因同上面几项。
  test('d3d10umd_device_lock',
    executable(
      'd3d10umd_device_lock_test',
      files('../../../gallium/frontends/d3d10umd/DeviceLock_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-common'],
  )

  # 以下三项要 WDK 的 d3d10umddi.h。WDK 头不在 Windows SDK 里，只有打开了要 WDK 的
  # 前端（d3d10umd 前端或 D3D12 用户态驱动）的构建才在 INCLUDE 里带上它；其余档
  # （例如只编 Vulkan 驱动的主档）开 build-tests 时不编这三项。
  if with_gallium_st_d3d10umd or get_option('panfrost-d3d12')
    # d3d10umd 延迟上下文与上下文本地句柄的单测（DeferredContext.h：按分类填满
    # 2.6 表与较短的表、本地句柄只写立即上下文对象的指针、视图的依赖句柄核对、
    # 句柄大小的两次轮询、占位与原因桩的日志与错误码）。表与句柄取 WDK 的
    # d3d10umddi.h（真的 2.6 表），设备与回调是假的。注册在这里的原因同上。
    test('d3d10umd_deferred_context',
      executable(
        'd3d10umd_deferred_context_test',
        files('../../../gallium/frontends/d3d10umd/DeferredContext_test.cpp'),
        include_directories : [
          include_directories('../../../gallium/frontends/d3d10umd'),
          inc_winddk,
        ],
      ),
      suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
    )

    # d3d10umd 延迟上下文的录制引擎的单测（DcRecord.h：记录格式与块分配、参数的深
    # 拷贝、句柄换算、pipe 对象的引用、重放的实参与直接调用逐字段相同、接入的成员
    # 清单与状态守卫）。表与句柄取 WDK 的 d3d10umddi.h（真的 2.6 表），设备、回调与
    # 引用是假的。注册在这里的原因同上。
    test('d3d10umd_dc_record',
      executable(
        'd3d10umd_dc_record_test',
        files('../../../gallium/frontends/d3d10umd/DcRecord_test.cpp'),
        include_directories : [
          include_directories('../../../gallium/frontends/d3d10umd'),
          inc_winddk,
        ],
      ),
      suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
    )

    # d3d10umd 命令列表对象的 PC 单测（CommandList.h）执行的调用序列（清空 → 录制
    # 流 → 清空）、延迟上下文上执行子列表的展开次序与共享体的引用、轻量销毁保留块链与
    # 回收重建、销毁后引用复原、放弃之后的状态机与录制流清空、内存不足的报码路径。
    # 表取 WDK 的 d3d10umddi.h（2.6 表），设备与 pipe 对象是假的。注：注册方式与原因
    # 同上面几条 d3d10umd 单测。
    test('d3d10umd_command_list',
      executable(
        'd3d10umd_command_list_test',
        files('../../../gallium/frontends/d3d10umd/CommandList_test.cpp'),
        include_directories : [
          include_directories('../../../gallium/frontends/d3d10umd'),
          inc_winddk,
        ],
      ),
      suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
    )
  endif

  # rk3588gpu-win：d3d10umd 结构化与原始缓冲资源侧判定的纯逻辑单测
  # （UavPolicy.h：11.0 的 MiscFlags 逐位分界、ByteStride 判定、SRV 原始 /
  # 结构化视图折算成 R32_UINT 字下标）。注册在这里的原因同上面几项。
  test('d3d10umd_uav_policy',
    executable(
      'd3d10umd_uav_policy_test',
      files('../../../gallium/frontends/d3d10umd/UavPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 可读写资源视图建法判定的纯逻辑单测
  # （UavViewPolicy.h：UAV 维度的每个枚举值、缓冲标志 RAW / APPEND / COUNTER
  # 全部组合、元素范围、纹理切片）。注册在这里的原因同上。
  test('d3d10umd_uav_view',
    executable(
      'd3d10umd_uav_view_test',
      files('../../../gallium/frontends/d3d10umd/UavViewPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 计算侧 UAV 绑定判定的纯逻辑单测
  # （UavBindPolicy.h：11_0 的 8 槽与 11_1 的 64 槽范围、越界钳位、初始计数
  # -1 保持）。注册在这里的原因同上。
  test('d3d10umd_uav_bind',
    executable(
      'd3d10umd_uav_bind_test',
      files('../../../gallium/frontends/d3d10umd/UavBindPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 计数拷贝范围判定的纯逻辑单测
  # （UavCounterPolicy.h：目的偏移的 4 字节对齐、偏移 + 4 不越过目的缓冲、
  # 判定次序与 0xFFFFFFFF 的回绕）。注册在这里的原因同上。
  test('d3d10umd_uav_counter',
    executable(
      'd3d10umd_uav_counter_test',
      files('../../../gallium/frontends/d3d10umd/UavCounterPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 可读写资源清除的格式换算单测
  # （UavClearPolicy.h：11_0 硬件格式表 40 个有类型 UAV 写格式的 Uint 取低位、
  # Float 只对浮点 / UNORM / SNORM 成立、原始与结构化缓冲每字写第一个值）。
  # 这个单测要问 util_format_description 的真表与真打包表，所以链
  # idep_mesautil；注册在这里的原因同上。
  test('d3d10umd_uav_clear',
    executable(
      'd3d10umd_uav_clear_test',
      files('../../../gallium/frontends/d3d10umd/UavClearPolicy_test.cpp'),
      gnu_symbol_visibility : 'hidden',
      include_directories : [
        inc_include, inc_src,
        include_directories('../../../gallium/frontends/d3d10umd'),
      ],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # d3d10umd 绘制入口的纯逻辑单测（IndirectDrawPolicy.h）两种间接绘制的参数
  # 缓冲判定（偏移 4 字节对齐、非索引 16 字节 / 索引 20 字节的参数结构从偏移到
  # 缓冲尾放得下、对齐先于范围判），没绑索引缓冲时全零索引缓冲的字节数
  # （ZeroIndexBufferBytes，64 位计算与 128 MiB 上限），以及带索引的间接绘制取
  # 哪一块索引缓冲（ChooseIndirectIndexSource，IA 字节偏移为 0、在缓冲内与越界）。
  # 注册在这里的原因同上面几项。
  test('d3d10umd_indir_draw',
    executable(
      'd3d10umd_indir_draw_test',
      files('../../../gallium/frontends/d3d10umd/IndirectDrawPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 11.0 建带流输出的几何着色器的多流声明判定
  # 纯逻辑单测（GsStreamPolicy.h：条目流号 0..3、同一缓冲只收一条流、空洞不
  # 占输出、RasterizedStream 0..3 与 ~0u、步长 4..1020 B、判定次序）。
  # 注册在这里的原因同上面几项。
  test('d3d10umd_gs_stream',
    executable(
      'd3d10umd_gs_stream_test',
      files('../../../gallium/frontends/d3d10umd/GsStreamPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 查询类型翻译的纯逻辑单测（QueryPolicy.h：
  # 11.0 按流统计与溢出谓词带流号、非流号溢出谓词用"任一流"的 ANY、段外
  # 偏移与不认识的类型拒绝）。注册在这里的原因同上面几项。
  test('d3d10umd_query',
    executable(
      'd3d10umd_query_test',
      files('../../../gallium/frontends/d3d10umd/QueryPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # d3d10umd 外壳与域着色器建入口的纯逻辑单测
  #（TessShaderPolicy.h：三段签名的条数 0、1、32 与越界、私有区大小含
  # 条目区、外壳收 hs（3）域收 ds（4）其余程序类型逐值拒绝）。注册在这里
  # 原因同上面几项。另含绘制前的补丁检查：补丁拓扑段
  # 33～64 的每补丁控制点数换算、补丁拓扑缺外壳或缺域、绑着外壳与域而拓扑
  # 不是补丁、外壳声明的输入控制点数与拓扑不等，逐值核。
  test('d3d10umd_tess_shader',
    executable(
      'd3d10umd_tess_shader_test',
      files('../../../gallium/frontends/d3d10umd/TessShaderPolicy_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 认 panfrost 屏（PresentKitScreen.h：厂商串比对，
  # panfrost 回 "Arm"、软件屏回 "mesa"）的纯逻辑单测。注册在这里的原因同上面三项。
  test('d3d10umd_present_kit_screen',
    executable(
      'd3d10umd_present_kit_screen_test',
      files('../../../gallium/frontends/d3d10umd/PresentKitScreen_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：交帧拷贝程序的两个 NIR 变体都过 nir_validate_shader，
  # 再用开发板 gpu_id=0xa8670005 链 panfrost 编译器。NIR 构造与驱动同源，不建屏对象。
  test('d3d10umd_present_kit_nir',
    executable(
      'd3d10umd_present_kit_nir_test',
      files('../../../gallium/frontends/d3d10umd/PresentKitNir_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('../../../gallium/frontends/d3d10umd'),
      ],
      link_with : [libpanfrost_compiler],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # 10 位输出转换片元着色器（VideoB10Nir.h）的主机单测：拆包算式经常量折叠与
  # VideoB10State.h 的 CPU 参照逐位比较，8 个驱动变体过校验，再照 gallium panfrost
  # 建片元着色器状态与编缺省变体的次序用开发板 gpu_id 编出机器码。驱动侧的系统值与
  # 资源下标两步直接编进测试，链法同下面的 pan_tess_compile（pan_nir_lower_sysvals.c
  # 引用 poly 的改写链，链 libpoly_nir）。
  test('d3d10umd_video_b10_nir',
    executable(
      'd3d10umd_video_b10_nir_test',
      files('../../../gallium/frontends/d3d10umd/VideoB10Nir_test.c',
            '../../../gallium/drivers/panfrost/pan_nir_lower_sysvals.c',
            '../../../gallium/drivers/panfrost/pan_nir_lower_res_indices.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('../../../gallium/frontends/d3d10umd'),
        include_directories('../../../rockchip/vcore'),
        include_directories('../../../gallium/drivers/panfrost'),
      ],
      link_with : [libpanfrost_compiler, libpoly_nir],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-video'],
  )

  # 旧格式原生布局拷贝片元着色器（VideoNativeNir.h）的主机单测：下标算式
  # （Pitch、ChromaOffset 两个常量与线性字节取数）经常量折叠与 VideoNativeState.h
  # CPU 参照逐点比较，2 个驱动变体（亮度、色度）过校验，再照 gallium panfrost
  # 建片元着色器状态与编缺省变体的次序用开发板 gpu_id 编出机器码。两个源常量从
  # 0 号 UBO 读，编译期推入 FAU，编完在 info.push 里核这两项。驱动侧的系统值与
  # 资源下标两步直接编进测试，链法同上面的 d3d10umd_video_b10_nir。
  test('d3d10umd_video_native_nir',
    executable(
      'd3d10umd_video_native_nir_test',
      files('../../../gallium/frontends/d3d10umd/VideoNativeNir_test.c',
            '../../../gallium/drivers/panfrost/pan_nir_lower_sysvals.c',
            '../../../gallium/drivers/panfrost/pan_nir_lower_res_indices.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('../../../gallium/frontends/d3d10umd'),
        include_directories('../../../rockchip/vcore'),
        include_directories('../../../gallium/drivers/panfrost'),
      ],
      link_with : [libpanfrost_compiler, libpoly_nir],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-video'],
  )

  # rk3588gpu-win：分配日志（ETW，provider Microsoft-Windows-D3DUmdLogging）的
  # PC 单测。照上面几个 kmod 单测的写法把实现 #include 进 TU（pan_wddm_umdetw.c），
  # ETW 的三个入口由单测自己给假实现——所以这里不链 advapi32，也不链
  # libpankmod_lib（那份也编同一文件，会重符号）。用例含 rundown 与建删并发。
  test('pan_wddm_umdetw',
    executable(
      'pan_wddm_umdetw_test',
      files('pan_wddm_umdetw_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # 一条消息的私有数据上限（128 KB）的换算与判定单测
  # （pan_wddm_kmod_priv.h 的三个纯函数，分配数取 1、刚好不超、刚好超、远超；
  # 另用假回调表真建一次分配，核对送出的私有数据只有一个分配、48 B、
  # Label 与 ExclusiveVmSeq 为 0）。只 x64
  test('pan_wddm_priv_msg',
    executable(
      'pan_wddm_priv_msg_test',
      files('pan_wddm_priv_msg_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # RKG_ALLOC_PRIV2 在主仓库 driver/（libpankmod 的 -I 只对它自己）
      c_args : libpankmod_extra_args,
      link_with : [libpankmod_lib], dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：kmod 的分配日志挂点（建、导入、释放）与 bo_set_label 的
  # PC 单测。这里链 libpankmod_lib（用真的 pan_wddm_kmod.c / pan_kmod.c），
  # 假的是运行时回调表（pan_wddm_xport_d3ddi.c 由本 TU 直接 #include）与 ETW
  # 三个入口——后者由单测定义，所以不链 advapi32（同上一项）。用例核对事件
  # 序列、标签 → 用途、重命名，以及内核调用次序未变。
  test('pan_wddm_kmod_umdetw',
    executable(
      'pan_wddm_kmod_umdetw_test',
      files('pan_wddm_kmod_umdetw_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      link_with : [libpankmod_lib],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：资源级让出与收回的纯逻辑单测（pan_resource.h：资源 → BO 的
  # 收集、让出顺序、优先级越界、收回结果的合并与有效标记）。只包含头文件、BO
  # 级入口全是假实现，所以不链 gallium 也不链 libpankmod_lib。注册在这里而不是
  # gallium drivers/panfrost 的 meson.build：后者所在档（-D3d10umd / arm64）运行不了
  # meson test，原因同上面几个 d3d10umd 纯逻辑单测。
  test('pan_resource_offer',
    executable(
      'pan_resource_offer_test',
      files('pan_resource_offer_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('../../../gallium/drivers/panfrost'),
      ],
      dependencies : [idep_nir],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：DXGI 入口的让出与收回的纯逻辑单测（DxgiOffer.h：按句柄逐个
  # 让出与收回、pDiscarded 逐个回填、轮换过身份的资源按当前身份处理）。只包含
  # 头文件， 的资源级入口全是假实现。注册在这里的原因同上。
  test('d3d10umd_dxgi_offer',
    executable(
      'd3d10umd_dxgi_offer_test',
      files('../../../gallium/frontends/d3d10umd/DxgiOffer_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 的 DXGI Gamma 能力（GammaCaps.h：DXGI_1 的 1025 个
  # 控制点、位置 i/1024、首末位置 0.0 与 1.0）的纯逻辑单测。只包含头文件，
  # 不依赖 WDK / D3D10 / gallium。注册在这里的原因同上面几个 d3d10umd 纯逻辑单测。
  test('d3d10umd_gamma_caps',
    executable(
      'd3d10umd_gamma_caps_test',
      files('../../../gallium/frontends/d3d10umd/GammaCaps_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 多平面叠加呈现（DXGI 1.2 三个入口）的纯逻辑单测
  # （MpoPresent.h：开关、内核能力折算、RGB 叠加的格式位、平面属性换算、核对与
  # 呈现清单）。只包含头文件，不依赖 WDK / D3D10 / gallium。注册在这里的原因同
  # 上面几个 d3d10umd 纯逻辑单测。
  test('d3d10umd_mpo_present',
    executable(
      'd3d10umd_mpo_present_test',
      files('../../../gallium/frontends/d3d10umd/MpoPresent_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # d3d10umd 呈现在打开硬件调度时选哪个回调的纯逻辑单测（PresentHwq.h：DXGI
  # 回调表末尾两项按接口能不能读、回退次序、路径说明行的频次）。只包含头文件。注册在这里的原因同上面几个 d3d10umd 纯逻辑单测。
  test('d3d10umd_present_hwq',
    executable(
      'd3d10umd_present_hwq_test',
      files('../../../gallium/frontends/d3d10umd/PresentHwq_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：D3D9 OpenAdapter 入口两道门（拒绝名单结果 × 接口版本档）
  # 纯逻辑单测（D3D9Open.h；版本档从 0x11000 到 0x2003 每一档都传入，名单
  # 语法本身的覆盖在 UmdPolicy_test.cpp）。注册在这里的原因同上面几项。
  test('d3d10umd_d3d9_open',
    executable(
      'd3d10umd_d3d9_open_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Open_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # rk3588gpu-win：BO 缓存取出/淘汰判定的单测（源在 gallium/drivers/panfrost）。
  # 默认 x64 构建的 -Dgallium-drivers= 为空，不会进 gallium/drivers/panfrost 的
  # meson.build，所以默认构建在这里注册；开 gallium panfrost 的构建由那个目录
  # 注册，用 not with_gallium_panfrost 避免同名测试注册两次。
  if not with_gallium_panfrost
    test('pan_bo_cache',
      executable(
        'pan_bo_cache_test',
        files('../../../gallium/drivers/panfrost/pan_bo_cache_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        dependencies : [idep_mesautil, idep_pan_packers],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 一次提交的等待判定（判定是 gallium/drivers/panfrost 的
  # pan_fence_wait.h，pan_fence.c 用同一份）。注册方式照上面的 pan_bo_cache：
  # 默认 x64 构建不进 gallium/drivers/panfrost 的 meson.build，所以在这里注册；
  # 开 gallium panfrost 的档由那个目录注册，用 not with_gallium_panfrost 避免
  # 同名测试注册两次。
  if not with_gallium_panfrost
    test('pan_fence_wait',
      executable(
        'pan_fence_wait_test',
        files('../../../gallium/drivers/panfrost/pan_fence_wait_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 着色器常量数据（gallium/drivers/panfrost 的 pan_nir_lower_constant_data.c）
  # 按动态下标读的大常量表挪进常量数据，编过 v10 后不用线程栈。注册方式同上面的
  # pan_bo_cache，链法同 d3d10umd_video_b10_nir。
  if not with_gallium_panfrost
    test('pan_nir_lower_constant_data',
      executable(
        'pan_nir_lower_constant_data_test',
        files('../../../gallium/drivers/panfrost/pan_nir_lower_constant_data_test.c',
              '../../../gallium/drivers/panfrost/pan_nir_lower_constant_data.c',
              '../../../gallium/drivers/panfrost/pan_nir_lower_sysvals.c',
              '../../../gallium/drivers/panfrost/pan_nir_lower_res_indices.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        link_with : [libpanfrost_compiler, libpoly_nir],
        dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 删除着色器 CSO 前的绑定判定（判定是 gallium/drivers/panfrost 的
  # pan_shader_bind.h，panfrost_delete_shader_state 用同一份）。注册方式同上一条：
  # 默认 x64 构建不进 gallium/drivers/panfrost 的 meson.build，所以在这里注册；
  # 开 gallium panfrost 的档由那个目录注册，用 not with_gallium_panfrost 避免
  # 同名测试注册两次。
  if not with_gallium_panfrost
    test('pan_shader_forget',
      executable(
        'pan_shader_forget_test',
        files('../../../gallium/drivers/panfrost/pan_shader_forget_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 设备 UUID、LUID 与驱动 UUID 的拼法单测（源在
  # gallium/drivers/panfrost）。三个拼法都是 pan_device_id.h 的纯函数，pan_screen.c
  # 回调逐个调它们。注册方式照上面的 pan_bo_cache：默认 x64 构建不进
  # gallium/drivers/panfrost 的 meson.build，所以在这里注册；开 gallium panfrost
  # 档由那个目录注册，用 not with_gallium_panfrost 避免同名测试注册两次。
  if not with_gallium_panfrost
    test('pan_device_id',
      executable(
        'pan_device_id_test',
        files('../../../gallium/drivers/panfrost/pan_device_id_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        dependencies : [idep_mesautil],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 子组能力的取值单测（源在 gallium/drivers/panfrost）。取值是
  # pan_subgroup_caps.h 的纯函数，pan_screen.c 用它填子组宽、最大子组数、支持的
  # 阶段与运算。注册方式照上面的 pan_device_id：默认 x64 构建不进
  # gallium/drivers/panfrost 的 meson.build，所以在这里注册；开 gallium panfrost
  # 档由那个目录注册，用 not with_gallium_panfrost 避免同名测试注册两次。
  if not with_gallium_panfrost
    test('pan_subgroup_caps',
      executable(
        'pan_subgroup_caps_test',
        files('../../../gallium/drivers/panfrost/pan_subgroup_caps_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 按共享句柄导入共享分配的判定单测（源在 gallium/drivers/panfrost 的
  # pan_resource_ext_mem_win32_test.c）。默认 x64 构建
  # 不进 gallium/drivers/panfrost 的 meson.build，开 gallium panfrost 的档由那个
  # 目录注册；这个档的注册在上一级的 meson.build，不在这里——测试要链
  # libpanfrost_dep，而它在本文件之后的 subdir 之外才声明。

  # 资源映射失败时的原因行（源在 gallium/drivers/panfrost，纯函数在
  # pan_resource_map_fail.h，仅依赖标准头与 util/u_atomic.h）。注册方式同上面的
  # pan_subgroup_caps：默认 x64 构建不进入 gallium/drivers/panfrost 的
  # meson.build，因此在这里注册；启用 gallium panfrost 的档由那个目录注册。
  if not with_gallium_panfrost
    test('pan_resource_map_fail',
      executable(
        'pan_resource_map_fail_test',
        files('../../../gallium/drivers/panfrost/pan_resource_map_fail_test.c'),
        include_directories : [
          inc_include, inc_src,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 视图类别与"二维图像建在缓冲上"的布局换算（源在 gallium/drivers/panfrost，
  # 纯函数在 pan_tex2d_from_buf.h，依赖标准头与 pipe/p_defines.h，所以带上
  # inc_gallium）。注册方式同上面的 pan_resource_map_fail：默认 x64 构建不进入
  # gallium/drivers/panfrost 的 meson.build，因此在这里注册；启用 gallium panfrost
  # 档由那个目录注册，用 not with_gallium_panfrost 避免同名测试注册两次。
  if not with_gallium_panfrost
    test('pan_tex2d_from_buf',
      executable(
        'pan_tex2d_from_buf_test',
        files('../../../gallium/drivers/panfrost/pan_tex2d_from_buf_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 写外部内存的顶点阶段的绘制选路（源在 gallium/drivers/panfrost，纯函数在
  # pan_sidefx.h，只依赖标准头与 gallium 的 pipe/p_defines.h）。注册方式同上面的 pan_resource_map_fail：默认
  # x64 构建不进入 gallium/drivers/panfrost 的 meson.build，因此在这里注册；启用
  # gallium panfrost 的档由那个目录注册，用 not with_gallium_panfrost 避免同名测试
  # 注册两次。
  if not with_gallium_panfrost
    test('pan_sidefx',
      executable(
        'pan_sidefx_test',
        files('../../../gallium/drivers/panfrost/pan_sidefx_test.c'),
        include_directories : [
          inc_include, inc_src, inc_gallium,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 外壳与域两个阶段的能力判定与边界（源在 gallium/drivers/panfrost，
  # 纯函数在 pan_tess_caps.h，只依赖标准头）。pan_screen.c 的能力位与 pan_tess.c 的
  # 建状态、set_patch_vertices 调的是同一份。注册方式照上面的 pan_resource_map_fail：
  # 默认 x64 构建不进 gallium/drivers/panfrost 的 meson.build，所以在这里注册；
  # 开 gallium panfrost 的档由那个目录注册，用 not with_gallium_panfrost 避免撞名。
  if not with_gallium_panfrost
    test('pan_tess_caps',
      executable(
        'pan_tess_caps_test',
        files('../../../gallium/drivers/panfrost/pan_tess_caps_test.c'),
        include_directories : [
          inc_include, inc_src,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 多视口的槽位、按号取值与硬件裁剪框、深度夹取的并集（源在 gallium/drivers/panfrost，
  # 纯函数在 pan_viewport_array.h）。pan_context.c 的 set 入口与 pan_cmdstream.c 的
  # panfrost_emit_viewport 调的是同一份；单视口时并集与改前逐值相同。注册方式照上一项
  # pan_tess_caps：默认 x64 构建在这里注册，开 gallium panfrost 的档由那个目录注册。
  if not with_gallium_panfrost
    test('pan_viewport_array',
      executable(
        'pan_viewport_array_test',
        files('../../../gallium/drivers/panfrost/pan_viewport_array_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        dependencies : [idep_mesautil],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 运行时着色器缓存的键、值的序列化与钩子分发（源在 gallium/drivers/panfrost，
  # 纯函数在 pan_shader_cache.h）。pan_disk_cache.c 把编译结果拆成三段交给它，
  # d3d10umd 的 ShaderCache.cpp 填钩子；钩子为空时不缓存。注册方式同上一条。
  if not with_gallium_panfrost
    test('pan_shader_cache',
      executable(
        'pan_shader_cache_test',
        files('../../../gallium/drivers/panfrost/pan_shader_cache_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        dependencies : [idep_mesautil],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 外壳与域两个阶段 poly 内部指令的落法单测（源在
  # gallium/drivers/panfrost）。两个阶段按驱动同序走 poly 改写与驱动侧降低
  #（panfrost_nir_lower_poly_intrinsics + panfrost_nir_lower_sysvals），逐层核
  # 剩下的 *_poly 指令名与 sysval 映射。pan_nir_lower_sysvals.c 直接编进测试
  #（默认档不进 gallium panfrost 目录，libpanfrost 里没有这份）poly 的改写
  # 链 libpoly_nir（with_poly 随 panfrost Vulkan 驱动打开，默认档也建），
  # 编译器选项与 pan_get_nir_shader_compiler_options 来自 libpanfrost_compiler
  #（同上面 d3d10umd_present_kit_nir 的链法）。注册方式照上一项 pan_tess_caps：
  # 开 gallium panfrost 的档由那个目录注册，用 not with_gallium_panfrost 避免撞名。
  if not with_gallium_panfrost
    test('pan_tess_poly',
      executable(
        'pan_tess_poly_test',
        files('../../../gallium/drivers/panfrost/pan_tess_poly_test.c',
              '../../../gallium/drivers/panfrost/pan_nir_lower_sysvals.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        link_with : [libpanfrost_compiler, libpoly_nir],
        dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 外壳编成计算程序的单测（源在 gallium/drivers/panfrost）。走驱动
  # 侧编译入口的 NIR 一侧（pan_tess.h 的 panfrost_tcs_compile_nir），核阶段与工作
  # 组宽度、输出布局与因子槽落点，末段照 panfrost_shader_compile 对计算程序的次序
  # 编过 v10。pan_nir_lower_sysvals.c、pan_nir_lower_res_indices.c 与线框用例要的
  # pan_polygon_mode_gs.c 直接编进测试（同上面 d3d10umd_present_kit_nir 的链法）poly 的改写链 libpoly_nir。注册方式
  # 照上一项 pan_tess_poly：开 gallium panfrost 的档由那个目录注册，
  # not with_gallium_panfrost 避免撞名。
  if not with_gallium_panfrost
    test('pan_tess_compile',
      executable(
        'pan_tess_compile_test',
        files('../../../gallium/drivers/panfrost/pan_tess_compile_test.c',
              '../../../gallium/drivers/panfrost/pan_nir_lower_sysvals.c',
              '../../../gallium/drivers/panfrost/pan_nir_lower_res_indices.c',
              '../../../gallium/drivers/panfrost/pan_polygon_mode_gs.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        link_with : [libpanfrost_compiler, libpoly_nir],
        dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 子组数降级的单测（源在 gallium/drivers/panfrost）。降级是
  # pan_nir_lower_num_subgroups.h 的内联函数，panfrost_shader_compile 对计算程序在
  # 进编译器之前调它；工作组大小可变与固定两种内核各核一遍，再照驱动的次序把可变
  # 内核编过 v10。链法与注册方式照上一项 pan_tess_compile。
  if not with_gallium_panfrost
    test('pan_nir_lower_num_subgroups',
      executable(
        'pan_nir_lower_num_subgroups_test',
        files('../../../gallium/drivers/panfrost/pan_nir_lower_num_subgroups_test.c',
              '../../../gallium/drivers/panfrost/pan_nir_lower_sysvals.c',
              '../../../gallium/drivers/panfrost/pan_nir_lower_res_indices.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        link_with : [libpanfrost_compiler, libpoly_nir],
        dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 细分器参数换算的单测（源在 gallium/drivers/panfrost）。换算是 pan_tess_params.h
  # 纯函数，驱动与单测共用；CPU 参照是 gallium 的微软参考细分器
  #（gallium/auxiliary/tessellator），Windows 档的 libgallium 只在带 LLVM 时编
  # 它，这里把两份源直接编进测试目标。注册方式照上一项 pan_tess_compile：
  # not with_gallium_panfrost 避免与那个目录注册的同名测试撞车。
  if not with_gallium_panfrost
    test('pan_tess_params',
      executable(
        'pan_tess_params_test',
        files('../../../gallium/drivers/panfrost/pan_tess_params_test.c',
              '../../../gallium/auxiliary/tessellator/tessellator.cpp',
              '../../../gallium/auxiliary/tessellator/p_tessellator.cpp'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        dependencies : [idep_mesautil],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 每笔补丁绘制计划的单测（源在 gallium/drivers/panfrost）。计划是 pan_tess_plan.h
  # 纯函数，驱动与单测共用，不链其它目标。注册方式照上一项 pan_tess_params：
  # not with_gallium_panfrost 避免与那个目录注册的同名测试撞车。
  if not with_gallium_panfrost
    test('pan_tess_plan',
      executable(
        'pan_tess_plan_test',
        files('../../../gallium/drivers/panfrost/pan_tess_plan_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        dependencies : [idep_mesautil],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 细分链顶点与外壳两段参数填法的单测（源在
  # gallium/drivers/panfrost）。填法是 pan_tess_chain.h 的纯函数，驱动与单测
  # 共用，不链其它目标。注册方式照上一项 pan_tess_plan：not
  # with_gallium_panfrost 避免与那个目录注册的同名测试撞车。
  if not with_gallium_panfrost
    test('pan_tess_chain',
      executable(
        'pan_tess_chain_test',
        files('../../../gallium/drivers/panfrost/pan_tess_chain_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        dependencies : [idep_mesautil],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 域着色器直接写流输出时内部直通几何着色器的形态单测（源在
  # gallium/drivers/panfrost）。直通程序由 pan_gs.h 的 panfrost_gs_passthrough_nir
  # 调共用生成器 pan_nir_passthrough_gs（libpanfrost_compiler）生成、之后与驱动同序走
  # nir_lower_io 与 poly_nir_lower_gs；驱动的编译与接线要 pipe 上下文，不在单测里运行。链法与
  # pan_tess_compile 相同（poly 的改写链 libpoly_nir、编译器选项与
  # pan_get_nir_shader_compiler_options 来自 libpanfrost_compiler）。注册方式照上一项
  # pan_tess_stats：not with_gallium_panfrost 避免与那个目录注册的同名测试撞车。
  if not with_gallium_panfrost
    test('pan_gs_tess_so',
      executable(
        'pan_gs_tess_so_test',
        files('../../../gallium/drivers/panfrost/pan_gs_tess_so_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
        link_with : [libpanfrost_compiler, libpoly_nir],
        dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 管线统计 GPU 计数的单测（源在 gallium/drivers/panfrost）。布局、写哪几格与换算
  # 是 pan_tess_stats.h 的纯函数，驱动与单测共用，不链其它目标。注册方式照上一项
  # pan_tess_chain：not with_gallium_panfrost 避免与那个目录注册的同名测试撞车。
  if not with_gallium_panfrost
    test('pan_tess_stats',
      executable(
        'pan_tess_stats_test',
        files('../../../gallium/drivers/panfrost/pan_tess_stats_test.c'),
        include_directories : [
          inc_include, inc_src,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 流输出统计、溢出谓词与 DrawAuto 顶点数的换算单测（源在 gallium/drivers/
  # panfrost）。换算是 pan_so_stats.h 的纯函数，驱动与单测共用，不链其它目标。
  # 注册方式照上一项 pan_tess_stats：not with_gallium_panfrost 避免与那个目录注册
  # 同名测试撞车。
  if not with_gallium_panfrost
    test('pan_so_stats',
      executable(
        'pan_so_stats_test',
        files('../../../gallium/drivers/panfrost/pan_so_stats_test.c'),
        include_directories : [
          inc_include, inc_src,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # 只有 GPU 地址的资源（平铺资源）的视图地址与批次跟踪判定的单测（源在
  # gallium/drivers/panfrost/pan_gpu_va_only.h，只用到标准头）。注册方式照上一项
  # pan_so_stats：not with_gallium_panfrost 避免与那个目录注册的同名测试撞车。
  if not with_gallium_panfrost
    test('pan_gpu_va_only',
      executable(
        'pan_gpu_va_only_test',
        files('../../../gallium/drivers/panfrost/pan_gpu_va_only_test.c'),
        include_directories : [
          inc_include, inc_src,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # GPU 计数器换纳秒的换算（源在 gallium/drivers/panfrost/pan_timebase.h，只用到
  # 标准头）：D3D 的 TIMESTAMP 结果是纳秒、DISJOINT 报每秒 1e9 个计数。注册方式照
  # 上面的 pan_gpu_va_only：开 gallium panfrost 的档由那个目录注册，这里用
  # not with_gallium_panfrost 避免同名测试注册两次。
  if not with_gallium_panfrost
    test('pan_timebase',
      executable(
        'pan_timebase_test',
        files('../../../gallium/drivers/panfrost/pan_timebase_test.c'),
        include_directories : [
          inc_include, inc_src,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'pan-gallium'],
    )
  endif

  # rk3588gpu-win：计算工作组上限与开发板 Vulkan 驱动报值对照的纯逻辑单测
  # （源在 gallium/drivers/panfrost/pan_compute_caps.h，只算三个数，不建屏、
  # 不碰设备对象）。注册方式照上一项 pan_bo_cache：默认 x64 构建的
  # -Dgallium-drivers= 为空，不会进 gallium/drivers/panfrost 的 meson.build，
  # 所以在这里注册；开 gallium panfrost 的档用 not with_gallium_panfrost 跳过，
  # 避免与那个目录注册的同名测试撞车。
  if not with_gallium_panfrost
    test('pan_compute_caps',
      executable(
        'pan_compute_caps_test',
        files('pan_compute_caps_test.c'),
        include_directories : [
          inc_include, inc_src, inc_panfrost,
          include_directories('../../../gallium/drivers/panfrost'),
        ],
      ),
      suite : ['panfrost', 'kmod'],
    )
  endif

  # rk3588gpu-win：D3D9 GetCaps 的纯逻辑单测（D3D9Caps.h）D3DDDICAPS_TYPE
  # 取值 1～51 逐个传入一遍，格式表与 pipe_format 一一对照——对照用的是真表，
  # pan_format.c 按 PAN_ARCH=10 编进测试（与 DLL 里链的 v10 表同源），生成
  # 头走 idep_pan_packers，块大小与浮点判定走 mesautil。注册在这里的原因同
  # 上面几项。
  test('d3d10umd_d3d9_caps',
    executable(
      'd3d10umd_d3d9_caps_test',
      files(
        '../../../gallium/frontends/d3d10umd/D3D9Caps_test.cpp',
        '../../../gallium/frontends/d3d10umd/D3D9CapsPanBridge.c',
        '../pan_format.c',
      ),
      c_args : ['-DPAN_ARCH=10'],
      include_directories : [
        inc_include, inc_src, inc_gallium, inc_panfrost,
        include_directories('../../../gallium/frontends/d3d10umd'),
      ],
      dependencies : [idep_pan_packers, idep_mesautil],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # rk3588gpu-win：D3D9 函数表处置表与建屏门槛的纯逻辑单测
  # （D3D9FuncTable.h）121 个成员逐项核对处置与名字唯一性、"记一次后计数"
  # 判定、建屏的 WDDM2_1_2 回调门槛。注册在这里的原因同上面几项。
  test('d3d10umd_d3d9_functable',
    executable(
      'd3d10umd_d3d9_functable_test',
      files('../../../gallium/frontends/d3d10umd/D3D9FuncTable_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # D3D9 内容保护的纯逻辑单测（D3D9Crypto.h）类型 42 的出参核对与前 40
  # 字节清零、类型 43 的写 0 判定、结构常量、GUID 成串、通道类型与证书类型
  # 名字、十三个入口的原因串表。纯头只引标准头。注册在这里的原因同上。
  test('d3d10umd_d3d9_crypto',
    executable(
      'd3d10umd_d3d9_crypto_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Crypto_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # rk3588gpu-win：D3D9 资源分配的纯逻辑单测（D3D9Alloc.h）D3DDDIFORMAT
  # 0～130 全值过 DXGI 映射（正反双向往返）、资源类型矩阵过自建分配判定、
  # 两级私有数据的字段构建与打开方的不可信输入校验。开发板实收的 pipe 格式与
  # 绑定位（282 / 0x100082 / 105 / 0x10000a）要对 mesa 自己的格式枚举与
  # PIPE_BIND_* 位，所以这一项带 gallium 头（同 d3d10umd_d3d9_caps 的口径）。
  # 注册在这里的原因同上面几项。
  test('d3d10umd_d3d9_alloc',
    executable(
      'd3d10umd_d3d9_alloc_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Alloc_test.cpp'),
      include_directories : [
        inc_include, inc_src, inc_gallium,
        include_directories('../../../gallium/frontends/d3d10umd'),
      ],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # rk3588gpu-win：D3D9 Lock/Unlock 的纯逻辑单测（D3D9Lock.h）LOCK 标志
  # 10 位全组合过 PIPE_MAP usage 映射、Discard 的整资源升级、映射失败的返回
  # 码、销毁归属（前端发不发 pfnDeallocateCb）与"记一次后计数"槽。注册在
  # 这里原因同上面几项。
  test('d3d10umd_d3d9_lock',
    executable(
      'd3d10umd_d3d9_lock_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Lock_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # rk3588gpu-win：D3D9 着色器字节码扫描的纯逻辑单测（D3D9ShaderScan.h）
  # $FF 注释识别（带与不带各一）、版本令牌解析、首个不支持的操作码（vs/ps
  # 1.1、2.0、3.0 的 fxc 真实样本各传入一遍，手写 ps_1_1 补 fxc 不收的版本，
  # SDK 未定取值按"宁可少报不误报"核对）。注册在这里原因同上面几项。
  test('d3d10umd_d3d9_shader_scan',
    executable(
      'd3d10umd_d3d9_shader_scan_test',
      files('../../../gallium/frontends/d3d10umd/D3D9ShaderScan_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # tgsi_to_nir 取数指令翻译的单测：传入开发板 ParallaxOcclusionMapping 像素着
  # 色器实际翻出的 TGSI 全文（9 条 TXD、2 条 TEX），断翻译成功、NIR 过校验、
  # TXD 的梯度源与坐标族口径一致（ttn_tex 坐标族源的长度按 instr 字段现算
  # 回归核对）。tgsi_to_nir.c 与 TGSI 文本解析的几份源直接编进测试目标——它们在
  # libgallium 里，而这个目录看不到那个变量，也不为单测把整份 libgallium 拉
  # 进来；编译器选项取 panfrost 的 Valhall v10（开发板 G610），不建屏对象。
  # 注册在这里原因同上面几项。
  test('tgsi_to_nir_txd',
    executable(
      'tgsi_to_nir_txd_test',
      files('../../../gallium/auxiliary/nir/tgsi_to_nir_test.c',
            '../../../gallium/auxiliary/nir/tgsi_to_nir.c',
            '../../../gallium/auxiliary/tgsi/tgsi_text.c',
            '../../../gallium/auxiliary/tgsi/tgsi_build.c',
            '../../../gallium/auxiliary/tgsi/tgsi_parse.c',
            '../../../gallium/auxiliary/tgsi/tgsi_scan.c',
            '../../../gallium/auxiliary/tgsi/tgsi_info.c',
            '../../../gallium/auxiliary/tgsi/tgsi_dump.c',
            '../../../gallium/auxiliary/tgsi/tgsi_from_mesa.c',
            '../../../gallium/auxiliary/tgsi/tgsi_util.c',
            '../../../gallium/auxiliary/tgsi/tgsi_sanity.c',
            '../../../gallium/auxiliary/tgsi/tgsi_strings.c',
            '../../../gallium/auxiliary/tgsi/tgsi_iterate.c',
            '../../../gallium/auxiliary/cso_cache/cso_hash.c',
            '../../../gallium/auxiliary/cso_cache/cso_cache.c'),
      include_directories : [
        inc_include, inc_src, inc_gallium, inc_gallium_aux,
      ],
      link_with : [libpanfrost_compiler],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-shader'],
  )

  # rk3588gpu-win：D3D9 Present 交运行时回调的纯逻辑单测（D3D9Present.h）
  # PRESENTFLAGS 位值与 Reserved 未定取值、出口判定的 16 组布尔优先级、D3D9
  # 运行时实际会发的呈现形态（窗口化 Blt、全屏 Flip、带目的分配、无分配句柄、
  # MSAA、组丢失）各传入一遍、D3DDDICB_PRESENT 分配字段直通。注册在这里原因
  # 同上面几项。同一程序另测交帧前的拷贝程序登记判定（DecideKitGate）。
  test('d3d10umd_d3d9_present',
    executable(
      'd3d10umd_d3d9_present_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Present_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # D3D9 多平面叠加与直接翻转的纯换算单测（D3D9Mpo.h）平面属性的标志、
  # 旋转、混合、拉伸质量、YCbCrFlags 与视频帧格式逐值换算，能力类型 47 与
  # 49 的答案与 MpoPresent.h 的折算逐项相同、出参大小不符与组号越界，核对
  # 平面表的资源与子资源检查，呈现清单与 BuildPresentList 同一口径，直接翻转
  # 快照换成共用的资源事实后与 pan_wddm_dflip_check 的答案相同。注册在这里
  # 原因同上面几项。
  test('d3d10umd_d3d9_mpo',
    executable(
      'd3d10umd_d3d9_mpo_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Mpo_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # D3D9 四个可选资源入口的纯判定单测（D3D9ResOpt.h）系统内存上传的整面与
  # 子框、框的次序与范围、块压缩的块对齐与 6x6 mip 的边长、缓冲的字节区间与
  # 源字节数；丢弃的子资源范围；单色卷积核宽高 1～7；按位合成的句柄、矩形数
  # 与四个操作。注册在这里的原因同上面几项。
  test('d3d10umd_d3d9_resopt',
    executable(
      'd3d10umd_d3d9_resopt_test',
      files('../../../gallium/frontends/d3d10umd/D3D9ResOpt_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # rk3588gpu-win：D3D9 渲染状态取值到 gallium 取值的纯换算单测
  # （D3D9StateConvert.h）D3DBLEND、D3DBLENDOP、D3DCMPFUNC、D3DSTENCILOP、
  # D3DCULL、D3DFILLMODE、D3DSHADEMODE、D3DCOLORWRITEENABLE 的每个 SDK 取值
  # 逐个过，另传入枚举外的取值（0、超界、FORCE_DWORD 哨兵）与开发板日志见过的
  # 未定取值形态 0xffffffff；组合因子展开、颜色写掩码全组合、深度偏移置位、
  # 浮点位型重解释。D9. 加采样状态十～十七组；D9. 加视口与深度范围、
  # 点大小、三个状态对象缓存键的相等判定十八～二十一组。注册在这里原因同
  # 上面几项。
  test('d3d10umd_d3d9_state_convert',
    executable(
      'd3d10umd_d3d9_state_convert_test',
      files('../../../gallium/frontends/d3d10umd/D3D9StateConvert_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # rk3588gpu-win：D3D9 查询 DDI 的纯逻辑单测（D3D9Query.h）D3DDI 查询
  # 类型到 gallium 查询的翻译（支持五类逐值、不支持的 SDK 类型与枚举外取值
  # 全回哨兵）、issue 标志（只有遮挡与时间戳间断吃 BEGIN）、结果布局字节
  # 数、支持集自洽。开发板从未收到过查询入口调用（旧实现的 WARNING 行没有命中），按 SDK 逐值输入，实收值待探针 -query 上板回
  # 填。注册在这里原因同上面几项。
  test('d3d10umd_d3d9_query',
    executable(
      'd3d10umd_d3d9_query_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Query_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # rk3588gpu-win：D3D9 显存让出与收回、CreateResource2 的纯逻辑单测
  # （D3D9Offer.h）让出优先级 0～4 逐值与枚举外、Flags2 四位与保留位逐值
  # （含组合与全 1）、逐个句柄的三种解析结果（空句柄 / 无 GPU 分配 / 有
  # gallium 资源）下的让出与收回计数、bos 累计与 pDiscarded 回填。开发板从未
  # 收到过 D3D9 的让出、收回与 CreateResource2 调用（开发板全目录无 D3D9 命中），按 SDK 逐值输入，实收值待上板回填。
  # 注册在这里原因同上面几项。
  test('d3d10umd_d3d9_offer',
    executable(
      'd3d10umd_d3d9_offer_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Offer_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # rk3588gpu-win：D3D9 设备丢失与移除的纯逻辑单测（D3D9Lost.h）SDK 的
  # 每个 D3DDDIERR_* 返回码、内核 STATUS_DEVICE_REMOVED、D3D9 运行时的
  # 丢失一族逐值分类；OK/LOST/REMOVED 三态状态机；全屏翻页失败升级成丢失
  # （窗口帧不改状态）运行时 Reset 重建主表面清 LOST、不清 REMOVED；入口
  # 在两种状态下回 D3DDDIERR_DEVICEREMOVED；gallium 的 pipe_reset_status
  # 0～3 与枚举外值按设备移除。开发板从未收到过 D3D9 的丢失与移除返回码
  # （-removed/-fs 尚未上板），按 SDK 逐值输入，实收值待上板
  # 回填。注册在这里原因同上面几项。
  test('d3d10umd_d3d9_lost',
    executable(
      'd3d10umd_d3d9_lost_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Lost_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # 三角形 list/strip/fan 的 POINT/WIREFRAME 绘制计划，
  # 索引与非索引路径分别核对输出拓扑和索引数。
  test('d3d10umd_d3d9_unfilled',
    executable(
      'd3d10umd_d3d9_unfilled_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Unfilled_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # 没有顶点着色器、声明带 POSITIONT 时的固定功能顶点处理规则
  # （D3D9FfVertex.h）。按 TrackMania 开发板实收的声明与运行时 `$FF` 像素
  # 着色器令牌输入（哈希与日志对得上）何时生成顶点阶段、缺漫反射取白色、
  # 顶点雾取镜面 alpha。注册在这里原因同上面几项。
  test('d3d10umd_d3d9_ff_vertex',
    executable(
      'd3d10umd_d3d9_ff_vertex_test',
      files('../../../gallium/frontends/d3d10umd/D3D9FfVertex_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # D3D9 坐标环绕（D3DRS_WRAP0～15）的纯判定（D3D9Wrap.h）状态号与取值到
  # 分量掩码、像素着色器输入到掩码、图元要不要经几何着色器、参考换算（期望值
  # 取电脑上 NVIDIA 原生 D3D9 对探针环绕相的读回）、几何着色器缓存键与选槽。
  # 注册在这里原因同上面几项。
  test('d3d10umd_d3d9_wrap',
    executable(
      'd3d10umd_d3d9_wrap_test',
      files('../../../gallium/frontends/d3d10umd/D3D9Wrap_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # D3D9 的用户内存资源（CreateResource2 带 UserMemory，D3D9UserMem.h）
  # 按 ILSpy（WPF）开发板实收的形态（pool=1、单个表面、flags=0）判收不收，
  # 子资源布局按 SysMemPitch 与文档行距，写入后经 Lock、拷贝源、回读三条
  # 路径读回逐字节一致。注册在这里原因同上面几项。
  test('d3d10umd_d3d9_user_mem',
    executable(
      'd3d10umd_d3d9_user_mem_test',
      files('../../../gallium/frontends/d3d10umd/D3D9UserMem_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # D3D9 着色器翻译在没有"0 乘任何数得 0"规则的 GPU 上的钳位（D3D9NonLegacyMath.h）
  # 按 d3d9.dll 实发的固定功能聚光灯与多光源着色器逐条复算，探针 -ff2 的
  # spot、multi 两相光源原值与 Falloff 2 的锥内锥外各一组。注册在这里原因
  # 同上面几项。
  test('d3d10umd_d3d9_nonlegacy_math',
    executable(
      'd3d10umd_d3d9_nonlegacy_math_test',
      files('../../../gallium/frontends/d3d10umd/D3D9NonLegacyMath_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
  )

  # 交帧拷贝程序的模板流（pan_present_kit_cs.h，驱动与单测同源）按开发板
  # 取值建三段、逐条解码：结尾把拷出的像素从 GPU 缓存写回内存、内核保留的寄存器
  # 只读不写、三段只差 SPD_0 / TSD_0。注册在这里原因同上面几项；只要 v10 的指令
  # 打包头（idep_pan_packers），不链 panfrost。
  test('d3d10umd_present_kit_cs',
    executable(
      'd3d10umd_present_kit_cs_test',
      files('../../../gallium/frontends/d3d10umd/PresentKitCs_test.cpp'),
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('../../../gallium/frontends/d3d10umd'),
      ],
      dependencies : [idep_pan_packers, idep_mesautil],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # 两个前端共用的拷贝程序（pan_present_kit.c）按开发板的 gpu_id 与 CSIF 取值
  # 编译三个变体、在本地缓冲里排版，核对排版规则、三段模板流的长度与派生地址、
  # 登记载荷，以及四种放弃建的情形。链 panfrost 编译器，与上面两项同一组依赖。
  test('pan_present_kit',
    executable(
      'pan_present_kit_test',
      files('pan_present_kit_test.c', 'pan_present_kit.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : libpankmod_extra_args,
      link_with : [libpanfrost_compiler],
      dependencies : [idep_nir, idep_pan_packers, idep_mesautil,
                      libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11', 'd3d12', 'd3d12-pres'],
  )

  # rk3588gpu-win：d3d10umd 的 BC6H/BC7 格式映射与 pan10 假屏格式位的纯
  # 逻辑单测（FormatCaps.h）。注册在这里与上面几个 d3d10umd 纯逻辑单测同理
  # （只 x64 主档运行 meson test）。subdir('kmod') 早于 libpanfrost_dep 的声明，
  # 所以不链它：把 pan_format.c 按 PAN_ARCH=10 编进测试可执行文件，直接用真的
  # pan_pipe_format_v10 / pan_blendable_formats_v10 行问格式位。
  test('d3d10umd_format_caps',
    executable(
      'd3d10umd_format_caps_test',
      files(
        '../../../gallium/frontends/d3d10umd/FormatCaps_test.cpp',
        '../pan_format.c',
      ),
      cpp_args : cpp_msvc_compat_args,
      c_args : ['-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('../../../gallium/frontends/d3d10umd'),
      ],
      dependencies : [idep_pan_packers, idep_mesautil, dep_libdrm],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # rk3588gpu-win：d3d10umd 可读写资源格式能力位的纯逻辑单测
  # （UavFormatCaps.h：11_0 硬件格式表的 39 个有类型 UAV 写格式、三种 R32 的
  # 有类型读、管线等级门、前端按 Mali 图像格式规则的判定）。与上一项同法：
  # 把 pan_format.c 按 PAN_ARCH=10 编进测试，用真的 pan_pipe_format_v10 行核
  # 前端规则与格式表一致。
  test('d3d10umd_uav_format_caps',
    executable(
      'd3d10umd_uav_format_caps_test',
      files(
        '../../../gallium/frontends/d3d10umd/UavFormatCaps_test.cpp',
        '../pan_format.c',
      ),
      cpp_args : cpp_msvc_compat_args,
      c_args : ['-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('../../../gallium/frontends/d3d10umd'),
      ],
      dependencies : [idep_pan_packers, idep_mesautil, dep_libdrm],
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # d3d10umd 必需能力自查的纯逻辑单测（FlLimitCheck.h：屏能力快照的门槛与
  # 每条检查项、预核的开关上限、整套核对的第一条不满足项、报告与建设的
  # 判定）。只包含头文件，不依赖 WDK / D3D / gallium。注册在这里的原因同
  # 上面几个 d3d10umd 纯逻辑单测。
  test('d3d10umd_fl_limit',
    executable(
      'd3d10umd_fl_limit_test',
      files('../../../gallium/frontends/d3d10umd/FlLimitCheck_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # 平铺资源 Tier 1 布局的纯逻辑单测（TileLayout.h：标准块形状逐位宽与采样数、
  # mip 与块坐标、打包 mip 的起点与块数、整份资源的块序、线性 CPU 布局、
  # 开发板纹理特性位到 BC 族的映射）。只包含头文件，不依赖 WDK / D3D / gallium。
  # 注册在这里的原因同上面几个 d3d10umd 纯逻辑单测。
  test('d3d10umd_tile_layout',
    executable(
      'd3d10umd_tile_layout_test',
      files('../../../gallium/frontends/d3d10umd/TileLayout_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # 平铺资源映射表与 UpdateTileMappings 解析的纯逻辑单测（TileMapping.h：区域
  # 与范围的默认值、bUseBox、跨 mip 与数组、打包 mip 的整体映射、NULL/SKIP/
  # REUSE_SINGLE_TILE、范围计数、换池清空、池的洞）。只包含 TileLayout.h 与
  # 标准头，不依赖 WDK / D3D / gallium。注册在这里的原因同上面几个 d3d10umd
  # 纯逻辑单测。
  test('d3d10umd_tile_mapping',
    executable(
      'd3d10umd_tile_mapping_test',
      files('../../../gallium/frontends/d3d10umd/TileMapping_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # AFBC 主表面的资格判定与修饰符常量（AfbcPrimary.h）的纯逻辑单测：七个格式、
  # 格式 × 绑定 × CPU 访问 × mip/层/采样，SDK 枚举里"未定/未指定"的取值与开发板
  # 可显示缓冲的原值逐个传入。只包含头文件，不依赖 WDK / D3D / gallium。注册在
  # 这里而不是 d3d10umd 自己的 meson.build，原因同上面几项：后者只在
  # -Dgallium-d3d10umd 且 build-tests=false 的档里被处理，meson test 运行得到的
  # 只有这个目录所在的 x64 主档。
  test('d3d10umd_afbc_primary',
    executable(
      'd3d10umd_afbc_primary_test',
      files('../../../gallium/frontends/d3d10umd/AfbcPrimary_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # 两个扫描输出入口的判定（ScanoutCaps.h）的纯逻辑单测：六条判定次序与"前面的
  # 条件优先"、AFBC 族与非 ARM 厂商号的修饰符、可扫描格式（线性 10 位不能扫描、
  # 同格式 AFBC 可以）、子资源的范围、VidPnSourceId 与 PlaneIdx 不参与判定、
  # 输出标志从不含要求变换的两位、pFlags 为空。入参含开发板实测的 dwm 主表面与
  # SDK 里"未指定"的取值。只包含头文件，不依赖 WDK / D3D / gallium。注册在这里的
  # 原因同上面几个 d3d10umd 纯逻辑单测。
  test('d3d10umd_scanout_caps',
    executable(
      'd3d10umd_scanout_caps_test',
      files('../../../gallium/frontends/d3d10umd/ScanoutCaps_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
  )

  # 视频格式资源的槽与平面别名引用管理的纯逻辑单测（VideoResourceSlot.h：
  # 运行时交来的槽先清零、建资源与打开共享资源共用的引用增减、销毁次序）。
  # 只包含本目录的头与标准头。注册在这里的原因同上面几个 d3d10umd 纯逻辑单测。
  test('d3d10umd_video_resource_slot',
    executable(
      'd3d10umd_video_resource_slot_test',
      files('../../../gallium/frontends/d3d10umd/VideoResourceSlot_test.cpp'),
      include_directories : include_directories('../../../gallium/frontends/d3d10umd'),
    ),
    suite : ['panfrost', 'd3d10umd', 'd3d10umd-video'],
  )

  # rk3588gpu-win：kmod 视频入口（上）的纯判定单测（pan_wddm_kmod_video.h：
  # 0x 的大小与版本核对、视频节点可用性、建上下文参数核对、建上下文私有数据
  # 填写、回填私有数据大小核对）。判定是静态内联、不发内核调用，只包含头与主仓库
  # driver/ 的契约头（rkgpu_video_state、RKG_VID_CTX_PRIV、RKG_VID_SUB_PRIV_SIZE）。
  # 真实输入用两组开发板实测 0x 读数、边界传入 Size 60/64、Version 1/2（单测要求
  # 第 2、3 条）。注册在这里的原因同上面几个 kmod 单测（只有 x64 host 运行 meson test）。
  test('pan_wddm_kmod_video',
    executable(
      'pan_wddm_kmod_video_test',
      files('pan_wddm_kmod_video_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      # rkgpu_video_state、RKG_VID_* 在主仓库 driver/（libpankmod 的 -I 只对它自己）
      c_args : libpankmod_extra_args,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：kmod 视频一层（pan_wddm_kmod_video_core.h）的单测。
  # 被测的是一层"由单步入口组成的一层"，本 executable 直接编它的 .c，并把那一组
  # 单步入口整组换成测试文件里的假入口：每一步的返回码与回填值由用例给，调用次序
  # 与参数记进记录表。日志口把行存进缓冲，与起点 VideoCore.cpp 的格式串逐字比较。
  # 不链 libpankmod_lib（会把真的单步入口带进来），与上面 pan_wddm_kmod_video 同一
  # 种注册法（只有 x64 host 运行 meson test）。
  test('pan_wddm_kmod_video_core',
    executable(
      'pan_wddm_kmod_video_core_test',
      files('pan_wddm_kmod_video_core_test.c', 'pan_wddm_kmod_video_core.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : libpankmod_extra_args,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win：前端镜像（d3d10umd 的 VideoKmod.h）与 kmod 的 C 定义
  # 在提交入口（pan_wddm_kmod_video_core_submit）上参数表一致的单测。C++ 的
  # D3D11/D3D9 前端按镜像原型发调用，C 链接按符号名解析、运行时没有参数类型核对：
  # 镜像少一参时编译照过，kmod 的写表字节数一参取到调用方栅栏指针的低 32 位，写表
  # 核对拒绝（开发板实测四次 949098176、3054738768、2895255792、588485328，期望
  # 3088），失败路径再把 log_bit 的值当限频表指针解引用，D3D11/D3D9 解码进程
  # 0xC0000005。测试由两个编译单元拼出这条缝的两侧：C++ 文件只包含镜像、按它发
  # 调用并定义假的单步入口；kmod 的 C 文件按自己的头收参（镜像与 C 头的同名声明
  # 在同一个编译单元里放不下，extern "C" 的函数不能按参数类型重载）。写表核对经
  # mirror_check.c 在 C 里运行真的静态内联。一致时长度是写表的实际长度、核对通过；
  # 不一致时本用例 FAIL（修前失败路径的解引用由调用点的 __except 接住再判，不杀
  # 进程）。注册在这里与上面几个 d3d10umd 单测同理；/EHa 只影响带 __try 的那一个
  # 函数（同 libpankmod_fence_lib 的口径）。
  test('pan_wddm_kmod_video_core_mirror',
    executable(
      'pan_wddm_kmod_video_core_mirror_test',
      files('pan_wddm_kmod_video_core_mirror_test.cpp',
            'pan_wddm_kmod_video_core_mirror_check.c',
            'pan_wddm_kmod_video_core.c'),
      include_directories : [inc_include, inc_src, inc_panfrost,
                             include_directories('../../../gallium/frontends/d3d10umd')],
      c_args : libpankmod_extra_args,
      cpp_args : libpankmod_extra_args + ['/EHa'],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )

  # rk3588gpu-win 导入共享分配的驻留管理（pan_wddm_kmod_resid.h）的
  # 单测。被测的判定、LRU 与状态机直接编 resid.c；逐出、重新驻留与"已完成值"换成
  # 测试文件里的假回调。不链 libpankmod（会把 WDK 类型与真的设备层带进来），与
  # 上面 pan_wddm_kmod_video_core 同一种注册法（只有 x64 host 运行 meson test）。
  test('pan_wddm_kmod_resid',
    executable(
      'pan_wddm_kmod_resid_test',
      files('pan_wddm_kmod_resid_test.c', 'pan_wddm_kmod_resid.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : libpankmod_extra_args,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'kmod'],
  )
endif
