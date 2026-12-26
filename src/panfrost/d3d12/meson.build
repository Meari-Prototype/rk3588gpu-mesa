# Copyright © 2026 Meari
# 文档：D12-LOAD-BUILD
# SPDX-License-Identifier: MIT

# rk3588gpu-win（D12-LOAD-BUILD，模块文档 rk3588gpu-win/docs/d3d12/loading/build-load/）：
# D3D12 用户态驱动 rk3588gpu_umd12.dll。独立 DLL，只经 -Dpanfrost-d3d12=true（主档）
# 进入本目录。运行时按 UserModeDriverName 第 4 项装载它并调唯一的导出
# OpenAdapter12（模块文档 platform.md「D3D12 运行时怎样找到用户态驱动」）。前端源
# 文件编成一个静态库，DLL 与单测都链接它。
# 另链接 PanVK 的静态库 libpanvk（模块文档 rk3588gpu-win/docs/d3d12/backend/static-link/）：D3D12
# 前端与 Vulkan 驱动共用同一份目标文件。代价：DLL 的链接行带上 PanVK 的静态库与
# 它的依赖。导出仍只有 OpenAdapter12，PanVK 的函数一个也不导出。

# 适配器私有信息的应答头与载荷结构（RKG_QAI_PRIV_HDR、struct rkgpu_version）在
# 主仓库 driver/ 的共享契约头（模块文档 rk3588gpu-win/docs/kmd/uapi/adapter-private-info/）：
# 目录取根 meson.build 的 rk3588gpu_drv_dir（选项 rk3588gpu-driver-dir，缺省为
# 主仓库 driver/）。include_directories 不收
# 源码树外的目录，照 kmod 的写法走 -I。
drv_dir = rk3588gpu_drv_dir
if not import('fs').is_file(drv_dir / 'rk3588gpu_wddm.h')
  error('d3d12：在 @0@ 找不到 rk3588gpu_wddm.h（主仓库 driver/）'.format(drv_dir))
endif
drv_inc_args = ['-I' + drv_dir]
d3d12_v10_only = get_option('panfrost-v10-only')
if d3d12_v10_only
  drv_inc_args += '-DPAN_V10_ONLY=1'
endif
d3d12_strip_arch_libs = d3d12_v10_only and not with_tests
if d3d12_strip_arch_libs
  drv_inc_args += '-DPAN_D3D12_V10_ONLY=1'
endif

# 驱动版本的四段（生成的 d3d12_version.h）：版本资源的 @VER_MAJOR@～@VER_BUILD@ 与
# 着色器缓存回答的编译器版本取同一组值，插件与用户态驱动因此报出同一个版本
# （模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/）。构建号与版本资源一样按 0 写：
# 本工程按包版本出 DLL，没有构建计数器。
d3d12_ver = meson.project_version().split('-')[0].split('.')
d3d12_version_conf = configuration_data()
d3d12_version_conf.set('D3D12_VERSION_MAJOR', d3d12_ver[0])
d3d12_version_conf.set('D3D12_VERSION_MINOR',
                       d3d12_ver.length() > 1 ? d3d12_ver[1] : '0')
d3d12_version_conf.set('D3D12_VERSION_PATCH',
                       d3d12_ver.length() > 2 ? d3d12_ver[2] : '0')
d3d12_version_conf.set('D3D12_VERSION_BUILD', '0')
d3d12_version_h = configure_file(
  output : 'd3d12_version.h',
  configuration : d3d12_version_conf,
)

# 翻译库 dxil-spirv（模块文档 rk3588gpu-win/docs/d3d12/shaders/dxil-spirv/）。本目录仅在
# -Dpanfrost-d3d12=true 时进入，因此翻译库不进 Vulkan 驱动那一档。源码由
# mesa/tools/d3d12-subprojects.ps1 复制到 subprojects/，不进 git；构建用
# --wrap-mode=nodownload，不会下载。werror=false：第三方源码的警告不让构建停住。
dxil_spirv_proj = subproject('dxil-spirv', default_options : ['werror=false'])
dxil_spirv_dep = dxil_spirv_proj.get_variable('dxil_spirv_dep')

# 绑定映射的纯函数头 d3d12_dxil_bindings.h 只包含翻译库的 C 头（取枚举与绑定
# 结构），不调用它的函数。单测取这一份依赖：只带包含路径，不带静态库，链接
# 语言因此仍是 C。
dxil_spirv_headers_dep = dxil_spirv_dep.partial_dependency(includes : true)

# dxil-spirv 的 API 版本号（缓存键的编译器标识，d3d12_cache_rules.h 用）：配置时从翻译库的
# C 头取三个 DXIL_SPV_API_VERSION_* 宏，生成只含这三个数的 d3d12_dxil_spirv_version.h，前端
# 不再为三个宏包含 dxil_spirv_c.h。子项目 project() 的版本写的是 0.0，取不到；
# compiler.get_define 的 dependencies 对内部依赖只带编译参数、不带包含目录，会静默取到
# 空值，因此直接读文件（fs.read 把它登记为重新配置的依赖，升级翻译库后自动重新生成）。
# 生成值与真头一致由 d3d12_shader_dxil.c 的编译期断言核对。生成头在本目录的构建目录，
# 本文件定义的目标（前端库、dev 库、插件 DLL 与全部单测）都有这条隐式包含路径。
d3d12_dxil_spv_c_h = meson.global_source_root() / 'subprojects' / 'dxil-spirv' / 'dxil_spirv_c.h'
d3d12_dxil_spv_text = import('fs').read(d3d12_dxil_spv_c_h)
d3d12_dxil_spv_conf = configuration_data()
foreach part : ['MAJOR', 'MINOR', 'PATCH']
  d3d12_dxil_spv_tok = '#define DXIL_SPV_API_VERSION_' + part + ' '
  if not d3d12_dxil_spv_text.contains(d3d12_dxil_spv_tok)
    error('d3d12：@0@ 里找不到 "@1@"'.format(d3d12_dxil_spv_c_h, d3d12_dxil_spv_tok.strip()))
  endif
  d3d12_dxil_spv_conf.set('D3D12_DXIL_SPV_API_VERSION_' + part,
    d3d12_dxil_spv_text.split(d3d12_dxil_spv_tok)[1].split('\n')[0].strip().to_int())
endforeach
d3d12_dxil_spirv_version_h = configure_file(
  output : 'd3d12_dxil_spirv_version.h',
  configuration : d3d12_dxil_spv_conf,
)

# PanVK 一侧的静态库由 src/panfrost/vulkan/meson.build 定义，本目录在它之后进入，
# 因此变量可见。没有 Vulkan 驱动时（-Dvulkan-drivers 不含 panfrost）该变量不存在：
# 设备模块的后端表那时没有实现可指，改回"没有后端"的分支（建设备返回失败并写一行
# 原因），链接行与单测也都不带 PanVK 一侧的库。
d3d12_has_panvk_dev = is_variable('libpanvk')

# 立体主表面的布局核对 RkgS3dSurfCheck 是内核的纯函数，定义在 driver/ 的
# dispout_s3d_calc.c：契约头 surfdesc.h 的 RkgSurfValidate 调它，d3d12_shared.c、
# d3d12_displayable.c 与包含两个规则头的单测都经 surfdesc.h 引用。做法同
# src/gallium/frontends/d3d10umd/meson.build 的立体单测：源文件按 DriverDir 取，复制到
# 构建目录让 meson 当普通 C 源编进前端库（内核态与主机单测也编同一份），DLL 与链接
# 前端库的单测因此都能解析这个符号。
if not import('fs').is_file(drv_dir / 'dispout_s3d_calc.c')
  error('d3d12：在 @0@ 找不到 dispout_s3d_calc.c（内核的纯函数）'.format(drv_dir))
endif
d3d12_s3d_calc = configure_file(
  input : drv_dir / 'dispout_s3d_calc.c',
  output : 'dispout_s3d_calc_d3d12.c',
  copy : true,
)

