# Copyright © 2021 Collabora Ltd.
#
# Derived from the freedreno driver which is:
# Copyright © 2017 Intel Corporation
# SPDX-License-Identifier: MIT

# 入口生成器的设备前缀：按架构各一份，另有视频的一份。
# 视频的一份只在 Windows 上加：生成的 panvk_entrypoints.[ch] 是所有架构共用的
# 目标，非 Windows 档不编视频命令缓冲，加上它只会多出一个没人用的
# panvk_video_device_entrypoints 表（弱入口在 Unix 侧解析为 0、不报未定义符号）。
# 不加上时非 Windows 档的生成结果与起点逐字节相同。
panvk_v10_only = get_option('panfrost-v10-only')
if panvk_v10_only
  panvk_entrypoint_device_prefixes = ['panvk_v10']
else
  panvk_entrypoint_device_prefixes = [
    'panvk_v6', 'panvk_v7', 'panvk_v9', 'panvk_v10', 'panvk_v12', 'panvk_v13',
  ]
endif
if host_machine.system() == 'windows'
  panvk_entrypoint_device_prefixes += ['panvk_video']
endif

panvk_entrypoints_command = [
  prog_python, '@INPUT0@', '--xml', '@INPUT1@', '--proto', '--weak',
  '--out-h', '@OUTPUT0@', '--out-c', '@OUTPUT1@', '--prefix', 'panvk',
]
foreach p : panvk_entrypoint_device_prefixes
  panvk_entrypoints_command += ['--device-prefix', p]
endforeach
panvk_entrypoints_command += ['--beta', with_vulkan_beta.to_string()]

panvk_entrypoints = custom_target(
  'panvk_entrypoints.[ch]',
  input : [vk_entrypoints_gen, vk_api_xml],
  output : ['panvk_entrypoints.h', 'panvk_entrypoints.c'],
  command : panvk_entrypoints_command,
  depend_files : vk_entrypoints_gen_depend_files,
)

panvk_tracepoints = custom_target(
  'panvk_tracepoints.[ch]',
  input: 'panvk_tracepoints.py',
  output: ['panvk_tracepoints.h',
           'panvk_tracepoints_perfetto.h',
           'panvk_tracepoints.c'],
  command: [
    prog_python, '@INPUT@',
    '--import-path', join_paths(dir_source_root, 'src/util/perf/'),
    '--utrace-hdr', '@OUTPUT0@',
    '--perfetto-hdr', '@OUTPUT1@',
    '--utrace-src', '@OUTPUT2@',
  ],
  depend_files: u_trace_py,
)

# rk3588gpu-win（D12-ADV-RT）：光线追踪 BVH 的编码与头部两份计算着色器。构建时由
# glslang 编成 encode.spv.h 与 header.spv.h，下面的 libpanvk 把 bvh_spv 列进源
# 列表只为让构建生成它们（.spv.h 不参与编译），生成的头由构建操作表包含。
# 公共运行时的 vk_bvh_include_dir、vk_bvh_includes 与 vk_glsl_shader_preamble 由
# src/vulkan/runtime/bvh/meson.build 定义，仅 with_bvh 为真时存在；本驱动的 Vulkan
# 驱动使 with_bvh 为真（见源码树顶层 meson.build 的 with_bvh）。
subdir('bvh')

