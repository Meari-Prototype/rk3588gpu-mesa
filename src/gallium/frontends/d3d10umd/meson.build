# 上游原有文件在本目录根，我方文件分在 common/、d3d9/、d3d11/、video/；与
# hosttest/meson.build 的 inc_d3d10umd_tree 是同一组目录。
inc_d3d10umd = include_directories('.', 'common', 'd3d9', 'd3d11', 'video')
_c_args_d3d10umd = []
fs_mod = import('fs')

if cc.get_argument_syntax() == 'gcc'
  _c_args_d3d10umd += '-Wno-unknown-pragmas'
endif

# 建共享资源与交帧拷贝的私有数据（Resource.cpp、PresentKit.cpp 等）要主仓库的
# 共享契约头 rk3588gpu_wddm.h（RKG_ALLOC_PRIV2 / RKG_SURF_PRIV 等）。目录取根
# meson.build 的 rk3588gpu_drv_dir（选项 rk3588gpu-driver-dir，缺省为主仓库 driver/）。
drv_dir = rk3588gpu_drv_dir
if not import('fs').is_file(drv_dir / 'rk3588gpu_wddm.h')
  error('d3d10umd：在 @0@ 找不到 rk3588gpu_wddm.h（主仓库 driver/）'.format(drv_dir))
endif
_c_args_d3d10umd += '-I' + drv_dir

# 头替身 winshim/include 的路径按本目录写成相对路径。shim_dir 是绝对路径：根 meson.build 的
# 缺省是 `<源码根>/../../winshim`，-Dpanthor-win-shim-dir 也可指到别的工作树。meson 1.12 的
# include_directories() 拒收源码树内的绝对路径（Tried to form an absolute path to a dir in the
# source tree），它只比字符串前缀、不先归一 '..'，缺省值因此被判成源码树内，-D3d10umd 这类
# 不传该选项的档新建构建目录就配置不了。换算成相对路径后两种来源都能用：fs.relative_to 以本
# 文件所在目录为起点，'..' 段由 meson 自行归一。
shim_inc_dir = fs_mod.relative_to(shim_dir / 'include', meson.current_source_dir())

# 拷贝程序（PresentKit.cpp）用 NIR 建着色器、经 panfrost 编成
# Mali-G610 的机器码，再打包 SHADER_PROGRAM / LOCAL_STORAGE 两个描述符。Mali 的
# 编码只在 panfrost 里，所以这一份要 panfrost 的头与生成的打包器；条件与
# targets/d3d10umd/meson.build 给 DLL 链 driver_panfrost 的条件相同，软件档
# （只有 softpipe）不出这个文件，DLL 组成不变。
_present_kit_sources = []
_present_kit_deps = []
# 解码器建毁（VideoDecoder.cpp）按 vcodec_layout 建行缓冲与
# 作业槽、私有表写一次 vcodec_h264_priv_init，用寄存器库的公开入口；kmod 视频入口
# （建上下文 / 命令缓冲 / 栅栏 / 32 位映射）在 libpanfrost 里。两者都只在 panfrost 档
# 有，故同一条件下链 lib_rkvcodec（idep_rkvcodec，含它的公开头目录）并定义
# D3D10UMD_HAVE_VCODEC；软件档不出这些符号、VideoDecoder.cpp 的实体走 #else 回不支持。
# idep_rkvcodec 在 src/rockchip/vcodec/meson.build 声明，早于本前端所在 gallium 子目录。
_d3d10umd_vcodec_deps = []
# 前端的能力宏只有两个，都由下面两个变量派生（targets/d3d10umd/meson.build 用同一个
# d3d10umd_have_panfrost 判断），新代码不要再引第三个：
#   D3D10UMD_HAVE_PANFROST：DLL 链了 panfrost 与 kmod（v10 格式表的 C 桥、交帧拷贝程序、
#     资源级让出与收回、panfrost 与 kmod 的前端私有入口都按它）
#   D3D10UMD_HAVE_VCODEC：有视频硬件的寄存器库、视频公共层与 IEP2（见下）
# 两者现在条件相同；视频能力单列，是为了视频前端的判据不跟着 panfrost 的口径走。
d3d10umd_have_panfrost = with_gallium_panfrost and with_panthor_win
d3d10umd_have_vcodec = d3d10umd_have_panfrost
# panfrost v10 格式表的读取（D3D9PanSupport、SimPan10Supported）经 C 桥
# PanFormatBridge.c：它直接包含 pan_format.h，按真结构读表；其余档编
# PanFormatBridgeNone.c（恒返回 false）。两份由下面同一个条件二选一，不靠链接器兜底。
# 同一条件下定义前端的能力宏 D3D10UMD_HAVE_PANFROST（与 targets/d3d10umd 给 DLL
# 定义的同名宏条件相同）；前端不用根 meson.build 按 gallium-drivers 拼出的全局宏
# （-DHAVE_@0@），那个宏不看 with_panthor_win。
_pan_format_bridge_sources = []
_panfrost_stub_sources = []
if d3d10umd_have_panfrost
  _pan_format_bridge_sources += ['common/PanFormatBridge.c']
  _c_args_d3d10umd += ['-DD3D10UMD_HAVE_PANFROST']
  # 拷贝程序的编译、排版与登记载荷在与 D3D12 用户态驱动共用的静态库
  # libpanfrost_present_kit（src/panfrost/present_kit/），本前端只做分配与登记。
  _present_kit_sources += ['common/PresentKit.cpp']
  _present_kit_deps += [idep_nir, idep_pan_packers, idep_panfrost_present_kit]
  # 资源级让出与收回（DxgiFns.cpp 的 _OfferResources /
  # _ReclaimResources 调 panfrost_resource_offer / _reclaim）。条件与上面相同：
  # 有这两个入口的 panfrost 库只在这一档里编，inc_panfrost 也只在这一档里给。
  # 让出与收回也按 D3D10UMD_HAVE_PANFROST。
