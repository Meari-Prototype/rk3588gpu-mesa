# Copyright © 2026 Meari
# 文档：TST-HOST-MESA
# SPDX-License-Identifier: MIT

# rk3588gpu-win：PanVK 的主机单测登记，由上一级 meson.build 在离线设备与 panvk_spv_to_pnir
# 之后进入（subdir('tests')）。各项原样从上一级移来：测试名、套件、条件与编译输入不变；
# 源文件路径按本目录改写，每个程序补上一级目录的包含路径（inc_panvk_parent：测试源文件按
# 裸名包含 panvk_*.h 与上一级构建目录的生成头，原先靠的是上一级目录的隐式包含路径）。

inc_panvk_parent = include_directories('..')

# GPU VA 预算的主机单测——本板的 WLS 与 TLS 大小、WLS 复用环的
# 间隔性质、诊断行，以及按板上分配序列在 [1 GiB, 4 GiB) 的 VA 堆上重放修前与
# 修后两种策略。只在 x64 host 跑（arm64 交叉档 needs_exe_wrapper，meson test 不可用）。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_va_budget',
    executable(
      'panvk_va_budget_test',
      files('panvk_va_budget_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 内存类型表的主机单测——panvk_memory_type_rules.h 的纯函数传设备属性，核对本平台
# 的四项（含 HOST_VISIBLE | HOST_COHERENT | HOST_CACHED 的一项）、旧内核的两项、
# 只有可缓存映射的三项、IO 一致设备的三项、两种 WB 都报且不 IO 一致的四项、
# NO_WB_MMAP 调试开关与 COHERENT_BEFORE_CACHED 换位。只含纯计算的头文件，不建
# Vulkan 设备，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'VK-DEV-MEM',
    executable(
      'panvk_memory_type_test',
      files('panvk_memory_type_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# GPU 地址两本账的主机单测——主地址堆与预留池、按给定地址取址、释放的分账、
# 预留范围的判定（范围里、范围前、跨过边界、两条范围）、表为空、探针缓冲的大小。预期
# 取工具可视化期望值文件的第 C 节。只含纯计算的头文件，不建设备、不分配内存，
# 只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_va_replay',
    executable(
      'panvk_va_replay_test',
      files('panvk_va_replay_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 光线追踪四个调优旋钮的解析与构建取法的主机单测——四个
# 环境变量的取值、非法值与说明行按"期望值"第 3 条逐例核对，panvk_as_pick_build_type
# 按第 4 条核对。只含纯计算的头文件（panvk_rt_tuning.h），只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_rt_tuning',
    executable(
      'panvk_rt_tuning_test',
      files('panvk_rt_tuning_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 不透明度微图的驱动格式与预建大小的主机单测——头部、逐项
# 描述与推常量的偏移与大小，两种格式在 0、2、5、12 级的字节数，直方图 → 预建大小
# 与分组起点逐例（含空、细分级 0 与 12），十六项混合两种格式与三个细分级的一次
# CPU 参照构建（组内分配、描述写回、按描述读回数据）、拷贝与序列化往返与 D3D12
# 按地址入口共用的纯计算。主机 NIR 解释器不支持 omm_build.comp 里的原子操作，按
# 停止条件核对 CPU 参照函数（见交回摘要）。只含纯计算的头文件，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_omm',
    executable(
      'panvk_omm_test',
      files('panvk_omm_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 加速结构布局、头部偏移与工具可视化解码大小的主机单测——三类几何 × 九个
# 叶数逐项核对几何表起点、内部结点个数、BVH 起点、叶结点起点、内部结点起点与结构
# 本体大小，另加四组几何份数，核对头部 15 个字段与几何表 4 个字段的偏移与 sizeof，
# 再按 8 例核对解码大小，按 (has_omm, update_omm, in_place) 的八种组合核对更新一遍对
# 叶结点 OMM 两个字的处理计划（没有 OMM 的原地更新一笔不做）。只含纯计算的头文件，
# 只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_as_layout',
    executable(
      'panvk_as_layout_test',
      files('panvk_as_layout_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_runtime_headers, idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 大小查询不建基数排序的主机单测——大小查询用的基数
# 排序描述只带配置（管线与布局全空），配置与建基数排序所用的一致；按配置算的排序键区
# 与内部区等于手算值；经公共运行时 vk_get_as_build_sizes，用这份描述与用建好的描述
# 算出的三个大小逐项相同（vkray 的 21 组输入另核对结构大小）。链公共运行时，不建设备、
# 不编着色器，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_as_sizes',
    executable(
      'panvk_as_sizes_test',
      files('panvk_as_sizes_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_runtime, vulkan_runtime_deps],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 软件遍历按结点类型分派的主机单测——四种结点类型各自落到哪条分支（与 NIR
# 遍历共用 bvh/pan_bvh.h 的 PAN_BVH_TEST_* 与 PAN_BVH_TRAVERSAL_CASE），再按同一布局
# 手工搭"顶层根 box32 → 实例 → 底层根 box32 → 三角形"做一次 C 参照遍历。只含纯计算
# 的头文件，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_rt_dispatch',
    executable(
      'panvk_rt_dispatch_test',
      files('panvk_rt_dispatch_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_runtime_headers, idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 非对齐派发降低的主机单测——入口处的比较（硬件全局调用号加基工作组号乘
# 工作组大小，不小于 sysval 里的调用者个数时返回）、主体保留、nir_lower_returns 之后
# 不留 return；另按算式核对 1、4、16、100 个图元时不返回的调用者个数。
# 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_nir_lower_unaligned_dispatch',
    executable(
      'panvk_nir_lower_unaligned_dispatch_test',
      files('../panvk_nir_lower_unaligned_dispatch.c',
            'panvk_nir_lower_unaligned_dispatch_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_nir],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# D3D12 构建后信息拷贝计划的主机单测——四种类型的段数、源偏移、目的偏移
# 与字节数，开发板上第一次构建的取值（按堆内偏移落在堆缓冲之内，把设备地址当作
# 偏移则在缓冲之外），以及越界核对的边界与回绕。只含纯头文件，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_d3d12_rt_postbuild',
    executable(
      'panvk_d3d12_rt_postbuild_test',
      files('panvk_d3d12_rt_postbuild_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 稀疏绑定换算的主机单测——图像块换成一段 64 KiB、NULL 段的黑洞拆分、段的
# 4 KiB 对齐与越界核对，逐值对照按 64 KiB 交错布局算出的期望值；绑定队列一次提交的
# 排程用假回调记下调用次序核对。只含纯头文件，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_sparse_ops',
    executable(
      'panvk_sparse_ops_test',
      files('panvk_sparse_ops_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )

  # 稀疏驻留图像的修饰符选择、mip 尾与块换算：布局取 pan_image_layout_init 的真实
  # 结果（v10、64 KiB 交错），含开发板 vkcompute -sparse 与 d3d12probe -tile 的图像参数。
  test(
    'panvk_sparse_mip_tail',
    executable(
      'panvk_sparse_mip_tail_test',
      files('panvk_sparse_mip_tail_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_pan_packers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 内存池后备块哨兵值（上板实验 pool_poison）的主机单测：公式、标签散列、整块填充
# 与内核驱动一侧的解码常量。只含纯头文件，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_pool_poison',
    executable(
      'panvk_pool_poison_test',
      files('panvk_pool_poison_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )

  # 私有 BO 延迟释放表（panvk_priv_bo_retire.h）的主机单测：纯判定与管理器，给假
  # 完成值与假销毁回调，复现"引用计数归零时栅栏点还没到 → 不销毁 → 到点才销毁"
  # 的时序。只链接表本身，不建设备、不进内核。
  test(
    'panvk_priv_bo_retire',
    executable(
      'panvk_priv_bo_retire_test',
      files('panvk_priv_bo_retire_test.c', '../panvk_priv_bo_retire.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'panvk'],
  )

  # 带栅栏判定的 BO 缓存（panvk_bo_pool_gate.h）的主机单测：块大小/对齐判定、
  # 快照点到点判定、以及"归还时栅栏点未完成 → 不借出 → 到点后才借出"的时序。
  # 只喂纯判定与假完成值，不建设备、不进内核。
  test(
    'panvk_bo_pool_gate',
    executable(
      'panvk_bo_pool_gate_test',
      files('panvk_bo_pool_gate_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'panvk'],
  )

  # cache_unowned 设备池接线（panvk_mempool.c 的 reset/free_mem/cleanup/缓存）的
  # 主机单测：直接编 panvk_mempool.c，panvk_priv_bo 创建/释放与 pan_kmod 少量外部
  # 函数用桩。核对池 reset 后带未释放句柄再 free 时入缓存（不断言、不碰已摘链
  # 结点）、cleanup 后句柄释放走销毁而不塞零引用块进缓存、reset 后再建块正常、
  # 同块多句柄的引用计数与缓存借出的提交点判定。不建设备、不进内核。
  if host_machine.system() == 'windows'
    panvk_mempool_test_deps = []
    foreach d : ([dep_libdrm, dep_valgrind, idep_nir, idep_pan_packers,
                  idep_vulkan_util, idep_vulkan_wsi_headers, idep_mesautil] +
                 idep_vulkan_runtime_headers + libpanvk_extra_deps)
      panvk_mempool_test_deps += d.partial_dependency(
        compile_args : true, includes : true, sources : true)
    endforeach
    test(
      'panvk_mempool_cached',
      executable(
        'panvk_mempool_cached_test',
        files('panvk_mempool_cached_test.c', '../panvk_mempool.c'),
        c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags,
                  '-DVK_USE_PLATFORM_WIN32_KHR'],
        gnu_symbol_visibility : 'hidden',
        include_directories : [inc_panvk_parent, inc_include, inc_src,
                               inc_panfrost,
                               include_directories('../../../vulkan/runtime'),
                               include_directories('../../../vulkan/util')],
        dependencies : panvk_mempool_test_deps + [idep_mesautil],
      ),
      suite : ['panfrost', 'panvk'],
    )
  endif
endif

# 崩溃诊断的主机单测：不设环境变量时不登记；登记后真的触发访问违例，核对写出的一行里的
# 异常码、读写与目标地址、模块名与调用栈，以及只写前 4 次、C++ 异常不写。只在 Windows x64 host 运行。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_win32_crash_diag',
    executable(
      'panvk_win32_crash_diag_test',
      files('../panvk_win32_crash_diag.c', 'panvk_win32_crash_diag_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# TLS 尺寸与按核分区的主机单测——每线程栈与 libpanfrost 的
# pan_get_total_stack_size 逐值对照，v10 的每核实例数取 2 倍，开发板上 TLS 块与
# 两次页错误地址按新旧两种分区换算，环境变量的解析。只喂纯计算，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_tls_layout',
    executable(
      'panvk_tls_layout_test',
      files('panvk_tls_layout_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# RK_VK_RT 开关判定纯函数的主机单测——NULL、空串、"0" 与
# 形似 "0" 的几个取值逐个核对开与关。判定实现在 panvk_nir_lower_ray_queries.c，
# 与它和它调用的 panvk_nir_rt.c 一起编，链接整份 NIR（libnir + libcompiler +
# mesautil）。只喂纯计算，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_rt_switch',
    executable(
      'panvk_rt_switch_test',
      files('../panvk_nir_lower_ray_queries.c', '../panvk_nir_rt.c',
            'panvk_rt_switch_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_nir, idep_vulkan_runtime_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# RK_VK_CMAT 开关判定纯函数的主机单测——与 RK_VK_RT 同一张表（NULL、
# 空串、"0"、"1"、"off"）加形似 "0" 的一组，逐个核对开与关。判定实现在
# panvk_cmat_switch.h，只编测试文件。只喂纯计算，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_cmat_switch',
    executable(
      'panvk_cmat_switch_test',
      files('panvk_cmat_switch_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 工作组内存降低的主机单测——显式布局的两个别名块与非别名块、普通布局、
# 前面已有共享内存四种输入，核对降低一次的 shared_size、两个变量的 driver_location
# 与降低两次的 shared_size（变量降完即删，第二次不再排位置）。降低实现在
# panvk_nir_lower_shared.c，与它一起编。只喂纯计算，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_shared_layout',
    executable(
      'panvk_shared_layout_test',
      files('../panvk_nir_lower_shared.c', 'panvk_shared_layout_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_nir],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 协作矩阵降低的主机单测——f32/s8/u8 的布局自洽（按 ℓ 摆放
# 后洗牌取数与朴素乘加逐项比）、四种类型按 v10 模拟后的 NIR 结构计数与 v11 不动、
# 六组属性形状的 SPIR-V 走驱动同序的降低后按 v10 编出非空机器码、开发板探针的
# 12 项用例在主机上执行降低后的 NIR（tests/panvk_nir_simt.c）并与朴素乘加逐元素比、
# fp16 操作数配 fp16 累加矩阵的乘加降低后位宽一致（fp32 累加作对照）。
# 只喂纯计算，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_cmat_lower',
    executable(
      'panvk_cmat_lower_test',
      files('../panvk_nir_lower_cooperative_matrix.c',
            '../panvk_nir_lower_cmat_emul.c',
            'panvk_nir_simt.c',
            'panvk_cmat_lower_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_vtn],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# ncnn 真正用到的协作矩阵组合的主机单测（第二层）——形状（4×8×8、16×32×32、
# 8×8×16、16×8×16、s8/u8 的 4×16×16）× 累加类型（f16/f32/s32/u32）× 缓冲的
# 指针目标（uvec2/uint/float16_t/float/uvec4/int/ivec4）× 布局（四个矩阵各取行主序
# 或列主序，含行距 0 的每行一值向量）逐例建 NIR，走驱动同序的降低后按 v10 在
# 16 个线程上执行（tests/panvk_nir_simt.c），期望值按精确整数和算、逐位比。
# 只喂纯计算，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_cmat_ncnn',
    executable(
      'panvk_cmat_ncnn_test',
      files('../panvk_nir_lower_cooperative_matrix.c',
            '../panvk_nir_lower_cmat_emul.c',
            'panvk_nir_simt.c',
            'panvk_cmat_ncnn_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_vtn],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 单体路径整管线编译与两条路径判定的主机单测——四个阶段
# （光线生成、最近命中、任意命中、未命中）与三个组手写进管线表，调生成函数后核对
# 校验通过、没有留下降不掉的光追指令、没有位域与 *_amd 指令、工作组 16×1×1；另补
# 载荷操作数是 cast 解引用的一例（T26 验收发现的缺陷）；路径判定四例返回否、单层
# 管线返回是。只编 PAN_ARCH=10 一份，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_nir_rt_pipeline',
    executable(
      'panvk_nir_rt_pipeline_test',
      files('../panvk_nir_rt_pipeline.c', '../panvk_nir_rt.c',
            '../panvk_nir_lower_ray_queries.c',
            '../panvk_nir_lower_hit_objects.c',
            '../panvk_nir_rt_load.c',
            'panvk_nir_rt_pipeline_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost,
                             include_directories('../../../vulkan/runtime'),
                             include_directories('../../../vulkan/util')],
      dependencies : [libpanfrost_dep, idep_nir,
                      idep_vulkan_runtime_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 循环调度路径的切分与调用降低的主机单测——四个阶段（光线
# 生成、最近命中、未命中、可调用）与四组手写进管线表，切分后核对段号表（2、3 是
# 光线生成的开头与恢复段，4、5 是最近命中，6 是未命中，可调用从 7 起）、组句柄表与
# 句柄查段号（四个句柄配四类目标阶段，另查零组、表外句柄与不作为目标的阶段种类）；
# 最近命中与可调用两例逐段核对返回项、遍历段、弹帧、校验通过、没有残留的光追指令。
# 只编 PAN_ARCH=10 一份，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_nir_rt_calls',
    executable(
      'panvk_nir_rt_calls_test',
      files('../panvk_nir_rt_calls.c', '../panvk_nir_rt_pipeline.c',
            '../panvk_nir_lower_hit_objects.c',
            '../panvk_nir_rt_load.c',
            '../panvk_nir_rt.c', 'panvk_nir_rt_calls_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost,
                             include_directories('../../../vulkan/runtime'),
                             include_directories('../../../vulkan/util')],
      dependencies : [libpanfrost_dep, idep_nir,
                      idep_vulkan_runtime_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 着色器组的表项与两个纯函数（panvk_rt_groups.h）的主机单测
# ——四种组类型（三种有效的与一个表外值）各配"三个下标全给"与"全为
# VK_SHADER_UNUSED_KHR"两例，再补三角形组忽略相交着色器、程序化组没有相交着色器时
# 不收任意命中两例；句柄 1 与 0x12345678 逐字节核对 32 字节。只含纯计算的头文件，
# 只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_rt_groups',
    executable(
      'panvk_rt_groups_test',
      files('panvk_rt_groups_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_runtime_headers, idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 着色器表的下标与记录地址（panvk_rt_sbt.h 的三个 C 纯函数）
# 的主机单测——期望文件的"SBT record address"一节六个命中例与三个未命中例逐个核对
# 下标与地址（最后一例的地址超过 32 位，核对 64 位加法），另加实例记录偏移 0x10
# 只取低 4 位得 0 的一例。同一组算式的 NIR 写法在同一头文件里，与 C 版本互相指明。
# 只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_rt_sbt',
    executable(
      'panvk_rt_sbt_test',
      files('panvk_rt_sbt_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_nir_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 光追派发的组数与启动下标（panvk_rt_launch.h 的两个纯函数）
# 的主机单测——期望文件的 "workgroup counts" 一节十一例与 "linear index -> launch id"
# 一节七例逐个核对，另加 2^30 + 1 个调用者与 2^32 个调用者（32 位里回绕成 0）两例
# 核对上限。NIR 里的同一组算式在 panvk_nir_rt_pipeline.c，与 C 版本互相指明。
# 只含纯计算的头文件，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_rt_launch',
    executable(
      'panvk_rt_launch_test',
      files('panvk_rt_launch_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 光追管线的栈大小与栈容量（panvk_rt_stack.h 的纯函数）的
# 主机单测——期望文件的 "default pipeline stack size" 一节六例逐个核对
# （48、16、240、128、720、144），另补全 0 输入、深度 2^32 - 1（饱和到 UINT32_MAX）
# 与相交加任意命中一项三例；VkShaderGroupShaderKHR 的四个取值与两个表外值各输入
# 一遍，有相交与没有相交两种组各一轮；栈容量五例，不带与带动态栈大小各算一遍，
# 另核对栈容量上限与 TLS 上限的关系。只含纯计算的头文件，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_rt_stack',
    executable(
      'panvk_rt_stack_test',
      files('panvk_rt_stack_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_runtime_headers, idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 细分器输出快照（RK_VK_TESS_DIAG=2）的主机单测——快照布局、索引与域点
# 的解读（参照是 CPU 上运行的 src/poly 细分器在三角形域级别 4 下的输出），以及把
# 开发板上的页错误地址倒推回坐标分配表的值。只喂纯计算，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_tess_dump',
    executable(
      'panvk_tess_dump_test',
      files('panvk_tess_dump_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# src/poly 细分器在主机上的单测——补丁剔除（边因子 0、负数、NaN；内因子
# NaN 不剔除）、域点统计与细分之后的图元数，输入取开发板语料的因子。细分器是
# OpenCL C，tests/poly_host 下的替身头排在包含路径最前面，代替 poly/geometry.h 与
# poly/tessellator.h（主机上那两份的指针字段是 uint64_t）。只喂纯计算，只在 x64
# host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_tessellator_host',
    executable(
      'panvk_tessellator_host_test',
      files('panvk_tessellator_host_test.c',
            'panvk_tessellator_host_layout.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, include_directories('poly_host'), inc_include,
                             inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 长计算派发拆分决策的主机单测——六个开关的解析与非法值的说明行、
# 一轮并发的工作组数、速率的选取与更新、派发计划（不拆、切段、按轮切片、受限、
# 强制拆分、间接派发）、片与长方体、时钟换算。输入取开发板上实测的机器参数与
# 矩阵乘耗时，只喂纯计算，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_dispatch_split',
    executable(
      'panvk_dispatch_split_test',
      files('panvk_dispatch_split_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 一次提交怎样切成提交包的主机单测——没有段时与改动前"每 8 条一包"逐包
# 相同，有段时每段之后分包，段之外按上限分包。流数取提交路径上真实的几种组合，
# 只喂纯计算，只在 x64 host 运行。
# VK_KHR_external_memory_win32 导入判定的主机单测——SDK 里
# VkExternalMemoryHandleTypeFlagBits 的 Win32 各值、线性可用格式表的两侧、
# 行距的三种拒绝（不是 64 的倍数、0、装不下一行），以及同时持有 64 个导入时
# 每个内存对象的导入记录各自取回自己的行距。只喂纯判定，不建设备。绑定时核导入
# 描述的纯函数（pan_wddm_shared_layout_check 一组）在 libpanfrost 里，链它。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_ext_mem_win32',
    executable(
      'panvk_ext_mem_win32_test',
      files('panvk_ext_mem_win32_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args,
                '-DVK_USE_PLATFORM_WIN32_KHR'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'panvk'],
  )

  # 栅栏的 Win32 句柄（共享栅栏类型的奇偶编码）的主机单测——vk_wddm_sync.c、
  # 驱动的类型表 panvk_wddm_sync_glue.c 与运行时的 vk_sync.c、vk_fence.c 原样编
  # 进来，pan_wddm_fence_* 用假原语（一个计数器加一条调用记录）替掉：类型表的
  # 次序取自 panvk_wddm_sync_glue_create，导入导出、复位与"任一"等待走运行时
  # 入口（vkImportFenceWin32HandleKHR、vkResetFences、vkWaitForFences 等）与类型
  # 回调的真实分派；设备是一个只填了 kmod.dev、分配器与物理设备类型表的
  # panvk_device。用到的运行时其它符号（日志、对象分配、时间线）在单测里以桩
  # 代替。只喂假原语，不建真的设备与同步对象。只在 Windows host 编
  # （vk_wddm_sync.c 的共享栅栏只在 Windows 档编）。编译用的头文件依赖与
  # libpanvk 相同，只取头文件与生成的头，不链接这些库。
  if host_machine.system() == 'windows'
    vk_wddm_sync_fence_test_deps = []
    foreach d : ([dep_libdrm, dep_valgrind, idep_nir, idep_pan_packers,
                  idep_vulkan_util, idep_vulkan_wsi_headers, idep_mesautil] +
                 idep_vulkan_runtime_headers + libpanvk_extra_deps)
      vk_wddm_sync_fence_test_deps += d.partial_dependency(
        compile_args : true, includes : true, sources : true)
    endforeach
    test(
      'vk_wddm_sync_fence',
      executable(
        'vk_wddm_sync_fence_test',
        [files('../vk_wddm_sync.c',
               '../panvk_wddm_sync_glue.c',
               '../../../vulkan/runtime/vk_sync.c',
               '../../../vulkan/runtime/vk_fence.c',
               '../../../vulkan/runtime/vk_sync_binary.c',
               '../../../vulkan/runtime/vk_sync_dummy.c',
               'vk_wddm_sync_fence_test.c'),
         panvk_entrypoints[0]],
        c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags,
                  '-DVK_USE_PLATFORM_WIN32_KHR'],
        gnu_symbol_visibility : 'hidden',
        include_directories : [inc_panvk_parent, libpanvk_include_directories,
                               include_directories('../../../vulkan/runtime'),
                               include_directories('../../../vulkan/util')],
        dependencies : vk_wddm_sync_fence_test_deps,
      ),
      suite : ['panfrost', 'panvk'],
    )
  endif

  # VK_KHR_win32_keyed_mutex 的提交包装：假原语表记录调用次序与参数，核对
  # 取得、GPU 等、提交、GPU 信号与释放的次序，取得失败与提交失败、信号失败的
  # 收尾，跨提交的持有状态，核对类的拒绝，以及按项切段与 fence 的归属。
  # 只喂纯逻辑与假原语，不建设备、不调内核。
  if host_machine.system() == 'windows'
    test(
      'panvk_keyed_mutex',
      executable(
        'panvk_keyed_mutex_test',
        files('../panvk_keyed_mutex.c',
              'panvk_keyed_mutex_test.c'),
        c_args : [c_msvc_compat_args, no_override_init_args,
                  '-DVK_USE_PLATFORM_WIN32_KHR'],
        gnu_symbol_visibility : 'hidden',
        include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost,
                               include_directories('../../../vulkan/runtime'),
                               include_directories('../../../vulkan/util')],
        dependencies : [idep_mesautil],
      ),
      suite : ['panfrost', 'panvk'],
    )
  endif

  # WSI 硬件呈现选路的主机单测——会话 0、会话号查不到、WARP、
  # 建设备失败、建合成交换链失败（含板上的 0x887A0022）、导入失败、全部成功，
  # 以及每种退回原因都有一句原因文字。只喂纯函数（wsi_common.h），不建设备。
   test(
     'wsi_win32_route',
     executable(
       'wsi_win32_route_test',
       files('wsi_win32_route_test.c'),
       c_args : [c_msvc_compat_args, no_override_init_args,
                 '-DVK_USE_PLATFORM_WIN32_KHR'],
       gnu_symbol_visibility : 'hidden',
       include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
       dependencies : [idep_vulkan_util_headers],
     ),
     suite : ['panfrost', 'panvk'],
   )

  # WSI 硬件呈现每帧路径的两条纯判定——呈现模式 → 同步间隔与
  # 撕裂标志（SDK 的每个 VkPresentModeKHR 都喂一遍），窗口客户区与交换链尺寸 →
  # VK_SUCCESS/VK_SUBOPTIMAL_KHR/VK_ERROR_OUT_OF_DATE_KHR。只喂纯函数
  # （wsi_common.h），不建设备、不要窗口。
  test(
    'wsi_win32_present',
    executable(
      'wsi_win32_present_test',
      files('wsi_win32_present_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args,
                '-DVK_USE_PLATFORM_WIN32_KHR'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )

  # WSI 硬件呈现分段计时的分布统计（MESA_VK_WSI_DEBUG=t450）——落格边界、溢出格、
  # 最近秩法的 p50 与 p99、精确均值与最大值、百分位参数钳位。只喂纯函数
  # （wsi_common.h 的 wsi_win32_t450_hist），不建设备、不要窗口。
  test(
    'wsi_win32_t450',
    executable(
      'wsi_win32_t450_test',
      files('wsi_win32_t450_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args,
                '-DVK_USE_PLATFORM_WIN32_KHR'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )

  # WSI 硬件呈现等 D3D11 拷贝完成的判定——GetData 与 GetDeviceRemovedReason 的
  # 返回值、已等待时间（含开发板实测的拷贝与计算派发时长）、应用的截止时刻 →
  # 完成、继续等、超时、设备丢失、查询失败；以及每轮查询之间的等待间隔。只喂纯函数
  # （wsi_common.h），不建设备、不要窗口。
  test(
    'wsi_win32_copy_wait',
    executable(
      'wsi_win32_copy_wait_test',
      files('wsi_win32_copy_wait_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args,
                '-DVK_USE_PLATFORM_WIN32_KHR'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )

  # WSI 交换链的格式与色彩空间表、显示器选取与 HDR 元数据换算的主机单测——
  # 五行的 VkFormat、色彩空间、DXGI 数值与三个条件位，过滤的八种组合与输出
  # 容量，软件路线只支持两行 8 位格式，元数据的五万分之一与尼特单位、非数与
  # 上限，以及窗口与显示器交叠面积最大者。只喂纯函数
  # （wsi_common_win32_color.h），不建设备、不要窗口。
  test(
    'wsi_win32_color',
    executable(
      'wsi_win32_color_test',
      files('wsi_win32_color_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args,
                '-DVK_USE_PLATFORM_WIN32_KHR'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers],
    ),
    suite : ['panfrost'],
  )

  # WSI 呈现标识与等待判定的主机单测入口，用例与规则头里的判定函数同时给出。
  test(
    'wsi_win32_pwait',
    executable(
      'wsi_win32_pwait_test',
      files('wsi_win32_pwait_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args,
                '-DVK_USE_PLATFORM_WIN32_KHR'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers],
    ),
    suite : ['panfrost'],
  )

  # WSI 全屏独占判定的主机单测入口，用例与规则头里的判定函数同时给出。
  test(
    'wsi_win32_fse',
    executable(
      'wsi_win32_fse_test',
      files('wsi_win32_fse_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args,
                '-DVK_USE_PLATFORM_WIN32_KHR'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers],
    ),
    suite : ['panfrost'],
  )
endif

# 几何各段与软件顶点着色器的离线编译单测——GLSL 编好的 SPIR-V 以头文件
# 嵌入（tests/poly_shaders/），经 spirv_to_nir、panvk_nir_lower_poly / _gs 的降低
# 与 v10 编译，断言编出非空二进制、
# 不留 *_poly 内部指令。只编 PAN_ARCH=10 一份（板上只有 v10），也只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_nir_lower_poly',
    executable(
      'panvk_nir_lower_poly_test',
      files('../panvk_nir_lower_poly.c', '../panvk_nir_lower_gs.c',
            '../panvk_passthrough_gs.c', '../panvk_polygon_mode_gs.c',
            '../panvk_clip_cull.c', 'panvk_nir_lower_poly_test.c',
            'panvk_nir_lower_poly_test_swvs.c',
            'panvk_nir_lower_poly_test_gs.c',
            'panvk_nir_lower_poly_test_tess.c',
            'panvk_nir_lower_poly_test_tess_cs.c',
            'panvk_nir_lower_poly_test_io16.c',
            'panvk_nir_lower_poly_test_expand.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_vtn],
      link_with : [libpoly_nir],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 重心坐标与按顶点读的输入的槽分配与片元段降低的主机单测——槽表从 VAR31
# 往下取、槽不够时报缺几个；片元段的 BaryCoordKHR、BaryCoordNoPerspKHR 与
# PerVertexKHR 输入换成 varying 读，重心坐标槽按插值方式、按顶点槽按平直。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_nir_lower_fs_bary',
    executable(
      'panvk_nir_lower_fs_bary_test',
      files('../panvk_nir_lower_fs_bary.c', 'panvk_nir_lower_fs_bary_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_nir_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 直接绘制参数缓冲的主机单测——11 个 VkPrimitiveTopology × 四种
# poly 形状，核对两个参数缓冲的网格、input_primitives、count 缓冲与三种索引缓冲的
# 大小；索引越界改指只读汇点；每类 32 位溢出返回丢弃原因。只喂纯计算，不建设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_cmd_gs_params',
    executable(
      'panvk_cmd_gs_params_test',
      files('panvk_cmd_gs_params_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_nir_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 网格着色模拟的输出槽布局与分批的主机单测——七个输出组合各核对槽次序、
# 顶点与图元步长、三段偏移、槽大小、一批的组数与满批的光栅段顶点数；另测分批、顶点号
# 拆分、线性组号还原、网格大小核对、布局算不出时的五类拒绝与分量类型、16 位掩码的
# 记录。只喂纯计算，不建设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_mesh_layout',
    executable(
      'panvk_mesh_layout_test',
      files('panvk_mesh_layout_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_nir_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 网格与任务着色器模拟的控制块、heap 划分、批计划与查找的主机单测——七个槽
# 大小各核对无任务段时的一批组数、顶点数数组、槽区起点与末端；七种 payload 核对任务记录
# 步长、一批的任务组数与网格区起点；另测九个批计划、两组压缩后的顶点号查找、九个任务
# 映射、九个组数、控制块与两份前缀和参数的位置。只喂纯计算，不建设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_mesh_plan',
    executable(
      'panvk_mesh_plan_test',
      files('panvk_mesh_plan_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_nir_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 网格着色（VK_EXT_mesh_shader）的开关与属性的主机单测——架构、几何着色器
# 开关与 RK_VK_MESH 取值的组合逐个核对开关的判定；属性的 28 个字段按期望值逐项核对，
# maxMeshOutputLayers 取传入的 maxFramebufferLayers（256 与 2048 各填一次）；另核对
# 扩展名与网格、任务两个阶段的位号。只喂纯计算，不建设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_mesh_caps',
    executable(
      'panvk_mesh_caps_test',
      files('panvk_mesh_caps_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 网格着色器主段降低的离线单测——四份 GLSL 编出的网格着色器经
# spirv_to_nir 与驱动的同序预处理，核对槽布局、分量类型、16 位掩码、数量与组号的
# 降低、屏障的模式，以及输出写落在布局的哪个槽；另核对 300 个输出顶点的拒绝与
# 按 v10 编出非空二进制。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_nir_lower_mesh',
    executable(
      'panvk_nir_lower_mesh_test',
      files('../panvk_nir_lower_mesh.c', '../panvk_nir_mesh_rast.c',
            '../panvk_clip_cull.c', 'panvk_nir_lower_mesh_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_vtn],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 任务着色器主段降低与网格准备内核的离线单测——四份 GLSL 编出的任务着色器经
# spirv_to_nir 与驱动的同序预处理，核对 payload 的字节数、payload 访问换成的全局
# 内存地址、EmitMeshTasksEXT 的记录头与 mesh_total、任务组号的还原，以及 payload
# 超限的拒绝与按 v10 编出非空二进制；另把准备内核的两支各折叠一次，核对组数与批计划。
# 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_nir_lower_task',
    executable(
      'panvk_nir_lower_task_test',
      files('../panvk_nir_lower_task.c', '../panvk_nir_mesh_setup.c',
            'panvk_nir_lower_task_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_vtn],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 复制查询结果的布局单测——四个结果标志位的 16 种组合各算一遍
# 字宽、可用位的偏移与宽度、写不写结果值，按布局写出的目标缓冲与按规范写出的逐字节比较；
# 另按 CTS reset_before_copy 与 multiple_queries 的形状核对可用位整个字为 0，以及一批的
# 条数不让写目标缓冲的偏移超出 16 位有符号数。只喂纯计算，不建设备。
# 内部直通几何着色器的离线编译单测——点、线、三角形、带流输出以
# 及两种邻接图元各生成一遍，经 poly 拆四段后按 v10 编译，断言输入输出图元、邻接时
# 取的输入顶点、流输出信息与各段非空二进制。捕获裁剪距离与剔除距离的顶点着色器另走
# 一遍驱动的距离降低（panvk_clip_cull.c），核对流输出表指向顶点着色器实际写的槽。
# 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_passthrough_gs',
    executable(
      'panvk_passthrough_gs_test',
      # panvk_nir_lower_gs.c 拆段前可并进多边形模式的换法，要链
      # panvk_polygon_mode_gs.c。
      files('../panvk_passthrough_gs.c', '../panvk_nir_lower_poly.c',
            '../panvk_nir_lower_gs.c', '../panvk_polygon_mode_gs.c',
            '../panvk_clip_cull.c', 'panvk_passthrough_gs_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_vtn],
      link_with : [libpoly_nir],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 多视口的视口数组单测——写视口号与不写视口号的顶点着色器各一个，
# 前者按视口号（0、15、16 越界）与活动视口个数（1、2、16）取数组里的 scale/offset，
# 后者 NIR 不变。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_viewport_array',
    executable(
      'panvk_viewport_array_test',
      files('../panvk_viewport_array.c', 'panvk_viewport_array_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# rk3588gpu-win VK-CMD-COND：条件渲染的跳过包装单测——条件关闭时输出与不包装逐字相同、
# 条数相同；打开时按谓词缓冲与继承标志两条来源载入 32 位值，BRANCH 用执行条件的
# 反，偏移跳过被包住的整段（含 cs_while 循环）；抑制为真时（光追派发借道计算派发）
# 整段不套，与不包装逐字相同。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_cond_render',
    executable(
      'panvk_cond_render_test',
      files('panvk_cond_render_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 间接执行的守卫单测——主机上的命令流求值器逐条执行构造器发出的指令，
# 核对计数的第 i 条命令执行条件（count 取 0、1、2、9、0xFFFFFFFF，i 取 0、1、3、8、
# 9，与 calc 第五节的表一致）、索引格式的两遍（42 走 32 位一遍，其余走 16 位一遍）
# 与三者组合；都不开时输出与不包装逐字相同、条数相同。只编 PAN_ARCH=10 一份，只在
# x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_istat',
    executable(
      'panvk_istat_test',
      files('panvk_istat_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 片元一侧诊断记录（csf/panvk_frag_diag.h）的写入位置——主机上的命令流
# 求值器逐条执行两个写入函数，按开发板转储的地址与值（上下文 0x1fffda500、同步
# 对象数组 0x1fffda000、顶点与分块序号 40）核对记录写在同步对象数组之后的一行
# （KMD 的转储读的那一行），同步对象、其余字节与子队列上下文不变。只编
# PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_frag_diag',
    executable(
      'panvk_frag_diag_test',
      files('panvk_frag_diag_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 平铺器上下文复位三条 STORE_MULTIPLE 的写入范围（上游 get_tiler_desc，A4.10）：一条
# 描述符 128 字节；偏移 64 与偏移 96 那两条的掩码是第 0、1、10～15 位，共 8 个字，按
# 开发板实测（选出的寄存器连续落字）分别填满字 16～23 与字 24～31，末字止于字节 127，
# 不越出上下文。用例按 get_tiler_desc 的取值原样发这三条，用主机命令流求值器测出实际
# 写到哪里。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_tiler_ctx_store',
    executable(
      'panvk_tiler_ctx_store_test',
      files('panvk_tiler_ctx_store_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# OpImageQueryLod 分量 0 的钳位算式（panvk_nir_lod_query.h）：采样器描述符按 v10 打包，
# 算式经 NIR 常量折叠后与按 Vulkan 规则算出的值比较，含开发板 sm66_calc_lod 的三轮读数。
# 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_nir_lod_query',
    executable(
      'panvk_nir_lod_query_test',
      files('panvk_nir_lod_query_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_nir],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 裁剪距离的单测——固定槽掩码与槽号、顶点阶段紧凑数组换 vec4 槽、
# 片元着色器按 sysval 的个数逐个判插值后的裁剪距离、能力不打开时二进制与冻结的起点
# 逐字节相同。个数取 0、1、4、5、7、8，能力取三组组合。只编 PAN_ARCH=10 一份，只在
# x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_clip_cull',
    executable(
      'panvk_clip_cull_test',
      files('../panvk_clip_cull.c', 'panvk_clip_cull_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      # 网格阶段的用例解码 glslc 出的 SPIR-V（spirv_to_nir 在 idep_vtn 里）
      dependencies : [libpanfrost_dep, idep_vtn],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 多边形模式几何着色器的单测——LINE 与 POINT 各生成一遍，四种
# 剔除模式与两种正面方向（sysval 取值）各编一遍，核对输出图元、朝向槽与 sysval
# 读取、固定槽掩码不与视口号和距离槽冲突；另核上板用的对照变体与绘制转储的格式化。
# 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_polygon_mode_gs',
    executable(
      'panvk_polygon_mode_gs_test',
      files('../panvk_polygon_mode_gs.c', '../panvk_nir_lower_poly.c',
            '../panvk_nir_lower_gs.c', '../csf/panvk_vX_polygon_mode_draw.c',
            'panvk_polygon_mode_gs_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      # 绘制转储的解码按架构命名（panvk_macros.h 的 panvk_per_arch），该头含
      # vulkan 运行时的 vk_log.h
      dependencies : [libpanfrost_dep, idep_vulkan_util_headers,
                      idep_vulkan_runtime_headers],
      link_with : [libpoly_nir],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 采样位置表的单测——换算的边界与舍入、PanVK 支持的每个采样数
# 各生成一遍整表、vkgeom 与 Vulkan 标准的真实输入整表核对、与 pan_samples.c 的固定
# 表逐字对表（解码再编码回原值）、两个开关与五个架构的组合、表的常量。只编
# PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_sample_locations',
    executable(
      'panvk_sample_locations_test',
      files('../panvk_sample_locations.c', 'panvk_sample_locations_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      # panvk_sample_locations.c 里的开关函数与网格上限查询含 vulkan 运行时的头
      dependencies : [libpanfrost_dep, idep_vulkan_util_headers,
                      idep_vulkan_runtime_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 层号与视口号输出的报出项单测——报出的两项 Vulkan 1.2 特性
# 与 VK_EXT_shader_viewport_index_layer 扩展由同一个纯函数判定，三项必须同真同假。
# 五个架构 × 几何着色器开关各喂一遍，另按开发板上 vkgeom 的真实输入核对（v10、
# RK_VK_GS 未设时三项都为真，日志里那条 capability 是 5254 即
# ShaderViewportIndexLayerEXT，SPIR-V 1.5 的两条是 69 与 70）。同一个单测还核对分层
# 帧缓冲的两处换算：层数到 tiler 描述符个数与最后一个描述符的层掩码，预载着色器按
# 视图类型取像素的坐标与立方体描述符改成二维数组。只编 PAN_ARCH=10 一份，只在 x64
# host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_lvout',
    executable(
      'panvk_lvout_test',
      files('panvk_lvout_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers, idep_pan_packers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 有副作用的顶点着色器的单测——四个写着色器（存储、原子、图像
# 写、vkgeom 的原样副本）与 flow15 的软件顶点着色器经 spirv_to_nir 之后的
# writes_memory、编译时多编软件变体的条件、绘制时的三种选路各喂一遍取值；写内存的
# 三个各按驱动次序编出一份软件变体（no_idvs）；硬件变体与冻结的起点次序逐字节相同。
# 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_vs_sidefx',
    executable(
      'panvk_vs_sidefx_test',
      # panvk_nir_lower_gs.c 拆段前可并进多边形模式的换法，要链
      # panvk_polygon_mode_gs.c。
      files('../panvk_nir_lower_poly.c', '../panvk_nir_lower_gs.c',
            '../panvk_polygon_mode_gs.c', 'panvk_vs_sidefx_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [libpanfrost_dep, idep_vtn],
      link_with : [libpoly_nir],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 描述符池容量与资源表条目的纯函数单测。
# 用板上 32 字节描述符、组合图像采样器 stride 5 和空集地址 0，逐类型核对
# 数量、dummy 槽与 64 位溢出；used NULL、空集和非空集不建设备即可判定。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_descriptor_calc',
    executable(
      'panvk_descriptor_calc_test',
      files('panvk_descriptor_calc_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 一次绘制要上传哪些推送描述符集的纯函数单测：按开发板上推送描述符顶点用例的
# 形状（顶点着色器的软件变体独用推送集 0），核对集 0 上传、软件变体的资源表项
# 合法；只取硬件顶点阶段与片元时表项是 INVALID_ADDRESS。另核对几何、细分与普通
# 绘制的并集。只喂纯计算，不建设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_draw_set_mask',
    executable(
      'panvk_draw_set_mask_test',
      files('panvk_draw_set_mask_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_vulkan_util_headers],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 绘制准备里硬件顶点阶段推常量要不要重打包的纯函数单测：按开发板上 vkgeom -mesh
# 的形状（网格管线没有顶点着色器，取网格光栅段的 sysval 位图），另核对普通绘制、
# 网格优先与两者都没有时的判定。只喂位图，不建设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_draw_vertex_sysvals',
    executable(
      'panvk_draw_vertex_sysvals_test',
      files('panvk_draw_vertex_sysvals_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 提交批与查询复制单测直接驱动真实生产函数（emit_barrier、进度 prelude、
# 时间戳槽发射器），需要 panvk_flags 与完整 v10 库依赖。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_submit_batch',
    executable(
      'panvk_submit_batch_test',
      files('panvk_submit_batch_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
  test(
    'panvk_query_copy',
    executable(
      'panvk_query_copy_test',
      files('panvk_query_copy_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 帧缓冲预载着色器的每附件视图类型单测（W3D-M1）——经驱动的键装配与 NIR
# 生成入口，核对 2D+2D_ARRAY（单层与多层）、2D+CUBE、1D+1D_ARRAY、深度 2D+模板
# 2D_ARRAY 各自按附件视图类型生成 tex 指令，CUBE 与 2D_ARRAY 同槽生成逐字节相同
# 的键。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_fb_preload',
    executable(
      'panvk_fb_preload_test',
      files('panvk_fb_preload_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 间接内存拷贝的主机单测——主机上的命令流求值器逐条执行
# 算组数的指令，核对 64 位大小的七种取值（含高 32 位不为 0 的两种）、块偏移覆盖
# 全部字节与写入总次数、COPY_INDIRECT 只落在计算子队列、动态组数在发作业前
# 补写进预编译内核的推常量（探针的十二个大小）。命令缓冲的头由驱动的
# 离线设备依赖提供头文件目录与生成头，只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_copy_mem_indirect',
    executable(
      'panvk_copy_mem_indirect_test',
      files('panvk_copy_mem_indirect_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 内部池 BO 标志的单测——用户态没有缓存维护指令时，驱动内部的池与私有 BO 要剥掉
# WB_MMAP 与 WB_MMAP_COHERENT（写合并映射），应用显式请求 HOST_CACHED 的
# VkDeviceMemory 保留；内核报不出 WB_MMAP 时两条路径都不带。只有假设备的标志位，
# 不建 Vulkan 设备，只编 PAN_ARCH=10 一份，只在 x64 host 跑（依赖同上一级 meson.build 的离线设备）。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_device_bo_flags',
    executable(
      'panvk_device_bo_flags_test',
      files('panvk_device_bo_flags_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 时间戳查询落到哪些子队列的单测——只有计算派发（两条图形子队列都没有有效流）时
# TOP_OF_PIPE 与 BOTTOM_OF_PIPE 只写计算子队列，有图形流时与改动前逐位相同，其它
# 阶段不随图形流标志变化。纯函数，只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_query_ts_mask',
    executable(
      'panvk_query_ts_mask_test',
      files('panvk_query_ts_mask_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# Godot 首次编译断言的回归单测。板上 20261031-t15 存下的
# 全部 35 个真实 SPIR-V 按驱动次序走 spirv_to_nir 与 panvk 预处理，片元再走四段
# 注入与 io 降低，几何另加 CTS 的两份距离着色器走到 poly 拆段：nir.c:1769 与
# nir_validate.c:1649 的断言都不能再触发，各步之后 NIR 校验通过。
# 另加 CTS vert_geom 组裁剪 5 个、裁剪 1 加剔除 7 个（静态与动态下标）的
# 顶点/几何着色器，按驱动次序编出软件顶点变体与几何四段的 v10 二进制，
# nir.h:3023 nir_src_is_const 的断言不能再触发。片元读剔除距离的两组用例另核对
# CULL_DIST0/1 写的是原值、插值量在单独的两个槽、片元读取不被改成插值量。
# CTS geometry.layered 的空顶点着色器钉住"硬件变体编出空二进制"这一前提。
# 从 SPIR-V 到预处理过的 NIR 这一段走离线设备上的运行时与驱动函数
# （idep_panvk_offline_v10），链接的是驱动的目标文件，不单独再编那几个源文件。
# 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_godot_spv',
    executable(
      'panvk_godot_spv_test',
      files('panvk_godot_spv_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 光追管线按驱动次序编探针 vkray 光追管线组的十份真实 SPIR-V（tests/rt_spv/）
# 的主机单测。离线设备上调驱动的建管线入口建库管线（各阶段转 NIR 与预处理），再按
# 驱动建非库管线的次序生成整条管线的计算着色器（单体路径与循环调度路径），经驱动的
# 预处理之后用主机上的 NIR 解释器（tests/panvk_nir_exec.c）在 vkray 的同一场景上
# 逐遍执行、核对校验和，再编出 v10 二进制。三份管线对应 vkray 的完整管线、单体管线
# 与两个库链接的管线。手写 NIR 的两份单测没有 phi，这里覆盖真实着色器在内联前降
# 返回时的前提。
# 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_rt_spv',
    executable(
      'panvk_rt_spv_test',
      files('panvk_rt_spv_test.c', 'panvk_nir_exec.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
  test(
    'panvk_gs_rast_scratch',
    executable(
      'panvk_gs_rast_scratch_test',
      files('panvk_gs_rast_scratch_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 离线着色器编译冒烟（套件 offline-compile）：kmod 设备建在不连适配器的离线传输
# （lib/kmod/pan_wddm_offline.h）上，其上建 PanVK 的实例、物理设备与逻辑设备，经
# 驱动的建管线入口编计算、图形、网格与光线追踪四类管线（DirectX-Graphics-Samples
# 的真实着色器经 dxc 转成的 SPIR-V，tests/offline_compile/，来源与命令见测试文件
# 头），核对全程不触发断言、每个阶段编出非空的 Valhall 二进制，拆设备后离线传输上
# 没有未归还的分配。四类各登记一项，便于单看某一类；离线设备的参数固定，某类要的
# 能力物理设备不报时该项写一行 FAIL 说明缺的项并以 1 退出（判失败，不记跳过）。
# 离线传输只在 Windows 档（panthor-win）编进 kmod 库；只编 PAN_ARCH=10 一份，只在
# x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64' and with_panthor_win
  panvk_offline_compile_test = executable(
    'panvk_offline_compile_test',
    files('panvk_offline_compile_test.c'),
    c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
    gnu_symbol_visibility : 'hidden',
    include_directories : [inc_panvk_parent],
    dependencies : [idep_panvk_offline_v10],
  )
  foreach kind : ['compute', 'graphics', 'mesh', 'raytracing']
    test(
      'offline_compile_' + kind,
      panvk_offline_compile_test,
      args : [kind],
      suite : ['offline-compile'],
    )
  endforeach
endif

# GPU 队列状态查询判定（panvk_group_state.h）的主机单测：组状态查询的每类返回值
# 与 DRM_PANTHOR_GROUP_STATE_* 的每个位，核对判丢、未丢失与"状态未知"三种结果；
# 另抓 stderr 核对"状态未知"连续多次只写一行日志。不建设备，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_group_state',
    executable(
      'panvk_group_state_test',
      files('panvk_group_state_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 着色器缓存键的主机单测：经离线设备调用驱动注册的 hash_state，核对影响编译的
# 每项已启用特性、最大着色核号与两个调试开关都进入键，不影响编译的特性与调试位
# 不进入键，全部关闭与物理设备支持的全部特性两组真实组合的键不同。
# RK_GS_XFB_TRACE 在进程内只读一次，所以同一个程序以 RK_GS_XFB_TRACE=1 再登记
# 一次。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  panvk_shader_cache_key_test = executable(
    'panvk_shader_cache_key_test',
    files('panvk_shader_cache_key_test.c'),
    c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
    gnu_symbol_visibility : 'hidden',
    include_directories : [inc_panvk_parent],
    dependencies : [idep_panvk_offline_v10],
  )
  test(
    'panvk_shader_cache_key',
    panvk_shader_cache_key_test,
    suite : ['panfrost', 'panvk'],
  )
  test(
    'panvk_shader_cache_key_xfb_trace',
    panvk_shader_cache_key_test,
    env : ['RK_GS_XFB_TRACE=1'],
    suite : ['panfrost', 'panvk'],
  )
endif

# 着色器二进制带编译环境的主机单测：经离线设备编一个空计算着色器并序列化，核对
# 编译环境写在阶段号之后；二进制或设备一侧任一项不同时，驱动的反序列化返回
# VK_INCOMPATIBLE_SHADER_BINARY_EXT 且不往下读。只编 PAN_ARCH=10 一份，只在
# x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_shader_binary_env',
    executable(
      'panvk_shader_binary_env_test',
      files('panvk_shader_binary_env_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 顶点着色器输入位置到属性号的换算单测：位置 0、15、16、31 的属性号与掩码位，
# 位置 0～31 全读与只读 0/15/16/31 两个着色器经离线设备转 NIR 并编译。只编
# PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_vs_attrib',
    executable(
      'panvk_vs_attrib_test',
      files('panvk_vs_attrib_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 域着色器单独编译（着色器对象的写法）时补丁号输出的单测：vkgeom 的 tess_tri.tese
# 按 nextStage 的四种取值经离线设备编译，核对硬件变体写不写 PRIMITIVE_ID、软件
# 变体编不编。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_tes_primid',
    executable(
      'panvk_tes_primid_test',
      files('panvk_tes_primid_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 输入附件目标判定（panvk_shader.h 的 panvk_input_attachment_static_target）的
# 单测：附件数未知时的恒等映射、深度带下标、附件数已知、深度范围测试序言给的映射，
# 以及映射后接哨兵字节时下标 9、10 不读出映射以外。判定是头文件里的内联函数，只取
# 离线设备的编译依赖（头文件与 PAN_ARCH=10），不链接驱动。只在 x64 主机上运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_ia_target',
    executable(
      'panvk_ia_target_test',
      files('panvk_ia_target_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [panvk_offline_compile_deps],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 网格着色器走驱动完整编译链的单测——vkgeom 的 mesh-tri 与 mesh-grid 两项
# 在开发板上用的 SPIR-V 经离线设备与驱动的 compile_shader_variants 编出两段，核对
# 两段的 sysval 位图、按录制规则打包推常量写出的字数与 FAU 总数相符、主段读到 mesh
# 一组的 sysval。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_mesh_compile',
    executable(
      'panvk_mesh_compile_test',
      files('panvk_mesh_compile_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 压缩格式的存储图像特性单测：ASTC、BC、ETC2 各一种格式经离线设备（开发板的纹理
# 特性寄存器）查格式特性，核对不报存储图像特性、带 EXTENDED_USAGE 时仍可按存储用途
# 建图像。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_format_storage',
    executable(
      'panvk_format_storage_test',
      files('panvk_format_storage_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# vkCreateQueryPool 拒绝管线统计请求（统计位为 0、含不支持的位）时只返回规范
# 列出的 VK_ERROR_OUT_OF_HOST_MEMORY。经离线设备调用驱动的 CreateQueryPool。
# 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_query_pool_create',
    executable(
      'panvk_query_pool_create_test',
      files('panvk_query_pool_create_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

if with_tests and host_machine.cpu_family() == 'x86_64'
  # panvk_spv_to_pnir 工具（在上一级 meson.build）的单测：对一份内嵌的计算着色器运行它，核对二进制散列（取自拆出
  # 编译函数之前的驱动代码）、转储能读回重编、有问题的旁注被拒绝；另对
  # tests/long_vector/ 的三份长向量码流核对 8 与 1024 个分量编得出来、1025 个被拒绝。
  test(
    'panvk_spv_to_pnir',
    executable(
      'panvk_spv_to_pnir_test',
      files('panvk_spv_to_pnir_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
      link_with : [libpanfrost_compiler],
    ),
    args : [meson.current_build_dir() / 'panvk_spv_to_pnir_samples',
            panvk_spv_to_pnir],
    suite : ['panfrost', 'panvk'],
  )
endif

# driver_build_sha 布局快照（panvk_cache_uuid.h）的主机单测——核对编出的
# v10 快照与手写的当前布局逐项相同、快照列出了每组结构的全部成员、仅差一处嵌套
# 成员的布局得到不同的 driver_build_sha。快照需要 panvk_shader.h，编译依赖与离线
# 设备相同。仅编 PAN_ARCH=10 一份，仅在 x64 主机上运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_cache_uuid',
    executable(
      'panvk_cache_uuid_test',
      files('panvk_cache_uuid_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [panvk_offline_compile_deps],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 预编译内核头部的主机单测——按驱动的读法读每个 v10 预编译内核的头部
# （struct bifrost_precompiled_kernel_info），核对阶段、工作组大小与二进制字节数，
# 细分三角形域与查询结果拷贝两个内核的读数与产物文件里数出来的相同。构建用的
# 预编译产物（-Dpan-precomp-dir）是按生成时的结构体布局写的，这里钉住"本次构建
# 的布局与产物相同"。只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_precomp_info',
    executable(
      'panvk_precomp_info_test',
      files('panvk_precomp_info_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_nir_headers, idep_mesautil,
                      idep_libpan_per_arch['10']],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 视频事实与能力规则的纯函数单测（panvk_video_rules.h）——开发板
# 实测的节点映射与 0xE08 读数、四个专利开关各态、就绪位与 RK_VK_VIDEO 的判定、
# 每种 profile 的能力数值与视频格式、十种不受理输入的错误码、解码尺寸界。只喂
# 纯判定，不建设备；链公共层（计划与尺寸界在 rkvcore）与运行时（profile 组合的
# 约束在 vk_video_is_profile_supported）。只在 Windows x64 host 跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_rules',
    executable(
      'panvk_video_rules_test',
      files('panvk_video_rules_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_rkvcore, idep_vulkan_runtime, vulkan_runtime_deps],
    ),
    suite : ['panfrost'],
  )
endif

# 10 位视频平面格式的格式特性单测：两个平面格式映射到硬件 R16_UNORM、RG16_UNORM，
# 只报采样与传输；两平面格式与 G16_B16R16_2PLANE_420_UNORM 逐位对照（本格式不报
# DISJOINT），带 DISJOINT 建图像的查询被拒。用离线设备（开发板实测的 GPU 号）。只编
# PAN_ARCH=10 一份，只在 x64 host 上跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_format',
    executable(
      'panvk_video_format_test',
      files('panvk_video_format_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 视频物理设备一侧的查询单测：队列族计划（就绪位全 0 时族数与起点相同、只有 H.264、
# 全部格式，Windows 的族号排序）、编解码操作位、能力回填（就绪位全 0、只有 H.264、
# 全部）、视频图像格式（空 profile 列表、一项、8 位与 10 位混用取交集为空、编码
# 用途、报出的格式必须带所报用途的格式特性位——10 位的解码 profile 配编码用途回
# 0 个格式）、图像格式查询的视频用途，以及离线设备上的扩展与特性、队列族属性与两个
# 视频查询入口（就绪位全 0 时与起点相同）。视频代码只在 Windows 编，只编
# PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_physical',
    executable(
      'panvk_video_physical_test',
      files('panvk_video_physical_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 视频图像的布局与核对单测：公共层布局的 16 行（NV12/P010 等价格式、64×64 到
# 7680×4320、1/9/17 层）、建图像入口的受理与八类拒绝（DISJOINT、mip 2、采样 4、
# 三维、奇数宽高、不是两种视频格式、显式修饰符 tiling）、离线设备上 8 位单层与 17
# 层、10 位 1080p 的修饰符与两平面布局、64 KiB 内存对齐与取大者，以及不带视频用途
# 的普通 NV12 图像与起点相同。视频代码只在 Windows 编，只编 PAN_ARCH=10 一份，只在
# Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_image',
    executable(
      'panvk_video_image_test',
      files('panvk_video_image_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 编码输入与编码 DPB 图像的布局单测（panvk_video_image.c 的编码两支与 panvk_image.c
# 的编码 DPB 分支）：参考脚本第 1 节 20 行的四块偏移、字节数与合计（H.264 与 H.265、
# 64×64 到 4096×2304），编码格式与宽高不受理，176×144（编码库真实输入的尺寸）与
# 1920×1080 的 DPB 图像（摘要、64 KiB 内存要求、绑定内存、子资源布局回 0，层数 1 与
# 2），codedExtent 小于图像时按它算块偏移且合计装得进层距，编码输入的布局与解码图像
# 逐项相同，七类建图像拒绝（两个编码 profile、SAMPLED|ENCODE_DPB、mip 2、采样 4、
# 宽 65、NONE 的编码操作、缺 profile 列表），以及没有视频用途的图像与起点相同。
# 视频代码只在 Windows 编，只编 PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_image',
    executable(
      'panvk_video_enc_image_test',
      files('panvk_video_enc_image_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvenc.partial_dependency(includes : true, compile_args : true),
      ],
    ),
    suite : ['panfrost'],
  )
endif

# 视频内存的 32 位地址单测：内核入口换成假入口（panvk_video_device_ops），设备用离线
# 设备，释放路径按 vkFreeMemory 原样走。用例是同一块内存只映射一次、失败两次第三次
# 成功、映射结果为 0、地址加偏移越过 4 GiB、没映射过的内存释放不调内核、映射过的
# 释放恰好一次且在放 BO 之前、两个线程同时要同一块内存的地址，以及设备对象的建拆
# （就绪位全 0 不建、拆设备先解映射再放 BO 最后拆命令缓冲）。视频代码只在 Windows
# 编，只编 PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_memory',
    executable(
      'panvk_video_memory_test',
      files('panvk_video_memory_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 视频解码队列单测：内核入口换成假入口（panvk_video_device_queue_ops），库里的队列
# 实现只编一份。用例是：一次提交的五步次序与工作线程的 CPU 等 P、信号 X；空提交不取
# 段号；连续 100 次提交的 P、X 严格 1～100；任务执行失败仍信号 X、后面的段仍然执行；
# 五步各自失败时 X 恰好一次与队列置丢失（入队这一步不调内核，它的分配失败不取段号、
# 不信号 X）；P 一直不到而设备置移除时线程在一片内退出等待、只信号 X；拆除时还有
# 三段排队（设备丢失）时按序信号 X、不挂；没有 VDPU981 时角色表没有 SHADOW_AUX、
# 向它提交回 -EINVAL；一次 CPU 等待的上限（panvk_video_queue_wait_fence，上限经
# panvk_video_queue_test_wait_limit 压到几十毫秒）——值一直不来时等满上限回 -ETIMEDOUT、
# 队列置丢失、此后的等待回 -ENODEV，已到点与 point 为 0 不进分片；P 一直不来而设备
# 没丢时线程等满上限、不执行任务、只信号 X、队列置丢失。视频代码只在 Windows 编，只编
# PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_queue',
    executable(
      'panvk_video_queue_test',
      files('panvk_video_queue_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 视频编码队列单测：队列对象解码与编码共用，两条路径的差别只有角色表与一帧写表提交
# 的字节数。内核一层换成假入口（panvk_video_device_queue_ops），写表提交换成假入口
# （panvk_video_queue_test_submit_hook），库里的队列实现只编一份。用例是：编码队列的
# 两个上下文都在 VEPU580 的节点（节点序 3、单元 3）、解码角色一个不建，解码队列的
# 角色表不变，没有 VEPU580 节点时建编码队列回 VK_ERROR_INITIALIZATION_FAILED 并写
# 一行；一段里执行过一帧编码的次序是执行后信号 X；只有屏障与查询复位的一段不调写表
# 提交；带字节数的提交在内核入口是 16408 字节、解码一侧仍是 3088 字节；非工作线程调
# 编码一侧的提交回 -EINVAL 并写一行；拆除时还有两段排队（设备丢失）时按序信号 X、
# 不挂。视频代码只在 Windows 编，只编 PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_queue',
    executable(
      'panvk_video_enc_queue_test',
      files('panvk_video_enc_queue_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 视频工作线程 Mali 一侧的纯逻辑单测：内部命令缓冲的状态机（取用、任务返回时仍打开、
# 交出、等完成超时后在途不再取用）与码流拷贝的范围判定（0、等于块大小、大 1 字节、
# VK_WHOLE_SIZE）。真实提交在开发板判据第 2 条覆盖。视频代码只在 Windows 编，只编
# PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_gpu',
    executable(
      'panvk_video_gpu_test',
      files('panvk_video_gpu_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 视频解码会话单测（C++：会话对象的建与拆、会话参数与内存绑定、公共层接点表里
# 落到 PanVK 一侧的几项换成假表）。用例是：六种 profile（H.264、HEVC Main/Main10、
# VP9 profile 0/2、AV1）各按 64×64、1920×1088 与本格式的尺寸界建与拆（真实输入取
# vcodec_*_vectors_data.h 的尺寸与位深）；块第 1～6 次分配失败时逆序放净；两个会话
# 同时在；设备丢失后拆；stdHeaderVersion 大 1 拒绝；maxDpbSlots 0、17、18；没有
# 视频队列（也没有视频对象）的设备建会话；会话内存报 0 个绑定、绑定个数非 0 被
# 忽略；会话参数的三个入口走运行时。视频代码只在 Windows 编，只编 PAN_ARCH=10
# 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_session',
    executable(
      'panvk_video_session_test',
      files('panvk_video_session_test.cpp'),
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 视频编码会话单测（panvk_video_session.c 四个入口的编码一支与
# panvk_video_enc_session.c）：设备用最小的逻辑设备对象，解码会话照旧换成假接点表。
# 用例是：两种格式各按 64×64、1920×1080、4096×2304 建与拆（入参照 FFmpeg
# vulkan_encode.c 的填法）；maxDpbSlots 0、2、3；maxActiveReferencePictures 2；
# 两者只有一个为 0；pictureFormat 与 referencePictureFormat 各填一次 G10X6 与一次
# VK_FORMAT_UNDEFINED、各拒绝一次；标头版本大 1 拒绝；useMaxLevelIdc 取 5.2/6.0
# （H.264）与 6.0/6.1（H.265）及两个 INVALID，为假时超界的取值被忽略；maxDpbSlots 0
# 时内存需求一项且大小等于参考脚本第 1 节 1920×1080 的合计（3,362,816 与 3,551,232）、
# 有槽的会话 0 项、容量 0 回 VK_INCOMPLETE；绑定个数 0 什么都不做，个数非 0 而数组
# 为空、个数 2、索引 1、句柄为空、重复绑定、有槽会话给绑定，各写一行原因后忽略并回
# VK_SUCCESS；两个会话同时在；设备丢失后拆；解码会话的建拆与内存需求照旧；
# VK_VIDEO_CODEC_OPERATION_NONE_KHR 按操作不支持拒绝。只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_session',
    executable(
      'panvk_video_enc_session_test',
      files('panvk_video_enc_session_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvenc.partial_dependency(includes : true, compile_args : true),
      ],
    ),
    suite : ['panfrost'],
  )
endif

# 视频编码会话参数的覆盖与取回单测（panvk_video_enc_params.c）：五个覆盖函数是纯
# 函数，另经会话参数对象的建、更新、模板与 vkGetEncodedVideoSessionParametersKHR 核
# 位图与写出的码流。入参照 FFmpeg 的 vulkan_encode_h264.c（init_enc_options 第 757
# 行、init_base_units 第 1094 行）与 vulkan_encode_h265.c（第 673、1276 行）建出的
# 缺省参数集（High、POC 类型 0 与 2 两组、max_num_ref_frames 2、CTB 32、变换块
# 4～32、变换层次深度 3、AMP 开、SAO 与 TMVP 关）。用例见文件头。另核 profile 66 与
# 77 的 PPS 各一份（熵编码与 8×8 变换按 profile 收窄）、三个 INVALID 枚举值各一份、
# videoMaintenance2 打开时规范禁止覆盖的字段逐项相同。只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_params',
    executable(
      'panvk_video_enc_params_test',
      files('panvk_video_enc_params_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvenc.partial_dependency(includes : true, compile_args : true),
      ],
    ),
    suite : ['panfrost'],
  )
endif

# 视频编码码率控制的单测（panvk_video_enc_rc.c）：换算与四个接点。用例是参考脚本
# 第 8 节的九例（六例的换算结果逐字段、三例的拒绝原因与字段）、useMinQp 与 useMaxQp
# 两条路径与超界的 QP、虚拟缓冲只记日志、CBR 4 Mbit/s 30 帧/秒 GOP 60 与 VBR 峰值
# 受限的两条 60 帧序列（测试的接点与直接调编码库的同一配置逐帧对照）、DISABLED 的
# constantQp 0、51、52、-1 与帧类型的未定值、重编一次与不再重编、失败帧不进帧结束、
# RESET 之后回 DEFAULT 26。运行时要链接编码库的码率模块（venc_rc.c）作对照。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_rc',
    executable(
      'panvk_video_enc_rc_test',
      files('panvk_video_enc_rc_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvenc,
      ],
    ),
    suite : ['panfrost'],
  )
endif

# 编码的命令录制单测（panvk_video_enc_cmd.c、panvk_video_cmd.c 的编码部分与入口层）：
# 设备用离线设备，命令缓冲走驱动原样的分配与复位路径。用例是：录制、结束、复位、再
# 录制的四态；ENCODE、CONTROL、BEGIN_CODING 的次序与载荷；录制返回之后改写应用的
# 结构、参考数组与片数组，记录不变；CONTROL 的 RESET|ENCODE_RATE_CONTROL 两位、
# DEFAULT 模式与参考脚本第 8 节的三例拒绝；七种录制拒绝各一（原因行各一次）；
# 覆盖位的纯函数（参数集未改且片头与硬件一致为 0、cabac_init_idc 为 1 时置位）；
# 3D 与解码命令缓冲经入口层的行为（计数的假表）。入参照 FFmpeg 的
# vulkan_encode_h264.c 与 vulkan_encode_h265.c 的每帧填法。只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_cmd',
    executable(
      'panvk_video_enc_cmd_test',
      files('panvk_video_enc_cmd_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvenc,
      ],
    ),
    suite : ['panfrost'],
  )
endif

# 编码一帧的执行单测（panvk_video_enc_exec.c，以及 panvk_video_queue.c 的 ENCODE 与
# CONTROL 分支）：设备用离线设备与假视频对象，队列走驱动原样的建与五步提交，写表提交
# 与 0xE0A 取结果换成假入口，编码库的接点由本文件按 T30 的形状装（写表与结果判定直接
# 调库）。用例是：H.264 一帧的开发板向量（写表与直接调库逐字节相同、提交 16408 字节、
# 反馈 233 字节与 COMPLETE、内部 GPU 队列零提交）；连续 3 帧的用户序号 1、2、3，同进程
# 两条队列接着编也连续递增；九种拒绝（未初始化、执行接点缺参考状态推进、只编帧内未绑
# 内存、setup 层距不够、setup 记下的 codedExtent 小于本帧、参考 codedExtent 不同、码流
# 偏移不是 8 的倍数、codedOffset 非 0、输入平面落在编码核地址上限之上）各 ERROR 且没有
# 提交；参考核对被拒（不提交、参考状态不动）、换算块缺失与"录制时标为不合格"分两个原因
# 桶、记录记成 H265 而会话是 H.264、层号 1 而层距 0；写表被拒、提交失败、提交回设备丢失；
# CPU 等超时与判定 3，以及超时但补回的结果判为完成（COMPLETE、帧结束一次、不 rc_skip）；
# 结果的 UserSeq 不符；finish 的 OVERFLOW 与 LENGTH_MAX；CBR 首遍超标的重编与帧结束只调
# 一次；判定"未定"的 0 与表外的 5。只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_exec',
    executable(
      'panvk_video_enc_exec_test',
      files('panvk_video_enc_exec_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvenc,
      ],
    ),
    suite : ['panfrost'],
  )
endif

# H.264 换算与参考核对单测（panvk_video_enc_h264.c）：设备用离线设备，命令缓冲走驱动
# 原样的分配，会话参数对象是真的（覆盖在建立时已跑过）。用例是：开发板向量两帧的反填
# 往返（EXT_PS 与帧字段逐项相同，写表与向量的期望写表逐条相同，码流写起点那一项按
# 参数集长度差——外部入口不写参数集）；FFmpeg 的每帧填法
# （IDR 加 29 个 P，POC 类型 2 覆盖后与参考脚本第 4 节第一例相同）；参考核对按脚本第
# 6 节 A～F 六组逐帧；拒绝（SPS 宽与 codedExtent 不符、未定的 picture type、IDR 而
# IdrPicFlag 为 0、非 IDR 的 I、B、RefPicList0[0] 与参考槽不同）；未定取值三例
# （picture type、profile_idc、level_idc）各一遍。只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_h264',
    executable(
      'panvk_video_enc_h264_test',
      files('panvk_video_enc_h264_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvenc,
      ],
    ),
    suite : ['panfrost'],
  )
endif

# H.265 换算与参考核对单测（panvk_video_enc_h265.c）：设备用离线设备，命令缓冲走驱动
# 原样的分配，会话参数对象是真的（覆盖在建立时已跑过）。用例是：FFmpeg 的缺省参数集
# （IDR 加 29 个 P）的 EXT_PS 逐项（应用值取覆盖之后的 SPS/PPS，固定十项取
# venc_h265_ps_init 的结果）；尺寸三组按 8 对齐；参考核对按脚本第 6 节 A～F 六组的
# H.265 一列逐帧；拒绝（SPS 宽高与 codedExtent 不符、未定的 pic_type、非 IDR 的 I、B、
# IDR 而 IrapPicFlag 为 0、IDR 而 is_reference 为 0、参考不在 DPB 的两项里、
# RefPicList0[0] 与参考槽不同、参数对象不是 H.265）；写表缓冲的复用（16 KB 涂残渣后
# 不清零与清零的两块逐字节相同）。只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_h265',
    executable(
      'panvk_video_enc_h265_test',
      files('panvk_video_enc_h265_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvenc,
      ],
    ),
    suite : ['panfrost'],
  )
endif

# 视频命令缓冲与入口层单测：设备用离线设备，命令池走 panvk_CreateCommandPool 的原样
# 路径。用例是：视频族的池分出的命令缓冲带视频的一份 ops、GPU 族的池不带；录制、结束、
# 复位、再录制、池复位、池销毁各态（运行时的状态断言打开）；11 种记录的次序与载荷；
# 录制返回之后改应用给的数组，记录不变；3D 命令缓冲经入口层转到下一层的假表（逐个
# 入口核调用次数与参数）；视频命令缓冲不走下一层；次级命令缓冲分配仍然成功；时间戳
# 只写一行、不记录。视频代码只在 Windows 编，只编 PAN_ARCH=10 一份，只在 Windows
# x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_cmd',
    executable(
      'panvk_video_cmd_test',
      files('panvk_video_cmd_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 队列族表与族号换算的单测（panvk_device.h 的枚举与 panvk_physical_device.c 的两条
# 函数）：按"报不报"给报出的种类依次编号，族号与种类分开。用例是开发板实测的起点
# （族 0 图形计算传输、族 1 视频解码）、只有 GPU、GPU 与编码（解码不报，族 1 是编码
# 族、没有空洞）、三者齐（族 2 是编码族）、非 Windows 的 GPU 与 BIND（族 1 是
# BIND）、换算函数喂族号 = 个数与 VK_QUEUE_FAMILY_IGNORED（回 COUNT，只写一行日志），
# 另按第 3 例的族表核对给族 1 建的是编码队列。只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_family',
    executable(
      'panvk_video_enc_family_test',
      files('panvk_video_enc_family_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 执行一帧的八步单测（panvk_video_decode.c、panvk_video_queue.c 的任务执行函数与
# panvk_video_core.cpp 的一帧接点）。设备用离线设备，队列的上下文组与组栅栏换成
# 假入口（与 panvk_video_queue 单测同一份做法），会话的公共层接点表换成假表（与
# panvk_video_session 单测同一份做法），码流拷贝换成直接写码流块（T7 已核过真实的
# 内部 GPU 队列）。用例是：三种 8 位格式（H.264 176×144、HEVC Main 320×240、
# VP9 profile 0 352×240）的真实帧各解一帧（输入取 vcodec_*_vectors_data.h 的
# DXVA 参数与码流，H.264 的码流按 vcodec_h264_vectors_test.c 的同一做法由片表
# 组装：真实长度、真实片偏移、起始码与 NAL 头）；输出目标的两个地址、行距与对齐
# 高度与 T4 的布局相符；H.264 表面号表写回当前帧的亮度地址；未初始化、RESET 两次、
# RESET 失败标坏、槽号越界、槽号重复、codedOffset 非 0、行距不等、码流大于块、
# 提交失败、设备丢失（后面的记录不再执行）各一项。视频代码只在 Windows 编，只编
# PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_decode',
    executable(
      'panvk_video_decode_test',
      files('panvk_video_decode_test.cpp'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvcodec.partial_dependency(includes : true, compile_args : true),
      ],
    ),
    suite : ['panfrost'],
  )
endif

# 结果状态查询与视频队列事件的单测：池子建立（VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR，
# queryCount 1 与 1024）、主机读取（WITH_STATUS 的 32 位与 64 位、可用与不可用、
# PARTIAL）、ERROR 的符号扩展、主机复位与视频队列上的 RESET_QUERY 之后不可用、
# BEGIN_QUERY/END_QUERY 之间 0、1、2 条解码命令、解码记录的内联查询与越界查询、
# 不是结果状态查询的池子在视频队列上被拒、BEGIN/END 不成对，以及 SET_EVENT、
# RESET_EVENT、WAIT_EVENTS（另一线程置位；设备丢失时退出）。显存池换成假的 BO 池
# （一块 16 KiB 的常驻映射：报告在 WB 映射里、可用标志在非缓存映射里），写后的
# flush 与读前的失效走 panvk_priv_mem 的原样路径。视频代码只在 Windows 编，只编
# PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_query',
    executable(
      'panvk_video_query_test',
      files('panvk_video_query_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# 编码反馈查询的单测（VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR）：池子建立（四个
# 支持的位组合与含不支持位的 0x8、pNext 上没有 create info、queryCount 1 与
# 1024）、主机读取的结果个数与字节数（脚本第 7 节的十二种组合：flags 0x3、0x7、
# 0x2 各配 WITH_STATUS 有/无与 32/64 位）、COMPLETE、ERROR、NOT_READY 与
# INSUFFICIENT_BITSTREAM_BUFFER_RANGE 的 32/64 位表示（负值截断与符号扩展）、
# 不可用与 PARTIAL、主机复位与视频队列 RESET_QUERY 之后不可用、
# BEGIN_QUERY/END_QUERY 之间 0 与 1 条编码命令、编码记录的内联查询、开发板实测的
# 一帧（判定 1、完成位 1、233 字节）、照 CTS 的读法（dataSize 与 stride 都是 12、
# 带 WAIT 与 WITH_STATUS、前后哨兵盯住不多写一个字节），以及不是编码反馈查询的池子
# 在编码一侧被拒。
# 显存池换成假的 BO 池（一块 1 MiB 的常驻映射：报告与状态在 WB 映射里、可用标志
# 在非缓存映射里），写后的 flush 与读前的失效走 panvk_priv_mem 的原样路径。视频
# 代码只在 Windows 编，只编 PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_query',
    executable(
      'panvk_video_enc_query_test',
      files('panvk_video_enc_query_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# H.264 换算的纯函数单测（panvk_video_h264.c 的 panvk_video_h264_translate）。
# 输入取 vcodec_h264_vectors_data.h 的六个真实段的每帧 DXVA 参数：单测把每帧反填
# 成 StdVideo（SPS、PPS、图像信息、参考、片偏移），经换算函数换回后逐字节核对
# （StatusReportFeedbackNumber 与保留字段列为例外）；另覆盖脚本第 2 节的六例片、
# 第 3 节四例 wBitFields 与 UsedForReferenceFlags 0x1f、缩放表的四种来源（含
# FRExt1_Panasonic 的八份真实参数集推出的表）、参考 0/1/16 项、长期参考、不存在
# 帧、顶场与底场各作参考、没有 setup 槽，以及枚举的"未定"取值。视频代码只在
# Windows 编，只编 PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_h264',
    executable(
      'panvk_video_h264_test',
      files('panvk_video_h264_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvcodec.partial_dependency(includes : true, compile_args : true),
      ],
    ),
    suite : ['panfrost'],
  )
endif

# H.265 换算的纯函数单测（panvk_video_h265.c 的 panvk_video_h265_translate）。
# 输入取两处真实向量：vcodec_hevc_vectors_data.h 的三段（320×240、1280×720、10 位）
# 与 vdecprobe_hevc_vectors.h 的同一批帧（后者另给片头的 sps 下标标志、POC 与 CTB
# 边长）。单测把每帧的 DXVA 结构反填成 StdVideo（SPS、PPS、图像信息、三个参考集
# 列表、参考、片偏移），经换算函数换回后逐字节核对；像素尺寸两个字段另用能区分的
# 用例核 MinCb 数的口径（不是像素、不是 CTB 行）。另覆盖脚本第 3 节的两例
# dwCodingParamToolFlags/dwCodingSettingPicturePropertyFlags、参考集槽号与下标的
# 三种对应（乱序、缺一项、15 项满）、缩放表的四种来源、非均匀 tile、IRAP 的三种
# NAL、IDR→P 两帧的参考槽，以及枚举的"未定"取值。视频代码只在 Windows 编，只编
# PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_h265',
    executable(
      'panvk_video_h265_test',
      files('panvk_video_h265_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      include_directories : [inc_panvk_parent, '../../../../../../tests/vdecprobe'],
      gnu_symbol_visibility : 'hidden',
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvcodec.partial_dependency(includes : true, compile_args : true),
      ],
    ),
    suite : ['panfrost'],
  )
endif

# VP9 换算的纯函数单测（panvk_video_vp9.c 的 panvk_video_vp9_translate）。
# 输入取 vcodec_vp9_vectors_data.h 的三段（352×240、66×66、10 位的 160×90）的每帧
# DXVA 参数：单测把每帧反填成 StdVideo（图像信息、彩色配置、环路滤波、分段表、参考名
# 槽号、三个偏移与参考的编码宽高），经换算函数换回后逐字段核对（StatusReportFeedback
# Number、ref_frame_map 的槽次序与 pred_probs 的未用值列为例外）；另覆盖脚本第 2 节
# 的 VP9 四例偏移、参考槽 -1、分段的四种功能与 error_resilient、帧内与仅帧内帧，以及
# libvpx 的 vp90-2-05-resize 向量里关键帧到帧间帧的改尺寸两帧。视频代码只在 Windows
# 编，只编 PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_vp9',
    executable(
      'panvk_video_vp9_test',
      files('panvk_video_vp9_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvcodec.partial_dependency(includes : true, compile_args : true),
      ],
    ),
    suite : ['panfrost'],
  )
endif

# 10 位紧凑面转换的算法单测（panvk_video_b10.c 的着色器算法 C 参照、紧凑面字节数与
# 推常量布局）。输入取 VideoB10State.h 的 b10Sample 与脚本第 7 节的六个取值与全 1：
# 宽 1～9、64、66、1920 各跑多行（行末不满一组、满组与多组），10 位源与 8 位源各
# 一遍，算法的 C 参照与 b10Sample 逐字节对照；紧凑面字节数取 P010 解码布局的紧凑
# 亮度加色度（另加 16 字节末尾余量、按 4096 取整）；推常量的七个字段偏移与字节数。
# 转换着色器本身取驱动建管线用的同一份 NIR：建出并校验；代入常量后折叠，逐调用求出
# 它写的字，与 b10Sample 逐字节对照；经离线设备走运行时与驱动建计算管线的同一对
# 函数编出 v10 二进制。只编 PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_b10',
    executable(
      'panvk_video_b10_test',
      files('panvk_video_b10_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost'],
  )
endif

# AV1 换算的纯函数单测（panvk_video_av1.c 的 panvk_video_av1_translate 与
# panvk_video_av1_resources_differ）。输入取 vcodec_av1_vectors_data.h 的三段
# （66×66 8 位、640×360 10 位、352×288 10 位胶片颗粒）的每个提交帧：单测把每帧的
# DXVA 结构反填成 StdVideo（活跃序列头与图像信息的七个子结构、参考名槽号、tile 信息
# 与 tile 偏移），经换算函数换回后逐字段核对（StatusReportFeedbackNumber、
# showable_frame、frame_refs 的 Index 与 RefFrameMapTextureIndex 的等价关系列为
# 例外）；另覆盖 tile 1/2/128/129、胶片颗粒开关与逐项、关键帧/仅帧内/切换帧、
# primary_ref_frame 0/6/7、超分辨率、序列头两路（参数集对象与内联参数），以及各类
# 拒绝。视频代码只在 Windows 编，只编 PAN_ARCH=10 一份，只在 Windows x64 host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_av1',
    executable(
      'panvk_video_av1_test',
      files('panvk_video_av1_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [
        idep_panvk_offline_v10,
        idep_rkvcodec.partial_dependency(includes : true, compile_args : true),
      ],
    ),
    suite : ['panfrost'],
  )
endif

# 视频编码的门槛与能力单测（panvk_video_enc_rules.h）：开发板实测的节点映射与 0xE08
# 读数、编码两个开关（VideoEncodeH264、VideoEncodeHevc）各态、就绪位与 RK_VK_VIDEO
# 的判定、两种格式收的五个 profile 与十三种不受理输入的错误码、能力数值（参考脚本
# 第 2、3 节的尺寸界、级别、各掩码与 stdSyntaxFlags 的每一位）与质量级别属性、解码
# profile 不被编码规则受理。只喂纯判定，不建设备；链运行时（profile 组合的约束）与
# 编码库的常量头。视频代码只在 Windows 编，只编 PAN_ARCH=10 一份，只在 Windows x64
# host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_rules',
    executable(
      'panvk_video_enc_rules_test',
      files('panvk_video_enc_rules_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
      dependencies : [idep_rkvenc, idep_vulkan_runtime, vulkan_runtime_deps],
    ),
    suite : ['panfrost'],
  )
endif

# 视频编码的物理设备一侧单测（panvk_video_physical.c 的编码部分与
# panvk_physical_device.c 的编码队列族属性、三个视频查询入口）：编码报告集按开发板
# 实测的节点映射、0xE08 与两个编码开关各态（就绪位全 0、只有 H.264、两个都就绪），
# 编解码操作位、两种格式的能力数值与按 profile 收窄的 H.264 stdSyntaxFlags（66、77、
# 100 各一次）、缺两个输出结构与不受理 profile 的错误码、视频格式列表（空列表、一项、
# H.264 与 H.265 两项的 SRC 与 DPB、编码与解码各一项的 SRC|DECODE_DST、DPB 带别的
# 用途、编码 DST）、格式条目的建图像位与用途、质量级别 0 与 1 与缺结构、离线设备上的
# 扩展与族（编码两位不置时与起点相同，另手工喂一张报出编码族的表核族 2 的属性）与
# 三个编码查询入口。视频代码只在 Windows 编，只编 PAN_ARCH=10 一份，只在 Windows x64
# host 上跑。
if with_tests and host_machine.system() == 'windows' and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_video_enc_physical',
    executable(
      'panvk_video_enc_physical_test',
      files('panvk_video_enc_physical_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10, idep_rkvenc],
    ),
    suite : ['panfrost'],
  )
endif

# 重心坐标与按顶点输入的绘制选路（panvk_bary_route.h）的纯函数单测：
# 片元段读不读这两类输入、有没有应用几何着色器、有没有细分、多边形模式是不是
# FILL 四种标志的组合逐个核对返回值。只判标志，不依赖 PAN_ARCH 与设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_bary_route',
    executable(
      'panvk_bary_route_test',
      files('panvk_bary_route_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# tiler OOM 异常处理程序（增量渲染）的单测。用驱动的函数在主机内存里生成
# 处理程序，命令流求值器逐条执行：三十二个变体都放得进一格；开发板的无附件
# 256 层通道（32 个平铺器描述符）在首次与第二次处理时，片元作业只经由已分块的
# 描述符读图元，未分块的层按 Tiler 为 0 画，每层用本轮增量渲染描述符数组里自己的
# 那一份；稀疏的多视图掩码下按启用的视图个数走；读写基址不带指针标记；改过的
# 寄存器复原；三种交接次序（缺省 b、上游的 a、修复之前的 old，ISS-VK-CMD-GFX-T560）
# 各跑一遍，b 每次交还块之前描述符已清零并依次等存储、失效缓存，old 与改前
# 逐条相同（panvk_tiler_oom_golden.h）。链接驱动的目标
# 文件（idep_panvk_offline_v10）。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_tiler_oom',
    executable(
      'panvk_tiler_oom_test',
      files('panvk_tiler_oom_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent],
      dependencies : [idep_panvk_offline_v10],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# RKVKTRACE 开关判定纯函数（panvk_trace_policy.h 的
# panvk_trace_switch_on，panvk_instance.c 的 panvk_trace_on 用它在每次调用时
# 判一次环境变量）的主机单测——不设、空串与恰好 "0" 不写，"1" 写；另补"形似 0
# 而不是 0"的一组，确认只有恰好 "0" 关。只含纯计算的头文件，不建设备、不写
# 日志，只在 x64 host 运行。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_trace_switch',
    executable(
      'panvk_trace_switch_test',
      files('panvk_trace_switch_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif

# 加速结构顶点缓冲格式特性位的主机单测——经离线设备调用
# panvk_GetPhysicalDeviceFormatProperties2，核对 KHR_acceleration_structure 报出
# 时 15 种顶点格式均报 ACCELERATION_STRUCTURE_VERTEX_BUFFER_BIT_KHR、
# R32G32B32_UINT 与 R8G8B8A8_SRGB 不报，关闭扩展（以及 --rk-vk-rt-off 设
# RK_VK_RT=0）时均不报。只编 PAN_ARCH=10 一份，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  panvk_as_vtx_format_test_exe = executable(
    'panvk_as_vtx_format_test',
    files('panvk_as_vtx_format_test.c'),
    c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
    gnu_symbol_visibility : 'hidden',
    include_directories : [inc_panvk_parent],
    dependencies : [idep_panvk_offline_v10],
  )
  test(
    'panvk_as_vtx_format',
    panvk_as_vtx_format_test_exe,
    suite : ['panfrost', 'panvk'],
  )
  test(
    'panvk_as_vtx_format_rt_off',
    panvk_as_vtx_format_test_exe,
    args : ['--rk-vk-rt-off'],
    suite : ['panfrost', 'panvk'],
  )
endif

# poly heap 描述符单元的分发与清零（csf/panvk_poly_heap.h）的主机单测——按
# "首次用到 heap、force 的每次绘制、已用过的绘制"×"主命令缓冲、次级命令缓冲"八种组合
# 核对要不要分单元、在哪儿清零；再按驱动的两项状态走一遍"次级里一笔直接绘制 → 主命令
# 缓冲执行它"，核对次级留下单元、主命令缓冲按它清零、结束录制不报内存不足（开发板上
# dEQP-VK.transform_feedback.primitives_generated_query.concurrent.pgq_secondary_cmd_buffers
# 的 .draw 40 条就是这里报的 VK_ERROR_OUT_OF_DEVICE_MEMORY）；单元真分不到时仍然报
# 内存不足。只喂纯计算，不建设备、不发命令，只在 x64 host 跑。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'panvk_poly_heap',
    executable(
      'panvk_poly_heap_test',
      files('panvk_poly_heap_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args, '-DPAN_ARCH=10'],
      gnu_symbol_visibility : 'hidden',
      include_directories : [inc_panvk_parent, inc_include, inc_src, inc_panfrost],
    ),
    suite : ['panfrost', 'panvk'],
  )
endif