libpanvk_files = files(
  'panvk_buffer.c',
  'panvk_cmd_pool.c',
  'panvk_device_memory.c',
   # VK_KHR_win32_keyed_mutex：提交时按键取得与释放导入纹理上的键控互斥。
   # 只在 Windows 档有内容，其余档编成空文件。
   'panvk_keyed_mutex.c',
  # 不透明度微图的按地址构建与拷贝入口（D3D12 前端与 VkMicromapEXT 入口
  # 共用），不依赖架构；VkMicromapEXT 的对象、属性查询与按架构的命令入口在
  # panvk_vX_micromap.c。
  'panvk_micromap.c',
  'panvk_host_copy.c',
  'panvk_image.c',
  'panvk_instance.c',
  'panvk_mempool.c',
  # 几何各段与软件 VS 的 NIR 降低不依赖架构，只放一份
  'panvk_nir_lower_poly.c',
  # 几何着色器的 I/O 降低与四段拆分，同样不依赖架构
  'panvk_nir_lower_gs.c',
  # 非对齐派发的降低（公共 BVH 构建的叶结点、莫顿码与 LBVH 着色器在入口处
  # 挡掉最后一个工作组里多出的调用者），不依赖架构
  'panvk_nir_lower_unaligned_dispatch.c',
  # 重心坐标与按顶点读的输入的槽分配与片元段降低，不依赖架构
  'panvk_nir_lower_fs_bary.c',
  # 工作组内存的降低（显式类型、32 位偏移的显式 IO、删掉已无引用的共享
  # 变量），预处理与 panvk_lower_nir 两处共用，不依赖架构
  'panvk_nir_lower_shared.c',
  # 协作矩阵的分块、类型重映射与 cmat_* 内部指令的降低，
  # 不依赖架构
  'panvk_nir_lower_cooperative_matrix.c',
  # v10 上把 cmat_muladd_pan 换成子组洗牌加标量乘加，
  # v11 起不运行
  'panvk_nir_lower_cmat_emul.c',
  # 网格着色器主段的降低（输出写进 heap、数量、组号、屏障），同样不依赖架构
  'panvk_nir_lower_mesh.c',
  # 任务着色器主段的降低（payload 写进 heap、任务组号、EmitMeshTasksEXT）
  'panvk_nir_lower_task.c',
  # 网格着色器光栅段的生成（读输出槽、写 varying 的硬件顶点着色器）
  'panvk_nir_mesh_rast.c',
  # 网格的准备内核（组数与批计划写进控制块），不依赖架构
  'panvk_nir_mesh_setup.c',
  # 软件光线遍历的结点解码、包围盒与水密三角形求交、实例进入，供光线查询
  # 降低使用
  'panvk_nir_rt.c',
  # 光线查询的降低（rq_* 换成状态变量读写与遍历调用）、
  # RK_VK_RT 开关的判定纯函数，不依赖架构
  'panvk_nir_lower_ray_queries.c',
  # 光追管线计算着色器的 NIR 第一段（按组句柄分派、系统值的降低、启动下标）与
  # 命中对象 trace_ray/execute_shader 在整条管线内联之后的降低，不依赖架构
  'panvk_nir_rt_pipeline.c',
  # 光追 NIR 的取数 helper（命令结构字段、着色器表项、实例矩阵），管线、循环调度
  # 与命中对象降低共用，不依赖架构
  'panvk_nir_rt_load.c',
  # 命中对象（SPV_EXT_shader_invocation_reorder）的降低：阶段里的记录、读取与
  # 改下标换成功能局部变量的读写
  'panvk_nir_lower_hit_objects.c',
  # 循环调度路径的切分（段号表，调用、恢复与段末返回降成
  # 暂存区栈上的操作），不依赖架构
  'panvk_nir_rt_calls.c',
  # 内部直通几何着色器的 NIR 生成与设备级缓存的键
  'panvk_passthrough_gs.c',
  # 多边形模式几何着色器的 NIR 生成与设备级缓存的键
  'panvk_polygon_mode_gs.c',
  # 裁剪与剔除距离的片元着色器一侧，NIR 降低不依赖架构，只放一份
  'panvk_clip_cull.c',
  # 多视口的视口数组，按视口号取视口变换的参数
  'panvk_viewport_array.c',
  # 采样位置表（VK_EXT_sample_locations）的换算、开关与网格上限查询
  'panvk_sample_locations.c',
  # TLS 诊断与每核实例数覆盖两个环境变量的读取
  'panvk_tls_layout.c',
  'panvk_physical_device.c',
  'panvk_priv_bo.c',
  'panvk_priv_bo_retire.c',
  'panvk_sparse.c',
  'panvk_utrace.c',
  'panvk_wsi.c',
)
libpanvk_files += [sha1_h]

