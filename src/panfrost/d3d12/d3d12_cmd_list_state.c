/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-LIST
 */

/*
 * 命令列表的状态层（模块文档 rk3588gpu-win/docs/d3d12/commands/command-lists/）：录制入口
 * 共用的解析、出错上报、列表内容的访问器与视频处理硬件段。生命周期（建、拆、复位、
 * 关闭）、选表与根参数入口在 d3d12_cmd_list.c；对象本身与钩子表在私有头
 * d3d12_cmd_list_state.h，只有这两个文件包含它。
 *
 * 命令列表表其余各项共用的入口（d3d12_cmd_list.h）：只存状态的先导（按转换表核对
 * 录制态并交出列表对象）、它的设备取用（输入装配的地址换算要设备上的查找表）、录制
 * 入口的解析（按转换表核对录制态并交出设备与当前命令缓冲）与后端失败的回报，根参
 * 数十六项、设渲染目标、输入装配三项、拷贝、屏障、查询、派发等各项的实现经它们取
 * 列表对象，不在各自的文件里重复状态核对。两个公共解析回真之前结束开着的渲染通道
 * （渲染通道的推断在 d3d12_cmd_pass.c）：拷贝、屏障、派发、立即写入与时间戳等写入
 * 命令缓冲的命令不能落在通道里。派发（d3d12_cmd_dispatch.c）与绘制
 * （d3d12_cmd_draw.c）经本文件的派发与绘制解析取列表对象，读存下的管线状态与根参
 * 数状态、按重绑的记账决定要不要重新绑编译结果；谓词（d3d12_cmd_predicate.c）、
 * 渲染通道、显式通道、渲染目标、输入装配、流输出与遮挡查询的状态都经本文件的访问
 * 器交给各自的模块。
 *
 * 错误回报：复位阶段的失败与录制中的后端失败都经运行时的
 * pfnSetCommandListErrorCb(hRTCommandList, hr) 交给运行时（d3d12_cmd_list_report_error，
 * 复位一侧在 d3d12_cmd_list.c 直接调它）；录制中的失败经
 * d3d12_cmd_list_enter_error 进入出错态，每张列表每次录制只报一次，出错态保持到关
 * 闭。每个拒绝写出对象、字段与取值，同一原因只在第一次出现时写出、之后计数
 * （tasks/process.md 第 4 节）。
 *
 * 待建批（RK_D3D12_RT_BATCH 为 1 时的光追构建，d3d12_rt_batch.h）：别的写命令缓冲
 * 的入口在交出列表之前经 d3d12_cmd_list_rt_batch_flush 冲刷（构建入口自己取列表时
 * 不冲刷，见 d3d12_cmd_list_build_target），池销毁丢弃；批的建立、关闭时的冲刷与
 * 复位、销毁的丢弃在 d3d12_cmd_list.c。ETW 标记的数据经 d3d12_cmd_list_marker_view
 * 交给提交入口（d3d12_marker.h，模块文档 integration/etw-markers/）。
 *
 * 本文件不点名调用、也不取址任何录制模块（渲染通道、显式通道、光追构建、命令包、
 * 绘制等）的函数，也不调 d3d12_cmd_list.c：对它们的 13 处调用（结束通道、兑现待清、
 * 通道与显式通道复位、清待建批、命令包出错、图形状态置脏）一律经 list->hooks 的
 * 钩子表（d3d12_cmd_list_state.h），实参与次序与点名调用时相同。本文件只调命令池、
 * 根参数、查询堆、资源、保留资源与日志几个服务模块。
 */

#include "d3d12_cmd_list_state.h"

#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_cmd_so.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_marker.h"
#include "d3d12_query_heap.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_rt_backend.h"
#include "d3d12_rt_batch.h"

/* 换命令缓冲之后清空按命令缓冲记的状态，查询堆与列表级状态保留。 */
static void
cmd_list_invalidate_cmdbuf_state(struct d3d12_cmd_list *list)
{
   list->compute_bound = NULL;
   list->gfx_bound = NULL;
   list->gfx_variant = 0u;
   list->rt_bound = NULL;
   list->rt_stack = 0u;
   d3d12_cmd_root_invalidate(&list->root_heaps, &list->root_state);
   d3d12_cmd_root_invalidate(&list->root_heaps, &list->gfx_root_state);
   list->hooks->pass_reset(&list->pass);
   if (list->draw_state != NULL) {
      list->hooks->draw_dirty_graphics(list);
      list->draw_state->ds_write_set = false;
      list->draw_state->vaf_set = false;
      list->draw_state->scissor_area_width = 0u;
      list->draw_state->scissor_area_height = 0u;
   }
}

/* 经核心层回调把列表的错误交给运行时（pfnSetCommandListErrorCb，
 * D3D12DDI_HRTCOMMANDLIST 加 HRESULT）。回调缺失时只写一行原因：本档没有核心
 * 层回调表，运行时也收不到错误。 */
void
d3d12_cmd_list_report_error(const struct d3d12_cmd_list *list, HRESULT hr)
{
   if (list->dev->um_callbacks.pfnSetCommandListErrorCb != NULL)
      list->dev->um_callbacks.pfnSetCommandListErrorCb(
         list->h_rt_command_list, hr);
   else
      D3D12_LOG_ONCE("no pfnSetCommandListErrorCb",
                     "pfnSetCommandListErrorCb: cannot report HRESULT 0x%08lx "
                     "for command list %p: the core layer callback table has "
                     "no pfnSetCommandListErrorCb",
                     (unsigned long)hr, (const void *)list);
}

