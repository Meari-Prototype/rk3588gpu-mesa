/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-SYNC

/*
 * rk3588gpu-win：WDDM monitored fence 原语——PanVK 的
 * vk_wddm_sync（起）与 Gallium panfrost pipe_fence 共用的同步底座。
 * 内核调用一律经 struct pan_wddm_xport（今天 = KMT 传输直接落 D3DKMT，
 *  换回调传输）。语义与错误分类的开发板口径来自 /（vk_wddm_sync
 * 在开发板验过的形态，pan_wddm_fence.c 原样搬入）。
 *
 * 一个 monitored fence = 64 位单调计数器（D3DDDI_MONITORED_FENCE，建法固定
 * NoGPUAccess=1、无 GPU VA——GPU 等/信号走上下文或硬件队列的包式调用，不走
 * fence 页）。快照
 * 三件套按值传递：gallium 的 pipe_fence 直接存 {struct pan_wddm_fence, uint64_t
 * value} 即"等第 value 点"的完整快照（勘误后的直译；fence_finish
 * = wait_from_cpu 单对象、bo_wait / 调试路径的等值同）。
 *
 * 本头不引 Windows 头（pan_wddm_kmod.h 同款约定）handle 是 D3DKMT_HANDLE
 * （UINT、32 位）——回调侧 D3DDDICB_ 结构里的同步对象句柄同为 D3DKMT_HANDLE
 * （d3dumddi.h/），与上下文句柄不同、无需中立化。GPU 等/
 * 信号在"某个上下文"上做，hcontext 是 uint64_t 中立句柄（组 API 的出参：
 * KMT 传输下 32 位零扩展， 回调侧是指针宽 HANDLE—— xport 文件头注）。
 *
 * 返回值约定（pan_wddm_kmod.h 提交层同款）0 = 成功；-ENODEV = 设备丢失
 * （TDR 饱和值或 STATUS_DEVICE_REMOVED 0xC00002B6， ①/）-ETIMEDOUT
 * = 超时（STATUS_TIMEOUT 0x102 或等待事件超时）-ENOMEM = 等待事件创建失败；
 * -1 = 其它失败。D3DKMT 调用返回非 0 时，原语在调用点写一行失败行：调用名、
 * 状态码与传入结构的全部字段（对象数组写前几项与当前值）同一调用点、同一状态码
 * 只写第一次，之后计数（pan_wddm_fence_fail_first）。等待事件创建失败（-ENOMEM）
 * 不写。
 * 例外：destroy 返回 NTSTATUS 原值（LONG == int32_t）——失败是尽力清理，
 * 日志措辞属于调用方（vk_wddm_sync 的 finish/move 两处不同）。
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>   /* 按名字打开与导出用的 wchar_t */

#include "pan_wddm_abi.h"

#ifdef PAN_WDDM