panvk_deps = []
panvk_flags = []
if panvk_v10_only
  panvk_flags += '-DPAN_V10_ONLY=1'
endif

# 来宾档与 Windows 档共用主仓库的契约头 rk3588gpu_wddm.h，里面的魔数是四字符常量
# （RKG_*_PRIV_MAGIC = 'AKGR' 一类）。gcc 报 -Wmultichar（缺省打开），clang-cl 与
# MSVC 不报；三种编译器取值相同——首字符在最高字节，头里逐条 RKGPU_W_STATIC_ASSERT
# 钉住，pan_wddm_kmod.c 另有一条同样的断言。契约头是内核与用户态共用的头，不改写法，
# 来宾档在这里压掉这条告警，PanVK 的目标与本档新增的包含点都不用再逐个处理。
if with_panthor_linux_guest
  panvk_flags += '-Wno-multichar'
endif

# libpanvk 依赖公共层（src/rockchip/vcore，含解码器公共层与给 C
# 前端用的 C 外壳 vcore_c.h）。事实的读取与能力规则经它取节点映射、0xE08 的
# 信封、profile 计划与按格式的尺寸界。只在 Windows 这一档成立（idep_rkvcore 在
# src/meson.build 里按同一条件定义）。
libpanvk_extra_deps = []
if host_machine.system() == 'windows'
  # libpanvk 另链接 VEPU580 的编码写表库（src/rockchip/venc）。
  # 编码一侧的换算与执行只在这一档编，编码库的头只由 panvk_video_enc_*.c 包含。
  libpanvk_extra_deps += [idep_rkvcore, idep_rkvenc]
endif

# D3DKMT monitored fence 上的 vk_sync 时间线，D3DKMT* 链 gdi32；
# panvk_wddm_sync_glue.c = get_device_sync_types 的接线（vk_wddm_sync.h 只进这一个共享 TU）。
# Linux 来宾档（panthor-linux-guest）同样用 vk_wddm_sync：来宾没有 DRM syncobj，
# 同步走 WDDM monitored fence；这两个文件只经 fence 原语与传输进内核，不直接调 Windows 接口。
if host_machine.system() == 'windows' or with_panthor_linux_guest
  libpanvk_files += files('vk_wddm_sync.c', 'panvk_wddm_sync_glue.c')
