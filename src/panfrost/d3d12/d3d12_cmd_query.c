/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-TSQ
 */

/*
 * 查询的命令列表表项与分段查询的通道钩子的实现（模块文档
 * rk3588gpu-win/docs/d3d12/commands/timestamp-queries/、
 * rk3588gpu-win/docs/d3d12/queries-indirect/occlusion/ 与 query-resolve/）。
 *
 * pfnBeginQuery（下标 20）与 pfnEndQuery（21）同用 _0003 版原型（QueryType 在
 * 下标之前），pfnResolveQueryData（22）按查询类型录结果复制、缓冲拷贝或一次
 * 内部计算着色器的派发。三个入口的公共次序：按转换表核对录制态并取设备与当前
 * 命令缓冲 → 堆按不透明指针经 d3d12_query_heap.h 的只读查询核对（句柄非空、
 * 对象建出）→ QueryType 与堆的建立类型核对 → 下标或区间按 64 位核对 → 经后端
 * 表录制。参数不合法写一行原因、忽略这一次调用，不进入出错态；后端缺失与后端
 * 失败按录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一次）。
 *
 * 取设备与命令缓冲的函数按查询类型分两种：时间戳与两类管线统计的入口经
 * d3d12_cmd_list_recording_target（回真之前结束开着的渲染通道，写入命令缓冲的
 * 命令不能落在通道里）；遮挡、二值遮挡与四种流输出统计（以下合称分段查询）经
 * d3d12_cmd_list_draw_target（不结束通道：计数要在通道里累积）。时间戳堆上的
 * 非时间戳查询保持旧的原因行（"is not a timestamp query type (D12-QRY)"），
 * 时间戳用例的期望不改。
 *
 * 分段查询的组、共用段与两张表见 d3d12_cmd_query.h 的文件头注释。段在通道内
 * 开始，而命令缓冲里的复位不能落在通道里，因此分段查询的 cmd_begin_query reset
 * 一律为假，槽由命令池的查询池在主机上整池复位（d3d12_cmd_pool.h 的
 * d3d12_cmd_pool_query_slot）。槽在开段时取：多视图通道（视图实例化的绘制开的，
 * 掩码非 0）里一段占 N 个连续的槽，N 是掩码的位数（Vulkan 规定多视图的查询结果
 * 从首槽起按视图写下标，只占一个槽会写坏相邻的槽），其余取 1 个。段只由"通道已开"
 * 钩子在通道开着时开，开段时总能读到通道的掩码；通道换掩码要先结束再开，"将关"钩子已把段结束，
 * 因此段的槽数总与它所在通道的掩码相符，不需要事后作废重取。
 *
 * 组：遮挡与二值遮挡一组（命令池的遮挡组查询池，VK_QUERY_TYPE_OCCLUSION），四种
 * 流输出统计按流号各一组（变换反馈组查询池，VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT，
 * 流号 = 查询类型减 STREAM0）。遮挡组的段一律按精确计数开（precise 为真）：同一段
 * 可能同时服务遮挡与二值遮挡，二值遮挡的解析经 query_binary 把非 0 归成 1，精确
 * 计数对它同样正确。流输出统计的段 precise 为假。
 *
 * 两类管线统计对应堆自己的 Vulkan 查询池（d3d12_query_heap.h），开始与结束都
 * 在通道外录：cmd_begin_query 传 precise 假、reset 真（在命令缓冲里先复位这一个
 * 下标再开始，池可能还在 GPU 上被别的提交使用，不能用主机复位），结束不复位。
 * 结果复制按一项结果的字节数给步长：管线统计 88、管线统计 1 为 112。管线统计 1
 * 的堆另有一个网格图元生成查询池（Vulkan 的管线统计没有"网格图元"一位）：开始
 * 与结束对两个池一起录，解析时两个池各复制一次。
 *
 * 时间戳的结束与解析（d3d12_cmd_query_timestamp_end 与 _resolve，视频列表的同名
 * 入口 d3d12_video_aux.c 也调这两个函数）：结束时在堆的查询池里写这一个下标（后端
 * 先复位它再写），随即把这一项按 WAIT | 64 位复制进堆的内联缓冲的第 index 项，再录
 * 一道传输写到传输读写的屏障；解析从内联缓冲整段复制到目的缓冲，再录一道传输读到
 * 传输写的屏障（下一次结束的复制会写同一位置）。内联缓冲建堆时清零，没有结束过的
 * 下标解析为 0，与 Windows 上的驱动和 WARP 一致（规范写的是未定义行为）。
 * vkd3d-proton 在首次提交时给时间戳池的每个下标写一次当时的时间戳、解析直接复制
 * 池，没有结束过的下标解析出那一时刻；本驱动不照它做，时间戳堆也就不需要首次提交
 * 的初始化。不取"复制时不带 WAIT"：不带 WAIT 时只写已可用的查询，前面命令写的
 * 时间戳在复制执行时不一定可用。不取"另记已结束标志、解析时按标志清零"：清零要用
 * 计算着色器，而复制队列的列表也解析时间戳。
 *
 * 解析按查询类型分五路（d3d12_query_rules.h 的 d3d12_query_result_size 算区间）：
 * 时间戳见上一段；遮挡、二值遮挡与流输出统计先汇集（d3d12_cmd_query_gather），
 * 遮挡与流输出统计再整段复制堆的缓冲（一项结果的字节数：遮挡 8、流输出统计 16），
 * 二值遮挡经内部计算着色器 query_binary 把非 0 归成 1；管线统计经
 * cmd_copy_query_results 复制；管线统计 1 先把目的区间填 0，屏障之后按 112 字节的
 * 步长从统计池复制（有网格图元池时一项 13 位、104 字节，落下的正是
 * ASInvocations 与 MSInvocations），再从网格图元池按同一步长、目的偏移加 104 复制
 * （MSPrimitives）。网格图元池没有建出（内部设备没有启用 meshShaderQueries）时
 * 只复制统计池的 11 位，三项留着填充的 0。
 */

#include "d3d12_cmd_query.h"

#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pass.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_device.h"
#include "d3d12_internal_shader.h"
#include "d3d12_log.h"
#include "d3d12_query_heap.h"
#include "d3d12_query_rules.h"
#include "d3d12_resource.h"

/* cmd_update_buffer 一次调用的大小上限（Vulkan 的 vkCmdUpdateBuffer 上限为
 * 65536 字节，d3d12_cmd_copy.c 的立即写入同一取值）。汇集表一项 16 字节，
 * 上限是 16 的倍数，分段上传时每段仍是完整的表项。 */
#define D3D12_CMD_QUERY_UPDATE_MAX 65536u

/* 一项结果的一个 64 位字段占 8 字节。遮挡与二值遮挡一项一个字段（样本数），
 * 流输出统计一项两个字段；各段的结果按"字段数 × 8"的步长复制进命令池临时
 * 缓冲。 */
#define D3D12_CMD_QUERY_FIELD_BYTES 8u

/* 流输出统计一项结果的字段数（NumPrimitivesWritten 与
 * PrimitivesStorageNeeded 两个 64 位值，次序与
 * D3D12DDI_QUERY_DATA_SO_STATISTICS 相同）。 */
#define D3D12_CMD_QUERY_SO_FIELDS 2u

/* 结果区的对齐：8 字节。 */
#define D3D12_CMD_QUERY_RESULT_ALIGN 8u

/* 汇集表一项的对齐：16 字节（4 个 32 位字）。 */
#define D3D12_CMD_QUERY_ENTRY_ALIGN 16u

/* 堆句柄的公共核对：句柄为空或对象没有建出时写一行原因、回假；建出时经
 * *out_pool 与 *out_count 交出后端查询池句柄与查询个数（都按后端表的形参
 * 原样传）。entry 是入口名，写进日志行开头。日志行里的堆一律写堆对象的地址
 * （hQueryHeap.pDrvPrivate），与建成行、销毁行的地址相同，不写后端池的地址。 */
static bool
query_heap_resolve(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                   D3D12DDI_HQUERYHEAP hQueryHeap, void **out_pool,
                   uint32_t *out_count)
{
   const struct d3d12_query_heap *heap =
      (const struct d3d12_query_heap *)hQueryHeap.pDrvPrivate;

   if (heap == NULL) {
      D3D12_LOG_ONCE("query heap handle is NULL",
                     "%s: command list %p: query heap handle is NULL, the "
                     "call is skipped",
                     entry, hCommandList.pDrvPrivate);
      return false;
   }
   if (!d3d12_query_heap_is_created(heap)) {
      D3D12_LOG_ONCE("query heap not created",
                     "%s: command list %p: query heap %p is not a created "
                     "query heap, the call is skipped",
                     entry, hCommandList.pDrvPrivate, (const void *)heap);
      return false;
   }
   *out_pool = d3d12_query_heap_backend_pool(heap);
   *out_count = d3d12_query_heap_query_count(heap);
   return true;
}

/* 把堆记进列表（EndQuery 与 ResolveQueryData 在录进命令缓冲之前，照
 * vkd3d-proton [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:17499、17631]）：
 * 提交时认领到的堆在那一批最前面整池复位并逐下标空开空关一次，之后复制从未写
 * 过的下标也是可用的结果。主机内存不足时按后端失败处理（进入出错态并报一次
 * E_OUTOFMEMORY），这一次命令不录。只有两类管线统计堆需要初始化；时间戳的结束与
 * 解析不调本函数，分段堆的解析照样调用、什么也不记
 * （d3d12_query_heap_needs_init 回假）。 */
static bool
query_heap_track(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                 D3D12DDI_HQUERYHEAP hQueryHeap)
{
   if (d3d12_cmd_list_track_query_heap(
          hCommandList, entry,
          (struct d3d12_query_heap *)hQueryHeap.pDrvPrivate))
      return true;
   d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
   return false;
}

/* 时间戳堆上的非时间戳查询：旧的原因行，时间戳用例的期望不改。同一原因只写
 * 第一次、之后计数。 */
static bool
query_type_is_timestamp(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                        D3D12DDI_QUERY_TYPE query_type)
{
   if (query_type == D3D12DDI_QUERY_TYPE_TIMESTAMP)
      return true;
   D3D12_LOG_ONCE("query type is not timestamp",
                  "%s: command list %p: QueryType=%u is not a timestamp "
                  "query type (D12-QRY), the call is ignored",
                  entry, hCommandList.pDrvPrivate, (unsigned)query_type);
   return false;
}

/* 查询类型与堆的建立类型核对（d3d12_query_rules.h 的对应表）。不对应时写一行
 * 原因（堆对象的地址、堆类型与查询类型的原值）并回假。时间戳两类堆上收下的
 * 非时间戳查询仍写上面那条旧原因：时间戳用例对它写下的期望不改。
 *
 * 遮挡与二值遮挡只配遮挡堆；时间戳只配两类时间戳堆；两类管线统计各配同名的
 * 统计堆；四种流输出统计只配流输出统计堆。三个入口都收这六类查询；视频解码
 * 统计的查询归视频列表的包，本文件的三个入口按原样写原因、不录。 */
static bool
query_type_matches_heap(const char *entry,
                        D3D12DDI_HCOMMANDLIST hCommandList,
                        const struct d3d12_query_heap *heap,
                        D3D12DDI_QUERY_TYPE query_type)
{
   D3D12DDI_QUERY_HEAP_TYPE heap_type = d3d12_query_heap_type(heap);

   if (d3d12_query_type_matches_heap(heap_type, query_type))
      return true;
   if (heap_type == D3D12DDI_QUERY_HEAP_TYPE_TIMESTAMP ||
       heap_type == D3D12DDI_QUERY_HEAP_TYPE_0032_COPY_QUEUE_TIMESTAMP)
      return query_type_is_timestamp(entry, hCommandList, query_type);
   D3D12_LOG_ONCE("query type does not match the heap",
                  "%s: command list %p: QueryType=%u does not match query heap "
                  "%p of type %u, the call is ignored",
                  entry, hCommandList.pDrvPrivate, (unsigned)query_type,
                  (const void *)heap, (unsigned)heap_type);
   return false;
}

