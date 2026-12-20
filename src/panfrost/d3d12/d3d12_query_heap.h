/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 查询堆对象的对外接口（模块文档 rk3588gpu-win/docs/d3d12/commands/timestamp-queries/、
 * rk3588gpu-win/docs/d3d12/queries-indirect/occlusion/ 与 pipeline-stats/）。
 *
 * 一个 D3D12 查询堆（D3D12DDI_HQUERYHEAP）在本驱动里收七类：
 *   - TIMESTAMP 与 COPY_QUEUE_TIMESTAMP：各对应内部逻辑设备上的一个
 *     VK_QUERY_TYPE_TIMESTAMP 查询池（PanVK 一侧的对象见 panvk_d3d12.h 的"命令"
 *     一节），另有一块 Count × 8 字节的内联缓冲，建法与遮挡堆相同（建堆时
 *     清零）。EndQuery 在查询池里写一个下标后随即把这一项复制进内联缓冲的
 *     第 index 项，解析只从内联缓冲复制，没有结束过的下标因此解析为 0（与
 *     Windows 上的驱动和 WARP 一致；规范写的是未定义行为）。vkd3d-proton 在首次
 *     提交时给每个下标写一次当时的时间戳，没有结束过的下标解析出那一时刻，本驱动
 *     不照它做。
 *   - OCCLUSION：不对应 Vulkan 查询池。堆背后是一块 Count × 8 字节的缓冲（驱动
 *     自己建的内部堆上的缓冲，建堆时映射一次、清零、解除映射），命令列表的遮挡
 *     查询按段录进命令池的虚拟查询池，关闭与解析之前经 Compute 着色器把各段的
 *     计数求和写进这块缓冲。
 *   - SO_STATISTICS：不对应 Vulkan 查询池。堆背后是一块 Count × 16 字节的缓冲，
 *     建法与遮挡堆相同（同一条内联堆的路径）；每项是
 *     D3D12DDI_QUERY_DATA_SO_STATISTICS 的两个 64 位值。查询按查对堆的流号分段
 *     录进命令池的虚拟查询池，汇集与解析照遮挡堆的做法。图形能力不报
 *     xfb_queries 时建立返回 E_NOTIMPL。
 *   - VIDEO_DECODE_STATISTICS：不对应 Vulkan 查询池。堆背后是一块 Count × 32 字节
 *     的缓冲，建法与遮挡堆相同；每项是
 *     D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022 的四个字段，CPU 一侧写这一
 *     项，解码列表的伴随段按 GPU 地址读它。
 *   - PIPELINE_STATISTICS 与 PIPELINE_STATISTICS1：各对应内部逻辑设备上的一个
 *     VK_QUERY_TYPE_PIPELINE_STATISTICS 查询池，统计位前 11 位全开。管线统计 1
 *     另建一个 VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT 的查询池（槽数相同），
 *     统计池在内部设备启用 meshShaderQueries 时计前 13 位（加任务、网格调用数两
 *     位）。网格图元一项在 Vulkan 里不是管线统计的一位，要用另一个池。
 *
 * 本文件声明三个设备核心表项的实现：pfnCalcPrivateQueryHeapSize、
 * pfnCreateQueryHeap（_0001）与 pfnDestroyQueryHeap（下标 68～70）。堆对象就地
 * 构造在运行时给的私有内存（句柄的 pDrvPrivate）里，本模块只另分配内联缓冲与
 * 视频解码统计缓冲的内部堆对象，以及时间戳堆的"已结束"位图。
 *
 * 堆不记七类未释放计数（销毁设备的未释放行格式不变）：建出与拆掉是否配对由
 * 单测按后端调用次数核对。命令列表一方的 EndQuery、BeginQuery 与
 * ResolveQueryData（命令列表表下标 20～22，实现见 d3d12_cmd_query.h）经文件
 * 末尾的只读查询取后端查询池、查询个数、建立类型与内联堆的缓冲，按不透明指针
 * 传回后端表或交给视图绑定，不解引用堆对象；查询堆的驻留、逐出、让出与收回
 * 按栅栏的做法跳过（背后是 kmod 的内部分配）。
 *
 * 文档：D12-CMD-TSQ
 */

#ifndef D3D12_QUERY_HEAP_H
#define D3D12_QUERY_HEAP_H

#include "d3d12_adapter.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_query_rules.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 堆对象：字段在 d3d12_query_heap.c，本文件只声明它的标记名。 */
struct d3d12_query_heap;

/* ---- 查询堆的三个设备核心表项 --------------------------------------------- */

