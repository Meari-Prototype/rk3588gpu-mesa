# Copyright © 2017 Intel Corporation
# Copyright © 2018 Alyssa Rosenzweig
# SPDX-License-Identifier: MIT

files_panfrost = files(
  'driinfo_panfrost.h',
  'pan_mod_conv_cso.c',
  'pan_bo.c',
  'pan_device.c',
  'pan_disk_cache.c',
  'pan_fb_size.h',
  'pan_fence.c',
  'pan_helpers.c',
  'pan_device_id.h',
  'pan_public.h',
  'pan_screen.c',
  'pan_screen.h',
  'pan_subgroup_caps.h',
  'pan_nir_lower_num_subgroups.h', # 子组数按工作组大小换算的降级，pan_nir_lower_num_subgroups_test 与驱动共用
  'pan_resource.c',
  'pan_resource.h',
  'pan_resource_ext_mem_win32.h',
  'pan_tex2d_from_buf.h', # 视图类别与缓冲上二维图像的布局换算，pan_tex2d_from_buf_test 与驱动共用
  'pan_txs_table.h', # 采样视图的尺寸格、采样数格与相对下标查询表的填法，pan_txs_table_test 与驱动共用
   'pan_context.c',
   'pan_wddm_video.c', # 视频提交前段的 panfrost 私有取数入口（仅 _WIN32 有实现）
   'pan_blend_cso.c',
  'pan_blit.c',
  'pan_job.c',
  'pan_shader.c',
  'pan_gs.c',
  'pan_gs.h',
  'pan_polygon_mode_gs.c', # 线框填充的多边形模式几何着色器（生成 NIR）
  'pan_sidefx.h',
  'pan_tess.c',      # 外壳与域两个阶段的钩子
  'pan_tess.h',
  'pan_tess_caps.h', # 能力判定与边界的纯逻辑，pan_tess_caps_test 与驱动共用
  'pan_tess_params.h', # 细分器参数换算的纯逻辑，pan_tess_params_test 与驱动共用
  'pan_tess_plan.h', # 每笔补丁绘制的计划的纯逻辑，pan_tess_plan_test 与驱动共用
  'pan_tess_chain.h', # 顶点与外壳两段参数填法的纯逻辑，pan_tess_chain_test 与驱动共用
  'pan_tess_cull.h', # 画面全被剪掉时的跳过判据的纯逻辑，pan_tess_cull_test 与驱动共用
  'pan_tess_stats.h', # 管线统计计数缓冲的布局、写哪几格与换算的纯逻辑，pan_tess_stats_test 与驱动共用
  'pan_so_stats.h', # 流输出统计与 DrawAuto 顶点数的纯逻辑，pan_so_stats_test 与驱动共用
  'pan_shader_bind.h', # 删 CSO 前的绑定判定，pan_shader_forget_test 与驱动共用
  'pan_bo_sync.h', # BO 的每上下文访问记录与等待判定，pan_bo_sync_test 与驱动共用
  'pan_resource_access.h', # 映射路径、暂存布局与 GPU 拷贝的判定，pan_resource_access_test 与驱动共用
  'pan_resource_layout.h', # 层距、偏移与平铺资源布局核对，pan_resource_layout_test 与驱动共用
  'pan_clear_layers.h', # 清除入口的层分段，pan_csf_layers_test 与驱动共用
  'pan_fence_sem.h', # 二值信号量的信号点与等待点，pan_fence_sem_test 与驱动共用
  'pan_fence_life.h', # 快照同步对象的生存期与上下文保留表，pan_fence_life_test 与驱动共用
  'pan_sync_account.h', # 跨进程同步在等待或信号失败时的记账，pan_sync_account_test 与驱动共用
  'pan_server_wait.h', # 排进上下文的服务器等待的纯逻辑表，pan_server_wait_test 与驱动共用
  'pan_csf_lost_plan.h', # 组故障之后重建还是按设备丢失上报的判定，pan_csf_lost_plan_test 与驱动共用
  'pan_launch_guard.h', # 计算派发取批之后的判定，pan_launch_guard_test 与驱动共用
  'pan_push_const.h', # 推送常量从真缓冲取数的绑定范围，pan_push_const_test 与驱动共用
  'pan_index_range.h', # 索引缓冲在一次绘制里可读的范围，pan_index_range_test 与驱动共用
  'pan_vb_range.h', # 顶点缓冲描述符可取的字节数，pan_vb_range_test 与驱动共用
  'pan_viewport_array.h', # 多视口的槽位与硬件裁剪框、深度并集的纯逻辑，pan_viewport_array_test 与驱动共用
  'pan_ir_fbd.h',    # 增量渲染备用帧缓冲描述符的指针，pan_ir_fbd_test 与驱动共用
  'pan_depth_bias.h', # 深度偏移按图元开关的纯逻辑，pan_depth_bias_test 与驱动共用
  'pan_gpu_va_only.h', # 平铺资源的视图地址与批次跟踪判定，pan_gpu_va_only_test 与驱动共用
  'pan_batch_timing.h', # 批次切换的分类计时与最大段判定，pan_batch_timing_test 与驱动共用
  'pan_timebase.h', # GPU 计数器换纳秒的纯逻辑，pan_timebase_test 与驱动共用
  'pan_mempool.c',
  'pan_mempool.h',
  'pan_nir_remove_fragcolor_stores.c',
  'pan_nir_lower_pls.c',
  'pan_nir_lower_sysvals.c',
  'pan_nir_lower_res_indices.c',
  'pan_nir_lower_constant_data.c',
)