else
  _pan_format_bridge_sources += ['common/PanFormatBridgeNone.c']
  # 前端各 .cpp 直接调的 panfrost 与 kmod 入口（panfrost_*、pan_wddm_*）在这一档
  # 没有提供方：DLL 只在上面的条件下链 driver_panfrost，kmod 库经它传递进来，两类
  # 入口同有同无。PanfrostStubs.c 以真入口的名字给空实现，只在这里编入；上面那一档
  # 不编它，真入口缺了就链接失败，不靠链接器的别名兜底悄悄落到空实现。
  # 下面链 libd3d10umd 的单测条件只看 with_gallium_panfrost：Windows 上带 gallium
  # panfrost 的档都开着 panthor-win（不开时 kmod 库只编 DRM 后端，要 libdrm，编不过），
  # 测试走的总是上面那一档，用真入口，不加桩。
  _panfrost_stub_sources += ['common/PanfrostStubs.c']
endif
if d3d10umd_have_vcodec
  # 解码器建毁用寄存器库布局与私有表初始化（见上）。
  # 解码器公共层在本档里是静态库 rkvcore（src/rockchip/vcore）：本前端的接点表实现在
  # VideoCoreDecodeOps.cpp，公共层的实体在 rkvcore 里。IEP2 的写表库与会话（rkiep2）
  # 只在有硬件档里编：去隔行的执行层（VideoCoreDeint.cpp）的数据与判定都在那个库里。
  # 同一个宏也是"无视频硬件"的唯一判据：视频前端各文件里引用视频核心（VideoCore.cpp）、
  # kmod 的视频一层、panfrost 的视频取数入口与 RGA3 判定/写表库的那些表与函数整段随它
  # 不编，软件档的入口在这一档直接报"不支持"（能力表按节点映射报 0 个 profile）或交
  # GPU 画。新加的视频入口照这条口径写，不要再引第二个宏。
  _d3d10umd_vcodec_deps += [idep_rkvcodec, idep_rkvcore, idep_rkiep2]
  _c_args_d3d10umd += ['-DD3D10UMD_HAVE_VCODEC']
endif

# D3D9 前端改写自 ref/virtio-win-mesa（mesa 26.1.0 分叉）。
# _d3d9_sources 接进 libd3d10umd（与 D3D10/11 前端同一个
# DLL），导出 OpenAdapter（targets/d3d10umd/d3d10.def.in）；入口的拒绝名单与
# 接口版本档两道门在 D3D9Adapter.cpp，判定在 D3D9Open.h。导入文件的既有告警
# 只有一处（D3D9NineShader.c 里未用的函数 nine_ureg_dst_register，见
# D9-SHD-XLAT），此后只减少。文件在 DLL 里编、由 DLL 链接，不单独编译核对。
_d3d9_sources = files(
  'd3d9/D3D9Adapter.cpp',
  'd3d9/D3D9Common.cpp',
  'd3d9/D3D9Crypto.cpp',
  'd3d9/D3D9Draw.cpp',
  'd3d9/D3D9HeapCheck.cpp',
  'd3d9/D3D9Mpo.cpp',
  'd3d9/D3D9NineShader.c',
  'd3d9/D3D9Query.cpp',
  'd3d9/D3D9Resource.cpp',
  'd3d9/D3D9ShaderTranslate.cpp',
  'd3d9/D3D9State.cpp',
)

