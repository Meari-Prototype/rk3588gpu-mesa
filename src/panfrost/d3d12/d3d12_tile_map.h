/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 块映射（模块文档 rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）：保留资源的映射表、
 * pfnUpdateTileMappings 与 pfnCopyTileMappings 的实现、"把映射表改成给定的目标表"
 * 这一段两个队列入口共用的过程，以及拆堆时让映射表与页表不再指向该堆的过程
 * （d3d12_tile_map_heap_destroy）。
 *
 * 映射表每块一项（struct d3d12_reserved_mapping，存放在保留资源的状态里）：堆与
 * 堆内块号，或 NULL。页表更新经后端表的 sparse_bind 交给 PanVK 的稀疏绑定，绑定
 * 的内存是堆的 PanVK 内存对象加 64 KiB × 堆内块号，NULL 块绑回本资源的零页。
 *
 * 一次入口调用分两段：
 *
 * 1. 入口自己的解析与校验：pfnUpdateTileMappings 按 d3d12_tile_rules.h 把区域与
 *    范围解析成块级结果，核对堆，得到"调用后的目标表"；pfnCopyTileMappings 由源
 *    资源的表得到目标表。任一项不合格时写原因（队列、资源、区域或范围下标、字段与
 *    取值），不改任何状态，也不经 pfnSetErrorCb 报告。
 * 2. d3d12_tile_map_apply：打包段整体检查 → 与调用前的表逐块比较 → 只对变化的块
 *    生成绑定 → 在本队列的提交锁内先执行设备上待做的按映射表整份绑定，再把
 *    这一批排在本队列最后一个信号点之后 → 成功后写表、记完成点、调两个挂点；失败
 *    时表不变，按设备移除的现行口径报告。
 *
 * 文档：D12-TILE-MAP
 */

#ifndef D3D12_TILE_MAP_H
#define D3D12_TILE_MAP_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;
struct d3d12_heap;
struct d3d12_queue;
struct d3d12_resource;
struct d3d12_reserved_mapping;

/* pfnUpdateTileMappings 的实现。队列表下标 3 的入口（d3d12_queue_area.c）写完
 * 入参行之后调用本函数，参数原样转交，原型与 PFND3D12DDI_UPDATETILEMAPPINGS 相同
 * （d3d12umddi.h）。区域起点、区域大小、范围标志与范围块数四个数组为空时按 API
 * 的缺省规则解析（d3d12_tile_resolve_region 与 d3d12_tile_plan_update），运行时
 * 在 DDI 上交空指针还是填好的值都能收下。 */
void
d3d12_tile_map_update(D3D12DDI_HCOMMANDQUEUE hCommandQueue,
                      D3D12DDI_HRESOURCE hResource,
                      UINT NumTiledResourceRegions,
                      const D3D12DDI_TILED_RESOURCE_COORDINATE *pResourceRegionStartCoords,
                      const D3D12DDI_TILE_REGION_SIZE *pResourceRegionSizes,
                      D3D12DDI_HHEAP hHeap, UINT NumRanges,
                      const D3D12DDI_TILE_RANGE_FLAGS *pRangeFlags,
                      const UINT *pHeapStartOffsets,
                      const UINT *pRangeTileCounts,
                      D3D12DDI_TILE_MAPPING_FLAGS Flags);

