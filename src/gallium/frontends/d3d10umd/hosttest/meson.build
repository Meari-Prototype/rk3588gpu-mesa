# Copyright © 2026 Meari
# 文档：TST-HOST-MESA
# SPDX-License-Identifier: MIT

# rk3588gpu-win：d3d10umd 前端不链 libd3d10umd 的纯逻辑单测（另有 tgsi_to_nir_txd：
# 被测的 tgsi_to_nir 在 gallium/auxiliary，是 d3d10umd 着色器翻译的一环）。登记在这里而不是
# 上一级的 meson.build：上一级只在 -Dgallium-d3d10umd 的档里处理，其中能运行 meson test 的
# 只有 x64 主机单测档（build.ps1 -Tests）；build.ps1 -D3d10umd 是 build-tests=false，
# x4-panfrost.ps1 -D3d10umd 是 arm64/x86 交叉。默认 x64 档（PanVK 主档、-D3d12 档）与
# OpenCL 档不进上一级，登记在这里这几档也登记、也能运行。本文件由 src/meson.build 在
# src/panfrost 之后进入，只在 x64 主机、开了单测且处理过 kmod 目录的档里进（src/panfrost
# 的变量这时已经定义）。要链 libd3d10umd 的单测仍登记在上一级。
#
# 套件：都在 panfrost 与 d3d10umd 里，再按文件归入 d3d10umd-d3d9（D3D9*）、
# d3d10umd-video（Video*、D3D9Video*）、d3d10umd-shader（着色器翻译）、
# d3d10umd-common（两侧共用的日志、开关与共享资源）或 d3d10umd-d3d11（其余）。
# 源文件按目录放（common/、d3d9/、d3d11/、video/），套件名不变，套件按原规则分，不要求
# 与目录一一对应。

# 前端的五个源目录：上游原有文件在根，我方文件分在四个子目录。与上一级 meson.build 的
# inc_d3d10umd 是同一组目录（本文件先于上一级处理，用不到那个变量）。
inc_d3d10umd_tree = include_directories('..', '../common', '../d3d9', '../d3d11', '../video')