/* 进入出错态（转换表：录制态的后端失败接受，出错态的重复失败被拒即无事）。
 * 每张列表每次录制只报一次：报过就不再调回调。 */
void
d3d12_cmd_list_enter_error(struct d3d12_cmd_list *list, HRESULT hr)
{
   enum d3d12_cmd_list_state next;

   if (!d3d12_cmd_list_transition(list->state, D3D12_CMD_LIST_EVENT_FAIL, &next))
      return;
   list->state = next;
   /* Bundle 列表的命令包跟着进入出错态：此后的追加被拒，已经录进的包保留。 */
   if (cmd_list_is_bundle(list))
      list->hooks->bundle_fail(&list->bundle);
   if (!list->error_reported) {
      list->error_reported = true;
      D3D12_LOG_ONCE("command list error reported",
                     "pfnSetCommandListErrorCb: command list %p entered the "
                     "error state: HRESULT 0x%08lx, closed stays false",
                     (void *)list, (unsigned long)hr);
      d3d12_cmd_list_report_error(list, hr);
   }
}

/* ---- 录制入口共用的解析：取列表、核对状态、Bundle 的允许清单 -------------- */

/* Bundle 上允许、且本驱动在直接列表上已实现的录制入口（编程指南
 * recording-command-lists-and-bundles.md 的调用表：Bundle 一列为 Valid）。
 *
 * 表中其余入口在 Bundle 上被运行时丢弃，本驱动在 cmd_list_record_target 里写一
 * 次原因、不录：清除、拷贝、丢弃、屏障、解析、谓词、两种查询、SOSetTargets、
 * 设渲染目标、视口与裁剪框、设标记、清根参数等。表里有而本驱动在直接列表上还
 * 是桩的（两项着色率与 SetSamplePositions）不到这里：桩入口本身不录命令。
 *
 * 光线追踪的两项也在表里（pfnSetPipelineState1 与 pfnDispatchRays）：编程指南的
 * 调用表与光线追踪规范写明两者在 Bundle 上可用
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5011]、
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:5032]。两个入口在核对录制态之
 * 后先交 d3d12_cmd_bundle.h 的录制函数录成命令包（d3d12_cmd_rays.c），不是
 * Bundle 时才落到直接列表的录制。 */
static bool
cmd_list_entry_on_bundle(const char *entry)
{
   static const char *const allowed[] = {
      "pfnDrawInstanced",
      "pfnDrawIndexedInstanced",
      "pfnDispatch",
      "pfnExecuteIndirect",
      "pfnIaSetTopology",
      "pfnIASetVertexBuffers",
      "pfnIASetIndexBuffer",
      "pfnOmSetBlendFactor",
      "pfnOMSetDepthBounds",
      "pfnOmSetStencilRef",
      "pfnOmSetFrontAndBackStencilRef",
      "pfnRSSetDepthBias",
      "pfnIASetIndexBufferStripCutValue",
      "pfnSetViewInstanceMask",
      "pfnSetPipelineState",
      "pfnSetDescriptorHeaps",
      "pfnSetGraphicsRootSignature",
      "pfnSetGraphicsRootDescriptorTable",
      "pfnSetGraphicsRoot32BitConstant",
      "pfnSetGraphicsRoot32BitConstants",
      "pfnSetGraphicsRootConstantBufferView",
      "pfnSetGraphicsRootShaderResourceView",
      "pfnSetGraphicsRootUnorderedAccessView",
      "pfnSetComputeRootSignature",
      "pfnSetComputeRootDescriptorTable",
      "pfnSetComputeRoot32BitConstant",
      "pfnSetComputeRoot32BitConstants",
      "pfnSetComputeRootConstantBufferView",
      "pfnSetComputeRootShaderResourceView",
      "pfnSetComputeRootUnorderedAccessView",
      "pfnWriteBufferImmediate",
      "pfnSetPipelineState1",
      "pfnDispatchRays",
   };
   size_t i;

   for (i = 0; i < sizeof(allowed) / sizeof(allowed[0]); i++) {
      if (strcmp(entry, allowed[i]) == 0)
         return true;
   }
   return false;
}

/* 录制入口的状态解析，四个对外解析函数（d3d12_cmd_list.h）与设管线状态、设
 * 标记共用这一份：取对象 → 按转换表核对录制态 → 出错态静默返回 → end_pass 为
 * 真时结束开着的渲染通道 → flush_batch 为真时把待建批一次交出（构建入口自己
 * 取列表时不冲刷，见 d3d12_cmd_list_build_target）。拒绝行以调用方交来的入口
 * 名开头，"只写第一次"的调用点也取入口名：不同入口以同一原因被拒时各写一行，
 * 日志里看得出是哪个入口。 */