endif
if host_machine.system() == 'windows'
  panvk_deps += cc.find_library('gdi32')
  # 进程崩溃前往标准错误写一行原因的诊断（RK_VK_CRASH_DIAG=1 才登记），要用 windows.h，单独成 TU。
  libpanvk_files += files('panvk_win32_crash_diag.c')
  # 视频事实的读取（节点映射、四个专利开关、0xE08、RK_VK_VIDEO）
  # 与能力规则的纯函数头。事实经物理设备已打开的 WDDM kmod 设备读一次。
  libpanvk_files += files('panvk_video_facts.cpp')
  # 物理设备一侧的视频查询（能力回填、视频图像格式、图像格式查询
  # 的视频用途）与两个视频查询入口，以及队列族与格式计划的纯函数。
  libpanvk_files += files('panvk_video_physical.c')
  # 视频图像的布局（公共层 vfmtComputeD3d12Layout 换成 PanVK 的显式
  # 布局约束）与建图像入口的核对，以及建成后逐平面核对偏移、行距与层距。
  libpanvk_files += files('panvk_video_image.c')
  # 设备级视频对象与任意 VkDeviceMemory 的 32 位视频地址（按内存
  # 对象懒建一次、失败不缓存，释放 BO 之前解映射）。
  libpanvk_files += files('panvk_video_device.c')
  # 视频解码队列（主上下文 + 影子上下文 + 两条组栅栏 + 一个工作
  # 线程），一次提交的五步、丢失处理与拆除次序。
  libpanvk_files += files('panvk_video_queue.c')
  # 工作线程在 Mali 一侧的内部 GPU 队列（节点 0、媒介优先级，建后
  # 从设备队列链表摘下）、码流拷贝与内部块（CPU 可见、带 32 位视频地址）。
  libpanvk_files += files('panvk_video_gpu.c')
  # 视频命令缓冲（独立类型、录制是线性链表）与设备分派表最前面的
  # 视频入口层（按命令缓冲的 ops 判断，不是视频的一份原样转到下一层）。
  libpanvk_files += files('panvk_video_cmd.c', 'panvk_video_layer.c')
  # 视频解码会话（建与拆、会话参数、内存绑定，接点表落到 PanVK
  # 一侧的几项）与解码器公共层的接点表（唯一包含 vcore_decode.h 的 C++ 文件）。
  libpanvk_files += files('panvk_video_session.c', 'panvk_video_core.cpp')
  # 编码会话（建与拆、会话内存的需求与绑定；编码状态挂在会话对象
  # 的 enc 之后，编解码共用的四个会话入口按操作类型分支）。只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_enc_session.c')
  # 会话参数对象的覆盖与取回（外层结构带各参数集编号的"改过"位图，
  # 覆盖表照编码库自写参数集的取值；vkGetEncodedVideoSessionParametersKHR 写出改过的
  # 参数集码流）。只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_enc_params.c')
  # 码率控制（应用的码率参数换算成编码库的配置，会话的码率状态接到
  # 库的帧级模型的四个接点上）。只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_enc_rc.c')
  # 编码的命令录制（ENCODE 记录与录制时的换算、CONTROL 的码率与
  # 质量级别、BEGIN_CODING 的码率核对、覆盖位的纯函数）。只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_enc_cmd.c')
  # 执行一帧（绑定与地址核对、参考核对、码率帧开始、写表、按用户
  # 序号提交并等栅栏、0xE0A 取结果与判定、超标重编、参考状态与反馈、每帧一行日志）
  # 与 CONTROL 的编码部分。只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_enc_exec.c')
  # H.264 的换算与参考核对（应用的一帧换成编码库的外部参数集与帧
  # 字段；执行时的参考核对、写表、结果判定与参考状态推进）。只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_enc_h264.c')
  # H.265 的换算与参考核对（参数集换成 VENC_H265_EXT_PS 的二十项，
  # 参考按解码端 DPB 的两项核对）。只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_enc_h265.c')
  # 工作线程执行一帧的八步（不合格记录、会话锁、绑定核对、
  # RESET、32 位地址、8 位参考改记、作业槽与码流、结局），以及 BEGIN_CODING 与
  # CONTROL 的执行。
  libpanvk_files += files('panvk_video_decode.c')
  # H.264 的换算（StdVideo 参数集、图像与槽表 → 三种 DXVA 结构）
  # 与录制时的换算钩子；只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_h264.c')
  # H.265 的换算（StdVideo SPS、PPS、图像与槽表 → 三种 DXVA 结构，
  # 含 Main 10 的参数，位深与会话不符时拒绝）；只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_h265.c')
  # 10 位格式的紧凑参考面（按表面号懒建）与经 vk_meta 的计算着色器
  # 转换（紧凑面 → 应用的 P010），以及公共层 convert 回调的实现；只在这个 Windows
  # 段编。
  libpanvk_files += files('panvk_video_b10.c')
  # VP9 的换算（StdVideo 图像信息、参考名与槽表 → DXVA_PicParams_VP9
  # 与一条片控制，三个偏移换成两个头大小）；只在这个 Windows 段编。
  libpanvk_files += files('panvk_video_vp9.c')
  # AV1 的换算（StdVideo 图像信息与活跃序列头、参考名与槽表、
  # tile 数组 → DXVA_PicParams_AV1 与 DXVA_Tile_AV1 数组，含胶片颗粒）；只在这个
  # Windows 段编。
  libpanvk_files += files('panvk_video_av1.c')