/* 把保留资源 resource 的映射表改成 after（调用后的目标表，tile_count 项，须等于
 * 资源的块数）。两个块映射队列入口共用：
 *
 * - 打包段整体检查按 after 做：每切片的打包块要么全映射、要么全 NULL。
 * - after 与调用前的表逐块比较，只对变化的块生成绑定（映到堆的块绑堆的内存对象
 *   与 64 KiB × 堆内块号，NULL 块绑零页的内存对象与 d3d12_reserved_zero_page 交回
 *   的偏移），按块号次序放进一批。
 * - 在 queue 的提交锁内：先执行设备上待做的按映射表整份绑定
 *   （d3d12_queue_run_reserved_pending_locked），再以本队列最后一个信号点为同步点
 *   交这一批，完成点写回队列。flags 的 NO_HAZARD 不改变这一次序（理由见实现）。
 *   页表更新只排队，本函数不在 CPU 上等完成点；次序由后端在本队列上下文上发的
 *   GPU 等待保证。后端失败而交回非 0 的完成点（已排出一部分）时同样先写回队列，
 *   绑回以写回之后的最后一个点为同步点。
 * - 成功：在 reserved_lock 内写表、同步加减各堆的反向计数（d3d12_heap_tiles_add /
 *   _remove，按表里当时的旧值）并记下（队列，完成点），再调驻留表挂点，返回 S_OK。
 *   反向计数的记录项在绑定之前按这一批涉及的不同堆数备好，锁内不分配。没有
 *   变化的块时不调后端，也返回 S_OK。
 * - after 的堆没有建出、打包段不完整、块数不符、队列是视频上下文组的队列：写原因，
 *   不改状态、不报告，返回 E_INVALIDARG。
 * - 零页绑定或这一批的绑定失败：表不变。内存不足时把已交出的块按调用前的表绑回。
 *   已排出部分与绑回的完成点取较大的一个经 d3d12_reserved_note_bind 记下（销毁
 *   资源时等它）。绑回成功时经 pfnSetErrorCb 报 E_OUTOFMEMORY、设备不移除；其余失败与绑回失败置设备移除并报一次
 *   D3DDDIERR_DEVICEREMOVED（d3d12_removed_submit_report）。原因行写资源、块数、
 *   第一块的块号与堆、队列、同步点与返回码；失败的阶段（零页绑定、后端缺入口、
 *   这一批）与结果（已绑回、绑回失败、设备移除）的每种组合只写一次。
 *   回后端的返回码。
 *
 * entry 是写进原因行与绑定批 what 字段的入口名。调用方不持 queue 的提交锁与设备的
 * reserved_lock。 */
HRESULT
d3d12_tile_map_apply(struct d3d12_queue *queue, struct d3d12_resource *resource,
                     const struct d3d12_reserved_mapping *after,
                     uint32_t tile_count, D3D12DDI_TILE_MAPPING_FLAGS flags,
                     const char *entry);

/* pfnCopyTileMappings 的实现。队列表下标 4 的入口（d3d12_queue_area.c）写完入参
 * 行之后调用本函数，参数原样转交，原型与 PFND3D12DDI_COPYTILEMAPPINGS 相同
 * （d3d12umddi.h）。
 *
 * 源与目的各按自己的块号空间把同一个区域大小展开成块号（d3d12_tile_expand_region，
 * 两边块数相同）；先在锁内拷出源表，再按块逐一写进目的表的副本，所以源与目的是
 * 同一资源、区域重叠时，结果等同"源先存到临时再写到目的"（API 文档的规则）。拷来
 * 的映射里出现的每个堆都要允许目的资源的类别。之后经 d3d12_tile_map_apply 与
 * UpdateTileMappings 同样差分、绑定与排序，打包段整体检查按目的表；源资源不改。
 * 三个指针参数在 API 上都是必填的，为空时写原因拒绝。 */
void
d3d12_tile_map_copy(D3D12DDI_HCOMMANDQUEUE hCommandQueue,
                    D3D12DDI_HRESOURCE hDstResource,
                    const D3D12DDI_TILED_RESOURCE_COORDINATE *pDstRegionStartCoord,
                    D3D12DDI_HRESOURCE hSrcResource,
                    const D3D12DDI_TILED_RESOURCE_COORDINATE *pSrcRegionStartCoord,
                    const D3D12DDI_TILE_REGION_SIZE *pRegionSize,
                    D3D12DDI_TILE_MAPPING_FLAGS Flags);

/* 拆堆（pfnDestroyHeapAndResource 的堆分支）时、放内存之前调用，堆的
 * mapped_tiles 不为 0 时才需要。先在 reserved_lock 内把各资源映射表里指向本堆的
 * 块改成 NULL（计数随之清 0），再处理页表：
 *
 * - 设备上有 3D、计算或复制队列时借一条（d3d12_queue_borrow_any），在它的提交锁
 *   内先执行待做的整份绑定，再以它最后一个信号点为同步点把这些块绑回各自的零页，
 *   完成点写回队列与资源。绑回只排队，不在 CPU 上等完成（排队中的页表更新引用的
 *   内存由系统留在驻留要求里，依据见实现）。
 * - 没有这类队列、或某个资源绑回失败时：这些资源挂上待做链表，下一个队列入口按
 *   映射表整份重绑（NULL 块指回零页）。
 *
 * 两种情况下调用方随后都仍然放内存：运行时的堆资源句柄只在本入口内有效，内存
 * 不能留到之后再放。写一行原因（堆、资源数、块数、走的是哪一种），说明应用在映射
 * 仍存在时拆了堆。调用方不持任何前端锁。 */
void
d3d12_tile_map_heap_destroy(struct d3d12_device *dev, struct d3d12_heap *heap);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_TILE_MAP_H */