static struct d3d12_cmd_list *
cmd_list_record_target(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                       bool end_pass, bool flush_batch)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);
   enum d3d12_cmd_list_state next;
   HRESULT hr;

   if (entry == NULL)
      entry = "command list entry";
   if (list == NULL) {
      d3d12_log_once(entry, "command list not created",
                     "%s: command list %p was not created (magic 0x%08x), "
                     "the call is rejected",
                     entry, hCommandList.pDrvPrivate,
                     cmd_list_magic_of(hCommandList));
      return NULL;
   }

   /* 转换表：已建与已关闭的录制入口被拒；出错态按"忽略"接受，下一状态不是
    * 录制态，调用方看回值就知道这一次调用没有产生效果，不写行。 */
   if (!d3d12_cmd_list_transition(list->state, D3D12_CMD_LIST_EVENT_RECORD,
                                  &next)) {
      d3d12_log_once(entry, "rejected by state",
                     "%s: command list %p is %s, the call is rejected",
                     entry, (void *)list, cmd_list_state_name(list->state));
      return NULL;
   }
   if (next != D3D12_CMD_LIST_STATE_RECORDING)
      return NULL;

   /* Bundle 上只接受编程指南允许的入口：其余入口运行时本来就丢弃，本驱动在这
    * 里写一次原因（同一入口只写第一次）后按"不录"返回。Bundle 不建命令缓冲，
    * 下面结束通道、兑现待清与冲刷待建批三步对它没有意义，允许的入口也在这一步
    * 之前返回。 */
   if (cmd_list_is_bundle(list) && !cmd_list_entry_on_bundle(entry)) {
      d3d12_log_once(entry, "not allowed on a bundle",
                     "%s: bundle command list %p: this call is not allowed on "
                     "a bundle (the runtime drops it), nothing is recorded",
                     entry, (void *)list);
      return NULL;
   }

   /* 写入命令缓冲的命令不能落在渲染通道里：回列表之前结束开着
    * 的通道。结束失败（后端失败，列表进出错态）回空，调用方不再往下走。 */
   if (end_pass && !list->hooks->pass_end(&list->pass, hCommandList,
                                          list->dev, list->cmdbuf))
      return NULL;
   /* 写入命令缓冲的命令之前兑现全部待清（d3d12_cmd_pass.h）：被清的子资源
    * 要被这条命令读或写时，清除必须已经落在它之前。兑现失败（后端失败，列表
    * 进出错态）回空。 */
   if (end_pass && !list->hooks->pass_flush_pending(&list->pass, hCommandList,
                                                    list->dev, list->cmdbuf))
      return NULL;
   /* 待建批在别的写命令缓冲的命令之前一次交出（RK_D3D12_RT_BATCH 为 1 时才
    * 非空；d3d12_rt_batch.h）。绘制的解析（end_pass 为假）不结束通道：通道
    * 开着时开通道的那一步已经冲刷过批，此刻批必空，这里只在通道没开时冲刷。
    * 冲刷失败（后端失败，列表进出错态）回空。 */
   if (flush_batch && (end_pass || !list->pass.open)) {
      hr = d3d12_cmd_list_rt_batch_flush(list, entry, entry);
      if (FAILED(hr))
         return NULL;
   }
   return list;
}

/* 只存状态的录制入口：不结束渲染通道，不取设备与命令缓冲。 */
struct d3d12_cmd_list *
d3d12_cmd_list_bind_target(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry)
{
   return cmd_list_record_target(hCommandList, entry, false, false);
}

/* 只存状态的入口在绑定之外还要设备对象时的取用（d3d12_cmd_list.h）：输入装
 * 配的地址换算要设备上的查找表。list 为空或没有建出回空。 */
struct d3d12_device *
d3d12_cmd_list_bind_device(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->dev;
}

/* ---- 命令列表表其余各项共用的入口 ------------------------------------------ */

bool
d3d12_cmd_list_recording_target(D3D12DDI_HCOMMANDLIST hCommandList,
                                const char *entry,
                                struct d3d12_device **out_dev,
                                void **out_cmdbuf)
{
   return d3d12_cmd_list_dispatch_target(hCommandList, entry, out_dev,
                                         out_cmdbuf) != NULL;
}

void
d3d12_cmd_list_backend_failed(D3D12DDI_HCOMMANDLIST hCommandList, HRESULT hr)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);

   if (list == NULL) {
      D3D12_LOG_ONCE("backend failure to a list not created",
                     "command list %p was not created (magic 0x%08x), the "
                     "backend failure is not reported",
                     hCommandList.pDrvPrivate,
                     cmd_list_magic_of(hCommandList));
      return;
   }
   d3d12_cmd_list_enter_error(list, hr);
}

bool
d3d12_cmd_list_track_query_heap(D3D12DDI_HCOMMANDLIST hCommandList,
                                const char *entry,
                                struct d3d12_query_heap *heap)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);
   uint32_t i;

   if (list == NULL) {
      D3D12_LOG_ONCE("query heap tracked on a list not created",
                     "%s: command list %p was not created (magic 0x%08x), "
                     "query heap %p is not tracked",
                     entry, hCommandList.pDrvPrivate,
                     cmd_list_magic_of(hCommandList), (void *)heap);
      return false;
   }

   /* 已经认领过初始化的堆不再记（照 vkd3d-proton 的
    * d3d12_command_list_track_query_heap）；同一张列表里重复用到的堆只记一次。 */
   if (!d3d12_query_heap_needs_init(heap))
      return true;
   for (i = 0; i < list->submit.query_heap_count; i++) {
      if (list->query_heaps[i] == heap)
         return true;
   }

   if (list->submit.query_heap_count == list->query_heap_capacity) {
      uint32_t capacity = list->query_heap_capacity == 0
                             ? 4 : list->query_heap_capacity * 2;
      struct d3d12_query_heap **grown;

      grown = realloc(list->query_heaps, (size_t)capacity * sizeof(*grown));
      if (grown == NULL) {
         D3D12_LOG_ONCE("no host memory for the query heap list",
                        "%s: command list %p: cannot track query heap %p: no "
                        "host memory for %u entries, HRESULT 0x%08lx",
                        entry, (void *)list, (void *)heap, capacity,
                        (unsigned long)E_OUTOFMEMORY);
         return false;
      }
      list->query_heaps = grown;
      list->query_heap_capacity = capacity;
      list->submit.query_heaps = grown;
   }
   list->query_heaps[list->submit.query_heap_count++] = heap;
   return true;
}