libd3d12umd_fe = static_library(
  'd3d12umd_fe',
  'd3d12_adapter.c',
  # 能力回答（模块文档 loading/caps/）：分派、回答表与两个实验开关的读取。
  'd3d12_caps.c',
  'd3d12_caps_options.c',
  'd3d12_caps_switches.c',
  # 函数表（模块文档 loading/ddi-tables/）：十张 DDI 表的桩（C++ 模板按成员
  # 的函数指针类型生成，声明在 d3d12_ddi_stubs.h）与填表入口（表类型与表大小的
  # 核对、记下命令列表表的运行时表句柄）。
  'd3d12_ddi_stubs.cpp',
  # 0114 档命令列表表的应用句柄入口（模块文档 loading/ddi-tables/ 的"应用句柄
  # 入口"）：39 个换型项由 C++ 模板按成员的函数指针类型生成，入口把应用句柄换
  # 成驱动句柄后从基表快照转调同一槽位的现有函数；同型项由填表入口逐项复制。
  'd3d12_ddi_bypass.cpp',
  # 内存区的按区填表（模块文档 memory/）：五个堆与资源入口、两个驻留入口。堆
  # 对象与分配、导入的收尾、销毁在 d3d12_heap.c；缓冲对象与建立、销毁在
  # d3d12_resource.c；驻留与逐出的对象换算与核心层回调在 d3d12_residency.c。
  'd3d12_memory_area.c',
  # textures 区的按区填表与格式能力（模块文档 textures/formats/）：两个设备核心
  # 表入口（格式支持、多重采样质量）。位换算与族内交集在 d3d12_format_support.c，
  # 特性由后端表的 format_features 一项交回。
  'd3d12_texture_area.c',
  'd3d12_format_support.c',
  'd3d12_heap.c',
  'd3d12_resource.c',
  # 保留（平铺）资源的建立、销毁、块号空间与每块的绑定目标（模块文档
  # tiled/reserved/）：稀疏对象经后端表的稀疏一节建，零页是一块 64 KiB 驱动内嵌
  # 堆，整份资源建立时绑到它。纯前端的规则判定在 d3d12_tile_rules.h。
  'd3d12_reserved.c',
  # 块映射（模块文档 tiled/tile-mappings/）：pfnUpdateTileMappings 的解析与堆的
  # 核对、映射表与差分，以及两个块映射队列入口共用的"按目标表改页表"一段，绑定
  # 排在本队列最后一个信号点之后。
  'd3d12_tile_map.c',
  # 保留资源的驻留表（模块文档 tiled/tier2/）：每块一个字节的 GPU 可读表与固定
  # 表头，映射变化后由改页表的队列以驱动命令写入；表头格式与偏移常量供着色器
  # 降级读取。
  'd3d12_tile_residency.c',
  # 共享堆与资源的创建一侧（模块文档 sharing/shared-resources/）：运行时建的每个
  # 堆与提交资源带的资源级私有数据（头部 56 字节加描述块 144 字节）、提交纹理按
  # 共享计划记下的修饰符建、建成后的核对，以及交换链缓冲在可显示头部之后接描述
  # 块。规则与描述块在 d3d12_shared_rules.h 与 pan_wddm_shared_desc.h。
  'd3d12_shared.c',
  # 纹理对象（模块文档 textures/texture-resources/）：提交与放置纹理的建立、销毁。
  # 缓冲与纹理共用资源对象 d3d12_resource；pfnCreateHeapAndResource 与
  # pfnDestroyHeapAndResource 按资源类型分派到本文件。
  'd3d12_texture.c',
  # 视频纹理的布局（模块文档 rk3588gpu-win/docs/video/d3d12-video/resources/）：按公共层的
  # vfmtComputeD3d12Layout 填一份布局，并交出建出的纹理记下的那一份；解码、编码与
  # 视频处理的模块按它取行距、平面偏移与层距。
  'd3d12_video_res.c',
  # 纹理对象的视图缓存（模块文档 textures/texture-views/）：按视图参数缓存
  # PanVK 视图与两份 32 字节硬件描述，每个纹理一把 SRWLOCK；纹理销毁时在拆
  # 图像之前拆全部视图。
  'd3d12_texture_view.c',
  'd3d12_residency.c',
  # 队列区的按区填表与命令队列对象（模块文档 queues/command-queues/）：三个设备
  # 核心表项（算私有内存大小、建队列、拆队列）。建队列经后端表在传输的按队列
  # 区段内建 PanVK GPU 队列。
  'd3d12_queue_area.c',
  'd3d12_queue.c',
  # 栅栏对象与命令队列表的信号、等待（模块文档 queues/fences/）：三个设备核心
  # 表项与两个队列表项。栅栏只保存运行时给的两个 GPU 地址与标志，不建内核对象。
  'd3d12_fence.c',
  # command_lists 区的按区填表与命令池、命令录制器、命令列表对象（模块文档
  # commands/allocators/ 与 commands/command-lists/）：命令池四项与命令录制器
  # 四项（设备核心表 29～32 与 92～95），命令列表三项（36～38），命令列表表
  # 已实现的九项（下标 0、1、11、13、17、29、49、51、56）。命令池经后端表在内部逻辑
  # 设备上建 PanVK 命令池，记"已用"与"空闲"两条命令缓冲链表；录制器只记队列
  # 类型与目标池；列表对象以可提交对象为首成员，复位时从录制器当时的目标池
  # 取用命令缓冲、关闭时录一条全局屏障后结束。缓冲拷贝三项（11、13、51）经
  # 后端表的 cmd_copy_buffer 录一次拷贝，立即写入（56）逐参数经地址查找表与
  # cmd_update_buffer 写 4 字节（模块文档 commands/buffer-copy/ 与
  # memory/gpu-va/）；缓冲与全局屏障（17）把一次调用的全部屏障项合成一条
  # 全局屏障交后端表的 cmd_barrier（模块文档 commands/buffer-barriers/）。
  # 命令列表表的其余项归各模块。
  'd3d12_cmd_area.c',
  'd3d12_cmd_pool.c',
  'd3d12_cmd_list.c',
  # 命令列表的状态层：录制入口的解析、出错上报、访问器与视频处理硬件段；对录制模块
  # 的调用经 d3d12_cmd_list.c 建列表时装上的钩子表（d3d12_cmd_list_state.h）。
  'd3d12_cmd_list_state.c',
  # ETW 标记的列表一侧（模块文档 integration/etw-markers/）：带 ENABLE_MARKERS
  # 的列表自己的时间戳查询池与历史缓冲（内嵌堆带 RKG_ALLOC_PRIV_F_HISTORY_BUFFER，
  # 驻留两次）、标记的计数与时间戳的写入，以及设备一侧的"不可用"节流与驱动自有
  # 的分页队列。纯函数（标记的状态记录、重试时刻、历史缓冲头）在 d3d12_marker.h。
  'd3d12_marker.c',
  # 视频命令列表（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：解码与编码列表对象，记录存在
  # 分配器的 CPU 内存区（d3d12_video_cmd.h），伴随段从这里取用命令缓冲。建立
  # 按 QueueFlags 分派、复位与关闭按对象魔数分派，两者都在 d3d12_cmd_list.c。
  # 处理列表不进本文件，仍由 d3d12_cmd_list.c 的 3D 对象承载。
  'd3d12_video_list.c',
  # 三张视频命令列表表的公共项（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：解码与编码表的
  # 关闭、复位、丢弃、标记、两种屏障（只核对不录命令）、受保护会话与两个视频
  # 扩展命令；纯置错的列表一级永久桩（扩展命令、运动估计、运动矢量解析）也在
  # 这里。处理表的六项公共命令装 3D 列表表的同名实现，在 d3d12_video_area.c 的
  # 装表里直接写。
  'd3d12_video_list_cmds.c',
  # 执行器（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：解码与编码两张视频队列表的
  # pfnExecuteCommandLists 按列表次序、记录次序执行录制下来的记录；写表提交、
  # 接力与伴随段经后端表的视频子表。执行器表每个记录种类一行，已实现的是伴随段、
  # 立即写入与结束查询三行，其余各行返回 E_NOTIMPL。
  'd3d12_video_exec.c',
  'd3d12_video_exec_table.c',
  # 视频列表的辅助命令（模块文档 rk3588gpu-win/docs/video/d3d12-video/aux-commands/）：解码与编码
  # 两张表的写入、查询与谓词五项。写入与时间戳录进伴随段的命令缓冲（节点 0），
  # 执行时由那段伴随段提交；开始查询、汇集查询数据与设谓词这三项只写原因。
  'd3d12_video_aux.c',
  # 延后段（模块文档 rk3588gpu-win/docs/video/d3d12-video/queue/）：每条解码、编码队列一个工作线程，
  # 任务按段号先进先出，在影子上下文上提交、CPU 信号 X；暂存块按段号循环分格；
  # 诊断开关追加空探针段。拆队列时排空线程（d3d12_queue.c 调
  # d3d12_video_exec_shutdown）。
  'd3d12_video_deferred.c',
  # Bundle 的命令包（模块文档 draw/bundles/）：Bundle 列表不建 PanVK 命令缓
  # 冲，录制时把每次调用的参数按块追加成命令包，关闭之后由直接列表的
  # ExecuteBundle 按次序重放。块 256 KiB、包按 8 字节对齐，照 vkd3d-proton。
  'd3d12_cmd_bundle.c',
  # 派发（模块文档 commands/dispatch/）：命令列表表下标 4。先核对管线状态与
  # 根签名摘要四项，d3d12_root_apply_compute 上传根参数（绑定与推常量都经
  # 后端表），重绑的记账在命令列表一方；再经后端表的 cmd_bind_compute_shader
  # 与 cmd_dispatch 录制。
  'd3d12_cmd_dispatch.c',
  # 光线追踪的两个命令列表表项（模块文档 advanced/raytracing/）：下标 63 的
  # pfnSetPipelineState1 只把状态对象存为"当前管线状态"（与计算、图形同一个
  # 槽位），下标 64 的 pfnDispatchRays 按光追阶段位上传计算根参数、绑光追管线、
  # 设栈大小并录一次 TraceRays；规范核对的九例判例与重绑记账都在本文件。
  'd3d12_cmd_rays.c',
  # 内部计算着色器（模块文档 commands/dispatch/ 的微模块"D12-CMD-DISP-ISH
  # 内部计算着色器"）：UAV 清除与带计数缓冲的间接执行往命令缓冲里插的两次
  # 内部派发。码流在生成的 d3d12_internal_spirv.h（GLSL 与生成脚本在
  # internal_shaders/，不参与构建），每台设备第一次用到时经后端表的
  # shader_compile 编一次，拆设备时销毁；派发助手绑内部着色器、推常量、派发
  # 之后清重绑记账并作废根参数状态。
  'd3d12_internal_shader.c',
  'd3d12_cmd_copy.c',
  # 纹理拷贝的前端（模块文档 draw/texture-copy/）：命令列表表下标 10。源为
  # SELECT_SUBRESOURCE 的纹理、目的为物理或虚拟足迹的缓冲；足迹换算、子资源
  # 展开、方框按块对齐与行距不能整除时的按行拆段在 d3d12_tcopy_rules.h。
  'd3d12_cmd_tcopy.c',
  # 块拷贝（模块文档 tiled/copy-tiles/）：命令列表表下标 12。保留资源的标准块与
  # 线性缓冲之间按块拷贝，纹理每块一个缓冲与图像之间的区域、缓冲每块一次缓冲
  # 拷贝；块号与每块的像素盒、缓冲偏移在 d3d12_tile_rules.h。
  'd3d12_cmd_tile_copy.c',
  # 缓冲 UAV 清除（模块文档 commands/uav-clear/）：命令列表表下标 5、6（两个
  # 入口同用 _0003 版原型）。视图参数由 CPU 句柄取回，规则头核对视图、求元素
  # 图案与字节区间；资源须与视图相符。一段区间经后端表的 cmd_fill_buffer 填，
  # 其余经内部计算着色器的 clear_buffer 写；纹理的 UAV 视图写原因拒绝。
  'd3d12_cmd_clear.c',
  # 缓冲与全局屏障（模块文档 commands/buffer-barriers/）：命令列表表下标 17。
  # 转换按前后状态换算阶段与访问，UAV 固定按着色器写到着色器读写，别名与
  # 区间按全部阶段的内存写到读写；一次调用的全部屏障项合成一条全局屏障。
  'd3d12_cmd_barrier.c',
  # 增强屏障（模块文档 cmd-12x/enhanced-barriers/）：命令列表表下标 68。逐项
  # 判定类型、资源类别、拆分、同步到阶段与访问到访问的换算、布局的队列相容与
  # 子资源区间；一次调用的合法项合成一条全局屏障。不跟踪子资源的当前布局，丢
  # 弃不在本入口处理（区间只在这里核对是否越界）。
  'd3d12_cmd_ebar.c',
  # 渲染目标绑定（模块文档 render-targets/rt-binding/）：命令列表表下标 48。
  # 把 8 个颜色槽与深度模板槽的 CPU 句柄按 RTV、DSV 类型换成 56 字节记录，
  # 整份复制进命令列表内嵌的绑定快照；只存快照，不写命令缓冲，渲染通道的
  # 推断与绘制从快照取附件（各模块）。
  'd3d12_cmd_rt.c',
  # 渲染通道推断的前端（模块文档 render-targets/pass-inference/）：命令列表
  # 内嵌的通道状态与三个时机的开与关——绘制一侧的开通道请求（随绘制入口接
  # 上）按绑定快照比较，相同不动、不同先关后开、没开直接开；两个公共解析回
  # 真之前与关闭录全屏障之前结束开着的通道；复位视为已关。渲染参数从绑定快
  # 照算出，经后端表"绘制"一节交 PanVK 一侧。
  'd3d12_cmd_pass.c',
  # 显式渲染通道的两个入口（模块文档 cmd-12x/render-pass-ddi/）：表类型 20 的
  # pfnBeginRenderPass 与 pfnEndRenderPass。规则头（d3d12_rpass_rules.h）出计
  # 划；入口经公共解析结束开着的推断通道并兑现待清，按上光栅的描述符建绑定快
  # 照（与设渲染目标同一处建法）、立即开 Vulkan 渲染，结束之后按清单逐项解析
  # （不受谓词控制）并清状态。
  'd3d12_cmd_rpass.c',
  # 解析的前端（模块文档 render-targets/resolve/）：命令列表表下标 14 与 54。
  # 两个入口把一次解析的请求（两端资源与子资源、目的坐标、源矩形、Format 与
  # 方式）经 d3d12_resolve_rules.h 判成三条路之一——经后端表
  # cmd_resolve_image 的解析、DECOMPRESS 经 cmd_copy_image 的解压拷贝、原地的
  # 解压（什么也不录）；拒绝写原因跳过，后端缺失与失败进入出错态并报一次。
  'd3d12_cmd_resolve.c',
  # 输入装配的状态（模块文档 draw/draws/）：命令列表表下标 24、45、46。拓扑
  # 原值、索引缓冲与顶点缓冲槽的地址经查找表换成的后端缓冲、截到区间之内的大
  # 小与步长存进命令列表内嵌的状态，只存状态不写命令缓冲；取值换算的纯函数在
  # d3d12_draw_rules.h（拓扑换算与分类、条带切断判定、索引格式、视口翻转与钳
  # 位、裁剪框换算、清除颜色按格式类别换算），绘制一侧按脏位刷新（随绘制的
  # 模块接上）。
  'd3d12_cmd_draw.c',
  # 流输出（模块文档 gs-tess-so/stream-output/）：命令列表表下标 47 的
  # pfnSOSetTargets——四个捕获窗口槽的地址经查找表换成后端缓冲与偏移，大小截到
  # 堆末尾与 32 位；以及变换反馈的开始与结束的三个录制钩子（绘制准备、换管线
  # 状态之前、通道将关）。
  'd3d12_cmd_so.c',
  # 时间戳查询堆（模块文档 commands/timestamp-queries/）：设备核心表下标 68～70
  # 与 queries 区的按区填表。堆只收 TIMESTAMP 与 COPY_QUEUE_TIMESTAMP 两类，各
  # 对应一个 VK_QUERY_TYPE_TIMESTAMP 的查询池（后端表的 query_pool_create 与
  # query_pool_destroy）；其余类型归 D12-QRY，写原因返回 E_NOTIMPL。命令列表表的
  # 查询三项（下标 20～22）也在 queries 区：BeginQuery 写原因忽略（时间戳没有
  # 开始阶段），EndQuery 经后端表的 cmd_write_timestamp 写时间戳（下标越界写
  # 原因忽略），ResolveQueryData 经 cmd_copy_query_results 按每查询 8 字节复制
  # （起始下标加个数、目的偏移加 8×个数各按 64 位核对，目的偏移按 8 字节对齐）；
  # 其余查询类型写原因忽略。
  'd3d12_query_heap.c',
  'd3d12_cmd_query.c',
  'd3d12_query_area.c',
  # 命令签名与间接执行（模块文档 commands/dispatch-indirect/）：设备核心表下标
  # 71～73 与命令列表表下标 16，indirect 区的按区填表。只收恰好一个 DISPATCH
  # 参数的签名（每条命令三个 32 位线程组数，步长不小于 12 且是 4 的倍数）；绘制、
  # 光线追踪、顶点与索引缓冲、根参数与递增常量写原因拒绝。签名对象只是 CPU 一侧
  # 的数据，没有后端对象；执行一侧没有计数缓冲时逐条读参数缓冲，有计数缓冲时先
  # 经内部计算着色器改写进命令池的临时缓冲、屏障之后从临时缓冲展开。
  'd3d12_cmd_signature.c',
  'd3d12_cmd_indirect.c',
  'd3d12_cmd_istat.c',
  'd3d12_indirect_area.c',
  # 谓词（模块文档 queries-indirect/predication/）：命令列表表下标 23。设谓词把
  # 应用缓冲里的 64 位值经内部计算着色器 predicate_resolve 解析成 32 位，结果放在
  # 命令池的临时缓冲里并录一条屏障，之后应用改写原缓冲不影响已设的谓词；两个区
  # 间函数给被预测的录制入口开与关谓词，谓词状态在命令列表对象里
  # （对象在 d3d12_cmd_list_state.h，访问器在 d3d12_cmd_list_state.c）。
  'd3d12_cmd_predicate.c',
  # 加速结构（模块文档 advanced/raytracing/）：命令列表表下标 60～62 的
  # pfnBuildRaytracingAccelerationStructure、
  # pfnEmitRaytracingAccelerationStructurePostbuildInfo 与
  # pfnCopyRaytracingAccelerationStructure。三个入口把构建、构建后信息与拷贝录进
  # 当前命令缓冲：各写一行入参（详细开关打开时每次一行，否则第一次一行），按
  # d3d12_rt_rules.h 核对输入与地址对齐，经设备的地址查找表换成堆缓冲加偏移后调
  # 后端表的 cmd_rt_build、cmd_rt_postbuild_info 与 cmd_rt_copy；核对不通过时写
  # 原因、不录命令。
  'd3d12_cmd_rtas.c',
  # 光追状态对象（模块文档 advanced/raytracing/）：设备核心表下标 105～107 的
  # 大小、建立与销毁。建立时把子对象整理成中立结构（d3d12_rtso_rules.h）、按函数
  # 摘要求每个导出的关联、逐导出译成 SPIR-V（d3d12_shader_dxil.c 的按导出入口）、
  # 建组，再经后端表的 rt_pipeline_create 建一条 PanVK 的光追管线，取组句柄存为
  # 着色器标识与组栈大小。类型 3（光追管线）建成 PanVK 的光追管线；集合建成管线库，
  # 光追管线经 VkPipelineLibraryCreateInfoKHR 链接已编译的集合，或把延迟编译的集合的
  # 子对象并入本次翻译。
  'd3d12_rt_state_object.c',
  # 呈现区（模块文档 present/dxgi-ddi/）：DXGI 表的按区填表与三个纯回答项
  # （伽马能力、自定义呈现时长的核对、驻留集修剪）。取值与标志位换算在纯函数
  # 头 d3d12_present_rules.h。
  'd3d12_present_area.c',
  'd3d12_dxgi.c',
  # 可显示资源（模块文档 present/displayable/）：交换链缓冲的建法。判定与计划
  # 在 d3d12_present_rules.h（纯函数）；本文件读开关档位、按可显示掩码查询大小、
  # 经 d3d12_heap_create_displayable 建带资源级私有数据的分配、按同一掩码建图像，
  # 建成后核对布局与行距并写 `displayable resource:` 行。
  'd3d12_displayable.c',
  # 翻页呈现（模块文档 present/flip-present/）：命令列表表的 pfnPresent 与设备
  # 核心表的 pfnGetPresentPrivateDriverDataSize。把源与目的资源所在堆的分配句柄、
  # 队列的运行时上下文与硬件队列填进呈现回调的出参，不录 GPU 命令；参数与出参
  # 的判定在纯函数头 d3d12_present_rules.h。
  'd3d12_present.c',
  # Blt 呈现的中转资源（模块文档 present/flip-present/ 的"Blt 呈现"）：每条队列
  # 一份线性、带 RKG_SURF_PRIV 的二维纹理，格式与宽高相同时复用，不同时换下并
  # 按队列提交点释放旧的；拷贝模板的登记也按队列记在这里。
  'd3d12_present_staging.c',
  # GPU 地址到缓冲的查找表（模块文档 memory/gpu-va/ 的"查找表"）：缓冲建成登记、
  # 销毁注销，立即写入的目的地址经它找缓冲与偏移。红黑树加读写锁：缓冲的建拆
  # 与命令的录制在不同线程。
  'd3d12_va_map.c',
  'd3d12_ddi_tables.c',
  # 版本档表（模块文档 loading/versions/）：一档一行（构建号、64 位版本值、
  # 核心表与命令列表表的结构大小、核心层回调的版本）、查表、报告的上限与开关
  # RK_D3D12_DDI_MAX。协商、建设备的核对与填表的期望大小都只经这里。
  'd3d12_ddi_version.c',
  # 设备核心表的按档换版（模块文档 loading/versions/ 与 loading/ddi-tables/）：
  # 把按基表（0109 版）填好的核心表写成新版结构。0111 档有三项换型入口（三个
  # 建资源与分配信息入口收 0111 的资源描述）与一项新增（pfnGetTextureLayouts）。
  'd3d12_ddi_core_ver.c',
  # 视频区（模块文档 rk3588gpu-win/docs/video/d3d12-video/ddi/）：五张视频表的按区填表。设备视频
  # 表、三类视频命令列表表与视频队列表先填桩，本区再覆盖已实现的项。
  'd3d12_video_area.c',
  # 视频各表按启用的 VIDEO 特性版本换版（模块文档 rk3588gpu-win/docs/video/d3d12-video/ddi/）：
  # 启用 44 时把按基表填好的设备视频、处理列表与编码列表写进新版结构；设备视频
  # 表的四个换型入口（建视频处理器 0106、建编码器堆 0110 各两项）在这里换算参数
  # 后调用现有函数。
  'd3d12_video_ddi_ver.c',
  # 视频能力回答（模块文档 rk3588gpu-win/docs/video/d3d12-video/caps/）：设备视频表的 pfnGetCaps
  # 按 56 类分派（可收大小、带节点号的核对、表外类型），FEATURE_AREA_SUPPORT
  # 按三类判定回答（判定纯函数在 d3d12_video_rules.h，profile 计划经 C 外壳
  # vcore_c.h 按视频事实算）；各类的回答都在本模块。
  'd3d12_video_caps.c',
  # 编码器与编码器堆（模块文档 rk3588gpu-win/docs/video/d3d12-video/encoder/）：设备视频表的六项
  # （私有内存大小、建、拆；_0082_0 与 _0080_2）。配置按编码库的同一判定核对，
  # 堆里的两块内部块（输入副本面、H.264 POC 类型 2 暂存）由现有的堆设施交出
  # CPU 映射、32 位视频地址与整块 VkBuffer 三个视图。
  'd3d12_video_enc.c',
  # 编码枚举的换算（模块文档 rk3588gpu-win/docs/video/d3d12-video/encode-ext/）：profile、level、
  # 码率模式、参数集与每帧图像控制换成编码库的入参，支持与否的判定只有这一份；参考帧
  # 管理的状态机在编码库（venc_h264_refs.c、venc_h265_dpb.c），这里是同名包装。
  'd3d12_video_enc_map.c',
  # 视频事实（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：适配器第一次被要视频能力或扩展特性
  # 时经 gdi32 读一次（认本 GPU 的 KMT 适配器、节点元数据的节点映射、四个专利
  # 开关、0xE08 与实验开关），此后只读不改。C++ 的实现经 src/panfrost/win32_umd_common/
  # 的纯逻辑头（UmdAdapterRules.h、AdapterPvQuery.h、VideoCapsWire.h）与公共层
  # （VideoCaps.h、C 外壳 vcore_c.h），不链接 gallium 的任何库（与 d3d12_policy.cpp
  # 同一口径）。
  'd3d12_video_facts.cpp',
  # 解码器与解码器堆（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：设备视频表的 6 项——两个
  # 建参大小、建（核对后存配置）、拆。建参核对与能力回答同一来源（视频事实、
  # profile 计划与尺寸界都取公共层的 C 外壳），判定次序与原因短词在
  # d3d12_video_dec_rules.h；解码器堆的私有区一次给足存放区与紧凑参考面表，
  # 建块留到第一次执行（后面的单元接上）。
  'd3d12_video_dec.c',
  # 解码列表的 DecodeFrame 录制（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：核对一帧的入参
  # （帧参数、码流、输出、参考、解码转换、直方图与解密参数），把图像参数、量化
  # 矩阵、片控制与参考数组的副本记进分配器内存里的一条记录。执行函数不随记录
  # 挂：DECODE_FRAME 那一行在 d3d12_video_dec_exec.c。
  'd3d12_video_dec_record.c',
  # 一帧的执行（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：执行器表的 DECODE_FRAME 一行把记录
  # 交给延后段，工作线程在自己的任务里绑定堆、建块、参考改记、选作业槽，经 W 专用
  # 队列把码流拷进作业槽的码流块，再调公共层的结束帧；结果写回命令分配器里的记录。
  'd3d12_video_dec_exec.c',
  # 解码之后的后处理（模块文档 rk3588gpu-win/docs/video/d3d12-video/histogram/）：工作线程的一帧在
  # 结束帧之后、放堆锁之前，按记录里的直方图分量在 W 专用队列上清零与累计两趟
  # 内部计算着色器，两趟之间一条屏障；失败改结局与阶段。
  'd3d12_video_dec_post.c',
  # 解码器堆的接点表与队列绑定（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：公共层
  # VideoCoreOps 在 D3D12 一侧的实现（驱动自有的块、工作线程的提交与等待）、
  # 第一次执行时建块、换队列时的重绑与队列销毁时的解绑，以及一帧的参考改记、输出
  # 目标与结束帧的输入。C++ 一侧直接包含公共层的 vcore_decode.h。
  'd3d12_video_dec_core.cpp',
  # 视频处理器对象（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：设备视频表的 3 项——建参
  # 大小、建（核对后存描述）、拆。处理器只存描述，不建 GPU 对象；建参核对与
  # PROCESS_SUPPORT 的回答同一来源（格式对判定在 d3d12_video_caps.c，次序与原
  # 因短词在 d3d12_video_vp_rules.h）。
  'd3d12_video_vp.c',
  # 每帧的颜色与几何换算（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：把一个处理器描述与一帧
  # 的参数换成公共层 VideoProcessorState.h 的 State，再填每层的参数块与输出的
  # 参数块。C++ 只因纯逻辑头是 C++（命名空间、bool），不链接 gallium 的库；颜色
  # 空间、矩形、朝向、色度位置、bob、alpha 与滤镜的每个数都取该头的函数。
  'd3d12_video_vp_state.cpp',
   # 每帧的核对与录制（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：pfnProcessFrame 按"核对 →
   # 分流 → 平面信息 → 换算 → 派发与屏障"录进处理列表背后的 PanVK 命令缓冲；
   # 暂存、中间缓冲与参数块都取自命令分配器的临时缓冲。
   'd3d12_video_vp_record.c',
   # 分流接入点（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：本包只返回 PanVK，硬件一路的写单
   # 者在这个文件里加取值与判定。
   'd3d12_video_vp_route.c',
   # 视频处理硬件（RGA3 与 IEP2）的可用性门控（经公共层 vcore_c 判节点、0xE08
   # 与 VideoVpHw）。
   'd3d12_vp_hw.c',
   # RGA3 视频处理硬件分流：录制期预判与打包、执行期 S1 取址与提交写表。
   'd3d12_vp_rga3.c',
  # 扩展特性表四个函数（模块文档 loading/ddi-tables/）：按特性号升序的登记表
  # 逐行分派，四个函数只实现一次。填表入口在填桩之后经 d3d12_ext_features_install
  # 装上四个真函数；登记表有三行（VIDEO、着色器缓存与渲染通道），VIDEO 的报不报
  # 按设备的三类判定。
  'd3d12_ext_features.c',
  # 预编译着色器数据库的版本与能力（模块文档 cache/shader-cache/）：族名表、
  # ABI 版本与编译器版本，以及表类型 30 的 pfnShaderCacheGetCaps。
  'd3d12_asd.c',
  # 根签名（模块文档 binding/root-signature/）：三个设备核心表项与按区填表的
  # 根签名区。只算布局（根常量、根描述符与描述符表换算成推常量里的双字），
  # 不接硬件资源表。
  'd3d12_root_signature.c',
  # 描述符堆（模块文档 binding/descriptor-heaps/）：六个设备核心表项与按区填表。
  # 着色器可见堆内嵌一块内存堆，映射保持到销毁。描述符拷贝、缓冲视图、采样器
  # 与渲染目标视图的记录在后面的文件。
  'd3d12_descriptor_heap.c',
  'd3d12_descriptor_area.c',
  # 采样器（模块文档 textures/samplers/）：pfnCreateSampler 把按架构编出的 32
  # 字节硬件描述写进采样器堆的记录，另提供静态采样器的编码。
  'd3d12_sampler.c',
  # 描述符拷贝（模块文档 binding/descriptor-copy/）：两个设备核心表项。
  # 源记录的前 56 字节经 d3d12_descriptor_write 写到目的。不加锁。
  'd3d12_descriptor_copy.c',
  # 缓冲视图（模块文档 binding/buffer-views/）：CBV、原始与结构化缓冲、类型化缓冲、空视图。
  # 类型化缓冲按元素对齐写入 pack_texel_buffer。计数器地址写入辅助 16～23 字节。
  'd3d12_buffer_view.c',
  # 计算根参数的状态（模块文档 binding/root-arguments/）。
  # 设堆、设根签名、设表、设根常量、设三种根描述符、清除、重置与作废。
  # 不把状态交给 PanVK。
  'd3d12_cmd_root.c',
  # DXGI 格式到 pipe 格式与元素字节数（模块文档 textures/formats/）。
  # 能力查询与多重采样不在本文件，在 d3d12_format_support.c。设备入口不引用
  # 这两个换算函数。
  'd3d12_format.c',
  # 着色器对象（模块文档 rk3588gpu-win/docs/d3d12/shaders/compute-pso/）：计算着色器的三个
  # 设备核心表项。只校验程序头、整段复制代码进私有内存，不翻译；翻译与编译归
  # 管线状态。
  'd3d12_shader.c',
  # 运行时的着色器缓存（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/）：查与存两个
  # 入口，经设备对象末尾的回调表取值与存值，值 = 条目头（d3d12_cache_rules.h）+
  # PanVK 着色器的序列化字节。失败按未命中处理、每种原因写一行，计数在设备销毁
  # 路径写一行汇总。不包含 Vulkan 头（序列化入口按调用形状另声明）。
  'd3d12_shader_cache.c',
  # 计算管线状态（模块文档 rk3588gpu-win/docs/d3d12/shaders/compute-pso/）：三个设备核心表项。
  # 创建时从着色器对象的代码副本出发，经翻译库译成 SPIR-V，再交后端表的编译入口
  # 在内部逻辑设备上编成 Mali 二进制；对象只存编译结果与摘要。
  'd3d12_pipeline.c',
  # 图形管线状态的组装（模块文档 rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）：与上面
  # 三个表项同一个入口，按着色器句柄分路。校验参数与三类对象、两种格式；按阶段
  # 链接算两份变体键，三种状态与输入布局翻成 Vulkan 状态，两段各译一份 SPIR-V，
  # 再交后端表的图形编译入口一起编译；对象存编译结果、翻出的状态与摘要。
  'd3d12_pipeline_gfx.c',
  'd3d12_pipeline_gfx_check.c',
  # 着色器注释（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）：设备核心表
  # 第 83 项 pfnRetrieveShaderComment。管线状态各段的统计与反汇编经后端表的
  # pipeline_describe 一项交回，本文件拼文本并按两次调用约定交出。
  'd3d12_shader_comment.c',
  # 管线库对象（模块文档 rk3588gpu-win/docs/d3d12/cache/pipeline-library/）：六个设备核心表项
  # （表内下标 85～90）。条目按 DDI 的 PipelineIndex 存，一条里放该管线各阶段的
  # 缓存键与 PanVK 着色器的序列化字节；库数据 = d3d12_cache_rules.h
  # 的库头 + 各条目的长度前缀。建库带初始数据时核头、逐条核长度，头不符按
  # vkd3d-proton 的返回码失败，条目截断时丢弃并写原因。不包含 Vulkan 头（序列化
  # 入口按调用形状另声明）。
  'd3d12_pipeline_library.c',
  # 三种状态对象（模块文档 rk3588gpu-win/docs/d3d12/gfx-pipelines/state-objects/）：混合、
  # 深度模板与光栅化三组各三个设备核心表项（大小、建立、销毁）。参数结构的版本
  # 按 DDI 的 0109 表取 0010、0095 与 0102；对象只复制整份描述，不翻译。
  'd3d12_state_objects.c',
  # 输入布局对象（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/input-layout/）：三个设备核心
  # 表项（大小、建立、销毁）。对象复制元素表，不翻译；合法性规则与顶点变体键的
  # 输入表由本文件的两个纯函数给出。翻成 Vulkan 顶点输入的纯函数另编进 PanVK
  # 一侧的静态库，见下面 libd3d12_panvk_dev 的 d3d12_vertex_input_vk.c。
  'd3d12_element_layout.c',
  # 混合描述翻 Vulkan 颜色混合状态（模块文档 rk3588gpu-win/docs/d3d12/gfx-pipelines/blend/）：
  # 独立混合、因子与运算、逻辑运算、双源、alpha 转覆盖与写掩码。纯函数，不建
  # 后端对象，由图形管线状态在建立时调用。
  'd3d12_blend_vk.c',
  # 光栅化描述翻 Vulkan 光栅化状态（模块文档
  # rk3588gpu-win/docs/d3d12/gfx-pipelines/rasterizer/）：填充与剔除、正面、深度偏移与单位、
  # 深度裁剪与钳制、线光栅化、强制采样数与保守光栅化的拒绝。纯函数，不建后端
  # 对象，由图形管线状态在建立时调用。
  'd3d12_rasterizer_vk.c',
  # 深度模板描述翻 Vulkan 深度模板状态（模块文档
  # rk3588gpu-win/docs/d3d12/gfx-pipelines/depth-stencil/）：深度测试与写入、比较函数、正反面
  # 模板的运算与掩码、按面关闭模板、动态参考值与深度范围测试的拒绝。纯函数，不建
  # 后端对象，由图形管线状态在建立时调用。
  'd3d12_depth_stencil_vk.c',
  # pipelines 区的按区填表：填上面十七项（五个着色器表项、三个管线状态表项与
  # 三种状态对象的九项）；五个图形阶段的建着色器入口保持通用桩。
  'd3d12_pipeline_area.c',
  # 着色器与管线状态的参数日志（模块文档 loading/ddi-tables/ 与
  # rk3588gpu-win/docs/d3d12/shaders/compute-pso/）：两种代码头的解析与参数行的格式化，详细
  # 开关下前 8 次调用写参数全文。
  'd3d12_pipeline_trace.c',
  # DDI 签名条目合成 DXBC 签名部件（模块文档
  # rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-container/ 的签名合成）：ISG1、OSG1 与 PSG1
  # 部件的字节与读回，字段映射与语义名规则见 design.md。DXBC 容器的合成把
  # 这份字节与令牌流一起装进容器交翻译库。
  'd3d12_dxbc_signature.c',
  # DXBC 容器的合成与令牌流的声明扫描（模块文档
  # rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-container/ 的容器合成）：翻译前把令牌流与
  # 三组签名部件装进临时 DXBC 容器（头里的摘要写 DDI 的 ShaderCodeHash），
  # 扫描按指令长度走令牌流取插值模式、专有输出、强制提前深度与资源个数。
  'd3d12_dxbc_container.c',
  # DXIL 位码译成 SPIR-V（模块文档 rk3588gpu-win/docs/d3d12/shaders/dxil-to-nir/）。
  # SRV、UAV、CBV 与采样器四个回调都写出种类、空间与寄存器并拒绝。
  # 回调未安装时，翻译库把寄存器空间当作描述符集，把寄存器号当作绑定。
  'd3d12_shader_dxil.c',
  # 翻译库调用期间的 abort() 拦截（模块文档 rk3588gpu-win/docs/d3d12/shaders/dxil-spirv/
  # design.md）：库内断言失败时控制回到翻译入口，建管线失败而进程不结束。
  'd3d12_abort_guard.c',
  # DXBC 令牌流译成 SPIR-V（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-spirv/）。
  # 翻译前把令牌流与合成的 ISG1、OSG1 部件装进临时容器，交翻译库的 DXBC
  # 入口；解析之后的步骤与 DXIL 共用 d3d12_shader_dxil.c 的同一份实现。
  'd3d12_shader_dxbc.c',
  # 阶段链接与插值（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/linkage/）：由顶点输出与
  # 像素输入的签名副本算两份变体键（位置号、分量、插值方式），裁剪与剔除距离
  # 按系统值记入键，表项超过 32 项时拒绝。只读入参、解析位码，不依赖设备。
  'd3d12_shader_link.c',
  # 设备创建与销毁（模块文档 loading/device/）：设备对象就地构造在运行时给的
  # 私有内存里，保存两张回调表与保留地址范围的副本，按次序建 PanVK 一侧的四个对象
  # 并在销毁时按相反次序拆除，维护进程内的存活设备数。
  'd3d12_device.c',
  'd3d12_background.c',
  'd3d12_log.c',
  # 开关与放行（模块文档 loading/policy/）：C 接口在 d3d12_policy.h，判定与放
  # 行门在这个 C++ 文件（经 src/panfrost/win32_umd_common/ 的纯逻辑头 UmdDeny.h、
  # UmdSwitch.h，只包含、不修改，不链接 src/gallium/ 下的任何库）。写法避开 C++ 运行时（无异常、无堆分配），
  # DLL 与 C 写的单测照旧用 C 链接器。
  'd3d12_policy.cpp',
  # 内核纯函数 RkgS3dSurfCheck 的副本，见本库之前的说明。
  d3d12_s3d_calc,
  include_directories : [inc_include, inc_src,
    # 共享描述算布局用两个前端共用的 pan_wddm_shared_layout（lib/pan_layout.h
    # 经 genxml/gen_macros.h 取 Mali 纹理维度），要 panfrost 的包含目录。
    inc_panfrost],
  # 有 PanVK 一侧时设备模块的后端表默认指向它（d3d12_device_panvk.c 的
  # d3d12_device_backend_panvk）。这一位只决定默认表取哪一个，链接凡拉进
  # d3d12_device.c 的目标都要能解析那个符号，见下面的 d3d12_test_link。
  c_args : drv_inc_args +
    (d3d12_has_panvk_dev ? ['-DD3D12_WITH_PANVK_DEVICE'] : []),
  # u_format_gen.h 由 idep_mesautilformat 保证先生成。本库不链接
  # libmesa_util：换算表只使用 pipe 格式的枚举值。
  # idep_rkvcore 带公共层（src/rockchip/vcore）的包含目录、契约头的 -I（经
  # idep_rkvcodec，对 C++ 文件也生效）与寄存器库；视频事实经它取 VideoCaps.h
  # 与 C 外壳 vcore_c.h。idep_rkvenc 带编码库（src/rockchip/venc）的包含目录
  # 与库本体：视频能力回答经本前端的换算头 d3d12_video_enc_map.h 与编码库的头
  # （venc_h264.h、venc_h265.h）取同一份常量，编码器堆的块大小调它的布局函数，
  # 换算函数调它的 level 与参考帧管理函数。库本体因此被前端引用，编码库的目标
  # 文件随 DLL 的链接行进入。
  dependencies : [dxil_spirv_dep, idep_mesautilformat, idep_rkvcore,
                  idep_rkvenc, idep_rkrga3],
)

