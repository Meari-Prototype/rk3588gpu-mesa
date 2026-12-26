/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 视频判定的纯函数（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 能力的门槛判定在公共层（src/rockchip/vcore/ 的 VideoCaps.h：解码 profile 的
 * BuildProfilePlan、节点映射与 0xE08 的门槛）与 C 外壳 vcore_c.h，本头不另写
 * 一份；D3D12 特有的四样东西在这里：
 *   1. 三个编码开关的值名（VideoEncodeH264、VideoEncodeHevc、VideoEncodeH264Ltr）：
 *      与解码两个开关同一个适配器键。前两个的开关判定不在这里重写：存在且为 1
 *      才开、缺省关，取 C 外壳的 vcore_c_switch_on（与解码同一份）。第三个是
 *      H.264 长期参考，缺省开，判定在本头的
 *      d3d12_video_h264_ltr_switch_on。
 *   2. 实验开关 RK_D3D12_VIDEO_CAPS 的判定：不存在或 "0" 为关，"1" 为开，其它
 *      取值按关并给原因（known 置 0，调用方写一行）。写法照
 *      d3d12_caps_rules.h 的 d3d12_caps_compute_only_from_text。
 *   3. 三个"已实现"常量：三类视频各一个，报出的类必须把它的函数表填满，没有
 *      实现的那一类不报；三类都已实现，三个常量都是 1。
 *   4. 三类判定的纯函数：解码、处理、编码的能力门槛与报出取值，输入取视频事实
 *      与由它算出的 profile 计划，输出给能力分派（d3d12_video_caps.c）与扩展特
 *      性登记表（d3d12_ext_features.c 的 VIDEO 行）共用。
 *
 * 只有静态内联，C 与 C++ 都能包含（单测按 C 包含）。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_RULES_H
#define D3D12_VIDEO_RULES_H

#include <stddef.h>
#include <string.h>

/* 编码开关的适配器键值名（REG_DWORD）。读法与解析与解码两个开关相同
 * （KMTQAITYPE_QUERYREGISTRY 的适配器键），值名的宽窄两份不要另写：宽的一份在
 * 这里，汇总行与文档里写窄的一份。VideoEncodeH264Ltr 缺省关（存在且为 1 才开），
 * 打开时仅 H.264 报 MaxLongTermReferences=1、MaxDPBCapacity=2 并放行长期参考 /
 * MMCO / L0 修改，关闭时与现状逐位相同。 */
#define D3D12_VIDEO_ENC_SWITCH_H264     L"VideoEncodeH264"
#define D3D12_VIDEO_ENC_SWITCH_HEVC     L"VideoEncodeHevc"
#define D3D12_VIDEO_ENC_SWITCH_H264_LTR L"VideoEncodeH264Ltr"

#define D3D12_VIDEO_SWITCH_COUNT        5u
#define D3D12_VIDEO_SW_DEC_H264         0u
#define D3D12_VIDEO_SW_DEC_HEVC         1u
#define D3D12_VIDEO_SW_ENC_H264         2u
#define D3D12_VIDEO_SW_ENC_HEVC         3u
#define D3D12_VIDEO_SW_ENC_H264_LTR     4u

/* 五个开关在适配器键里的值名（窄字符，日志与文档用）：解码两个的原文取公共层
 * VideoCaps.h 的 SwitchName，编码三个按上面的宏写成窄字符。下标与
 * d3d12_video_facts 的 sw 数组次序相同。 */
static const char *const d3d12_video_switch_names[D3D12_VIDEO_SWITCH_COUNT] = {
   "VideoDecodeH264", "VideoDecodeHevc", "VideoEncodeH264", "VideoEncodeHevc",
   "VideoEncodeH264Ltr",
};

/* 一次开关读数的种类：D3D12 一侧的 C 镜像，取值与公共层 VideoCaps.h 的
 * SwitchKind 逐项相同（d3d12_video_facts.cpp 用 static_assert 核对）。判定与
 * 短词不在这里：SwitchKindFromRead 在 d3d10umd 的 VideoCapsWire.h（读数类型属于
 * d3d10umd），SwitchKindText 在公共层；C 外壳的 vcore_c_switch_on 判"存在且为
 * 1 才开"。 */