bool
d3d12_cmd_list_track_reserved_write(D3D12DDI_HCOMMANDLIST hCommandList,
                                    const char *entry,
                                    const struct d3d12_resource *resource)
{
   struct d3d12_cmd_list *list;
   uint32_t i;

   /* 只有层级 2 才在交出之后清零页（层级 1 的 NULL 块读写未定义），其余层级与普通
    * 资源都不记。层级取设备上缓存的判定，每次只读一个原子量。句柄的合法性由入口
    * 随后的核对判定，这里只对建出的资源取字段。 */
   if (!d3d12_resource_is_created(resource) || !d3d12_reserved_is(resource))
      return true;
   list = cmd_list_from_handle(hCommandList);
   if (list == NULL)
      return true;
   if (d3d12_reserved_tiled_tier(list->dev) < D3D12DDI_TILED_RESOURCES_TIER_2)
      return true;
   for (i = 0; i < list->submit.reserved_write_count; i++) {
      if (list->reserved_writes[i] == resource)
         return true;
   }

   if (list->submit.reserved_write_count == list->reserved_write_capacity) {
      uint32_t capacity = list->reserved_write_capacity == 0
                             ? 4 : list->reserved_write_capacity * 2;
      const struct d3d12_resource **grown;

      grown = realloc((void *)list->reserved_writes,
                      (size_t)capacity * sizeof(*grown));
      if (grown == NULL) {
         /* 不静默丢掉记录：丢掉时这份资源的零页在交出之后不清，此后 NULL 块读到
          * 写进去的数据。列表进入出错态，关闭之后提交整批拒绝。 */
         D3D12_LOG_ONCE("no host memory for the reserved write list",
                        "%s: command list %p: cannot record reserved resource "
                        "%p as a write destination: no host memory for %u "
                        "entries, HRESULT 0x%08lx",
                        entry, (void *)list, (const void *)resource, capacity,
                        (unsigned long)E_OUTOFMEMORY);
         d3d12_cmd_list_enter_error(list, E_OUTOFMEMORY);
         return false;
      }
      list->reserved_writes = grown;
      list->reserved_write_capacity = capacity;
      list->submit.reserved_writes = grown;
   }
   list->reserved_writes[list->submit.reserved_write_count++] = resource;
   return true;
}

/* ---- 派发一族的录制入口与列表内容的访问器（D12-CMD-DISP） ------------------ */

struct d3d12_cmd_list *
d3d12_cmd_list_dispatch_target(D3D12DDI_HCOMMANDLIST hCommandList,
                               const char *entry, struct d3d12_device **out_dev,
                               void **out_cmdbuf)
{
   struct d3d12_cmd_list *list =
      cmd_list_record_target(hCommandList, entry, true, true);

   if (list == NULL)
      return NULL;
   *out_dev = list->dev;
   *out_cmdbuf = list->cmdbuf;
   return list;
}

struct d3d12_cmd_list *
d3d12_cmd_list_build_target(D3D12DDI_HCOMMANDLIST hCommandList,
                            const char *entry, struct d3d12_device **out_dev,
                            void **out_cmdbuf)
{
   /* 与派发同一规则，但不冲刷待建批：构建入口自己要把这一份攒进批（d3d12_rt_batch.h）。 */
   struct d3d12_cmd_list *list =
      cmd_list_record_target(hCommandList, entry, true, false);

   if (list == NULL)
      return NULL;
   *out_dev = list->dev;
   *out_cmdbuf = list->cmdbuf;
   return list;
}

bool
d3d12_cmd_list_rt_batch_enabled(const struct d3d12_cmd_list *list)
{
   return d3d12_cmd_list_is_created(list) && list->rt_batch_enabled;
}

