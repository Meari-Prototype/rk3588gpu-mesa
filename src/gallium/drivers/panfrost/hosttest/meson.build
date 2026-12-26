# Copyright © 2026 Meari
# 文档：TST-HOST-MESA
# SPDX-License-Identifier: MIT

# rk3588gpu-win：gallium panfrost 的纯逻辑单测，给不处理上一级 meson.build 的档登记：
# 默认 x64 构建（PanVK 主档、-D3d12 档）的 -Dgallium-drivers= 为空，不进 src/gallium。
# 本文件由 src/meson.build 在 src/panfrost 之后进入，只在 x64 主机、开了单测且处理过
# kmod 目录的档里进。开 gallium panfrost 的档（-Tests 档、OpenCL 档）由上一级登记同名测试，
# 这里带 not with_gallium_panfrost 的各项在那些档里跳过，避免注册两次；pan_shader_cache、
# pan_gs_tess_so、pan_compute_caps 三项上一级没有登记，所以那几档不跑它们。pan_resource_offer
# 不带这个条件，任何档都登记。
#
# 套件：都在 panfrost 里，另加 pan-gallium；pan_compute_caps 与 pan_resource_offer 两项原先
# 登记在 kmod 目录，沿用 kmod 套件（tools/ci/host-ci.py 只在 -Tests 档跑 pan-gallium，
# pan_compute_caps 要在 -D3d12 档里跑）。

# rk3588gpu-win：资源级让出与收回的纯逻辑单测（pan_resource.h：资源 → BO 的
# 收集、让出顺序、优先级越界、收回结果的合并与有效标记）。只包含头文件、BO
# 级入口全是假实现，所以不链 gallium 也不链 libpankmod_lib。登记在这里而不是
# 上一级的 meson.build：默认 x64 档不进上一级（见本文件开头）。
test('pan_resource_offer',
  executable(
    'pan_resource_offer_test',
    files('../pan_resource_offer_test.c'),
    include_directories : [
      inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
      include_directories('..'),
    ],
    dependencies : [idep_nir],
  ),
  suite : ['panfrost', 'kmod'],
)