endif

panvk_per_arch_libs = []

bifrost_archs = [6, 7]
bifrost_inc_dir = ['bifrost']
bifrost_files = [
  'bifrost/panvk_vX_meta_desc_copy.c',
]

valhall_archs = [9, 10]
valhall_inc_dir = ['valhall']
valhall_files = []

fifthgen_archs = [12, 13]
fifthgen_inc_dir = ['fifthgen']
fifthgen_files = []

jm_archs = [6, 7]
jm_inc_dir = ['jm']
jm_files = [
  'jm/panvk_vX_bind_queue.c',
  'jm/panvk_vX_cmd_buffer.c',
  'jm/panvk_vX_cmd_dispatch.c',
  'jm/panvk_vX_cmd_draw.c',
  'jm/panvk_vX_cmd_event.c',
  'jm/panvk_vX_cmd_query.c',
  'jm/panvk_vX_cmd_precomp.c',
  'jm/panvk_vX_event.c',
  'jm/panvk_vX_gpu_queue.c',
]

csf_archs = [10, 12, 13]
csf_inc_dir = ['csf']
csf_files = [
  'csf/panvk_vX_bind_queue.c',
  'csf/panvk_vX_cmd_buffer.c',
  'csf/panvk_vX_cmd_sync.c',  # rk3588gpu-win：命令缓冲的待冲刷同步
  'csf/panvk_vX_cmd_poly_heap.c',  # rk3588gpu-win：poly heap 描述符单元
  'csf/panvk_vX_cmd_cond_render.c',
  'csf/panvk_vX_cmd_dispatch.c',
  'csf/panvk_vX_cmd_draw.c',
  'csf/panvk_vX_cmd_event.c',
  'csf/panvk_vX_cmd_gs.c',
  'csf/panvk_vX_cmd_gs_bind.c',
  'csf/panvk_vX_cmd_gs_trace.c',
  'csf/panvk_vX_cmd_tess.c',
  'csf/panvk_vX_cmd_xfb.c',
  'csf/panvk_vX_cmd_mesh.c',
  'csf/panvk_vX_cmd_query.c',
  'csf/panvk_vX_cmd_precomp.c',
  'csf/panvk_vX_cmd_trace_rays.c',
  'csf/panvk_vX_event.c',
  'csf/panvk_vX_exception_handler.c',
  'csf/panvk_vX_gpu_queue.c',
  'csf/panvk_vX_instr.c',
  'csf/panvk_vX_polygon_mode_draw.c',
  'csf/panvk_vX_utrace.c',
]
# rk3588gpu-win：csf/panvk_vX_gpu_queue.c 文件作用域的 WDDM 代码与函数体内 WDDM 分支收成的钩子在
# gpu_queue_wddm.c，只在 PAN_WDDM 成立的两档（Windows、Linux 来宾档，条件与 vk_wddm_sync.c 相同）编入，
# 文件里不写平台条件。
if host_machine.system() == 'windows' or with_panthor_linux_guest
  csf_files += ['csf/panvk_vX_gpu_queue_wddm.c']
endif
# rk3588gpu-win：VK_KHR_win32_keyed_mutex 的队列入口只在 Windows 档编入（来宾档没有 D3DKMT 键控互斥）。
if host_machine.system() == 'windows'
  csf_files += ['csf/panvk_vX_gpu_queue_win32.c']
endif