HRESULT
d3d12_cmd_list_rt_batch_flush(struct d3d12_cmd_list *list, const char *entry,
                              const char *reason)
{
   struct d3d12_rt_build_args infos[D3D12_RT_BATCH_MAX];
   struct d3d12_rt_batch *batch;
   uint32_t count;
   uint32_t i;
   HRESULT hr;

   if (list == NULL || list->rt_batch == NULL || list->rt_batch->count == 0)
      return S_OK;
   batch = list->rt_batch;
   count = batch->count;

   /* 命令缓冲已不在可录状态（出错态、池销毁、关闭之后再复位之前）：批里的
    * 构建不能录进任何缓冲，丢弃。 */
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING || !list->cmdbuf_open ||
       list->cmdbuf == NULL) {
      list->hooks->rt_batch_clear(batch);
      return S_OK;
   }
   if (list->dev == NULL || list->dev->backend == NULL ||
       list->dev->backend->rt->cmd_rt_build == NULL) {
      D3D12_LOG_ONCE("no rt build backend for batch",
                     "%s: command list %p: this build has no raytracing "
                     "backend, %u pending raytracing build(s) are dropped, "
                     "report E_FAIL (0x80004005)",
                     entry != NULL ? entry : "command list entry", (void *)list,
                     (unsigned)count);
      list->hooks->rt_batch_clear(batch);
      d3d12_cmd_list_enter_error(list, E_FAIL);
      return E_FAIL;
   }

   /* 后端一次收 n 份：参数数组从批里逐份复制到栈上（args 里的 desc 与
    * postbuilds 仍指向批自己的存储，后端在调用期间读）。 */
   for (i = 0; i < count; i++)
      infos[i] = batch->entries[i].args;

   if (entry == NULL)
      entry = "command list entry";
   if (reason == NULL)
      reason = entry;
   d3d12_log("%s: command list %p: %u raytracing build(s) recorded in one call "
             "(%s)",
             entry, (void *)list, (unsigned)count, reason);

   hr = list->dev->backend->rt->cmd_rt_build(list->dev, list->cmdbuf, count, infos);
   list->hooks->rt_batch_clear(batch);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend batch build failed",
                     "%s: command list %p: backend cmd_rt_build returned "
                     "HRESULT 0x%08lx for %u raytracing build(s), the batch is "
                     "dropped",
                     entry, (void *)list, (unsigned long)hr, (unsigned)count);
      d3d12_cmd_list_enter_error(list, hr);
      return hr;
   }
   return S_OK;
}

const void *
d3d12_cmd_list_pipeline(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->pipeline;
}

void
d3d12_cmd_list_set_raytracing_pipeline_state(struct d3d12_cmd_list *list,
                                            const void *state_object)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   /* 与计算、图形的管线状态同一个槽位：后设者替换前者。 */
   list->pipeline = state_object;
   list->pipeline_is_raytracing = true;
}

const void *
d3d12_cmd_list_raytracing_pipeline(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list) || !list->pipeline_is_raytracing)
      return NULL;
   return list->pipeline;
}

void *
d3d12_cmd_list_rt_bound(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->rt_bound;
}

uint32_t
d3d12_cmd_list_rt_stack(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return 0;
   return list->rt_stack;
}

void
d3d12_cmd_list_rt_bound_set(struct d3d12_cmd_list *list, void *pipeline)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   list->rt_bound = pipeline;
}

void
d3d12_cmd_list_rt_stack_set(struct d3d12_cmd_list *list, uint32_t stack_size)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   list->rt_stack = stack_size;
}

struct d3d12_cmd_list *
d3d12_cmd_list_draw_target(D3D12DDI_HCOMMANDLIST hCommandList,
                           const char *entry, struct d3d12_device **out_dev,
                           void **out_cmdbuf)
{
   /* 不结束开着的渲染通道：绘制落在通道里，这是与派发、拷贝
    * 等录制入口的唯一分别。 */
   struct d3d12_cmd_list *list =
      cmd_list_record_target(hCommandList, entry, false, true);

   if (list == NULL)
      return NULL;
   *out_dev = list->dev;
   *out_cmdbuf = list->cmdbuf;
   return list;
}

const void *
d3d12_cmd_list_gfx_bound(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->gfx_bound;
}

unsigned
d3d12_cmd_list_gfx_variant(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return 0;
   return list->gfx_variant;
}

void
d3d12_cmd_list_gfx_bound_set(struct d3d12_cmd_list *list,
                             const void *pipeline, unsigned variant)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   list->gfx_bound = pipeline;
   list->gfx_variant = variant;
}

struct d3d12_root_heaps *
d3d12_cmd_list_root_heaps_rw(struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return &list->root_heaps;
}

struct d3d12_root_state *
d3d12_cmd_list_root_state_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->root_state;
}

struct d3d12_root_state *
d3d12_cmd_list_gfx_root_state_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->gfx_root_state;
}

const void *
d3d12_cmd_list_compute_bound(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->compute_bound;
}

void
d3d12_cmd_list_compute_bound_set(struct d3d12_cmd_list *list,
                                 const void *pipeline)
{
   if (!d3d12_cmd_list_is_created(list))
      return;
   list->compute_bound = pipeline;
}

struct d3d12_cmd_pool *
d3d12_cmd_list_pool(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return list->pool;
}

D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_cmd_list_queue_flags(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return (D3D12DDI_COMMAND_QUEUE_FLAGS)0;
   return list->submit.queue_flags;
}

bool
d3d12_cmd_list_marker_view(const struct d3d12_cmd_list *list,
                           struct d3d12_cmd_list_marker_view *out)
{
   if (out == NULL)
      return false;
   memset(out, 0, sizeof(*out));
   if (!d3d12_cmd_list_is_created(list))
      return false;
   out->h_rt_command_list = list->h_rt_command_list;
   if (list->markers == NULL || !list->markers->active)
      return true;
   out->high = (UINT32)list->markers->record.high;
   out->count = list->markers->record.count;
   out->lows = list->markers->record.low;
   out->allocation = list->markers->allocation;
   out->map = list->markers->map;
   out->history = list->markers->history;
   return true;
}