# 按架构编译的模板（模块文档 rk3588gpu-win/docs/d3d12/backend/static-link/ 的"按架构的模板"）：
# d3d12_vX_arch.c、d3d12_vX_views.c 与 d3d12_vX_sampler.c 按 -DPAN_ARCH=10、
# 12、13 各编一份静态库。d3d12_per_arch() 把标识符展开成 d3d12_v10_*、
# d3d12_v12_*、d3d12_v13_* 三套互不冲突的名字，三个架构的函数表因此各有
# 一份。做法同
# src/panfrost/vulkan/meson.build 的 panvk_per_arch_libs：同一个源文件编进多个
# 目标，每个目标带自己的 -DPAN_ARCH。选表与换算规则在 d3d12_arch.h，调用方
# 经 d3d12_arch_get() 取表，不直接引用带架构后缀的名字。
# 视图与采样器编码要 genxml 的打包头（idep_pan_packers）和 panfrost 的头
# （inc_panfrost）。pan_format.h 还要 mesautil，pan_kmod.h 要 libdrm 的包含
# 路径。符号 pan_buffer_texture_emit 与格式表在 libpanfrost_lib 里，由链接这
# 三份库的可执行文件解析；本静态库不把它们链进来。采样器一项不引 PanVK 一侧的
# 符号，打包与翻转比较函数都是头文件里的内联函数。
d3d12_umd_arch_libs = []
d3d12_build_archs = d3d12_strip_arch_libs ? [10] : [10, 12, 13]
foreach arch : d3d12_build_archs
  d3d12_umd_arch_libs += static_library(
    'd3d12umd_arch_v@0@'.format(arch),
    ['d3d12_vX_arch.c', 'd3d12_vX_views.c', 'd3d12_vX_sampler.c'],
    include_directories : [inc_include, inc_src, inc_panfrost],
    c_args : ['-DPAN_ARCH=@0@'.format(arch)],
    dependencies : [idep_pan_packers, idep_mesautil, dep_libdrm],
  )