#ifdef __cplusplus
extern "C" {
#endif

struct pan_kmod_dev;   /* pan_kmod.h 的完整定义不需要（只当不透明句柄传） */

/* monitored fence 快照（create 的出参、其余原语的入参；按值拷贝即可传递）。
 *
 * queued_max 指向本对象的"已排队信号值"记账（本驱动经两个信号入口排进去的最大
 * 信号值，见 pan_wddm_fence.c 的说明）。create、create_shared、open_shared 分配，
 * destroy 释放；按值拷贝出的副本共用同一份记账，句柄移交时记账随之移交。副本的
 * 使用期限与句柄相同：destroy 之后不再使用任何副本。按句柄与映射临时拼出的快照
 * （例如内核模块内部的分页栅栏）为 NULL，不记账。 */
struct pan_wddm_fence {
   uint32_t handle;              /* D3DKMT hSyncObject（0 = 无效/已毁） */
   volatile uint64_t *cpu_va;    /* FenceValueCPUVirtualAddress 只读映射（读当前值） */
   uint64_t gpu_va;              /* FenceValueGPUVirtualAddress（NoGPUAccess 建法下恒 0） */
   uint64_t *queued_max;         /* 已排队信号值的记账（NULL = 不记账） */
};

/* TDR 饱和值 = 设备丢失（dxgkrnl 在 TDR 时把被 TDR 上下文的 monitored fence
 * 一律置 UINT64_MAX，NoSignalMaxValueOnTdr=0；正常信号永远到不了它——，
 * kmtsmoke SMOKE-14 "fence = UINT64_MAX: dxgkrnl TDR'ed the context" 口径） */
#define PAN_WDDM_FENCE_TDR_VALUE UINT64_MAX

/* fence 当前值：SEH 包裹的 CPU VA 直读，不进内核；映射页异常（含 guard 页）/
 * 无映射返 0（kmtsmoke.c ReadFenceCpu 形态）。生效前提：本 TU 以 /EHa 编译
 * （meson.build ，clang-cl 专用条件；MSVC 无需） */
uint64_t pan_wddm_fence_read(const struct pan_wddm_fence *fence);

/* 建一个 monitored fence（初值 initial_value）。成功填 *out 并分配记账；
 * 记账分配失败回 -ENOMEM，不建内核对象 */
int pan_wddm_fence_create(struct pan_kmod_dev *dev, uint64_t initial_value,
                          struct pan_wddm_fence *out);

/*
 * 共享栅栏三件套（跨进程与 D3D11 交换同步对象用的 NT 句柄）。
 *
 * 与上面的 create 分开成三个函数、不给 create 加参数：create 的建法（NoGPUAccess=1、
 * 不共享）被 Vulkan 驱动的 vk_wddm_sync 与本目录的单测逐字核对，加参数会动它。
 * 可共享的建法多 Shared 与 NtSecuritySharing 两位（Flags 0x83）NtSecuritySharing
 * 是导出 NT 句柄的要求，它只在 Shared 置位时有效，单独置位时图形内核回
 * STATUS_INVALID_PARAMETER。NoGPUAccess 保持 1——本项目的等/信号一律走上下文的
 * 包式调用，不映射 fence 页 [SDK: shared/d3dukmdt.h、1790-1793]。
 *
 * 打开一侧的 NoGPUAccess 要与建侧一致：电脑上的图形内核实测，建时不带
 * NoGPUAccess（例如 Flags 0x03）的栅栏按 NoGPUAccess=1 打开回
 * STATUS_INVALID_PARAMETER。本驱动自己建的栅栏两侧一致。别家的建侧（D3D11 与
 * D3D12 运行时的共享栅栏）建时不带 NoGPUAccess 时，打开按 =1 先被拒，再按 =0
 * 打开一次（见 pan_wddm_fence_open_shared 的说明）。
 *
 * 共享栅栏的这几个入口只走 KMT 传输：D3DKMTShareObjects /
 * D3DKMTOpenSyncObjectFromNtHandle2 / D3DKMTOpenSyncObjectNtHandleFromName 没有进
 * pan_wddm_xport.h（回调传输的 D3D 用户态驱动一侧没有对应的导出与打开调用，
 * 加进传输表要另接回调那一侧），回调传输（D3D 用户态驱动）下直接拒绝并写一行原因。
 *
 * 返回值：0 = 成功；-ENODEV = 设备丢失；-ENOMEM = 记账分配失败（建与打开两项）
 * -1 = 其它失败。失败一律在函数内写原因（哪一次调用、对象句柄、返回码），不像老
 * 原语那样只对 -1 写。
 * 导出得到 NT 句柄的所有权归调用方，用完自己 CloseHandle。
 */

/* 建可共享的 monitored fence（初值 initial_value，建好即能导出） */
int pan_wddm_fence_create_shared(struct pan_kmod_dev *dev,
                                 uint64_t initial_value,
                                 struct pan_wddm_fence *out);

/* 按 NT 句柄在本设备上打开共享栅栏（nt_handle 已在本进程有效）。
 * out 的 cpu_va 是打开时拿到的只读映射，读当前值不用进内核。
 * 先按 NoGPUAccess=1 打开（与本驱动的建法一致，不会有 GPU 地址）图形内核回
 * STATUS_INVALID_PARAMETER 时按 NoGPUAccess=0 再打开一次，成功时 out 的 gpu_va
 * 是对方建的 GPU 地址映射。两次都失败时写一行原因，含两次的返回码与标志 */
int pan_wddm_fence_open_shared(struct pan_kmod_dev *dev, void *nt_handle,
                               struct pan_wddm_fence *out);

/* 按名字打开共享栅栏：先 D3DKMTOpenSyncObjectNtHandleFromName 得到本进程的 NT
 * 句柄（dwDesiredAccess 取 GENERIC_ALL，名字按 UTF-16 逐字比较，不置
 * OBJ_CASE_INSENSITIVE），再按上一条的两种标志打开（成功与失败都关掉这次得到的
 * NT 句柄）。名字打不开时写原因，不再打开。只走 KMT 传输 */
int pan_wddm_fence_open_shared_by_name(struct pan_kmod_dev *dev,
                                       const wchar_t *name,
                                       struct pan_wddm_fence *out);

/* 把栅栏导出成 NT 句柄（要求建时带 Shared 与 NtSecuritySharing）。
 * security_attributes 是 SECURITY_ATTRIBUTES*（可为 NULL），name 是对象名
 * （可为 NULL，NULL 时导出匿名句柄），access 为 0 时取 GENERIC_ALL。名字与安全
 * 描述符都填进 D3DKMTShareObjects 必填的 OBJECT_ATTRIBUTES */
int pan_wddm_fence_export_nt_handle_ex(struct pan_kmod_dev *dev,
                                       const struct pan_wddm_fence *fence,
                                       const void *security_attributes,
                                       uint32_t access,
                                       const wchar_t *name,
                                       void **out_nt_handle);

/* 匿名、读写全权的导出（导出参数取默认值时的旧调用，行为不变） */
int pan_wddm_fence_export_nt_handle(struct pan_kmod_dev *dev,
                                    const struct pan_wddm_fence *fence,
                                    void **out_nt_handle);

/* 毁（尽力清理）并释放记账。返回 NTSTATUS 原值，见文件头注 */
int32_t pan_wddm_fence_destroy(struct pan_kmod_dev *dev,
                               const struct pan_wddm_fence *fence);

/* 该时间线已提交给内核的最大点：本驱动经 CPU 与 GPU 两个信号入口在进内核
 * 之前记在对象上的最大信号值（fence->queued_max），没记过或不记账 = 0。只读，
 * 不改任何状态；用于判"一个完成点是否已提交" */
uint64_t pan_wddm_fence_submitted_max(const struct pan_wddm_fence *fence);

/* CPU 信号一个对象到 value（单对象；多对象在上层逐个来）。
 * AllowFenceRewind 的条件、对看不到的排队值的重试与"已执行的值被倒回"后的补发
 * 见 pan_wddm_fence.c 本函数前的说明 */
int pan_wddm_fence_signal_from_cpu(struct pan_kmod_dev *dev,
                                   const struct pan_wddm_fence *fence,
                                   uint64_t value);

/*
 * CPU 等一组 (fence, value) 点到全部/任一满足或超时（vk_sync wait_many 的
 * 语义；单对象就是 fence_finish）。abs_timeout_ns 取 OS_TIMEOUT_INFINITE
 * （util/os_time.h）= 无限。快路径直读不进内核；等 0 的点恒满足；任一读点
 * 看到 TDR 饱和值即 -ENODEV（等 0 的点也一样报）。
 * rk3588gpu-win：超时点已过（含 0）时快路径判完不满足即回 -ETIMEDOUT，
 * 不进内核（bo_wait(…, 0) 由此变纯读）。
 */
int pan_wddm_fence_wait_from_cpu(struct pan_kmod_dev *dev, uint32_t count,
                                 const struct pan_wddm_fence *fences,
                                 const uint64_t *values, bool wait_any,
                                 uint64_t abs_timeout_ns);

/* GPU 等：一次等待带全部非 0 值对象（等 0 的点 no-op 跳过）。
 *
 * 系统打开硬件调度时排在 hcontext 的硬件队列上（组记录里的队列，VidSch 扣住
 * 该队列的后续提交直到满足）未打开时在上下文上，VidSch 扣住该上下文的后续
 * 提交。两条路径的进入条件见 pan_wddm_fence.c 的 fence_hwq_rec。返回值同上
 * 面的分类；队列上的失败在本函数内写一行带对象、队列与取值的日志。 */
int pan_wddm_fence_wait_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                                 uint32_t count,
                                 const struct pan_wddm_fence *fences,
                                 const uint64_t *values);

