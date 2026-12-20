/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 翻页呈现的对外接口（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）。
 *
 * 本文件声明呈现区装上的三项：命令列表表的 pfnPresent（下标 19）与 pfnBlt
 * （下标 18）、设备核心表的 pfnGetPresentPrivateDriverDataSize（下标 81）。
 * pfnPresent 把源与目的资源所在
 * 堆的分配句柄、命令队列的运行时上下文与硬件队列交给运行时，由运行时的呈现回调
 * 交给 dxgkrnl；本驱动不录 GPU 命令、不读呈现用的私有数据。取值的判定在纯函数头
 * d3d12_present_rules.h，本文件只做解引用、日志与填出参。
 *
 * 两个入口的返回值：pfnPresent 没有返回值，拒绝经 pfnSetCommandListErrorCb 报给
 * 运行时；pfnGetPresentPrivateDriverDataSize 返回 0，内核的翻页呈现不读私有数据。
 *
 * 文档：D12-PRES-FLIP
 */

#ifndef D3D12_PRESENT_H
#define D3D12_PRESENT_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* pfnPresent（命令列表表下标 19，0051 版的三个出参）。经录制入口的公共解析核对
 * 命令列表（Bundle 与已关闭的列表由它写原因），把命令队列句柄解引用成队列对象；
 * 三个出参每次先清零，可空的两个为空时不写。
 *
 * 源面按类型核对：可显示资源按句柄非空、对象建出、是可显示资源与子资源 0 检查；
 * Blt 呈现的源不是可显示资源时按二维纹理、内核认的暂存格式与子资源范围三条检查，
 * 通过后拷进中转资源。目的面在 hDstResource 非空时按同样四条核对。不满足时写原因
 * （对象、字段与取值）、经命令列表的错误回调把 E_INVALIDARG 报给运行时，三个出参
 * 保持零值。队列没有建出、队列的两个呈现句柄取不到时同样拒绝。
 *
 * 收下时：Blt 呈现的源不是可显示资源时拷进中转资源并录屏障与拷贝
 * （AddedGpuWork 为真），翻页呈现不录命令（AddedGpuWork 为假）；源与目的各写各
 * 资源所在堆的分配句柄（源经中转时写中转资源的；目的只在 hDstResource 非空时写），
 * BackBufferMultiplicity 为 1，同步间隔不覆盖；hContext 写队列的运行时上下文、
 * BroadcastContextCount 为 0；队列有硬件队列时 BroadcastQueueCount 写 1、
 * hHwQueues[0] 写它，否则为 0。
 *
 * 同步间隔与撕裂标志只核取值、不改写：间隔 0～5 收下，表外值原样留给运行时与内核
 * （不覆盖同步间隔）并写一行原因；Flags.AllowTearing 与 IMMEDIATE_ALLOW_TEARING 不一致时写一行。
 *
 * 日志：前 8 次呈现与参数变化时写全参数行，之后每 600 次写一行计数；详细开关下
 * 每次都写。脏矩形、OptimizeForComposition 与每一位标志只进详细行。 */
void APIENTRY
d3d12_present_present(D3D12DDI_HCOMMANDLIST hCommandList,
                      D3D12DDI_HCOMMANDQUEUE hCommandQueue,
                      const D3D12DDIARG_PRESENT_0001 *pArgs,
                      D3D12DDI_PRESENT_0051 *out_present,
                      D3D12DDI_PRESENT_CONTEXTS_0051 *out_contexts,
                      D3D12DDI_PRESENT_HWQUEUES_0051 *out_hwqueues);

/* pfnBlt（命令列表表下标 18，PFND3D12DDI_BLT）。经录制入口的公共解析核对命令
 * 列表（Bundle 与已关闭的列表由它写原因；它往命令缓冲写命令，开着的渲染通道
 * 在录制之前结束）；两端资源各核一次（建出的纹理、有后端图像），两端格式在
 * 图像布局下的特性位经后端表的 format_features 查出。路径与矩形由
 * d3d12_present_rules.h 的 d3d12_present_blt_plan_make 判定：同尺寸同格式按纹理
 * 拷贝（cmd_copy_image）、尺寸或格式不同按 blit（cmd_blit_image）、源多采样按
 * 解析（cmd_resolve_image），各经后端表录进命令缓冲。没有返回值：拒绝（参数为
 * 空、资源不对、规则拒绝）写一行原因并经命令列表的错误回调把 E_INVALIDARG 报
 * 给运行时；后端缺失报 E_FAIL，后端失败报后端的 HRESULT。 */