endforeach

# 前端调 d3d12_arch_get() 取表，三次引用分别落在三份静态库里，因此链接前端
# 的每个可执行文件（DLL 与单测）都要一并链接上面这三份库。

# 导出表：仅 OpenAdapter12（d3d12umd.def.in，写法同 targets/d3d10umd 的 d3d10.def）。
# gen_vs_module_defs.py 只在 gcc 且不是 clang 的 32 位构建保留 stdcall 后缀 @4。本工程
# 用 clang-cl（MSVC 的 ABI），三个架构生成的 .def 都不带 @4；x86 上由链接器把未修饰的
# 名字对到 _OpenAdapter12@4。
d3d12umd_def = custom_target(
  'd3d12umd.def',
  input : 'd3d12umd.def.in',
  output : 'd3d12umd.def',
  command : gen_vs_module_defs_normal_command,
)

# 版本资源在交叉构建档（ARM64、x86）与 PC 的 x64 原生档都编。x64 实体进驱动包，由
# 垫片的 ARM64EC 视图装进 x64 进程；没有资源时开发板读不出它的文件版本。x64 原生档的
# native file（rk3588gpu-win 的 mesa/cross/win-x64-clangcl.ini）写了 windres = llvm-rc，
# meson 用 llvm-rc 编 .rc。没写 windres 时 meson 退回 rc.exe 包装，把 clang-cl 的
# --target 当成 rc.exe 的参数报 RC1106（targets/d3d10umd/meson.build 的注释）。
d3d12_objects = []
if host_machine.system() == 'windows' and (meson.is_cross_build() or
                                           host_machine.cpu_family() == 'x86_64')
  d3d12_rc_conf = configuration_data()
  d3d12_rc_conf.set('VER_MAJOR', d3d12_ver[0])
  d3d12_rc_conf.set('VER_MINOR', d3d12_ver.length() > 1 ? d3d12_ver[1] : '0')
  d3d12_rc_conf.set('VER_PATCH', d3d12_ver.length() > 2 ? d3d12_ver[2] : '0')
  d3d12_rc_conf.set('VER_BUILD', '0')
  d3d12_rc_conf.set('MESA_VERSION', meson.project_version())
  d3d12_rc = configure_file(
    input : 'rk3588gpu_umd12.rc.in',
    output : 'rk3588gpu_umd12.rc',
    configuration : d3d12_rc_conf,
  )
  d3d12_objects += import('windows').compile_resources(d3d12_rc)
endif

# PanVK 的静态库由 src/panfrost/vulkan/meson.build 定义，本目录在它之后进入，因此
# 变量可见。当 Vulkan 驱动没有编出来时（-Dvulkan-drivers 不含 panfrost），该变量
# 不存在，此时 DLL 与拆分前一样不链接 PanVK。
d3d12_panvk_link = []
if is_variable('libpanvk')
  d3d12_panvk_link += libpanvk
endif

# 内部设备（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/）：PanVK 的内部实例、物理设备
# 与逻辑设备（源文件在 src/panfrost/vulkan/panvk_d3d12_device.c），以及设备模块
# 背后那张真的后端表（d3d12_device_panvk.c，与按节分开的 d3d12_memory_panvk.c、
# d3d12_shader_panvk.c、d3d12_queue_panvk.c、d3d12_bind_panvk.c、
# d3d12_cmd_panvk.c 与 d3d12_texture_panvk.c 等）；PanVK 一侧的 GPU 队列入口在
# src/panfrost/vulkan/panvk_d3d12_queue.c，命令池与命令缓冲的入口在
# src/panfrost/vulkan/panvk_d3d12_cmd.c，图像互通与格式能力的五个入口在
# src/panfrost/vulkan/panvk_d3d12_image.c（模块文档
# rk3588gpu-win/docs/d3d12/textures/image-interop/），呈现一节的 blit 入口在
# src/panfrost/vulkan/panvk_d3d12_present.c（模块文档
# rk3588gpu-win/docs/d3d12/present/dxgi-ddi/），内存对象互通的入口在
# src/panfrost/vulkan/panvk_d3d12_memory.c（模块文档
# rk3588gpu-win/docs/d3d12/memory/memory-interop/），光线追踪一节的构建与拷贝入口在
# src/panfrost/vulkan/panvk_d3d12_rt.c（模块文档
# rk3588gpu-win/docs/d3d12/advanced/raytracing/）。
# 这些文件只给 D3D12 前端用，因此单独编成一份静态库、不并进 libpanvk：Vulkan
# 驱动那一档的编译单元一个也不多。
# 包含路径与编译参数照 libpanvk（PanVK 的头要 src/panfrost 与 vulkan 目录）。
libd3d12_panvk_dev = []
# 全部单测与链接行共用的依赖：有 PanVK 一侧时在下面补 PanVK 的整条依赖链。
d3d12_panvk_dev_deps = []
d3d12_panvk_dev_link = []
if d3d12_has_panvk_dev
  libd3d12_panvk_dev += static_library(
    'd3d12_panvk_dev',
    files('../vulkan/panvk_d3d12_device.c', '../vulkan/panvk_d3d12_queue.c',
          '../vulkan/panvk_d3d12_cmd.c',
          '../vulkan/panvk_d3d12_image.c',
          # 内存对象互通（模块文档 rk3588gpu-win/docs/d3d12/memory/memory-interop/）：由
          # 运行时的堆分配建 PanVK 内存对象。只被 D3D12 驱动调用；只经 PanVK 的公共
          # 入口，不读按架构展开的结构，编进这一份（不定义 PAN_ARCH）。内部接口单测
          # D12-PVK-API 经 d3d12_panvk_dev_link 链接它，不再登记在 libpanvk 里。
          '../vulkan/panvk_d3d12_memory.c',
          # 后端表"光线追踪"一节的 PanVK 一侧（模块文档
          # rk3588gpu-win/docs/d3d12/advanced/raytracing/）：加速结构的构建与拷贝。只被
          # D3D12 驱动调用；经设备分发表调公共运行时，不读按架构展开的结构，编进这一份
          # （不定义 PAN_ARCH，与它在 libpanvk 里的编法相同）。内部接口单测同样经
          # d3d12_panvk_dev_link 链接它。
          '../vulkan/panvk_d3d12_rt.c',
          # 稀疏一节（模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/ 与
          # rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）：保留资源的 PanVK 稀疏对象、布局与
          # 格式属性、稀疏特性，以及排在队列完成点之后的绑定。只用 PanVK 的稀疏
          # 入口，不读按架构展开的结构，编进这一份。
          '../vulkan/panvk_d3d12_sparse.c',
          'd3d12_device_panvk.c', 'd3d12_memory_panvk.c',
          'd3d12_shader_panvk.c', 'd3d12_queue_panvk.c', 'd3d12_bind_panvk.c',
          'd3d12_cmd_panvk.c', 'd3d12_texture_panvk.c',
          # 不连适配器的编译设备（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 的
          # "编译设备"）：离线传输上建 kmod 设备与内部 PanVK 设备，前端设备对象
          # 供编译器插件建着色器与管线状态、查能力用。读离线传输与 PanVK 的入口，
          # 编进这一份（带 PanVK 的包含路径）。
          'd3d12_compile_device.c',
          # 后端表"稀疏"一节：前端结构换成 PanVK 一侧的结构再转交，纯换算与
          # 转交，编进这一份。
          'd3d12_tile_panvk.c',
          # 平铺资源层级 2 的着色器降级（模块文档 rk3588gpu-win/docs/d3d12/tiled/tier2/）：只改
          # NIR、不含 Vulkan 头，要 NIR 的依赖，前端库不带 NIR，因此编进这一份；
          # 由 d3d12_shader_panvk.c 登记给 PanVK 一侧的编译入口。
          'd3d12_nir_lower_tiled.c',
          # 视频子表两项（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/ 与
          # rk3588gpu-win/docs/video/d3d12-video/resources/）：堆的分配到 32 位视频
          # 地址的映射与解映射，经 kmod 的视频一层；命令缓冲按设备一块、只为
          # 映射的分页队列与同步对象。kmod 设备经 d3d12_panvk_kmod_device（同在
          # 这一份的 d3d12_present_panvk.c）取，与下面的视频队列一起编进这一份。
          'd3d12_video_res_panvk.c',
          # 视频队列的上下文组三项（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/
          # 与 rk3588gpu-win/docs/video/d3d12-video/）：按计划在一个区段内建齐视频上下文、三条
          # 栅栏与伴随 PanVK 队列，拆时按相反次序；调 PanVK 的内部建队列入口与
          # panvk_d3d12.h 的设备入口（kmod 设备、进程 VM、内部 BO），因此编进这一份。
          'd3d12_video_queue_panvk.c',
          # 编码记录的执行（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：工作线程的一帧与
          # 0xE0A 取结果。后者要设备的 kmod 设备，与上面的视频队列同一取法
          # （d3d12_panvk_kmod_device），因此也编进这一份。
          'd3d12_video_enc_exec.c',
          # IEP2 视频处理会话对象：编进 libd3d12_panvk_dev，执行路径经
          # d3d12_panvk_kmod_device 取 kmod 设备调 K5 与 K6。
          'd3d12_vp_iep2.c',
          # 绘制一节的开通道三项（渲染通道的开始与结束、通道内清附件，模块
          # 文档 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/）：只经设备分发表
          # 录命令，不读按架构展开的结构，编进这一份（不定义 PAN_ARCH）。
          '../vulkan/panvk_d3d12_draw.c',
          # 后端表"绘制"一节的十五项（模块文档 rk3588gpu-win/docs/d3d12/render-targets/
          # pass-inference/ 与 rk3588gpu-win/docs/d3d12/draw/draws/）：前端结构换成 Vulkan
          # 结构再转给 panvk_d3d12_draw.c，纯换算与转交，编进这一份。
          'd3d12_draw_panvk.c',
          # 呈现一节的 blit 一项（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/）：前端
          # 结构换成 VkImageBlit2 再转给 PanVK 一侧的 blit 入口，纯换算与转交，
          # 编进这一份。
          'd3d12_present_panvk.c',
          # 呈现一节的 blit 入口（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/）：只经
          # 设备分发表录 CmdBlitImage2，不读按架构展开的结构，编进这一份（不定义
          # PAN_ARCH）。
          '../vulkan/panvk_d3d12_present.c',
          # Blt 类呈现的拷贝程序（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）：
          # 在内部逻辑设备上建一块可执行 BO，由与 D3D 用户态驱动共用的拷贝程序编译并
          # 写入三个计算变体与三段模板流，再经 kmod 的组 Escape 0xC41 登记给队列的内核
          # 上下文。只用内部 BO 与 kmod 设备，不读按架构展开的结构，编进这一份。拷贝程序
          # 本体在 libpanfrost_present_kit（src/panfrost/present_kit/，自己按 v10 打包
          # 描述符），经下面的 d3d12_panvk_dev_link 链入。
          '../vulkan/panvk_d3d12_present_kit.c',
          # 输入布局翻成 Vulkan 的顶点输入（模块文档
          # rk3588gpu-win/docs/d3d12/gfx-shaders/input-layout/）：纯函数，输出
          # VkVertexInputBindingDescription、VkVertexInputAttributeDescription 与
          # VkVertexInputBindingDivisorDescription。格式经 d3d12_format_to_pipe 与
          # d3d12_panvk_vk_format（d3d12_panvk_backend.h，pipe 到 VkFormat 的唯一
          # 一步）换算，要 Vulkan 头，因此本文件编进这一份（它的包含路径与依赖带
          # Vulkan 工具库），前端库不带 Vulkan 头。
          'd3d12_vertex_input_vk.c'),
    # 生成头只为先于编译生成而列进源文件（.h 不参与编译），做法同 vulkan/meson.build
    # 的 libpanvk：panvk_entrypoints.h 给三个 panvk_d3d12_*.c 与 panvk_d3d12_sparse.c
    # 取 ICD 入口的原型，只列 [0]（写成整个 custom_target 会把 panvk_entrypoints.c 在
    # 本库再编一份，入口表与 libpanvk 重复定义）；bvh_spv 是 panvk_d3d12_rt.c 包含的
    # bvh/copy.spv.h 那一组。
    panvk_entrypoints[0],
    bvh_spv,
    include_directories : [
      inc_include,
      inc_src,
      inc_panfrost,
      include_directories('../vulkan'),
    ],
    c_args : [no_override_init_args] + drv_inc_args,
    # 编译用的依赖与 libpanvk 相同（panvk_device.h 连同 nir 与打包器的生成头）；
    # 整库链接的两个依赖（idep_vulkan_runtime、idep_vulkan_wsi）照 libpanvk 的做法
    # 留给链接方，见下面的 d3d12_panvk_dev_deps。
    dependencies : [
      dep_libdrm,
      idep_nir,
      idep_pan_packers,
      panvk_deps,
      idep_vulkan_util,
      idep_vulkan_runtime_headers,
      idep_vulkan_wsi_headers,
      idep_mesautil,
      idep_rkvenc,
      # 编码执行（d3d12_video_enc_exec.c）用 vcore 的码率状态与 POC 类型 2 改写
      # （vcore_encode.h）。
      idep_rkvcore,
      idep_rkiep2,
    ],
  )
  # 着色器编译入口与外部描述符集（模块文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/、
  # rk3588gpu-win/docs/d3d12/binding/heap-tables/）：
  # src/panfrost/vulkan/panvk_d3d12_shader.c 与 panvk_d3d12_bind.c。
  # 两个文件包含的 PanVK 头不定义 PAN_ARCH 就报错，因此这一份单独编、带上
  # -DPAN_ARCH。取 10。
  # 这份库按 v10 的布局读 PanVK 对象：panvk_d3d12_shader.c 读 struct panvk_shader
  # 的大小、variants 的偏移与变体里 info、cs、desc_info、bin_size 的偏移，
  # panvk_d3d12_bind.c 读写 struct panvk_descriptor_set 的 pool、layout、descs、
  # dyn_bufs、desc_count（与集合大小、布局的 desc_count 与 dyn_buf_count），
  # panvk_d3d12_view.c 读 struct panvk_image_view 的 descs。偏移由
  # src/panfrost/vulkan/panvk_vX_d3d12_layout_check.c 在每个架构上断言（登记在
  # vulkan/meson.build 的 common_per_arch_files，v10、v12、v13 的库各编一份，与
  # v10 实测值不同即编译失败）。断言只在 Windows 档（_WIN32，MSVC ABI）执行，期望值
  # 是 x86_64、aarch64、i686 三个 windows-msvc 目标上量的；Linux 档（如
  # panthor-linux-guest）不核对：struct pan_earlyzs_state 的位域布局与 gcc 下
  # ENUM_PACKED 的 nir_alu_type 都与 MSVC ABI 不同，结构偏移另是一套，这份库也不在
  # Linux 上编。变体的大小在 v10 与 v12、v13 上不同（变体末尾的 spds 联合），按下标
  # 取软件变体 variants[1] 只在 v10 上对，见那个文件的说明。
  # 读命令缓冲的入口另核运行中的架构是 v10，不是时返回假：命令缓冲按这份库的
  # v10 布局读取。假 kmod 设备与开发板都是 v10，因此只编一次。
  # 不并进上面那份库：那份的文件都按未定义 PAN_ARCH 编，两种编法展开的头不同，
  # 合在一起以后改一处会牵连另一处。链接行与上面那份相同。
  # 命令一节的绑定计算着色器入口（panvk_d3d12_cmd_shader.c）同样要读
  # struct panvk_shader 的布局（取 vk 成员交 shader_ops 绑定），编进这一份，
  # 理由同 panvk_d3d12_shader.c。
  # 纹理一节的建视图入口（panvk_d3d12_view.c）要读 struct panvk_image_view 的
  # descs，那一头要求先定义 PAN_ARCH，编进这一份。descs 的成员与
  # mali_texture_packed（32 字节）在 v10、v12、v13 上相同（genxml 三个版本的
  # Texture 结构逐字段一致，panvk_image_view.h 的条件编译只分 PAN_ARCH>=9 与
  # 更早），与 bind.c 同理只编 v10。
  libd3d12_panvk_dev += static_library(
    'd3d12_panvk_dev_shader',
    files('../vulkan/panvk_d3d12_shader.c', '../vulkan/panvk_d3d12_bind.c',
          '../vulkan/panvk_d3d12_cmd_shader.c',
          '../vulkan/panvk_d3d12_view.c',
          # 设与清除谓词（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）：读写每架构
          # 的命令缓冲状态（cond_render 与 cond_render_cover_meta），编进这一份的
          # 理由与 panvk_d3d12_bind.c 相同。
          '../vulkan/panvk_d3d12_predicate.c',
          # 间接执行的逐条展开与守卫（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）：
          # 读写每架构的命令缓冲状态（istat、cond_render.guard、push_constants），
          # 编进这一份的理由与 panvk_d3d12_predicate.c 相同。
          '../vulkan/panvk_d3d12_istat.c',
          # 图形两段的编译入口（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/）：
          # 读 struct panvk_shader 与变体的布局、按绘制路径的判据取硬件变体与点
          # 大小一位，编进这一份的理由与 panvk_d3d12_shader.c 相同。
          '../vulkan/panvk_d3d12_gfx_shader.c',
          # 按流输出表在 NIR 上建 nir_xfb_info（模块文档
          # rk3588gpu-win/docs/d3d12/gs-tess-so/stream-output/）：只改给出的 NIR，不读 PanVK 的
          # 按架构结构，与上面的编译入口同编进这一份，供它调。
          '../vulkan/panvk_d3d12_xfb.c',
          # 绘制一节的绑定图形两段着色器入口（模块文档
          # rk3588gpu-win/docs/d3d12/draw/draws/）：读 struct panvk_shader 的布局（取 vk 成员
          # 交 shader_ops 绑定），编进这一份的理由与 panvk_d3d12_cmd_shader.c
          # 相同。设状态的入口不经着色器对象，在 libd3d12_panvk_dev 的
          # panvk_d3d12_draw.c。
          '../vulkan/panvk_d3d12_draw_shader.c',
          # 呈现取队列的内核组号（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）：
          # 读 CSF 的 struct panvk_gpu_queue（csf/panvk_queue.h 要求先定义
          # PAN_ARCH），v10、v12、v13 共用那一份头，编进这一份的理由与
          # panvk_d3d12_bind.c 相同。
          '../vulkan/panvk_d3d12_queue_group.c',
          # 着色器缓存与管线库共用的序列化接口（模块文档
          # rk3588gpu-win/docs/d3d12/cache/shader-cache/）：读 struct panvk_shader 的 vk 成员
          # 交运行时的 GetShaderBinaryDataEXT 与 CreateShadersEXT，编进这一份的
          # 理由与 panvk_d3d12_shader.c 相同。
          '../vulkan/panvk_d3d12_shader_cache.c',
          # 光追管线一节（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）：每段 SPIR-V
          # 经 panvk_d3d12_shader_spirv_to_nir_raw 转成 NIR 之后建光追管线或管线库。
          # 编进这一份是因为它调 panvk_d3d12_shader.c 的两个入口（本份与它同一个
          # 静态库），不进 libpanvk：那一份同时供 Vulkan 驱动那一档链接，里面没有
          # 那两个入口。
          '../vulkan/panvk_d3d12_rt_pipeline.c'),
    include_directories : [
      inc_include,
      inc_src,
      inc_panfrost,
      include_directories('../vulkan'),
    ],
    c_args : [no_override_init_args, '-DPAN_ARCH=10'] + drv_inc_args,
    dependencies : [
      dep_libdrm,
      idep_nir,
      idep_pan_packers,
      panvk_deps,
      idep_vulkan_util,
      idep_vulkan_runtime_headers,
      idep_vulkan_wsi_headers,
      idep_mesautil,
    ],
  )
  # 静态库的编译只用到上面几个依赖；链进可执行文件时还要 PanVK 自己的整条依赖链
  # （与 Vulkan 驱动那一档的链接行相同），外加 kmod 后端与 panfrost 的共用库：
  # 物理设备的型号、格式表、核心数与 kmod 设备都在这几份库里。
  d3d12_panvk_dev_deps += libpanvk_link_deps + [idep_rkiep2]
  d3d12_panvk_dev_link += libd3d12_panvk_dev + panvk_per_arch_libs + [
    libpankmod_lib,
    libpankmod_fence_link,
    libpanfrost_shared,
    libpanfrost_decode,
    libpanfrost_lib,
    libpanfrost_present_kit,
    libpanfrost_compiler,
    libpoly_nir,
  ]
