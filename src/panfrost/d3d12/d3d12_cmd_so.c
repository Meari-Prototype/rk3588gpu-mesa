/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-GTS-SO
 */

/*
 * 流输出的命令列表一侧（模块文档 rk3588gpu-win/docs/d3d12/gs-tess-so/stream-output/）：
 * 命令列表表下标 47 的 pfnSOSetTargets，以及三个录制钩子——换管线状态之前、绘制
 * 准备与通道将关。
 *
 * 规则见头文件 d3d12_cmd_so.h。本文件另做捕获窗口与计数缓冲的地址换算：GPU 地址
 * 经设备的地址查找表（d3d12_va_map.h）换成堆或保留缓冲的后端缓冲与其中的偏移，窗口
 * 大小截到条目的末尾与 32 位（后端的窗口大小是 32 位）。捕获窗口与填充大小两处都是
 * 写目的、都不要求资源带渲染目标、深度模板或无序访问标志：落在保留缓冲里时各记一次
 * 写记录（d3d12_cmd_list_track_reserved_write），层级 2 交出之后清它的零页。
 */

#include "d3d12_cmd_so.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_pipeline_gfx.h"
#include "d3d12_va_map.h"

#include <string.h>

/* 捕获窗口与填充大小的地址按 4 字节对齐：填充大小是 32 位字节数、偏移是 4 的
 * 倍数 [参考: ext-src/DirectX-Specs/d3d/CountersAndQueries.md:33-39、:57]。 */
#define D3D12_CMD_SO_ADDRESS_ALIGN 4u

void
d3d12_cmd_so_reset(struct d3d12_cmd_so_state *state)
{
   if (state == NULL)
      return;
   memset(state, 0, sizeof(*state));
}

/* 槽上的记录清成未绑定。 */
static void
cmd_so_slot_clear(struct d3d12_cmd_so_slot *slot)
{
   memset(slot, 0, sizeof(*slot));
}

/* 结束活动着的变换反馈：把开始时交下去的四个计数缓冲交回后端，状态改为未活动。
 * 没有活动时什么也不做、不调后端。失败按后端失败处理并回假，状态保持活动（调用
 * 方不录这一次绘制，或让通道保持开着）。 */
static bool
cmd_so_end(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
           struct d3d12_device *dev, void *cmdbuf,
           struct d3d12_cmd_so_state *state)
{
   HRESULT hr;

   if (!state->active)
      return true;
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_end_xfb == NULL) {
      D3D12_LOG_ONCE("so no end transform feedback backend",
                     "%s: command list %p: this build has no backend to end "
                     "transform feedback, the transform feedback stays active",
                     entry, hCommandList.pDrvPrivate);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_end_xfb(dev, cmdbuf, state->active_counters,
                                  state->active_counter_offsets);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("so end transform feedback failed",
                     "%s: command list %p: backend cmd_end_xfb returned HRESULT "
                     "0x%08lx (counter buffers %p, %p, %p, %p), the transform "
                     "feedback stays active",
                     entry, hCommandList.pDrvPrivate, (unsigned long)hr,
                     state->active_counters[0], state->active_counters[1],
                     state->active_counters[2], state->active_counters[3]);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   state->active = false;
   d3d12_log_verbose("%s: command list %p: transform feedback ended, counter "
                     "buffers %p, %p, %p, %p",
                     entry, hCommandList.pDrvPrivate,
                     state->active_counters[0], state->active_counters[1],
                     state->active_counters[2], state->active_counters[3]);
   return true;
}

/* 把一个捕获窗口换成一个槽的记录。槽先清成未绑定；转换之后槽上可能没有缓冲（空
 * 视图、地址不合法），大小可以是 0（地址在堆的末尾时按不捕获处理，与 D3D 的"有
 * 声明而未绑定的缓冲按已满处理"一致）。计数缓冲的问题只写原因，不影响窗口的绑定。
 *
 * 窗口或计数缓冲落在保留缓冲里时记写记录。记录失败（主机内存不足）时列表已进入
 * 出错态，槽清成未绑定并回假，调用方不再设其余的槽、直接返回；其余情况回真。 */