# D3D 用户态驱动打开 D3D12 建的资源共享资源时描述块一段的换算与核对
# （SharedDesc.h，纯逻辑；PC 单测见 SharedDesc_test.cpp）。
#
# 单测要按两个前端共用的 pan_wddm_shared_layout 算行距与总长（与创建方同一份
# 函数，不手工推演），并核 AFBC 0x51 带显式行距时按 strict 落位（1366 宽的
# 5504 是开发板实测）。那份函数在 libpanfrost_dep 里；这一项原先登记在 kmod 目录，
# 那里看不到 libpanfrost_dep，所以把那份函数与它引的源文件直接编进本目标（与
# libpanfrost_lib、libpanfrost_per_arch、libpanfrost_pixel_format 编的是同一
# 份文件、同一组依赖）；外移到本文件后沿用这一写法。PAN_ARCH 取开发板的 v10（G610）。
test('d3d10umd_shared_desc',
  executable(
    'd3d10umd_shared_desc_test',
    files('../common/SharedDesc_test.cpp',
          '../../../../panfrost/lib/pan_wddm_shared_layout.c',
          '../../../../panfrost/lib/pan_layout.c',
          '../../../../panfrost/lib/pan_afbc.c',
          '../../../../panfrost/lib/pan_format.c',
          '../../../../panfrost/lib/pan_blend.c',
          '../../../../panfrost/lib/pan_desc.c',
          '../../../../panfrost/lib/pan_mod.c',
          '../../../../panfrost/lib/pan_props.c',
          '../../../../panfrost/lib/pan_scratch.c',
          '../../../../panfrost/lib/pan_texture.c',
          '../../../../panfrost/lib/pan_util.c'),
    c_args : ['-DPAN_ARCH=10'],
    include_directories : [
      inc_include, inc_src, inc_panfrost,
      inc_d3d10umd_tree,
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
    files('../d3d9/D3D9SharedDesc_test.cpp',
          '../../../../panfrost/lib/pan_wddm_shared_layout.c',
          '../../../../panfrost/lib/pan_layout.c',
          '../../../../panfrost/lib/pan_afbc.c',
          '../../../../panfrost/lib/pan_format.c',
          '../../../../panfrost/lib/pan_blend.c',
          '../../../../panfrost/lib/pan_desc.c',
          '../../../../panfrost/lib/pan_mod.c',
          '../../../../panfrost/lib/pan_props.c',
          '../../../../panfrost/lib/pan_scratch.c',
          '../../../../panfrost/lib/pan_texture.c',
          '../../../../panfrost/lib/pan_util.c'),
    c_args : ['-DPAN_ARCH=10'],
    include_directories : [
      inc_include, inc_src, inc_panfrost,
      inc_d3d10umd_tree,
    ],
    link_with : [libpanfrost_compiler],
    dependencies : [dep_libdrm, idep_mesautil, idep_pan_packers,
                    libpanfrost_model_dep, idep_nir],
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
)

# rk3588gpu-win：d3d10umd Rotate 真轮换的纯逻辑单测（身份循环前移 + 销毁句柄
# 跟着槽走，不依赖 D3D / gallium，只 #include 前端目录里的 RotateIdentity.h）。
# 注册在这里而不是 d3d10umd 自己的 meson.build，原因见本文件开头。
test('d3d10umd_rotate_identity',
  executable(
    'd3d10umd_rotate_identity_test',
    files('../d3d11/RotateIdentity_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 共享表面同步的纯逻辑单测（SharedSync.h：实验开关解析、
# 要不要屏障、限频与累计）。注册在这里的原因同上一项。
test('d3d10umd_shared_sync',
  executable(
    'd3d10umd_shared_sync_test',
    files('../common/SharedSync_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d11/VbRobustPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 放行名单（`*` / `!name` / `!*` / 总开关的语法与次序）和
# 日志口径（采样、文件大小上限）的纯逻辑单测（UmdPolicy.h，不依赖 windows.h /
# D3D / gallium）。注册在这里的原因同上面几项。
# 其中 UmdPolicyPresent_test.cpp 测 BitBlt 交换链多重采样呈现的选路（D3D11 与 DXGI
# 一侧），因此这一项同时进 d3d10umd-d3d11：改呈现选路的工作流运行
# `meson test --suite d3d10umd-d3d11` 就能核到它。
test('d3d10umd_umd_policy',
  executable(
    'd3d10umd_umd_policy_test',
    files(
      '../common/UmdPolicy_test.cpp',
      '../common/UmdPolicyPresent_test.cpp',
      '../common/UmdPolicyCaps_test.cpp',
      '../common/UmdPolicyResource_test.cpp',
    ),
    include_directories : inc_d3d10umd_tree,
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
    files('../common/ThreadPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../common/DeviceLock_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
      files('../d3d11/DeferredContext_test.cpp'),
      include_directories : [
        inc_d3d10umd_tree,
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
      files('../d3d11/DcRecord_test.cpp'),
      include_directories : [
        inc_d3d10umd_tree,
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
      files('../d3d11/CommandList_test.cpp'),
      include_directories : [
        inc_d3d10umd_tree,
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
    files('../d3d11/UavPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 可读写资源视图建法判定的纯逻辑单测
# （UavViewPolicy.h：UAV 维度的每个枚举值、缓冲标志 RAW / APPEND / COUNTER
# 全部组合、元素范围、纹理切片）。注册在这里的原因同上。
test('d3d10umd_uav_view',
  executable(
    'd3d10umd_uav_view_test',
    files('../d3d11/UavViewPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 计算侧 UAV 绑定判定的纯逻辑单测
# （UavBindPolicy.h：11_0 的 8 槽与 11_1 的 64 槽范围、越界钳位、初始计数
# -1 保持）。注册在这里的原因同上。
test('d3d10umd_uav_bind',
  executable(
    'd3d10umd_uav_bind_test',
    files('../d3d11/UavBindPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 计数拷贝范围判定的纯逻辑单测
# （UavCounterPolicy.h：目的偏移的 4 字节对齐、偏移 + 4 不越过目的缓冲、
# 判定次序与 0xFFFFFFFF 的回绕）。注册在这里的原因同上。
test('d3d10umd_uav_counter',
  executable(
    'd3d10umd_uav_counter_test',
    files('../d3d11/UavCounterPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../common/UavClearPolicy_test.cpp'),
    gnu_symbol_visibility : 'hidden',
    include_directories : [
      inc_include, inc_src,
      inc_d3d10umd_tree,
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
    files('../d3d11/IndirectDrawPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d11/GsStreamPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 查询类型翻译的纯逻辑单测（QueryPolicy.h：
# 11.0 按流统计与溢出谓词带流号、非流号溢出谓词用"任一流"的 ANY、段外
# 偏移与不认识的类型拒绝）。注册在这里的原因同上面几项。
test('d3d10umd_query',
  executable(
    'd3d10umd_query_test',
    files('../d3d11/QueryPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d11/TessShaderPolicy_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 认 panfrost 屏（PresentKitScreen.h：厂商串比对，
# panfrost 回 "Arm"、软件屏回 "mesa"）的纯逻辑单测。注册在这里的原因同上面三项。
test('d3d10umd_present_kit_screen',
  executable(
    'd3d10umd_present_kit_screen_test',
    files('../common/PresentKitScreen_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：交帧拷贝程序的两个 NIR 变体都过 nir_validate_shader，
# 再用开发板 gpu_id=0xa8670005 链 panfrost 编译器。NIR 构造与驱动同源，不建屏对象。
test('d3d10umd_present_kit_nir',
  executable(
    'd3d10umd_present_kit_nir_test',
    files('../common/PresentKitNir_test.c'),
    include_directories : [
      inc_include, inc_src, inc_panfrost,
      inc_d3d10umd_tree,
    ],
    link_with : [libpanfrost_compiler],
    dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# 10 位输出转换片元着色器（VideoB10Nir.h）的主机单测：拆包算式经常量折叠与
# VideoB10State.h 的 CPU 参照逐位比较，8 个驱动变体过校验，再照 gallium panfrost
# 建片元着色器状态与编缺省变体的次序用开发板 gpu_id 编出机器码。驱动侧的系统值与
# 资源下标两步直接编进测试，链法同 src/gallium/drivers/panfrost/hosttest/meson.build
# 的 pan_tess_compile（pan_nir_lower_sysvals.c 引用 poly 的改写链，链 libpoly_nir）。
test('d3d10umd_video_b10_nir',
  executable(
    'd3d10umd_video_b10_nir_test',
    files('../video/VideoB10Nir_test.c',
          '../../../drivers/panfrost/pan_nir_lower_sysvals.c',
          '../../../drivers/panfrost/pan_nir_lower_res_indices.c'),
    include_directories : [
      inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
      inc_d3d10umd_tree,
      include_directories('../../../../rockchip/vcore'),
      include_directories('../../../drivers/panfrost'),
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
    files('../video/VideoNativeNir_test.c',
          '../../../drivers/panfrost/pan_nir_lower_sysvals.c',
          '../../../drivers/panfrost/pan_nir_lower_res_indices.c'),
    include_directories : [
      inc_include, inc_src, inc_panfrost, inc_gallium, inc_gallium_aux,
      inc_d3d10umd_tree,
      include_directories('../../../../rockchip/vcore'),
      include_directories('../../../drivers/panfrost'),
    ],
    link_with : [libpanfrost_compiler, libpoly_nir],
    dependencies : [idep_nir, idep_mesautil, libpanfrost_model_dep],
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-video'],
)

# rk3588gpu-win：DXGI 入口的让出与收回的纯逻辑单测（DxgiOffer.h：按句柄逐个
# 让出与收回、pDiscarded 逐个回填、轮换过身份的资源按当前身份处理）。只包含
# 头文件， 的资源级入口全是假实现。注册在这里的原因同上。
test('d3d10umd_dxgi_offer',
  executable(
    'd3d10umd_dxgi_offer_test',
    files('../d3d11/DxgiOffer_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 的 DXGI Gamma 能力（GammaCaps.h：DXGI_1 的 1025 个
# 控制点、位置 i/1024、首末位置 0.0 与 1.0）的纯逻辑单测。只包含头文件，
# 不依赖 WDK / D3D10 / gallium。注册在这里的原因同上面几个 d3d10umd 纯逻辑单测。
test('d3d10umd_gamma_caps',
  executable(
    'd3d10umd_gamma_caps_test',
    files('../d3d11/GammaCaps_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../common/MpoPresent_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# d3d10umd 呈现在打开硬件调度时选哪个回调的纯逻辑单测（PresentHwq.h：DXGI
# 回调表末尾两项按接口能不能读、回退次序、路径说明行的频次）。只包含头文件。注册在这里的原因同上面几个 d3d10umd 纯逻辑单测。
test('d3d10umd_present_hwq',
  executable(
    'd3d10umd_present_hwq_test',
    files('../d3d11/PresentHwq_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：D3D9 OpenAdapter 入口两道门（拒绝名单结果 × 接口版本档）
# 纯逻辑单测（D3D9Open.h；版本档从 0x11000 到 0x2003 每一档都传入，名单
# 语法本身的覆盖在 UmdPolicy_test.cpp）。注册在这里的原因同上面几项。
test('d3d10umd_d3d9_open',
  executable(
    'd3d10umd_d3d9_open_test',
    files('../d3d9/D3D9Open_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
)

# rk3588gpu-win：D3D9 GetCaps 的纯逻辑单测（D3D9Caps.h）D3DDDICAPS_TYPE
# 取值 1～51 逐个传入一遍，格式表与 pipe_format 一一对照——对照用的是真表，
# pan_format.c 按 PAN_ARCH=10 编进测试（与 DLL 里链的 v10 表同源），表的一行经
# DLL 里同一个 C 桥 PanFormatBridge.c 取；生成头走 idep_pan_packers，块大小与
# 浮点判定走 mesautil。注册在这里的原因同上面几项。
test('d3d10umd_d3d9_caps',
  executable(
    'd3d10umd_d3d9_caps_test',
    files(
      '../d3d9/D3D9Caps_test.cpp',
      '../common/PanFormatBridge.c',
      '../../../../panfrost/lib/pan_format.c',
    ),
    c_args : ['-DPAN_ARCH=10'],
    include_directories : [
      inc_include, inc_src, inc_gallium, inc_panfrost,
      inc_d3d10umd_tree,
    ],
    dependencies : [idep_pan_packers, idep_mesautil],
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
)

# rk3588gpu-win：d3d10umd 读 panfrost v10 格式表的 C 桥（PanFormatBridge.c，
# D3D9PanSupport 与 SimPan10Supported 经它取行）。测试是 C，直接包含
# pan_format.h，对 0..PIPE_FORMAT_COUNT-1 逐格式把桥函数的输出与按真结构
# struct pan_format / struct pan_blendable_format 读出的值对照；越界与
# PIPE_FORMAT_NONE 返回 false。与上一项同法把 pan_format.c 按 PAN_ARCH=10
# 编进测试。
test('d3d10umd_pan_format_bridge',
  executable(
    'd3d10umd_pan_format_bridge_test',
    files(
      '../common/PanFormatBridge_test.c',
      '../common/PanFormatBridge.c',
      '../../../../panfrost/lib/pan_format.c',
    ),
    c_args : ['-DPAN_ARCH=10'],
    include_directories : [
      inc_include, inc_src, inc_panfrost,
      inc_d3d10umd_tree,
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
    files('../d3d9/D3D9FuncTable_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
)

# D3D9 内容保护的纯逻辑单测（D3D9Crypto.h）类型 42 的出参核对与前 40
# 字节清零、类型 43 的写 0 判定、结构常量、GUID 成串、通道类型与证书类型
# 名字、十三个入口的原因串表。纯头只引标准头。注册在这里的原因同上。
test('d3d10umd_d3d9_crypto',
  executable(
    'd3d10umd_d3d9_crypto_test',
    files('../d3d9/D3D9Crypto_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9Alloc_test.cpp'),
    include_directories : [
      inc_include, inc_src, inc_gallium,
      inc_d3d10umd_tree,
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
    files('../d3d9/D3D9Lock_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9ShaderScan_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
)

# tgsi_to_nir 取数指令翻译的单测：传入开发板 ParallaxOcclusionMapping 像素着
# 色器实际翻出的 TGSI 全文（9 条 TXD、2 条 TEX），断翻译成功、NIR 过校验、
# TXD 的梯度源与坐标族口径一致（ttn_tex 坐标族源的长度按 instr 字段现算
# 回归核对）。tgsi_to_nir.c 与 TGSI 文本解析的几份源直接编进测试目标——它们在
# libgallium 里，而本文件早于 src/gallium 处理，看不到那个变量，也不为单测把整份
# libgallium 拉进来；编译器选项取 panfrost 的 Valhall v10（开发板 G610），不建屏对象。
# 注册在这里原因同上面几项。
test('tgsi_to_nir_txd',
  executable(
    'tgsi_to_nir_txd_test',
    files('../../../auxiliary/nir/tgsi_to_nir_test.c',
          '../../../auxiliary/nir/tgsi_to_nir.c',
          '../../../auxiliary/tgsi/tgsi_text.c',
          '../../../auxiliary/tgsi/tgsi_build.c',
          '../../../auxiliary/tgsi/tgsi_parse.c',
          '../../../auxiliary/tgsi/tgsi_scan.c',
          '../../../auxiliary/tgsi/tgsi_info.c',
          '../../../auxiliary/tgsi/tgsi_dump.c',
          '../../../auxiliary/tgsi/tgsi_from_mesa.c',
          '../../../auxiliary/tgsi/tgsi_util.c',
          '../../../auxiliary/tgsi/tgsi_sanity.c',
          '../../../auxiliary/tgsi/tgsi_strings.c',
          '../../../auxiliary/tgsi/tgsi_iterate.c',
          '../../../auxiliary/cso_cache/cso_hash.c',
          '../../../auxiliary/cso_cache/cso_cache.c'),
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
    files('../d3d9/D3D9Present_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9Mpo_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9ResOpt_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9StateConvert_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9Query_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9Offer_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9Lost_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d9'],
)

# 三角形 list/strip/fan 的 POINT/WIREFRAME 绘制计划，
# 索引与非索引路径分别核对输出拓扑和索引数。
test('d3d10umd_d3d9_unfilled',
  executable(
    'd3d10umd_d3d9_unfilled_test',
    files('../d3d9/D3D9Unfilled_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9FfVertex_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9Wrap_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9UserMem_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d9/D3D9NonLegacyMath_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../common/PresentKitCs_test.cpp'),
    include_directories : [
      inc_include, inc_src, inc_panfrost,
      inc_d3d10umd_tree,
    ],
    dependencies : [idep_pan_packers, idep_mesautil],
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 的 BC6H/BC7 格式映射与 pan10 假屏格式位的纯
# 逻辑单测（FormatCaps.h）。注册在这里与上面几个 d3d10umd 纯逻辑单测同理
# （只 x64 主档运行 meson test）。这一项原先登记在 kmod 目录，那里看不到
# libpanfrost_dep，所以不链它：把 pan_format.c 按 PAN_ARCH=10 编进测试可执行
# 文件，经 DLL 里同一个 C 桥 PanFormatBridge.c 取真的 pan_pipe_format_v10 /
# pan_blendable_formats_v10 行问格式位；外移到本文件后沿用这一写法（编的仍是
# 同一份文件、同一组依赖）。
test('d3d10umd_format_caps',
  executable(
    'd3d10umd_format_caps_test',
    files(
      '../d3d11/FormatCaps_test.cpp',
      '../common/PanFormatBridge.c',
      '../../../../panfrost/lib/pan_format.c',
    ),
    cpp_args : cpp_msvc_compat_args,
    c_args : ['-DPAN_ARCH=10'],
    gnu_symbol_visibility : 'hidden',
    include_directories : [
      inc_include, inc_src, inc_panfrost,
      inc_d3d10umd_tree,
    ],
    dependencies : [idep_pan_packers, idep_mesautil, dep_libdrm],
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# rk3588gpu-win：d3d10umd 可读写资源格式能力位的纯逻辑单测
# （UavFormatCaps.h：11_0 硬件格式表的 39 个有类型 UAV 写格式、三种 R32 的
# 有类型读、管线等级门、前端按 Mali 图像格式规则的判定）。与上一项同法：
# 把 pan_format.c 按 PAN_ARCH=10 与 C 桥 PanFormatBridge.c 编进测试，用真的
# pan_pipe_format_v10 行核前端规则与格式表一致。
test('d3d10umd_uav_format_caps',
  executable(
    'd3d10umd_uav_format_caps_test',
    files(
      '../d3d11/UavFormatCaps_test.cpp',
      '../common/PanFormatBridge.c',
      '../../../../panfrost/lib/pan_format.c',
    ),
    cpp_args : cpp_msvc_compat_args,
    c_args : ['-DPAN_ARCH=10'],
    gnu_symbol_visibility : 'hidden',
    include_directories : [
      inc_include, inc_src, inc_panfrost,
      inc_d3d10umd_tree,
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
    files('../common/FlLimitCheck_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../common/TileLayout_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d11/TileMapping_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# AFBC 主表面的资格判定与修饰符常量（AfbcPrimary.h）的纯逻辑单测：七个格式、
# 格式 × 绑定 × CPU 访问 × mip/层/采样，SDK 枚举里"未定/未指定"的取值与开发板
# 可显示缓冲的原值逐个传入。只包含头文件，不依赖 WDK / D3D / gallium。注册在
# 这里而不是 d3d10umd 自己的 meson.build，原因见本文件开头。
test('d3d10umd_afbc_primary',
  executable(
    'd3d10umd_afbc_primary_test',
    files('../common/AfbcPrimary_test.cpp'),
    include_directories : inc_d3d10umd_tree,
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
    files('../d3d11/ScanoutCaps_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-d3d11'],
)

# 视频格式资源的槽与平面别名引用管理的纯逻辑单测（VideoResourceSlot.h：
# 运行时交来的槽先清零、建资源与打开共享资源共用的引用增减、销毁次序）。
# 只包含 d3d10umd 目录的头与标准头。注册在这里的原因同上面几个 d3d10umd 纯逻辑单测。
test('d3d10umd_video_resource_slot',
  executable(
    'd3d10umd_video_resource_slot_test',
    files('../video/VideoResourceSlot_test.cpp'),
    include_directories : inc_d3d10umd_tree,
  ),
  suite : ['panfrost', 'd3d10umd', 'd3d10umd-video'],
)