/* 堆对象的私有内存字节数。对象大小只取决于本模块的结构，与堆描述无关。 */
SIZE_T
d3d12_query_heap_private_size(void);

/* pfnCalcPrivateQueryHeapSize。pArgs 为空时写一行原因并返回 0；否则返回
 * d3d12_query_heap_private_size()。Type、Count 与 NodeMask 是否可用由随后的
 * pfnCreateQueryHeap 判定，返回值装不下错误码。 */
SIZE_T APIENTRY
d3d12_query_heap_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *pArgs);

/* pfnCreateQueryHeap。hHeap.pDrvPrivate 是运行时给的私有内存。参数先按本头
 * 末尾的纯函数校验（Type 只收上面七类、Count 非 0、NodeMask 只收 0 与 1），
 * 通过后按类型建背后的对象：
 *
 *   - 时间戳两类：先在主机上分配"已结束"位图（每 32 个下标一个 LONG，全 0），
 *     再建一块 Count × 8 字节的内联缓冲（做法与遮挡堆相同：L0、写合并、单节点、
 *     建堆时清零），最后经后端表的 query_pool_create 建
 *     VK_QUERY_TYPE_TIMESTAMP 的查询池（kind 为 D3D12_QUERY_KIND_TIMESTAMP，
 *     统计位 0）。
 *   - 遮挡：建一块 Count × 8 字节的缓冲（内部堆的 CPU 页属性为写合并、放缓冲、
 *     单节点），映射一次、把 Count × 8 字节清零、解除映射，堆记下缓冲句柄、
 *     GPU 地址与承载它的内部堆。
 *   - 流输出统计：建一块 Count × 16 字节的缓冲，做法与遮挡堆相同（L0、写合并、
 *     单节点、建堆时清零）。图形能力 xfb_queries 为假（含读不到图形能力）时回
 *     E_NOTIMPL 并写原因，不建对象。
 *   - 视频解码统计：建一块 Count × 32 字节的缓冲，做法与遮挡堆相同（L0、写合并、
 *     单节点、建堆时清零），堆记下缓冲句柄、GPU 地址与承载它的内部堆。
 *   - 两类管线统计：经后端表建 VK_QUERY_TYPE_PIPELINE_STATISTICS 的查询池
 *     （kind 为 D3D12_QUERY_KIND_PIPELINE_STATISTICS，统计位
 *     D3D12_QUERY_STAT_ALL）。后端回失败（例如内部设备没有启用
 *     pipelineStatisticsQuery）时返回 E_NOTIMPL 并写原因。
 *   - 管线统计 1：在建统计池之前先经后端表建一个网格图元生成查询的池（kind 为
 *     D3D12_QUERY_KIND_MESH_PRIMITIVES_GENERATED，统计位 0）。建成时统计池计
 *     D3D12_QUERY_STAT_ALL_MESH_SHADER（13 位），无法创建（内部设备没有启用
 *     meshShaderQueries，网格图元查询也随之不可用）时统计池仍计
 *     D3D12_QUERY_STAT_ALL（11 位）、堆不记网格图元池，并写一次原因：三项按 0
 *     解析。网格图元池无法创建不算建堆失败，统计池无法创建照上一条处理。
 *
 * 成功时把堆对象就地构造在私有内存里（记下 Type 与 Count），并写一行建成行。
 * 校验失败按错误结构返回 E_INVALIDARG 或 E_NOTIMPL；后端缺失返回 E_FAIL；建缓冲、
 * 映射或建池失败返回它的 HRESULT（统计池失败折算成 E_NOTIMPL），失败路径按相反
 * 次序拆掉已建的对象。时间戳与统计两类堆建池失败时再调一次后端的
 * query_pool_destroy 收尾（后端对空池什么也不做），使后端的建与拆调用总是成对。
 * 堆不记七类未释放计数：建拆次数由单测按后端调用核对相等。 */
HRESULT APIENTRY
d3d12_query_heap_create(D3D12DDI_HDEVICE hDevice,
                        const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *pArgs,
                        D3D12DDI_HQUERYHEAP hHeap);

/* pfnDestroyQueryHeap。按类型拆背后的对象：三类内联堆（遮挡、流输出统计、视频
 * 解码统计）先拆缓冲、再拆内部堆、最后释放内部堆对象的内存；其余堆经后端表拆
 * PanVK 查询池（管线统计 1 的堆拆统计池与网格图元池），时间戳两类随后再拆内联
 * 缓冲、释放位图。写一行销毁行。hHeap 为空或对象没有建出时只写一行原因，不向后端
 * 转发。 */
void APIENTRY
d3d12_query_heap_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HQUERYHEAP hHeap);