static bool
cmd_so_slot_resolve(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                    struct d3d12_device *dev, unsigned slot,
                    const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *view,
                    struct d3d12_cmd_so_slot *out)
{
   const struct d3d12_resource *reserved;
   void *buffer;
   void *counter;
   uint64_t offset;
   uint64_t size;
   uint64_t limit;
   uint64_t window;
   uint64_t counter_offset;

   cmd_so_slot_clear(out);
   if (view->BufferLocation == 0 || view->SizeInBytes == 0) {
      d3d12_log_verbose("%s: command list %p: stream output buffer slot %u "
                        "holds an empty view (BufferLocation=0x%016llx, "
                        "SizeInBytes=%llu), the slot is unbound",
                        entry, hCommandList.pDrvPrivate, slot,
                        (unsigned long long)view->BufferLocation,
                        (unsigned long long)view->SizeInBytes);
      return true;
   }
   if ((view->BufferLocation & (D3D12_CMD_SO_ADDRESS_ALIGN - 1)) != 0) {
      D3D12_LOG_ONCE("so buffer location misaligned",
                     "%s: command list %p: stream output buffer slot %u: "
                     "BufferLocation 0x%016llx is not a multiple of %u bytes, "
                     "the slot is unbound",
                     entry, hCommandList.pDrvPrivate, slot,
                     (unsigned long long)view->BufferLocation,
                     (unsigned)D3D12_CMD_SO_ADDRESS_ALIGN);
      return true;
   }
   if (dev == NULL ||
       !d3d12_va_map_lookup_reserved(&dev->va_map, view->BufferLocation,
                                     &buffer, &offset, &size, &reserved)) {
      D3D12_LOG_ONCE("so buffer address not found",
                     "%s: command list %p: stream output buffer slot %u: "
                     "BufferLocation 0x%016llx is not inside any created "
                     "buffer, the slot is unbound",
                     entry, hCommandList.pDrvPrivate, slot,
                     (unsigned long long)view->BufferLocation);
      return true;
   }

   /* 捕获窗口是写目的：落在保留缓冲里时记下。 */
   if (reserved != NULL &&
       !d3d12_cmd_list_track_reserved_write(hCommandList, entry, reserved))
      return false;

   /* 窗口截到条目（堆或保留缓冲）的剩余字节数与后端的 32 位上限。两项都
    * 超出时按更紧的一项写原因：条目更短时截到条目的末尾，否则截到 32 位。
    * 同一原因只写第一次，取值是这一次的值。 */
   limit = size - offset;
   window = view->SizeInBytes;
   if (window > limit && limit <= UINT32_MAX) {
      window = limit;
      D3D12_LOG_ONCE("so buffer window truncated at the heap end",
                     "%s: command list %p: stream output buffer slot %u: "
                     "SizeInBytes %llu is cut to %llu bytes, the buffer entry "
                     "(heap or reserved buffer) has %llu bytes from the "
                     "address",
                     entry, hCommandList.pDrvPrivate, slot,
                     (unsigned long long)view->SizeInBytes,
                     (unsigned long long)window, (unsigned long long)limit);
   } else if (window > UINT32_MAX) {
      window = UINT32_MAX;
      D3D12_LOG_ONCE("so buffer window truncated to 32 bits",
                     "%s: command list %p: stream output buffer slot %u: "
                     "SizeInBytes %llu is cut to %llu bytes, the backend window "
                     "is 32 bits",
                     entry, hCommandList.pDrvPrivate, slot,
                     (unsigned long long)view->SizeInBytes,
                     (unsigned long long)window);
   }
   out->buffer = buffer;
   out->offset = offset;
   out->size = window;

   /* 填充大小所在的计数缓冲：0、不对齐或查不到时这个槽从 0 写、结束不写回。 */
   if (view->BufferFilledSizeLocation == 0) {
      D3D12_LOG_ONCE("so buffer filled size missing",
                     "%s: command list %p: stream output buffer slot %u: "
                     "BufferFilledSizeLocation is 0 while SizeInBytes is %llu, "
                     "the slot counts from 0 and no filled size is written back",
                     entry, hCommandList.pDrvPrivate, slot,
                     (unsigned long long)view->SizeInBytes);
      return true;
   }
   if ((view->BufferFilledSizeLocation & (D3D12_CMD_SO_ADDRESS_ALIGN - 1)) !=
       0) {
      D3D12_LOG_ONCE("so filled size misaligned",
                     "%s: command list %p: stream output buffer slot %u: "
                     "BufferFilledSizeLocation 0x%016llx is not a multiple of "
                     "%u bytes, the slot counts from 0 and no filled size is "
                     "written back",
                     entry, hCommandList.pDrvPrivate, slot,
                     (unsigned long long)view->BufferFilledSizeLocation,
                     (unsigned)D3D12_CMD_SO_ADDRESS_ALIGN);
      return true;
   }
   if (!d3d12_va_map_lookup_reserved(&dev->va_map,
                                     view->BufferFilledSizeLocation, &counter,
                                     &counter_offset, &size, &reserved)) {
      D3D12_LOG_ONCE("so filled size address not found",
                     "%s: command list %p: stream output buffer slot %u: "
                     "BufferFilledSizeLocation 0x%016llx is not inside any "
                     "created buffer, the slot counts from 0 and no filled size "
                     "is written back",
                     entry, hCommandList.pDrvPrivate, slot,
                     (unsigned long long)view->BufferFilledSizeLocation);
      return true;
   }
   /* 填充大小在结束变换反馈时写回，同样是写目的。同一份资源在一次录制里只记一次
    * （由写记录一侧保证），窗口与计数缓冲在同一个保留缓冲里时不重复。 */
   if (reserved != NULL &&
       !d3d12_cmd_list_track_reserved_write(hCommandList, entry, reserved)) {
      cmd_so_slot_clear(out);
      return false;
   }
   out->counter = counter;
   out->counter_offset = counter_offset;
   return true;
}

void APIENTRY
d3d12_cmd_list_so_set_targets(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT StartSlot, UINT NumViews,
   const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *pViews)
{
   static const char entry[] = "pfnSOSetTargets";
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev = NULL;
   void *cmdbuf = NULL;
   struct d3d12_cmd_so_state *state;
   uint64_t end;
   unsigned i;

   /* 设状态的入口：取设备与命令缓冲（活动时结束变换反馈要录进命令缓冲），但不
    * 结束开着的渲染通道。Bundle 上这一项在允许清单之外，解析已经写原因拒绝。 */
   list = d3d12_cmd_list_draw_target(hCommandList, entry, &dev, &cmdbuf);
   if (list == NULL)
      return;

   /* 越出四个槽先拒：被拒的调用不建状态对象，不留这份内存。 */
   end = (uint64_t)StartSlot + (uint64_t)NumViews;
   if (StartSlot >= D3D12_SO_MAX_BUFFERS || end > D3D12_SO_MAX_BUFFERS) {
      D3D12_LOG_ONCE("so targets outside the buffer slots",
                     "%s: command list %p: StartSlot=%u NumViews=%u does not "
                     "fit the %u stream output buffer slots, the call is "
                     "ignored",
                     entry, (void *)list, (unsigned)StartSlot,
                     (unsigned)NumViews, (unsigned)D3D12_SO_MAX_BUFFERS);
      return;
   }

   /* 一次不设任何槽：什么也不改（也不结束变换反馈），同样不建状态对象。 */
   if (NumViews == 0) {
      d3d12_log_verbose("%s: command list %p: NumViews=0 at StartSlot=%u, "
                        "nothing is bound",
                        entry, (void *)list, (unsigned)StartSlot);
      return;
   }

   /* 列表上的流输出状态：第一次设目标时在堆上建出（这条列表此后才有这份状态）。 */
   state = d3d12_cmd_list_so_state_allocate(hCommandList);
   if (state == NULL) {
      D3D12_LOG_ONCE("so targets without a list state",
                     "%s: command list %p: the stream output state could not be "
                     "allocated (%llu bytes), the call is ignored",
                     entry, (void *)list,
                     (unsigned long long)sizeof(*state));
      return;
   }

   /* 变换反馈活动时先结束、写回旧的计数缓冲：后端不许在活动时绑捕获缓冲。 */
   if (state->active && !cmd_so_end(hCommandList, entry, dev, cmdbuf, state))
      return;

   /* pViews 为空：解除这一段槽的绑定。 */
   if (pViews == NULL) {
      for (i = 0; i < NumViews; i++)
         cmd_so_slot_clear(&state->slots[StartSlot + i]);
      d3d12_log_verbose("%s: command list %p: stream output buffers %u..%u "
                        "unbound (no views)",
                        entry, (void *)list, (unsigned)StartSlot,
                        (unsigned)(StartSlot + NumViews - 1));
      return;
   }

   for (i = 0; i < NumViews; i++) {
      if (!cmd_so_slot_resolve(hCommandList, entry, dev, StartSlot + i,
                               &pViews[i], &state->slots[StartSlot + i]))
         return;
   }
   d3d12_log_verbose("%s: command list %p: stream output buffers %u..%u set: "
                     "sizes %llu, %llu, %llu, %llu, counters %p, %p, %p, %p",
                     entry, (void *)list, (unsigned)StartSlot,
                     (unsigned)(StartSlot + NumViews - 1),
                     (unsigned long long)state->slots[0].size,
                     (unsigned long long)state->slots[1].size,
                     (unsigned long long)state->slots[2].size,
                     (unsigned long long)state->slots[3].size,
                     state->slots[0].counter, state->slots[1].counter,
                     state->slots[2].counter, state->slots[3].counter);
}

