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
  # pan_wddm_kmod_util.c = 设备核心的叶子原语，见该文件头注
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
                                'pan_wddm_kmod_util.c',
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
                                'pan_wddm_umdetw.c',
                                'pan_wddm_keylog.c')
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
                                'pan_wddm_kmod_util.c',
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
# 本文件只登记本目录（kmod）的单测，都在 panfrost 与 kmod 两个套件里。d3d10umd 与
# gallium panfrost 的纯逻辑单测分别登记在 src/gallium/frontends/d3d10umd/hosttest/meson.build
# 与 src/gallium/drivers/panfrost/hosttest/meson.build（由 src/meson.build 在 src/panfrost 之后进入）。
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
  # pan_wddm_kmod_util.c 的 pan_wddm_kmod_note_nt 在第一次 0xC01E0200 时用它拼行。测试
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

  # 关键级独立日志通道（pan_wddm_keylog.h，UMC-KMOD.T564）的单测：假 sink、
  # 假上限与假时钟，证明上限写满后关键通道仍写出（首行走余量）、首行详写与每秒
  # 至多一行 per-sec、明细预算耗尽转汇总与环形缓冲 64 条、四类首行字段顺序、
  # 单测目录真写文件的大小上界。直接编 pan_wddm_keylog.c，不链 libpankmod_lib。
  # 只 Windows 档有实现（其它档头文件是空内联，测试 main 直接回 0）。只 x64
  test('pan_wddm_keylog',
    executable(
      'pan_wddm_keylog_test',
      files('pan_wddm_keylog_test.c', 'pan_wddm_keylog.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      dependencies : [idep_mesautil],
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

  # rk3588gpu-win：C++ 调用方（D3D11/D3D9 前端）与 kmod 的 C 定义在视频一层
  # （pan_wddm_kmod_video_core.h）上共用一份声明的单测，测试名沿用 mirror。事故背景：
  # 前端当年按等大小镜像原型发调用，C 链接按符号名解析、运行时没有参数类型核对，
  # pan_wddm_kmod_video_core_submit 加了写表字节数一参而镜像没跟上，kmod 的这一参取到
  # 调用方栅栏指针的低 32 位，写表核对拒绝（开发板实测四次 949098176、3054738768、
  # 2895255792、588485328，期望 3088），失败路径再把 log_bit 的值当限频表指针解引用，
  # D3D11/D3D9 解码进程 0xC0000005。现在前端直接包含 kmod 的头（W2-6 删了镜像），
  # 测试守的是：C++ 文件按真头发调用并定义假的单步入口（不写 extern "C"，链接属性来自
  # 头里的守卫），kmod 的 C 文件按同一份头收参；守卫丢了就 LNK2019，参数表不一致是
  # 编译错误，写表核对直接调真头里的静态内联。失败路径的解引用由调用点的 __except
  # 接住再判，不杀进程；/EHa 只影响带 __try 的那一个函数（同 libpankmod_fence_lib 的
  # 口径）。
  test('pan_wddm_kmod_video_core_mirror',
    executable(
      'pan_wddm_kmod_video_core_mirror_test',
      files('pan_wddm_kmod_video_core_mirror_test.cpp',
            'pan_wddm_kmod_video_core.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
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
