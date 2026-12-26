/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD

/*
 * rk3588gpu-win：D3D 用户态驱动前端（d3d10umd）直接调用的 kmod 入口，窄头。
 *
 * 只含标准头，不引 pan_kmod.h、windows.h、d3dkmthk.h 与主仓库契约头（pan_wddm_kmod.h
 * 包含本头，gallium panfrost 与 panvk 经它取到本头，它们的 include 路径里没有 driver/）；
 * 契约头的 RKG_SURF_PRIV 按结构标签 struct _RKG_SURF_PRIV 前向声明（与 typedef 是同一个
 * 类型）。前端的 C++ 文件直接包含；带 extern "C" 守卫。定义方经
 * pan_wddm_kmod.h（find_display_adapter、present_duration_query、resid_trim、
 * shared_priv_check_d3d_open）与 pan_wddm_xport.h（两个 group_hw_queue 入口）包含
 * 本头，编译器按同一份原型核签名。纯软件档（不链 kmod）由前端 PanfrostStubs.c
 * 包含本头、给同名空实现。
 *
 * 包含次序：本头只经 pan_wddm_kmod.h 顶部的 include 进 pan_wddm_kmod_priv.h，
 * 先于 priv.h 里不带链接说明的重复声明出现，C++ 包含方（D3D9PipeLock_test.cpp）
 * 里那份声明因此沿用 C 链接。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

struct pan_kmod_dev;     /* 只当不透明句柄 */
struct _RKG_SURF_PRIV;   /* = 契约头 rk3588gpu_wddm.h 的 RKG_SURF_PRIV */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 找本驱动的显示适配器：多平面叠加的能力与核对要问的那一台。枚举与识别与
 * pan_wddm_kmod_enumerate_adapters 是同一段（逐个按 LUID 打开、先查
 * KMTQAITYPE_ADAPTERTYPE 再查私有应答头 'QKGR'），取第一台判为本驱动（渲染侧或
 * 显示适配器一侧）且 D3DKMT_ADAPTERINFO.NumOfSources 不为 0 的适配器：间接显示
 * 设备（虚拟显示器的宿主）与别家的适配器（基本显示适配器）即使带显示源也不取；
 * 来宾把一块 GPU 报成两条适配器时显示源在显示适配器一侧。
 *
 * 返回 0 并写出 *luid 与 *num_sources；没有这样的适配器回 -ENOENT；D3DKMT 枚举
 * 失败回 -1。两种失败都已写过原因（同一原因只写第一次）。不建设备、不保留句柄：
 * 枚举给出的与按 LUID 打开的句柄在返回前都已关闭。D3D 用户态驱动与 D3D12 用户态
 * 驱动的多平面入口都调它，Vulkan 与 OpenCL 不调。
 */
int
pan_wddm_kmod_find_display_adapter(uint64_t *luid, unsigned *num_sources);

/*
 * Escape 0xC42 PRESENT_DURATION_QUERY：问内核本显示源在请求的一帧时长附近有哪些
 * 可达时长（载荷 rk3588gpu_uapi.h 的 RKG_PRESENT_DURATION_QUERY，24 字节，版本 1）。
 * 时序与链路能力只在内核，用户态驱动只转发源号与请求的时长，不在本层判定
 * （码值与载荷取自主仓库 driver/ 的契约头，与内核同一份定义）。
 *
 * 出参一律先清零再填：
 *   - out_closest_smaller、out_closest_larger：两个最接近的可达时长（100 ns，0 =
 *     没有）不支持时都是 0。
 *   - out_reason：内核的原因码（driver/dispout_vrr.h 的 RKG_PDUR_REASON_*，0 =
 *     支持）。通道失败时为 0。
 *   - out_status：Escape 信封里的 status（0 = 内核收下）。
 *   - out_nt：通道（运行时回调或 D3DKMTEscape）的返回码。
 *
 * 返回值：
 *   - 0：Escape 发出且内核收下；两个时长与原因码有效。
 *   - -EINVAL：入参不合格（dev 不是 WDDM 设备、五个出参有空的），没有发 Escape。
 *   - -ENODEV：设备已移除或处于错误态（NTSTATUS 原值仍写在 out_nt）。
 *   - -1：通道失败（out_nt 非 0）或信封拒绝（out_nt 为 0、out_status 非 0）。
 * 本函数不写日志：调用方按源只写第一次原因，行里带 out_nt、out_status 与本层的
 * 原因码。
 */