/* ---- 查询（只读，供单测与命令一方使用） -------------------------------------- */

/* 堆对象是否已经建出（成功返回过 S_OK）。空指针返回 false。 */
bool
d3d12_query_heap_is_created(const struct d3d12_query_heap *heap);

/* 堆对象的后端查询池句柄（命令列表一方按不透明指针传回后端表，不解引用堆
 * 对象）。三类内联堆没有查询池，没有建出时同样返回 NULL。管线统计 1 的这个句柄
 * 是统计池；网格图元池由下一个函数取。 */
void *
d3d12_query_heap_backend_pool(const struct d3d12_query_heap *heap);

/* 管线统计 1 的网格图元生成查询池句柄（VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT
 * 的池，命令一方在开始、结束与解析时按不透明指针传回后端表）。不是管线统计 1
 * 的堆、内部设备没有启用 meshShaderQueries、以及没有建出时返回 NULL：这时网格图元
 * 一项按 0 解析。 */
void *
d3d12_query_heap_mesh_pool(const struct d3d12_query_heap *heap);

/* 堆对象的查询个数（建立时收下的 Count，命令一方按下标与区间越界用）。没有
 * 建出时返回 0。 */
uint32_t
d3d12_query_heap_query_count(const struct d3d12_query_heap *heap);

/* 堆的建立类型（建立时收下的 Type）。没有建出时回
 * (D3D12DDI_QUERY_HEAP_TYPE)-1，不是任何堆类型的取值。命令一方按它判断堆能收
 * 哪些查询类型（d3d12_query_rules.h 的 d3d12_query_type_matches_heap）。 */
D3D12DDI_QUERY_HEAP_TYPE
d3d12_query_heap_type(const struct d3d12_query_heap *heap);

/* 遮挡、流输出统计与两类时间戳堆的内联缓冲（VkBuffer 不透明句柄，经后端表与推
 * 常量交给汇集着色器、时间戳的结束与解析）。不是这四类堆时返回 NULL；视频解码统计
 * 堆的缓冲由下一组函数取。 */
void *
d3d12_query_heap_inline_buffer(const struct d3d12_query_heap *heap);

/* 内联缓冲的 GPU 地址。不是上面四类堆时返回 0。 */
uint64_t
d3d12_query_heap_inline_address(const struct d3d12_query_heap *heap);

/* 视频解码统计堆的缓冲（VkBuffer 不透明句柄，经后端表与推常量交给伴随段与
 * 解析）。不是视频解码统计堆时返回 NULL。 */
void *
d3d12_query_heap_video_decode_stats_buffer(const struct d3d12_query_heap *heap);

/* 视频解码统计堆缓冲的 GPU 地址。不是视频解码统计堆时返回 0。 */
uint64_t
d3d12_query_heap_video_decode_stats_address(const struct d3d12_query_heap *heap);

/* 视频解码统计堆缓冲的 CPU 映射（建堆时映射一次并一直保持到拆堆；每项 32 字节，
 * 第 index 项从 index * 32 起）。延后段的工作线程在 CPU 上写一项，伴随段与解析
 * 按 GPU 地址读它。不是视频解码统计堆时返回 NULL。 */
void *
d3d12_query_heap_video_decode_stats_cpu(const struct d3d12_query_heap *heap);

/* ---- 初始化的认领 ---------------------------------------------------------- */

/* 建池时不复位：查询池建成后每个下标处于 Vulkan 的"未初始化"状态，复制它违反
 * VUID-vkCmdCopyQueryPoolResults-None-09402。按 vkd3d-proton 的做法，两类管线
 * 统计堆在第一次被提交的列表引用时初始化：EndQuery 与 ResolveQueryData 录制时
 * 经 d3d12_query_heap_needs_init 判断要不要把堆记进列表；提交入口对列表记下的
 * 每个堆调 d3d12_query_heap_claim_init，认领到的堆由后端在本批最前面整池复位并
 * 按下标空开空关一次（模块文档 rk3588gpu-win/docs/d3d12/queries-indirect/pipeline-stats/）。
 * 管线统计 1 的堆带两个池进这份名单（统计池与网格图元池，后者没有建出时不带）：
 * 两个池的未开始过的下标都因此在第一次提交时写成可用的 0。
 *
 * 三类内联堆与两类时间戳堆不初始化，三个函数回假或什么也不做：内联堆没有查询池；
 * 时间戳堆的池只在 EndQuery 里复位、写入并复制出同一个下标，解析读建堆时已清零的
 * 内联缓冲（模块文档 rk3588gpu-win/docs/d3d12/commands/timestamp-queries/）。 */