/* 遮挡（含二值遮挡）的查询类型判定。 */
static bool
query_type_is_occlusion(D3D12DDI_QUERY_TYPE query_type)
{
   return query_type == D3D12DDI_QUERY_TYPE_OCCLUSION ||
          query_type == D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION;
}

/* 四种流输出统计查询的类型判定（D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0～3，
 * 取值 4～7，连续）。 */
static bool
query_type_is_so_statistics(D3D12DDI_QUERY_TYPE query_type)
{
   return query_type >= D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0 &&
          query_type <= D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3;
}

/* 分段查询：遮挡、二值遮挡与四种流输出统计。这一类按"段"录进命令池的虚拟查询
 * 池，列表上的两张表只管这一类；其余查询各用堆自己的 Vulkan 查询池或没有开始
 * 阶段（时间戳）。 */
static bool
query_type_is_segmented(D3D12DDI_QUERY_TYPE query_type)
{
   return query_type_is_occlusion(query_type) ||
          query_type_is_so_statistics(query_type);
}

/* 流输出统计查询的流号（0～3，取查询类型减 STREAM0）；其余查询属于没有流号的
 * 查询池，流号为 0（后端对非流输出池要求 0）。 */
static uint32_t
query_type_stream(D3D12DDI_QUERY_TYPE query_type)
{
   return query_type_is_so_statistics(query_type)
             ? (uint32_t)query_type -
                  (uint32_t)D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0
             : 0u;
}

/* 堆的一项结果有几个 64 位字段：遮挡与二值遮挡 1（样本数），流输出统计 2。
 * 汇集与解析按它算每段结果的字节数，汇集着色器按它给推常量的 field_count。 */
static uint32_t
query_heap_field_count(const struct d3d12_query_heap *heap)
{
   return d3d12_query_heap_type(heap) == D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS
             ? D3D12_CMD_QUERY_SO_FIELDS
             : 1u;
}

/* 两类管线统计的查询类型判定。两者的堆背后各有自己的 Vulkan 统计池（管线统计 1
 * 另有网格图元生成查询池），开始与结束的录法与结果复制只在步长、池数上不同。 */
static bool
query_type_is_pipeline_statistics(D3D12DDI_QUERY_TYPE query_type)
{
   return query_type == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS ||
          query_type == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1;
}

/* 取得列表上的两张表。列表没有建出时写一行原因、回空；out_list 非空时交出
 * 列表对象本身（"通道已开"钩子取命令池要用）。 */
static struct d3d12_cmd_query_tables *
query_tables(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
             struct d3d12_cmd_list **out_list)
{
   struct d3d12_cmd_query_tables *tables =
      d3d12_cmd_list_query_tables(hCommandList, out_list);

   if (tables == NULL)
      D3D12_LOG_ONCE("query tables on a list not created",
                     "%s: command list %p was not created, the query tables "
                     "are not available", entry, hCommandList.pDrvPrivate);
   return tables;
}

/* 在活动查询表里找 (堆, 下标)；没有时返回 NULL。 */
static struct d3d12_cmd_query_active *
query_active_find(struct d3d12_cmd_query_tables *tables,
                  const struct d3d12_query_heap *heap, uint32_t index)
{
   uint32_t i;

   for (i = 0; i < tables->active_count; i++) {
      if (tables->active[i].heap == heap && tables->active[i].index == index)
         return &tables->active[i];
   }
   return NULL;
}

/* 删去活动查询表里的一项（与末项对调，表的次序无关紧要）。 */
static void
query_active_remove(struct d3d12_cmd_query_tables *tables, uint32_t at)
{
   tables->active[at] = tables->active[tables->active_count - 1];
   tables->active_count--;
}

/* 追加一条活动查询：表满时按 4、8、16…的长度重新分配。主机内存不足时写一行
 * 原因、回空（调用方按后端失败处理）。 */
static struct d3d12_cmd_query_active *
query_active_push(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                  struct d3d12_cmd_query_tables *tables)
{
   if (tables->active_count == tables->active_capacity) {
      uint32_t capacity = tables->active_capacity == 0
                             ? 4 : tables->active_capacity * 2;
      struct d3d12_cmd_query_active *grown =
         realloc(tables->active, (size_t)capacity * sizeof(*grown));

      if (grown == NULL) {
         D3D12_LOG_ONCE("no host memory for the active query table",
                        "%s: command list %p: cannot grow the active query "
                        "table to %u entries, HRESULT 0x%08lx",
                        entry, hCommandList.pDrvPrivate, (unsigned)capacity,
                        (unsigned long)E_OUTOFMEMORY);
         return NULL;
      }
      tables->active = grown;
      tables->active_capacity = capacity;
   }
   return &tables->active[tables->active_count++];
}

/* 追加一个待汇集的段。主机内存不足时写一行原因、回假。 */
static bool
query_pending_push(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                   struct d3d12_cmd_query_tables *tables,
                   struct d3d12_query_heap *heap, uint32_t index,
                   void *pool, uint32_t slot)
{
   if (tables->pending_count == tables->pending_capacity) {
      uint32_t capacity = tables->pending_capacity == 0
                             ? 4 : tables->pending_capacity * 2;
      struct d3d12_cmd_query_pending *grown =
         realloc(tables->pending, (size_t)capacity * sizeof(*grown));

      if (grown == NULL) {
         D3D12_LOG_ONCE("no host memory for the pending query table",
                        "%s: command list %p: cannot grow the pending query "
                        "table to %u entries, HRESULT 0x%08lx",
                        entry, hCommandList.pDrvPrivate, (unsigned)capacity,
                        (unsigned long)E_OUTOFMEMORY);
         return false;
      }
      tables->pending = grown;
      tables->pending_capacity = capacity;
   }
   tables->pending[tables->pending_count].heap = heap;
   tables->pending[tables->pending_count].index = index;
   tables->pending[tables->pending_count].pool = pool;
   tables->pending[tables->pending_count].slot = slot;
   tables->pending_count++;
   return true;
}

/* 丢弃同一张列表里 (堆, 下标) 尚未汇集的段：同一张列表里再次 BeginQuery 时，
 * 后一次查询覆盖前一次的结果（vkd3d-proton 的 d3d12_command_list_enable_query
 * 同样丢掉该下标的旧段 [参考:
 * ext-src/vkd3d-proton/libs/vkd3d/command.c:15261-15303]）。段占的槽留在池里，
 * 池复位时整池收回。 */
static void
query_pending_discard(struct d3d12_cmd_query_tables *tables,
                      const struct d3d12_query_heap *heap, uint32_t index)
{
   uint32_t i, kept = 0;

   for (i = 0; i < tables->pending_count; i++) {
      if (tables->pending[i].heap == heap && tables->pending[i].index == index)
         continue;
      if (kept != i)
         tables->pending[kept] = tables->pending[i];
      kept++;
   }
   tables->pending_count = kept;
}

/* 一段占的连续查询槽数：通道开着且视图掩码非 0（多视图通道，视图实例化的绘制
 * 开的）时是掩码的位数，其余情况 1。Vulkan 规定多视图通道里的一次查询从首槽
 * 起按视图写 N 个连续的下标（queries.adoc 的"多视图通道里的查询用 N 个连续下
 * 标"）；只占一个槽而视图有多个时 PanVK 会写进相邻的槽，改坏别的查询的结果。 */
static uint32_t
query_segment_slot_count(const struct d3d12_cmd_pass *pass)
{
   uint32_t mask;
   uint32_t slots = 0;

   if (pass == NULL || !pass->open || pass->view_mask == 0)
      return 1;
   mask = pass->view_mask;
   while (mask != 0) {
      slots += mask & 1u;
      mask >>= 1;
   }
   return slots;
}

/* 把一段占的连续槽都记进待汇集表：汇集按 (堆, 下标) 分组、同下标各项求和，一段
 * 的 N 个槽因此各占一项、求和之后是各视图结果之和。主机内存不足时回假（调用
 * 方按后端失败处理）。 */
static bool
query_pending_push_segment(const char *entry,
                           D3D12DDI_HCOMMANDLIST hCommandList,
                           struct d3d12_cmd_query_tables *tables,
                           struct d3d12_query_heap *heap, uint32_t index,
                           void *pool, uint32_t slot, uint32_t slots)
{
   uint32_t i;

   for (i = 0; i < slots; i++) {
      if (!query_pending_push(entry, hCommandList, tables, heap, index, pool,
                              slot + i))
         return false;
   }
   return true;
}

/* ---- 组与共用段 ------------------------------------------------------------- */

/* 分段查询的组数与遮挡组的组号：遮挡与二值遮挡一组（0 号），四种流输出统计按
 * 流号各一组（1～4 号）。后端每组同一时刻只有一个计数目标（文件头注释）。 */
#define D3D12_CMD_QUERY_GROUP_OCCLUSION 0u
#define D3D12_CMD_QUERY_GROUPS 5u

/* 查询类型所在的组。 */
static uint32_t
query_type_group(D3D12DDI_QUERY_TYPE query_type)
{
   return query_type_is_so_statistics(query_type)
             ? 1u + query_type_stream(query_type)
             : D3D12_CMD_QUERY_GROUP_OCCLUSION;
}

/* 组的流号：遮挡组 0（后端对非流输出池要求 0），流输出统计组是组号减 1。 */
static uint32_t
query_group_stream(uint32_t group)
{
   return group == D3D12_CMD_QUERY_GROUP_OCCLUSION ? 0u : group - 1u;
}

/* 组里的第一条活动查询，它的 state、pool、slot 与 slot_count 即组的共用段；组为空
 * 时返回 NULL。 */
static struct d3d12_cmd_query_active *
query_group_first(struct d3d12_cmd_query_tables *tables, uint32_t group)
{
   uint32_t i;

   for (i = 0; i < tables->active_count; i++) {
      if (query_type_group(tables->active[i].type) == group)
         return &tables->active[i];
   }
   return NULL;
}

/* 组里开着的查询条数（写进日志行）。 */
static uint32_t
query_group_size(const struct d3d12_cmd_query_tables *tables, uint32_t group)
{
   uint32_t i, members = 0;

   for (i = 0; i < tables->active_count; i++) {
      if (query_type_group(tables->active[i].type) == group)
         members++;
   }
   return members;
}

/* 向命令池取一段的 slots 个连续槽（同一个池；遮挡组取遮挡池，流输出统计组取变换
 * 反馈池）。members 是组里开着的查询条数，只写进日志行。列表没有命令池、池取不出
 * 连续槽时写一行原因（组、条数、槽数与返回码）、按后端失败处理（列表进入出错态）并
 * 回假：取不到槽时不静默丢计数。 */
static bool
query_segment_alloc(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                    struct d3d12_cmd_list *list, uint32_t group,
                    uint32_t members, uint32_t slots, void **out_pool,
                    uint32_t *out_slot)
{
   uint32_t kind = group == D3D12_CMD_QUERY_GROUP_OCCLUSION
                      ? D3D12_QUERY_KIND_OCCLUSION
                      : D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM;
   HRESULT hr;

   *out_pool = NULL;
   *out_slot = 0;
   if (d3d12_cmd_list_pool(list) == NULL) {
      D3D12_LOG_ONCE("no command pool for the query slot",
                     "%s: command list %p: the list has no command pool, the "
                     "query segment of group %u (%u open quer(ies)) cannot "
                     "take %u consecutive query slot(s), report E_FAIL "
                     "(0x80004005)",
                     entry, hCommandList.pDrvPrivate, (unsigned)group,
                     (unsigned)members, (unsigned)slots);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = d3d12_cmd_pool_query_slot_run(d3d12_cmd_list_pool(list), kind, slots,
                                      out_pool, out_slot);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("query slot allocation failed",
                     "%s: command list %p: command pool could not serve %u "
                     "consecutive query slot(s) of kind %u for the query "
                     "segment of group %u (%u open quer(ies)): HRESULT "
                     "0x%08lx, the segment is not started",
                     entry, hCommandList.pDrvPrivate, (unsigned)slots,
                     (unsigned)kind, (unsigned)group, (unsigned)members,
                     (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   return true;
}

/* 经后端表的 cmd_begin_query 开一段：precise 对遮挡组为真（文件头注释），流输出
 * 统计组为假；reset 为假（槽由命令池在主机上整池复位）；stream 取组的流号。后端
 * 缺失或失败写一行原因（组、条数、池与槽）、按录制中的失败处理并回假。 */
static bool
query_segment_record_begin(const char *entry,
                           D3D12DDI_HCOMMANDLIST hCommandList,
                           struct d3d12_device *dev, void *cmdbuf,
                           uint32_t group, uint32_t members, void *pool,
                           uint32_t slot)
{
   bool precise = group == D3D12_CMD_QUERY_GROUP_OCCLUSION;
   uint32_t stream = query_group_stream(group);
   HRESULT hr;

   if (dev == NULL || dev->backend == NULL || dev->backend->cmd->cmd_begin_query == NULL) {
      D3D12_LOG_ONCE("no begin query backend",
                     "%s: command list %p: this build has no begin query "
                     "backend, the query segment of group %u (%u open "
                     "quer(ies)) is not started, report E_FAIL (0x80004005)",
                     entry, hCommandList.pDrvPrivate, (unsigned)group,
                     (unsigned)members);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_begin_query(dev, cmdbuf, pool, slot, precise, false,
                                      stream);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend begin query failed",
                     "%s: command list %p: backend cmd_begin_query returned "
                     "HRESULT 0x%08lx (group %u, %u open quer(ies), pool %p, "
                     "slot=%u, precise=%u, stream=%u), the query segment is "
                     "not started",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                     (unsigned)group, (unsigned)members, pool, (unsigned)slot,
                     precise ? 1u : 0u, (unsigned)stream);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   return true;
}

/* 经后端表的 cmd_end_query 结束一段（流号取组的流号，一段的两次录制因此总是同一
 * 流）。失败的处理同 query_segment_record_begin。 */
static bool
query_segment_record_end(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                         struct d3d12_device *dev, void *cmdbuf,
                         uint32_t group, uint32_t members, void *pool,
                         uint32_t slot)
{
   uint32_t stream = query_group_stream(group);
   HRESULT hr;

   if (dev == NULL || dev->backend == NULL || dev->backend->cmd->cmd_end_query == NULL) {
      D3D12_LOG_ONCE("no end query backend",
                     "%s: command list %p: this build has no end query "
                     "backend, the query segment of group %u (%u open "
                     "quer(ies)) is not ended, report E_FAIL (0x80004005)",
                     entry, hCommandList.pDrvPrivate, (unsigned)group,
                     (unsigned)members);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_end_query(dev, cmdbuf, pool, slot, stream);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend end query failed",
                     "%s: command list %p: backend cmd_end_query returned "
                     "HRESULT 0x%08lx (group %u, %u open quer(ies), pool %p, "
                     "slot=%u, stream=%u), the query segment is not ended",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                     (unsigned)group, (unsigned)members, pool, (unsigned)slot,
                     (unsigned)stream);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   return true;
}

/* 结束组的共用段：组为空或段没有开始时什么也不录、回真；否则录一次结束，组里每条
 * 查询各把这一段占的槽记进待汇集表（同一池与槽、各自的堆与下标）、记下"已被覆盖"，
 * 段的状态改回"已复位"。集合在一段期间不变（每次变动之前都先到这里），因此组里
 * 每条查询都从这一段开始就开着。失败按后端失败处理并回假。 */
static bool
query_group_end(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                struct d3d12_device *dev, void *cmdbuf,
                struct d3d12_cmd_query_tables *tables, uint32_t group)
{
   struct d3d12_cmd_query_active *first = query_group_first(tables, group);
   uint32_t members = query_group_size(tables, group);
   void *pool;
   uint32_t slot;
   uint32_t slots;
   uint32_t i;

   if (first == NULL || first->state != D3D12_CMD_QUERY_STATE_STARTED)
      return true;
   pool = first->pool;
   slot = first->slot;
   slots = first->slot_count != 0 ? first->slot_count : 1u;
   if (!query_segment_record_end(entry, hCommandList, dev, cmdbuf, group,
                                 members, pool, slot))
      return false;

   for (i = 0; i < tables->active_count; i++) {
      struct d3d12_cmd_query_active *active = &tables->active[i];

      if (query_type_group(active->type) != group)
         continue;
      active->state = D3D12_CMD_QUERY_STATE_RESET;
      active->covered = true;
      if (!query_pending_push_segment(entry, hCommandList, tables,
                                      active->heap, active->index, pool, slot,
                                      slots)) {
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return false;
      }
   }
   d3d12_log_verbose("%s: command list %p: query segment ended: group %u pool "
                     "%p slot=%u (%u slot(s)) shared by %u open quer(ies), %u "
                     "segment(s) pending",
                     entry, hCommandList.pDrvPrivate, (unsigned)group, pool,
                     (unsigned)slot, (unsigned)slots, (unsigned)members,
                     (unsigned)tables->pending_count);
   return true;
}

/* 为组开一段共用段：组为空或段已经开始时什么也不录、回真；否则从命令池取 slots
 * 个连续槽、录一次开始，组里每条查询记下这一段并改"已开始"。只在通道开着时调用。
 * 失败按后端失败处理并回假。 */
static bool
query_group_begin(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                  struct d3d12_cmd_list *list, struct d3d12_device *dev,
                  void *cmdbuf, struct d3d12_cmd_query_tables *tables,
                  uint32_t group, uint32_t slots)
{
   struct d3d12_cmd_query_active *first = query_group_first(tables, group);
   uint32_t members = query_group_size(tables, group);
   void *pool;
   uint32_t slot;
   uint32_t i;

   if (first == NULL || first->state == D3D12_CMD_QUERY_STATE_STARTED)
      return true;
   if (!query_segment_alloc(entry, hCommandList, list, group, members, slots,
                            &pool, &slot))
      return false;
   if (!query_segment_record_begin(entry, hCommandList, dev, cmdbuf, group,
                                   members, pool, slot))
      return false;

   for (i = 0; i < tables->active_count; i++) {
      struct d3d12_cmd_query_active *active = &tables->active[i];

      if (query_type_group(active->type) != group)
         continue;
      active->state = D3D12_CMD_QUERY_STATE_STARTED;
      active->pool = pool;
      active->slot = slot;
      active->slot_count = slots;
   }
   d3d12_log_verbose("%s: command list %p: query segment started: group %u "
                     "pool %p slot=%u (%u slot(s)) precise=%u stream=%u, shared "
                     "by %u open quer(ies)",
                     entry, hCommandList.pDrvPrivate, (unsigned)group, pool,
                     (unsigned)slot, (unsigned)slots,
                     group == D3D12_CMD_QUERY_GROUP_OCCLUSION ? 1u : 0u,
                     (unsigned)query_group_stream(group), (unsigned)members);
   return true;
}

/* 一次没有被任何一段覆盖过的查询（全程在通道外，或在通道里开了随即结束、中间
 * 没有绘制）结束时，在待汇集表里记一项零项：池为空、槽为 0。汇集不为它复制结果，
 * 它在汇集表里的个数为 0，query_gather 对个数 0 写 0，照样覆盖写这个下标（不留
 * 上一次的结果）。不录"开始随即结束"的空段：PanVK 的 panvk_cmd_end_occlusion_query
 * 对段内没有绘制的查询走通道外的结束路径，多视图通道里那条路径的断言失败，且只置
 * 首槽可用、其余槽在带 WAIT 的复制里等不到（csf/panvk_vX_cmd_query.c 的
 * panvk_cmd_end_occlusion_query）。主机内存不足时按后端失败处理并回假。 */
static bool
query_zero_item(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                struct d3d12_cmd_query_tables *tables,
                struct d3d12_cmd_query_active *active)
{
   if (!query_pending_push(entry, hCommandList, tables, active->heap,
                           active->index, NULL, 0)) {
      d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
      return false;
   }
   active->covered = true;
   d3d12_log_verbose("%s: command list %p: zero query item recorded for heap %p "
                     "type=%u index=%u (not covered by any segment)",
                     entry, hCommandList.pDrvPrivate, (void *)active->heap,
                     (unsigned)active->type, (unsigned)active->index);
   return true;
}

/* 管线统计的开始：经后端表的 cmd_begin_query 录一次，precise 为假、reset 为真
 * （在命令缓冲里先复位这一个下标再开始，见文件头注释）。池是堆自己的 Vulkan
 * 查询池（query_heap_resolve 交回）。管线统计 1 的堆还有网格图元生成查询池，用
 * 同一组参数对它再录一次；两个池的复位因此落在同一条命令缓冲里。成功回真；后端
 * 缺失或失败按录制中的失败处理并回假。 */
static bool
query_stats_begin(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                  struct d3d12_device *dev, void *cmdbuf,
                  const struct d3d12_query_heap *heap, void *pool,
                  D3D12DDI_QUERY_TYPE query_type, uint32_t index)
{
   void *mesh_pool = d3d12_query_heap_mesh_pool(heap);
   HRESULT hr;

   if (dev == NULL || dev->backend == NULL || dev->backend->cmd->cmd_begin_query == NULL) {
      D3D12_LOG_ONCE("no statistics begin query backend",
                     "%s: command list %p: this build has no begin query "
                     "backend, the pipeline statistics query of heap %p index "
                     "%u is not started, report E_FAIL (0x80004005)",
                     entry, hCommandList.pDrvPrivate, (const void *)heap,
                     (unsigned)index);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_begin_query(dev, cmdbuf, pool, index, false, true, 0);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend begin statistics query failed",
                     "%s: command list %p: backend cmd_begin_query returned "
                     "HRESULT 0x%08lx (heap %p, index=%u, precise=0, reset=1), "
                     "the pipeline statistics query is not started",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                     (const void *)heap, (unsigned)index);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   if (mesh_pool != NULL) {
      hr = dev->backend->cmd->cmd_begin_query(dev, cmdbuf, mesh_pool, index, false,
                                         true, 0);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend begin mesh primitives query failed",
                        "%s: command list %p: backend cmd_begin_query returned "
                        "HRESULT 0x%08lx (heap %p, mesh primitives pool %p, "
                        "index=%u, precise=0, reset=1), the mesh primitives "
                        "query is not started",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                        (const void *)heap, mesh_pool, (unsigned)index);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
   }
   d3d12_log_verbose("%s: command list %p: pipeline statistics query begun: "
                     "heap %p type=%u index=%u pool %p mesh pool %p",
                     entry, hCommandList.pDrvPrivate, (const void *)heap,
                     (unsigned)query_type, (unsigned)index, pool, mesh_pool);
   return true;
}

/* 管线统计的结束：经后端表的 cmd_end_query 录一次，不复位；有网格图元池时对它
 * 再录一次。成功回真；失败与后端缺失的处理同 query_stats_begin。 */
static bool
query_stats_end(const char *entry, D3D12DDI_HCOMMANDLIST hCommandList,
                struct d3d12_device *dev, void *cmdbuf, void *pool,
                const struct d3d12_query_heap *heap,
                D3D12DDI_QUERY_TYPE query_type, uint32_t index)
{
   void *mesh_pool = d3d12_query_heap_mesh_pool(heap);
   HRESULT hr;

   if (dev == NULL || dev->backend == NULL || dev->backend->cmd->cmd_end_query == NULL) {
      D3D12_LOG_ONCE("no statistics end query backend",
                     "%s: command list %p: this build has no end query "
                     "backend, the pipeline statistics query of heap %p index "
                     "%u is not ended, report E_FAIL (0x80004005)",
                     entry, hCommandList.pDrvPrivate, (const void *)heap,
                     (unsigned)index);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_end_query(dev, cmdbuf, pool, index, 0);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend end statistics query failed",
                     "%s: command list %p: backend cmd_end_query returned "
                     "HRESULT 0x%08lx (heap %p, index=%u), the pipeline "
                     "statistics query is not ended",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                     (const void *)heap, (unsigned)index);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   if (mesh_pool != NULL) {
      hr = dev->backend->cmd->cmd_end_query(dev, cmdbuf, mesh_pool, index, 0);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend end mesh primitives query failed",
                        "%s: command list %p: backend cmd_end_query returned "
                        "HRESULT 0x%08lx (heap %p, mesh primitives pool %p, "
                        "index=%u), the mesh primitives query is not ended",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                        (const void *)heap, mesh_pool, (unsigned)index);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
   }
   d3d12_log_verbose("%s: command list %p: pipeline statistics query ended: "
                     "heap %p type=%u index=%u pool %p mesh pool %p",
                     entry, hCommandList.pDrvPrivate, (const void *)heap,
                     (unsigned)query_type, (unsigned)index, pool, mesh_pool);
   return true;
}

/* ---- 时间戳的结束与解析（3D 列表与视频列表共用） ------------------------------ */

bool
d3d12_cmd_query_timestamp_backend_ready(const struct d3d12_device *dev,
                                        bool resolve)
{
   if (dev == NULL || dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL)
      return false;
   if (resolve)
      return dev->backend->cmd->cmd_copy_buffer != NULL;
   return dev->backend->cmd->cmd_write_timestamp != NULL &&
          dev->backend->cmd->cmd_copy_query_results != NULL;
}

HRESULT
d3d12_cmd_query_timestamp_end(struct d3d12_device *dev, void *cmdbuf,
                              struct d3d12_query_heap *heap, uint32_t index,
                              const char **out_step)
{
   void *pool = d3d12_query_heap_backend_pool(heap);
   void *inline_buffer = d3d12_query_heap_inline_buffer(heap);
   HRESULT hr;

   *out_step = NULL;
   if (pool == NULL || inline_buffer == NULL) {
      *out_step = "the query pool and inline buffer lookup of the heap";
      return E_FAIL;
   }

   /* 后端先复位这一个下标再写（阶段 ALL_COMMANDS），见 cmd_write_timestamp。 */
   hr = dev->backend->cmd->cmd_write_timestamp(dev, cmdbuf, pool, index);
   if (FAILED(hr)) {
      *out_step = "backend cmd_write_timestamp";
      return hr;
   }
   /* 只复制刚写的这一个下标：带等待（PanVK 一侧固定 WAIT | 64 位）的复制等到
    * 时间戳可用才写，因此读到的是这一次的值；不复制池里其余从未写过的下标
    * （VUID-vkCmdCopyQueryPoolResults-None-09402）。 */
   hr = dev->backend->cmd->cmd_copy_query_results(dev, cmdbuf, pool, index, 1,
                                             inline_buffer,
                                             (uint64_t)index * 8u, 8u);
   if (FAILED(hr)) {
      *out_step = "backend cmd_copy_query_results";
      return hr;
   }
   /* 把这次复制的写接到之后的解析读与下一次结束的复制写。 */
   hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
                                  D3D12_CMD_ACCESS_TRANSFER_WRITE,
                                  D3D12_CMD_STAGE_ALL_TRANSFER,
                                  D3D12_CMD_ACCESS_TRANSFER_READ |
                                     D3D12_CMD_ACCESS_TRANSFER_WRITE);
   if (FAILED(hr)) {
      *out_step = "backend cmd_barrier";
      return hr;
   }
   d3d12_query_heap_mark_ended(heap, index);
   return S_OK;
}

HRESULT
d3d12_cmd_query_timestamp_resolve(struct d3d12_device *dev, void *cmdbuf,
                                  const struct d3d12_query_heap *heap,
                                  uint32_t start, uint32_t count,
                                  void *dst_buffer, uint64_t dst_offset,
                                  const char *entry, const void *list,
                                  const char **out_step)
{
   void *inline_buffer = d3d12_query_heap_inline_buffer(heap);
   uint32_t never_ended;
   HRESULT hr;

   *out_step = NULL;
   if (inline_buffer == NULL) {
      *out_step = "the inline buffer lookup of the heap";
      return E_FAIL;
   }

   /* 没有结束过的下标解析为 0（建堆时清零）。规范写的是未定义行为；读 0 与
    * Windows 上的驱动和 WARP 一致。写一行原因，便于对照应用读到的 0。 */
   if (d3d12_query_heap_first_unended(heap, start, count, &never_ended)) {
      D3D12_LOG_ONCE("timestamp resolve of an index never ended",
                     "%s: command list %p: the resolve of timestamp query heap "
                     "%p range [%u, %llu) includes index %u that has never been "
                     "ended in this process; it resolves to 0",
                     entry, list, (const void *)heap, (unsigned)start,
                     (unsigned long long)start + count, (unsigned)never_ended);
   }

   hr = dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, dst_buffer, dst_offset,
                                      inline_buffer, (uint64_t)start * 8u,
                                      (uint64_t)count * 8u);
   if (FAILED(hr)) {
      *out_step = "backend cmd_copy_buffer";
      return hr;
   }
   /* 这次复制读内联缓冲，下一次结束的复制写同一位置：两者之间要有执行依赖。 */
   hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
                                  D3D12_CMD_ACCESS_TRANSFER_READ,
                                  D3D12_CMD_STAGE_ALL_TRANSFER,
                                  D3D12_CMD_ACCESS_TRANSFER_WRITE);
   if (FAILED(hr)) {
      *out_step = "backend cmd_barrier";
      return hr;
   }
   return S_OK;
}

/* ---- 三个表项 -------------------------------------------------------------- */

void APIENTRY
d3d12_cmd_list_begin_query(D3D12DDI_HCOMMANDLIST hCommandList,
                           D3D12DDI_HQUERYHEAP hQueryHeap,
                           D3D12DDI_QUERY_TYPE QueryType, UINT StartIndex)
{
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   struct d3d12_cmd_query_tables *tables;
   struct d3d12_cmd_query_active *active;
   struct d3d12_query_heap *heap =
      (struct d3d12_query_heap *)hQueryHeap.pDrvPrivate;
   void *cmdbuf;
   void *pool;
   uint32_t count;
   uint32_t group;

   /* 时间戳与两类管线统计在这里开始，但录法的路径不同：时间戳没有开始阶段
    * （另写一行原因），管线统计在通道外录开始。分段查询另走下面的路径。 */
   if (!query_type_is_segmented(QueryType)) {
      if (!d3d12_cmd_list_recording_target(hCommandList, "pfnBeginQuery", &dev,
                                           &cmdbuf))
         return;
      if (!query_heap_resolve("pfnBeginQuery", hCommandList, hQueryHeap, &pool,
                              &count))
         return;
      /* 先核对类型与堆的对应：时间戳堆上的非时间戳查询写旧原因，其余不对应
       * 的写两边取值。对上了堆的类型才谈得上这个入口收不收。 */
      if (!query_type_matches_heap("pfnBeginQuery", hCommandList, heap, QueryType))
         return;

      /* 两类管线统计：开始落在通道外（上面的取用已经结束通道），由堆自己的
       * 查询池在一个下标上录一次"先复位这一个再开始"。 */
      if (query_type_is_pipeline_statistics(QueryType)) {
         if (StartIndex >= count) {
            D3D12_LOG_ONCE("begin statistics index out of range",
                           "pfnBeginQuery: command list %p: StartIndex=%u is "
                           "outside the query heap %p (count=%u), the call is "
                           "ignored",
                           hCommandList.pDrvPrivate, (unsigned)StartIndex,
                           (const void *)heap, (unsigned)count);
            return;
         }
         if (!query_heap_track("pfnBeginQuery", hCommandList, hQueryHeap))
            return;
         query_stats_begin("pfnBeginQuery", hCommandList, dev, cmdbuf, heap, pool,
                           QueryType, StartIndex);
         return;
      }

      if (QueryType == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
         D3D12_LOG_ONCE("timestamp query has no begin",
                        "pfnBeginQuery: command list %p: QueryType=TIMESTAMP: "
                        "a timestamp query has no begin phase, the call is "
                        "ignored",
                        hCommandList.pDrvPrivate);
         return;
      }
      /* 其余查询类型（视频解码统计）在本入口不录：写一行原因。 */
      (void)pool;
      (void)count;
      (void)cmdbuf;
      (void)dev;
      D3D12_LOG_ONCE("query type not handled by the begin entry",
                     "pfnBeginQuery: command list %p: QueryType=%u is not "
                     "handled by this entry (timestamp, occlusion, stream "
                     "output statistics and pipeline statistics queries only), "
                     "the call is ignored",
                     hCommandList.pDrvPrivate, (unsigned)QueryType);
      return;
   }

   /* 分段查询（遮挡、二值遮挡与四种流输出统计）：开始与结束落在通道里，取用时
    * 不能结束通道。 */
   list = d3d12_cmd_list_draw_target(hCommandList, "pfnBeginQuery", &dev,
                                     &cmdbuf);
   if (list == NULL)
      return;
   if (!query_heap_resolve("pfnBeginQuery", hCommandList, hQueryHeap, &pool,
                           &count))
      return;
   if (!query_type_matches_heap("pfnBeginQuery", hCommandList, heap, QueryType))
      return;

   /* 下标越过堆的查询个数：按 64 位算（两个 32 位量加不出第三个量，一个比较
    * 判得出来）。 */
   if (StartIndex >= count) {
      D3D12_LOG_ONCE("begin query index out of range",
                     "pfnBeginQuery: command list %p: StartIndex=%u is outside "
                     "the query heap %p (count=%u), the call is ignored",
                     hCommandList.pDrvPrivate, (unsigned)StartIndex,
                     (const void *)heap, (unsigned)count);
      return;
   }
   (void)pool;

   tables = query_tables("pfnBeginQuery", hCommandList, NULL);
   if (tables == NULL)
      return;

   /* 同一下标已经活动：不取新槽、不改表。 */
   if (query_active_find(tables, heap, StartIndex) != NULL) {
      D3D12_LOG_ONCE("query already active",
                     "pfnBeginQuery: command list %p: query heap %p index=%u "
                     "is already active, the call is ignored",
                     hCommandList.pDrvPrivate, (const void *)heap,
                     (unsigned)StartIndex);
      return;
   }

   /* 同一张列表里对同一下标再次开始：丢弃这张列表里尚未汇集的段。 */
   query_pending_discard(tables, heap, StartIndex);

   /* 组的集合要变：先结束组的共用段（组里已开着的查询各记一项待汇集），新加的
    * 查询不计入这一段。 */
   group = query_type_group(QueryType);
   if (!query_group_end("pfnBeginQuery", hCommandList, dev, cmdbuf, tables,
                        group))
      return;

   active = query_active_push("pfnBeginQuery", hCommandList, tables);
   if (active == NULL) {
      d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
      return;
   }
   active->heap = heap;
   active->index = StartIndex;
   active->type = QueryType;
   active->state = D3D12_CMD_QUERY_STATE_RESET;
   active->pool = NULL;
   active->slot = 0;
   active->slot_count = 0;
   active->covered = false;

   /* 堆记进列表的查询堆表（遮挡堆不需要初始化，这里什么也不记）。 */
   if (!query_heap_track("pfnBeginQuery", hCommandList, hQueryHeap))
      return;

   /* 只改集合，不在这里开段：段由每次绘制前调用的"通道已开"钩子开，每一段里因此
    * 至少有一次绘制（文件头注释）。 */
   d3d12_log_verbose("pfnBeginQuery: command list %p: query begun: heap %p "
                     "type=%u index=%u group %u (%u open quer(ies))",
                     hCommandList.pDrvPrivate, (const void *)heap,
                     (unsigned)QueryType, (unsigned)StartIndex, (unsigned)group,
                     (unsigned)query_group_size(tables, group));
}

