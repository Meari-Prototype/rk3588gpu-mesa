/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 用户态驱动前端共用头（模块文档 rk3588gpu-win/docs/d3d12/loading/build-load/
 * 与 rk3588gpu-win/docs/d3d12/loading/adapter/）：WDK 头的引入与导出入口的声明。DLL 与单测
 * 都经本头文件拿 D3D12 DDI 的声明。适配器对象 struct d3d12_adapter 与 8 个适
 * 配器函数的定义在 d3d12_adapter.c（对本模块外不透明，调用方只经句柄与
 * D3D12DDI_ADAPTERFUNCS 的函数指针访问）。
 *
 * WDK 头不在 mesa 树里：d3d12umddi.h 由构建脚本（rk3588gpu-win 的 mesa\build.ps1
 * -D3d12 档）把 WDK NuGet 包的 um\ 与 shared\ 前插进 INCLUDE 引入，不拷进 mesa 树。
 * meson 全档定义 WIN32_LEAN_AND_MEAN，windows.h 不给 NTSTATUS，而 d3d12umddi.h
 * 连带的 d3dkmddi.h 要它，这里先补上（d3d12probe 对 d3dkmthk.h 的同一处理）。
 * 目标不用 mesa 自带的 include/winddk：mesa 那份 d3d10umddi.h 与 WDK 的同名，
 * 两个入口混用会起冲突。
 *
 * 文档：D12-LOAD-BUILD
 */

#ifndef D3D12_ADAPTER_H
#define D3D12_ADAPTER_H

#include <stdbool.h>
#include <windows.h>

#ifndef _NTDEF_
typedef LONG NTSTATUS;
#endif

/* WDK 头的末尾有四段 const UINT 全局常量（守卫 _D3D10_CONSTANTS、
 * _D3D10_1_CONSTANTS、_D3D12_CONSTANTS、_D3D12DDI_CONSTANTS，D3D10 / D3D10.1 /
 * D3D12 的能力常量）。C++ 里 const 全局量默认内部链接，C 里是外部链接——DLL 与
 * 单测两个编译单元各定义一份，链接报 duplicate symbol。本前端用不到这组值，定义
 * 守卫名整体关掉（头里那几行 FILTER 常量是 #if defined(__cplusplus) 包着的，
 * C 模式本来就落到 #define，不用管）。 */
#define _D3D10_CONSTANTS
#define _D3D10_1_CONSTANTS
#define _D3D12_CONSTANTS
#define _D3D12DDI_CONSTANTS

#include <d3d12umddi.h>

/* D3D12 运行时的适配器入口（PFND3D12DDI_OPENADAPTER）。rk3588gpu_umd12.dll
 * 的唯一导出（d3d12umd.def.in），参数校验与打开适配器的实现在 d3d12_adapter.c。 */
HRESULT APIENTRY
OpenAdapter12(D3D12DDIARG_OPENADAPTER *pOpenData);

/* 适配器对象里的两样东西，建设备时交给 kmod 设备的建立入口
 * （pan_wddm_kmod_dev_create_from_d3d12，模块文档 rk3588gpu-win/docs/d3d12/backend/transport/）：
 * 运行时适配器句柄，以及适配器回调表的副本。两者在打开适配器时填好，此后不变。
 * 传 NULL 时分别返回 NULL。 */
void *
d3d12_adapter_rt_handle(const void *adapter);

const D3DDDI_ADAPTERCALLBACKS *
d3d12_adapter_callbacks(const void *adapter);

/* 填表时记下的命令列表表运行时表句柄（num 是表号，0 或 1）。设备对象存适配器
 * 指针，建命令列表时经本查询取 0 号表句柄交给 pfnSetCommandListDDITableCb
 * （模块文档 rk3588gpu-win/docs/d3d12/commands/command-lists/）。运行时在 D3D12CreateDevice
 * 结束时就调 CloseAdapter，此后设备仍会建命令列表：适配器对象按引用计数释放，
 * 每台存活的设备持有一个引用（d3d12_adapter.c），设备存活期间本查询读到的
 * 对象一直有效。adapter 为空、表号越界或这一号表没有填过时，返回的句柄为空。 */
D3D12DDI_HRTTABLE
d3d12_adapter_command_list_table(const void *adapter, unsigned num);