endif

# 链接行：前端库、三份按架构的模板、PanVK 的静态库，以及 PanVK 一侧的内部设备与
# 后端表。设备模块的后端表指向 d3d12_device_backend_panvk，建设备时依次调它建
# kmod 设备、内部实例、物理设备与逻辑设备，因此这几份库与 PanVK 的整条依赖链都要
# 进链接行（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/）。
# Windows 上另编本 DLL 自己的 DllMain（装载时设置私有 CRT 实例的错误输出，见
# d3d12_dllmain.c）。它只进 DLL，不进前端静态库：单测程序链接前端库，不应带上它。
d3d12_dll_sources = []
d3d12_dll_deps = []
if with_win32_crt
  d3d12_dll_sources += files('d3d12_dllmain.c')
  d3d12_dll_deps += idep_mesa_win32_crt
endif
rk3588gpu_umd12 = shared_library(
  'rk3588gpu_umd12',
  d3d12_dll_sources,
  objects : d3d12_objects,
  vs_module_defs : d3d12umd_def,
  include_directories : [inc_include, inc_src, inc_panfrost],
  link_with : [libd3d12umd_fe] + d3d12_umd_arch_libs + d3d12_panvk_link + d3d12_panvk_dev_link,
  # 翻译库是 C++。d3d12_shader_dxil.c 调用它之后，DLL 改用 C++ 链接器，
  # 否则链接时找不到 C++ 运行时。依赖把翻译库放进链接行。
  link_language : 'cpp',
  # 视频一侧的三个库：解码寄存器库（rkvcodec）、编码写表库（rkvenc）与前端公共层
  # （rkvcore，含解码器公共层与给 C 前端用的 C 外壳 vcore_c.h）。D3D12 的视频入口还
  # 没有调用者，静态库里没有被引用的目标文件不进链接行，DLL 的大小与导出不变。
  dependencies : d3d12_panvk_dev_deps + d3d12_dll_deps +
                 [dxil_spirv_dep, idep_rkvcodec, idep_rkvenc, idep_rkvcore,
                  idep_rkrga3, idep_rkiep2],
  name_prefix : '',
  install : false,
)

