/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 栅栏对象的对外接口（模块文档 rk3588gpu-win/docs/d3d12/queues/fences/）。
 *
 * 栅栏由 D3D12 运行时自己建、自己用：GPU 侧的信号与等待由运行时在队列的上下文上
 * 发出，CPU 等待与时钟校准也由运行时经内核完成。驱动只保存运行时给的两个 GPU 地址
 * 与标志，并在队列上校验信号与等待的句柄；不建内核对象，也不改
 * D3D12DDIARG_FENCE_OPERATION 的 PhysicalAdapterMask（模块文档 fences/design.md）。
 *
 * 本文件声明三个设备核心表项（pfnCalcPrivateFenceSize、pfnCreateFence 与
 * pfnDestroyFence）与命令队列表的两项（pfnSignalFence 与 pfnWaitForFence）。栅栏
 * 对象就地构造在运行时给的私有内存（D3D12DDI_HFENCE 的 pDrvPrivate）里，本模块不
 * 另行分配。
 *
 * 建栅栏只校验与保存：FenceCount 须为 1（本驱动只有一个节点），Flags 只收 NONE 与
 * BOTTOM_OF_PIPE。信号与等待校验队列与栅栏句柄，每台设备第一次调用写出收到的值。
 *
 * 文档：D12-QUE-FENCE
 */

#ifndef D3D12_FENCE_H
#define D3D12_FENCE_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 栅栏对象：字段在 d3d12_fence.c，本文件只声明它的标记名。 */
struct d3d12_fence;

/* 栅栏对象的私有内存字节数。pfnCalcPrivateFenceSize 返回它：对象大小只取决于本
 * 模块的结构，与栅栏描述无关。 */
SIZE_T
d3d12_fence_private_size(void);

/* pfnCalcPrivateFenceSize。pArgs 为空时写一行原因并返回 0；否则返回
 * d3d12_fence_private_size()。参数是否可用由随后的 pfnCreateFence 判定，返回值
 * 装不下错误码。 */
SIZE_T APIENTRY
d3d12_fence_calc_private_size(D3D12DDI_HDEVICE hDevice,
                              const D3D12DDIARG_CREATE_FENCE *pArgs);

/* pfnCreateFence。hFence.pDrvPrivate 是运行时给的私有内存。FenceCount 须为 1，
 * Fences 非空，Flags 只收 NONE 与 BOTTOM_OF_PIPE；其它取值写原因、回
 * E_INVALIDARG。成功时把栅栏对象就地构造在私有内存里、同步对象计数加一，并写一行
 * 建成行。 */
HRESULT APIENTRY
d3d12_fence_create(D3D12DDI_HDEVICE hDevice, D3D12DDI_HFENCE hFence,
                   const D3D12DDIARG_CREATE_FENCE *pArgs);

/* pfnDestroyFence。同步对象计数减一，写一行销毁行，清掉魔数。hFence 为空或对象
 * 没有建出时只写一行原因，不改计数。 */
void APIENTRY
d3d12_fence_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HFENCE hFence);

/* 命令队列表的 pfnSignalFence 与 pfnWaitForFence。校验队列与栅栏句柄，不改
 * PhysicalAdapterMask（它是输出，运行时按多 GPU 的情形填写）。每台设备第一次调用
 * 写一行收到的值；句柄不合格时写一行原因，操作不记录。 */
void APIENTRY
d3d12_fence_signal(D3D12DDI_HCOMMANDQUEUE hQueue,
                   D3D12DDIARG_FENCE_OPERATION *pOperation);

void APIENTRY
d3d12_fence_wait(D3D12DDI_HCOMMANDQUEUE hQueue,
                 D3D12DDIARG_FENCE_OPERATION *pOperation);

/* 栅栏对象是否已经建出（成功返回过 S_OK）。空指针返回 false。 */
bool
d3d12_fence_is_created(const struct d3d12_fence *fence);

/* 建栅栏时收下的两个 GPU 地址与标志；没有建出时分别返回 0 与 0。 */
D3D12DDI_GPU_VIRTUAL_ADDRESS
d3d12_fence_value_address(const struct d3d12_fence *fence);

D3D12DDI_GPU_VIRTUAL_ADDRESS
d3d12_fence_monitored_address(const struct d3d12_fence *fence);

D3D12DDI_FENCE_FLAGS
d3d12_fence_flags(const struct d3d12_fence *fence);

/* 只供单测：清空"每台设备第一次信号与等待"的记录，使下一个用例重新写那一行。驱动
 * 代码不调用本函数。 */
void
d3d12_fence_reset_log_for_test(void);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_FENCE_H */