bool
d3d12_cmd_so_before_pipeline_change(D3D12DDI_HCOMMANDLIST hCommandList,
                                    const char *entry, struct d3d12_device *dev,
                                    void *cmdbuf)
{
   struct d3d12_cmd_so_state *state =
      d3d12_cmd_list_so_state_rw(hCommandList, NULL);

   if (state == NULL || !state->active)
      return true;
   return cmd_so_end(hCommandList, entry, dev, cmdbuf, state);
}

bool
d3d12_cmd_so_prepare_draw(D3D12DDI_HCOMMANDLIST hCommandList, const char *entry,
                          struct d3d12_cmd_list *list, struct d3d12_device *dev,
                          void *cmdbuf, const void *pipeline)
{
   struct d3d12_pipeline_gfx_stream_output so;
   struct d3d12_cmd_so_state *state;
   void *buffers[D3D12_SO_MAX_BUFFERS];
   void *counters[D3D12_SO_MAX_BUFFERS];
   uint64_t offsets[D3D12_SO_MAX_BUFFERS];
   uint64_t sizes[D3D12_SO_MAX_BUFFERS];
   uint64_t counter_offsets[D3D12_SO_MAX_BUFFERS];
   unsigned i;
   HRESULT hr;

   state = d3d12_cmd_list_so_state_rw(hCommandList, NULL);
   memset(&so, 0, sizeof(so));
   if (pipeline != NULL)
      d3d12_pipeline_gfx_stream_output(pipeline, &so);

   /* 管线状态没有流输出表项：活动时结束。没有状态、没有活动时不调后端（没有流
    * 输出的绘制）。 */
   if (so.item_count == 0) {
      if (state == NULL || !state->active)
         return true;
      if (!cmd_so_end(hCommandList, entry, dev, cmdbuf, state))
         return false;
      d3d12_log_verbose("%s: command list %p: pipeline state %p has no stream "
                        "output item, transform feedback ended",
                        entry, (void *)list, pipeline);
      return true;
   }

   /* 已经活动：这一次绘制沿用已绑的捕获窗口。 */
   if (state != NULL && state->active)
      return true;

   /* 这一次要开始变换反馈：列表上的流输出状态在这一步才分配（没有流输出的列表
    * 不占这块内存）。 */
   state = d3d12_cmd_list_so_state_allocate(hCommandList);
   if (state == NULL) {
      D3D12_LOG_ONCE("so draw without a list state",
                     "%s: command list %p: the stream output state could not be "
                     "allocated (%llu bytes) for pipeline state %p, the draw is "
                     "not recorded",
                     entry, (void *)list,
                     (unsigned long long)sizeof(*state), pipeline);
      d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
      return false;
   }

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_bind_xfb_buffers == NULL ||
       dev->backend->cmd->cmd_begin_xfb == NULL) {
      D3D12_LOG_ONCE("so no begin transform feedback backend",
                     "%s: command list %p: this build has no backend to bind "
                     "the stream output buffers or begin transform feedback "
                     "(bind=%u, begin=%u), the draw is not recorded",
                     entry, (void *)list,
                     dev != NULL && dev->backend != NULL &&
                        dev->backend->cmd->cmd_bind_xfb_buffers != NULL
                        ? 1u
                        : 0u,
                     dev != NULL && dev->backend != NULL &&
                        dev->backend->cmd->cmd_begin_xfb != NULL
                        ? 1u
                        : 0u);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }

   /* 四个槽一次绑定：未绑定的槽传空句柄，后端换成大小 0 的绑定。未绑定的槽也在
    * counters 里带空计数缓冲，与"有声明而未绑定的缓冲按已满处理"一致。 */
   for (i = 0; i < D3D12_SO_MAX_BUFFERS; i++) {
      buffers[i] = state->slots[i].buffer;
      offsets[i] = state->slots[i].offset;
      sizes[i] = state->slots[i].size;
      counters[i] = state->slots[i].counter;
      counter_offsets[i] = state->slots[i].counter_offset;
   }
   hr = dev->backend->cmd->cmd_bind_xfb_buffers(dev, cmdbuf, buffers, offsets, sizes);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("so bind buffers failed",
                     "%s: command list %p: backend cmd_bind_xfb_buffers returned "
                     "HRESULT 0x%08lx (pipeline state %p, sizes %llu, %llu, "
                     "%llu, %llu), the draw is not recorded",
                     entry, (void *)list, (unsigned long)hr, pipeline,
                     (unsigned long long)sizes[0], (unsigned long long)sizes[1],
                     (unsigned long long)sizes[2], (unsigned long long)sizes[3]);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   hr = dev->backend->cmd->cmd_begin_xfb(dev, cmdbuf, counters, counter_offsets);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("so begin transform feedback failed",
                     "%s: command list %p: backend cmd_begin_xfb returned "
                     "HRESULT 0x%08lx (pipeline state %p, counter buffers %p, "
                     "%p, %p, %p), the draw is not recorded",
                     entry, (void *)list, (unsigned long)hr, pipeline,
                     counters[0], counters[1], counters[2], counters[3]);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }

   /* 记下活动时用的计数缓冲：结束按这一组写回。 */
   for (i = 0; i < D3D12_SO_MAX_BUFFERS; i++) {
      state->active_counters[i] = counters[i];
      state->active_counter_offsets[i] = counter_offsets[i];
   }
   state->active = true;
   d3d12_log_verbose("%s: command list %p: transform feedback begun: pipeline "
                     "state %p, %u stream output item(s), sizes %llu, %llu, "
                     "%llu, %llu, counter buffers %p, %p, %p, %p",
                     entry, (void *)list, pipeline, (unsigned)so.item_count,
                     (unsigned long long)sizes[0], (unsigned long long)sizes[1],
                     (unsigned long long)sizes[2], (unsigned long long)sizes[3],
                     counters[0], counters[1], counters[2], counters[3]);
   return true;
}

bool
d3d12_cmd_so_pass_close(D3D12DDI_HCOMMANDLIST hCommandList,
                        struct d3d12_device *dev, void *cmdbuf)
{
   static const char entry[] = "d3d12_cmd_so_pass_close";
   struct d3d12_cmd_so_state *state =
      d3d12_cmd_list_so_state_rw(hCommandList, NULL);

   if (state == NULL || !state->active)
      return true;
   return cmd_so_end(hCommandList, entry, dev, cmdbuf, state);
}
