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
  # （d3d12_cmd_list.c）。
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
  # 视频事实（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：适配器第一次被要视频能力或扩展特性
  # 时经 gdi32 读一次（认本 GPU 的 KMT 适配器、节点元数据的节点映射、四个专利
  # 开关、0xE08 与实验开关），此后只读不改。C++ 的实现经 d3d10umd 的纯逻辑头
  # （UmdPolicy.h、AdapterPvQuery.h）与公共层（VideoCaps.h、C 外壳 vcore_c.h），
  # 不链接 gallium 的任何库（与 d3d12_policy.cpp 同一口径）。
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
  # 行门在这个 C++ 文件（经 d3d10umd 的纯逻辑头 UmdPolicy.h，只包含、不修改，
  # 不链接 src/gallium/ 下的任何库）。写法避开 C++ 运行时（无异常、无堆分配），
  # DLL 与 C 写的单测照旧用 C 链接器。
  'd3d12_policy.cpp',
  # 内核纯函数 RkgS3dSurfCheck 的副本，见本库之前的说明。
  d3d12_s3d_calc,
  include_directories : [inc_include, inc_src,
    # 共享描述算布局用两个前端共用的 pan_wddm_shared_layout（lib/pan_layout.h
    # 经 genxml/gen_macros.h 取 Mali 纹理维度），要 panfrost 的包含目录。
    inc_panfrost,
    # d3d10umd 的纯逻辑头目录（UmdPolicy.h、AdapterPvQuery.h）：视频事实包含的
    # 公共层 VideoCaps.h 在文件里按同目录包含 UmdPolicy.h，idep_rkvcore 不导出
    # d3d10umd 的目录（见 src/rockchip/vcore/meson.build 的说明），本库自己给。
    include_directories('../../gallium/frontends/d3d10umd')],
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
  # 与库本体：视频能力回答经它的头（venc_d3d12.h、venc_h264.h、venc_h265.h）
  # 取同一份常量，编码器堆的块大小调它的布局函数，视频能力回答也调它的 level
  # 换算函数。库本体因此被前端引用，编码库的目标文件随 DLL 的链接行进入。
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
# rk3588gpu-win/docs/d3d12/present/dxgi-ddi/）。
# 这些文件只给 D3D12 前端用，因此单独编成一份静态库、不并进 libpanvk：Vulkan
# 驱动那一档的编译单元一个也不多。
# 包含路径与编译参数照 libpanvk（PanVK 的头要 src/panfrost 与 vulkan 目录）。
libd3d12_panvk_dev = []
# 前端头 d3d12_pipeline_gfx.h 经 d3d12_cache_link.h、d3d12_cache_rules.h 包含翻译库的 C 头
# dxil_spirv_c.h（只取版本号宏），编假后端 tests/d3d12_fake_backend.c 的每个单测因此都要它的
# 包含路径。放进全部单测与链接行共用的这一份依赖，不逐个目标补；只带包含路径，不带静态库。
d3d12_panvk_dev_deps = [dxil_spirv_headers_dep]
d3d12_panvk_dev_link = []
if d3d12_has_panvk_dev
  libd3d12_panvk_dev += static_library(
    'd3d12_panvk_dev',
    files('../vulkan/panvk_d3d12_device.c', '../vulkan/panvk_d3d12_queue.c',
          '../vulkan/panvk_d3d12_cmd.c',
          '../vulkan/panvk_d3d12_image.c',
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
          # 映射的分页队列与同步对象。读物理设备的 kmod 一项，因此编进这一份
          # （带 PanVK 的包含路径）。
          'd3d12_video_res_panvk.c',
          # 视频队列的上下文组三项（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/
          # 与 rk3588gpu-win/docs/video/d3d12-video/）：按计划在一个区段内建齐视频上下文、三条
          # 栅栏与伴随 PanVK 队列，拆时按相反次序；读物理设备的 kmod 一项并调
          # PanVK 的内部建队列入口，因此编进这一份（带 PanVK 的包含路径）。
          'd3d12_video_queue_panvk.c',
          # 编码记录的执行（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：工作线程的一帧与
          # 0xE0A 取结果。后者读物理设备的 kmod 一项，与上面的视频队列同一取法，
          # 因此也编进这一份。
          'd3d12_video_enc_exec.c',
          # IEP2 视频处理会话对象：编进 libd3d12_panvk_dev，供后续执行路径直接访问
          # dev->kmod_device / physical_device->kmod.dev 调 K5 与 K6。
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
          # 在内部逻辑设备上建一块可执行 BO，由与 D3D 用户态驱动共用的
          # pan_present_kit.c 编译并写入三个计算变体与三段模板流，再经 kmod 的
          # 组 Escape 0xC41 登记给队列的内核上下文。只用内部 BO 与 kmod 设备，
          # 不读按架构展开的结构，编进这一份；pan_present_kit.c 自己按 v10 打包
          # 描述符。
          '../vulkan/panvk_d3d12_present_kit.c',
          '../lib/kmod/pan_present_kit.c',
          # 输入布局翻成 Vulkan 的顶点输入（模块文档
          # rk3588gpu-win/docs/d3d12/gfx-shaders/input-layout/）：纯函数，输出
          # VkVertexInputBindingDescription、VkVertexInputAttributeDescription 与
          # VkVertexInputBindingDivisorDescription。格式经 d3d12_format_to_pipe 与
          # d3d12_panvk_vk_format（d3d12_panvk_backend.h，pipe 到 VkFormat 的唯一
          # 一步）换算，要 Vulkan 头，因此本文件编进这一份（它的包含路径与依赖带
          # Vulkan 工具库），前端库不带 Vulkan 头。
          'd3d12_vertex_input_vk.c'),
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
      idep_rkiep2,
      # 编译设备交出缓存键与值（模块文档 rk3588gpu-win/docs/d3d12/cache/compiler-plugin/）：
      # d3d12_cache_rules.h 只取翻译库 C 头的三个版本号宏，因此只要包含路径，
      # 不带翻译库的静态库（与单测的 dxil_spirv_headers_dep 同一份）。
      dxil_spirv_headers_dep,
    ],
  )
  # 着色器编译入口与外部描述符集（模块文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/、
  # rk3588gpu-win/docs/d3d12/binding/heap-tables/）：
  # src/panfrost/vulkan/panvk_d3d12_shader.c 与 panvk_d3d12_bind.c。
  # 两个文件包含的 PanVK 头不定义 PAN_ARCH 就报错，因此这一份单独编、带上
  # -DPAN_ARCH。取 10。
  # panvk_d3d12_shader.c 读到的字段不随这个取值变化：v10、v12、v13 上
  # struct panvk_shader 都是 312 字节、variants 的偏移都是 312，变体里 info、
  # cs 与 bin_size 的偏移也都相同（0、2024、2456）；code_mem 无条件存在，
  # PAN_ARCH 的条件编译只改变它之后的 rsd 与 spd/spds，这些字段不读。
  # panvk_d3d12_bind.c 读写的 struct panvk_descriptor_set 字段（pool、layout、
  # descs、dyn_bufs、desc_count）不随架构变化。读命令缓冲的入口另核运行中的
  # 架构是 v10，不是时返回假：命令缓冲按这份库的 v10 布局读取。假 kmod 设备与
  # 开发板都是 v10，因此只编一次。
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
  # 模拟的运行时（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）编进用到
  # 它的用例；它带主仓库 driver/ 的两个共享契约头，-I 与前端同款。
  test(
    'D12-LOAD-ADPT',
    executable(
      'd3d12_adapter_test',
      files('tests/d3d12_adapter_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      # 合并后的 d3d12_fake_backend.c 经 d3d12_pipeline_gfx.h → d3d12_cache_link.h
      # → d3d12_cache_rules.h 引到 dxil_spirv_c.h，本目标的包含路径要带翻译库的头
      # （与其它带这一项的单测同一份 partial dependency）。
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_headers_dep],
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  test(
    'D12-LOAD-VER',
    executable(
      'd3d12_versions_test',
      files('tests/d3d12_versions_test.c', 'tests/d3d12_fake_rt.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  test(
    'D12-LOAD-LOG',
    executable(
      'd3d12_log_test',
      files('tests/d3d12_log_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  test(
    'D12-LOAD-POL',
    executable(
      'd3d12_policy_test',
      files('tests/d3d12_policy_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 能力回答的用例：直接调 d3d12_caps_get 与 d3d12_caps_read_switches（不建适配器），
  # 分派与回答不需要模拟的运行时。
  test(
    'D12-LOAD-CAPS',
    executable(
      'd3d12_caps_test',
      files('tests/d3d12_caps_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 功能等级逐项判定的用例：只 include d3d12_fl_rules.h，不建设备、不调 Vulkan；
  # 输入取开发板实测的一组回答后每次改一项，核三档的结论、最终等级的截断与绑定层级
  # 3 的等级门槛（模块文档 rk3588gpu-win/docs/d3d12/loading/feature-level-11-1/）。
  test(
    'D12-LOAD-FL111 (rules)',
    executable(
      'd3d12_fl_rules_test',
      files('tests/d3d12_fl_rules_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 强制采样数与无附件采样数的用例：只 include d3d12_fsc_rules.h，不建设备、不调
  # Vulkan；按五条判定逐条给取值，再按六个输入的全组合与开发板实测的 fl_pso_* 建
  # 管线入参逐组核对计划（模块文档 rk3588gpu-win/docs/d3d12/loading/feature-level-11-1/）。
  test(
    'D12-LOAD-FL111 (fsc rules)',
    executable(
      'd3d12_fsc_rules_test',
      files('tests/d3d12_fsc_rules_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 不连适配器的 pan_wddm 传输（pan_wddm_offline.h，编译器插件与离线编译用）的
  # 用例：与假 kmod（tests/d3d12_fake_kmod.c）的设备 props 逐字段对照，再核分配、
  # GPU 地址发放、提交与监视栅栏、不支持入口的原因行与两个线程的并发分配。
  # 只链 kmod 后端库，不建 Vulkan 设备。只 x64 host。
  test(
    'D12-CACH-OFFLINE',
    executable(
      'd3d12_offline_kmod_test',
      files('tests/d3d12_offline_kmod_test.c', 'tests/d3d12_fake_kmod.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : drv_inc_args,
      link_with : [libpankmod_lib],
      dependencies : [idep_mesautil],
    ),
    suite : ['d3d12', 'd3d12-cach'],
  )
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
  # 着色器模型逐级判定的用例：只 include d3d12_sm_rules.h，不建设备、不调 Vulkan；
  # 输入取架构 10、12、13 的表值（PanVK 物理设备的报告）后每次改一项，逐级核到
  # 6.8 并核 0011 的列表与截断规则（模块文档 rk3588gpu-win/docs/d3d12/sm6/sm-caps/）。
  test(
    'D12-SM6-CAPS (rules)',
    executable(
      'd3d12_sm_rules_test',
      files('tests/d3d12_sm_rules_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-sm6'],
  )
  # 堆描述纯函数的用例：只 include d3d12_heap_rules.h，不建设备、不建堆；堆描述
  # 的每个字段取边界与非法值，地址堆用开发板实测的 [0x102000000, 0x200000000)，
  # RKG_ALLOC_PRIV2 与 Vulkan 属性位的数值用编译期断言核对（模块文档
  # rk3588gpu-win/docs/d3d12/memory/heaps/testing.md）。
  test(
    'D12-MEM-HEAP',
    executable(
      'd3d12_heap_rules_test',
      files('tests/d3d12_heap_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-mem'],
  )
  # 共享资源的 D3D12 规则（d3d12_shared_rules.h）的用例：资源标志与 D3D10 DDI
  # 绑定位的两个方向、跨 API 格式集合的四档、头部计划（线性单 mip 与多 mip、
  # AFBC 0x51、u-interleaved 写不出头部）、D3D11 可共享形状（UmdPolicy.h 的每一条
  # 拒绝）、打开的还原（描述块与只有头部两种来源）与拒绝的字段。规则头只含 DDI
  # 头、契约头与两个前端共用的共享描述块，不建设备、不调 Vulkan。数值按
  # dxgiformat.h 的枚举值与 WDK 头（d3d10umddi.h、d3d12umddi.h）的位定义逐项
  # 换算，另用开发板实测的 dwm 共享面取值（模块文档
  # rk3588gpu-win/docs/d3d12/sharing/shared-resources/testing.md）。
  test(
    'D12-SHR-RES',
    executable(
      'd3d12_shared_rules_test',
      files('tests/d3d12_shared_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      # 用例经 d3d12_pipeline_gfx.h 读到 d3d12_cache_rules.h，那里包含翻译库的 C 头
      # 取三个版本号宏：包含路径与编那份静态库时同一份（只带头、不链接）。
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_headers_dep],
    ),
    suite : ['d3d12', 'd3d12-shr'],
  )
  # 共享堆与资源的创建一侧（d3d12_shared.c）的用例：经填表入口按开发板实测的两份
  # 描述建堆与提交缓冲、纹理，核对 pfnAllocateCb 收到的资源级私有数据（头部 56
  # 字节加描述块 144 字节）、0x51 一条的两次查询与显式修饰符建立、跨 API 位与
  # 建成后的核对；交换链缓冲另核前 56 字节与可显示计划的表面描述逐字节相同（模块
  # 文档 rk3588gpu-win/docs/d3d12/sharing/shared-resources/testing.md）。布局的期望值由两个前端
  # 共用的 pan_wddm_shared_layout 算出，因此包含 panfrost 的目录。
  test(
    'D12-SHR-RES (create)',
    executable(
      'd3d12_shared_test',
      files('tests/d3d12_shared_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      # 同上一项：假后端经 d3d12_pipeline_gfx.h 读到 d3d12_cache_rules.h 与翻译库的
      # C 头。
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_headers_dep],
    ),
    suite : ['d3d12', 'd3d12-shr'],
  )
  # 堆对象的用例：经填表入口装好 memory 一区的三个入口，再建拆堆。设备用假
  # 后端与假运行时的核心层分配回调建出（PC 上没有本驱动的适配器），堆描述逐字段
  # 取边界与非法值，核心层分配与后端导入各注入一次失败，核对收尾次序、分配与
  # 释放次数、allocations 计数与日志行（模块文档
  # rk3588gpu-win/docs/d3d12/memory/heaps/testing.md）。
  test(
    'D12-MEM-HEAP (object)',
    executable(
      'd3d12_heap_test',
      files('tests/d3d12_heap_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-mem'],
  )
  # 缓冲描述与放置纯函数的用例：只 include d3d12_resource_rules.h，不建设备、不
  # 建缓冲；描述字段取边界与非法值，放置偏移与堆的类别位逐种输入，运行时预留
  # 范围按开发板实测的地址堆 [0x102000000, 0x200000000) 裁剪（模块文档
  # rk3588gpu-win/docs/d3d12/memory/buffers/testing.md 与 rk3588gpu-win/docs/d3d12/memory/gpu-va/testing.md）。
  test(
    'D12-MEM-BUF',
    executable(
      'd3d12_resource_rules_test',
      files('tests/d3d12_resource_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-mem'],
  )
  # 缓冲对象的用例：经填表入口装好 memory 一区的入口，再建拆提交缓冲与放置缓冲。
  # 设备用假后端与假运行时的核心层分配回调建出（PC 上没有本驱动的适配器）；描述
  # 字段取边界与非法值，放置偏移与堆的类别位逐种输入，建堆、导入、建缓冲各注入
  # 一次失败，核对收尾次序、allocations 计数与核心层分配与释放次数（模块文档
  # rk3588gpu-win/docs/d3d12/memory/buffers/testing.md）。
  test(
    'D12-MEM-BUF (object)',
    executable(
      'd3d12_resource_test',
      files('tests/d3d12_resource_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-mem'],
  )
  # 驻留与逐出的用例：经填表入口装好 memory 一区的七个入口，建出两个堆与一个
  # 提交缓冲，再经 pfnMakeResident 与 pfnEvict 换算出分配句柄。设备用假后端与
  # 假运行时的核心层分配、驻留、逐出回调建出（PC 上没有本驱动的适配器）；对象
  # 类型取堆、缓冲资源、描述符堆、查询堆与命令队列，NumAdapters 取 0、1、2，
  # NumObjects 取 0，核心层回调分别返回 S_OK、E_PENDING、E_OUTOFMEMORY 与
  # DXGI_ERROR_DEVICE_REMOVED（模块文档 rk3588gpu-win/docs/d3d12/memory/residency/testing.md）。
  test(
    'D12-MEM-RES (object)',
    executable(
      'd3d12_residency_test',
      files('tests/d3d12_residency_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-mem'],
  )
  # 视频对象的驻留与逐出的用例：解码器与解码器堆、编码器与编码器堆经视频区
  # 装进的设备视频表建出，再经 pfnMakeResident 与 pfnEvict 换算出名下内部块的
  # 分配；运行时建好视频对象之后对它调一次驻留（开发板实测 Type=30 是
  # D3D12DDI_HT_0020_VIDEO_DECODER，返回 E_INVALIDARG 使设备被移除）。
  # 设备用假后端与假运行时建出，编码与解码的开关经事实注入钩子传入假的 gdi32。
  test(
    'D12-MEM-RES (video)',
    executable(
      'd3d12_residency_video_test',
      files('tests/d3d12_residency_video_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      # 编码器堆经 d3d12_video_enc.h 的入口核名下的内部块，要解析编码库的头。
      dependencies : d3d12_panvk_dev_deps + [idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-mem'],
  )
  # 命令队列参数的用例：只 include d3d12_queue_rules.h，不建设备、不建队列；
  # QueueFlags、NodeMask、QueueCreationFlags、SchedulingGroup 与命令列表的类型和
  # QueueFlags 按边界与"未定/未指定"的取值逐个输入（模块文档
  # rk3588gpu-win/docs/d3d12/queues/command-queues/testing.md）。
  test(
    'D12-QUE-QUEUE',
    executable(
      'd3d12_queue_rules_test',
      files('tests/d3d12_queue_rules_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-que'],
  )
  # 设备移除判定与报码的用例：只 include d3d12_removed_rules.h，不建设备、不建队列；
  # 五个移除码、非移除码、facility 截断与 NTSTATUS 两个易错值、后端提交的折算、
  # 拆队列标记与"只置位一次"（含两个线程）逐个输入（模块文档
  # rk3588gpu-win/docs/d3d12/integration/device-removed/platform.md）。
  test(
    'D12-INTG-RMVD (rules)',
    executable(
      'd3d12_removed_rules_test',
      files('tests/d3d12_removed_rules_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-intg'],
  )
  # 命令队列对象的用例：经 d3d12_ddi_area_queues 装好三个设备核心表项，再经
  # pfnCreateCommandQueue 与 pfnDestroyCommandQueue 建拆队列。设备用假后端与假
  # 运行时建出；三类队列、T1 的每个枚举与边界、后端失败注入、建拆后的计数与两个
  # 线程各建拆 20 个（模块文档 rk3588gpu-win/docs/d3d12/queues/command-queues/testing.md）。
  test(
    'D12-QUE-QUEUE (object)',
    executable(
      'd3d12_queue_test',
      files('tests/d3d12_queue_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-que'],
  )
  # 栅栏对象的用例：经 d3d12_ddi_area_queues 装好三个设备核心表项与两个队列表项，
  # 再经 pfnCreateFence 与 pfnDestroyFence 建拆栅栏、经 pfnSignalFence 与
  # pfnWaitForFence 校验队列与栅栏句柄。设备用假后端与假运行时建出；FenceCount、
  # Flags、两个 GPU 地址与 Value 取边界与"未定"取值，PhysicalAdapterMask 不被改
  # （模块文档 rk3588gpu-win/docs/d3d12/queues/fences/testing.md）。
  test(
    'D12-QUE-FENCE (object)',
    executable(
      'd3d12_fence_test',
      files('tests/d3d12_fence_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-que'],
  )
  # 命令池、命令录制器与命令列表参数的用例：只 include d3d12_cmd_rules.h，
  # 不建设备、不建命令池；三种建立参数与复位参数按边界与"未定/未指定"的取值
  # 逐个输入，列表四态的转换表全组合核对，阶段与访问掩码的取值用编译期断言
  # 核对（模块文档 rk3588gpu-win/docs/d3d12/commands/allocators/design.md 与
  # rk3588gpu-win/docs/d3d12/commands/command-lists/design.md）。
  test(
    'D12-CMD-ALLOC+D12-CMD-LIST (rules)',
    executable(
      'd3d12_cmd_rules_test',
      files('tests/d3d12_cmd_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-cmd'],
  )
  # 缓冲 UAV 清除规则的用例：只 include d3d12_uav_clear_rules.h，不建设备。
  # 视图参数按描述符堆写入的三种 UAV 视图逐个核对，约 30 个类型化缓冲格式的
  # 整数图案逐个核对字与字数，浮点格式按 util 的打包函数核对；矩形到字节区间
  # 的截断与空区间、整段与逐个矩形的计划、填充与内部计算着色器的选择、原始与
  # 结构化的浮点清除拒绝各核对一遍（模块文档
  # rk3588gpu-win/docs/d3d12/commands/uav-clear/design.md）。
  test(
    'D12-CMD-UCLR (rules)',
    executable(
      'd3d12_uav_clear_rules_test',
      files('tests/d3d12_uav_clear_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-cmd'],
  )
  # 缓冲 UAV 清除两个命令入口的用例：经 d3d12_ddi_area_memory、
  # d3d12_ddi_area_descriptors 与 d3d12_ddi_area_command_lists 装好内存、
  # 描述符与命令列表三区，建出缓冲、描述符堆与三种 UAV 视图，在录制中的列表上
  # 调 pfnClearUnorderedAccessViewUint 与 ...Float。填充与内部计算着色器两条
  # 路径各若干格式；CPU 句柄找不到、不是 UAV、资源与视图不符、纹理视图、资源
  # 没建出各一次；矩形 0、2 个与负值；内部着色器之后的派发重绑（模块文档
  # rk3588gpu-win/docs/d3d12/commands/uav-clear/）。
  test(
    'D12-CMD-UCLR (command)',
    executable(
      'd3d12_cmd_clear_test',
      files('tests/d3d12_cmd_clear_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-cmd'],
  )
  # 命令池与命令录制器对象的用例：经 d3d12_ddi_area_command_lists 装好八个设备
  # 核心表项，再建拆池与录制器、复位池、经命令列表一方的入口取用与结束命令缓冲。
  # 设备用假后端与假运行时建出；PoolFlags 与 QueueFlags 的"未定/未指定"取值
  # 逐个输入，后端建池与取用各注入一次失败，核对两条链表、录制登记与后端建拆
  # 次数（模块文档 rk3588gpu-win/docs/d3d12/commands/allocators/）。
  test(
    'D12-CMD-ALLOC (object)',
    executable(
      'd3d12_cmd_pool_test',
      files('tests/d3d12_cmd_pool_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-cmd'],
  )
  # 命令列表对象的用例：经 d3d12_ddi_area_command_lists 装好三个设备核心表项
  # 与命令列表表四项，再建列表、复位、录（设管线状态与设标记）、关、再复位与
  # 销毁。设备用假后端与假运行时建出，适配器用假运行时打开并经 pfnFillDDITable
  # 记下 0 号命令列表表的句柄；Type 与 QueueFlags 的"未定/未指定"取值逐个输入，
  # 取用注入一次失败，出错态、转换表各态与经 d3d12_queue_execute_command_lists
  # 的整批拒绝各核对一遍，两个线程各用自己的池与列表录 200 次（模块文档
  # rk3588gpu-win/docs/d3d12/commands/command-lists/）。
  test(
    'D12-CMD-LIST (object)',
    executable(
      'd3d12_cmd_list_test',
      files('tests/d3d12_cmd_list_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-cmd'],
  )
  # ETW 标记纯函数的用例（模块文档 rk3588gpu-win/docs/d3d12/integration/etw-markers/）：只
  # include d3d12_marker.h，不建设备、不调后端。标记的状态记录（连续三个、高位
  # 变化、记满 1022、0）、重试时刻的判定与历史缓冲头的 16 字节逐个输入边界取值。
  test(
    'D12-INTG-ETW (rules)',
    executable(
      'd3d12_marker_test',
      files('tests/d3d12_marker_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-intg'],
  )
  # Bundle 命令包的用例（模块文档 rk3588gpu-win/docs/d3d12/draw/bundles/）：经
  # d3d12_ddi_area_command_lists 装好设备核心表与命令列表表，设备用假后端与假
  # 运行时建出。建 Bundle 分配器与 Bundle 列表（探针 draw_bundle_create 的次
  # 序），复位之后核对没有调后端的建命令缓冲；追加 1000 个大小不等的包再遍历，
  # 核对次序、逐字节内容与块数；关闭、复位之后块保留、遍历只剩新追加的包；出
  # 错态关闭之后仍然复位；销毁之后建的块与释放的块相等。
  test(
    'D12-DRAW-BUNDLE (object)',
    executable(
      'd3d12_cmd_bundle_test',
      files('tests/d3d12_cmd_bundle_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-draw'],
  )
  # 渲染目标绑定的用例：经 d3d12_ddi_area_memory、d3d12_ddi_area_descriptors 与
  # d3d12_ddi_area_command_lists 装好内存、描述符与命令列表三区，建 RTV 与 DSV
  # 堆、渲染目标与深度模板纹理、视图、池、录制器与列表，在录制态调
  # pfnOMSetRenderTargets，核对列表内嵌绑定快照的 8 个颜色槽与深度模板记录。
  # 颜色个数 0、1、8、9，单句柄范围的真与假，空槽，DSV 为空与只读，句柄在
  # 别的类型的堆里，数组为空的组合；已建、已关闭与没有建出的列表被拒，复位
  # 清快照（模块文档 rk3588gpu-win/docs/d3d12/render-targets/rt-binding/）。
  test(
    'D12-RT-BIND',
    executable(
      'd3d12_cmd_rt_test',
      files('tests/d3d12_cmd_rt_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-rt'],
  )
  # 渲染通道推断的用例：经 d3d12_ddi_area_memory、d3d12_ddi_area_descriptors、
  # d3d12_ddi_area_command_lists 与 d3d12_ddi_area_queries 装好内存、描述符、
  # 命令列表与查询四区，设备、RTV 与 DSV 堆、渲染目标与深度模板纹理、视图、
  # 时间戳查询堆、池、录制器与列表都用假后端与假运行时建出，绑定经
  # pfnOMSetRenderTargets 存进命令列表。开通道请求连续两次只开一次，同一绑定
  # 再设不结束，换绑定后下一次开先关后开；两个公共解析（拷贝、屏障、派发、
  # 立即写入、时间戳的名字）与关闭各结束一次；渲染区域取非空附件的最小尺寸、
  # 没有附件取帧缓冲上限，层数取附件层数的最小值；后端开失败进出错态并报一
  # 次（模块文档 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/）。
  test(
    'D12-RT-PASS',
    executable(
      'd3d12_cmd_pass_test',
      files('tests/d3d12_cmd_pass_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-rt'],
  )
  # 解析两个入口的用例（模块文档 rk3588gpu-win/docs/d3d12/render-targets/resolve/）：经
  # d3d12_ddi_area_memory、d3d12_ddi_area_descriptors 与
  # d3d12_ddi_area_command_lists 装好三区，设备、纹理、池、录制器与列表都用假
  # 后端与假运行时建出，在录制态调 pfnResourceResolveSubresource 与
  # pfnResourceResolveSubresourceRegion。AVERAGE 整子资源与 MIN 带源矩形、MAX
  # 与 MIN 的深度与模板面各核一遍假后端收到的图像、区域逐字段与方式；
  # DECOMPRESS 的原地与拷贝、采样器反馈与格式族等各一次拒绝；开着的通道在解
  # 析之前结束、后端失败、已关闭的列表被拒、拆完资源分配数回基线各一遍。
  test(
    'D12-RT-RSLV',
    executable(
      'd3d12_cmd_resolve_test',
      files('tests/d3d12_cmd_resolve_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-rt'],
  )
  # 绘制规则头的用例：只 include d3d12_draw_rules.h 逐值输入。拓扑 0～64 与
  # 0xFFFFFFFF 的分类与换算（六个基本类、带邻接 10～13 的四个类、补片 33～64、
  # 表外取值）、各类配的拓扑类型，条带切断 0、1、2 与表外值 × 两种索引大小 × 全部拓扑类的重启与不符，
  # 索引格式 R16_UINT、R32_UINT、R8_UINT、UNKNOWN 与表外值，视口的翻转、零宽
  # 度与深度钳位（含 NaN），裁剪框的倒置与负坐标，清除颜色的四类格式与钳位
  # （含 NaN 与越界）（模块文档 rk3588gpu-win/docs/d3d12/draw/draws/）。
  test(
    'D12-DRAW-DRAW (rules)',
    executable(
      'd3d12_draw_rules_test',
      files('tests/d3d12_draw_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-draw'],
  )
  # 显式渲染通道规则头的用例：只 include d3d12_rpass_rules.h 逐值输入。开始访问
  # 七个取值各自的上光栅与加载方式、规范例子的槽位与描述下标，
  # 深度模板五例（一面 NO_ACCESS、只读标志、单平面格式），清除值逐字节，解析
  # 清单的次序与挂起位，个数与类型的越界、数组为空、RESOLVE 子资源的拒绝，未知
  # 标志位（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/render-pass-ddi/）。
  test(
    'D12-X12-RPASS (rules)',
    executable(
      'd3d12_rpass_rules_test',
      files('tests/d3d12_rpass_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-x12'],
  )
  # 视图实例化规则头的用例：只 include d3d12_vinst_rules.h 逐值输入。四个成功例
  # 子的层掩码、视图号表与视口表（含层号不连续与视图到层的次序反转）、个数 0 的
  # 不启用，拒绝例（同一层号两次、层号超上限、个数 5、数组为空、multiview 与两项
  # 多视图特性、视口号写不出、多视口未启用），变体的份数与两张表的互逆，有效层
  # 掩码与变体下标六行，未知标志位（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/view-instancing/）。
  test(
    'D12-X12-VINST (rules)',
    executable(
      'd3d12_vinst_rules_test',
      files('tests/d3d12_vinst_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-x12'],
  )
  # 显式渲染通道两个入口的用例：经 d3d12_ddi_area_memory、
  # d3d12_ddi_area_descriptors 与 d3d12_ddi_area_command_lists 装好三区，设备、
  # 纹理、视图、池、录制器与列表都用假后端与假运行时建出，直接调
  # pfnBeginRenderPass 与 pfnEndRenderPass。一个颜色槽的 CLEAR 与 PRESERVE、
  # 通道里绘制并插屏障的 LOAD 重开、深度 CLEAR 与模板 NO_ACCESS 的面、两个子资
  # 源的 RESOLVE（不开谓词区间）、挂起与恢复、拒绝（结束时没有通道、计算列表、
  # 规则头的四个错误）、未知标志位、快照与显式状态、后端失败与复位（模块文档
  # rk3588gpu-win/docs/d3d12/cmd-12x/render-pass-ddi/）。
  test(
    'D12-X12-RPASS',
    executable(
      'd3d12_cmd_rpass_test',
      files('tests/d3d12_cmd_rpass_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-x12'],
  )
  # 输入装配三项的用例：经 d3d12_ddi_area_memory 与 d3d12_ddi_area_command_lists
  # 装好内存区与 command_lists 区，设备、提交缓冲、池、录制器与列表都用假后端
  # 与假运行时建出（三项只存状态，后端不被调到）。拓扑 0 与表外取值、空视图
  # 解除；索引缓冲的空视图、格式五组、0 大小、地址 0 与查不到、大小截到登记
  # 区间之内；顶点缓冲的起始槽 0、31、32，个数 0 与越界（只存放进 32 槽的部
  # 分），视图数组为空，地址 0 与查不到（模块文档 rk3588gpu-win/docs/d3d12/draw/draws/）。
  test(
    'D12-DRAW-DRAW (input assembly)',
    executable(
      'd3d12_cmd_draw_test',
      files('tests/d3d12_cmd_draw_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-draw'],
  )
  # 缓冲拷贝的用例：经 d3d12_ddi_area_memory 与 d3d12_ddi_area_command_lists
  # 装好内存区与 command_lists 区，设备用假后端与假运行时建出，适配器用假运行
  # 时打开并记下 0 号命令列表表的句柄；建两个提交缓冲与池、录制器、列表，在
  # 录制态调 pfnResourceCopy、pfnCopyBufferRegion 与 pfnAtomicCopyBufferRegion，
  # 偏移与长度取 0、1、3、4、4096 与整段，越界与溢出各一次，空资源与没建出的
  # 资源、同一缓冲的重叠区间、原子拷贝 4、8 字节与其它长度各核一遍，假后端
  # 收到的参数与交下来的一致；已建与已关闭态的拒绝与后端缺失的出错态各核
  # 一遍（模块文档 rk3588gpu-win/docs/d3d12/commands/buffer-copy/）。
  test(
    'D12-CMD-BCOPY',
    executable(
      'd3d12_cmd_copy_test',
      files('tests/d3d12_cmd_copy_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-cmd'],
  )
  # 纹理拷贝规则头的用例：只 include d3d12_tcopy_rules.h 逐值输入。三种布局
  # 0、1、2、0x40 与表外值，格式 R8G8B8A8_UNORM、BC1_UNORM、R32G32B32_FLOAT、
  # D24_UNORM_S8_UINT 两个平面与 D32_FLOAT，行距 256、512 与不能整除时的按块
  # 行拆段，方框为空、越界与按块对齐，子资源拆分与计划展开（模块文档
  # rk3588gpu-win/docs/d3d12/draw/texture-copy/）。
  test(
    'D12-DRAW-TCOPY (rules)',
    executable(
      'd3d12_tcopy_rules_test',
      files('tests/d3d12_tcopy_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-draw'],
  )
  # 解析规则头的用例：只 include d3d12_resolve_rules.h 逐值输入。方式 0～5 与表外
  # 6、0xFFFFFFFF，二维与三维，子资源越界与平面不同，采样数，格式、格式族与
  # sRGB 两个方向，整数与模板不取平均，源矩形、尺寸与目的区间，DECOMPRESS 的
  # 原地与拷贝（模块文档 rk3588gpu-win/docs/d3d12/render-targets/resolve/）。
  test(
    'D12-RT-RSLV (rules)',
    executable(
      'd3d12_resolve_rules_test',
      files('tests/d3d12_resolve_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-rt'],
  )
  # 纹理拷贝入口的用例：经 d3d12_ddi_area_memory、d3d12_ddi_area_descriptors 与
  # d3d12_ddi_area_command_lists 装好三区，设备、纹理、缓冲、池、录制器与列表
  # 都用假后端与假运行时建出，在录制态调 pfnCopyTextureRegion，核对假后端收到
  # 的图像、缓冲与区域字段；物理与虚拟足迹、mip、BC 的边缘块、12 字节纹素的
  # 按行拆段、D24_UNORM_S8_UINT 的两个平面与 D32_FLOAT 各一遍，拒绝与后端失败
  # 各一遍，拷贝前结束开着的渲染通道（模块文档 rk3588gpu-win/docs/d3d12/draw/texture-copy/）。
  test(
    'D12-DRAW-TCOPY',
    executable(
      'd3d12_cmd_tcopy_test',
      files('tests/d3d12_cmd_tcopy_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-draw'],
  )
  # 地址查找表的用例：直接对一张表登记与注销，命中首、尾与中间，区间外与相邻
  # 区间的缝隙查不到；两个线程一个建拆、一个查找各 10,000 次（模块文档
  # rk3588gpu-win/docs/d3d12/memory/gpu-va/）。
  test(
    'D12-MEM-GVA (va map)',
    executable(
      'd3d12_va_map_test',
      files('tests/d3d12_va_map_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-mem'],
  )
  # 缓冲与全局屏障的用例：先只 include d3d12_barrier_rules.h，把每个状态位
  # 单独与组合、COMMON、GENERIC_READ 的换算逐值核对；再经
  # d3d12_ddi_area_command_lists 装好表项（假后端与假运行时建出设备），调
  # pfnResourceBarrier 核四类屏障、拆分标志、纹理资源的转换与"一次调用只交
  # 一条屏障"（模块文档 rk3588gpu-win/docs/d3d12/commands/buffer-barriers/）。
  test(
    'D12-CMD-BBAR',
    executable(
      'd3d12_barrier_rules_test',
      files('tests/d3d12_barrier_rules_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-cmd'],
  )
  # 增强屏障规则头的用例：只 include d3d12_ebar_rules.h，逐值核对同步到阶段与
  # 访问到访问的换算、布局表的认识与队列相容、拆分判定与子资源区间；再把规格
  # 第 602、627 行两张表里的状态位按表换成增强屏障，与传统规则头的换算逐位
  # 对照（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/enhanced-barriers/）。
  test(
    'D12-X12-EBAR (rules)',
    executable(
      'd3d12_ebar_rules_test',
      files('tests/d3d12_ebar_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-x12'],
  )
  # 增强屏障入口的用例：经 d3d12_ddi_area_command_lists 装好命令列表表项（假后端
  # 与假运行时建出设备），调 pfnBarrier 核四类屏障的判定与合成——空调用与空数组、
  # 全局、缓冲与纹理各一项、一次调用只交一条屏障、纹理的布局与队列相容、子资源
  # 区间、拆分对的两半、区间屏障的固定掩码、表外类型与后端失败。期望的掩码由
  # d3d12_ebar_rules.h 的换算函数算出，不手写数值（模块文档
  # rk3588gpu-win/docs/d3d12/cmd-12x/enhanced-barriers/）。
  test(
    'D12-X12-EBAR',
    executable(
      'd3d12_cmd_ebar_test',
      files('tests/d3d12_cmd_ebar_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-x12'],
  )
  # 查询堆对象与查询三项的用例：经 d3d12_ddi_area_queries 装好三个设备核心表项
  # 与命令列表表的查询三项，再建拆两类时间戳查询堆、在录制中的列表上调
  # BeginQuery、EndQuery 与 ResolveQueryData。设备用假后端与假运行时建出；Type
  # 的头文件定义值与表外取值、Count 的 0、1、65536、NodeMask 的 0、1、2、查询
  # 类型 0～10 与表外取值逐个输入，后端建查询池注入一次失败，核对建拆与录制的
  # 后端调用次序、建拆次数相等（模块文档 rk3588gpu-win/docs/d3d12/commands/timestamp-queries/）。
  test(
    'D12-CMD-TSQ (query heap)',
    executable(
      'd3d12_query_heap_test',
      files('tests/d3d12_query_heap_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-cmd'],
  )
  # 查询规则头的用例：只 include d3d12_query_rules.h 逐值输入。7 种查询堆类型 ×
  # 12 种查询类型（0～8、10 与表外未定义值 9、11）的对应表，每种查询类型的结果
  # 大小，11 个统计位的位号与全开掩码，两个统计结果结构的字段偏移与大小（模块
  # 文档 rk3588gpu-win/docs/d3d12/queries-indirect/query-resolve/ 与 pipeline-stats/）。
  test(
    'D12-QRY-RSLV (rules)',
    executable(
      'd3d12_query_rules_test',
      files('tests/d3d12_query_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-qry'],
  )
  # 流输出规则头的用例：只 include d3d12_so_rules.h 逐值输入。流输出表的三个
  # 用例（顶点段与几何段的寄存器与掩码换算、裁剪与剔除的合并下标）逐项核对缓冲、
  # 偏移、目标与分量；声明的校验逐条给拒绝的返回码、字段与取值；三个着色器句柄
  # 的路由与 RasterizedStream 的两个读法（模块文档
  # rk3588gpu-win/docs/d3d12/gs-tess-so/stream-output/）。
  test(
    'D12-GTS-SO (rules)',
    executable(
      'd3d12_so_rules_test',
      files('tests/d3d12_so_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-gts'],
  )
  # 命令签名与 indirect 区的用例：经 d3d12_ddi_area_indirect 装好设备核心表三项
  # 与命令列表表的间接执行一项，再建拆签名对象、在录制中的列表上展开间接派发。
  # 签名一侧：参数类型 0～11 与表外取值逐个输入，只有一个 DISPATCH 时步长的 0、
  # 8、12、14、16、多个参数与 0 个参数、根签名为空与非空、NodeMask 的 0、1、2 各
  # 核对一遍；1088 回答 1_0 与大小核对。执行一侧：0、1、多条与各种步长、有无计数
  # 缓冲、签名不是建出的对象、参数缓冲与计数缓冲越界、之后的派发重绑、临时缓冲在
  # 池复位后复用（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch-indirect/ 与
  # rk3588gpu-win/docs/d3d12/loading/caps/）。
  test(
    'D12-CMD-DINDR',
    executable(
      'd3d12_indirect_test',
      files('tests/d3d12_indirect_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-cmd'],
  )
  # 谓词的用例：经 d3d12_ddi_area_command_lists 装好命令列表表，在假设备与假后端
  # 上建出缓冲与列表，调用 pfnSetPredication 与区间函数。设谓词两种操作各一次、
  # 推常量的三项、解析之后的一条屏障、通道开着时先结束通道、清除不结束通道、
  # 参数不合格的五条原因、Bundle 上拒绝、计算与复制列表各设一次、区间的开与关、
  # 连设两次用第二份结果、复位之后没有谓词（模块文档
  # rk3588gpu-win/docs/d3d12/queries-indirect/predication/）。
  test(
    'D12-QRY-PRED',
    executable(
      'd3d12_cmd_predicate_test',
      files('tests/d3d12_cmd_predicate_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-qry'],
  )
  # 函数表的用例：填四张表的桩，逐项以零实参调用，核对返回值与日志。用 C++
  # 是因为逐项调用要按成员的函数指针类型展开实参。
  test(
    'D12-LOAD-DDI',
    executable(
      'd3d12_ddi_stubs_test',
      files('tests/d3d12_ddi_stubs_test.cpp'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 填表入口的用例：直接调 d3d12_ddi_tables_fill 与 d3d12_ddi_tables_get_optional，
  # 不建适配器；表类型、表大小与命令列表表号按头文件的取值输入。
  test(
    'D12-LOAD-DDI (fill)',
    executable(
      'd3d12_ddi_tables_test',
      files('tests/d3d12_ddi_tables_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 0114 档命令列表表的应用句柄入口的用例（模块文档 loading/ddi-tables/ 的
  # "应用句柄入口"）：填一次 0114 档的命令列表表（600 字节），核同型 36 项与基
  # 表相同、换型 39 项是入口；把六个记录函数装进基表快照后经 0114 表调用，核句
  # 柄与参数；深度边界的 NaN 各自换成 0；报告 5 项。用 C++ 是因为 0114 表成员
  # 的函数指针类型要与入口的模板一致。
  test(
    'D12-LOAD-DDI (bypass)',
    executable(
      'd3d12_ddi_bypass_test',
      files('tests/d3d12_ddi_bypass_test.cpp'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 扩展特性表四个函数的用例：经 d3d12_ext_features_install 装表后逐个调用，
  # 真实登记表（一行 VIDEO，用例自备的设备对象没有适配器、VIDEO 不报）与测试
  # 登记表（特性 2 报、特性 4 不报）各一组；启用版本记在设备对象上的核对由用例
  # 自备设备对象。VIDEO 报出的取值经 VID-D12V-DDI (caps) 的用例核对。
  test(
    'D12-LOAD-DDI (ext features)',
    executable(
      'd3d12_ext_features_test',
      files('tests/d3d12_ext_features_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 视频表按启用版本换版的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/ddi/）：启用 44 时
  # 设备视频表 0110 的四个换型入口与现有入口（建视频处理器 0072、建编码器堆
  # 0080_2）用同一组参数各调一次，结果与日志相同；查找表开着、帧分析降采样倍数
  # 不是 0 时拒绝并各写一次原因。设备对象用用例自备的零值对象（现有建视频处理
  # 器的路径不读后端）。
  test(
    'VID-D12V-DDI (ver)',
    executable(
      'd3d12_video_ddi_ver_test',
      files('tests/d3d12_video_ddi_ver_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 视频事实的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：经 d3d12_video_facts.h 的
  # 两个注入钩子传入假的 gdi32 函数表与环境变量，逐组核对节点映射、四个专利开
  # 关、0xE08 的读数、实验开关与汇总行；适配器上的只读一次经假运行时打开的适
  # 配器核对（连续取用三次只读一轮）。适配器对象拉进设备模块，链接行与其余
  # 用例同一套（前端库加 PanVK 一侧）。
  test(
    'VID-D12V-DDI (facts)',
    executable(
      'd3d12_video_facts_test',
      files('tests/d3d12_video_facts_test.c', 'tests/d3d12_fake_rt.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 视频能力分派的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/caps/）：设备视频表的
  # pfnGetCaps 经视频区装进一张表后逐类调用。视频事实经 d3d12_video_facts.h 的
  # 注入钩子传入假的 gdi32（节点表、0xE08 与四个开关按参考脚本第 6 节的 C1～C9
  # 与编码开关四种组合配），FEATURE_AREA 的回答按脚本的真值表逐行核对；三个
  # "已实现"常量经 d3d12_video_caps_set_test_implemented 覆盖出三种门。扩展特
  # 性登记表的 VIDEO 行经 d3d12_ext_features_install 装表后核对报不报与版本表。
  # 适配器上的只读一次经假运行时打开的适配器核对（35 次连查只读一轮）。
  test(
    'VID-D12V-DDI (caps)',
    executable(
      'd3d12_video_caps_test',
      files('tests/d3d12_video_caps_test.c', 'tests/d3d12_fake_rt.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      # 编码器的堆大小经编码库的布局函数（d3d12_video_enc_layout.h 的静态内
      # 联调 librkvenc 的 venc_h264_layout / venc_h265_layout），用例要能解析
      # 这两个符号。
      dependencies : d3d12_panvk_dev_deps + [idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 编码器与编码器堆的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/encoder/）：设备视频表经
  # 视频区装好后按六个入口建拆。编码能力由 d3d12_video_facts.h 的注入钩子传入假
  # 的 gdi32（VEPU580 的节点、0xE08 与两个编码开关）；两块内部块用假后端与假
  # 运行时建出（核心层分配、内存导入与映射、整块 VkBuffer、32 位映射各记一笔），
  # 块与重建帧布局的期望按编码库的布局函数逐块求和。
  test(
    'VID-D12V-ENC (objects)',
    executable(
      'd3d12_video_enc_test',
      files('tests/d3d12_video_enc_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 编码记录执行的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：一条编码记录从录制到
  # 执行，经假后端与假伴随队列走完输入拷贝、影子上下文提交、0xE0A 取结果与
  # 元数据的两次伴随段。0xE0A 的应答由本用例的假传输表填。
  test(
    'VID-D12V-ENC (exec)',
    executable(
      'd3d12_video_enc_exec_test',
      files('tests/d3d12_video_enc_exec_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c', 'tests/d3d12_fake_kmod.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 编码端到端用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/encoder/）：假运行时、假后端与假
  # kmod 上，一条编码队列与一条解析队列按 mesa 的调用次序运行完四条用例：H.264 的
  # POC 类型 0 与 2、HEVC 的 CBR（输入不能直读，先走输入拷贝的伴随段）、解析队列
  # 抢在编码队列整批之前执行。可读元数据的 96 字节逐字段核对。假队列不执行命令
  # 缓冲，用例按假后端录下的拷贝重放元数据、片与解析。
  test(
    'VID-D12V-ENC (e2e)',
    executable(
      'd3d12_video_enc_e2e_test',
      files('tests/d3d12_video_enc_e2e_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c', 'tests/d3d12_fake_kmod.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 视频辅助命令的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/aux-commands/）：三类视频
  # 命令列表表经视频区装表后调各自装上的五项。解码与编码列表的立即写入与时间戳
  # 结束查询录进伴随段的命令缓冲（假后端按"cmd:barrier"、"cmd:update_buffer"、
  # "cmd:write_timestamp"记调用与取值），执行时核对那一段的接力次序；处理列表的
  # 同一组入口走 3D 列表的实现，调用次数与取值与直接列表相同。
  test(
    'VID-D12V-AUX (commands)',
    executable(
      'd3d12_video_aux_test',
      files('tests/d3d12_video_aux_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 解码后处理纯函数的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：只 include
  # d3d12_video_dec_post_rules.h，不建设备、不建列表。逐项核对直方图的能力取值
  # （NV12、P010 的 0x7、256、32）与一个分量的几何（平面号、每行样本数、行数、
  # 样本的字节数与步长、平面内起点、P010 的右移 8 位），以及解码时转换的输出
  # 格式、输出尺寸与缩放范围的判定次序与原因短词。输入取探针 -vdec 的尺寸与
  # 格式与参考脚本第 1、2 节的几何期望。
  test(
    'VID-D12V-DEC (post rules)',
    executable(
      'd3d12_video_dec_post_rules_test',
      files('tests/d3d12_video_dec_post_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 解码建参核对的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：只 include
  # d3d12_video_dec_rules.h，逐项核对判定次序（节点号、受保护会话、profile、
  # 加密、隔行、尺寸、输出格式、DPB 个数）与原因短词，以及建解码器时不看尺寸、
  # 格式与 DPB 的那一支；另核对一帧的帧参数与资源检查（帧参数种类与结构大小、
  # 码流范围、输出格式与子资源、参考个数、解码转换、直方图与解密参数）。
  test(
    'VID-D12V-DEC (rules)',
    executable(
      'd3d12_video_dec_rules_test',
      files('tests/d3d12_video_dec_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 解码器与解码器堆两个对象的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：设备视频表
  # 经视频区装表后调 6 项，视频事实经 d3d12_video_facts.h 的注入钩子传入假的
  # gdi32（开发板实测的节点映射 VDPU381=1、VDPU981=2、VEPU580=3 与四个开关
  # 全开；另有一组解码两开关都关）。建参成功的取值、各类拒绝的原因短词与
  # "同一原因只写一行"逐条核对，堆的私有区大小按对象头、存放区与面表三项核对。
  # 另经设备的空后端、命令池与录制器建出解码列表，调解码列表表的 pfnDecodeFrame：
  # 帧参数与资源的副本按 H.264 向量数据的第 0 帧核对，各类拒绝的短词、取值与
  # "出错之后不再记录"逐条核对；再建一条解码队列，经 pfnExecuteCommandLists 执行
  # 整帧，核对码流拷贝、作业提交、参考改记、结果与完成栅栏。
  test(
    'VID-D12V-DEC (objects)',
    executable(
      'd3d12_video_dec_test',
      files('tests/d3d12_video_dec_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src,
                             include_directories('../../rockchip/vcodec')],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 视频处理器建参核对纯函数的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：只 include
  # d3d12_video_vp_rules.h，不建设备、不建列表。逐项核对输入路数、输出描述与每
  # 路描述三组判定的次序与原因短词（立体、alpha 填充与源流号、去隔行、滤镜、
  # 亮度键、参考帧、自动处理），以及核对尺寸取源与目标尺寸范围四项上限的最大值；
  # 未定一类的取值（立体 SEPARATE、去隔行 CUSTOM、滤镜 STEREO_ADJUSTMENT、alpha
  # 填充 0xFFFFFFFF）各输入一遍。
  test(
    'VID-D12V-VP (rules)',
    executable(
      'd3d12_video_vp_rules_test',
      files('tests/d3d12_video_vp_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 视频处理查找表的纯函数用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/lut/）：只 include
  # d3d12_video_lut_rules.h，不建设备、不建列表。逐项核对表的五种格式与层着色器
  # 的格式码、配置核对的判定次序与原因短词（含枚举表外的取值）、参数块的偏移、
  # 通道映射、CSC 的转置与钳位、一维表的两种间隔、三维表的两种插值、输出一侧线性光上的
  # 两路混合（规范要求混合在线性伽马上做）与暂存尺寸。
  # 输入与期望取参考脚本第 4、5、6 节的数值与查找表规范的算式。
  test(
    'VID-D12V-LUT (rules)',
    executable(
      'd3d12_video_lut_rules_test',
      files('tests/d3d12_video_lut_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 视频处理器对象的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：设备视频表经视频区装
  # 表后调 3 项，视频事实经 d3d12_video_facts.h 的注入钩子传入假的 gdi32（开发板
  # 实测的节点映射 VDPU381=1、VDPU981=2、VEPU580=3 与四个开关全开）。建参的取值
  # 取探针 -vproc 十四项实际交的那一组（源与目标宽高比、帧率、尺寸范围、立体、
  # 去隔行、滤镜、alpha 填充）。一路与八路成功、九路按 stream-count 拒、格式对
  # 的三种拒绝（输入格式、输出格式、尺寸）、每路五个字段与输出一侧的拒绝逐条核
  # 对原因短词与取值，"同一原因只写一行"核一次；最后由同一组格式对的
  # PROCESS_SUPPORT 回答与建处理器的结果一一对应（能力一类的覆盖经
  # d3d12_video_caps_set_test_implemented）。
  test(
    'VID-D12V-VP (objects)',
    executable(
      'd3d12_video_vp_test',
      files('tests/d3d12_video_vp_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      # 能力分派里的编码一节调编码库的布局函数，链接要解析这两个符号。用例还调
      # d3d12_video_vp_state.cpp 的换算入口，链接语言因此取 C++。
      link_language : 'cpp',
      dependencies : d3d12_panvk_dev_deps + [idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 视频队列上下文组计划的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：只 include
  # d3d12_video_queue_rules.h，不建设备、不建队列；开发板实测的两份节点映射配
  # 三类能力，逐项核对计划的角色、节点序、单元号、伴随队列与条目数，以及两个拒
  # 绝原因（节点不在、该类没有能力）。
  test(
    'VID-D12V-QUE (rules)',
    executable(
      'd3d12_video_queue_rules_test',
      files('tests/d3d12_video_queue_rules_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 视频处理硬件（RGA3 与 IEP2）可用性、处理队列建组计划、角色/栅栏映射与
  # 建处理队列/回退的单测（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
  test(
    'VID-D11V-RGA (vp hw)',
    executable(
      'd3d12_vp_hw_test',
      files('tests/d3d12_vp_hw_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_rkvcore, idep_rkrga3, idep_rkiep2],
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 视频命令列表对象的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：经
  # d3d12_ddi_area_command_lists 装好设备核心表与命令列表表，三张视频命令列表表
  # 经 pfnFillDDITable 记下各自的表句柄；设备、池、录制器与列表都用假后端与假
  # 运行时建出。三类队列的建列表与选表各核对一次，视频列表的 Bundle 拒绝，
  # 三条记录的 16 字节对齐与跨块（70000 字节单独一块），列表复位之后记录内容
  # 不变，池复位之后内存区回到起点，分配失败进入出错态并只报一次，
  # 伴随段两次取用与关闭时结束，录制器与列表的 QueueFlags 不同仍复位（模块
  # 文档 rk3588gpu-win/docs/video/d3d12-video/）。
  test(
    'VID-D12V-QUE (lists)',
    executable(
      'd3d12_video_list_test',
      files('tests/d3d12_video_list_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 执行器的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：经 pfnFillDDITable 装好三张视频
  # 队列表与三张视频命令列表表，视频队列经 pfnCreateCommandQueue 建出（视频事实
  # 经假的 gdi32 注入，节点表取开发板缺省）；解码队列执行空列表、一张伴随段列表、
  # 两张列表再执行一次（段号跨批递增）、一条测试种类（换掉 DECODE_FRAME 那一行，
  # 在 AUX 上提交再接力）、一条未实现的种类（不再执行后面的记录、置设备移除、报
  # 一次 D3DDDIERR_DEVICEREMOVED）、设备已移除时执行、三种拒绝（未关闭、3D 列表、
  # 编码列表交给解码队列）与处理队列走 3D 的提交入口（假后端记一次 queue_submit，
  # 不调视频子表）（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
  test(
    'VID-D12V-QUE (exec)',
    executable(
      'd3d12_video_exec_test',
      files('tests/d3d12_video_exec_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # 延后段的用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/queue/）：编码队列经
  # pfnCreateCommandQueue 建出，执行器表里 ENCODE_FRAME 那一行换成"一条记录一段
  # 延后段"，任务的形状由记录载荷决定。一段的次序、连续三段的 X 次序、失败段仍
  # 信号 X、拆队列排空、设备移除时只信号不执行、载荷副本、20 段的暂存块格循环、
  # 诊断开关的两种取值（1 与 yes）（模块文档 rk3588gpu-win/docs/video/d3d12-video/queue/）。
  test(
    'VID-D12V-QUE (deferred)',
    executable(
      'd3d12_video_deferred_test',
      files('tests/d3d12_video_deferred_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-video'],
  )
  # DXGI 表项的用例（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/）：经呈现区按 168 与
  # 176 两种表大小装表，再经表里的函数指针调用伽马能力、自定义呈现时长的核对、
  # 驻留集修剪、显示模式、资源优先级、资源驻留六项与让出、收回四项，以及八个
  # D3D12 不经过的入口；出参指针为空、请求的时长与显示源号的边界取值各核对一遍。
  # 自定义呈现时长经假 kmod 设备（tests/d3d12_fake_kmod.c）的 Escape 0xC42 取回答。
  # 共用的取值头带主仓库 driver/ 的共享契约头，-I 与前端同款。
  test(
    'D12-PRES-DXGI',
    executable(
      'd3d12_dxgi_test',
      files('tests/d3d12_dxgi_test.c', 'tests/d3d12_fake_kmod.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pres'],
  )
  # 翻页呈现的用例（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）：经呈现区把设备
  # 核心表与命令列表表装好，在假运行时与假后端上建出设备、命令池、录制器、列表、
  # 队列与堆，再经表里的 pfnPresent 调用。核对三个出参的每个字段、两个可空出参
  # 为空、硬件队列有与无、hDstResource 非空，以及面为空、面数 0、子资源 1、源未
  # 建、源不是可显示资源、队列句柄为空、Bundle 列表与已关闭的列表各一次拒绝（出
  # 参保持零值、记一次命令列表错误）；私有数据大小恒 0；日志节奏的前 8 次、参数
  # 变化与第 600 次；同步间隔 0～5、6 与 0xFFFFFFFF、Flags 的每一位、AllowTearing
  # 与间隔的四种组合、面数 2、脏矩形与 OptimizeForComposition 只进详细行，以及开
  # 发板事实第 3 条的内核能力。资源描述与分配句柄取开发板实测的取值。
  test(
    'D12-PRES-FLIP',
    executable(
      'd3d12_present_test',
      files('tests/d3d12_present_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pres'],
  )
  # 呈现参数的用例（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）：不建设备，直接
  # 输入同步间隔的六个数与表外值、Flags 的每一位与保留位、AllowTearing 与间隔的
  # 四种组合、间隔的名字，以及脏矩形的个数与数组。头文件带主仓库 driver/ 的共享
  # 契约头，-I 与前端同款。
  test(
    'D12-PRES-FLIP (rules)',
    executable(
      'd3d12_present_rules_test',
      files('tests/d3d12_present_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pres'],
  )
  # 命令列表 Blt 的用例（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/ 的 Blt 一节）：经
  # 呈现区把 pfnBlt 装进命令列表表，在假运行时与假后端上建出设备、纹理、池、录制
  # 器与列表，经表里的 pfnBlt 调用。三条路各录一次（同尺寸同格式按拷贝、尺寸或
  # 格式不同按 blit、源多采样按解析），后端收到的图像、区域与过滤方式逐字段核对；
  # 拒绝（两端特性位不够、解析带拉伸或换族、旋转、同一图像重叠、整数类别不一致、
  # 源句柄为空、参数为空）各写一行原因并记一次命令列表错误；要线性过滤而源没有
  # 这一位时降为点采样并写一行；开着的渲染通道在 Blt 之前结束；后端失败报它的
  # HRESULT；已关闭的列表被公共解析拒绝。
  test(
    'D12-PRES-DXGI (blt)',
    executable(
      'd3d12_present_blt_test',
      files('tests/d3d12_present_blt_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pres'],
  )
  # 直接翻转候选的用例（模块文档 rk3588gpu-win/docs/d3d12/present/direct-flip/）：不建设备，
  # 直接按开发板实测的堆与资源描述算计划，核对六个可显示格式与四种尺寸的行距、
  # 私有标志与结论；同一份计划交给 dwm 的直接翻转询问（与 D3D 用户态驱动共用的
  # pan_wddm_display.h 的 pan_wddm_dflip_check）时 dwm 看到的字段与回答，修饰符
  # 不同与 IMMEDIATE 的对端；另核计划本身不可显示、私有标志不是 0x21、表面描述不过
  # RkgSurfValidate 三种不合格情形，线性档与 primary 档，以及类别的名字。头文件带
  # 主仓库 driver/ 的共享契约头，-I 与前端同款。
  test(
    'D12-PRES-DFLIP',
    executable(
      'd3d12_dflip_rules_test',
      files('tests/d3d12_dflip_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pres'],
  )
  # 可显示资源的判定与建法计划的用例（模块文档
  # rk3588gpu-win/docs/d3d12/present/displayable/）：开发板实测的交换链缓冲描述、六个可显示
  # 格式与表外格式、宽高与 mip 层采样的边界、Layout 的每个取值、堆标志每一位与
  # PRIMARY 的组合、四个开关档位；每个计划另过一遍内核核分配用的
  # RkgSurfValidate。后几组经填表入口建出设备，核对 pfnAllocateCb 收到的两级
  # 私有数据与大小、四个档位的 PRIMARY 位与显示源号、不能显示资源的堆与纹理的
  # 分配不变、三类失败路径（查询、建图像、核对不符）与分配收回。设备用假后端与
  # 假运行时建出，-I 与前端同款。
  test(
    'D12-PRES-DISP',
    executable(
      'd3d12_displayable_test',
      files('tests/d3d12_displayable_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pres'],
  )
  # 着色器与管线状态参数日志：两种代码头的解析、参数行的格式化与续行、详细
  # 开关下的前 8 次调用与计数汇总；参数取开发板上实际收到的值。
  test(
    'D12-LOAD-DDI (trace)',
    executable(
      'd3d12_pipeline_trace_test',
      files('tests/d3d12_pipeline_trace_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 着色器对象：对照 DDI 的 _0026 原型与结构、程序头各类拒绝、私有内存的 8 字节
  # 对齐、代码整段复制、库引用返回 E_NOTIMPL、存活着色器计数。设备对象与核心层
  # 回调由用例自备（模拟的运行时的 pfnSetErrorCb 记录拒绝）。
  test(
    'D12-DXIL-CPSO',
    executable(
      'd3d12_shader_test',
      files('tests/d3d12_shader_test.c', 'tests/d3d12_fake_rt.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-dxil'],
  )
  # 计算管线状态：对照 DDI 的 _0099 原型与结构、NodeMask、Flags、库引用、着色器
  # 句柄与根签名的校验、开发板实测入参的建成行、翻译与编译失败的回码与收尾、销毁
  # 次序与存活计数。设备经假后端建出，编译结果由假后端交回，翻译走真的翻译库。
  test(
    'D12-DXIL-CPSO (pipeline state)',
    executable(
      'd3d12_pipeline_test',
      files('tests/d3d12_pipeline_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-dxil'],
  )
  # 图形管线状态的组装（模块文档 rk3588gpu-win/docs/d3d12/gfx-pipelines/graphics-pso/）：与计算
  # 管线状态共用三个入口，按着色器句柄分路。照运行时内部图形管线的参数建一次（只有
  # 顶点着色器、三种缺省状态、点拓扑、没有渲染目标），再建顶点加像素带一个渲染目标
  # 与两元素输入布局的一次；拒绝项覆盖后续阶段、带资源的像素着色器、不支持的格式、
  # 两种着色器都给与都不给、视图实例化与库引用；计算管线状态经同一入口仍建成。
  # 设备经假后端建出，两段编译结果由假后端交回，翻译与阶段链接走真的翻译库。
  test(
    'D12-PSO-GPSO',
    executable(
      'd3d12_pipeline_gfx_test',
      files('tests/d3d12_pipeline_gfx_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-pso'],
  )
  # 着色器注释（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）：pfnRetrieveShaderComment
  # 的两次调用约定与文本。两块管线状态的私有内存按 DDI 日志里的地址
  # 0x0000011FCA650000 与 0x0000011FCA651000 用 VirtualAlloc 固定映射，期望文本因此
  # 逐字相同；文本由 calc_expect.py 第 D 节算出。后端表的 pipeline_describe 由假后端
  # 按段散列回答统计与反汇编；另用例外的管线状态句柄核三种拒绝。
  test(
    'D12-INTG-TOOL (shader comment)',
    executable(
      'd3d12_shader_comment_test',
      files('tests/d3d12_shader_comment_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-intg'],
  )
  # 三种状态对象：对照 DDI 的 0010、0095、0102 原型与结构，三种缺省描述各建一次
  # 并逐字段核对描述副本，各一项不合法的拒绝、库引用返回 E_NOTIMPL、存活计数与
  # 私有内存大小。设备对象与核心层回调由用例自备。
  test(
    'D12-PSO-STOBJ',
    executable(
      'd3d12_state_objects_test',
      files('tests/d3d12_state_objects_test.c', 'tests/d3d12_fake_rt.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pso'],
  )
  # 混合描述翻 Vulkan 颜色混合状态的用例（模块文档
  # rk3588gpu-win/docs/d3d12/gfx-pipelines/blend/）：缺省描述、独立混合、双源、逻辑运算、
  # alpha 转覆盖、写掩码为 0 与各类拒绝，并核对 19 个因子、5 个运算与 16 个逻辑
  # 运算的逐项映射。被测函数是纯函数，不建设备、不建后端对象。
  test(
    'D12-PSO-BLEND',
    executable(
      'd3d12_blend_vk_test',
      files('tests/d3d12_blend_vk_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pso'],
  )
  # 光栅化描述翻 Vulkan 光栅化状态的用例（模块文档
  # rk3588gpu-win/docs/d3d12/gfx-pipelines/rasterizer/）：缺省描述、线框、三种剔除模式、正面
  # 朝向、深度偏移三项的开启规则与四档深度格式的换算、深度裁剪与钳制、线光栅化
  # 三种可接受方式与平滑线的拒绝、强制采样数五个取值、保守光栅化的拒绝与剪刀。
  # 被测函数是纯函数，不建设备、不建后端对象。
  test(
    'D12-PSO-RAST',
    executable(
      'd3d12_rasterizer_vk_test',
      files('tests/d3d12_rasterizer_vk_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pso'],
  )
  # 深度模板描述翻 Vulkan 深度模板状态的用例（模块文档
  # rk3588gpu-win/docs/d3d12/gfx-pipelines/depth-stencil/）：缺省描述、关深度、只读深度、
  # DepthEnable=FALSE 而写掩码非零的拒绝、正反面不同的运算与掩码、两面的关闭
  # 开关四种组合、比较函数与模板运算的逐项映射、深度范围测试的拒绝与掩码。
  # 被测函数是纯函数，不建设备、不建后端对象。
  test(
    'D12-PSO-DS',
    executable(
      'd3d12_depth_stencil_vk_test',
      files('tests/d3d12_depth_stencil_vk_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-pso'],
  )
  # 设备创建与销毁的用例：直接调 d3d12_device_*，不建适配器；私有内存、两张
  # 回调表与保留地址范围由用例自备（不经过模拟的运行时）。
  test(
    'D12-LOAD-DEV',
    executable(
      'd3d12_device_test',
      files('tests/d3d12_device_test.c', 'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_test_link,
      # 合并后的 d3d12_fake_backend.c 经 d3d12_pipeline_gfx.h → d3d12_cache_link.h
      # → d3d12_cache_rules.h 引到 dxil_spirv_c.h，本目标的包含路径要带翻译库的头
      # （与其它带这一项的单测同一份 partial dependency）。
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_headers_dep],
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 后台编译排队与模式设置入口的用例：设模式、动作、出参、无效值、开关与空回调、
  # 五档假运行时（RUN_NOW / DEFER / CANCEL_NOW / FAIL / THREAD 并发排队）、
  # 销毁设备时的未收尾汇总与差值，以及设备核心表下标 114 核对。
  test(
    'D12-LOAD-BGP',
    executable(
      'd3d12_background_test',
      files('tests/d3d12_background_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-load'],
  )
  # 根签名的用例：直接调三个设备核心表项与查询函数，私有内存由用例自备；三个
  # 版本、四类根参数、64 双字上限与每一处校验各输入一次。静态采样器集合用假运
  # 行时与假后端建出设备，集合内存读回比对（与 d3d12_sampler_test 同样要驱动的
  # uapi 头）。
  test(
    'D12-BIND-RSIG',
    executable(
      'd3d12_root_signature_test',
      files('tests/d3d12_root_signature_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-bind'],
  )
  # 按架构的模板用例：三个架构各取一次函数表（架构号、名字、表不是同一个
  # 对象，五项描述符编码中除 pack_sampler 的四项函数指针非空），本前端没有
  # 编表的六个架构号取表返回 NULL，七个 GPU 号各换算一次架构（含开发板实测
  # 的 0xa8670005），再走一遍建设备时选表的算式。函数表引用
  # pan_buffer_texture_emit，因此补上 libpanfrost_lib（它带按架构的
  # pan_texture 与格式表）。
  test(
    'D12-PVK-LINK',
    executable(
      'd3d12_arch_test',
      files('tests/d3d12_arch_test.c'),
      include_directories : [inc_include, inc_src],
      link_with : d3d12_umd_arch_libs + [libpanfrost_lib],
    ),
    suite : ['d3d12', 'd3d12-pvk'],
  )
  # 缓冲视图的硬件编码（模块文档 rk3588gpu-win/docs/d3d12/binding/buffer-views/）。同一份
  # 单测按 -DPAN_ARCH=10、12、13 各编一份：经 d3d12_arch_get 取本架构的表，
  # 编出描述符后用本架构的 genxml 解包。
  foreach arch : [10, 12, 13]
    test(
      'D12-BIND-BVIEW (encode v@0@)'.format(arch),
      executable(
        'd3d12_views_test_v@0@'.format(arch),
        files('tests/d3d12_vX_views_test.c'),
        include_directories : [inc_include, inc_src, inc_panfrost],
        c_args : ['-DPAN_ARCH=@0@'.format(arch)],
        link_with : d3d12_umd_arch_libs + [libpanfrost_lib],
        dependencies : [idep_pan_packers, idep_mesautil, dep_libdrm],
      ),
      suite : ['d3d12', 'd3d12-bind'],
    )
  endforeach
  # 采样器编码（模块文档 rk3588gpu-win/docs/d3d12/textures/samplers/ 的"编码"）。同一份单测
  # 按 -DPAN_ARCH=10、12、13 各编一份：经 d3d12_arch_get 取本架构的表，把 DDI
  # 描述换成采样器参数后编出 32 字节的 Sampler，再用本架构的 genxml 解包逐字段
  # 核对；三份编码对同一组参数逐字节相同。
  foreach arch : [10, 12, 13]
    test(
      'D12-TEX-SAMP (encode v@0@)'.format(arch),
      executable(
        'd3d12_sampler_encode_test_v@0@'.format(arch),
        files('tests/d3d12_vX_sampler_test.c'),
        include_directories : [inc_include, inc_src, inc_panfrost],
        c_args : ['-DPAN_ARCH=@0@'.format(arch)],
        link_with : d3d12_umd_arch_libs + [libpanfrost_lib],
        dependencies : [idep_pan_packers, idep_mesautil, dep_libdrm],
      ),
      suite : ['d3d12', 'd3d12-tex'],
    )
  endforeach
  # 模拟的运行时按装载与建设备的次序走全程的用例：两张设备回调表、四张表的
  # 填写、同一适配器建拆 50 次、开关适配器 50 轮与 CloseAdapter 先于
  # DestroyDevice 的次序。
  test(
    'D12-TEST-UNIT',
    executable(
      'd3d12_walk_test',
      files('tests/d3d12_walk_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      # 与 d3d12_adapter_test 同一原因：d3d12_fake_backend.c 引到 dxil_spirv_c.h。
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_headers_dep],
    ),
    suite : ['d3d12', 'd3d12-test'],
  )
  # 内部设备的用例：内部实例不经加载器建拆一次；预设 kmod 设备时物理设备直接采用
  # 那一个（以分配器收到该设备的 free 为判据，期间不再向内核查）；不预设时仍按
  # LUID 建，PC 上没有本驱动适配器时返回 VK_ERROR_INCOMPATIBLE_DRIVER。逻辑设备
  # 建成之后依次运行队列、绑定、命令、纹理与绘制五组用例（queue/bind/cmd/texture/
  # draw 的 *_panvk_cases.c）。
  if libd3d12_panvk_dev.length() > 0
    test(
      'D12-PVK-DEV',
      executable(
        'd3d12_panvk_device_test',
        files('tests/d3d12_panvk_device_test.c', 'tests/d3d12_fake_kmod.c',
              'tests/d3d12_fake_kmod_queue.c',
              'tests/d3d12_queue_panvk_cases.c',
              'tests/d3d12_present_panvk_cases.c',
              'tests/d3d12_bind_panvk_cases.c',
              'tests/d3d12_cmd_panvk_cases.c',
              'tests/d3d12_texture_panvk_cases.c',
              'tests/d3d12_draw_panvk_cases.c',
              # 命令九项、纹理五项经假后端核参数与失败注入的用例
              # （d3d12_fake_backend.c 是多个用例共用的一份，装到这里要能解析
              # d3d12_device_set_backend_for_test 所在的前端库，链接行已带）。
              'tests/d3d12_fake_backend.c'),
        include_directories : [
          inc_include,
          inc_src,
          inc_panfrost,
          include_directories('../vulkan'),
        ],
        c_args : [no_override_init_args] + drv_inc_args,
        # 用例经真的后端表（d3d12_device_backend_panvk）建拆一条队列，后端表所在
        # 的目标文件还引用适配器的两个入口与日志模块，因此一并链接前端库与三份
        # 按架构的模板。
        link_with : [libpanvk, libd3d12umd_fe] + d3d12_umd_arch_libs +
                    d3d12_panvk_dev_link,
        # 绘制一节的用例把图形语料经翻译入口译成 SPIR-V，再经图形编译入口编译
        # （d3d12_gfx_shader_compile_test.c 的同一输入）：翻译入口在前端库里，它
        # 调的翻译库是 C++，因此带 dxil_spirv_dep、链接语言取 cpp。
        dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
        link_language : 'cpp',
      ),
      suite : ['d3d12', 'd3d12-pvk'],
      # 空闲的电脑上约 1.5 s；8 进程并行且同机构建占满处理器时实测 42～82 s，超过
      # meson 缺省的 30 s。60 s 配 mesa\build.ps1 -Test 的 --timeout-multiplier 3，
      # 实际上限 180 s，约为实测最大值的两倍；不另乘大的超时，测试停止响应时最多等 180 s。
      timeout : 60,
    )
    # 内部接口头的检查（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）：两个文件各自除
    # C 与 C++ 的标准头之外仅包含 panvk_d3d12.h，C 与 C++ 各编一次，头文件缺了它自己
    # 要用的头时这里就编不过。包含路径不能作为判据：d3d12_panvk_dev_deps 把 src/、
    # src/panfrost/genxml/ 等目录一并带进来。用例另取每个声明的地址，声明了却没有实现
    # 的函数在链接期报错。
    test(
      'D12-PVK-API (C)',
      executable(
        'd3d12_panvk_api_test_c',
        files('tests/d3d12_panvk_api_test.c'),
        include_directories : [inc_include, include_directories('../vulkan')],
        link_with : [libpanvk] + d3d12_panvk_dev_link,
        dependencies : d3d12_panvk_dev_deps,
      ),
      suite : ['d3d12', 'd3d12-pvk'],
    )
    test(
      'D12-PVK-API (C++)',
      executable(
        'd3d12_panvk_api_test_cpp',
        files('tests/d3d12_panvk_api_test.cpp'),
        include_directories : [inc_include, include_directories('../vulkan')],
        link_with : [libpanvk] + d3d12_panvk_dev_link,
        dependencies : d3d12_panvk_dev_deps,
      ),
      suite : ['d3d12', 'd3d12-pvk'],
    )
    # 两份 api 结构的覆盖：头文件的每个内部入口要么装进两份 api 结构，要么列在
    # 脚本的 NOT_IN_API 名单里并写明原因（名单只在脚本里维护）。
    test(
      'D12-PVK-API (coverage)',
      prog_python,
      args : ['-I', files('tests/d3d12_panvk_api_coverage.py'),
              files('../vulkan/panvk_d3d12.h', 'tests/d3d12_panvk_api_test.c',
                    'tests/d3d12_panvk_api_test.cpp')],
      suite : ['d3d12', 'd3d12-pvk'],
    )
    # 编译接入（模块文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/）：假 kmod 设备上的内部
    # 逻辑设备把语料经翻译入口译成 SPIR-V，再交给 PanVK 的编译回调。两条空语料
    # 编出 0 字节；带资源的语料各配一个覆盖它的根签名，编成非空的 Mali 二进制。
    # 拆完之后假传输的分配数与销毁数相等。源文件是 C，翻译库是 C++，链接语言取
    # cpp。
    # 第 3 套布局的绑定与描述符下标核对读 PanVK 的布局结构
    # （panvk_descriptor_set_layout.h 不定义 PAN_ARCH 即报错），因此与
    # panvk_d3d12_gfx_shader.c 同取 10；读的字段（binding_count、desc_idx）不含
    # 按架构展开的成员，在 v10、v12、v13 上相同。开发板取回的 GEMM 原件从
    # tests/board/ 读（D3D12_BOARD_SHADER_DIR，与 D12-DXIL-DXSPV (board) 同一目录）。
    test(
      'D12-DXIL-HOOK',
      executable(
        'd3d12_shader_compile_test',
        files('tests/d3d12_shader_compile_test.c', 'tests/d3d12_fake_kmod.c',
              'tests/d3d12_fake_rt.c', 'tests/d3d12_fake_backend.c'),
        include_directories : [
          inc_include,
          inc_src,
          inc_panfrost,
          include_directories('../vulkan'),
        ],
        c_args : [no_override_init_args, '-DPAN_ARCH=10'] + drv_inc_args + [
          '-DD3D12_BOARD_SHADER_DIR="@0@"'.format(
            (meson.current_source_dir() / 'tests' / 'board').replace('\\', '/')),
        ],
        link_with : d3d12_test_link,
        dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
        link_language : 'cpp',
      ),
      suite : ['d3d12', 'd3d12-dxil'],
    )
    # 图形两段编译（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/ 与
    # rk3588gpu-win/docs/d3d12/shaders/compile-hook/）：假 kmod 设备上的内部逻辑设备把 T2 的
    # 图形语料译成 SPIR-V，再经图形编译入口一起编译。同形顶点着色器单独编、
    # 顶点加常量颜色像素两段一起编（链接）、点拓扑变体、参数与状态不合法以及
    # 截断码流的拒绝各一遍。源文件是 C，翻译库是 C++，链接语言取 cpp。
    # 启用特性的用例读编出变体的 pan_shader_info（panvk_shader.h
    # 不定义 PAN_ARCH 即报错），因此与 panvk_d3d12_gfx_shader.c 同取 10；读的
    # 字段（info、bin_size 的偏移）在 v10、v12、v13 上相同。
    test(
      'D12-GSH-COMP',
      executable(
        'd3d12_gfx_shader_compile_test',
        files('tests/d3d12_gfx_shader_compile_test.c',
              'tests/d3d12_fake_kmod.c', 'tests/d3d12_fake_rt.c',
              'tests/d3d12_fake_backend.c'),
        include_directories : [
          inc_include,
          inc_src,
          inc_panfrost,
          include_directories('../vulkan'),
        ],
        c_args : [no_override_init_args, '-DPAN_ARCH=10'] + drv_inc_args,
        link_with : d3d12_test_link,
        dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
        link_language : 'cpp',
      ),
      suite : ['d3d12', 'd3d12-gsh'],
    )
    # 不连适配器的编译设备（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 的"编译
    # 设备"）：前端设备建在离线传输上（pan_wddm_offline.h），与假 kmod
    # （tests/d3d12_fake_kmod.c，props=true）建出的用户态一侧逐项对照。计算管线
    # 状态、图形各阶段编译与序列化字节、能力回答、报错路径与 20 次建拆的未归还
    # 分配数都在这里核对。用例建真的 PanVK 设备，因此放在这一段。
    test(
      'D12-CACH-COMPILE',
      executable(
        'd3d12_compile_device_test',
        files('tests/d3d12_compile_device_test.c', 'tests/d3d12_fake_kmod.c'),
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
    )
    # 输入布局与顶点输入（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/input-layout/）：对象
    # 三个表项的大小、建立、销毁与计数，合法性规则的拒绝，以及元素表加顶点输入
    # 签名翻成 Vulkan 顶点输入的纯函数：一元素与多元素、追加对齐偏移、两个输入
    # 槽、按实例步进率 1 与 3、不支持的格式、签名缺元素、没有输入布局的管线，
    # 与实现报出的能力上限的拒绝。翻译入口的实现在 PanVK 一侧的静态库里，
    # 因此用例放在这一段。
    test(
      'D12-GSH-INPUT',
      executable(
        'd3d12_element_layout_test',
        files('tests/d3d12_element_layout_test.c', 'tests/d3d12_fake_rt.c'),
        include_directories : [inc_include, inc_src],
        c_args : drv_inc_args,
        link_with : d3d12_test_link,
        dependencies : d3d12_panvk_dev_deps,
      ),
      suite : ['d3d12', 'd3d12-gsh'],
    )
    # 派发的用例（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch/）：经
    # d3d12_ddi_area_command_lists 装表后调 pfnDispatch。前十个用例的设备用假
    # 后端与假运行时建出，管线状态用真的翻译与假后端的编译从语料建出：状态门、
    # 没有管线状态、不是建成的管线状态、没有根签名、根签名摘要四项不符、维数
    # 0/1/65535/65536、第一次派发绑定并上传与第二次只派发、新录后重绑、换管线
    # 状态后重绑、上传失败（注入 cmd_push_root 失败）不派发并报列表错误各一遍。
    # 第十一个用例把内部逻辑设备建在假 kmod 设备上，管线状态（真的翻译与真的
    # PanVK 编译）、命令池、命令缓冲、上传、绑定与派发都经真的后端表；源文件是
    # C，翻译库是 C++，链接语言取 cpp。
    test(
      'D12-CMD-DISP',
      executable(
        # Windows 的安装程序检测把文件名含 patch 的 32 位无清单程序当作安装程序，
        # 运行它要求提升权限（CreateProcess 报 740），x86 档因此换一个可执行文件
        # 名，用例名与内容不变。
        host_machine.cpu_family() == 'x86'
          ? 'd3d12_cmd_disp_test'
          : 'd3d12_cmd_dispatch_test',
        files('tests/d3d12_cmd_dispatch_test.c', 'tests/d3d12_fake_rt.c',
              'tests/d3d12_fake_backend.c', 'tests/d3d12_fake_kmod.c'),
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
      suite : ['d3d12', 'd3d12-cmd'],
    )
    # 内部计算着色器的用例（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch/ 的微模块
    # "D12-CMD-DISP-ISH 内部计算着色器"）：推常量块与生成的码流对照、按设备
    # 编译与销毁、派发助手之后下一次派发重绑与重传。前几个用例的设备用假后端
    # 与假运行时建出（编译由假后端交回哨兵）；最后一个用例把内部逻辑设备建在
    # 假 kmod 设备上，两份生成的码流经真的后端表编出（生成的 SPIR-V 编不出，
    # 本微模块按任务单停下）。源文件是 C，翻译库是 C++，链接语言取 cpp。
    test(
      'D12-CMD-DISP (internal shaders)',
      executable(
        'd3d12_internal_shader_test',
        files('tests/d3d12_internal_shader_test.c', 'tests/d3d12_fake_rt.c',
              'tests/d3d12_fake_backend.c', 'tests/d3d12_fake_kmod.c'),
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
      suite : ['d3d12', 'd3d12-cmd'],
    )
  endif
  # 翻译库的接入检查：源文件是 C，库是 C++。按 C 链接时解析不到 C++ 运行时，
  # 因此链接语言取 cpp。不链前端：本用例仅核对翻译库自己的版本与选项。
  test(
    'D12-DXIL-DXSPV',
    executable(
      'd3d12_dxil_spirv_smoke_test',
      files('tests/d3d12_dxil_spirv_smoke_test.c'),
      dependencies : [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-dxil'],
  )
  # DXIL 程序头（模块文档 rk3588gpu-win/docs/d3d12/shaders/dxil-container/）。
  # 纯函数在头文件里。单测包含该头，并链接前端以调用长度检查。
  test(
    'D12-DXIL-CONT',
    executable(
      'd3d12_dxil_program_test',
      files('tests/d3d12_dxil_program_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-dxil'],
  )
  # DXBC 令牌流与容器（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-container/）。
  # 纯函数在头文件里；语料是 fxc 编出的容器与它的 DDI 形式
  # （tests/dxbc/gen_dxbc_corpus.py 生成）。单测链接前端以调用长度检查。
  test(
    'D12-GSH-DXBC',
    executable(
      'd3d12_dxbc_program_test',
      files('tests/d3d12_dxbc_program_test.c', 'd3d12_dxbc_program.h',
            'tests/d3d12_dxbc_corpus.h'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-gsh'],
  )
  # 签名部件的合成（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-container/ 的签名
  # 合成）：DDI 条目合成 ISG1/OSG1/PSG1 与读回，语料与识别的单测共用。
  # 被测的 d3d12_dxbc_signature.c 编在前端库里，链接前端取它的目标文件。
  test(
    'D12-GSH-DXBC (signature)',
    executable(
      'd3d12_dxbc_signature_test',
      files('tests/d3d12_dxbc_signature_test.c', 'd3d12_dxbc_signature.c',
            'd3d12_dxbc_signature.h', 'tests/d3d12_dxbc_corpus.h'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-gsh'],
  )
  # DXBC 容器的合成与令牌流的声明扫描（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/
  # dxbc-container/ 的容器合成）：语料合成容器后交翻译库的 DXBC 入口解析，
  # 程序数据部件与 fxc 原容器逐字节相同；扫描取插值模式、专有输出、强制
  # 提前深度与资源个数。被测的 d3d12_dxbc_container.c 编在前端库里；源文件
  # 是 C，翻译库是 C++，链接语言取 cpp。
  test(
    'D12-GSH-DXBC (container)',
    executable(
      'd3d12_dxbc_container_test',
      files('tests/d3d12_dxbc_container_test.c', 'd3d12_dxbc_container.c',
            'd3d12_dxbc_container.h', 'd3d12_dxbc_signature.c',
            'd3d12_dxbc_signature.h', 'tests/d3d12_dxbc_corpus.h'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-gsh'],
  )
  # DXIL 译成 SPIR-V（模块文档 rk3588gpu-win/docs/d3d12/shaders/dxil-to-nir/）。
  # 源文件是 C，翻译库是 C++。链接语言取 cpp，否则找不到 C++ 运行时。
  test(
    'D12-DXIL-NIR',
    executable(
      'd3d12_shader_dxil_test',
      files('tests/d3d12_shader_dxil_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-dxil'],
  )
  # 开发板取回的着色器原件离线翻译与翻译库中止的拦截（模块文档
  # rk3588gpu-win/docs/d3d12/shaders/dxil-spirv/testing.md）。原件以文件存放在
  # tests/board/，单测按编译期写入的目录读取（命令行第一个参数可换目录）。
  # 中止跨过 C++ 栈帧的用例在 tests/d3d12_dxil_board_test_cpp.cpp。翻译库是
  # C++，链接语言取 cpp。
  test(
    'D12-DXIL-DXSPV (board)',
    executable(
      'd3d12_dxil_board_test',
      files('tests/d3d12_dxil_board_test.c',
            'tests/d3d12_dxil_board_test_cpp.cpp', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args + [
        '-DD3D12_BOARD_SHADER_DIR="@0@"'.format(
          (meson.current_source_dir() / 'tests' / 'board').replace('\\', '/')),
      ],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-dxil'],
  )
  # DXBC 令牌流译成 SPIR-V（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/dxbc-spirv/）。
  # 语料是 fxc 编出的计算着色器（tests/dxbc/gen_dxbc_corpus.py），每份配对应
  # 的根签名译一次；失败行、入口核对与合成容器的落盘各有用例。被测的两个源
  # 文件编在前端库里，单测链接前端取它们的目标文件。源文件是 C，翻译库是
  # C++，链接语言取 cpp。
  test(
    'D12-GSH-DBSPV',
    executable(
      'd3d12_shader_dxbc_test',
      files('tests/d3d12_shader_dxbc_test.c', 'd3d12_shader_dxbc.h',
            'tests/d3d12_dxbc_corpus.h', 'tests/d3d12_dxil_corpus.h',
            'tests/d3d12_fake_rt.c', 'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-gsh'],
  )
  # 阶段链接与插值（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/linkage/）：顶点输出与像素
  # 输入的签名副本按寄存器与掩码算两份变体键，位置号、分量、五种插值方式、裁剪
  # 与剔除距离、未写的输入读 0 与 32 项上限各有用例。语料是 dxc 编出的真实
  # DXIL 程序。源文件是 C，翻译库是 C++，链接语言取 cpp。
  test(
    'D12-GSH-LINK',
    executable(
      'd3d12_shader_link_test',
      files('tests/d3d12_shader_link_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-gsh'],
  )
  # 细分规则头的用例：只 include d3d12_tess_rules.h 逐值输入。15 个补丁拓扑原值
  # 的控制点数，手写最小 SPIR-V 码流的外壳与域段细分信息、几何段五种输入图元逐
  # 字段核，魔数、长度、指令流、入口与执行模式冲突各原因码，管线状态判定两个
  # 函数的每个结果码至少一个输入（模块文档
  # rk3588gpu-win/docs/d3d12/gs-tess-so/tessellation/）。
  test(
    'D12-GTS-TESS (rules)',
    executable(
      'd3d12_tess_rules_test',
      files('tests/d3d12_tess_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-gts'],
  )
  # 资源绑定映射（模块文档 rk3588gpu-win/docs/d3d12/shaders/resource-lowering/）：被测函数是
  # 纯函数头 d3d12_dxil_bindings.h，单测用 C 结构建根签名，再按类别、种类、空间
  # 与寄存器逐个映射。头文件里的绑定结构来自翻译库，单测因此只取它的包含路径。
  test(
    'D12-DXIL-LOWER (bindings)',
    executable(
      'd3d12_dxil_bindings_test',
      files('tests/d3d12_dxil_bindings_test.c', 'd3d12_dxil_bindings.h',
            'tests/d3d12_fake_rt.c', 'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_headers_dep],
    ),
    suite : ['d3d12', 'd3d12-dxil'],
  )
  # 描述符堆的记录、句柄与分配布局（模块文档
  # rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/）。被测代码在两个头文件里，不建设备、
  # 不建堆。Type、Flags、NodeMask、NumDescriptors 取边界与头文件里的未定取值。
  test(
    'D12-BIND-DHEAP (rules)',
    executable(
      'd3d12_descriptor_heap_rules_test',
      files('tests/d3d12_descriptor_heap_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-bind'],
  )
  # 描述符堆对象（模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/）。四类与两种
  # 可见性的建拆、句柄、着色器可见堆的内嵌堆与映射次序、写入后两侧逐字节一致、
  # 导入与映射失败后的释放、两个线程各建拆 20 块。假后端打开可写映射。
  test(
    'D12-BIND-DHEAP (object)',
    executable(
      'd3d12_descriptor_heap_test',
      files('tests/d3d12_descriptor_heap_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-bind'],
  )
  # 描述符拷贝（模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-copy/）。CPU 侧与着色器
  # 可见堆之间的复制、区间配对、拒绝时跳过当前区间对、详细行的 CRC32，以及
  # 两个线程向不相交区间各复制 1000 次。假后端打开可写映射。
  test(
    'D12-BIND-DCOPY',
    executable(
      'd3d12_descriptor_copy_test',
      files('tests/d3d12_descriptor_copy_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-bind'],
  )
  # DXGI 格式到 pipe 格式与元素字节数（模块文档
  # rk3588gpu-win/docs/d3d12/textures/formats/）。dxgiformat.h 的每个取值都输入一次。
  # 无类型格式返回 PIPE_FORMAT_NONE。缓冲常用格式核对 pipe 格式与字节数。
  test(
    'D12-TEX-FMT',
    executable(
      'd3d12_format_test',
      files('tests/d3d12_format_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_mesautilformat],
    ),
    suite : ['d3d12', 'd3d12-tex'],
  )
  # 格式能力的两个设备核心表入口（模块文档 rk3588gpu-win/docs/d3d12/textures/formats/）：
  # 纯函数（位换算、单格式的多重采样答案、族内交集）直接调用；入口在一张静态
  # 的设备对象上经假后端查询，核对全部 DXGI 取值、名单内格式、采样数 0～33 与
  # Flags 0、1、2、输出指针为空与族内取交集的查询次序。
  test(
    'D12-TEX-FMT (support)',
    executable(
      'd3d12_format_support_test',
      files('tests/d3d12_format_support_test.c', 'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      # 视频位：被测的 d3d12_format_support_video_bits 经 C 外壳取格式支持位与
      # 处理位（idep_rkvcore），设备的三个报出判定来自 d3d12_video_caps.c（它经
      # 编码库的布局函数取堆的块大小，idep_rkvenc）；用例本身也调 C 外壳求出
      # 期望值。
      dependencies : d3d12_panvk_dev_deps + [idep_rkvcore, idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-tex'],
  )
  # 纹理对象的用例：经填表入口装好 memory 一区的入口，建拆提交纹理与放置纹理。
  # 设备用假后端与假运行时的核心层分配回调建出（PC 上没有本驱动的适配器）；每种
  # 维度与布局类别各建拆一次，核对后端的查询与建立次序、参数、偏移与大小；描述
  # 校验失败、查询失败、建立失败与放置越界各注入一次，核对收尾次序与私有内存为
  # 零值；对纹理做驻留与逐出；两个线程在同一堆的不同偏移上各建拆 200 次（模块文档
  # rk3588gpu-win/docs/d3d12/textures/texture-resources/testing.md）。第 10 组的编码只供参考
  # 用例按编码库算重建帧字节数的期望，idep_rkvenc 带编码库的包含目录与库本体。
  test(
    'D12-TEX-TRES (object)',
    executable(
      'd3d12_texture_test',
      files('tests/d3d12_texture_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-tex'],
  )
  # 纹理描述校验、子资源个数与最细一级 mip 字节数的用例：只 include
  # d3d12_texture_rules.h（块几何经 d3d12_format.c 的纯函数回答），不建设备、
  # 不建纹理；三种维度取上限与上限加一，MipLevels 取完整链与完整链加一，
  # 标志逐位与组合，Format 的无类型、深度与表外取值输入平面数与 mip0 字节
  # 数，大小上限核对 32 位字段的边界（模块文档
  # rk3588gpu-win/docs/d3d12/textures/texture-resources/）。
  test(
    'D12-TEX-TRES (rules)',
    executable(
      'd3d12_texture_rules_test',
      files('tests/d3d12_texture_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-tex'],
  )
  # 采样器反馈图的纯规则用例：两种不透明格式与反馈资源位、mip 区域边界、
  # 解码与填充尺寸、D3D 子资源次序，以及纹理或缓冲转码的格式、尺寸、层数、
  # mip 数、子资源与源矩形。只 include d3d12_feedback_rules.h，不建设备。
  test(
    'D12-ADV-SFB (rules)',
    executable(
      'd3d12_feedback_rules_test',
      files('tests/d3d12_feedback_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-adv'],
  )
  # 加速结构构建输入纯函数的用例（模块文档
  # rk3588gpu-win/docs/d3d12/advanced/raytracing/）：只 include d3d12_rt_rules.h，不建设备、不调
  # Vulkan；构建与几何标志的位、13 种顶点格式与 3 种索引格式的编号、四个拷贝模式
  # 与四种构建后信息的编号逐值核对，开发板实测的四组构建入参原样输入一遍，
  # 序列化头的大小与偏移、驱动匹配标识的四种状态各核对一次。
  test(
    'D12-ADV-RT (rules)',
    executable(
      'd3d12_rt_rules_test',
      files('tests/d3d12_rt_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-adv'],
  )
  # 光追状态对象建立输入整理的用例（模块文档
  # rk3588gpu-win/docs/d3d12/advanced/raytracing/）：只 include d3d12_rtso_rules.h，不建设备、
  # 不调 Vulkan；子对象类型、状态对象类型、命中组类型、导出摘要标志、状态对象标志
  # 与管线标志的每个取值与一个表外取值各输入一遍，两个 DXR 样例的子对象组合各一例，
  # 命中组与两个配置的拒绝逐条核对，DXIL 库的容器头、每类上限与两版管线配置的
  # 构建号边界各核对一次。
  test(
    'D12-ADV-RT (rtso rules)',
    executable(
      'd3d12_rtso_rules_test',
      files('tests/d3d12_rtso_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-adv'],
  )
  # 光追状态对象三项的用例（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）：经
  # d3d12_ddi_area_pipelines 装表之后调大小、建立与销毁，设备用假后端与假运行时
  # 建出。库是探针库 rtp_lib 的 DXIL 部分（十个导出）；两个 DXR 样例的子对象组合
  # 各一例，交下的阶段、组、库接口、推常量与四套布局逐项核对，标识与组栈大小抄进
  # 导出表、缺省栈大小按规范公式核对；类型 4、类型 0、已有的集合子对象、翻译失败、
  # 后端建管线失败与取组句柄失败、缺两个配置、空的根签名句柄、命中组的导出名不在
  # 摘要里各一例，拒绝之后对象没有建成、销毁不调后端。
  # 着色器执行重排的一例把状态对象交下的三个阶段按 Vulkan 的库管线入口重建成一条
  # PanVK 的库管线（驱动的阶段准备：转 NIR、命中对象降低、预处理），再用
  # panvk_nir_rt_build_monolithic 展开成整条管线的计算着色器、按设备的 preprocess_nir
  # 预处理之后在主机 NIR 解释器（../vulkan/tests/panvk_nir_exec.c）上执行，核对载荷
  # 与记录缓冲。解释器与 PanVK 的整条库都要进这一份，编法照
  # src/panfrost/vulkan/meson.build 的 panvk_rt_spv_test：只编 PAN_ARCH=10 一份。
  test(
    'D12-ADV-RT (state object)',
    executable(
      'd3d12_rt_state_object_test',
      files('tests/d3d12_rt_state_object_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c',
            '../vulkan/tests/panvk_nir_exec.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args + ['-DPAN_ARCH=10'],
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_panvk_offline_v10],
    ),
    suite : ['d3d12', 'd3d12-adv'],
  )
  # 光线追踪两个命令列表表项的用例（模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）：
  # 经 d3d12_ddi_area_command_lists 装表之后调 pfnSetPipelineState1 与
  # pfnDispatchRays，设备用假后端与假运行时建出。设光追管线状态（空句柄、非光追
  # 对象、建成对象与计算管线状态替换各一遍）；DispatchRays 的九例判例（对齐、步长
  # 48 与 4128、2^30 与 2^30+1、深度 0）逐例核对后端有没有收到 TraceRays 与原因行；
  # 没有设管线、设的是计算管线各一例；光追状态之后计算派发仍走计算路径；同一管线
  # 连续两次派发只绑一次、复位之后重新绑并重设栈大小（栈大小是状态对象的缺省值）。
  test(
    'D12-ADV-RT (rays)',
    executable(
      'd3d12_cmd_rays_test',
      files('tests/d3d12_cmd_rays_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-adv'],
  )
  # 加速结构预建信息、构建与驱动匹配标识的用例（模块文档
  # rk3588gpu-win/docs/d3d12/advanced/raytracing/）：经 d3d12_ddi_area_queries 与
  # d3d12_ddi_area_command_lists 装好两区，设备用假后端与假运行时建出；层级两档各
  # 核一遍，适配器回答 0 时两项设备级查询保持不支持的回答、不调后端，回答 1.1 时
  # 预建信息调假后端取大小按原样写回、驱动匹配标识按假后端
  # 交回的 32 字节比较四态、构建经录制中的命令列表把目标与草稿经地址查找表换出
  # 后调假后端，拒绝（表外标志、四个地址的对齐、地址查不到）各写一行原因不录，
  # 开发板实测的四组构建入参原样输入一遍。
  test(
    'D12-ADV-RT (rtas)',
    executable(
      'd3d12_cmd_rtas_test',
      files('tests/d3d12_cmd_rtas_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-adv'],
  )
  # 保留（平铺）资源规则头的纯函数单测：标准块形状、Tier 1/2 打包起点、
  # 块号空间、区域展开与范围配给、打包整体校验、CopyTiles 每块像素盒与缓冲
  # 偏移；不建设备，不分配内存，仅依赖 d3d12_format.c 与 d3d12_texture_rules.h。
  test(
    'd3d12_tile_rules_test',
    executable(
      'd3d12_tile_rules_test',
      files('tests/d3d12_tile_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-tile'],
  )
  # 保留资源的用例（模块文档 rk3588gpu-win/docs/d3d12/tiled/reserved/）：经填表入口装好 memory
  # 区与 textures 区，按开发板实测的入参建保留缓冲与纹理；描述逐项拒绝、mip 尾与
  # 规则的三种关系、块表与零页、绑定与销毁的次序各一组。设备用假后端与假运行时
  # 的核心层分配回调建出（PC 上没有本驱动的适配器）。
  test(
    'D12-TILE-RSVD (reserved)',
    executable(
      'd3d12_reserved_test',
      files('tests/d3d12_reserved_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-tile'],
  )
  # 块映射的用例（模块文档 rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）：经填表入口装好
  # queues、memory 与 textures 区，在假后端上建保留缓冲与保留纹理和几个堆；
  # calc_expect.py 的 UpdateTileMappings 三例、两个堆、堆越界与类别、打包段整体、
  # 队列次序与完成点、绑定失败的恢复与报告、DDI 入参的两种形式各一组。
  test(
    'D12-TILE-MAP (tile mappings)',
    executable(
      'd3d12_tile_map_test',
      files('tests/d3d12_tile_map_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-tile'],
  )
  # 驻留表的用例（模块文档 rk3588gpu-win/docs/d3d12/tiled/tier2/）：表头与块字节的纯函数，
  # calc_expect.py 的 UpdateTileMappings 三例之后表里的每个字节，打包段整体一个
  # 字节，SRV、UAV 辅助数组里的驻留表地址与复制描述符，层级 2 时提交之后的零页
  # 清零。设备用假后端与假运行时的核心层回调建出。
  test(
    'D12-TILE-TIER2 (residency)',
    executable(
      'd3d12_tile_residency_test',
      files('tests/d3d12_tile_residency_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-tile'],
  )
  # 层级 2 着色器降级的用例（模块文档 rk3588gpu-win/docs/d3d12/tiled/tier2/）：足迹的 CPU 版按
  # calc_expect.py 足迹一段的四个输入逐块断言，另有越边、跨块、类型化缓冲与级范围
  # 各例；钳制的偏置；手造 NIR 经降级后的指令形态，没有 is_sparse 与 min_lod 的
  # 着色器打印比对不变；假 kmod 设备上的内部逻辑设备核对登记降级前后能力的放行与
  # 拒绝，并把探针的反馈与钳制两份计算着色器（DXIL）译成 SPIR-V、降级后编成 Mali
  # 二进制。PanVK 的头要 PAN_ARCH（同 d3d12_shader_compile_test 取 10），翻译库是
  # C++，链接语言取 cpp。
  if libd3d12_panvk_dev.length() > 0
    test(
      'D12-TILE-TIER2 (shader lowering)',
      executable(
        'd3d12_nir_lower_tiled_test',
        files('tests/d3d12_nir_lower_tiled_test.c', 'tests/d3d12_fake_kmod.c',
              'tests/d3d12_fake_rt.c', 'tests/d3d12_fake_backend.c'),
        include_directories : [
          inc_include,
          inc_src,
          inc_panfrost,
          include_directories('../vulkan'),
        ],
        c_args : [no_override_init_args, '-DPAN_ARCH=10'] + drv_inc_args,
        link_with : d3d12_test_link,
        dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
        link_language : 'cpp',
      ),
      suite : ['d3d12', 'd3d12-tile'],
    )
  endif
  # 块拷贝的用例（模块文档 rk3588gpu-win/docs/d3d12/tiled/copy-tiles/）：计划函数按
  # calc_expect.py 的 CopyTiles 一段逐值断言，方向、打包块、采样数与线性缓冲区间
  # 的拒绝各一例；入口经填表装好，在假后端上建保留纹理、保留缓冲与提交缓冲，核对
  # 两个方向交给后端的区域、缓冲拷贝的截短与两次屏障（带 NO_HAZARD 时少前一次）。
  test(
    'D12-TILE-COPY (copy tiles)',
    executable(
      'd3d12_cmd_tile_copy_test',
      files('tests/d3d12_cmd_tile_copy_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-tile'],
  )
  # 建图像参数、布局类别掩码、对齐与分配信息、子资源下标的用例：只 include
  # d3d12_layout_rules.h（格式换算经 d3d12_format.c、完整链经
  # d3d12_texture_rules.h 的纯函数回答），不建设备、不建纹理；每种维度与
  # 标志组合换用途位与建立标志，立方可兼容的边界，掩码按放置方式与堆的
  # CPU 属性，对齐按 AlignmentRestriction 的五个取值交叉分支，子资源下标
  # 三个方向往返（模块文档 rk3588gpu-win/docs/d3d12/textures/layouts/）。第 11 组的重建帧
  # 字节数按编码库的两个布局函数求期望并调 d3d12_video_enc_layout.h 的被测
  # 函数，idep_rkvenc 带编码库的包含目录与库本体。
  test(
    'D12-TEX-LAYT (rules)',
    executable(
      'd3d12_layout_rules_test',
      files('tests/d3d12_layout_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_mesautilformat, idep_rkvenc],
    ),
    suite : ['d3d12', 'd3d12-tex'],
  )
  # 纹理的 SRV、UAV、RTV、DSV 描述到视图参数的用例：只 include
  # d3d12_texture_view_rules.h（格式族与平面数经 d3d12_format.c、完整链经
  # d3d12_texture_rules.h 的纯函数回答），不建设备、不建视图；四种描述各取
  # 每种视图维度的合法与越界，维度与资源维度的相容、立方的三个资源条件、
  # 同族格式、平面切片、分量映射的取值与解码、DSV 只读标志、最小 LOD 的
  # NaN 与无穷、缓存键的逐项比较（模块文档
  # rk3588gpu-win/docs/d3d12/textures/texture-views/ 的"规则"）。
  test(
    'D12-TEX-TVIEW (rules)',
    executable(
      'd3d12_texture_view_rules_test',
      files('tests/d3d12_texture_view_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [idep_mesautilformat],
    ),
    suite : ['d3d12', 'd3d12-tex'],
  )
  # 采样器描述的校验与换算的用例：只 include d3d12_sampler_rules.h（错误结构经
  # d3d12_texture_rules.h 回答），不建设备、不建采样器；头文件过滤枚举的 40 个
  # 取值各核缩小、放大、mip、归约、比较与各向异性，位域上拼得出但枚举没有的取值
  # 与窄用途的单比特过滤拒绝，寻址 0～6、比较函数 0～9、各向异性 0/1/16/17、标志
  # 0～3，LOD 偏置的 NaN 与两个无穷钳到 ±15.99，浮点与整数边框色、静态采样器的
  # 五个边框色取值（模块文档 rk3588gpu-win/docs/d3d12/textures/samplers/ 的"规则"）。
  test(
    'D12-TEX-SAMP (rules)',
    executable(
      'd3d12_sampler_rules_test',
      files('tests/d3d12_sampler_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-tex'],
  )
  # 采样器入口与静态采样器编码的用例（模块文档 rk3588gpu-win/docs/d3d12/textures/samplers/
  # 的"入口"与"静态采样器编码"）：经 d3d12_ddi_area_descriptors 装好设备核心表，
  # 采样器堆用假后端与假运行时的核心层分配回调建出。同一条采样器写进 CPU 侧堆
  # 与着色器可见堆，硬件描述与按架构编出的 32 字节逐字节相同，保留的 24 字节为
  # 0，着色器可见堆的 GPU 数组与 CPU 副本一致；描述符拷贝后一致；目的堆类型
  # 不符、参数不合法与设备没有函数表各写原因并写空记录；静态采样器的五个边框色
  # 与表外值各编一次；建堆与拆堆之间分配配平。
  test(
    'D12-TEX-SAMP (entry)',
    executable(
      'd3d12_sampler_test',
      files('tests/d3d12_sampler_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-tex'],
  )
  # 纹理对象视图缓存的用例（模块文档 rk3588gpu-win/docs/d3d12/textures/texture-views/ 的
  # "视图缓存"）：纹理用假后端与假运行时的核心层分配回调建出，视图参数与两份
  # 描述由假后端记录与交出。同参数第二次取视图命中（视图个数与建立次数不变、
  # 句柄与描述相同），最小 LOD 不同的描述命中同一个视图；类别或范围不同的参数
  # 各建一个新视图；建立失败不插入、失败后可重试，键指向别的资源或图像时拒绝；
  # 两个线程对同一纹理交错各取 1000 次后视图个数与建立次数相等；拆纹理之后
  # 图像与视图的建拆次数相等、分配配平、资源私有内存为零值。
  test(
    'D12-TEX-TVIEW (cache)',
    executable(
      'd3d12_texture_view_test',
      files('tests/d3d12_texture_view_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-tex'],
  )
  # 缓冲视图（模块文档 rk3588gpu-win/docs/d3d12/binding/buffer-views/）。CBV、原始、结构化、
  # 类型化、计数器与空视图写进 CPU 侧堆和着色器可见堆。解包按 v10、v12、v13
  # 各编一份，与编码单测同一套 genxml。类型化描述符三个架构都解包。
  bview_unpack = []
  foreach arch : [10, 12, 13]
    bview_unpack += static_library(
      'd3d12_bview_unpack_v@0@'.format(arch),
      files('tests/d3d12_buffer_view_test.c'),
      include_directories : [inc_include, inc_src, inc_panfrost],
      c_args : ['-DD3D12_BVIEW_UNPACK', '-DPAN_ARCH=@0@'.format(arch)],
      dependencies : [idep_pan_packers, idep_mesautil, dep_libdrm],
    )
  endforeach
  test(
    'D12-BIND-BVIEW (views)',
    executable(
      'd3d12_buffer_view_test',
      files('tests/d3d12_buffer_view_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link + bview_unpack,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-bind'],
  )
  # 计算根参数的状态（模块文档 binding/root-arguments/）。五类根参数交错时
  # 写到的推常量字、同一根签名再设、换根签名、越界与类型不符、设表与设堆的
  # 先后、同类堆两次、个数为 0、清除后的值与脏标记。
  test(
    'D12-BIND-RARG',
    executable(
      'd3d12_cmd_root_test',
      files('tests/d3d12_cmd_root_test.c', 'tests/d3d12_fake_rt.c',
            'tests/d3d12_fake_backend.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps,
    ),
    suite : ['d3d12', 'd3d12-bind'],
  )
  # 着色器缓存与管线库的键、头的用例（模块文档 rk3588gpu-win/docs/d3d12/cache/）：只 include
  # d3d12_cache_rules.h，不建设备、不调 Vulkan。键的六段按固定偏移拼成 1884 字节，
  # 依次只改一段核对键都不同；条目头的魔数、格式版本、键长与键的完整副本逐项校验，
  # 库头另核编译器标识、设备标识与条目数，每处不符给一个原因码。输入取开发板实测
  # 的 ShaderCodeHash 与 cs1 码流长度、典型根签名布局与开发板的 GPU 号。
  test(
    'D12-CACH-SHC+D12-CACH-PLIB (rules)',
    executable(
      'd3d12_cache_rules_test',
      files('tests/d3d12_cache_rules_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_headers_dep],
    ),
    suite : ['d3d12', 'd3d12-cach'],
  )
  # 链接块的写出、读校验、比对与阶段表（模块文档 rk3588gpu-win/docs/d3d12/cache/ 与
  # rk3588gpu-win/docs/d3d12/gs-tess-so/）：只 include d3d12_cache_link.h，不建设备、不调 Vulkan。
  # 七个用例的链接块字节与期望值逐字节相同，输入取存库用例与开发板实测的着色器
  # （几何段输入补丁、三角与四边形域的细分、两种流输出表）；读校验覆盖块长、拓扑、
  # 细分的五项、几何补丁与流输出的各项，各自核对第一处不符的字段名；另核阶段表、
  # 存段判定与输出拓扑和域的相容判定。
  test(
    'D12-CACH-CPSO (link)',
    executable(
      'd3d12_cache_link_test',
      files('tests/d3d12_cache_link_test.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_headers_dep],
    ),
    suite : ['d3d12', 'd3d12-cach'],
  )
  # 预编译着色器数据库的版本与能力（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/）：只
  # include d3d12_asd.h，不建设备、不调 Vulkan。编译器版本的拼法另核
  # 版本串 → 0x001E0000046504B0 一例；pfnShaderCacheGetCaps 用一个经
  # 假运行时打开的适配器回答（硬件事实取开发板实测的 0xa8670005），另输入别的
  # 产品号、类型、大小与空数据指针。
  test(
    'D12-CACH-SHC (asd)',
    executable(
      'd3d12_asd_test',
      files('tests/d3d12_asd_test.c', 'tests/d3d12_fake_rt.c'),
      include_directories : [inc_include, inc_src],
      c_args : drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_headers_dep],
    ),
    suite : ['d3d12', 'd3d12-cach'],
  )
  # 着色器缓存的查与存（模块文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/）：两个入口在假
  # 运行时的缓存回调上运行。着色器用真的 PanVK 内部逻辑设备编出（假 kmod 设备，
  # 与 d3d12_shader_compile_test 同一套），键按 d3d12_cache_rules.h 拼：ShaderCodeHash
  # 取开发板实测的 cs1 哈希、码流长度取语料的 848 字节、根签名布局的哈希取真建出的
  # 1.2 版签名。假运行时按字节记每次读写的键与长度，另可设取值与存值回调失败、改
  # 两次之间报出的长度、改坏与截短已存的值；用例核对未命中、存入的值（头 + 序列化
  # 字节逐字节）、命中后的往返字节、六段键各改一段的未命中、五类失败的一行原因与
  # 计数汇总。源文件是 C，PanVK 的头要 PAN_ARCH（同 d3d12_shader_compile_test 取
  # 10），翻译库是 C++，链接语言取 cpp。
  test(
    'D12-CACH-SHC',
    executable(
      'd3d12_shader_cache_test',
      files('tests/d3d12_shader_cache_test.c', 'tests/d3d12_fake_kmod.c',
            'tests/d3d12_fake_rt.c', 'tests/d3d12_fake_backend.c'),
      include_directories : [
        inc_include,
        inc_src,
        inc_panfrost,
        include_directories('../vulkan'),
      ],
      c_args : [no_override_init_args, '-DPAN_ARCH=10'] + drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-cach'],
  )
  # 管线库对象（模块文档 rk3588gpu-win/docs/d3d12/cache/pipeline-library/）：六个 DDI 入口在真
  # 后端编出的计算与图形管线状态上运行。库头与条目由 d3d12_cache_rules.h 的写与校验
  # 函数给出，键取管线状态创建时存下的副本，序列化字节取 PanVK 一侧的入口；用例
  # 核对存两条、序列化后用这份数据建新库（条目数、各阶段键与字节与原库相同）、
  # 库头四项各改一处时建库失败且返回码照 vkd3d-proton、第二个条目截断时只留第一条。
  # 与 d3d12_shader_cache_test 同一套搭建（假 kmod 上的真 PanVK 逻辑设备、假运行时
  # 与假后端），源文件是 C，PanVK 的头要 PAN_ARCH（取 10），链接语言取 cpp。
  test(
    'D12-CACH-PLIB',
    executable(
      'd3d12_pipeline_library_test',
      files('tests/d3d12_pipeline_library_test.c', 'tests/d3d12_fake_kmod.c',
            'tests/d3d12_fake_rt.c', 'tests/d3d12_fake_backend.c'),
      include_directories : [
        inc_include,
        inc_src,
        inc_panfrost,
        include_directories('../vulkan'),
      ],
      c_args : [no_override_init_args, '-DPAN_ARCH=10'] + drv_inc_args,
      link_with : d3d12_test_link,
      dependencies : d3d12_panvk_dev_deps + [dxil_spirv_dep],
      link_language : 'cpp',
    ),
    suite : ['d3d12', 'd3d12-cach'],
  )
endif