void
d3d12_cmd_list_pool_destroyed(struct d3d12_cmd_list *list,
                              const struct d3d12_cmd_pool *pool)
{
   if (!d3d12_cmd_list_is_created(list)) {
      D3D12_LOG_ONCE("pool destroyed for a list not created",
                     "pfnDestroyCommandPool: command pool %p was recording for "
                     "command list %p, which was not created, nothing is "
                     "cleared", (const void *)pool, (void *)list);
      return;
   }

   /* 命令缓冲随池一并收回：列表丢掉池与命令缓冲的指针，可提交对象不再列出
    * 命令缓冲；开着的渲染通道一并视为已关（它的命令在这条命令缓冲里）。 */
   list->pool = NULL;
   list->submit.pool = NULL;
   list->submit.pool_reset_gen = 0u;
   /* 池已销毁：列表自己记的"已 Close 未提交"标志清掉，不再回碰池的计数。 */
   list->submit.pool_closed_counted = false;
   list->cmdbuf = NULL;
   list->cmdbuf_open = false;
   cmd_list_reset_segments(list, NULL);
   list->submit.closed = false;
   list->hooks->pass_reset(&list->pass);
   /* 显式通道的解析清单在这条命令缓冲里的命令之后：随命令缓冲一并作废。 */
   list->hooks->rpass_reset(&list->rpass);
   /* 谓词的解析结果在这条命令缓冲里的池临时缓冲区里：随命令缓冲一并作废。 */
   d3d12_cmd_list_predicate_clear(list);
   /* 待建批的命令在这条命令缓冲里：随命令缓冲一并丢弃，不能录到已收回的缓冲
    * （d3d12_rt_batch.h）。 */
   list->hooks->rt_batch_clear(list->rt_batch);

   /* 录制态进入出错态，此后的录制入口按"忽略"接受，不再往已收回的命令缓冲里
    * 写。不经回调上报：错误标记置上，之后的后端失败也不再报。 */
   if (list->state == D3D12_CMD_LIST_STATE_RECORDING) {
      list->state = D3D12_CMD_LIST_STATE_ERROR;
      list->error_reported = true;
   }
   D3D12_LOG_ONCE("pool destroyed while recording",
                  "pfnDestroyCommandPool: command pool %p was destroyed while "
                  "command list %p was recording: the command list drops its "
                  "command buffer and is %s",
                  (const void *)pool, (void *)list,
                  cmd_list_state_name(list->state));
}

/* ---- 查询（只读，供单测使用） ---------------------------------------------- */

bool
d3d12_cmd_list_is_created(const struct d3d12_cmd_list *list)
{
   return list != NULL && list->magic == D3D12_CMD_LIST_MAGIC;
}

enum d3d12_cmd_list_state
d3d12_cmd_list_state(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return (enum d3d12_cmd_list_state)0;
   return list->state;
}

const struct d3d12_root_heaps *
d3d12_cmd_list_root_heaps(const struct d3d12_cmd_list *list)
{
   if (!d3d12_cmd_list_is_created(list))
      return NULL;
   return &list->root_heaps;
}

const struct d3d12_root_state *
d3d12_cmd_list_root_state(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->root_state;
}

const struct d3d12_root_state *
d3d12_cmd_list_gfx_root_state(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->gfx_root_state;
}

bool
d3d12_cmd_list_is_bundle(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return false;
   return cmd_list_is_bundle(list);
}

struct d3d12_cmd_bundle *
d3d12_cmd_list_bundle_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return cmd_list_is_bundle(list) ? &list->bundle : NULL;
}

/* ---- 渲染目标绑定快照的访问器（D12-RT-BIND） -------------------------------- */

struct d3d12_cmd_rt_targets *
d3d12_cmd_list_rt_targets_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return list->rt_targets;
}

void
d3d12_cmd_list_rt_targets_set(struct d3d12_cmd_list *list,
                              struct d3d12_cmd_rt_targets *targets)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return;
   list->rt_targets = targets;
}

const struct d3d12_cmd_rt_targets *
d3d12_cmd_list_rt_targets(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return list->rt_targets;
}

/* ---- 渲染通道状态的访问器（D12-RT-PASS） ------------------------------------ */

struct d3d12_cmd_pass *
d3d12_cmd_list_pass_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->pass;
}

/* ---- 显式渲染通道状态的访问器（D12-X12-RPASS） ------------------------------ */

struct d3d12_cmd_rpass_state *
d3d12_cmd_list_rpass_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->rpass;
}

const struct d3d12_cmd_rpass_state *
d3d12_cmd_list_rpass(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->rpass;
}

/* ---- 谓词状态（D12-QRY-PRED） ----------------------------------------------- */

struct d3d12_cmd_predicate *
d3d12_cmd_list_predicate_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->predicate;
}

const struct d3d12_cmd_predicate *
d3d12_cmd_list_predicate(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return &list->predicate;
}

void
d3d12_cmd_list_predicate_clear(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return;
   list->predicate.active = false;
   list->predicate.buffer = NULL;
   list->predicate.offset = 0;
}

/* ---- 流输出状态（d3d12_cmd_so.h） ------------------------------------------ */

struct d3d12_cmd_so_state *
d3d12_cmd_list_so_state_rw(D3D12DDI_HCOMMANDLIST hCommandList,
                           struct d3d12_cmd_list **out_list)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);

   if (out_list != NULL)
      *out_list = list;
   if (list == NULL)
      return NULL;
   return list->so;
}

struct d3d12_cmd_so_state *
d3d12_cmd_list_so_state_allocate(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);

   if (list == NULL)
      return NULL;
   if (list->so == NULL) {
      /* calloc 的清零就是初始状态：四个槽未绑定、变换反馈未活动。 */
      list->so = (struct d3d12_cmd_so_state *)calloc(1, sizeof(*list->so));
      if (list->so == NULL)
         return NULL;
   }
   return list->so;
}

/* ---- 遮挡查询的两张表（D12-QRY-OCC） ---------------------------------------- */

struct d3d12_cmd_query_tables *
d3d12_cmd_list_query_tables(D3D12DDI_HCOMMANDLIST hCommandList,
                            struct d3d12_cmd_list **out_list)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);

   if (out_list != NULL)
      *out_list = list;
   if (list == NULL)
      return NULL;
   return &list->query_tables;
}

/* ---- 输入装配状态的访问器（D12-DRAW-DRAW） ---------------------------------- */

struct d3d12_cmd_draw_state *
d3d12_cmd_list_draw_state_rw(struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return list->draw_state;
}

void
d3d12_cmd_list_draw_state_set(struct d3d12_cmd_list *list,
                              struct d3d12_cmd_draw_state *state)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return;
   list->draw_state = state;
}

const struct d3d12_cmd_draw_state *
d3d12_cmd_list_draw_state(const struct d3d12_cmd_list *list)
{
   if (list == NULL || list->magic != D3D12_CMD_LIST_MAGIC)
      return NULL;
   return list->draw_state;
}

/* ---- 视频处理硬件段（d3d12_vp_hw.c 调用） ---------------------------------- */

static HRESULT
cmd_list_switch_cmdbuf(D3D12DDI_HCOMMANDLIST hCommandList,
                       struct d3d12_cmd_list *list, void **out_cmdbuf)
{
   void *next_cmdbuf = NULL;
   HRESULT hr;

   *out_cmdbuf = NULL;
   /* 结束当前命令缓冲之前先关掉开着的渲染通道并兑现待清（出错态不再录待清）。 */
   list->hooks->pass_end(&list->pass, hCommandList, list->dev, list->cmdbuf);
   if (list->state == D3D12_CMD_LIST_STATE_RECORDING)
      list->hooks->pass_flush_pending(&list->pass, hCommandList, list->dev,
                                      list->cmdbuf);

   hr = d3d12_cmd_pool_recording_end(list->pool, list->cmdbuf);
   list->cmdbuf_open = false;
   if (FAILED(hr) || list->state != D3D12_CMD_LIST_STATE_RECORDING) {
      HRESULT fail_hr = FAILED(hr) ? hr : E_FAIL;

      d3d12_cmd_list_backend_failed(hCommandList, fail_hr);
      return fail_hr;
   }

   hr = d3d12_cmd_pool_acquire(list->pool, list, &next_cmdbuf);
   if (FAILED(hr)) {
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return hr;
   }

   list->cmdbuf = next_cmdbuf;
   list->cmdbuf_open = true;
   cmd_list_invalidate_cmdbuf_state(list);
   *out_cmdbuf = next_cmdbuf;
   return S_OK;
}