# rk3588gpu-win：BO 缓存取出/淘汰判定的单测（源在 gallium/drivers/panfrost）。
# 默认 x64 构建的 -Dgallium-drivers= 为空，不会进 gallium/drivers/panfrost 的
# meson.build，所以默认构建在这里注册；开 gallium panfrost 的构建由那个目录
# 注册，用 not with_gallium_panfrost 避免同名测试注册两次。
if not with_gallium_panfrost
  test('pan_bo_cache',
    executable(
      'pan_bo_cache_test',
      files('../pan_bo_cache_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
      files('../pan_fence_wait_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('..'),
      ],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )
endif

# 着色器常量数据（gallium/drivers/panfrost 的 pan_nir_lower_constant_data.c）
# 按动态下标读的大常量表挪进常量数据，编过 v10 后不用线程栈。注册方式同上面的
# pan_bo_cache，链法同 src/gallium/frontends/d3d10umd/hosttest/meson.build 的
# d3d10umd_video_b10_nir。
if not with_gallium_panfrost
  test('pan_nir_lower_constant_data',
    executable(
      'pan_nir_lower_constant_data_test',
      files('../pan_nir_lower_constant_data_test.c',
            '../pan_nir_lower_constant_data.c',
            '../pan_nir_lower_sysvals.c',
            '../pan_nir_lower_res_indices.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
      files('../pan_shader_forget_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('..'),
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
      files('../pan_device_id_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('..'),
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
      files('../pan_subgroup_caps_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('..'),
      ],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )
endif

# 按共享句柄导入共享分配的判定单测（源在 gallium/drivers/panfrost 的
# pan_resource_ext_mem_win32_test.c）。默认 x64 构建
# 不进 gallium/drivers/panfrost 的 meson.build，开 gallium panfrost 的档由那个
# 目录注册；这一档的注册在 src/panfrost/lib/meson.build（测试要链 libpanfrost_dep）。

# 资源映射失败时的原因行（源在 gallium/drivers/panfrost，纯函数在
# pan_resource_map_fail.h，仅依赖标准头与 util/u_atomic.h）。注册方式同上面的
# pan_subgroup_caps：默认 x64 构建不进入 gallium/drivers/panfrost 的
# meson.build，因此在这里注册；启用 gallium panfrost 的档由那个目录注册。
if not with_gallium_panfrost
  test('pan_resource_map_fail',
    executable(
      'pan_resource_map_fail_test',
      files('../pan_resource_map_fail_test.c'),
      include_directories : [
        inc_include, inc_src,
        include_directories('..'),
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
      files('../pan_tex2d_from_buf_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium,
        include_directories('..'),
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
      files('../pan_sidefx_test.c'),
      include_directories : [
        inc_include, inc_src, inc_gallium,
        include_directories('..'),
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
      files('../pan_tess_caps_test.c'),
      include_directories : [
        inc_include, inc_src,
        include_directories('..'),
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
      files('../pan_viewport_array_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
      ],
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )
endif

# 运行时着色器缓存的键、值的序列化与钩子分发（源在 gallium/drivers/panfrost，
# 纯函数在 pan_shader_cache.h）。pan_disk_cache.c 把编译结果拆成三段交给它，
# d3d10umd 的 ShaderCache.cpp 填钩子；钩子为空时不缓存。注册方式同上一条，
# 但上一级没有登记同名测试，开 gallium panfrost 的档不跑它。
if not with_gallium_panfrost
  test('pan_shader_cache',
    executable(
      'pan_shader_cache_test',
      files('../pan_shader_cache_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
#（同 src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_present_kit_nir
# 的链法）。注册方式照上一项 pan_tess_caps：
# 开 gallium panfrost 的档由那个目录注册，用 not with_gallium_panfrost 避免撞名。
if not with_gallium_panfrost
  test('pan_tess_poly',
    executable(
      'pan_tess_poly_test',
      files('../pan_tess_poly_test.c',
            '../pan_nir_lower_sysvals.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
# pan_polygon_mode_gs.c 直接编进测试（同 src/gallium/frontends/d3d10umd/hosttest/meson.build
# 的 d3d10umd_present_kit_nir 的链法）poly 的改写链 libpoly_nir。注册方式
# 照上一项 pan_tess_poly：开 gallium panfrost 的档由那个目录注册，
# not with_gallium_panfrost 避免撞名。
if not with_gallium_panfrost
  test('pan_tess_compile',
    executable(
      'pan_tess_compile_test',
      files('../pan_tess_compile_test.c',
            '../pan_nir_lower_sysvals.c',
            '../pan_nir_lower_res_indices.c',
            '../pan_polygon_mode_gs.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
      files('../pan_nir_lower_num_subgroups_test.c',
            '../pan_nir_lower_sysvals.c',
            '../pan_nir_lower_res_indices.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
      files('../pan_tess_params_test.c',
            '../../../auxiliary/tessellator/tessellator.cpp',
            '../../../auxiliary/tessellator/p_tessellator.cpp'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
      files('../pan_tess_plan_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
      files('../pan_tess_chain_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
# pan_tess_stats：开 gallium panfrost 的档用 not with_gallium_panfrost 跳过
# （上一级没有登记同名测试，那几档不跑它）。
if not with_gallium_panfrost
  test('pan_gs_tess_so',
    executable(
      'pan_gs_tess_so_test',
      files('../pan_gs_tess_so_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
        include_directories('..'),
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
      files('../pan_tess_stats_test.c'),
      include_directories : [
        inc_include, inc_src,
        include_directories('..'),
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
      files('../pan_so_stats_test.c'),
      include_directories : [
        inc_include, inc_src,
        include_directories('..'),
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
      files('../pan_gpu_va_only_test.c'),
      include_directories : [
        inc_include, inc_src,
        include_directories('..'),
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
      files('../pan_timebase_test.c'),
      include_directories : [
        inc_include, inc_src,
        include_directories('..'),
      ],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )
endif

# rk3588gpu-win：计算工作组上限与开发板 Vulkan 驱动报值对照的纯逻辑单测
# （源在 gallium/drivers/panfrost/pan_compute_caps.h，只算三个数，不建屏、
# 不碰设备对象）。注册方式照上面的 pan_bo_cache：默认 x64 构建的
# -Dgallium-drivers= 为空，不会进 gallium/drivers/panfrost 的 meson.build，
# 所以在这里注册；开 gallium panfrost 的档用 not with_gallium_panfrost 跳过
# （上一级没有登记同名测试，那几档不跑它）。
if not with_gallium_panfrost
  test('pan_compute_caps',
    executable(
      'pan_compute_caps_test',
      files('../pan_compute_caps_test.c'),
      include_directories : [
        inc_include, inc_src, inc_panfrost,
        include_directories('..'),
      ],
    ),
    suite : ['panfrost', 'kmod'],
  )
endif