# 编译器插件（模块文档 rk3588gpu-win/docs/d3d12/cache/compiler-plugin/）：独立的 DLL，只导出
# D3D12OpenCompilerDDI。链接行与 rk3588gpu_umd12 同一组前端与 PanVK 静态库：插件与
# 用户态驱动共用同一份前端（能力回答、格式与多重采样、编译设备建在 lib/kmod 的离线
# 传输上），编出的二进制与能力回答因此与驱动同源。不链接用户态驱动的 DllMain 包装
# （d3d12_dllmain.c 只服务那个 DLL），插件用 CRT 自己的 DllMain。
# 导出表只有一项（rk3588gpu_d3d12plugin.def.in）；静态库里用户态驱动的入口目标文件
# 只有被引用时才进链接行，导出仍只有这一项。
# x64 与 ARM64 都编，x86 不编：调用插件的是 64 位的编译运行时与命令行工具。
d3d12_plugin_def = custom_target(
  'rk3588gpu_d3d12plugin.def',
  input : 'rk3588gpu_d3d12plugin.def.in',
  output : 'rk3588gpu_d3d12plugin.def',
  command : gen_vs_module_defs_normal_command,
)

# 版本资源的编译条件比 rk3588gpu_umd12 窄：插件只在交叉构建档（ARM64）编 .rc，PC 的
# x64 原生档的插件实体不带版本资源（rk3588gpu_umd12 的 x64 原生档按上面的链接行说明
# 也编版本资源，两者条件不同）。
d3d12_plugin_objects = []
if host_machine.system() == 'windows' and meson.is_cross_build()
  d3d12_plugin_rc_conf = configuration_data()
  d3d12_plugin_rc_conf.set('VER_MAJOR', d3d12_ver[0])
  d3d12_plugin_rc_conf.set('VER_MINOR', d3d12_ver.length() > 1 ? d3d12_ver[1] : '0')
  d3d12_plugin_rc_conf.set('VER_PATCH', d3d12_ver.length() > 2 ? d3d12_ver[2] : '0')
  d3d12_plugin_rc_conf.set('VER_BUILD', '0')
  d3d12_plugin_rc_conf.set('MESA_VERSION', meson.project_version())
  d3d12_plugin_rc = configure_file(
    input : 'rk3588gpu_d3d12plugin.rc.in',
    output : 'rk3588gpu_d3d12plugin.rc',
    configuration : d3d12_plugin_rc_conf,
  )
  d3d12_plugin_objects += import('windows').compile_resources(d3d12_plugin_rc)