HRESULT
d3d12_cmd_list_vp_hw_seg_begin(D3D12DDI_HCOMMANDLIST hCommandList,
                               enum d3d12_vp_hw_kind kind, const void *proc,
                               const void *rec, size_t bytes,
                               void **out_cmdbuf)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);
   struct d3d12_vp_hw_seg *seg;
   void *fallback_cmdbuf = NULL;
   size_t hdr_bytes;
   HRESULT hr;

   if (out_cmdbuf != NULL)
      *out_cmdbuf = NULL;
   if (list == NULL || cmd_list_is_bundle(list)) {
      D3D12_LOG_ONCE("vp hw seg_begin invalid list",
                     "d3d12: video-hw seg_begin rejected: list %p invalid or "
                     "bundle",
                     hCommandList.pDrvPrivate);
      return E_INVALIDARG;
   }
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING || !list->cmdbuf_open ||
       list->pool == NULL) {
      if (list->state != D3D12_CMD_LIST_STATE_ERROR) {
         D3D12_LOG_ONCE("vp hw seg_begin state",
                        "d3d12: video-hw seg_begin rejected: list %p is %s",
                        (void *)list, cmd_list_state_name(list->state));
      }
      return list->state == D3D12_CMD_LIST_STATE_ERROR ? E_FAIL : E_INVALIDARG;
   }
   if (list->vp_hw_in_fallback) {
      D3D12_LOG_ONCE("vp hw seg_begin nested",
                     "d3d12: video-hw seg_begin rejected: list %p already "
                     "inside a segment",
                     (void *)list);
      d3d12_cmd_list_backend_failed(hCommandList, E_INVALIDARG);
      return E_INVALIDARG;
   }
   if ((kind != D3D12_VP_HW_RGA3 && kind != D3D12_VP_HW_IEP2) ||
       (bytes != 0u && rec == NULL)) {
      D3D12_LOG_ONCE("vp hw seg_begin args",
                     "d3d12: video-hw seg_begin rejected: kind=%d bytes=%zu",
                     (int)kind, bytes);
      return E_INVALIDARG;
   }

   /* 先从命令池的 CPU 内存区配好段记录、段表与主线命令缓冲数组的扩容空间；
    * 失败时不切当前命令缓冲，按后端失败上报。 */
   hdr_bytes = (sizeof(*seg) + 15u) & ~(size_t)15u;
   if (bytes > SIZE_MAX - hdr_bytes) {
      d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
      return E_OUTOFMEMORY;
   }
   seg = (struct d3d12_vp_hw_seg *)d3d12_cmd_pool_cpu_alloc(
      list->pool, hdr_bytes + bytes, 16u);
   if (seg == NULL) {
      D3D12_LOG_ONCE("vp hw seg alloc failed",
                     "d3d12: video-hw seg_begin: list %p out of pool CPU memory "
                     "(%zu bytes)",
                     (void *)list, hdr_bytes + bytes);
      d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
      return E_OUTOFMEMORY;
   }
   memset(seg, 0, sizeof(*seg));
   seg->kind = kind;
   seg->proc = proc;
   seg->before = list->submit.cmdbuf_count;
   seg->rec_bytes = bytes;
   if (bytes != 0u) {
      void *dst = (uint8_t *)seg + hdr_bytes;

      memcpy(dst, rec, bytes);
      seg->rec = dst;
   }

   if (list->submit.vp_hw_seg_count == list->vp_hw_seg_capacity) {
      uint32_t new_cap =
         list->vp_hw_seg_capacity == 0u ? 4u : list->vp_hw_seg_capacity * 2u;
      const struct d3d12_vp_hw_seg **new_segs;

      if (new_cap <= list->vp_hw_seg_capacity ||
          (size_t)new_cap > SIZE_MAX / sizeof(*new_segs)) {
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return E_OUTOFMEMORY;
      }
      new_segs = (const struct d3d12_vp_hw_seg **)d3d12_cmd_pool_cpu_alloc(
         list->pool, (size_t)new_cap * sizeof(*new_segs), 8u);
      if (new_segs == NULL) {
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return E_OUTOFMEMORY;
      }
      if (list->submit.vp_hw_seg_count != 0u) {
         memcpy(new_segs, list->vp_hw_segs,
                (size_t)list->submit.vp_hw_seg_count * sizeof(*new_segs));
      }
      list->vp_hw_segs = new_segs;
      list->vp_hw_seg_capacity = new_cap;
      list->submit.vp_hw_segs = new_segs;
   }

   /* 从单槽快路径扩容主线数组（至少能容纳 seg_end 即将追加的下一条主线命令缓
    * 冲，避免 seg_end 再走 CPU 内存分配）。 */
   if (list->submit.cmdbuf_count >= list->cmdbuf_capacity) {
      uint32_t new_cap =
         list->cmdbuf_capacity < 4u ? 4u : list->cmdbuf_capacity * 2u;
      void **new_arr;

      if (new_cap <= list->cmdbuf_capacity ||
          (size_t)new_cap > SIZE_MAX / sizeof(*new_arr)) {
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return E_OUTOFMEMORY;
      }
      new_arr = (void **)d3d12_cmd_pool_cpu_alloc(
         list->pool, (size_t)new_cap * sizeof(*new_arr), 8u);
      if (new_arr == NULL) {
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return E_OUTOFMEMORY;
      }
      if (list->submit.cmdbuf_count != 0u) {
         memcpy(new_arr, list->submit.cmdbufs,
                (size_t)list->submit.cmdbuf_count * sizeof(*new_arr));
      }
      list->cmdbuf_array = new_arr;
      list->cmdbuf_capacity = new_cap;
      list->submit.cmdbufs = new_arr;
   }

   hr = cmd_list_switch_cmdbuf(hCommandList, list, &fallback_cmdbuf);
   if (FAILED(hr))
      return hr;

   seg->fallback_cmdbuf = fallback_cmdbuf;
   list->vp_hw_segs[list->submit.vp_hw_seg_count++] = seg;
   list->submit.vp_hw_segs = list->vp_hw_segs;
   list->vp_hw_in_fallback = true;
   if (out_cmdbuf != NULL)
      *out_cmdbuf = fallback_cmdbuf;
   return S_OK;
}

HRESULT
d3d12_cmd_list_vp_hw_seg_end(D3D12DDI_HCOMMANDLIST hCommandList)
{
   struct d3d12_cmd_list *list = cmd_list_from_handle(hCommandList);
   void *next_cmdbuf = NULL;
   HRESULT hr;

   if (list == NULL || cmd_list_is_bundle(list)) {
      D3D12_LOG_ONCE("vp hw seg_end invalid list",
                     "d3d12: video-hw seg_end rejected: list %p invalid or "
                     "bundle",
                     hCommandList.pDrvPrivate);
      return E_INVALIDARG;
   }
   if (list->state != D3D12_CMD_LIST_STATE_RECORDING || !list->cmdbuf_open ||
       list->pool == NULL || !list->vp_hw_in_fallback) {
      if (list->state != D3D12_CMD_LIST_STATE_ERROR) {
         D3D12_LOG_ONCE("vp hw seg_end state",
                        "d3d12: video-hw seg_end rejected: list %p state=%s "
                        "in_fallback=%u",
                        (void *)list, cmd_list_state_name(list->state),
                        list->vp_hw_in_fallback ? 1u : 0u);
      }
      return list->state == D3D12_CMD_LIST_STATE_ERROR ? E_FAIL : E_INVALIDARG;
   }

   hr = cmd_list_switch_cmdbuf(hCommandList, list, &next_cmdbuf);
   if (FAILED(hr))
      return hr;

   list->cmdbuf_array[list->submit.cmdbuf_count++] = next_cmdbuf;
   list->submit.cmdbufs = list->cmdbuf_array;
   list->vp_hw_in_fallback = false;
   return S_OK;
}