void APIENTRY
d3d12_present_blt(D3D12DDI_HCOMMANDLIST hCommandList,
                  const D3D12DDIARG_BLT *pArgs);

/* pfnGetPresentPrivateDriverDataSize（设备核心表下标 81）：返回 0。内核的翻页呈现
 * 不读呈现用的私有数据，驱动也就不索取（模块文档 rk3588gpu-win/docs/display/present/flip-present/）。
 * 入参的标志与面数写一行日志。pArgs 为空时照样返回 0 并写一行原因。 */
UINT APIENTRY
d3d12_present_private_data_size(D3D12DDI_HDEVICE hDevice,
                                const D3D12DDIARG_PRESENT_0001 *pArgs);

struct d3d12_device;
struct d3d12_queue;
struct d3d12_resource;

/* Blt 呈现的中转资源（d3d12_present_staging.c，模块文档
 * rk3588gpu-win/docs/d3d12/present/flip-present/ 的"Blt 呈现"）：每条命令队列一张表，按（格式、
 * 宽、高）缓存至多 D3D12_PRESENT_STAGING_SLOTS 份线性二维纹理。源不是可显示资源时
 * pfnPresent 把源拷进其中一份，再把它的分配交给运行时。
 *
 * d3d12_present_staging_acquire 取这一帧用的中转资源：先释放已换下、且换下时记的
 * 提交点已完成的旧资源；表里有格式与宽高都相同的一份就复用，没有时建一份，表满时
 * 把最久没用的一份换下（记下队列的下一个提交点）。建不成时返回它的 HRESULT（显存
 * 不足返回 E_OUTOFMEMORY），原因已写，*out 为空；表里已有的几份保持不变。调用方不
 * 持 present_kit_lock（本函数只在读写表时自己取）。
 *
 * d3d12_present_staging_release_queue 在拆队列时调用：gpu_may_read 为假（后端已等
 * 到最后一个提交点，或设备已移除）时释放这条队列的全部中转资源；为真（等待超时，
 * GPU 可能仍在读）时留下不放，写一行原因。 */
#define D3D12_PRESENT_STAGING_SLOTS 4u

HRESULT
d3d12_present_staging_acquire(struct d3d12_device *dev,
                              struct d3d12_queue *queue, unsigned format,
                              unsigned width, unsigned height,
                              struct d3d12_resource **out);

void
d3d12_present_staging_release_queue(struct d3d12_device *dev,
                                    struct d3d12_queue *queue,
                                    bool gpu_may_read);

/* Blt 呈现之前保证队列的上下文登记了拷贝模板（Escape 0xC41，经后端表的
 * present_blt_register；拷贝程序按设备懒建）。同一队列登记成功之后不再调后端。
 * 失败时回后端的 HRESULT 并写一次原因，下一帧再试；调用方仍然交出这一帧（内核对
 * 没有登记的上下文返回 STATUS_NOT_SUPPORTED，只丢这一帧）。调用方不持
 * present_kit_lock。 */
HRESULT
d3d12_present_blt_register(struct d3d12_device *dev, struct d3d12_queue *queue);

/* 单测用：中转资源建出与释放的累计次数，以及这条队列上在用与换下而尚未释放的
 * 个数。 */
struct d3d12_present_staging_counts {
   unsigned created;
   unsigned destroyed;
   unsigned retired;
   unsigned in_use;
};

void
d3d12_present_staging_counts_for_test(const struct d3d12_queue *queue,
                                      struct d3d12_present_staging_counts *out);

/* 单测用：清掉"上一次呈现的参数"（日志节奏的一项状态）。驱动代码不使用；
 * 计数器本身随 d3d12_log_reset_for_test 清零。 */
void
d3d12_present_reset_log_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_PRESENT_H */