enum d3d12_video_switch_kind {
   D3D12_VIDEO_SWITCH_ON = 0,          /* 读到 REG_DWORD = 1 */
   D3D12_VIDEO_SWITCH_OFF_VALUE = 1,   /* 读到 REG_DWORD，取值不是 1 */
   D3D12_VIDEO_SWITCH_MISSING = 2,     /* 键里没有这个值 */
   D3D12_VIDEO_SWITCH_WRONG_TYPE = 3,  /* 值不是 4 字节 */
   D3D12_VIDEO_SWITCH_NO_CALLBACK = 4, /* 读数通道缺失 */
   D3D12_VIDEO_SWITCH_CALL_FAILED = 5, /* 读数调用回别的失败码 */
   D3D12_VIDEO_SWITCH_NOT_READY = 6,   /* 时机未到 */
   D3D12_VIDEO_SWITCH_BAD_STATUS = 7,  /* 回执状态是 SDK 之外的取值 */
};

/* VideoEncodeH264Ltr（下标 4）的判定：缺省开。另外四个开关都是"存在且为 1 才开"
 * （vcore_c_switch_on）；这一个相反：键里没有这个值、值不是 4 字节、读数通道缺失或
 * 调用失败时都按开，只有读到取值不是 1 的 REG_DWORD 才关（关是调试用的退路）。
 *
 * 缺省开的原因：H.264 编码侧已按长期参考写码流（MMCO 与 adaptive 标记进片头，
 * 见 d3d12_video_enc_rules.h 的 MaxLongTermReferences），而 Chrome/Edge 内置的
 * D3D12 H.264 编码器在建编码器时无条件要求 MaxLongTermReferences >= 1 且
 * MaxDPBCapacity >= 2（Chromium 的 d3d12_video_encode_h264_delegate.cc 在建编码器
 * 前查这一项），缺省关时浏览器拿不到这个编码器、直接退回 OpenH264。关时 H.264 与
 * HEVC 都报 MaxLongTermReferences = 0、MaxDPBCapacity = 1，并拒收 adaptive 标记、
 * MMCO 与 L0 修改。 */
static inline int
d3d12_video_h264_ltr_switch_on(int kind, uint32_t value)
{
   if (kind == D3D12_VIDEO_SWITCH_ON || kind == D3D12_VIDEO_SWITCH_OFF_VALUE)
      return value == 1u ? 1 : 0;
   return 1;
}

/* 实验开关 RK_D3D12_VIDEO_CAPS 的判定：未设与 "0" 为关，"1" 为开，其它取值为
 * 关并把 known 置 0（调用方写一行原因）。text 为 NULL 表示未设。 */
static inline int
d3d12_video_caps_switch_from_text(const char *text, int *known)
{
   if (text == NULL || strcmp(text, "0") == 0) {
      *known = 1;
      return 0;
   }
   if (strcmp(text, "1") == 0) {
      *known = 1;
      return 1;
   }
   *known = 0;
   return 0;
}

/* ---- 三个"已实现"常量与三类判定的纯函数 ------------------------------------ */

/* 三个"已实现"常量（每类一个）：取值为 1 表示该类已实现，三类都已实现。VIDEO
 * 特性只报"有能力且已实现"的类；规范要求报出的类把它的函数表填满、谓词与时间戳
 * 查询可用（D3D12_Video_Motion_Estimation.md 第 109、130、148 行），能力不足的
 * 那一类不报，应用看到的视频支持与实际能力一致。不设实验开关 RK_D3D12_VIDEO_CAPS
 * 时，VIDEO 特性按三类的能力与这三个常量报出。
 * 实验开关 RK_D3D12_VIDEO_CAPS=1 顶替三个常量，把"有能力"的类全部报出，只供上板
 * 读能力与运行时的调用次序。 */
#define D3D12_VIDEO_IMPLEMENTED_DECODE 1
#define D3D12_VIDEO_IMPLEMENTED_PROCESS 1
#define D3D12_VIDEO_IMPLEMENTED_ENCODE 1

/* 视频处理受理的样本尺寸上界（PROCESS_SUPPORT 的尺寸判定与 ScaleSupport 的上界
 * 同取这一个常量）：D3D12 纹理的边长上限，与 d3d10umd 开资源按的上限（Resource.cpp
 * 的 RKG_SURF_MAX_DIM）同值；处理路径在 Mali 的计算管线上，不经过视频单元，与
 * 解码的库界（VideoCaps.h 的 DECODER_SIZE_MAX 是纹理上限与库界取小者）不同源。
 * 下界取 1，不另设常量。 */
#define D3D12_VIDEO_PROCESS_MAX_SIZE 16384u

/* 处理器对象的内部常量块字节数（PROCESSOR_SIZE，能力 9）：每帧的参数在录制时
 * 换算并录进处理列表背后的命令缓冲，处理器对象只存描述，没有常量块，L0 与 L1
 * 都答它；处理实现包若改为建常量块，同时改这一个常量。 */