/* 填表时记下的三张视频命令列表表的运行时表句柄：queue_type 是建列表时收下的
 * 那个视频位（解码、处理、编码各一张表）。建命令列表时按列表类型取它交给
 * pfnSetCommandListDDITableCb（模块文档 rk3588gpu-win/docs/video/d3d12-video/ddi/）。取值不是
 * 三个视频位之一、adapter 为空或这一张表没有填过时，返回的句柄为空。 */
D3D12DDI_HRTTABLE
d3d12_adapter_video_list_table(const void *adapter,
                               D3D12DDI_COMMAND_QUEUE_FLAGS queue_type);

/* 记下本适配器启用的视频扩展特性（VIDEO，特性 2）版本：填表按它取五张视频表
 * 的结构与期望大小（44 时设备视频、处理列表、编码列表是新版，30 与未启用时是
 * 起点那一版）。同一适配器上后一次与前一次不同时写一行，取后一次；adapter 为
 * 空时不记。 */
void
d3d12_adapter_record_video_feature_version(const void *adapter, UINT version);

/* 适配器的硬件事实（GPU 号与核掩码，结构在 d3d12_caps_rules.h）：打开适配器时
 * 从适配器私有信息读一次，此后不变；pfnGetCaps 的能力回答读的是同一份。建设备时
 * 判定着色器模型，经本查询取这一份，与能力回答按同一输入核对。out 不得为空；
 * adapter 为空时 out 清零。返回 out->valid 是否为真：为假表示没有读到硬件事实
 * （旧内核驱动只返回 152 字节载荷，或设备尚未启动），此时 GPU 号与核掩码为 0。 */
struct d3d12_caps_adapter_hw;

bool
d3d12_adapter_hw(const void *adapter, struct d3d12_caps_adapter_hw *out);

/* 本适配器是否打开标记（能力 1071 的同一判定）：打开适配器时读下的标记开关
 * RK_D3D12_MARKERS 与内核 VERSION 载荷的能力位合成（判定在 d3d12_caps_rules.h 的
 * d3d12_caps_batched_markers）。命令列表按它在带 ENABLE_MARKERS 的列表上建历史
 * 缓冲，提交时带标记数据。adapter 为空时返回 false。 */
bool
d3d12_adapter_batched_markers(const void *adapter);

/* 内核对 AFBC 扫描能力的报告：最近一次 OpenAdapter12 从适配器私有信息的 VERSION
 * 应答读到的打包值，取数与打包格式同 D3D 用户态驱动的 d3d10umd_adapter_afbc_qai：
 * bit 40 = 应答可用（回调成功且魔数是 'QKGR'），bit 39..32 = 应答头的
 * PayloadSize，bit 31..0 = 硬件事实的 hw.flags（载荷不足 168 字节时为 0）。按进程
 * 记一份：一个进程里的适配器来自同一台机器；再次打开适配器时覆盖（重启 GPU 设备
 * 后运行时重开适配器，内核的答案跟着桌面窗口更新）。没人打开过适配器时为 0（应答
 * 不可用）。只读查询，几个线程同时打开适配器时以最后一次为准。 */
unsigned long long
d3d12_adapter_afbc_qai(void);

/* 适配器回答的光线追踪层级（1006 的 RaytracingTier，取值同 D3D12DDI_RAYTRACING_TIER：
 * 0 或 11）：最近一次 OpenAdapter12 按 pfnGetCaps 的同一判定
 * （d3d12_caps_rules.h 的 d3d12_caps_rt_for_adapter，输入是打开时读下的 PanVK 光追
 * 开关 RK_VK_RT 与硬件事实）算出的值。光追状态对象的校验按它决定管线配置读哪一版
 * 结构（d3d12_rtso_rules.h 的 d3d12_rtso_pipeline_config_has_flags），设备级的两项
 * 加速结构查询按它判层级是否不低于 1.0（d3d12_query_area.c）。
 * 按进程记一份，与 d3d12_adapter_afbc_qai 同一口径：一个进程里的适配器来自同一台
 * 机器，开关是进程的环境变量，几个适配器的回答相同；状态对象的入口只有设备，
 * 而单测设备里的适配器句柄是不可解引用的标识值，不能按句柄读。没人打开过适配器时
 * 为 0。只读查询，几个线程同时打开适配器时以最后一次为准。 */
unsigned
d3d12_adapter_rt_tier(void);

#endif /* D3D12_ADAPTER_H */
