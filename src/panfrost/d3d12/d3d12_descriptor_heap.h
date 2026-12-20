/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 描述符堆对象（模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/）。
 *
 * 六个设备核心表项在这里声明：pfnCalcPrivateDescriptorHeapSize 报告私有内存
 * 的字节数，pfnCreateDescriptorHeap 把对象就地构造在运行时给的私有内存里，
 * pfnDestroyDescriptorHeap 先拆外部描述符集，再解除着色器可见堆的映射并销毁
 * 内嵌堆，另外三项回答
 * 增量与两种句柄的起点。按区填表在 d3d12_descriptor_area.c，先装这六项。
 *
 * 对象对外不透明。其他模块经本文件的查询与 d3d12_descriptor_write 访问记录，
 * 不读对象的字段。查询只接受成功的 pfnCreateDescriptorHeap 传出的句柄。
 *
 * 私有内存的对象头之后是 N 条 64 字节的记录，再之后是 N 条 16 字节的视图
 * 参数。视图参数只在 CPU 侧使用，经 d3d12_descriptor_view_write 写、经
 * d3d12_descriptor_view_read 与 d3d12_descriptor_view_from_cpu_handle 读。
 *
 * 着色器可见的 CBV/SRV/UAV 堆与采样器堆各内嵌一块 D12-MEM 的堆。CPU 侧堆、
 * RTV 与 DSV 没有这块堆，GPU 起点为 0。
 *
 * 文档：D12-BIND-DHEAP
 */

#ifndef D3D12_DESCRIPTOR_HEAP_H
#define D3D12_DESCRIPTOR_HEAP_H

#include "d3d12_adapter.h"
#include "d3d12_descriptor_heap_rules.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 一次写入的字节数：硬件描述符 32 字节加辅助数组前 24 字节。记录的 56～63
 * 字节是所属堆的地址，写入不改那 8 字节。 */
#define D3D12_DESCRIPTOR_WRITE_BYTES 56u

struct d3d12_descriptor_heap;
struct d3d12_heap;

SIZE_T APIENTRY
d3d12_descriptor_heap_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc);

HRESULT APIENTRY
d3d12_descriptor_heap_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
   D3D12DDI_HDESCRIPTORHEAP hHeap);

void APIENTRY
d3d12_descriptor_heap_destroy(D3D12DDI_HDEVICE hDevice,
                              D3D12DDI_HDESCRIPTORHEAP hHeap);

UINT APIENTRY
d3d12_descriptor_heap_size_in_bytes(D3D12DDI_HDEVICE hDevice,
                                    D3D12DDI_DESCRIPTOR_HEAP_TYPE type);

D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY
d3d12_descriptor_heap_cpu_start(D3D12DDI_HDEVICE hDevice,
                                D3D12DDI_HDESCRIPTORHEAP hHeap);

D3D12DDI_GPU_DESCRIPTOR_HANDLE APIENTRY
d3d12_descriptor_heap_gpu_start(D3D12DDI_HDEVICE hDevice,
                                D3D12DDI_HDESCRIPTORHEAP hHeap);

/* 堆已经建出时返回真。空指针与没有建出的对象返回假。 */
bool
d3d12_descriptor_heap_is_created(const struct d3d12_descriptor_heap *heap);

D3D12DDI_DESCRIPTOR_HEAP_TYPE
d3d12_descriptor_heap_type(const struct d3d12_descriptor_heap *heap);

uint32_t
d3d12_descriptor_heap_count(const struct d3d12_descriptor_heap *heap);

/* 带着色器可见标志时返回真。CPU 侧堆、空指针与没有建出的对象返回假。 */
bool
d3d12_descriptor_heap_shader_visible(const struct d3d12_descriptor_heap *heap);

/* 内嵌的 D12-MEM 堆。CPU 侧堆与没有建出的对象返回 NULL。 */
const struct d3d12_heap *
d3d12_descriptor_heap_embedded(const struct d3d12_descriptor_heap *heap);

/* 由 CPU 句柄与期望类型找所属堆与下标。读记录 56～63 字节的堆地址，再核标记、
 * 类型，以及句柄在该堆记录区内且与记录起点相差 64 的整数倍。找不到时返回
 * NULL，不写 index，也不写日志：调用方写原因。 */
struct d3d12_descriptor_heap *
d3d12_descriptor_heap_from_cpu_handle(D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
                                      D3D12DDI_DESCRIPTOR_HEAP_TYPE expect_type,
                                      uint32_t *index);

/* GPU 句柄换成下标。GPU 句柄是 (堆序号 << 32) | (下标 × 64)，不是堆内存的地址：
 * 高 32 位是建堆时从设备取的序号，低 32 位是下标乘 64。句柄的高 32 位不是本堆的
 * 序号、低 32 位不是 64 的整数倍，或换算出的下标不小于个数时返回假。CPU 侧堆
 * 没有序号，任何 GPU 句柄都返回假。 */
bool
d3d12_descriptor_heap_gpu_index(const struct d3d12_descriptor_heap *heap,
                                D3D12DDI_GPU_DESCRIPTOR_HANDLE handle,
                                uint32_t *index);

/* 写记录的 0～55 字节。payload 指向 D3D12_DESCRIPTOR_WRITE_BYTES 字节。
 * 着色器可见堆随后把硬件描述符写到 GPU 第 index 个 32 字节；CBV/SRV/UAV 堆
 * 再把辅助 24 字节与 8 个 0 写到辅助数组第 index 个 32 字节。每次写满 32
 * 字节，不读 GPU 一侧的写合并内存。不加锁。失败时写原因并返回假。 */
bool
d3d12_descriptor_write(struct d3d12_descriptor_heap *heap, uint32_t index,
                       const void *payload);

/* 写记录的视图参数（16 字节，在记录区之后）。view 为空时写成空视图，六项全
 * 为 0。写入描述符之后单独调用：空描述符也要把视图参数清零。不加锁。失败时
 * 写原因并返回假。 */
bool
d3d12_descriptor_view_write(struct d3d12_descriptor_heap *heap, uint32_t index,
                            const struct d3d12_descriptor_view *view);

/* 读出第 index 条的视图参数。堆没建出、下标越界或 out 为空时返回假，out 写成
 * 空视图。不写日志：调用方写原因。 */
bool
d3d12_descriptor_view_read(const struct d3d12_descriptor_heap *heap,
                           uint32_t index, struct d3d12_descriptor_view *out);

/* 由 CPU 句柄找堆、下标与视图参数。堆的类型须与 expect_type 相同。任一步不
 * 成立时返回空，index 与 view 都不写。不写日志：调用方写原因。 */
struct d3d12_descriptor_heap *
d3d12_descriptor_view_from_cpu_handle(D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
                                      D3D12DDI_DESCRIPTOR_HEAP_TYPE expect_type,
                                      uint32_t *index,
                                      struct d3d12_descriptor_view *view);

/* GPU 上两个数组与尾部描述符。第二段在 CBV/SRV/UAV 堆是辅助数组，在采样器堆
 * 是保留区。尾部只在 CBV/SRV/UAV 堆存在，是辅助数组的 SSBO 描述符。CPU 侧堆
 * 与没有这一段时，指针返回 NULL，地址返回 0。 */
void *
d3d12_descriptor_heap_hw_cpu(const struct d3d12_descriptor_heap *heap);

uint64_t
d3d12_descriptor_heap_hw_gpu(const struct d3d12_descriptor_heap *heap);

void *
d3d12_descriptor_heap_second_cpu(const struct d3d12_descriptor_heap *heap);

uint64_t
d3d12_descriptor_heap_second_gpu(const struct d3d12_descriptor_heap *heap);

void *
d3d12_descriptor_heap_tail_cpu(const struct d3d12_descriptor_heap *heap);

uint64_t
d3d12_descriptor_heap_tail_gpu(const struct d3d12_descriptor_heap *heap);

/* 按套号交出外部描述符集。out[0]、out[1]、out[2] 分别是第 0、1、2 套。
 * 没有建立的套是空指针。out 为空时写原因，不写指针。堆还没建出时三个指针
 * 都写成空。 */
void
d3d12_descriptor_heap_sets(const struct d3d12_descriptor_heap *heap,
                           void *out[3]);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DESCRIPTOR_HEAP_H */