# rk3588gpu-win：WDDM 档专用的源文件，只在 with_panthor_win 时编入，文件里不写平台条件。pan_bo.c、
# pan_resource.c 里文件作用域的 _WIN32 代码与收成一行调用的钩子在这几个文件（pan_resource.c 的让出收回
# 单独一个，免得它把导入辅助卷进 gallium 的调用环）；其余钩子仍在原文件的 _WIN32 里。pan_csf_wddm.c
# 按架构编，在下面的 foreach 里。
if with_panthor_win
  files_panfrost += files('pan_bo_wddm.c', 'pan_bo_wddm.h', 'pan_resource_wddm.c', 'pan_resource_wddm.h', 'pan_resource_wddm_offer.c', 'pan_csf_wddm.h')
endif

panfrost_includes = [
  inc_gallium,
  inc_gallium_aux,
  inc_include,
  inc_src,
  inc_panfrost,
]

compile_args_panfrost = [
  '-DGALLIUM_PANFROST',
  '-Wno-pointer-arith'
]

# Windows 上只构建 CSF 架构（v10/12/13）：JM 路径（v4~9，pan_jm.c）在 WDDM 下不会执行，
# 其中的 drmIoctl / drmSyncobj* 调用在链接时无法解析。其它平台构建全部架构。
if get_option('panfrost-v10-only')
  compile_args_panfrost += '-DPAN_V10_ONLY=1'
  panfrost_versions = ['10']
elif host_machine.system() == 'windows'
  panfrost_versions = ['10', '12', '13']
else
  panfrost_versions = ['4', '5', '6', '7', '9', '10', '12', '13']
endif
libpanfrost_versions = []

foreach ver : panfrost_versions
  files_panfrost_vx = [
    'pan_cmdstream.c',
    'pan_cmdstream_gs.c',   # rk3588gpu-win：pan_cmdstream.c 的几何着色器一路（拆分方案 v2 #24）
    'pan_cmdstream_tess.c', # rk3588gpu-win：pan_cmdstream.c 的补丁拓扑（细分）一路
    'pan_blend_cso.c',
    'pan_fb_preload.c',
    'pan_precomp.c',
    pan_packers,
  ]
  if ver in ['4', '5', '6', '7', '9']
    files_panfrost_vx += ['pan_jm.c']
  elif ver in ['10', '12', '13']
    files_panfrost_vx += ['pan_csf.c']
    # rk3588gpu-win：pan_csf.c 里文件作用域的 _WIN32 代码，与 pan_csf.c 同样按架构编（导出名经 GENX 带后缀）
    if with_panthor_win
      files_panfrost_vx += ['pan_csf_wddm.c']
    endif
  endif
  libpanfrost_versions += static_library(
    'panfrost-v' + ver, files_panfrost_vx,
    include_directories : panfrost_includes,
    c_args : ['-DPAN_ARCH=' + ver],
    gnu_symbol_visibility : 'hidden',
    dependencies : [idep_pan_packers, idep_nir, dep_libdrm, idep_mesautil, idep_libpan_per_arch[ver]],
)
endforeach

# pan_screen.c 与 pan_disk_cache.c 包含生成的 git_sha1.h：sha1_h 列进源文件，ninja 才会先生成它
#（与 panvk 的 libpanvk_files 同一写法）。只列在 include 里时，新构建目录按目标增量编译会找不到这个头。
libpanfrost = static_library(
  'panfrost',
  [files_panfrost, sha1_h],
  dependencies: [
    dep_thread,
    dep_libdrm,
    idep_mesautil,
    idep_nir,
    idep_pan_packers
  ],
  include_directories : panfrost_includes,
  c_args : [c_msvc_compat_args, compile_args_panfrost],
  gnu_symbol_visibility : 'hidden',
  link_with: [libpanfrost_versions],
)