void APIENTRY
d3d12_cmd_list_end_query(D3D12DDI_HCOMMANDLIST hCommandList,
                         D3D12DDI_HQUERYHEAP hQueryHeap,
                         D3D12DDI_QUERY_TYPE QueryType, UINT EndIndex)
{
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   struct d3d12_cmd_query_tables *tables;
   struct d3d12_cmd_query_active *active;
   struct d3d12_query_heap *heap =
      (struct d3d12_query_heap *)hQueryHeap.pDrvPrivate;
   void *cmdbuf;
   void *pool;
   uint32_t count;
   uint32_t group;
   uint32_t at;
   HRESULT hr;

   if (!query_type_is_segmented(QueryType)) {
      /* 时间戳与两类管线统计：取用时结束打开着的通道（写入命令缓冲的命令不能
       * 落在通道里）；类型与堆不对应时原因行写出两边取值，时间戳堆上保持旧
       * 原因；时间戳继续走下面的写入。 */
      if (!d3d12_cmd_list_recording_target(hCommandList, "pfnEndQuery", &dev,
                                           &cmdbuf))
         return;
      if (!query_heap_resolve("pfnEndQuery", hCommandList, hQueryHeap, &pool,
                              &count))
         return;
      if (!query_type_matches_heap("pfnEndQuery", hCommandList, heap, QueryType))
         return;

      /* 两类管线统计：结束落在通道外（上面的取用已经结束通道），由堆自己的
       * 查询池在一个下标上录一次结束，不复位。 */
      if (query_type_is_pipeline_statistics(QueryType)) {
         if (EndIndex >= count) {
            D3D12_LOG_ONCE("end statistics index out of range",
                           "pfnEndQuery: command list %p: EndIndex=%u is "
                           "outside the query heap %p (count=%u), the call is "
                           "ignored",
                           hCommandList.pDrvPrivate, (unsigned)EndIndex,
                           (const void *)heap, (unsigned)count);
            return;
         }
         if (!query_heap_track("pfnEndQuery", hCommandList, hQueryHeap))
            return;
         query_stats_end("pfnEndQuery", hCommandList, dev, cmdbuf, pool, heap,
                         QueryType, EndIndex);
         return;
      }

      if (QueryType != D3D12DDI_QUERY_TYPE_TIMESTAMP) {
         (void)pool;
         (void)count;
         (void)cmdbuf;
         (void)dev;
         D3D12_LOG_ONCE("query type not handled by the end entry",
                        "pfnEndQuery: command list %p: QueryType=%u is not "
                        "handled by this entry (timestamp, occlusion, stream "
                        "output statistics and pipeline statistics queries "
                        "only), the call is ignored",
                        hCommandList.pDrvPrivate, (unsigned)QueryType);
         return;
      }

      /* 下标越过堆的查询个数写一行原因、忽略（个数没有上限，两边都是 32 位无
       * 符号，一个比较判得出来）。 */
      if (EndIndex >= count) {
         D3D12_LOG_ONCE("query index out of range",
                        "pfnEndQuery: command list %p: EndIndex=%u is outside "
                        "the query heap (count=%u), the call is ignored",
                        hCommandList.pDrvPrivate, (unsigned)EndIndex,
                        (unsigned)count);
         return;
      }

      /* 时间戳写进堆的查询池、随即复制进内联缓冲的第 EndIndex 项、再录一道
       * 传输屏障（d3d12_cmd_query_timestamp_end）。堆不需要首次提交的初始化，
       * 不记进列表。 */
      if (!d3d12_cmd_query_timestamp_backend_ready(dev, false)) {
         D3D12_LOG_ONCE("no query command backend",
                        "pfnEndQuery: command list %p: this build has no query "
                        "command backend (write timestamp, copy query results "
                        "and barrier are needed), the timestamp is not recorded",
                        hCommandList.pDrvPrivate);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      {
         const char *step;

         (void)pool;
         hr = d3d12_cmd_query_timestamp_end(dev, cmdbuf, heap, EndIndex, &step);
         if (FAILED(hr)) {
            D3D12_LOG_ONCE("backend write timestamp failed",
                           "pfnEndQuery: command list %p: %s failed with HRESULT "
                           "0x%08lx (heap %p, index=%u), the timestamp is not "
                           "recorded",
                           hCommandList.pDrvPrivate, step, (unsigned long)hr,
                           hQueryHeap.pDrvPrivate, (unsigned)EndIndex);
            d3d12_cmd_list_backend_failed(hCommandList, hr);
            return;
         }
      }
      d3d12_log_verbose("pfnEndQuery: command list %p: timestamp written and "
                        "copied into the inline buffer: heap %p index=%u",
                        hCommandList.pDrvPrivate, hQueryHeap.pDrvPrivate,
                        (unsigned)EndIndex);
      return;
   }

   /* 分段查询：取用时不能结束通道。 */
   list = d3d12_cmd_list_draw_target(hCommandList, "pfnEndQuery", &dev, &cmdbuf);
   if (list == NULL)
      return;
   if (!query_heap_resolve("pfnEndQuery", hCommandList, hQueryHeap, &pool,
                           &count))
      return;
   if (!query_type_matches_heap("pfnEndQuery", hCommandList, heap, QueryType))
      return;
   (void)pool;

   if (EndIndex >= count) {
      D3D12_LOG_ONCE("query index out of range",
                     "pfnEndQuery: command list %p: EndIndex=%u is outside "
                     "the query heap (count=%u), the call is ignored",
                     hCommandList.pDrvPrivate, (unsigned)EndIndex,
                     (unsigned)count);
      return;
   }

   tables = query_tables("pfnEndQuery", hCommandList, NULL);
   if (tables == NULL)
      return;

   /* 找不到活动查询：这一次 EndQuery 没有可结束的段。 */
   active = NULL;
   at = 0;
   for (at = 0; at < tables->active_count; at++) {
      if (tables->active[at].heap == heap &&
          tables->active[at].index == EndIndex) {
         active = &tables->active[at];
         break;
      }
   }
   if (active == NULL) {
      D3D12_LOG_ONCE("no active query to end",
                     "pfnEndQuery: command list %p: query heap %p index=%u has "
                     "no active query, the call is ignored",
                     hCommandList.pDrvPrivate, (const void *)heap,
                     (unsigned)EndIndex);
      return;
   }

   /* 组按开始时记下的类型取（EndQuery 的类型可能与开始时不同）。组的集合要变：
    * 先结束组的共用段，这次查询与组里其余开着的查询各记一项待汇集。 */
   group = query_type_group(active->type);
   if (!query_group_end("pfnEndQuery", hCommandList, dev, cmdbuf, tables, group))
      return;

   /* 没有被任何一段覆盖过（全程在通道外，或通道里开了随即结束、中间没有绘制）：
    * 记一项零项，汇集照样覆盖写这个下标为 0。 */
   if (!active->covered) {
      if (!query_zero_item("pfnEndQuery", hCommandList, tables, active))
         return;
   }
   query_active_remove(tables, at);

   /* 组里还开着的查询不在这里开新段：下一次绘制前的"通道已开"钩子开。 */
   d3d12_log_verbose("pfnEndQuery: command list %p: query ended: heap %p "
                     "type=%u index=%u group %u (%u open quer(ies) left), %u "
                     "segment(s) pending",
                     hCommandList.pDrvPrivate, (const void *)heap,
                     (unsigned)QueryType, (unsigned)EndIndex, (unsigned)group,
                     (unsigned)query_group_size(tables, group),
                     (unsigned)tables->pending_count);
}

/* ---- 二值遮挡解析的推常量 ---------------------------------------------- */

void
d3d12_cmd_query_binary_push(uint64_t heap_address, uint64_t dest_address,
                            uint64_t dest_offset, uint32_t start,
                            uint32_t count,
                            struct d3d12_internal_query_binary_push *out_push)
{
   memset(out_push, 0, sizeof(*out_push));
   out_push->src = heap_address + (uint64_t)start * 8;
   out_push->dst = dest_address + dest_offset;
   out_push->count = count;
}

void APIENTRY
d3d12_cmd_list_resolve_query_data(D3D12DDI_HCOMMANDLIST hCommandList,
                                  D3D12DDI_HQUERYHEAP hQueryHeap,
                                  D3D12DDI_QUERY_TYPE QueryType,
                                  UINT StartElement, UINT ElementCount,
                                  D3D12DDI_HRESOURCE hDrvDestinationBuffer,
                                  UINT64 DestinationOffset)
{
   static const char entry[] = "pfnResolveQueryData";
   struct d3d12_device *dev;
   struct d3d12_cmd_list *list = NULL;
   struct d3d12_query_heap *heap =
      (struct d3d12_query_heap *)hQueryHeap.pDrvPrivate;
   void *cmdbuf;
   void *pool;
   /* 管线统计 1 的网格图元生成查询池，其余查询与没有建出时为空。 */
   void *mesh_pool;
   uint32_t count;
   const struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   void *buffer;
   void *occlusion_buffer;
   uint64_t buffer_base = 0;
   uint64_t dest_address;
   uint64_t occlusion_address;
   uint64_t result_size;
   UINT64 dest_size;
   UINT64 num_bytes;
   uint32_t groups_x = 0;
   uint32_t groups_y = 0;
   HRESULT hr;

   if (!d3d12_cmd_list_recording_target(hCommandList, entry, &dev, &cmdbuf))
      return;
   if (!query_heap_resolve(entry, hCommandList, hQueryHeap, &pool, &count))
      return;
   /* 类型与堆不对应时写原因、跳过（时间戳堆上保持旧原因）。 */
   if (!query_type_matches_heap(entry, hCommandList,
                                (const struct d3d12_query_heap *)
                                   hQueryHeap.pDrvPrivate,
                                QueryType))
      return;
   if (!query_type_is_occlusion(QueryType) &&
       !query_type_is_so_statistics(QueryType) &&
       !query_type_is_pipeline_statistics(QueryType) &&
       QueryType != D3D12DDI_QUERY_TYPE_TIMESTAMP) {
      D3D12_LOG_ONCE("query type not handled by the resolve entry",
                     "%s: command list %p: QueryType=%u is not handled by this "
                     "entry (timestamp, occlusion, stream output statistics and "
                     "pipeline statistics queries only), the resolve is skipped",
                     entry, hCommandList.pDrvPrivate, (unsigned)QueryType);
      return;
   }

   /* 0 个什么也不做（不是拒绝）。 */
   if (ElementCount == 0) {
      d3d12_log_verbose("%s: command list %p: element count 0, nothing "
                        "recorded", entry, hCommandList.pDrvPrivate);
      return;
   }

   /* 起始下标加个数越过堆的查询个数：三个量都按 64 位算，和不可能回绕。 */
   if ((UINT64)StartElement + (UINT64)ElementCount > count) {
      D3D12_LOG_ONCE("resolve range out of heap",
                     "%s: command list %p: StartElement=%u plus "
                     "ElementCount=%u exceeds the query heap (count=%u), the "
                     "resolve is skipped",
                     entry, hCommandList.pDrvPrivate, (unsigned)StartElement,
                     (unsigned)ElementCount, (unsigned)count);
      return;
   }

   /* 目的必须是建出的缓冲：句柄为空、对象没有建出、资源类型不是缓冲（建出的
    * 纹理没有后端缓冲）或后端缓冲为空，各写一行原因跳过，列表不进出错态。与
    * 间接执行取参数缓冲（d3d12_cmd_indirect.c）同一写法。 */
   resource = (const struct d3d12_resource *)hDrvDestinationBuffer.pDrvPrivate;
   if (resource == NULL) {
      D3D12_LOG_ONCE("resolve dest handle is NULL",
                     "%s: command list %p: hDrvDestinationBuffer handle is "
                     "NULL, the resolve is skipped",
                     entry, hCommandList.pDrvPrivate);
      return;
   }
   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("resolve dest not created",
                     "%s: command list %p: hDrvDestinationBuffer %p is not a "
                     "created buffer (buffer is NULL), the resolve is skipped",
                     entry, hCommandList.pDrvPrivate, (const void *)resource);
      return;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      D3D12_LOG_ONCE("resolve dest not a buffer",
                     "%s: command list %p: hDrvDestinationBuffer %p "
                     "ResourceType=%u is not BUFFER (%u), the resolve is "
                     "skipped",
                     entry, hCommandList.pDrvPrivate, (const void *)resource,
                     desc == NULL ? 0u : (unsigned)desc->ResourceType,
                     (unsigned)D3D12DDI_RT_BUFFER);
      return;
   }
   buffer = d3d12_resource_backend_buffer(resource, &buffer_base);
   if (buffer == NULL) {
      D3D12_LOG_ONCE("resolve dest no backend buffer",
                     "%s: command list %p: hDrvDestinationBuffer %p has no "
                     "backend buffer, the resolve is skipped",
                     entry, hCommandList.pDrvPrivate, (const void *)resource);
      return;
   }
   /* 二值遮挡的着色器直接把每项结果写进目的缓冲，要用它的 GPU 地址（资源
    * 建出时记下，含它在堆里的放置偏移）。 */
   dest_address = d3d12_resource_address(resource);

   /* 每项结果至少 8 字节（64 位、等待，PanVK 一侧做）；目的偏移按 8 字节对齐。 */
   if ((DestinationOffset & 7) != 0) {
      D3D12_LOG_ONCE("resolve dest unaligned",
                     "%s: command list %p: DestinationOffset=%llu is not "
                     "8-byte aligned, the resolve is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned long long)DestinationOffset);
      return;
   }

   /* 目的区间：偏移不超过大小、一项结果的字节数 × 个数不超过剩余空间。三个量
    * 都是 64 位，两个比较都不可能溢出；偏移加这一段回绕时第一个或第二个比较
    * 照样拒绝。 */
   result_size = d3d12_query_result_size(QueryType);
   num_bytes = (UINT64)ElementCount * result_size;
   dest_size = d3d12_resource_size(resource);
   if (DestinationOffset > dest_size || num_bytes > dest_size - DestinationOffset) {
      D3D12_LOG_ONCE("resolve dest range rejected",
                     "%s: command list %p: DestinationOffset=%llu plus %llu "
                     "bytes (%u results) exceeds the resource size=%llu, the "
                     "resolve is skipped",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned long long)DestinationOffset,
                     (unsigned long long)num_bytes, (unsigned)ElementCount,
                     (unsigned long long)dest_size);
      return;
   }
   /* 目的缓冲不要求可写标志：保留缓冲作目的时记下，交出之后清它的零页。 */
   if (!d3d12_cmd_list_track_reserved_write(hCommandList, entry, resource))
      return;

   /* 每类查询要用的后端项：时间戳复制堆的内联缓冲并录屏障，两类管线统计复制池里
    * 的结果（管线统计 1 另要填充目的区间与屏障），遮挡复制堆的缓冲，二值遮挡经
    * 内部着色器写目的缓冲（要屏障）。 */
   if (dev->backend == NULL) {
      D3D12_LOG_ONCE("no query resolve backend",
                     "%s: command list %p: this build has no command backend, "
                     "the resolve is not recorded",
                     entry, hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return;
   }
   /* 遮挡、二值遮挡与流输出统计：结果在堆自己的内联缓冲里（遮挡与流输出统计
    * 整段复制这块缓冲，二值遮挡经内部着色器把每项的非 0 归成 1）。 */
   if (query_type_is_occlusion(QueryType) || query_type_is_so_statistics(QueryType)) {
      occlusion_buffer = d3d12_query_heap_inline_buffer(heap);
      occlusion_address = d3d12_query_heap_inline_address(heap);
      if (occlusion_buffer == NULL || occlusion_address == 0) {
         D3D12_LOG_ONCE("inline query heap without a buffer",
                        "%s: command list %p: query heap %p type=%u has no "
                        "inline result buffer (buffer %p, GPU address 0x%llx), "
                        "the resolve is skipped",
                        entry, hCommandList.pDrvPrivate, (const void *)heap,
                        (unsigned)d3d12_query_heap_type(heap), occlusion_buffer,
                        (unsigned long long)occlusion_address);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      if (QueryType != D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION) {
         if (dev->backend->cmd->cmd_copy_buffer == NULL) {
            D3D12_LOG_ONCE("no query copy buffer backend",
                           "%s: command list %p: this build has no buffer copy "
                           "backend, the resolve of heap %p type=%u is not "
                           "recorded",
                           entry, hCommandList.pDrvPrivate, (const void *)heap,
                           (unsigned)QueryType);
            d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
            return;
         }
      } else if (dev->backend->cmd->cmd_barrier == NULL) {
         D3D12_LOG_ONCE("no query barrier backend",
                        "%s: command list %p: this build has no barrier backend, "
                        "the binary occlusion resolve of heap %p is not recorded",
                        entry, hCommandList.pDrvPrivate, (const void *)heap);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
   } else if (QueryType == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
      if (!d3d12_cmd_query_timestamp_backend_ready(dev, true)) {
         D3D12_LOG_ONCE("no timestamp resolve backend",
                        "%s: command list %p: this build has no buffer copy or "
                        "barrier backend (copy buffer=%u, barrier=%u), the "
                        "timestamp resolve of heap %p is not recorded",
                        entry, hCommandList.pDrvPrivate,
                        dev->backend->cmd->cmd_copy_buffer != NULL ? 1u : 0u,
                        dev->backend->cmd->cmd_barrier != NULL ? 1u : 0u,
                        (const void *)heap);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
   } else {
      bool need_fill = QueryType == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1;

      if (dev->backend->cmd->cmd_copy_query_results == NULL ||
          (need_fill && (dev->backend->cmd->cmd_fill_buffer == NULL ||
                         dev->backend->cmd->cmd_barrier == NULL))) {
         D3D12_LOG_ONCE("no query copy backend",
                        "%s: command list %p: this build has no query command "
                        "backend (copy query results=%u, fill buffer=%u, "
                        "barrier=%u), the resolve is not recorded",
                        entry, hCommandList.pDrvPrivate,
                        dev->backend->cmd->cmd_copy_query_results != NULL ? 1u : 0u,
                        dev->backend->cmd->cmd_fill_buffer != NULL ? 1u : 0u,
                        dev->backend->cmd->cmd_barrier != NULL ? 1u : 0u);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
   }
   /* 时间戳从堆的内联缓冲整段复制，随后一道传输读到传输写的屏障
    * （d3d12_cmd_query_timestamp_resolve）；堆不需要首次提交的初始化。 */
   if (QueryType == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
      const char *step;

      hr = d3d12_cmd_query_timestamp_resolve(
         dev, cmdbuf, heap, StartElement, ElementCount, buffer,
         buffer_base + DestinationOffset, entry, hCommandList.pDrvPrivate,
         &step);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend copy query results failed",
                        "%s: command list %p: %s failed with HRESULT 0x%08lx "
                        "(heap %p, first=%u, count=%u, buffer %p, offset=%llu), "
                        "the resolve is not recorded",
                        entry, hCommandList.pDrvPrivate, step,
                        (unsigned long)hr, hQueryHeap.pDrvPrivate,
                        (unsigned)StartElement, (unsigned)ElementCount, buffer,
                        (unsigned long long)DestinationOffset);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
      d3d12_log_verbose("%s: command list %p: resolved %u result(s): heap %p "
                        "first=%u, buffer %p offset=%llu",
                        entry, hCommandList.pDrvPrivate, (unsigned)ElementCount,
                        hQueryHeap.pDrvPrivate, (unsigned)StartElement, buffer,
                        (unsigned long long)DestinationOffset);
      return;
   }

   if (!query_heap_track(entry, hCommandList, hQueryHeap))
      return;

   if (query_type_is_occlusion(QueryType) || query_type_is_so_statistics(QueryType)) {
      /* 同一张列表里刚结束的段先汇集进堆的缓冲（覆盖写），再从缓冲取结果。段
       * 在另一张列表里录过时这次汇集什么也不做，堆的缓冲里已有结果。 */
      if (query_tables(entry, hCommandList, &list) == NULL)
         return;
      if (!d3d12_cmd_query_gather(hCommandList, list, dev, cmdbuf, entry))
         return;

      if (QueryType != D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION) {
         /* 遮挡与流输出统计：堆缓冲的一段整段复制进目的缓冲，一项结果
          * result_size 字节（遮挡 8、流输出统计 16）。 */
         uint64_t src_offset = (uint64_t)StartElement * result_size;

         hr = dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, buffer,
                                            buffer_base + DestinationOffset,
                                            occlusion_buffer, src_offset,
                                            num_bytes);
         if (FAILED(hr)) {
            D3D12_LOG_ONCE("backend copy query results buffer failed",
                           "%s: command list %p: backend cmd_copy_buffer "
                           "returned HRESULT 0x%08lx (heap %p type=%u, src %p "
                           "offset %llu, dst %p offset %llu, %llu bytes), the "
                           "resolve is not recorded",
                           entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                           (const void *)heap, (unsigned)QueryType,
                           occlusion_buffer, (unsigned long long)src_offset,
                           buffer,
                           (unsigned long long)(buffer_base + DestinationOffset),
                           (unsigned long long)num_bytes);
            d3d12_cmd_list_backend_failed(hCommandList, hr);
            return;
         }
         d3d12_log_verbose("%s: command list %p: resolved %u result(s) of "
                           "heap %p type=%u: first=%u, buffer %p offset=%llu",
                           entry, hCommandList.pDrvPrivate,
                           (unsigned)ElementCount, (const void *)heap,
                           (unsigned)QueryType, (unsigned)StartElement, buffer,
                           (unsigned long long)DestinationOffset);
         return;
      }

      /* 二值遮挡：屏障把汇集的写接到计算读，着色器把每项的非 0 归成 1（一项
       * 结果 8 字节），再把计算写接到之后的传输与计算读写。 */
      hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
                                     D3D12_CMD_ACCESS_TRANSFER_WRITE,
                                     D3D12_CMD_STAGE_COMPUTE_SHADER,
                                     D3D12_CMD_ACCESS_SHADER_READ);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("binary query barrier before dispatch failed",
                        "%s: command list %p: backend cmd_barrier returned "
                        "HRESULT 0x%08lx before the binary query dispatch (heap "
                        "%p, first=%u, count=%u), the resolve is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                        (const void *)heap, (unsigned)StartElement,
                        (unsigned)ElementCount);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
      if (dest_address == 0) {
         D3D12_LOG_ONCE("binary resolve dest without a GPU address",
                        "%s: command list %p: hDrvDestinationBuffer %p has no "
                        "GPU address, the binary occlusion resolve is skipped",
                        entry, hCommandList.pDrvPrivate, (const void *)resource);
         return;
      }
      if (!d3d12_internal_shader_groups((uint64_t)ElementCount, &groups_x,
                                        &groups_y)) {
         D3D12_LOG_ONCE("binary query thread count",
                        "%s: command list %p: %u binary occlusion results cannot "
                        "be covered by one internal shader dispatch, the resolve "
                        "is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned)ElementCount);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return;
      }
      {
         struct d3d12_internal_query_binary_push push;

         d3d12_cmd_query_binary_push(occlusion_address, dest_address,
                                     DestinationOffset, StartElement,
                                     ElementCount, &push);
         hr = d3d12_internal_shader_dispatch_query_binary(
            hCommandList, list, dev, cmdbuf, entry, &push, groups_x, groups_y);
         if (FAILED(hr))
            return; /* 派发助手已经报过列表错误。 */
      }
      hr = dev->backend->cmd->cmd_barrier(
         dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER,
         D3D12_CMD_ACCESS_SHADER_WRITE,
         D3D12_CMD_STAGE_ALL_TRANSFER | D3D12_CMD_STAGE_COMPUTE_SHADER,
         D3D12_CMD_ACCESS_TRANSFER_READ | D3D12_CMD_ACCESS_TRANSFER_WRITE |
            D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("binary query barrier after dispatch failed",
                        "%s: command list %p: backend cmd_barrier returned "
                        "HRESULT 0x%08lx after the binary query dispatch (heap "
                        "%p, first=%u, count=%u), the resolve is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                        (const void *)heap, (unsigned)StartElement,
                        (unsigned)ElementCount);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
      d3d12_log_verbose("%s: command list %p: resolved %u binary occlusion "
                        "result(s): heap %p first=%u, buffer %p offset=%llu",
                        entry, hCommandList.pDrvPrivate, (unsigned)ElementCount,
                        (const void *)heap, (unsigned)StartElement, buffer,
                        (unsigned long long)DestinationOffset);
      return;
   }

   /* 管线统计 1 的结果一项 112 字节，两个池各只写它自己的那一段：目的区间先填 0，
    * 屏障把填充接到复制，统计池按步长 112 写每项的前 88 字节（计 13 位时 104 字节），
    * 网格图元池再按同一步长写每项的第 104 字节起那 8 字节。三项里没有来源的那些
    * （统计池只有 11 位时是三项，有 13 位时是网格图元一项且池没建出时）留着填充
    * 的 0。 */
   if (QueryType == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1) {
      hr = dev->backend->cmd->cmd_fill_buffer(dev, cmdbuf, buffer,
                                         buffer_base + DestinationOffset,
                                         num_bytes, 0);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend fill statistics dest failed",
                        "%s: command list %p: backend cmd_fill_buffer returned "
                        "HRESULT 0x%08lx (buffer %p, offset=%llu, size=%llu), "
                        "the resolve is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                        buffer,
                        (unsigned long long)(buffer_base + DestinationOffset),
                        (unsigned long long)num_bytes);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
      hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
                                     D3D12_CMD_ACCESS_TRANSFER_WRITE,
                                     D3D12_CMD_STAGE_ALL_TRANSFER,
                                     D3D12_CMD_ACCESS_TRANSFER_WRITE);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("statistics fill barrier failed",
                        "%s: command list %p: backend cmd_barrier returned "
                        "HRESULT 0x%08lx after the statistics 1 fill, the "
                        "resolve is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
   }

   /* 两类管线统计：从堆的统计池复制，DestinationOffset 相对资源，交给后端的是
    * 堆的 VkBuffer 里的偏移；步长是一项结果的字节数（管线统计 88、管线统计 1
    * 112）。管线统计 1 的统计池计 13 位时这次复制每项写 104 字节：前 11 个字段
    * 之后紧接放大与网格调用数，正好是 ASInvocations（88）与 MSInvocations（96）。 */
   hr = dev->backend->cmd->cmd_copy_query_results(dev, cmdbuf, pool, StartElement,
                                             ElementCount, buffer,
                                             buffer_base + DestinationOffset,
                                             result_size);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend copy query results failed",
                     "%s: command list %p: backend cmd_copy_query_results "
                     "returned HRESULT 0x%08lx (heap %p, first=%u, count=%u, "
                     "buffer %p, offset=%llu, stride=%llu), the resolve is "
                     "not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                     hQueryHeap.pDrvPrivate, (unsigned)StartElement,
                     (unsigned)ElementCount, buffer,
                     (unsigned long long)DestinationOffset,
                     (unsigned long long)result_size);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }

   /* 管线统计 1 的网格图元一项来自另一个查询池（网格图元生成查询，Vulkan 的管线
    * 统计里没有这一位）：同一步长、目的偏移加 104，每项只写这 8 字节。网格图元池
    * 没有建出时（内部设备没有启用 meshShaderQueries）不录这一步，这一项留着填充
    * 的 0。 */
   mesh_pool = d3d12_query_heap_mesh_pool(heap);
   if (QueryType == D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS1 &&
       mesh_pool != NULL) {
      hr = dev->backend->cmd->cmd_copy_query_results(
         dev, cmdbuf, mesh_pool, StartElement, ElementCount, buffer,
         buffer_base + DestinationOffset + D3D12_QUERY_STAT_MSPRIMITIVES_OFFSET,
         result_size);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend copy mesh primitives query results failed",
                        "%s: command list %p: backend cmd_copy_query_results "
                        "returned HRESULT 0x%08lx (heap %p, mesh primitives "
                        "pool %p, first=%u, count=%u, buffer %p, offset=%llu, "
                        "stride=%llu), the resolve is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                        hQueryHeap.pDrvPrivate, mesh_pool,
                        (unsigned)StartElement, (unsigned)ElementCount, buffer,
                        (unsigned long long)(DestinationOffset +
                                             D3D12_QUERY_STAT_MSPRIMITIVES_OFFSET),
                        (unsigned long long)result_size);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return;
      }
      d3d12_log_verbose("%s: command list %p: resolved %u mesh primitives "
                        "result(s): heap %p first=%u, buffer %p offset=%llu "
                        "stride=%llu",
                        entry, hCommandList.pDrvPrivate, (unsigned)ElementCount,
                        hQueryHeap.pDrvPrivate, (unsigned)StartElement, buffer,
                        (unsigned long long)(DestinationOffset +
                                             D3D12_QUERY_STAT_MSPRIMITIVES_OFFSET),
                        (unsigned long long)result_size);
   }
   d3d12_log_verbose("%s: command list %p: resolved %u result(s): heap %p "
                     "first=%u, buffer %p offset=%llu stride=%llu",
                     entry, hCommandList.pDrvPrivate, (unsigned)ElementCount,
                     hQueryHeap.pDrvPrivate, (unsigned)StartElement, buffer,
                     (unsigned long long)DestinationOffset,
                     (unsigned long long)result_size);
}

