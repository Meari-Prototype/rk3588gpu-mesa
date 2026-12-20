/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-MEM-GVA
 */

/*
 * 地址查找表的对外接口（模块文档 rk3588gpu-win/docs/d3d12/memory/gpu-va/ 的"查找表"
 * 一节，命令一侧的用法见 rk3588gpu-win/docs/d3d12/commands/buffer-copy/）。
 *
 * 立即写入（WriteBufferImmediate，命令列表表下标 56）与输入装配的顶点、索引
 * 视图只给 GPU 地址：要写出 VkBuffer 与其中的偏移，需要一张"GPU 地址区间 →
 * VkBuffer"的设备级查找表。表有两类条目，生命周期规则相同：
 * - 放缓冲的堆：堆建成时登记堆的地址区间与覆盖整个堆的 VkBuffer（d3d12_heap.c），
 *   堆拆除时注销；放置在堆里的缓冲不另登记。
 * - 保留缓冲：建立时登记 [地址, 地址 + 资源大小) 与它的稀疏 VkBuffer，并带上保留
 *   资源本身（d3d12_reserved.c），销毁稀疏缓冲之前注销。资源大小是块数乘 64 KiB，
 *   不是描述里的 Width：保留缓冲按 64 KiB 块划分，末块整块属于该资源，与堆条目
 *   按整个堆的大小登记是同一口径。保留纹理没有 GPU 地址，不登记。
 * 查找一侧不区分两类；写入口用 d3d12_va_map_lookup_reserved 取出"所属保留资源"，
 * 为层级 2 的零页清零记下写记录。运行时可能从多个线程建删堆与资源，同时命令列表
 * 在别的线程录制，因此表用一把读写锁保护：查找取共享锁，登记与注销取排他锁。
 *
 * 区间用有序结构（util/rb_tree.h 的红黑树）按起始地址排序存放。堆与保留缓冲的
 * GPU 地址都来自逻辑设备的地址分配器，区间互不相交，条目不重叠。查找取"起始不
 * 大于目的地址的最后一个区间"，判一次是否含目的地址。表不拥有 VkBuffer：条目里
 * 的缓冲句柄是 PanVK 的 VkBuffer，前端只存与传。
 */

#ifndef D3D12_VA_MAP_H
#define D3D12_VA_MAP_H

#include "d3d12_adapter.h"

#include "util/rb_tree.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 地址查找表。设备对象内嵌一份（struct d3d12_device 的 va_map 成员），建设备
 * 时初始化、拆设备时销毁。SRWLOCK 的零值就是初始化值，rb_tree 同样只有一个
 * 空指针；但两张表都经 d3d12_va_map_init 显式置初值，不依赖零值。 */
struct d3d12_va_map {
   struct rb_tree tree;
   SRWLOCK lock;
};

/* 建设备时初始化：清空树与锁。 */
void
d3d12_va_map_init(struct d3d12_va_map *map);

/* 拆设备时销毁：释放表里残留的条目并写一行（非 0 表示有堆没按正常路径注销，
 * 行里写出条数）。 */
void
d3d12_va_map_destroy(struct d3d12_va_map *map);

/* 一个登记的区间。字段在 d3d12_va_map.c，登记交回它的指针，注销时交还。 */
struct d3d12_va_map_entry;

struct d3d12_resource;

/* 放缓冲的堆建成时登记堆的地址区间 [address, address + size) 与覆盖整个堆的
 * 后端缓冲句柄。区间与已登记的区间不相交（调用方的地址来自地址分配器）。交回
 * 条目的指针，由堆对象存着；条目内存分配失败时写一行原因并交回 NULL。 */
struct d3d12_va_map_entry *
d3d12_va_map_register(struct d3d12_va_map *map, uint64_t address,
                      uint64_t size, void *buffer);

/* 保留缓冲建成时登记它的地址区间 [address, address + size)、稀疏缓冲句柄与保留
 * 资源本身（resource 非空）。其余与 d3d12_va_map_register 相同：区间与已登记的
 * 区间不相交，失败时写一行原因并交回 NULL。表不拥有 resource，只存与交出；它的
 * 生存期由保留资源模块保证（销毁稀疏缓冲之前注销）。 */
struct d3d12_va_map_entry *
d3d12_va_map_register_reserved(struct d3d12_va_map *map, uint64_t address,
                               uint64_t size, void *buffer,
                               const struct d3d12_resource *resource);

/* 堆拆除或保留缓冲销毁时、销毁它的 VkBuffer 之前注销登记交回的条目。entry 为
 * NULL（登记没有成功）时不动作。 */
void
d3d12_va_map_unregister(struct d3d12_va_map *map,
                        struct d3d12_va_map_entry *entry);

/* 由 GPU 地址查所在条目的 VkBuffer：目的地址落在某个登记的区间内时回真，
 * *out_buffer 交出该条目的后端缓冲句柄（堆的 VkBuffer 或保留缓冲的稀疏 VkBuffer）、
 * *out_offset 交出缓冲里的偏移（地址减条目的起始地址）、*out_size 交出条目的大小
 * （堆的大小或保留缓冲的资源大小，即块数乘 64 KiB），*out_size - *out_offset 即
 * 从这一地址到条目末尾的字节数。
 * 地址落在区间外或表为空时回假。表在查找期间取共享锁，树的结构不变；map 不加
 * const 是树接口的形参没有 const（rb_tree.h）。 */
bool
d3d12_va_map_lookup(struct d3d12_va_map *map, uint64_t address,
                    void **out_buffer, uint64_t *out_offset, uint64_t *out_size);

/* 与 d3d12_va_map_lookup 相同，另经 *out_reserved 交出条目所属的保留资源：命中
 * 保留缓冲时是该资源，命中堆时是 NULL；不命中时 *out_reserved 写 NULL。写入口用
 * 它判断要不要记保留资源的写记录（d3d12_cmd_list_track_reserved_write）。 */
bool
d3d12_va_map_lookup_reserved(struct d3d12_va_map *map, uint64_t address,
                             void **out_buffer, uint64_t *out_offset,
                             uint64_t *out_size,
                             const struct d3d12_resource **out_reserved);

/* 表里的条目数（只读，供单测核对登记与注销配平）。 */
unsigned
d3d12_va_map_entry_count(struct d3d12_va_map *map);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VA_MAP_H */