libd3d10umd = static_library(
  'd3d10umd',
  files(
    'Adapter.cpp',
    'd3d11/CommandList.cpp',
    'd3d11/Compute.cpp',
    'd3d11/DcMap.cpp',
    'd3d11/DcRecord.cpp',
    'Debug.cpp',
    'd3d11/DeferredContext.cpp',
    'Device.cpp',
    'd3d11/DeviceFuncsWddm.cpp',
    'common/DeviceLock.cpp',
    'Draw.cpp',
    'DxgiFns.cpp',
    'common/MpoKernel.cpp',
    'Format.cpp',
    'InputAssembly.cpp',
    'OutputMerger.cpp',
    'Query.cpp',
    'Rasterizer.cpp',
    'Resource.cpp',
    'd3d11/Rotate.cpp',
    'Shader.cpp',
    'd3d11/ShaderCache.cpp',
    'ShaderDump.cpp',
    'common/SharedSync.cpp',
    'd3d11/Tiled.cpp',
    'd3d11/Uav.cpp',
    'video/VideoB10.cpp',
    'video/VideoCaps.cpp',
    'video/VideoCore.cpp',
    'video/VideoCoreDecodeOps.cpp',
    'video/VideoCoreDeint.cpp',
    'video/VideoCoreVp.cpp',
    'video/VideoCoreVpHw.cpp',
    'video/VideoCrypto.cpp',
    'video/VideoDecoder.cpp',
    'video/VideoFuncs.cpp',
    'video/VideoProcessor.cpp',
    'video/VideoProcessorBlt.cpp',
    'video/VideoResource.cpp',
    'video/VideoSubmit.cpp',
    'video/D3D9VideoCaps.cpp',
    'video/D3D9VideoDecode.cpp',
    'video/D3D9VideoProcess.cpp',
    'video/D3D9VideoResource.cpp',
    'ShaderParse.c',
    'ShaderTGSI.c',
    'd3d11/ShaderTGSI_cs.c',
    'd3d11/ShaderTGSI_hs.c',
    'd3d11/ShaderTGSI_iface.c',
    'd3d11/ShaderTGSI_sm5.c',
    'd3d11/ShaderTGSI_uav.c',
    'D3DKMT.cpp',
    'common/X3Smoke.cpp',
  ) + _present_kit_sources + _pan_format_bridge_sources + _panfrost_stub_sources + _d3d9_sources,
  c_args : _c_args_d3d10umd,
  cpp_args : _c_args_d3d10umd,
  include_directories : [
    inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk,
    # 视频前端公共层（src/rockchip/vcore）的纯逻辑头：视频一侧的 .cpp 与 D3D9 的
    # 视频头包含它们。按相对路径给，软件档（不进 rockchip 子目录）也有。
    include_directories('../../../rockchip/vcore'),
    # IEP2 写表库与会话的头（iep2_wtab.h、iep2_session.h）：VideoCoreDeint.cpp
    # 无条件包含它们，库本身只在硬件档里链接（见 _d3d10umd_vcodec_deps），软件档的
    # 执行层因此编成退回 bob 的空壳。
    include_directories('../../../rockchip/iep2'),
    # 本目标的视频一侧（VideoB10.cpp、VideoCaps.cpp、Device.cpp、Rotate.cpp 等）
    # 经 VideoCoreVp.h 无条件包含 vcore_rga3_route.h，该头再包含 RGA3 库的 rga3.h；
    # 该头不在 vcore 下，按相对路径单独给。
    include_directories('../../../rockchip/rga3'),
    # 软件档（不开 panfrost）也要替身头：Resource.cpp、DxgiFns.cpp、
    # DeviceFuncsWddm.cpp、VideoResource.cpp 包含 drm-uapi/drm_fourcc.h，该头无条件
    # 包含 drm.h，drm.h 在非 Linux 档要 sys/ioccom.h；该头只在 winshim/include 下
    # （根 meson.build 的 shim_dir，由 panthor-win-shim-dir 给）。arm64 档经
    # panfrost 的 -I 取到，软件档没有这条，故在本目标单独给。
    include_directories(shim_inc_dir),
  ] + (d3d10umd_have_panfrost ? [inc_panfrost] : []),
  # Compute.cpp 交计算状态：panfrost 走 NIR（tgsi_to_nir，
  # 头文件由 idep_nir 给；tgsi_to_nir 本体在 libgallium 里，DLL 链接时取到），
  # 软件屏交 TGSI。两种都在这个依赖下编得过。
  dependencies: [idep_mesautilformat, idep_nir] + _present_kit_deps + _d3d10umd_vcodec_deps,
)