#define D3D12_VIDEO_PROCESSOR_CONST_BLOCK_BYTES 0

/* 一次三类判定的输入：全部来自视频事实（struct d3d12_video_facts）与由事实算出
 * 的 profile 计划，不直接包含事实结构，本头保持不引 vcore 与事实的头：
 *   - decode_rows：profile 计划报出的行数（C 外壳
 *     vcore_c_build_profile_plan_d3d12 按解码两开关、0xE08 读数与节点映射算；
 *     行数为 0 表示解码没有可报的 profile）；
 *   - e08_ok / e08_video_enable / e08_running：一次 0xE08 读数（读不到 ok 假，
 *     其余按 0 处理）；
 *   - vepu580_node：编码单元 VEPU580 的节点序（0 = 没有该单元的节点）；
 *   - enc_h264_on / enc_hevc_on：两个编码开关（C 外壳 vcore_c_switch_on 判出的
 *     "存在且为 1"，事实里 kind 为 ON 或 OFF_VALUE 才传读数）。 */
struct d3d12_video_classes_in {
   uint32_t decode_rows;
   int      e08_ok;
   uint32_t e08_video_enable;
   uint32_t e08_running;
   uint32_t vepu580_node;
   int      enc_h264_on;
   int      enc_hevc_on;
   /* profile 计划里有报出的 output_format_alt 为 YUY2 的行：只有 JPEG 的 4:2:2
    * 两行收 YUY2（MJPEG 4:2:2 与 JPEG 4:2:2，见公共层 VideoCaps.h 的 profile
    * 表），这一位就是"这两行至少报出一行"。格式能力的 YUY2 解码输出位跟它走
    * （VideoFormat.h 的 vfmtIsDecoderOutputForDevice）。 */
   int      decode_yuy2_reported;
};

/* 一次三类判定的输出：capable 三位是能力门槛（与实现和开关无关），reported 三位
 * 是报给运行时的取值，video_feature 是扩展特性 VIDEO（特性 2）报不报，
 * decode_yuy2_reported 是解码 profile 里有没有收 YUY2 的那些（格式能力的 YUY2
 * 解码输出位用它）。 */
struct d3d12_video_classes {
   int decode_capable;
   int process_capable;
   int encode_capable;
   int decode_reported;
   int process_reported;
   int encode_reported;
   int video_feature;
   /* 见 d3d12_video_classes_in 的同名字段：本设备报出的解码 profile 里有没有收
    * YUY2 的那些（JPEG 的 4:2:2 两行）。格式能力的 YUY2 解码输出位读这一位。 */
   int decode_yuy2_reported;
};

/* 三类判定：
 *   - 解码有能力 = profile 计划里至少报一行（计划的门槛：0xE08 读数可用、视频开、
 *     在运行、VDPU381 与该行单元的节点在、该行的开关开或没有开关，全部在公共层
 *     BuildProfilePlan，这里只看行数）；
 *   - 处理有能力 = 恒真（节点 0 的 Mali 总在，视频处理不依赖视频单元）；
 *   - 编码有能力 = 0xE08 读数可用、视频开、在运行、VEPU580 的节点在，且两个编码
 *     开关至少一个开；
 *   - 报出 = 有能力且（该类"已实现"常量为 1 或实验开关为 1；impl_* 是调用方传的
 *     三个常量取值，缺省传上面的宏，单测经 d3d12_video_caps.c 的覆盖入口传别的
 *     取值）；
 *   - VIDEO 特性报不报 = 三类至少报一类。
 * 处理的能力与编码的门槛照参考脚本 d12v_ddi_ref.py 第 6 节的真值表核对。 */
static inline void
d3d12_video_classes_judge(const struct d3d12_video_classes_in *in,
                          int impl_decode, int impl_process, int impl_encode,
                          int experimental, struct d3d12_video_classes *out)
{
   out->decode_capable = in->decode_rows > 0;
   out->process_capable = 1;
   out->encode_capable = in->e08_ok && in->e08_video_enable == 1u &&
                         in->e08_running == 1u && in->vepu580_node != 0u &&
                         (in->enc_h264_on || in->enc_hevc_on);
   out->decode_reported =
      out->decode_capable && (impl_decode != 0 || experimental);
   out->process_reported =
      out->process_capable && (impl_process != 0 || experimental);
   out->encode_reported =
      out->encode_capable && (impl_encode != 0 || experimental);
   out->video_feature = out->decode_reported || out->process_reported ||
                        out->encode_reported;
   out->decode_yuy2_reported = in->decode_yuy2_reported;
}

#endif /* D3D12_VIDEO_RULES_H */
