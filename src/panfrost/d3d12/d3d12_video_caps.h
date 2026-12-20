/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 视频能力回答的对外接口（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 设备视频表（D3D12DDI_DEVICE_FUNCS_VIDEO_0082_0）的 pfnGetCaps 在本模块实现：
 * 按 D3D12DDICAPS_TYPE_VIDEO_0020 的 56 类查分派表、核对 DataSize、由回答函数写
 * pData；分派的写法照 d3d12_caps.c（文件头"本模块的做法"）。56 类全部有回答：
 * 解码 11 类，处理、运动估计、扩展命令、加密与内容保护、架构 19 类，编码 15
 * 类（含 FEATURE_AREA_SUPPORT，类型 19），视频特性版本 44 新增的 47～56 十类；
 * 回答函数都在 d3d12_video_caps.c 的回答表里逐类登记，表外类型返回 E_NOTIMPL。
 *
 * 三类判定的纯函数在 d3d12_video_rules.h；视频事实经 d3d12_adapter_video_facts
 * 取（适配器第一次被要时读一次），profile 计划经 C 外壳 vcore_c.h 算。
 *
 * 本接口只给驱动内部使用，是 C 接口。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_CAPS_H
#define D3D12_VIDEO_CAPS_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 设备对象与三类判定（d3d12_video_rules.h）在本头只用到指针，前置声明，避免把
 * 设备头与视频判定的头带进来。 */
struct d3d12_device;
struct d3d12_video_classes;

/* 设备视频表的 pfnGetCaps（d3d12_video_area.c 装表）。pArgs 为空、pData 为空、
 * DataSize 不在该类的任一版结构大小里返回 E_INVALIDARG；表外类型（枚举 0～56 里
 * 没有的取值）返回 E_NOTIMPL；56 类都有回答函数，类型 19（FEATURE_AREA_SUPPORT）
 * 按三类判定回答，NodeIndex 不为 0 返回 E_INVALIDARG。 */
HRESULT APIENTRY
d3d12_video_caps_getcaps(D3D12DDI_HDEVICE hDrvDevice,
                         const D3D12DDIARG_VIDEO_GETCAPS_0020 *pArgs);

/* 扩展特性登记表 VIDEO 一行（d3d12_ext_features.c）的"本设备报不报"：取设备的
 * 三类判定（d3d12_video_rules.h 的 d3d12_video_classes_judge），报不报取
 * video_feature 一位。设备没有适配器（假设备）或适配器没有视频事实时三类全假。
 * 每台设备第一次走到这里写一行三类判定。 */
int APIENTRY
d3d12_video_caps_video_feature_supported(D3D12DDI_HDEVICE hDevice);

/* 本设备的三类判定：与 FEATURE_AREA_SUPPORT 回答、VIDEO 扩展特性同一份（规则的
 * 唯一来源是 d3d12_video_rules.h），设备第一次视频查询时算出的那一份，没有算过
 * 时现算。格式支持的视频位（d3d12_format_support.h 的
 * d3d12_format_support_video_bits）与视频队列一包判队列类型都读这里。dev 为空时
 * 写一行原因、out 写全零；out 为空时不写。 */
void
d3d12_video_caps_classes(struct d3d12_device *dev,
                         struct d3d12_video_classes *out);

/* 三类视频的下标：d3d12_video_caps_implemented 的参数，次序与
 * d3d12_video_caps_set_test_implemented 的三个参数相同。 */
enum d3d12_video_class {
   D3D12_VIDEO_CLASS_DECODE = 0,
   D3D12_VIDEO_CLASS_PROCESS = 1,
   D3D12_VIDEO_CLASS_ENCODE = 2,
};

/* 一类视频的"已实现"生效值（0 或 1）：单测经 d3d12_video_caps_set_test_implemented
 * 覆盖时取覆盖值，否则取 d3d12_video_rules.h 的 D3D12_VIDEO_IMPLEMENTED_* 常量。
 * 三类判定与 1006 的 WriteBufferImmediateQueueFlags 视频三位（d3d12_caps.c）都按
 * 它回答。纯读，不写日志，任意上下文可调。 */
int
d3d12_video_caps_implemented(enum d3d12_video_class which);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用：覆盖三个"已实现"常量（d3d12_video_rules.h）的取值。三个参数各取
 * 0 或 1；取负数恢复常量（三类都为 1）。写法照 d3d12_caps_set_test_switches，
 * 只存三个整数，测试是单线程的，不加锁。 */
void
d3d12_video_caps_set_test_implemented(int decode, int process, int encode);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VIDEO_CAPS_H */