# 着色器翻译链单测（d3d10umd → TGSI → tgsi_to_nir →
# nir_validate → panfrost v10 编译）。只在测试档且带 gallium panfrost 时编
# （PC 的 x64 档）；上板的 arm64 档 build-tests=false，DLL 组成不变。
# 带文件参数时是离线普查工具，用法见 ShaderTGSI_test.c 开头。
# 立体主表面的纯逻辑单测在 x64 主机构建里也编（x4 的 UMD 档把
# build-tests 关掉，而这一支是公共自测的入口）；arm64 DLL 档不出测试程序。
if with_gallium_panfrost and host_machine.cpu_family() == 'x86_64'
  # 内核的立体布局核对是纯函数，编进本测试，用同一组输入复核
  # UMD 写出的私有数据三项。源文件按 DriverDir 取；复制到构建目录是为了让
  # meson 把它当普通 C 源编译（内核态与主机单测也编同一份）。
  if not import('fs').is_file(drv_dir / 'dispout_s3d_calc.c')
    error('d3d10umd：在 @0@ 找不到 dispout_s3d_calc.c（内核的纯函数）'.format(drv_dir))
  endif
  stereo_s3d_calc = configure_file(
    input : drv_dir / 'dispout_s3d_calc.c',
    output : 'dispout_s3d_calc_host.c',
    copy : true,
  )
  test(
    'd3d10umd_stereo_primary',
    executable(
      'd3d10umd_stereo_primary_test',
      files('d3d11/StereoPrimary_test.cpp') + [stereo_s3d_calc],
      c_args : _c_args_d3d10umd,
      cpp_args : _c_args_d3d10umd,
      include_directories : [inc_d3d10umd],
    ),
    suite : ['d3d10umd'],
  )
endif