/* 堆是否还没有被认领初始化。只读，不加锁：读到"还没有"而提交时已被认领，
 * 认领那一步回假即可。没有建出的堆与不需要初始化的堆返回 false。 */
bool
d3d12_query_heap_needs_init(const struct d3d12_query_heap *heap);

/* 认领堆的初始化：原子地把标志换成"已认领"。回真表示本次调用第一次认领到，
 * 调用方负责让这个堆在本批最前面初始化；回假表示已经被认领过（任一条队列）、
 * 堆没有建出或不需要初始化。 */
bool
d3d12_query_heap_claim_init(struct d3d12_query_heap *heap);

/* 撤回一次认领：原子地把标志换回"还没有"，之后的提交重新认领并初始化。只在这一批
 * 确实没有交到 GPU 时调用（后端返回 E_OUTOFMEMORY：Vulkan 规定提交回内存不足时不影响
 * 所引用的对象 [参考: ext-src/vulkan-docs/chapters/queries.adoc:1929-1931]，本批的
 * 初始化也没有执行）；设备移除一类的失败不撤回。没有建出的堆与不需要初始化的堆
 * 不处理。 */
void
d3d12_query_heap_release_init(struct d3d12_query_heap *heap);

/* ---- 时间戳堆的"已结束"位图（只用于日志） ------------------------------------ */

/* 记下时间戳堆的下标 index 在本进程里录过一次 EndQuery（3D 列表与视频列表的
 * 结束都调）。可以在多个线程上同时调用（原子置位）。不是时间戳堆、没有建出或
 * 下标越界时什么也不做。 */
void
d3d12_query_heap_mark_ended(struct d3d12_query_heap *heap, uint32_t index);

/* 区间 [start, start + count) 里第一个本进程从没有录过 EndQuery 的下标：有时回真
 * 并写进 *out_index，没有时回假。只读，不加锁；只供解析写原因行，不影响录制。
 * 不是时间戳堆、没有建出或区间越过堆的个数时回假。 */
bool
d3d12_query_heap_first_unended(const struct d3d12_query_heap *heap,
                               uint32_t start, uint32_t count,
                               uint32_t *out_index);

/* ---- 建立参数的校验（纯函数，header-only） ---------------------------------- */

/* 建查询堆参数的校验（D3D12DDIARG_CREATE_QUERY_HEAP_0001）。校验次序固定：
 * 参数指针、Type、Count、NodeMask；一处的拒绝不再看后面的字段。
 *
 * Type 收 TIMESTAMP、COPY_QUEUE_TIMESTAMP、OCCLUSION、SO_STATISTICS、
 * VIDEO_DECODE_STATISTICS、PIPELINE_STATISTICS 与 PIPELINE_STATISTICS1 七类；
 * 头文件里没有的取值（枚举跳过的 6，8 与更大值同理）不是查询堆类型，回
 * E_INVALIDARG。流输出统计的能力要求（图形能力 xfb_queries）由
 * d3d12_query_heap_create 判定，本函数不看能力。Count 为 0 返回 E_INVALIDARG（建
 * 不出空池，Vulkan 的 queryCount 前置条件也是非 0）。NodeMask 只收 0 与 1
 * （单适配器），其余返回 E_INVALIDARG。
 *
 * 返回 1 表示全部通过；返回 0 时 err（非空）带字段名、原值、原因短语与调用方
 * 返回的 HRESULT，原因短语是英文，调用方直接写进日志行。本函数不写日志。 */
static inline int
d3d12_query_heap_desc_valid(const D3D12DDIARG_CREATE_QUERY_HEAP_0001 *args,
                            struct d3d12_cmd_rules_error *err)
{
   if (args == NULL) {
      d3d12_cmd_rules_reject(err, "args", 0, "is NULL",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   switch (args->Type) {
   case D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP:
   case D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP:
   case D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION:
   case D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS:
   case D3D12DDI_QUERY_HEAP_TYPE_0020_VIDEO_DECODE_STATISTICS:
   case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS:
   case D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS1:
      break;
   default:
      d3d12_cmd_rules_reject(err, "Type", (unsigned)args->Type,
                             "is not a D3D12DDI_QUERY_HEAP_TYPE value",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if (args->Count == 0) {
      d3d12_cmd_rules_reject(err, "Count", args->Count, "is 0",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }
   if (args->NodeMask != 0 && args->NodeMask != 1) {
      d3d12_cmd_rules_reject(err, "NodeMask", args->NodeMask, "is not 0 or 1",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }
   return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* D3D12_QUERY_HEAP_H */