/* GPU 信号一个对象到 value（顺序纪律 = 先提交、后 signal）。
 * 打开时排在组的硬件队列上，未打开时在上下文上经
 * D3DKMTSignalSynchronizationObjectFromGpu2；两条路同一条规则：排信号时读到的
 * 当前值小于要发的值就带 AllowFenceRewind（系统按已排队的信号值核对，见
 * pan_wddm_fence.c 本函数前的说明），已到点的值与 TDR、超时恢复的饱和值不带。
 * 返回值与日志同上一函数 */
int pan_wddm_fence_signal_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                                   const struct pan_wddm_fence *fence,
                                   uint64_t value);

/* 同一提交里的多个 GPU 信号合并成一次 syscall：所有对象同一个 hcontext（组），
 * 硬件调度打开时先做一次 join 等待、再发一个带 ObjectCount=n 的信号包
 * （D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE，[SDK: shared/d3dkmthk.h]，ObjectCount/
 * ObjectHandleArray/FenceValueArray 就是数组；D3DDDICB_ 同名结构按 ObjectCount
 * 拷贝，KMT 传输原样交给该 API）；未打开时用 D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2
 * 一次带全部对象。返回值与日志同单对象路径（第一个失败的状态码换算结果）。
 * 同一次提交里同一对象出现两次时退回逐个发，语义与改动前相同。 */
int pan_wddm_fence_signal_many_from_gpu(struct pan_kmod_dev *dev,
                                        uint64_t hcontext, uint32_t count,
                                        const struct pan_wddm_fence *fences,
                                        const uint64_t *values);

