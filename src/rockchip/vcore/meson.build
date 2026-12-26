# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-D11V-CORE

# 视频前端公共层：D3D11、D3D9 与 D3D12 三侧共用的纯逻辑头——视频格式的布局与换算、
# 四种编码的解码器状态、能力表与 profile 计划、视频处理器状态、10 位输出的布局、
# 0xE08 的读数与能力汇总行——与解码器公共层的库（rkvcore：vcore_decode.cpp 建块与
# CPU 映射、一帧的收尾，vcore_decode_endframe.cpp 按格式分派结束帧，各格式的结束帧在
# vcore_decode_<格式>.cpp；vcore_c.cpp 是 C 外壳，D3D12 的 C 前端用；
# vcore_rga3_route.c 是 RGA3 分流判定；vcore_iep2_runner.c 是 IEP2 一次运行的编排；
# vcore_encode.c 是 D3D12 与 PanVK 编码共用的码率帧级状态机与 H.264 POC 类型 2 改写的
# 主机侧）。
# 只含标准头、Windows SDK（<windows.h>、<dxva.h>）、主仓库 driver/ 的契约头
# rk3588gpu_wddm.h、YUV 两平面布局头 rk_yuv420_layout.h、寄存器库与编码库的公开头；不含
# gallium、panfrost 与 d3d10umd 的任何头（开关读数到种类的换算在 d3d10umd 的
# VideoCapsWire.h）。解码器公共层与
# gallium、kmod 的接点经调用方填的回调表，库本身不链 gallium 与 kmod。
#
# 共享头的目录取根 meson.build 的 rk3588gpu_drv_dir（选项 rk3588gpu-driver-dir，
# 缺省为主仓库 driver/）。
drv_dir = rk3588gpu_drv_dir
if not import('fs').is_file(drv_dir / 'rk3588gpu_wddm.h')
  error('rkvcore: rk3588gpu_wddm.h not found in @0@ (the driver/ directory of the gpu-win repository)'.format(drv_dir))
endif

inc_rkvcore = include_directories('.')
rkvcore_extra_args = ['-I' + drv_dir]

# 解码器公共层的库：D3D11、D3D9 与 D3D12 三侧共用。vcore_decode.cpp 是解码器公共层
# （建块与 CPU 映射、一帧的收尾），vcore_decode_endframe.cpp 按格式分派结束帧，
# 各格式的结束帧在 vcore_decode_h264、_hevc、_vp9、_av1、_legacy、_jpeg 六个 .cpp
# （八份共用的内部声明在 vcore_decode_priv.h；分派单独成文件，免得 vcore_decode.cpp
# 与格式文件互调成环）；vcore_c.cpp 是给 D3D12 的 C 前端用的 C 外壳（vcore_c.h，
# 只转调本目录的头）。与 gallium、kmod 的接点都在回调表
# （vcore_decode.h 的 VideoCoreOps、vcore_iep2_runner.h 的 vcore_iep2_runner_ops）里，
# 本库因此不链 gallium 与 kmod 的任何库；调用方把那张表填成自己的。寄存器库的公开头
# 由 idep_rkvcodec 给；IEP2 的写表与会话（rkiep2）由 idep_rkiep2 给。编码的公共层在
# vcore_encode.{h,c}（码率帧级状态机与 POC 类型 2 改写），包含编码库的两个公开头
# venc_rc.h、venc_h264.h，链接要 lib_rkvenc，由 idep_rkvenc 给（src/meson.build 先处理
# venc 再处理 vcore）。
lib_rkvcore = static_library(
  'rkvcore',
  files('vcore_decode.cpp', 'vcore_decode_endframe.cpp', 'vcore_decode_h264.cpp',
        'vcore_decode_hevc.cpp', 'vcore_decode_vp9.cpp', 'vcore_decode_av1.cpp',
        'vcore_decode_legacy.cpp', 'vcore_decode_jpeg.cpp', 'vcore_c.cpp',
        'vcore_rga3_route.c', 'vcore_iep2_runner.c', 'vcore_encode.c'),
  c_args : rkvcore_extra_args,
  cpp_args : rkvcore_extra_args,
  include_directories : [
    inc_rkvcore,
    include_directories('../vcodec'),
    # 源文件里的包含写 "rockchip/vcodec/vcodec_layout.h"（与 d3d10umd 一侧同一写法）。
    inc_src,
  ],
  dependencies : [idep_rkvcodec, idep_rkrga3, idep_rkiep2, idep_rkvenc],
)