/* ---- 渲染通道的两个钩子 ---------------------------------------------------- */

bool
d3d12_cmd_query_pass_open(D3D12DDI_HCOMMANDLIST hCommandList,
                          struct d3d12_device *dev, void *cmdbuf)
{
   static const char entry[] = "d3d12_cmd_query_pass_open";
   struct d3d12_cmd_list *list = NULL;
   struct d3d12_cmd_query_tables *tables;
   uint32_t slots;
   uint32_t group;

   tables = query_tables(entry, hCommandList, &list);
   if (tables == NULL || tables->active_count == 0)
      return true;

   /* 段落在刚开成（或重开成）的通道里：多视图通道按掩码的位数取连续槽，其余取
    * 一个。掩码从通道状态取（调用方在开成之后、调钩子之前已经写下）。绑定相同、
    * 通道已经开着的请求同样走到这里，已经开始的段不动。 */
   slots = query_segment_slot_count(d3d12_cmd_list_pass_rw(list));
   for (group = 0; group < D3D12_CMD_QUERY_GROUPS; group++) {
      if (!query_group_begin(entry, hCommandList, list, dev, cmdbuf, tables,
                             group, slots))
         return false;
   }
   return true;
}

bool
d3d12_cmd_query_pass_close(D3D12DDI_HCOMMANDLIST hCommandList,
                           struct d3d12_device *dev, void *cmdbuf)
{
   static const char entry[] = "d3d12_cmd_query_pass_close";
   struct d3d12_cmd_query_tables *tables;
   uint32_t group;

   tables = query_tables(entry, hCommandList, NULL);
   if (tables == NULL)
      return true;

   for (group = 0; group < D3D12_CMD_QUERY_GROUPS; group++) {
      if (!query_group_end(entry, hCommandList, dev, cmdbuf, tables, group))
         return false;
   }
   return true;
}

bool
d3d12_cmd_query_close(D3D12DDI_HCOMMANDLIST hCommandList,
                      struct d3d12_cmd_list *list, struct d3d12_device *dev,
                      void *cmdbuf, const char *entry)
{
   struct d3d12_cmd_query_tables *tables;
   uint32_t group;

   tables = query_tables(entry, hCommandList, NULL);
   if (tables == NULL)
      return true;

   /* 各组的共用段结束（组里每条查询各记一项待汇集）。 */
   for (group = 0; group < D3D12_CMD_QUERY_GROUPS; group++) {
      if (!query_group_end(entry, hCommandList, dev, cmdbuf, tables, group))
         return false;
   }

   /* 关闭时还活动的查询：按 EndQuery 的规则结束并写一行原因——没有被任何一段
    * 覆盖过的记一项零项，随后删去活动查询。共用段已经结束，不再开新段。逐条
    * 处理到表空为止。 */
   while (tables->active_count > 0) {
      struct d3d12_cmd_query_active *active = &tables->active[0];

      D3D12_LOG_ONCE("query not ended before close",
                     "%s: command list %p: occlusion query heap %p index=%u "
                     "was not ended before close, it is ended now",
                     entry, hCommandList.pDrvPrivate, (const void *)active->heap,
                     (unsigned)active->index);
      if (!active->covered) {
         if (!query_zero_item(entry, hCommandList, tables, active))
            return false;
      }
      query_active_remove(tables, 0);
   }

   return d3d12_cmd_query_gather(hCommandList, list, dev, cmdbuf, entry);
}

/* ---- 汇集 ------------------------------------------------------------------ */

/* 待汇集表的排序：先按堆对象的地址、再按下标，同一下标的段再按池与槽排。汇集
 * 按这个次序给各段编号、按堆分组派发（指针的次序本身不重要，只要同一堆的项
 * 相邻；同一下标的段按池与槽排好，同一池连续的槽才能合成一次复制）。 */
static int
query_pending_compare(const void *a, const void *b)
{
   const struct d3d12_cmd_query_pending *pa = a;
   const struct d3d12_cmd_query_pending *pb = b;

   if (pa->heap != pb->heap)
      return (uintptr_t)pa->heap < (uintptr_t)pb->heap ? -1 : 1;
   if (pa->index != pb->index)
      return pa->index < pb->index ? -1 : 1;
   if (pa->pool != pb->pool)
      return (uintptr_t)pa->pool < (uintptr_t)pb->pool ? -1 : 1;
   if (pa->slot != pb->slot)
      return pa->slot < pb->slot ? -1 : 1;
   return 0;
}