/*
 * rk3588gpu-win：上下文时间线屏障 = 在 hcontext 上排一个软件信号包把 fence 推到
 * value（signal_from_gpu），再 CPU 等它到点（wait_from_cpu 单对象）。VidSch 按
 * 上下文顺序处理：此前已排进该上下文的等待——包括 D3D 运行时 / OS 为共享表面
 * 插的 GPU 等待（IddCx 交出的帧、keyed mutex 式的所有权交接）——满足之前，
 * 信号包不执行 ，所以等到点 = 那些等待都已满足。
 * 打开硬件调度时信号包排在组的硬件队列上，队列内的顺序同样让先排进的等待先
 * 满足；CPU 等待本身不变。
 * 用途：CPU 读写共享表面之前（d3d10umd 的 CopyResource 是 CPU 拷贝，绕开了
 * 上下文时间线）。fence 须专用于屏障、value 由调用方单调递增；
 * 返回码同 wait_from_cpu（信号失败时是 signal_from_gpu 的返回码，不再等）。
 */
int pan_wddm_fence_context_barrier(struct pan_kmod_dev *dev, uint64_t hcontext,
                                   const struct pan_wddm_fence *fence,
                                   uint64_t value, uint64_t abs_timeout_ns);

/* rk3588gpu-win （诊断）读到 completed 时离 point 还差几个点；已到点（含 TDR
 * 饱和值 UINT64_MAX）回 0，point 0（从未提交）也回 0 */
static inline uint64_t
pan_wddm_fence_points_behind(uint64_t point, uint64_t completed)
{
   return completed >= point ? 0 : point - completed;
}

/*
 * 失败行去重。每个调用点定义一份静态的 struct pan_wddm_fence_fail_site（零初始化），
 * 调用失败时用它问一次：该调用点第一次遇到这个状态码时回 true，调用方据此写完整的
 * 失败行；之后只计数，累计次数到 2 的幂时由本函数写一行"<call> failed again"。
 * 一个调用点最多分开记 PAN_WDDM_FENCE_FAIL_CODES 种状态码，更多的种类一律回 true。
 * 多线程可同时调用（原子操作）。
 */
#define PAN_WDDM_FENCE_FAIL_CODES 4

struct pan_wddm_fence_fail_site {
   uint64_t code[PAN_WDDM_FENCE_FAIL_CODES];    /* 0 = 空槽 */
   uint32_t count[PAN_WDDM_FENCE_FAIL_CODES];
};

bool pan_wddm_fence_fail_first(struct pan_wddm_fence_fail_site *site,
                               const char *call, int32_t nt);

/*
 * 旧式栅栏（D3DDDI_FENCE）的 GPU 等与信号。
 *
 * 导入的 D3D11 keyed mutex 带的同步对象是旧式栅栏：CPU 不能信号（开发板实测
 * D3DKMTSignalSynchronizationObjectFromCpu 回 0xC000000D），也没有 CPU 映射，
 * 所以值只能由调用方记住（取得时由 D3DKMT_ACQUIREKEYEDMUTEX2 交回）并原样
 * 传进来。两条调用都排在 hcontext 这个上下文上，结构里填 union 的标量
 * FenceValue，不填 MonitoredFenceValueArray——后者是监视栅栏的数组指针，对
 * 旧式栅栏会被当作值 [SDK: shared/d3dkmthk.h、5098-5108]。
 *
 * value 为 0 时等待直接返回 0（等 0 = 已满足，与上面 wait_from_gpu 同一口径）。
 * 系统打开了硬件调度（fence_hwq_rec 对该组非空）时不调内核：旧式栅栏排不进
 * 硬件队列，且没有依据说明上下文上的等待能挡住同组的硬件队列。此时写一行
 * 原因并返回 -1。
 *
 * 返回值的分类同 wait_from_gpu；内核返回非 0 时按 pan_wddm_fence_fail_first
 * 写一行（调用名、nt、hContext、对象句柄、FenceValue）。
 */
int pan_wddm_fence_wait_legacy_from_gpu(struct pan_kmod_dev *dev,
                                        uint64_t hcontext, uint32_t handle,
                                        uint64_t value);

int pan_wddm_fence_signal_legacy_from_gpu(struct pan_kmod_dev *dev,
                                         uint64_t hcontext, uint32_t handle,
                                         uint64_t value);

/*
 * 设备打开了硬件调度时返回 true。提交路径在 CPU 取得 keyed mutex 之前用它
 * 判定，判为打开时写原因拒绝——旧式栅栏排不进硬件队列。只读，不取锁。
 */
bool pan_wddm_fence_hw_sch_enabled(struct pan_kmod_dev *dev);

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM */
