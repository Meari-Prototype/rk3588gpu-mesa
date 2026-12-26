# Copyright © 2026 Meari
# SPDX-License-Identifier: MIT
# 文档：VID-ENC

# VEPU580 编码写表库：纯 C，只含标准头与主仓库 driver/ 的 rk3588gpu_wddm.h。
# 构造寄存器写表并按内核的作业校验先核对一遍；不依赖 rkvcodec、mesa 的 util/
# 与 gallium，也不访问硬件。
#
# 共享头的目录取根 meson.build 的 rk3588gpu_drv_dir（选项 rk3588gpu-driver-dir，
# 缺省为主仓库 driver/）。
drv_dir = rk3588gpu_drv_dir
if not import('fs').is_file(drv_dir / 'rk3588gpu_wddm.h')
  error('rkvenc: rk3588gpu_wddm.h not found in @0@ (the driver/ directory of the gpu-win repository)'.format(drv_dir))
endif

rkvenc_inc = include_directories('.')
rkvenc_extra_args = ['-I' + drv_dir]

# 本库的源文件表。
rkvenc_sources = files(
  'venc_rc.c',
  'venc_wtab.c',
  'venc_layout.c',
  'venc_h264_ps.c',
  'venc_h264_frame.c',
  'venc_h264_tune.c',
  'venc_h264.c',
  'venc_tables.c',
  'venc_tables_data.c',
  # HEVC 编码的配置检查与布局（模块文档 rk3588gpu-win/docs/video/encode/hevc-regs/）。
  'venc_h265_layout.c',
  # HEVC 编码的参数集：level、字段、VPS/SPS/PPS 的字节流与语法寄存器。
  'venc_h265_ps.c',
  # HEVC 编码每帧的调优段：码率段的预分析部分、参数、帧内预分析、RDO、缩放与 OSD。
  'venc_h265_tune.c',
  # H.264 与 HEVC 每帧写表共用的控制段（内部头 venc_common_frame.h）。
  'venc_common_frame.c',
  # HEVC 编码每帧的控制段与基础段：尺寸与填充、地址、语法、片头、参考与运动搜索。
  'venc_h265_frame.c',
  # HEVC 编码每帧的入口与结果判定：合成整份写表、IDR 帧写参数集、结果与序列状态。
  'venc_h265.c',
  # VEPU121 JPEG 编码的数值表（K.1、K.2、Z 字形、硬件重排、K.3～K.6 的 BITS 与
  # HUFFVAL），由同目录的 venc_jpeg_tables_import.py 从 MPP 生成，不手改。
  'venc_jpeg_tables.c',
  # VEPU121 JPEG 编码的质量换算与 JFIF 头：质量换量化表、量化表的寄存器字、
  # 头长计算与头的写出（模块文档 rk3588gpu-win/docs/video/encode/jpeg/）。
  'venc_jpeg_hdr.c',
  # VEPU121 JPEG 编码的配置核对与分段计划：判定次序与原因码、六种输入的行距
  # 与平面规则、分段计划与每段的输出缓冲建议（含寄存器映像与结果判定）。
  'venc_jpeg.c',
  # H.264 的片头改写：把硬件按 POC 类型 0 写出的片 NAL 改成 POC 类型 2 的片 NAL。
  'venc_h264_poc2.c',
  # H.264 参考帧管理（中立入参）：参考标记与 L0 修改的规范化、L0 参考与描述符表的一致核对、一次编码器会话里长期参考的状态（模块文档 rk3588gpu-win/docs/video/encode/h264-regs/）。
  'venc_h264_refs.c',
  # HEVC 解码图像缓冲里可被参考的图：每帧参考的核对与推进（模块文档 rk3588gpu-win/docs/video/encode/hevc-regs/）。
  'venc_h265_dpb.c',
  # ROI 配置块：按每 16×16 一个值生成编码核读的两块缓冲（H.264 按宏块、HEVC
  # 按 CTU 的 z 序）并给出大小（模块文档 rk3588gpu-win/docs/video/encode/h264-regs/ 与
  # hevc-regs/）。
  'venc_roi.c',
)

lib_rkvenc = static_library(
  'rkvenc',
  rkvenc_sources,
  include_directories : [rkvenc_inc],
  c_args : rkvenc_extra_args,
  gnu_symbol_visibility : 'hidden',
  build_by_default : true,
)

idep_rkvenc = declare_dependency(
  include_directories : [rkvenc_inc],
  link_with : lib_rkvenc,
  compile_args : rkvenc_extra_args,
)

# 主机单测只在 x64 上运行：arm64 是交叉档，meson test 要用 exe wrapper。写表的用例
# 在主机上就能全部核对，不需要设备。
if with_tests and host_machine.cpu_family() == 'x86_64'
  # 码率控制的单测：配置检查、码率段的取值、模型的各个单步与 60 帧的序列，期望值
  # 由整数参考模型算出（模块文档 rk3588gpu-win/docs/video/encode/rate-control/testing.md）。
  test('rkvenc_rc',
    executable(
      'venc_rc_test',
      files('venc_rc_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  test('rkvenc_wtab',
    executable(
      'venc_test',
      files('venc_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  test('rkvenc_h264_ps',
    executable(
      'venc_h264_test',
      files('venc_h264_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  # 真实输入互证：vencprobe -dump -c 写出的 venc_h264_vectors_data.h 重建两帧的输入，
  # 写表与本库逐字节比对；数据头由探针生成，不在源码树里手改。
  test('rkvenc_vectors',
    executable(
      'venc_vectors_test',
      files('venc_vectors_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  # HEVC 的配置检查与布局：尺寸与 profile 的边界与表外值、行距三项、各组尺寸的
  # 布局大小（模块文档 rk3588gpu-win/docs/video/encode/hevc-regs/）。
  test('rkvenc_h265_layout',
    executable(
      'venc_h265_test',
      files('venc_h265_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  # HEVC 的参数集：level 的选档与边界、字段、三个 NAL 的字节逐字节比对、0x3B4 与
  # 0x3B8 的字段（模块文档 rk3588gpu-win/docs/video/encode/hevc-regs/）。
  test('rkvenc_h265_ps',
    executable(
      'venc_h265_ps_test',
      files('venc_h265_ps_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  # HEVC 参数集的读回：自写的位读取器按规范语法读回 VPS、SPS、PPS，逐字段与参数集的
  # 字段比较，并核防竞争字节（模块文档 rk3588gpu-win/docs/video/encode/hevc-regs/）。
  test('rkvenc_h265_parse',
    executable(
      'venc_h265_parse_test',
      files('venc_h265_parse_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  # HEVC 的调优段：导入数值表的落点与规范推导的抽查、I 帧与 P 帧的整表逐寄存器
  # 读回、两帧只有逐 QP λ 不同、拒绝路径（模块文档 rk3588gpu-win/docs/video/encode/hevc-regs/）。
  test('rkvenc_h265_frame',
    executable(
      'venc_h265_frame_test',
      files('venc_h265_frame_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  # VEPU121 JPEG 编码数值表的结构与四个 DHT 段的字节：BITS 之和、排列、DC 的值
  # 域、基准表的首末项，四个段的长度与 CRC32（模块文档 rk3588gpu-win/docs/video/encode/jpeg/）。
  test('rkvenc_jpeg_hdr',
    executable(
      'venc_jpeg_hdr_test',
      files('venc_jpeg_hdr_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  # VEPU121 JPEG 编码的配置核对与分段计划：十六组尺寸的分段计划、拒绝路径的
  # 原因码与字段名和取值、六种输入的行距与平面偏移、原因码短名（模块文档
  # rk3588gpu-win/docs/video/encode/jpeg/）。
  test('rkvenc_jpeg',
    executable(
      'venc_jpeg_test',
      files('venc_jpeg_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  # H.264 的外部参数集入口：参数集字段的核对与原因码、三组字段的两个寄存器、五个
  # 帧的片头字段、两条路径的写表相同、不推进序列状态的结果判定、参考帧管理的中立
  # 用例（模块文档 rk3588gpu-win/docs/video/encode/h264-regs/）。
  test('rkvenc_ext',
    executable(
      'venc_ext_test',
      files('venc_ext_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )

  # ROI 配置块：五个尺寸、两种标准的大小；H.264 的宏块序与图以外的填充；HEVC 一个
  # CTU 的八十五个 QP 项、十六个基础字与两处强制分裂；画面裁剪后的取值；五项拒绝
  # （模块文档 rk3588gpu-win/docs/video/encode/h264-regs/ 与 hevc-regs/）。
  test('rkvenc_roi',
    executable(
      'venc_roi_test',
      files('venc_roi_test.c'),
      include_directories : [rkvenc_inc],
      c_args : rkvenc_extra_args,
      link_with : [lib_rkvenc],
    ),
    suite : ['rkvenc'],
  )
endif