common_per_arch_files = [
  panvk_entrypoints[0],
  panvk_tracepoints[0],
  'panvk_vX_acceleration_structure.c',
  'panvk_vX_blend.c',
  'panvk_vX_buffer_view.c',
  # 着色器序列化布局快照，计入 driver_build_sha（见 panvk_cache_uuid.h）
  'panvk_vX_cache_uuid.c',
  'panvk_vX_cmd_fb_preload.c',
  'panvk_vX_cmd_desc_state.c',
  'panvk_vX_cmd_dispatch.c',
  'panvk_vX_cmd_draw.c',
  'panvk_vX_cmd_meta.c',
  'panvk_vX_cmd_push_constant.c',
  'panvk_vX_d3d12_layout_check.c',  # rk3588gpu-win：D3D12 适配层按 v10 读的布局断言
  'panvk_vX_descriptor_set.c',
  'panvk_vX_descriptor_set_layout.c',
  'panvk_vX_device.c',
  'panvk_vX_internal_gs.c',  # rk3588gpu-win：内部几何着色器与网格准备内核的设备级缓存
  'panvk_vX_physical_device.c',
  'panvk_vX_precomp_cache.c',
  'panvk_vX_query_pool.c',
  'panvk_vX_rt_pipeline.c',
  'panvk_vX_image_view.c',
  'panvk_vX_micromap.c',
  'panvk_vX_nir_lower_descriptors.c',
  'panvk_vX_nir_lower_input_attachment_loads.c',
  'panvk_vX_sampler.c',
  'panvk_vX_shader.c',
  'panvk_vX_shader_variants.c',  # rk3588gpu-win：变体编译（compile_shader_variants_kind）
  sha1_h,
]

panvk_build_archs = panvk_v10_only ? [10] : [6, 7, 10, 12, 13]
foreach arch : panvk_build_archs
  per_arch_files = common_per_arch_files
  inc_panvk_per_arch = []

  if arch in bifrost_archs
    inc_panvk_per_arch += bifrost_inc_dir
    per_arch_files += bifrost_files
  elif arch in valhall_archs
    inc_panvk_per_arch += valhall_inc_dir
    per_arch_files += valhall_files
  elif arch in fifthgen_archs
    inc_panvk_per_arch += fifthgen_inc_dir
    per_arch_files += fifthgen_files
  endif

  if arch in jm_archs
    inc_panvk_per_arch += jm_inc_dir
    per_arch_files += jm_files
  elif arch in csf_archs
    inc_panvk_per_arch += csf_inc_dir
    per_arch_files += csf_files
  endif

  panvk_per_arch_libs += static_library(
    'panvk_v@0@'.format(arch),
    per_arch_files,
    include_directories : [
      inc_include,
      inc_src,
      inc_panfrost,
      inc_panvk_per_arch,
    ],
    dependencies : [
      idep_nir_headers,
      idep_pan_packers,
      idep_vulkan_util_headers,
      idep_vulkan_runtime_headers,
      idep_vulkan_wsi_headers,
      idep_mesautil,
      dep_libdrm,
      dep_valgrind,
      idep_libpan_per_arch[arch.to_string()],
    ],
    c_args : [no_override_init_args, panvk_flags, '-DPAN_ARCH=@0@'.format(arch)],
    gnu_symbol_visibility : 'hidden',
  )
endforeach

if with_perfetto
  panvk_deps += dep_perfetto
  libpanvk_files += ['panvk_utrace_perfetto.cc']
endif

if with_platform_wayland
  panvk_deps += dep_wayland_client
endif

if with_platform_android
  libpanvk_files += files('panvk_android.c')
endif