bool
d3d12_cmd_query_gather(D3D12DDI_HCOMMANDLIST hCommandList,
                       struct d3d12_cmd_list *list, struct d3d12_device *dev,
                       void *cmdbuf, const char *entry)
{
   struct d3d12_cmd_query_tables *tables;
   struct d3d12_cmd_pool *pool;
   void *results_buffer = NULL;
   void *entries_buffer = NULL;
   uint64_t results_offset = 0;
   uint64_t results_address = 0;
   uint64_t entries_offset = 0;
   uint64_t entries_address = 0;
   uint64_t results_bytes;
   uint64_t results_cursor;
   uint64_t entries_bytes;
   uint64_t uploaded;
   uint64_t entries_total;
   uint32_t i;
   uint32_t entry_count;
   uint32_t groups_x = 0;
   uint32_t groups_y = 0;
   HRESULT hr;

   if (list == NULL) {
      D3D12_LOG_ONCE("query gather without a list",
                     "%s: command list %p: the list object is NULL, the query "
                     "gather is not recorded", entry, hCommandList.pDrvPrivate);
      return false;
   }
   tables = query_tables(entry, hCommandList, NULL);
   if (tables == NULL)
      return true;
   if (tables->pending_count == 0)
      return true;

   pool = d3d12_cmd_list_pool(list);
   if (pool == NULL) {
      D3D12_LOG_ONCE("query gather without a command pool",
                     "%s: command list %p: the list has no command pool, the "
                     "%u pending query segment(s) are not gathered",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned)tables->pending_count);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_copy_query_results == NULL ||
       dev->backend->cmd->cmd_update_buffer == NULL ||
       dev->backend->cmd->cmd_barrier == NULL) {
      D3D12_LOG_ONCE("no query gather backend",
                     "%s: command list %p: this build has no query gather "
                     "backend (copy query results=%u, update buffer=%u, "
                     "barrier=%u), the %u pending query segment(s) are not "
                     "gathered",
                     entry, hCommandList.pDrvPrivate,
                     dev->backend != NULL &&
                        dev->backend->cmd->cmd_copy_query_results != NULL ? 1u : 0u,
                     dev->backend != NULL &&
                        dev->backend->cmd->cmd_update_buffer != NULL ? 1u : 0u,
                     dev->backend != NULL && dev->backend->cmd->cmd_barrier != NULL
                        ? 1u : 0u,
                     (unsigned)tables->pending_count);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }

   /* 各段的结果复制进临时缓冲：每段占"字段数 × 8"字节，字段数按堆取 1（遮挡与
    * 二值遮挡）或 2（流输出统计）。这里按每段两项字段预留，是所需的上限；
    * 实际的段数按堆分组排，各组的起点按"组内段数 × 字段数 × 8"累加（下面两处
    * 循环同一算法）。 */
   results_bytes = (uint64_t)tables->pending_count *
                   D3D12_CMD_QUERY_SO_FIELDS * D3D12_CMD_QUERY_FIELD_BYTES;
   hr = d3d12_cmd_pool_scratch(pool, results_bytes,
                               D3D12_CMD_QUERY_RESULT_ALIGN, &results_buffer,
                               &results_offset, &results_address);
   if (FAILED(hr) || results_buffer == NULL) {
      D3D12_LOG_ONCE("query gather results scratch",
                     "%s: command list %p: command pool %p could not provide "
                     "the %llu-byte query result scratch (HRESULT 0x%08lx), "
                     "the query gather is not recorded",
                     entry, hCommandList.pDrvPrivate, (const void *)pool,
                     (unsigned long long)results_bytes,
                     (unsigned long)(FAILED(hr) ? hr : E_FAIL));
      d3d12_cmd_list_backend_failed(hCommandList, FAILED(hr) ? hr : E_FAIL);
      return false;
   }

   /* 汇集表一项 16 字节，最多与段数一样多（每个 (堆, 下标) 一项）。 */
   entries_bytes = (uint64_t)tables->pending_count *
                   sizeof(struct d3d12_internal_query_gather_entry);
   hr = d3d12_cmd_pool_scratch(pool, entries_bytes,
                               D3D12_CMD_QUERY_ENTRY_ALIGN, &entries_buffer,
                               &entries_offset, &entries_address);
   if (FAILED(hr) || entries_buffer == NULL) {
      D3D12_LOG_ONCE("query gather entry scratch",
                     "%s: command list %p: command pool %p could not provide "
                     "the %llu-byte query gather entry scratch (HRESULT "
                     "0x%08lx), the query gather is not recorded",
                     entry, hCommandList.pDrvPrivate, (const void *)pool,
                     (unsigned long long)entries_bytes,
                     (unsigned long)(FAILED(hr) ? hr : E_FAIL));
      d3d12_cmd_list_backend_failed(hCommandList, FAILED(hr) ? hr : E_FAIL);
      return false;
   }

   /* 宿主机上的表：留在列表里复用，后端的 cmd_update_buffer 在录制时同步
    * 复制，内容在调用返回后即可失效。 */
   if (tables->gather_entry_capacity < tables->pending_count) {
      uint32_t capacity = tables->gather_entry_capacity == 0
                             ? 4 : tables->gather_entry_capacity;
      struct d3d12_internal_query_gather_entry *grown;

      while (capacity < tables->pending_count)
         capacity *= 2;
      grown = realloc(tables->gather_entries, (size_t)capacity * sizeof(*grown));
      if (grown == NULL) {
         D3D12_LOG_ONCE("no host memory for the query gather table",
                        "%s: command list %p: cannot grow the query gather "
                        "table to %u entries, HRESULT 0x%08lx",
                        entry, hCommandList.pDrvPrivate, (unsigned)capacity,
                        (unsigned long)E_OUTOFMEMORY);
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return false;
      }
      tables->gather_entries = grown;
      tables->gather_entry_capacity = capacity;
   }

   qsort(tables->pending, (size_t)tables->pending_count,
         sizeof(*tables->pending), query_pending_compare);

   /* 按堆分组：组内逐 (堆, 下标) 记一项汇集表的表项，并把该下标的各段结果复制
    * 进临时缓冲（同一池连续的槽合成一次）。组内各下标的结果号从 0 起（着色器的
    * 索引按组的起点算），组与组按各自的字段数紧接排列。 */
   results_cursor = 0;
   entry_count = 0;
   i = 0;
   while (i < tables->pending_count) {
      struct d3d12_query_heap *heap = tables->pending[i].heap;
      uint32_t fields = query_heap_field_count(heap);
      uint64_t stride = (uint64_t)fields * D3D12_CMD_QUERY_FIELD_BYTES;
      uint64_t group_offset = results_cursor;
      uint32_t group_first = 0;

      while (i < tables->pending_count && tables->pending[i].heap == heap) {
         uint32_t index = tables->pending[i].index;
         uint32_t item_first = group_first;

         while (i < tables->pending_count &&
                tables->pending[i].heap == heap &&
                tables->pending[i].index == index) {
            uint32_t run = 1;
            uint64_t result_offset;

            /* 零项（池为空）：不复制、不占结果号，这个下标的个数里不计它；只有
             * 零项的下标个数为 0，着色器写 0。 */
            if (tables->pending[i].pool == NULL) {
               i++;
               continue;
            }
            while (i + run < tables->pending_count &&
                   tables->pending[i + run].heap == heap &&
                   tables->pending[i + run].index == index &&
                   tables->pending[i + run].pool == tables->pending[i].pool &&
                   tables->pending[i + run].slot ==
                      tables->pending[i].slot + run)
               run++;

            result_offset = results_offset + group_offset +
                            (uint64_t)group_first * stride;
            hr = dev->backend->cmd->cmd_copy_query_results(
               dev, cmdbuf, tables->pending[i].pool, tables->pending[i].slot,
               run, results_buffer, result_offset, stride);
            if (FAILED(hr)) {
               D3D12_LOG_ONCE("backend copy query segments failed",
                              "%s: command list %p: backend "
                              "cmd_copy_query_results returned HRESULT 0x%08lx "
                              "(heap %p, index=%u, pool %p, first=%u, count=%u, "
                              "stride=%llu), the query gather is not recorded",
                              entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                              (const void *)heap, (unsigned)index,
                              tables->pending[i].pool,
                              (unsigned)tables->pending[i].slot, (unsigned)run,
                              (unsigned long long)stride);
               d3d12_cmd_list_backend_failed(hCommandList, hr);
               return false;
            }
            group_first += run;
            i += run;
         }

         tables->gather_entries[entry_count].dst_index = index;
         tables->gather_entries[entry_count].first = item_first;
         tables->gather_entries[entry_count].count = group_first - item_first;
         tables->gather_entries[entry_count].pad = 0;
         entry_count++;
      }
      results_cursor += (uint64_t)group_first * stride;
   }

   /* 上传汇集表（单次上限 65536 字节，超出分段）。表项 16 字节，上限是它的
    * 整数倍，分段之后每段都是完整的表项。 */
   entries_total = (uint64_t)entry_count *
                   sizeof(struct d3d12_internal_query_gather_entry);
   for (uploaded = 0; uploaded < entries_total;
        uploaded += D3D12_CMD_QUERY_UPDATE_MAX) {
      uint64_t remaining = entries_total - uploaded;
      uint64_t chunk = remaining < D3D12_CMD_QUERY_UPDATE_MAX
                          ? remaining : D3D12_CMD_QUERY_UPDATE_MAX;

      hr = dev->backend->cmd->cmd_update_buffer(
         dev, cmdbuf, entries_buffer, entries_offset + uploaded, chunk,
         (const unsigned char *)tables->gather_entries + uploaded);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend upload query gather table failed",
                        "%s: command list %p: backend cmd_update_buffer "
                        "returned HRESULT 0x%08lx (buffer %p, offset=%llu, "
                        "size=%llu), the query gather is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                        entries_buffer,
                        (unsigned long long)(entries_offset + uploaded),
                        (unsigned long long)chunk);
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
   }

   /* 复制与上传都是传输写，着色器从这两块缓冲读：屏障把传输写接到计算读。 */
   hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, D3D12_CMD_STAGE_ALL_TRANSFER,
                                  D3D12_CMD_ACCESS_TRANSFER_WRITE,
                                  D3D12_CMD_STAGE_COMPUTE_SHADER,
                                  D3D12_CMD_ACCESS_SHADER_READ);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("query gather barrier failed",
                     "%s: command list %p: backend cmd_barrier returned "
                     "HRESULT 0x%08lx before the gather dispatch, the query "
                     "gather is not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   /* 按堆分组各派发一次：每组的表项从这一堆的第一项开始，结果区从这一组的起点
    * 开始（与上面分组时按"组内段数 × 字段数 × 8"的累加同一算法），字段数取这
    * 一堆的。 */
   i = 0;
   entry_count = 0;
   results_cursor = 0;
   while (i < tables->pending_count) {
      struct d3d12_query_heap *heap = tables->pending[i].heap;
      struct d3d12_internal_query_gather_push push;
      uint32_t fields = query_heap_field_count(heap);
      uint32_t heap_entries = 0;
      uint32_t heap_segments = 0;

      while (i < tables->pending_count && tables->pending[i].heap == heap) {
         uint32_t index = tables->pending[i].index;

         heap_entries++;
         while (i < tables->pending_count &&
                tables->pending[i].heap == heap &&
                tables->pending[i].index == index) {
            /* 零项不占结果区，与上面复制时的计数同一算法。 */
            if (tables->pending[i].pool != NULL)
               heap_segments++;
            i++;
         }
      }

      if (!d3d12_internal_shader_groups(heap_entries, &groups_x, &groups_y)) {
         D3D12_LOG_ONCE("query gather thread count",
                        "%s: command list %p: %u query gather entries cannot "
                        "be covered by one internal shader dispatch, the query "
                        "gather is not recorded",
                        entry, hCommandList.pDrvPrivate, (unsigned)heap_entries);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }

      memset(&push, 0, sizeof(push));
      push.results = results_address + results_cursor;
      push.entries = entries_address +
                     (uint64_t)entry_count *
                        sizeof(struct d3d12_internal_query_gather_entry);
      push.heap = d3d12_query_heap_inline_address(heap);
      push.entry_count = heap_entries;
      push.field_count = fields;
      if (push.heap == 0) {
         D3D12_LOG_ONCE("query gather heap without a buffer address",
                        "%s: command list %p: query heap %p has no buffer GPU "
                        "address, the %u entry(ies) of this heap are not "
                        "gathered",
                        entry, hCommandList.pDrvPrivate, (const void *)heap,
                        (unsigned)heap_entries);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         return false;
      }
      hr = d3d12_internal_shader_dispatch_query_gather(
         hCommandList, list, dev, cmdbuf, entry, &push, groups_x, groups_y);
      if (FAILED(hr))
         return false; /* 派发助手已经报过列表错误。 */
      entry_count += heap_entries;
      results_cursor += (uint64_t)heap_segments * (uint64_t)fields *
                        D3D12_CMD_QUERY_FIELD_BYTES;
   }

   /* 着色器写堆的缓冲：屏障把计算写接到之后的传输复制（解析）与计算读写。 */
   hr = dev->backend->cmd->cmd_barrier(
      dev, cmdbuf, D3D12_CMD_STAGE_COMPUTE_SHADER,
      D3D12_CMD_ACCESS_SHADER_WRITE,
      D3D12_CMD_STAGE_ALL_TRANSFER | D3D12_CMD_STAGE_COMPUTE_SHADER,
      D3D12_CMD_ACCESS_TRANSFER_READ | D3D12_CMD_ACCESS_TRANSFER_WRITE |
         D3D12_CMD_ACCESS_SHADER_READ | D3D12_CMD_ACCESS_SHADER_WRITE);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("query gather barrier failed",
                     "%s: command list %p: backend cmd_barrier returned "
                     "HRESULT 0x%08lx after the gather dispatch, the query "
                     "gather is not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   d3d12_log_verbose("%s: command list %p: gathered %u query segment(s) into "
                     "%u heap entr(ies)",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned)tables->pending_count, (unsigned)entry_count);
   tables->pending_count = 0;
   return true;
}