int
pan_wddm_present_duration_query(struct pan_kmod_dev *dev,
                                uint32_t vidpn_source_id,
                                uint32_t desired_present_duration,
                                uint32_t *out_closest_smaller,
                                uint32_t *out_closest_larger,
                                uint32_t *out_reason, uint32_t *out_status,
                                uint32_t *out_nt);

/*
 * pfnTrimResidencySet：按 flags（D3DDDI_TRIMRESIDENCYSET_FLAGS 的位：bit0
 * PeriodicTrim、bit1 RestartPeriodicTrim、bit2 TrimToBudget）逐出受管对象。
 * num_bytes_to_trim 是 TrimToBudget 时系统要求让出的字节数；其余标志下忽略。
 * PeriodicTrim 与 TrimToBudget 同时置时先做周期修剪，再按预算修剪剩下的字节数。
 * 结果写 *out_evicted（逐出个数）、*out_evicted_bytes、*out_failed（失败个数）三
 * 个出参都可以为 NULL。逐出的分配、失败原因与三种请求的日志由本函数写：前 16
 * 次整行，之后只计数，设备销毁时写一行汇总。
 *
 * 不启用驻留管理的设备、非 wddm 后端、NULL 参数：什么都不做（出参清零），
 * 非 wddm 后端与 NULL 参数各写一次原因。
 */
void
pan_wddm_kmod_resid_trim(struct pan_kmod_dev *dev, uint32_t flags,
                         uint64_t num_bytes_to_trim, uint32_t *out_evicted,
                         uint64_t *out_evicted_bytes, uint32_t *out_failed);

/* 共享资源的资源级私有数据 RKG_SURF_PRIV 按 D3D 打开档核对（与按 NT 句柄导入同一
 * 份规则，多 mip、多层在这里放行；定义与规则见 pan_wddm_bo.c）。调用方是 d3d10umd
 * 的 Resource.cpp。 */
bool
pan_wddm_kmod_shared_priv_check_d3d_open(const struct _RKG_SURF_PRIV *surf,
                                         uint32_t surf_size);

/* 带进度值的呈现回调：收到队列句柄（64 位原值）与取到的进度值，返回 0 表示系统
 * 接受了这次呈现。约束（在设备 hwq_lock 内被调用，不得再调本设备的提交、栅栏或
 * 建拆组函数）见 pan_wddm_kmod.h 的 pan_wddm_kmod_group_hw_queue_present。 */
typedef int32_t (*pan_wddm_hwq_present_fn)(void *arg, uint64_t hhwqueue,
                                           uint64_t progress);

/*
 * D3D 前端的呈现按运行时上下文 HANDLE 取该组的硬件队列（实现在
 * pan_wddm_xport_d3dddi.c）。h_rt_context 是 pfnCreateContextVirtualCb 交出的运行时
 * 上下文句柄（前端经 panfrost_wddm_context_runtime_hcontext 取得）。
 *
 * pan_wddm_xport_d3dddi_group_hw_queue 只取队列句柄，给 2.5.2 的呈现回调（它不带
 * 进度值、由系统推进栅栏）。
 *
 * pan_wddm_xport_d3dddi_group_hw_queue_present 给 2.4.2 的呈现回调：按提交的取号
 * 规则取一个进度值，连同队列句柄交给 present，present 返回 0（系统接受）之后才
 * 把进度值存回该队列的计数器，拒绝时计数器不变。取号、present 与存回在设备
 * hwq_lock 的同一个临界区里，与提交按进度值排序。
 *
 * 没有（未打开、组已拆、不是回调传输、句柄未登记）时两者都返回 false，前者不动
 * 出参，后者不调 present。
 */
bool pan_wddm_xport_d3dddi_group_hw_queue(void *h_rt_context,
                                          uint64_t *out_hwqueue);
bool pan_wddm_xport_d3dddi_group_hw_queue_present(void *h_rt_context,
                                                  pan_wddm_hwq_present_fn present,
                                                  void *arg);

#ifdef __cplusplus
}
#endif