# rk3588gpu-win（D12-PVK-LINK，模块文档 rk3588gpu-win/docs/d3d12/backend/static-link/）：架构无关的 PanVK
# 文件编成静态库 libpanvk，Vulkan 驱动与 D3D12 驱动各链接一份，用同一份目标文件。
# 按架构的文件仍是分开的静态库 panvk_vX，由链接方各取所需：Vulkan 驱动全部整库链接。
libpanvk_include_directories = [
  inc_include,
  inc_src,
  inc_panfrost,
]
libpanvk = static_library(
  'panvk',
  [libpanvk_files, panvk_entrypoints, panvk_tracepoints, bvh_spv],
  include_directories : libpanvk_include_directories,
  # 静态库带编译用的依赖，不含 idep_vulkan_runtime 与 idep_vulkan_wsi 两个整库链接的
  # 依赖。原因：Windows 的后端建静态库时把依赖里整库链接的档案并进本库，链接方再整
  # 库链接同一批档案，同一个符号就有两份，lld-link 报 duplicate symbol。因此这两个
  # 依赖放进下面的 libpanvk_link_deps，由链接方加；编译用的头文件依赖仍是同一批。
  dependencies : [
    dep_libdrm,
    idep_nir,
    idep_pan_packers,
    panvk_deps,
    libpanvk_extra_deps,
    idep_vulkan_util,
    idep_vulkan_runtime_headers,
    idep_vulkan_wsi_headers,
    idep_mesautil,
  ],
  c_args : [no_override_init_args, panvk_flags],
  gnu_symbol_visibility : 'hidden',
)

# 链接 libpanvk 的库还要一并链接的依赖：Vulkan 运行时的整库链接与几个外部库。
# 拆分前这些依赖写在共享库上，链接行不变。
libpanvk_link_deps = [
  dep_dl,
  dep_elf,
  dep_libdrm,
  dep_m,
  dep_thread,
  dep_valgrind,
  idep_nir,
  idep_pan_packers,
  panvk_deps,
  libpanvk_extra_deps,
  idep_vulkan_util,
  idep_vulkan_runtime,
  idep_vulkan_wsi,
  idep_mesautil,
]

# 共享库的源文件全部来自静态库：整库链接 libpanvk，导出表仍是 vulkan_api_def，
# 链接结果与拆分前是同一批目标文件。Windows 上另编本 DLL 自己的 DllMain（装载时
# 设置私有 CRT 实例的错误输出，见 panvk_dllmain.c）；它不进 libpanvk，因为 D3D12
# 用户态驱动也链接 libpanvk，并有自己的 DllMain。
panvk_dll_sources = []
panvk_dll_deps = []
if with_win32_crt
  panvk_dll_sources += files('panvk_dllmain.c')
  panvk_dll_deps += idep_mesa_win32_crt
endif
libvulkan_panfrost = shared_library(
  'vulkan_panfrost',
  panvk_dll_sources,
  include_directories : [
    inc_include,
    inc_src,
    inc_panfrost,
  ],
  link_whole : [libpanvk] + panvk_per_arch_libs,
  link_with : [
    libpanfrost_shared,
    libpanfrost_decode,
    libpanfrost_lib,
    libpanfrost_compiler,
    # 几何各段与软件 VS 走 src/poly 的 NIR 改写
    libpoly_nir,
  ],
  dependencies : libpanvk_link_deps + panvk_dll_deps,
  c_args : [no_override_init_args, panvk_flags],
  link_args : [vulkan_icd_link_args, ld_args_bsymbolic, ld_args_gc_sections, ld_args_build_id],
  gnu_symbol_visibility : 'hidden',
  # Windows 上用 .def 导出 vk_icd* 入口、文件名不带 lib 前缀（同 dzn/lavapipe；13 第 7.8 节第 7 条）
  vs_module_defs : vulkan_api_def,
  name_prefix : host_machine.system() == 'windows' ? '' : [],
  install : true,
)

if with_symbols_check
  test(
    'panvk symbols check',
    symbols_check,
    args : [
      '--lib', libvulkan_panfrost,
      '--symbols-file', vulkan_icd_symbols,
      symbols_check_args,
    ],
    suite : ['panfrost', 'panvk'],
  )
endif

icd_file_name = libname_prefix + 'vulkan_panfrost.' + libname_suffix