if with_tests and with_gallium_panfrost
  test(
    'd3d10umd_shader',
    executable(
      'd3d10umd_shader_test',
      files('d3d11/ShaderTGSI_test.c', 'd3d11/ShaderTestHarness.c'),
      c_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
      ],
      link_with : [libd3d10umd, libgalliumvl, libgallium],
      dependencies : [idep_nir, idep_mesautil, idep_mesautilformat, driver_panfrost],
    ),
    suite : ['d3d10umd', 'd3d10umd-shader'],
  )

  # SM5 翻译的单测程序。假屏与整链与上一个目标共用
  # ShaderTestHarness.c，`d3d10umd_shader_sm5` 与它同在 d3d10umd 套件里。
  test(
    'd3d10umd_shader_sm5',
    executable(
      'd3d10umd_shader_sm5',
      files('d3d11/ShaderSM5_test.c', 'd3d11/ShaderTestHarness.c'),
      c_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
      ],
      link_with : [libd3d10umd, libgalliumvl, libgallium],
      dependencies : [idep_nir, idep_mesautil, idep_mesautilformat, driver_panfrost],
    ),
    suite : ['d3d10umd', 'd3d10umd-shader'],
    # 本机负载下整套翻译用例约 59s，超过 meson 缺省 30s 超时；放宽到 300s。
    timeout : 300,
  )

  # rk3588gpu-win VID-D11V-SUB：视频公共层（VideoCore.h）纯函数的单测。VIDEO_STATE 出参
  # 的解析与门槛、限频位；输入取开发板的读数与边界。
  # 视频处理的绘制一侧也收进公共层，颜色矩阵一项取 vl 的颜色矩阵
  # 接口，故与绘制入口同样链 libd3d10umd 与 libgalliumvl。
  test(
    'd3d10umd_video_core',
    executable(
      'd3d10umd_video_core_test',
      files('video/VideoCore_test.cpp'),
      cpp_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
        include_directories('../../../rockchip/vcore'),
        # VideoCoreVp.h 含 vcore_rga3_route.h（交 RGA3 的原因码个数与库的请求）；
        # 库的头在本目录，经 libd3d10umd 的依赖取不到（那只给库自身）。
        include_directories('../../../rockchip/rga3'),
        # VideoCoreDeint.h 含 IEP2 写表库与会话的头（与 libd3d10umd 同一条口径）。
        include_directories('../../../rockchip/iep2'),
      ],
      link_with : [libd3d10umd, libgalliumvl, libgallium],
      dependencies : [idep_nir, idep_mesautil, idep_mesautilformat, driver_panfrost],
    ),
    suite : ['d3d10umd', 'd3d10umd-video'],
  )

  # rk3588gpu-win VID-D9V-DEC-CAPS：D3D9 视频类能力的分流与视频格式（D3D9VideoCaps.h）。
  # 26 个视频类型的组归属与每类的回答原因、四种视频格式的 FORMATOP 位与平面别名、
  # VIDEO_STATE 门槛（版本 2～5 与过短的出参）。只包含纯逻辑头，不链接驱动。
  test(
    'd3d10umd_d3d9_video_caps',
    executable(
      'd3d10umd_d3d9_video_caps_test',
      files('video/D3D9VideoCaps_test.cpp'),
      cpp_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
        include_directories('../../../rockchip/vcore'),
      ],
    ),
    suite : ['d3d10umd', 'd3d10umd-video'],
  )

  # rk3588gpu-win VID-D9V-DEC-SURF：D3D9 视频格式资源的纯逻辑（D3D9VideoState.h）。
  # 四种格式 × 三种用途的布局与 D3D11 一侧同一函数的出参逐值对照、开发板实测
  # 的 320×240 解码目标、多子资源的层距与总大小、共享两侧的布局、不受理的组合
  # 与原因。只包含纯逻辑头，不链接驱动。
  # VID-D9V-DEC-EXEC：解码执行的描述换算、缓冲集合与组库输入；后一组按
  # rockchip/vcodec 的向量数据（vdecprobe -dump 的同一份输出）与 D3D11 一侧的
  # 纯函数并排比较，故取寄存器库的公开头目录（_d3d10umd_vcodec_deps）。
  test(
    'd3d10umd_d3d9_video_state',
    executable(
      'd3d10umd_d3d9_video_state_test',
      files('video/D3D9VideoState_test.cpp'),
      cpp_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
        include_directories('../../../rockchip/vcore'),
      ],
      dependencies : _d3d10umd_vcodec_deps,
    ),
    suite : ['d3d10umd', 'd3d10umd-video'],
  )

  # 10.x SetConstantBuffers 与 11.x SetConstantBuffersRange 常量缓冲长度口径核对：
  # 直接调用 libd3d10umd 里的真实入口，验证 buffer_size 统一走 ResourceD3dBytes
  # （不含顶点缓冲的 32 KiB 零尾巴）。
  test(
    'd3d10umd_shader_cb_size',
    executable(
      'd3d10umd_shader_cb_size_test',
      files('d3d11/ShaderCbSize_test.cpp'),
      cpp_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
      ],
      link_with : [libd3d10umd, libgalliumvl, libgallium],
      dependencies : [idep_nir, idep_mesautil, idep_mesautilformat, driver_panfrost],
    ),
    suite : ['d3d10umd', 'd3d10umd-d3d11'],
  )

  # assert 文本落进程日志的判据与行格式（Debug.cpp 的两个纯函数）。
  # 导入表替换与写文件要在真实进程里跑，由板上的 RK_UMD_TESTABORT=2 验证。
  test(
    'd3d10umd_debug',
    executable(
      'd3d10umd_debug_test',
      files('common/Debug_test.cpp'),
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
      ],
      link_with : [libd3d10umd, libgalliumvl, libgallium],
      dependencies : [idep_nir, idep_mesautil, idep_mesautilformat, driver_panfrost],
    ),
    suite : ['d3d10umd', 'd3d10umd-common'],
  )

  # 软件档的空实现（PanfrostStubs.c）：本档不编进 libd3d10umd，这里单独编一份。
  # 测试先包含 gallium panfrost 与 kmod 的真头再包含它，照抄的原型与真头不一致即
  # 编译失败；再逐个核空实现的返回值与出参清零。不链 driver_panfrost（同名真入口
  # 会重复定义）。
  test(
    'd3d10umd_panfrost_stubs',
    executable(
      'd3d10umd_panfrost_stubs_test',
      files('common/PanfrostStubs_test.c'),
      c_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_panfrost,
        include_directories('../../drivers/panfrost'),
      ],
      dependencies : [idep_nir, idep_mesautil, idep_pan_packers, libpanfrost_model_dep],
    ),
    suite : ['d3d10umd', 'd3d10umd-common'],
  )

  # RK_UMD_HEAPCHECK=1 的 D3D9 堆校验。入口已损坏、出口损坏、正常
  # 调用、开关关、开关读法与填表覆盖面；越界写用私有堆真做一次，见
  # D3D9HeapCheck_test.cpp 的文件头。target 层的建屏与拆屏入口不在 libd3d10umd 里，
  # 由 TargetScreenStub.c 提供（下一项同此）。
  test(
    'd3d10umd_d3d9_heapcheck',
    executable(
      'd3d10umd_d3d9_heapcheck_test',
      files('d3d9/D3D9HeapCheck_test.cpp', 'd3d9/TargetScreenStub.c'),
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
      ],
      link_with : [libd3d10umd, libgalliumvl, libgallium],
      dependencies : [idep_nir, idep_mesautil, idep_mesautilformat, driver_panfrost],
    ),
    suite : ['d3d10umd', 'd3d10umd-d3d9'],
  )

  # 两条线程交叠调用走 u_blitter 内部绘制的 D3D9 入口（Clear、ColorFill、
  # DepthFill、Blt、生成 mip）时，设备的 pipe_lock 是否把它们串开。真实的 D3D9 入口
  # 与真实的 u_blitter（断言开着），pipe 是替身；四个着色器阶段的保存取 panfrost 的
  # pan_blit_save.h。见 D3D9PipeLock_test.cpp 的文件头。
  test(
    'd3d10umd_d3d9_pipe_lock',
    executable(
      'd3d10umd_d3d9_pipe_lock_test',
      files('d3d9/D3D9PipeLock_test.cpp', 'd3d9/TargetScreenStub.c'),
      cpp_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
        include_directories('../../drivers/panfrost'),
      ],
      link_with : [libd3d10umd, libgalliumvl, libgallium],
      dependencies : [idep_nir, idep_mesautil, idep_mesautilformat, driver_panfrost],
    ),
    suite : ['d3d10umd', 'd3d10umd-d3d9'],
  )

  # D3D9 坐标环绕的几何着色器（D3D9WrapGs.h）：按几组键生成 TGSI，逐指令解释后
  # 与 D3D9Wrap.h 的参考换算对照（输入含电脑上 NVIDIA 对探针环绕相实测的那组
  # 几何），再经 tgsi_to_nir、nir_validate 与 panfrost v10 的几何着色器编译。
  # 假屏与编译链取 ShaderTestHarness.c。
  test(
    'd3d10umd_d3d9_wrap_gs',
    executable(
      'd3d10umd_d3d9_wrap_gs_test',
      files('d3d9/D3D9WrapGs_test.cpp', 'd3d11/ShaderTestHarness.c'),
      c_args : _c_args_d3d10umd,
      cpp_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
      ],
      link_with : [libd3d10umd, libgalliumvl, libgallium],
      dependencies : [idep_nir, idep_mesautil, idep_mesautilformat, driver_panfrost],
    ),
    suite : ['d3d10umd', 'd3d10umd-d3d9'],
  )

  # D3D9 着色器翻译（D3D9NineShader.c）：手写的 SM1～SM3 字节码按驱动的参数
  # 翻译，留下的 TGSI 再经 tgsi_to_nir 与 nir_validate。假屏取 ShaderTestHarness.c。
  test(
    'd3d10umd_d3d9_nine_shader',
    executable(
      'd3d10umd_d3d9_nine_shader_test',
      files('d3d9/D3D9NineShader_test.c', 'd3d11/ShaderTestHarness.c'),
      c_args : _c_args_d3d10umd,
      include_directories : [
        inc_d3d10umd, inc_include, inc_src, inc_gallium, inc_gallium_aux, inc_winddk, inc_panfrost,
      ],
      link_with : [libd3d10umd, libgalliumvl, libgallium],
      dependencies : [idep_nir, idep_mesautil, idep_mesautilformat, driver_panfrost],
    ),
    suite : ['d3d10umd', 'd3d10umd-d3d9'],
  )
endif