# BO 缓存取出与过期淘汰判定的 PC 单测。判定本身是 pan_bo.h 的
# 纯函数，pan_bo.c 的遍历与这个测试调用同一份；只 x64 host（arm64 要 exe wrapper，
# meson test 不运行）。注册方式照 src/panfrost/lib/kmod/meson.build。
if with_tests and host_machine.cpu_family() == 'x86_64'
  test(
    'pan_bo_cache',
    executable(
      'pan_bo_cache_test',
      files('pan_bo_cache_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil, idep_pan_packers],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # BO 的每上下文访问记录（pan_bo_sync.h）：记录、去掉已完成项、CPU 与 GPU 两侧
  # 要等的点，以及驱动循环一层（CPU 等待、记访问、GPU 等待集合与分批）。pan_bo.c
  # 的 panfrost_bo_wait、pan_bo_wddm.c 的 panfrost_bo_note_access、panfrost_bo_collect_gpu_waits 与
  # pan_csf_wddm.c 的 csf_submit_gpu_wait 调用同一份；假栅栏的输入取开发板 Math 组的读数。
  # 只用到标准头。注册方式同上一条。
  test(
    'pan_bo_sync',
    executable(
      'pan_bo_sync_test',
      files('pan_bo_sync_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 资源的映射路径、暂存纹理的布局与 GPU 拷贝的视图格式、缓冲拷贝单元
  # （pan_resource_access.h）。判定与 pan_resource.c 共用一份；格式判定用
  # u_format，要链 mesautil。注册方式同上一条。
  test(
    'pan_resource_access',
    executable(
      'pan_resource_access_test',
      files('pan_resource_access_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 层距、(level, layer) 的偏移、平铺资源布局的逐级核对与块拷贝的按块寻址
  # （pan_resource_layout.h）。判定与 pan_resource.c 的 panfrost_resource_get_param、
  # panfrost_copy_blocks_gpu 与 pan_resource_wddm.c 的 panfrost_resource_create_gpu_va 共用一份；按块寻址
  # 与 pan_tiling.c 的软件平铺逐块核对，要链 libpanfrost_shared 与 mesautil。注册
  # 方式同上一条。
  test(
    'pan_resource_layout',
    executable(
      'pan_resource_layout_test',
      files('pan_resource_layout_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
      link_with : [libpanfrost_shared],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 一次提交的等待判定（完成 / 未完成 / 设备丢失）。判定是
  # pan_fence_wait.h 的纯函数，pan_fence.c 的 panfrost_fence_finish 用同一份。
  # 输入取开发板 Math 组的日志值；把 -ENODEV 与 point==0 一律当完成的判法
  # 在其中几组上会误判为完成，测试把这几组逐条列出来。
  test(
    'pan_fence_wait',
    executable(
      'pan_fence_wait_test',
      files('pan_fence_wait_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 推送常量从真缓冲取数时的绑定范围：窗口外（含缓冲末尾之外）的字按 0 推送。
  # 判定是 pan_push_const.h 的纯函数，pan_cmdstream.c 的 panfrost_emit_const_buf
  # 调用它们；注册方式同上一条。
  test(
    'pan_push_const',
    executable(
      'pan_push_const_test',
      files('pan_push_const_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 索引缓冲在一次绘制里可读的范围（越过缓冲末尾的索引读成 0）。判定是
  # pan_index_range.h 的纯函数，pan_csf.c 的直接绘制、pan_cmdstream.c 的间接绘制、
  # pan_gs.c 与 pan_tess.c 的取索引、pan_helpers.c 的 CPU 最小最大值调用同一份；
  # 注册方式同上一条。
  test(
    'pan_index_range',
    executable(
      'pan_index_range_test',
      files('pan_index_range_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 顶点缓冲描述符可取字节数的夹法（绑定的偏移可以比资源本身还大）。判定是
  # pan_vb_range.h 的纯函数，pan_cmdstream.c 的 panfrost_emit_vertex_buffers 与
  # 属性描述符那一段调用同一份；注册方式同上一条。
  test(
    'pan_vb_range',
    executable(
      'pan_vb_range_test',
      files('pan_vb_range_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # OpenCL 二值信号量的信号点与等待点。判定是 pan_fence_sem.h 的纯函数，
  # pan_context.c 的 fence_server_signal 与 fence_server_sync 用同一份。测试用一个
  # 上下文队列模型重放 CTS cl_khr_semaphore 各子测试的序列，等待点在
  # semaphores_reuse 上停在开发板挂住的同一处。注册方式同上一条。
  test(
    'pan_fence_sem',
    executable(
      'pan_fence_sem_test',
      files('pan_fence_sem_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 快照同步对象的生存期：信号量与按 NT 句柄导入的栅栏的本地句柄在最后一个引用放掉时
  # 关掉，排进上下文的 GPU 等待与信号执行完之前上下文持住快照。判定是 pan_fence_life.h
  # 的纯函数，pan_fence.c 的 panfrost_fence_reference、panfrost_create_fence_win32 与
  # 上下文的保留表用同一份。测试按假的同步对象表与上下文模型逐组断言；引用
  # 归零只放持有者、导入时引用计数为 2、饱和拒绝时不关句柄的写法在其中几组上违反条件。
  # 注册方式同上一条。
  test(
    'pan_fence_life',
    executable(
      'pan_fence_life_test',
      files('pan_fence_life_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # fence_server_sync、fence_server_signal 与提交收尾在 GPU 等待或信号失败时的记账。
  # 判定是 pan_sync_account.h 的纯函数，pan_context.c 的两个函数与 pan_csf_wddm.c 的
  # csf_wddm_submit_finish 用同一份。测试按一个栅栏与上下文队列的小模型逐组断言：等待
  # 之前入队的命令不被扣在等待之后、饱和与排等待失败记上下文失败、信号失败时等待方不
  # 挂住、提交成功而信号失败时本批的 BO 仍记上本批的完成点且这个点会到；旧写法的记账
  # 在其中几组上违反这些条件，测试把它们逐条列出来。注册方式同
  # 上一条。
  test(
    'pan_sync_account',
    executable(
      'pan_sync_account_test',
      files('pan_sync_account_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # fence_server_sync 排进 GPU 的等待只挡本上下文后面的提交，CPU 路径的命令（填充
  # 的 CPU 写、读写映射）不经过它们：映射入口在 CPU 上等还没到点的等待。判定是
  # pan_server_wait.h 的纯函数，pan_fence.c 的 panfrost_server_wait_record 与
  # pan_resource.c 的 panfrost_ptr_map 用同一份。测试按开发板 extsema 实测的序列
  # （等 5 之后的 CPU 填充在 D3D11 信号 5 之前就报完成的那次故障）与判映射要不要等、
  # 会阻塞的各组断言；没有这张表时，映射不等排进 GPU 的等待。注册方式同上一条。
  test(
    'pan_server_wait',
    executable(
      'pan_server_wait_test',
      files('pan_server_wait_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 组故障之后的处置计划（pan_csf_lost_plan.h）：系统把 D3DKMT 设备置成错误态时
  # 重建建不进去，按设备丢失上报、不重建；设备完好时重建（Linux panthor 与硬件
  # 调度路径共有的语义）。判定是 pan_csf_lost_plan.h 的纯函数，pan_csf.c 的
  # csf_check_ctx_state_and_reinit 用同一份。测试逐行锁判定次序：开发板
  # cl-groupfault 实测的一行（组致命故障、VM 可用、设备已置错）走按设备置错上报；
  # 不问设备状态一律重建，在这一行上违反。注册方式同上一条。
  test(
    'pan_csf_lost_plan',
    executable(
      'pan_csf_lost_plan_test',
      files('pan_csf_lost_plan_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 计算派发取批之后的判定（pan_launch_guard.h）：上下文重建失败后建批返回空
  # 指针，派发不能以空批次登记资源。判定与 panfrost_launch_grid 共用一份；输入
  # 取开发板 Math 组的组号、上下文等待点与重建失败后的状态。注册方式同上一条。
  test(
    'pan_launch_guard',
    executable(
      'pan_launch_guard_test',
      files('pan_launch_guard_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 删除着色器 CSO 前的绑定判定（pan_shader_bind.h），
  # panfrost_delete_shader_state 用同一份；输入取开发板 Instancing / SkinnedMesh
  # 的崩溃现场（CSO 还绑着时被删）。注册方式同上一条。
  test(
    'pan_shader_forget',
    executable(
      'pan_shader_forget_test',
      files('pan_shader_forget_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 设备 UUID、LUID 与驱动 UUID 的拼法。三个拼法都是 pan_device_id.h
  # 的纯函数，pan_screen.c 的回调逐个调它们；驱动 UUID 的串与取法在
  # src/panfrost/lib/pan_driver_uuid.h（与 panvk 的 driverUUID 共用一份，包含它
  # 要 inc_panfrost 与 inc_src，这两个都在 panfrost_includes 里）。注册方式同上一条。
  test(
    'pan_device_id',
    executable(
      'pan_device_id_test',
      files('pan_device_id_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 子组能力的取值。取值是 pan_subgroup_caps.h 的纯函数，pan_screen.c
  # 用它填子组宽、最大子组数、支持的阶段与运算；注册方式同 pan_device_id。
  test(
    'pan_subgroup_caps',
    executable(
      'pan_subgroup_caps_test',
      files('pan_subgroup_caps_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 按共享句柄导入 D3D 共享分配的判定。判定是
  # pan_resource_ext_mem_win32.h 的纯函数，panfrost_resource_from_handle 用它判
  # 缓冲、线性二维纹理、没有表面描述的 GL 分配，以及头部无效、描述块带 VK_EXPORT
  # 的分配（本驱动导出的那一类）能不能导入。没有表面描述的一路与描述块还原路都要
  # 按两个前端共用的布局函数算需要的字节数，所以链 libpanfrost_dep（注册方式同
  # pan_subgroup_caps）。
  test(
    'pan_resource_ext_mem_win32',
    executable(
      'pan_resource_ext_mem_win32_test',
      files('pan_resource_ext_mem_win32_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      include_directories : panfrost_includes,
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 资源映射失败时的原因行：原因分类、同一原因仅写第一次、行的格式。三者都是
  # pan_resource_map_fail.h 的纯函数，panfrost_ptr_map 失败时的清理调用它们；
  # 注册方式同 pan_subgroup_caps。
  test(
    'pan_resource_map_fail',
    executable(
      'pan_resource_map_fail_test',
      files('pan_resource_map_fail_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 视图类别与"二维图像建在缓冲上"的布局换算：pan_tex2d_from_buf.h 的纯函数，
  # 发射采样视图、图像描述符与取大小的系统值时调它们；注册方式同
  # pan_subgroup_caps。
  test(
    'pan_tex2d_from_buf',
    executable(
      'pan_tex2d_from_buf_test',
      files('pan_tex2d_from_buf_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 写外部内存的顶点阶段的绘制选路：pan_sidefx.h 的纯函数，panfrost_draw_vbo 每次
  # 绘制调它。八种输入组合逐个核；注册方式同 pan_subgroup_caps。
  test(
    'pan_sidefx',
    executable(
      'pan_sidefx_test',
      files('pan_sidefx_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 图像槽掩码与描述符表长度：pan_image_slots.h 的纯函数。绑定与发射调用同一份。
  # 取值 0、31、32、63、64，另加开发板上 uav64_cs / uav64_om / uav64_counter 的槽集合。
  test(
    'pan_image_slots',
    executable(
      'pan_image_slots_test',
      files('pan_image_slots_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 强制采样数大于 1 且绑了颜色渲染目标时加宽覆盖掩码：pan_fs_coverage.h 的纯函数。
  # 取值 0、1、2、4、8、16、17、0xFFFFFFFF，另加开发板上 tir_cov（有渲染目标）与
  # uavonly_fsc（无附件）的取值。
  test(
    'pan_fs_coverage',
    executable(
      'pan_fs_coverage_test',
      files('pan_fs_coverage_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 帧缓冲的尺寸下限与绘制范围：宽或高为 0 时描述符按 1×1、范围收成 [0, 1)。
  # 判定是 pan_fb_size.h 的纯函数，panfrost_batch_to_fb_info、csf_emit_tiler_desc
  # 与 panfrost_emit_viewport 调用它们；注册方式同上。
  test(
    'pan_fb_size',
    executable(
      'pan_fb_size_test',
      files('pan_fb_size_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 多视口的槽位、按号取值与硬件裁剪框、深度夹取的并集。判定是 pan_viewport_array.h
  # 的纯函数，pan_context.c 的 set 入口与 pan_cmdstream.c 的 panfrost_emit_viewport
  # 调用它们；单视口时并集逐值不变。注册方式同 pan_fb_size。
  test(
    'pan_viewport_array',
    executable(
      'pan_viewport_array_test',
      files('pan_viewport_array_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 分层渲染两段命令流循环（pan_csf_layers.h）的单测：用 cs_builder 按 v10 发出
  # 循环，再用一个小解释器逐条执行，核每条 RUN_IDVS 发出时 staging 寄存器的值、
  # TILER_CTX 的走法与片元作业末尾的交还次数。注册方式同 pan_viewport_array，
  # 另按 v10 定义 PAN_ARCH 并依赖 genxml 的打包头。
  test(
    'pan_csf_layers',
    executable(
      'pan_csf_layers_test',
      files('pan_csf_layers_test.c'),
      c_args : ['-DPAN_ARCH=10'],
      include_directories : panfrost_includes,
      dependencies : [idep_pan_packers, idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 外壳与域两个阶段的能力判定与边界（开关、每补丁控制点数、声明的
  # 拓扑 / 域、与 asahi 对照的取值）。判定是 pan_tess_caps.h 的纯函数，pan_screen.c
  # 的能力位与 pan_tess.c 的建状态、set_patch_vertices 调的是同一份；注册方式同上一条。
  test(
    'pan_tess_caps',
    executable(
      'pan_tess_caps_test',
      files('pan_tess_caps_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 外壳与域两个阶段 poly 内部指令的落法单测。两个阶段按驱动同序走
  # poly 改写与驱动侧降低（panfrost_nir_lower_poly_intrinsics +
  # panfrost_nir_lower_sysvals），逐层核剩下的 *_poly 指令名与 sysval 映射；
  # pan_nir_lower_sysvals.c 直接编进测试，poly 的改写链 libpoly_nir，编译器选项
  # 来自 libpanfrost_compiler。注册方式同 pan_tess_caps（默认档由
  # src/gallium/drivers/panfrost/hosttest/meson.build 注册，用 not with_gallium_panfrost 避免撞名）。
  test(
    'pan_tess_poly',
    executable(
      'pan_tess_poly_test',
      files('pan_tess_poly_test.c', 'pan_nir_lower_sysvals.c'),
      include_directories : panfrost_includes,
      link_with : [libpanfrost_compiler, libpoly_nir],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 外壳编成计算程序的单测。走驱动侧编译入口的 NIR 一侧
  #（pan_tess.h 的 panfrost_tcs_compile_nir），核阶段与工作组宽度（= 声明的输出
  # 控制点数）、输出布局与因子槽落点（与 hull/design.md 的"整链"一节逐项对照），
  # 末段照 panfrost_shader_compile 对计算程序的次序编过 v10。poly 的改写链
  # libpoly_nir；pan_nir_lower_sysvals.c 与 pan_nir_lower_res_indices.c 直接编进
  # 测试（编译器与 pre/postprocess 来自 libpanfrost_compiler）。注册方式同
  # pan_tess_poly（默认档由 src/gallium/drivers/panfrost/hosttest/meson.build 注册）。
  test(
    'pan_tess_compile',
    executable(
      'pan_tess_compile_test',
      files('pan_tess_compile_test.c', 'pan_nir_lower_sysvals.c',
            'pan_nir_lower_res_indices.c', 'pan_polygon_mode_gs.c'),
      include_directories : panfrost_includes,
      link_with : [libpanfrost_compiler, libpoly_nir],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 子组数降级的单测。降级是 pan_nir_lower_num_subgroups.h 的内联函数，
  # panfrost_shader_compile 对计算程序在进编译器之前调它；工作组大小可变与固定两种
  # 内核各核一遍，再照驱动的次序把可变内核编过 v10。链法与注册方式同
  # pan_tess_compile（默认档由 src/gallium/drivers/panfrost/hosttest/meson.build 注册）。
  test(
    'pan_nir_lower_num_subgroups',
    executable(
      'pan_nir_lower_num_subgroups_test',
      files('pan_nir_lower_num_subgroups_test.c', 'pan_nir_lower_sysvals.c',
            'pan_nir_lower_res_indices.c'),
      include_directories : panfrost_includes,
      link_with : [libpanfrost_compiler, libpoly_nir],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 采样视图的尺寸格、采样数格与相对下标查询表的填法：pan_txs_table.h 的纯函数，
  # pan_cmdstream.c 上传这三类系统值时调同一组函数。逐类视图核值、未绑定与
  # 分配不到表时的取值；取值用到 util 的格式表，要链 mesautil。
  test(
    'pan_txs_table',
    executable(
      'pan_txs_table_test',
      files('pan_txs_table_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil, idep_nir_headers],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 尺寸与采样数查询的系统值降低：常量下标落单格系统值，相对下标读逐槽表，
  # 再把带两种查询的计算程序编过 v10。链法同 pan_nir_lower_num_subgroups。
  test(
    'pan_nir_lower_sysvals',
    executable(
      'pan_nir_lower_sysvals_test',
      files('pan_nir_lower_sysvals_test.c', 'pan_nir_lower_sysvals.c',
            'pan_nir_lower_res_indices.c'),
      include_directories : panfrost_includes,
      link_with : [libpanfrost_compiler, libpoly_nir],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 着色器常量数据：按动态下标读的大常量表挪进常量数据、读改到
  # PAN_UBO_CONSTANT_DATA，编过 v10 后不用线程栈，常量数据接在程序后面。链法同
  # pan_nir_lower_sysvals。
  test(
    'pan_nir_lower_constant_data',
    executable(
      'pan_nir_lower_constant_data_test',
      files('pan_nir_lower_constant_data_test.c',
            'pan_nir_lower_constant_data.c', 'pan_nir_lower_sysvals.c',
            'pan_nir_lower_res_indices.c'),
      include_directories : panfrost_includes,
      link_with : [libpanfrost_compiler, libpoly_nir],
      dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 细分器参数换算的单测。换算是 pan_tess_params.h 的纯函数，驱动与单测共用；CPU
  # 参照是 gallium 的微软参考细分器（auxiliary/tessellator），Windows 档的
  # libgallium 只在带 LLVM 时编它（auxiliary/meson.build 的 llvm 分支），这里把
  # 两份源直接编进测试目标，按开发板实测的索引数核换算结果。注册方式同
  # pan_tess_caps（默认档由 src/gallium/drivers/panfrost/hosttest/meson.build 注册）。
  test(
    'pan_tess_params',
    executable(
      'pan_tess_params_test',
      files('pan_tess_params_test.c',
            '../../auxiliary/tessellator/tessellator.cpp',
            '../../auxiliary/tessellator/p_tessellator.cpp'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 每笔补丁绘制的计划的单测。计划是 pan_tess_plan.h 的纯函数，驱动与单测共用：
  # 由绘制的顶点数与实例数、两个控制点数与外壳的输出步长算各缓冲的字节数与三段
  # 网格。不链其它目标，只用到标准头与 util 的输出掩码位数。注册方式同
  # pan_tess_params（默认档由 src/gallium/drivers/panfrost/hosttest/meson.build 注册）。
  test(
    'pan_tess_plan',
    executable(
      'pan_tess_plan_test',
      files('pan_tess_plan_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 给域硬件变体补输出写时取驱动位置的单测。取法是
  # src/panfrost/compiler/pan_nir_poly.h 的内联函数 pan_nir_output_slot_end（与
  # PanVK 共用），只用到头文件，不链编译器库；头文件经 NIR 的头文件取类型，依赖
  # idep_nir。本档（with_gallium_panfrost）注册；注册方式同 pan_tess_plan。
  test(
    'pan_tess_vary',
    executable(
      'pan_tess_vary_test',
      files('pan_tess_vary_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_nir, idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 细分链顶点与外壳两段参数填法的单测。填法是 pan_tess_chain.h 的纯函数，驱动
  # 与单测共用：把计划与两个阶段的声明落成 poly 的 poly_vertex_params 与
  # poly_tess_params（细分器内核按固定偏移读整份，字段错一个就是开发板读错缓冲）。
  # 不链其它目标，只用到标准头、poly 的参数结构与 util 的输出掩码位数。注册方式
  # 同 pan_tess_plan（默认档由 src/gallium/drivers/panfrost/hosttest/meson.build 注册）。
  test(
    'pan_tess_chain',
    executable(
      'pan_tess_chain_test',
      files('pan_tess_chain_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 画面全被剪掉（光栅化丢弃、或这一批的视口与剪刀剪空整张帧缓冲）时的跳过判据单测。
  # 判据是 pan_tess_cull.h 的纯函数，细分接几何着色器的三遍与不带细分的几何着色器
  # 那一路共用同一份；剪空时写不写流输出决定是整笔跳过还是只丢光栅化的产物。不链
  # 其它目标，只用到标准头与 pan_fb_size.h 的尺寸换算。注册方式同 pan_fb_size
  # （默认档不在 src/gallium/drivers/panfrost/hosttest/meson.build 注册，与 pan_fb_size 一致）。
  test(
    'pan_tess_cull',
    executable(
      'pan_tess_cull_test',
      files('pan_tess_cull_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # u_blitter 内部绘制之前保存的着色器阶段单测。保存是 pan_blit_save.h 的内联函数，
  # panfrost_blitter_save 调用同一份；屏幕报告外壳与域阶段时，u_blitter 恢复绑定之前检查
  # 这两个阶段保存过。仅用 u_blitter.h 的结构与内联保存函数，不链接 u_blitter.c。注册方式
  # 同 pan_tess_cull（默认档不注册）。
  test(
    'pan_blit_save',
    executable(
      'pan_blit_save_test',
      files('pan_blit_save_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 管线统计 GPU 计数的单测。计数缓冲的布局、输入装配统计内核按路径写哪几格与查询
  # 结果的换算是 pan_tess_stats.h 的纯函数，驱动与单测共用：查询结果由开始 / 结束两份
  # 快照按字段相减（32 位按回绕算）。不链其它目标，
  # 只用到标准头。注册方式同 pan_tess_chain（默认档由
  # src/gallium/drivers/panfrost/hosttest/meson.build 注册）。
  test(
    'pan_tess_stats',
    executable(
      'pan_tess_stats_test',
      files('pan_tess_stats_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 流输出统计、溢出谓词与 DrawAuto 顶点数的换算单测。换算在 pan_so_stats.h 的纯
  # 函数里，驱动与单测共用：查询结果按流由开始 / 结束两份快照相减（GPU 侧 32 位按
  # 回绕算、CPU 侧两格只在 0 号流上加），DrawAuto 的顶点数由目标已写到的字节位置与
  # 0 号顶点缓冲的步长除出来。不链其它目标，只用到标准头。注册方式同 pan_tess_stats
  # （默认档由 src/gallium/drivers/panfrost/hosttest/meson.build 注册）。
  test(
    'pan_so_stats',
    executable(
      'pan_so_stats_test',
      files('pan_so_stats_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 批次的线程栈块与工作组共享内存块按多大建、什么时候换的单测。判定是
  # pan_batch_mem.h 的纯函数，pan_job.c 取块调这一份（细分链经 pan_csf.c 取块）；整块
  # 字节数按 libpanfrost 的同一组换算（pan_get_total_stack_size、
  # pan_calc_total_wls_size）算，测试链接 libpanfrost_dep（同 src/panfrost/vulkan 的
  # panvk_tls_layout）。注册方式同 pan_tess_cull（默认档不注册）。
  test(
    'pan_batch_mem',
    executable(
      'pan_batch_mem_test',
      files('pan_batch_mem_test.c'),
      c_args : [c_msvc_compat_args, no_override_init_args],
      include_directories : panfrost_includes,
      dependencies : [libpanfrost_dep],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 增量渲染备用帧缓冲描述符的指针（pan_ir_fbd.h）：存进 OOM 上下文 fbds[] 的值要带
  # 帧缓冲指针标记，每层都带。填法与 csf_emit_fbds 共用一份；输入取开发板 D3D11
  # Superposition 的那一类批。只用头文件，注册方式同 pan_launch_guard。
  test(
    'pan_ir_fbd',
    executable(
      'pan_ir_fbd_test',
      files('pan_ir_fbd_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 深度偏移按图元开关（pan_depth_bias.h）：三角形加偏移，线与点图元不加，前端展开的
  # 线框、点填充三角形照旧加。判定与 panfrost_emit_depth_stencil 共用一份；光栅状态按
  # D3D10/11 与 D3D9 两个前端的填法构造，偏移值取开发板 Tropics 阴影图的光栅状态。
  # 注册方式同 pan_viewport_array。
  test(
    'pan_depth_bias',
    executable(
      'pan_depth_bias_test',
      files('pan_depth_bias_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 只有 GPU 地址的资源（平铺资源，bo 为 NULL）的两条判定（pan_gpu_va_only.h）：
  # 视图与存储缓冲的地址取 plane.base，批次跟踪按"每个批次都可能用到"处理。判定与
  # pan_cmdstream.c、pan_job.c 共用一份，输入取开发板 fl11probe -tile 的块数与段长。
  # 只用到标准头。注册方式同 pan_so_stats（默认档由
  # src/gallium/drivers/panfrost/hosttest/meson.build 注册）。
  test(
    'pan_gpu_va_only',
    executable(
      'pan_gpu_va_only_test',
      files('pan_gpu_va_only_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # 批次切换的分类计时（pan_batch_timing.h）：一行里各段互不重叠，最大段取名给
  # 日志的 top 字段。判定与 pan_job.c 的计时行共用一份；输入取开发板 x64
  # HDRLighting 的绘制计时（换帧缓冲的那次绑定 6.3～7.3 ms、同一帧缓冲上接着画
  # 6～24 us）与各段可能的量级。注册方式同 pan_launch_guard。
  test(
    'pan_batch_timing',
    executable(
      'pan_batch_timing_test',
      files('pan_batch_timing_test.c'),
      include_directories : panfrost_includes,
      dependencies : [idep_mesautil],
    ),
    suite : ['panfrost', 'pan-gallium'],
  )

  # GPU 计数器换纳秒（pan_timebase.h）：D3D 的 TIMESTAMP 结果是纳秒、DISJOINT 报每秒
  # 1e9 个计数，应用按 时间戳差 / 频率 得秒数（query_timestamp 判的就是这一对）。
  # 换算本体与 pan_device.h 的 pan_gpu_time_to_ns 共用一份；判据含"先乘后除会回绕"
  # 的那一档（开发板上单次运行就能越过），输入取板上那次的频率与计数器值。
  # 只用到标准头。注册方式同 pan_launch_guard。
  test(
    'pan_timebase',
    executable(
      'pan_timebase_test',
      files('pan_timebase_test.c'),
      include_directories : panfrost_includes,
    ),
    suite : ['panfrost', 'pan-gallium'],
  )
endif

# 链上 poly 的几何着色器改写（libpoly_nir，with_poly 对 gallium panfrost 打开）。
# pan_gs.c 调用它（poly_nir_lower_gs 等），目标文件随之进最终 DLL。
driver_panfrost = declare_dependency(
  compile_args : compile_args_panfrost,
  link_with : [libpanfrost, libpanfrostwinsys, libpanfrost_shared, libpanfrost_compiler, libpanfrost_decode, libpanfrost_lib,
               libpoly_nir],
)