# 使用者取 idep_rkvcore：本体（link_with）与本目录的头。本依赖导出本目录、
# idep_rkvcodec、idep_rkrga3（vcore_rga3_route.h 包含寄存器库的公开头）与 idep_rkiep2
# （vcore_iep2_runner.h 包含 rkiep2 的两个公开头，链接要 lib_rkiep2）与 idep_rkvenc
# （vcore_encode.h 包含编码库的两个公开头 venc_rc.h、venc_h264.h，链接要 lib_rkvenc）。
# 公共层的头不含 d3d10umd 的头，使用者不需要 d3d10umd 的目录。回调表的实现与
# D3D10UMD_HAVE_VCODEC 的软件档桩在 d3d10umd 的 VideoCoreDecodeOps.cpp。
idep_rkvcore = declare_dependency(
  link_with : lib_rkvcore,
  include_directories : [inc_rkvcore],
  dependencies : [idep_rkvcodec, idep_rkrga3, idep_rkiep2, idep_rkvenc],
)

# 主机单测只在 x64 跑：arm64 是交叉档，meson test 要用 exe wrapper。写表、布局与
# 状态机的用例在主机上就能全部核对，不需要设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  # 单测与 d3d10umd 一侧同一份头：包含本目录与寄存器库的公开头；寄存器库的向量
  # 数据头按裸名经 ../vcodec 取。
  _rkvcore_test_inc = [
    inc_rkvcore,
    include_directories('../vcodec'),
  ]

  # D3D11 视频能力的纯逻辑单测（VideoCaps.h：profile 表与每行是否报的判定、专利
  # 开关缺省关、视频节点可用性、解码配置、H.264 四类缓冲信息的尺寸换算、尺寸核对、
  # QUERY_DECODER_CAPS 的答复）。只包含头文件与标准头，dxva.h 走 Windows SDK 的
  # 系统包含目录。
  test('d3d10umd_video_caps',
    executable(
      'd3d10umd_video_caps_test',
      files('VideoCaps_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
    ),
    suite : ['rkvcore'],
  )

  # 视频格式布局与换算的纯逻辑单测（VideoFormat.h：四种格式的平面构成、视图格式
  # 兼容表、布局公式、映射起点、拷贝框拆分、CheckFormatSupport 位）。包含本目录的头
  # 与标准头，另含主仓库 driver/ 的 rk_yuv420_layout.h、rk_yuv420_vectors.h 与契约头
  # （rkvcore_extra_args 的 -I），DXGI_FORMAT 走 Windows SDK。
  test('d3d10umd_video_format',
    executable(
      'd3d10umd_video_format_test',
      files('VideoFormat_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
    ),
    suite : ['rkvcore'],
  )

  # 10 位输出的纯逻辑单测（VideoB10State.h：P010 解码纹理紧凑区给解码单元的地址与
  # 行距、每层两次绘制的规划、CPU 参照拆包）。包含本目录的头与标准头，另含主仓库
  # driver/ 的 rk_yuv420_layout.h 与契约头（经 VideoFormatLayout.h，rkvcore_extra_args
  # 的 -I）。
  test('d3d10umd_video_b10_state',
    executable(
      'd3d10umd_video_b10_state_test',
      files('VideoB10State_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
    ),
    suite : ['rkvcore'],
  )

  # 旧格式原生布局拷贝的纯逻辑单测（VideoNativeState.h：VDPU121 原生块的线性字节
  # 下标、CPU 参照取样、一次拷贝的两次绘制规划与源大小核对）。只包含本目录的头与
  # 标准头。
  test('d3d10umd_video_native_state',
    executable(
      'd3d10umd_video_native_state_test',
      files('VideoNativeState_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
    ),
    suite : ['rkvcore'],
  )

  # 解码器状态的纯逻辑单测（表面号表、由表组库的 128 项表面表、作业槽环、一帧缓冲
  # 集合与提交描述）。真实输入是寄存器库的向量数据头；结束帧的写表逐字节核对要调
  # vcodec_h264_build，故链 idep_rkvcodec。
  test('d3d10umd_video_decoder_state',
    executable(
      'd3d10umd_video_decoder_state_test',
      files('VideoDecoderState_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
      dependencies : [idep_rkvcodec],
    ),
    suite : ['rkvcore'],
  )

  # VP9 解码器状态的纯逻辑单测（VideoVp9State.h：一帧的缓冲集合核对与取帧、表面号
  # 表到库表面表的构造、四类块的大小、"等关键帧"）。真实输入取寄存器库的 VP9 向量
  # 数据头；各块大小调 vcodec_vp9_layout，结束帧组出的库输入要调 vcodec_vp9_build
  # 逐字节核对，故链 idep_rkvcodec。
  test('d3d10umd_video_vp9_state',
    executable(
      'd3d10umd_video_vp9_state_test',
      files('VideoVp9State_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
      dependencies : [idep_rkvcodec],
    ),
    suite : ['rkvcore'],
  )

  # 旧格式解码器状态的纯逻辑单测（VideoLegacyState.h：VDPU121 三种格式的一帧缓冲
  # 集合规则、图像参数的归一读取、库的 128 项表面表、"等关键帧"、各块大小与组库
  # 输入）。真实输入取寄存器库单测的同一份数据（MPEG-1/2 的 tcela-6 矩阵、VP8 的
  # vp80-00-comprehensive-001 两帧）；块大小调 vcodec_vdpu121_layout，VP8 的帧头
  # 解析调 vcodec_vp8_hdr_parse，故链 idep_rkvcodec。
  test('d3d10umd_video_legacy_state',
    executable(
      'd3d10umd_video_legacy_state_test',
      files('VideoLegacyState_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
      dependencies : [idep_rkvcodec],
    ),
    suite : ['rkvcore'],
  )

  # JPEG 解码器状态的纯逻辑单测（VideoJpegState.h：六个 JPEG 类 profile 的一帧
  # 缓冲集合规则、采样格式、输出描述与组库输入）。真实输入取寄存器库单测的同一
  # 份 testorig.jpg（两张 DQT 与前 623 字节的段头）；输出描述的期望取自参考脚本
  # 的 JPEG 五种尺寸，组库输入要调 vcodec_jpeg_build 核原因码，故链 idep_rkvcodec。
  test('d3d10umd_video_jpeg_state',
    executable(
      'd3d10umd_video_jpeg_state_test',
      files('VideoJpegState_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
      dependencies : [idep_rkvcodec],
    ),
    suite : ['rkvcore'],
  )

  # AV1 解码器状态的纯逻辑单测（VideoAv1State.h：一帧的缓冲集合、位深与纹理号的
  # 取舍、"等关键帧"、CDF 的源纹理号、在途作业、tile 列数上限与输出表面布局）。
  # 真实输入取寄存器库的 AV1 向量数据头（逐帧的 DXVA 与库的出参）；只用头里的内联
  # 函数，不编库的源码。
  test('d3d10umd_video_av1_state',
    executable(
      'd3d10umd_video_av1_state_test',
      files('VideoAv1State_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
    ),
    suite : ['rkvcore'],
  )

  # HEVC 解码器状态的纯逻辑单测（VideoHevcState.h：一帧的缓冲集合、片的复制计划、
  # 表面号表到库表面表、各块大小、"等 IRAP 帧"与结束帧组出的库输入）。真实输入取
  # 寄存器库的 HEVC 向量数据头；块大小调 vcodec_hevc_layout，组出的库输入要调
  # vcodec_hevc_build 逐字节核对，故链 idep_rkvcodec。
  test('d3d10umd_video_hevc_state',
    executable(
      'd3d10umd_video_hevc_state_test',
      files('VideoHevcState_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
      dependencies : [idep_rkvcodec],
    ),
    suite : ['rkvcore'],
  )

  # D3D11 视频处理器状态的纯逻辑单测（VideoProcessorState.h：9 种输入与 6 种输出的
  # 格式表、枚举器能力结构、四类滤镜的范围、输出与每路输入的缺省值、11.1 版颜色
  # 空间与 2.0 的 DXGI 色彩空间到 vl 矩阵与范围的对照、矩形与旋转镜像的换算、
  # alpha 填充的判定）。只包含本目录的头与标准头。
  test('d3d10umd_video_processor_state',
    executable(
      'd3d10umd_video_processor_state_test',
      files('VideoProcessorState_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
    ),
    suite : ['rkvcore'],
  )

  # 解码器公共层的单测（vcore_decode.cpp 与 vcore_decode_h264.cpp：建块与放块的次序
  # 与字节数、H.264 一帧的写表与库逐字节相同、提交失败与设备丢失的结果、AV1 的建块；
  # 旧格式与 JPEG 的用例在下面两项）。接点表由测试自己填（假的接点表在测试头
  # vcore_decode_test.h，三项共用）：建块回主机内存、CPU 映射回那块内存、32 位地址
  # 递增，其余回调记调用次序。真实输入取寄存器库的 H.264 向量数据头（h264-main 首帧）。
  # 链 idep_rkvcore（含公共层的实体与 idep_rkvcodec）。
  test('rkvcore_decode',
    executable(
      'rkvcore_decode_test',
      files('vcore_decode_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
      dependencies : [idep_rkvcore],
    ),
    suite : ['rkvcore'],
  )

  # 旧格式（VDPU121 的 MPEG-1/2、MPEG-4 Part 2 与 VP8）的公共层单测（vcore_decode.cpp 的
  # 旧格式建块与 vcore_decode_legacy.cpp 的结束帧：建与拆、堆大小、按号懒建的原生缓冲、
  # 一帧的写表、N-VOP、提交失败与库拒绝、复位窗口的补提）。与 rkvcore_decode 共用测试头
  # vcore_decode_test.h（假的接点表）；链 idep_rkvcore。
  test('rkvcore_decode_legacy',
    executable(
      'rkvcore_decode_legacy_test',
      files('vcore_decode_legacy_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
      dependencies : [idep_rkvcore],
    ),
    suite : ['rkvcore'],
  )

  # JPEG 类格式（rkjpegd）的公共层单测（vcore_decode.cpp 的 JPEG 建块与
  # vcore_decode_jpeg.cpp 的结束帧：建与拆、尺寸界、堆大小、一帧 testorig.jpg 的次序与
  # 写表、补 EOI、灰度图的色度填充、YUY2、库拒绝与回调表缺项）。与 rkvcore_decode 共用
  # 测试头 vcore_decode_test.h；链 idep_rkvcore。
  test('rkvcore_decode_jpeg',
    executable(
      'rkvcore_decode_jpeg_test',
      files('vcore_decode_jpeg_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
      dependencies : [idep_rkvcore],
    ),
    suite : ['rkvcore'],
  )

  # C 外壳的单测（vcore_c.h/.cpp）：用 C 编译器编（clang-cl 按 .c 编成 C），证明 D3D12
  # 的 C 前端能按 C 用这四组入口。用例取与 d3d10umd_video_caps、d3d10umd_video_format、
  # d3d10umd_video_processor_state 同一份输入：四种节点映射与开发板实测的 0xE08 读数、
  # 两开关各态、六行 profile 的 GUID 与 D3D11 头里的同名 GUID 逐字节比、视频处理的格式
  # 支持位与能力、NV12 1920×1080 的布局。链 idep_rkvcore（外壳的实现在 rkvcore 里）。
  test('rkvcore_c',
    executable(
      'vcore_c_test',
      files('vcore_c_test.c'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      dependencies : [idep_rkvcore],
    ),
    suite : ['rkvcore'],
  )

  # 分流判定的单测（vcore_rga3_route.h/.c）：用 C 编译器编，证明这份头 C 与 C++ 都能用。
  # 用例覆盖判定次序的每一步、alpha 填充的四种情形与参考脚本的两份请求（J1、J6），
  # 出参的 rga3_job 与库的单测逐项相同；另核库的两种拒绝（对齐、4:2:2 旋转）。链
  # idep_rkvcore（判定在 rkvcore 里，经依赖链到寄存器库）。
  test('rkvcore_rga3_route',
    executable(
      'vcore_rga3_route_test',
      files('vcore_rga3_route_test.c'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      dependencies : [idep_rkvcore],
    ),
    suite : ['rkvcore'],
  )

  # IEP2 编排的单测（vcore_iep2_runner.h/.c）：用 C 编译器编，证明这份头 C 与 C++ 都能
  # 用。回调表是一张记账的替身；用例覆盖一次运行的次序、复用（含复用排在核对之前）、
  # 反馈（按上一个作业的用户序号取结果）、各步失败作废复用状态与设备丢失不动、用户
  # 序号只在写表通过之后分配，以及共用向量 vcore_iep2_vectors.h（720×480 顶场优先的
  # 60 条写表与一组直方图的真运动矢量表项；D3D11 与 D3D12 的单测用同一份）。链
  # idep_rkvcore（编排在 rkvcore 里，经依赖链到 rkiep2）。
  test('rkvcore_iep2_runner',
    executable(
      'vcore_iep2_runner_test',
      files('vcore_iep2_runner_test.c'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      dependencies : [idep_rkvcore],
    ),
    suite : ['rkvcore'],
  )

  # 编码公共层的单测（vcore_encode.h/.c）：用 C 编译器编，证明这份头 C 与 C++ 都能用。
  # 用例覆盖配置（首次 init、换配置 reinit 保留 NextIRatio、被拒整份不动）、没配置就
  # 帧开始、CBR 60 帧与直接调编码库逐帧相同、开发板实测的超标重编（H.264 帧 QP 24 → 33、
  # HEVC 24 → 32，再判回 LIMIT）、重编被拒、帧结束（extra_bits、被拒也结束本帧）、丢帧、
  # 进度读回，以及 POC 类型 2 改写的三种工作区情形（向量取自编码库的 venc_ext_test.c）。
  # 链 idep_rkvcore（经依赖链到编码库）。
  test('rkvcore_encode',
    executable(
      'vcore_encode_test',
      files('vcore_encode_test.c'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      dependencies : [idep_rkvcore],
    ),
    suite : ['rkvcore'],
  )

  # 视频处理器状态到中立描述的换算单测（VideoRga3Route.h）：颜色空间换成库的枚举
  # （11.1 版与 2.0 版的各档、换不成的保留值与自定义值）、四项滤镜、两侧的传输特性
  # 与原色、alpha 填充的四种模式。输入取 VideoProcessorState.h 的同一组对照函数。
  test('d3d10umd_video_rga3_route',
    executable(
      'VideoRga3Route_test',
      files('VideoRga3Route_test.cpp'),
      include_directories : _rkvcore_test_inc,
      c_args : rkvcore_extra_args,
      cpp_args : rkvcore_extra_args,
      dependencies : [idep_rkvcore],
    ),
    suite : ['rkvcore'],
  )
endif