endif

rk3588gpu_d3d12plugin = []
if host_machine.cpu_family() in ['x86_64', 'aarch64']
  rk3588gpu_d3d12plugin = shared_library(
    'rk3588gpu_d3d12plugin',
    files('plugin/d3d12_plugin.c', 'plugin/d3d12_plugin_caps.c',
          'plugin/d3d12_plugin_compile.c'),
    objects : d3d12_plugin_objects,
    vs_module_defs : d3d12_plugin_def,
    include_directories : [inc_include, inc_src, inc_panfrost],
    link_with : [libd3d12umd_fe] + d3d12_umd_arch_libs + d3d12_panvk_link + d3d12_panvk_dev_link,
    link_language : 'cpp',
    dependencies : d3d12_panvk_dev_deps +
                   [dxil_spirv_dep, idep_rkvcodec, idep_rkvenc, idep_rkvcore],
    name_prefix : '',
    install : false,
  )
endif

# 单测只在 x64 与 x86 档运行（arm64 交叉档 needs_exe_wrapper，meson test 不可用；
# x86 交叉档的 needs_exe_wrapper 为 false，32 位程序在电脑上直接运行）；用例
# 名称与套件按模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md：名称用被测模块
# 的文档号，全部放进 d3d12 套件；另按文档号的中模块放进 d3d12-<中模块小写> 套件
# （例如 D12-CMD-* 进 d3d12-cmd，VID-D12V-* 进 d3d12-video），改动只涉及一个
# 中模块时用 meson test --suite 只运行这一套。前端要 <d3d12umddi.h>（普通 SDK 没有），只在
# WDK 头进了 INCLUDE 的档（rk3588gpu-win 的 mesa\build.ps1 -D3d12）才编。

# 用例的链接行：前端库加 PanVK 一侧的库（libpanvk 与内部设备那一份）。带 PanVK 一侧
# 时 d3d12_device.c 的后端表指向 d3d12_device_backend_panvk，凡拉进它（经设备模块或
# 适配器入口）的用例都要能解析那个符号与它调的 PanVK 函数，因此全部用例统一带上，
# 省得按用例逐个判断拉了哪些目标文件。用例一律经 d3d12_device_set_backend_for_test
# 换成假后端，PC 上不建真的设备。
d3d12_test_link = [libd3d12umd_fe] + d3d12_umd_arch_libs + \
  d3d12_panvk_link + d3d12_panvk_dev_link

if with_tests and host_machine.cpu_family() in ['x86_64', 'x86']
  # 编译器插件（模块文档 rk3588gpu-win/docs/d3d12/cache/compiler-plugin/）：插件源文件直接编进
  # 用例，与构建出的 DLL 是同一份；能力回答与格式查询的对照基准是假 kmod 设备上的
  # 用户态驱动（开发板参数），不取离线传输自己。另有一例 LoadLibrary 加载构建出的
  # rk3588gpu_d3d12plugin.dll，DLL 不在 exe 旁边时跳过该例。插件只编 x64 与 ARM64，
  # 用例只在 x64 上运行。
  if host_machine.cpu_family() == 'x86_64'
    test(
      'D12-CACH-PLUGIN',
      executable(
        'd3d12_plugin_test',
        files('tests/d3d12_plugin_test.c', 'tests/d3d12_fake_compiler_rt.c',
              'tests/d3d12_fake_kmod.c', 'plugin/d3d12_plugin.c',
              'plugin/d3d12_plugin_caps.c',
              'plugin/d3d12_plugin_compile.c'),
        include_directories : [
          inc_include,
          inc_src,
          inc_panfrost,
          include_directories('../vulkan'),
        ],
        c_args : [no_override_init_args] + drv_inc_args,
        link_with : d3d12_test_link,
        dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
        link_language : 'cpp',
      ),
      suite : ['d3d12', 'd3d12-cach'],
      depends : rk3588gpu_d3d12plugin,
    )
    # 插件与用户态驱动的端到端用例：插件把值与键交进假编译运行时的会话，用户态
    # 驱动（假 kmod 设备、启用 0118）用同样的输入建同样的管线状态并按同一个键
    # 取用。全套语料与两个编译单测的同一张表，只 x64 host。
    test(
      'D12-CACH-PLUGIN-E2E',
      executable(
        'd3d12_plugin_e2e_test',
        files('tests/d3d12_plugin_e2e_test.c',
              'tests/d3d12_fake_compiler_rt.c', 'tests/d3d12_fake_kmod.c',
              'plugin/d3d12_plugin.c', 'plugin/d3d12_plugin_caps.c',
              'plugin/d3d12_plugin_compile.c'),
        include_directories : [
          inc_include,
          inc_src,
          inc_panfrost,
          include_directories('../vulkan'),
        ],
        c_args : [no_override_init_args] + drv_inc_args,
        link_with : d3d12_test_link,
        dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
        link_language : 'cpp',
      ),
      suite : ['d3d12', 'd3d12-cach'],
      depends : rk3588gpu_d3d12plugin,
    )
  endif
endif

# rk3588gpu-win：其余单测登记在 tests/meson.build，用到上面的 d3d12_test_link，进入点要在它之后；
# 编译器插件两例留在这里，因为其中一例在 exe 旁边找构建出的 rk3588gpu_d3d12plugin.dll。
subdir('tests')