panfrost_icd = custom_target(
  'panfrost_icd',
  input : [vk_icd_gen, vk_api_xml],
  output : 'panfrost_icd.' + vulkan_manifest_suffix,
  command : [
    prog_python, '@INPUT0@',
    '--api-version', '1.4', '--xml', '@INPUT1@',
    '--sizeof-pointer', sizeof_pointer,
    '--icd-lib-path', vulkan_icd_lib_path,
    '--icd-filename', icd_file_name,
    '--out', '@OUTPUT@',
  ],
  build_by_default : true,
  install_dir : with_vulkan_icd_dir,
  install_tag : 'runtime',
  install : true,
)

_dev_icdname = 'panfrost_devenv_icd.@0@.json'.format(host_machine.cpu())
_dev_icd = custom_target(
  'panfrost_devenv_icd',
  input : [vk_icd_gen, vk_api_xml],
  output : _dev_icdname,
  command : [
    prog_python, '@INPUT0@',
    '--api-version', '1.4', '--xml', '@INPUT1@',
    '--sizeof-pointer', sizeof_pointer,
    '--icd-lib-path', meson.current_build_dir(),
    '--icd-filename', icd_file_name,
    '--out', '@OUTPUT@',
  ],
  build_by_default : true,
)

devenv.append('VK_DRIVER_FILES', _dev_icd.full_path())

# 离线设备（panvk_offline.c）：没有 GPU 时给着色器编译路径用的一组设备对象。电脑上的
# 工具与单测用它调运行时与驱动自己的函数，链接的是驱动的目标文件（libpanvk 与各
# 架构的静态库），降低与编译的步骤不另编一份。只编 PAN_ARCH=10 一份，只在 x64 host 编。
if with_tests and host_machine.cpu_family() == 'x86_64'
  # 编译用的依赖。libpan 只取头文件目录：它的源文件已经编进 panvk_v10，再编一份会
  # 在链接时重名。入口函数的声明在生成的 panvk_entrypoints.h 里。
  panvk_offline_compile_deps = declare_dependency(
    sources : [panvk_entrypoints[0]],
    include_directories : [inc_include, inc_src, inc_panfrost,
                           valhall_inc_dir, csf_inc_dir],
    compile_args : ['-DPAN_ARCH=10'],
    dependencies : [
      idep_nir_headers,
      idep_pan_packers,
      idep_vulkan_util_headers,
      idep_vulkan_runtime_headers,
      idep_vulkan_wsi_headers,
      idep_mesautil,
      dep_libdrm,
      idep_libpan_per_arch['10'].partial_dependency(includes : true,
                                                    compile_args : true),
    ],
  )

  panvk_offline_v10 = static_library(
    'panvk_offline_v10',
    files('panvk_offline.c'),
    c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
    gnu_symbol_visibility : 'hidden',
    dependencies : [panvk_offline_compile_deps],
  )

  # 离线设备与驱动的目标文件合成一个依赖
  idep_panvk_offline_v10 = declare_dependency(
    link_with : [
      panvk_offline_v10,
      libpanvk,
      panvk_per_arch_libs,
      libpanfrost_shared,
      libpanfrost_decode,
      libpanfrost_lib,
      libpanfrost_compiler,
      libpoly_nir,
    ],
    dependencies : [panvk_offline_compile_deps, libpanvk_link_deps],
  )
endif

# 电脑上造着色器转储的工具 panvk_spv_to_pnir：输入计算着色器的 SPIR-V 与一份旁注，
# 用离线设备走驱动建计算管线的同一条路径，由编译入口写出 .pnir。
if with_tests and host_machine.cpu_family() == 'x86_64'
  panvk_spv_to_pnir = executable(
    'panvk_spv_to_pnir',
    files('panvk_spv_to_pnir.c'),
    c_args : [c_msvc_compat_args, no_override_init_args, panvk_flags],
    gnu_symbol_visibility : 'hidden',
    dependencies : [idep_panvk_offline_v10],
  )
endif

# rk3588gpu-win：主机单测登记在 tests/meson.build，用到上面的离线设备与 panvk_spv_to_pnir，进入点要在它们之后。
subdir('tests')
