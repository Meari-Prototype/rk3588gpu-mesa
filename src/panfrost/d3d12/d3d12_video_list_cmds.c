/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VID-D12V
 */

/*
 * 视频命令列表的公共表项（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 本文件实现三张视频命令列表表的公共项：解码与编码两张表的关闭、复位、丢弃、
 * 标记、两种屏障、受保护会话与两个视频扩展命令（编码表另有运动估计与运动矢量
 * 解析）。处理列表的六项公共命令直接装 3D 列表表的同名实现，归
 * d3d12_video_area.c 的装表；受保护会话与列表一级的永久桩三张表共用本文件的
 * 实现，按对象魔数分派——处理列表背后是 3D 列表对象（d3d12_cmd_list.c），录制
 * 态的核对与置错走它自己的两个入口。
 *
 * 关闭与复位只转 d3d12_video_list.c 的同名入口：列表对象、四态、记录的追加与
 * 伴随段命令缓冲都在那里，两个入口按对象魔数核对句柄。
 *
 * 解码与编码列表的两种屏障（pfnResourceBarrier 与 pfnBarrier）只核对、不录
 * 命令：一张这样的列表上的作业在同一个视频上下文上按录制次序执行，上下文内的
 * 先后不需要 GPU 侧的屏障；跨队列的先后由应用用栅栏（或屏障）表达，运行时与
 * 驱动都不做隐式同步（[DDI]
 * ne-d3d12umddi-d3d12ddi_command_queue_flags.md："drivers must not implicitly
 * synchronize between decode and video process queues"）。因此两个入口逐项核对
 * 状态位（资源屏障）或同步、访问与布局位（增强屏障）：同步位收规范集合
 * SYNC_NONE（0）、SYNC_ALL、本类型的视频位与 SYNC_SPLIT（[参考: DirectX-Specs/d3d/D3D12EnhancedBarriers.md] 的 "Command Queue Sync Compatibility"），资源状态、
 * 访问与布局落在这类列表的视频状态、访问与 COMMON、NO_ACCESS 之内；越界的项
 * 写一行原因并把列表置入出错态，合法的项不产生记录。核对之后写一行关键行（每
 * 类列表第一次一行）说明"核对、不录命令"及其理由，后来者不必在别处找"漏实
 * 现"。
 *
 * pfnDiscardResource 与 pfnSetMarker 不改变内容：丢弃只是应用声明内容变为未
 * 定义，本驱动的视频列表不依赖这些内容，因此保留原内容；标记与 3D 列表同一处
 * 理，第一次写一行、之后只在详细开关下写。
 *
 * 列表一级的永久桩（D3D12_DDI_VIDEO_PERMANENT_STUBS 里列表一级的 11 项：三张
 * 表的两个视频扩展命令、编码表的 pfnEstimateMotion 与
 * pfnResolveVideoMotionVectorHeap，以及三张表的 pfnSetProtectedResourceSession
 * 中非空句柄的调用）调到即置列表错误（E_NOTIMPL）并把成员名写进原因行。同一张
 * 列表的同一次录制只报第一次（两个对象各自的出错路径都是这个语义）。受保护会话
 * 的空句柄是规范要求的"写非受保护资源之前"的调用（[参考: DirectX-Specs/d3d/D3D12_Video_ProtectedResourceSupport.md]），接受且不写日志：本驱动不报内容
 * 保护特性，没有可供设置的非空会话。
 */

#include "d3d12_video_list.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "d3d12_barrier_rules.h"
#include "d3d12_cmd_list.h"
#include "d3d12_ebar_rules.h"
#include "d3d12_log.h"
#include "d3d12_queue_rules.h"
#include "d3d12_resource.h"
#include "d3d12_texture_rules.h"

/* 原因行的缓冲长度：与 d3d12_video_list.c 的同一口径。 */
#define D3D12_VIDEO_LIST_CMD_REASON_BYTES 256

/* ---- 各入口共用的判定 ------------------------------------------------------- */

/* 这类列表接受的资源状态位：COMMON（0）另算，剩下的只有这一类队列的两个视频
 * 状态位。处理列表不进本文件，未知类型返回 0（任何非零位都算越界）。 */
static uint32_t
video_list_resource_states(D3D12DDI_COMMAND_QUEUE_FLAGS queue_type)
{
   switch ((unsigned)queue_type) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE:
      return (uint32_t)(D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_READ |
                        D3D12DDI_RESOURCE_STATE_0020_VIDEO_DECODE_WRITE);
   case D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE:
      return (uint32_t)(D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_READ |
                        D3D12DDI_RESOURCE_STATE_0060_VIDEO_ENCODE_WRITE);
   default:
      return 0;
   }
}

/* 这类列表接受的增强屏障同步位与访问位。同步位是规范集合里随类型变化的部分：
 * SYNC_ALL 与本类型的视频位（[参考: DirectX-Specs/d3d/D3D12EnhancedBarriers.md] 的 "Command Queue
 * Sync Compatibility"；SYNC_ALL 在视频列表里的含义是"本列表的全部视频工作"，
 * 录制时与本类型的视频位同值对待）。SYNC_NONE 是 0、按位判断自然收下；
 * SYNC_SPLIT 是拆分屏障的标记位，由调用方的拆分判定与剥位处理，都不进掩码。
 * COMMON（0）与 NO_ACCESS 不在两个掩码里，另判；处理列表不进本文件，未知类型
 * 返回 0。 */
static uint32_t
video_list_sync_bits(D3D12DDI_COMMAND_QUEUE_FLAGS queue_type)
{
   switch ((unsigned)queue_type) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE:
      return (uint32_t)(D3D12DDI_BARRIER_SYNC_ALL |
                        D3D12DDI_BARRIER_SYNC_VIDEO_DECODE);
   case D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE:
      return (uint32_t)(D3D12DDI_BARRIER_SYNC_ALL |
                        D3D12DDI_BARRIER_SYNC_VIDEO_ENCODE);
   default:
      return 0;
   }
}

static uint32_t
video_list_access_bits(D3D12DDI_COMMAND_QUEUE_FLAGS queue_type)
{
   switch ((unsigned)queue_type) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE:
      return (uint32_t)(D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_READ |
                        D3D12DDI_BARRIER_ACCESS_VIDEO_DECODE_WRITE);
   case D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE:
      return (uint32_t)(D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_READ |
                        D3D12DDI_BARRIER_ACCESS_VIDEO_ENCODE_WRITE);
   default:
      return 0;
   }
}

/* 这类列表接受的布局队列位（d3d12_ebar_rules.h 的 D3D12_EBAR_LAYOUT_QUEUE_*）。
 * COMMON、UNDEFINED 与 VIDEO_QUEUE_COMMON 的队列位含全部视频队列，因此一并收
 * 下；处理列表不进本文件，未知类型返回 0。 */
static uint8_t
video_list_layout_queue(D3D12DDI_COMMAND_QUEUE_FLAGS queue_type)
{
   switch ((unsigned)queue_type) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE:
      return D3D12_EBAR_LAYOUT_QUEUE_VIDEO_DECODE;
   case D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE:
      return D3D12_EBAR_LAYOUT_QUEUE_VIDEO_ENCODE;
   default:
      return 0;
   }
}

/* 列表的日志名：写在"不录命令"的关键行里。 */
static const char *
video_list_kind_name(D3D12DDI_COMMAND_QUEUE_FLAGS queue_type)
{
   switch ((unsigned)queue_type) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE:
      return "video decode";
   case D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE:
      return "video encode";
   default:
      return "unknown";
   }
}

/* ---- 列表的取用与置错（两个入口三张表共用） -------------------------------- */

/* 解码与编码列表用 d3d12_video_list.c 的对象，处理列表用 d3d12_cmd_list.c 的 3D
 * 对象：受保护会话与列表一级的永久桩在三张表上共用一份实现，按对象魔数分派。
 * 两个指针只有一个非空。 */
struct video_list_cmd_target {
   struct d3d12_video_list *video;
   struct d3d12_cmd_list *process;
};

/* 取列表并核对录制态，交出的对象由 d3d12_video_list_record 与
 * d3d12_cmd_list_bind_target 各按自己的四态规则给出：没有建出写一行原因，已建
 * 与已关闭写一行原因，出错态按"忽略"接受、不写原因，只有录制态返回 1。 */
static int
video_list_cmd_target_record(D3D12DDI_HCOMMANDLIST hCommandList,
                             const char *entry,
                             struct video_list_cmd_target *out)
{
   out->video = NULL;
   out->process = NULL;
   if (d3d12_video_list_handle_is_video(hCommandList)) {
      if (!d3d12_video_list_record(hCommandList, entry, &out->video))
         return 0;
      return 1;
   }
   out->process = d3d12_cmd_list_bind_target(hCommandList, entry);
   return out->process != NULL;
}

/* 置列表错误并写出原因，两个对象各走自己的出错路径：视频列表经
 * d3d12_video_list_fail（写一行原因并报一次），处理列表先写一行原因（同一原因
 * 只写第一次），再经 d3d12_cmd_list_backend_failed 进入出错态并报一次。两边的
 * 出错态都只报一次。 */
static void
video_list_cmd_target_fail(D3D12DDI_HCOMMANDLIST hCommandList,
                           const struct video_list_cmd_target *target,
                           HRESULT hr, const char *fmt, ...)
{
   char reason[D3D12_VIDEO_LIST_CMD_REASON_BYTES];
   va_list args;

   va_start(args, fmt);
   vsnprintf(reason, sizeof(reason), fmt, args);
   va_end(args);

   if (target->video != NULL) {
      d3d12_video_list_fail(target->video, hr, "%s", reason);
      return;
   }
   D3D12_LOG_ONCE(reason,
                  "pfnSetCommandListErrorCb: command list %p: %s, HRESULT "
                  "0x%08lx, closed stays false", hCommandList.pDrvPrivate,
                  reason, (unsigned long)hr);
   d3d12_cmd_list_backend_failed(hCommandList, hr);
}

/* 列表一级的永久桩共用的入口：取列表（录制态之外不动作），置列表错误
 * （E_NOTIMPL）并把成员名写进原因行。两个扩展命令返回 E_NOTIMPL，其余三项是 void
 * 入口，丢弃返回值。 */
static HRESULT
video_list_not_implemented(D3D12DDI_HCOMMANDLIST hCommandList,
                           const char *entry)
{
   struct video_list_cmd_target target;

   if (!video_list_cmd_target_record(hCommandList, entry, &target))
      return E_NOTIMPL;

   video_list_cmd_target_fail(hCommandList, &target, E_NOTIMPL,
                              "%s: not implemented for a video command list",
                              entry);
   return E_NOTIMPL;
}

/* ---- 关闭与复位 ------------------------------------------------------------- */

void APIENTRY
d3d12_video_list_cmd_close(D3D12DDI_HCOMMANDLIST hCommandList)
{
   /* 列表对象、四态的转换、伴随段命令缓冲的结束与错误上报都在
    * d3d12_video_list.c；本入口只按解码、编码列表表的原型转过去。 */
   d3d12_video_list_close(hCommandList);
}

void APIENTRY
d3d12_video_list_cmd_reset(D3D12DDI_HCOMMANDLIST hCommandList,
                           const D3D12DDIARG_RESETCOMMANDLIST_0040 *pArgs)
{
   /* 复位只清本次录制的记录链与伴随段，不清分配器的 CPU 内存区，也不比对录制
    * 器与列表的 QueueFlags；规则在 d3d12_video_list.c。 */
   d3d12_video_list_reset(hCommandList, pArgs);
}

/* ---- 丢弃与标记 ------------------------------------------------------------- */

void APIENTRY
d3d12_video_list_cmd_discard_resource(
   D3D12DDI_HCOMMANDLIST hCommandList, D3D12DDI_HRESOURCE hDrvResource,
   const D3D12DDIARG_DISCARD_RESOURCE_0003 *pArgs)
{
   const char *entry = "pfnDiscardResource";
   struct d3d12_video_list *list = NULL;
   struct d3d12_resource *resource = hDrvResource.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   uint64_t count, first, num;

   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;

   /* 第一次调用的原始字段：与 3D 列表的丢弃行同一形状，方便对照两侧的日志。 */
   d3d12_log_first(entry, "video call",
                   "%s: video command list %p: hDrvResource=%p pArgs=%p "
                   "NumRects=%u pRects=%p FirstSubresource=%u NumSubresources=%u",
                   entry, (void *)list, (void *)resource, (const void *)pArgs,
                   pArgs ? pArgs->NumRects : 0u,
                   pArgs ? (const void *)pArgs->pRects : NULL,
                   pArgs ? pArgs->FirstSubresource : 0u,
                   pArgs ? pArgs->NumSubresources : 0u);

   if (resource == NULL) {
      D3D12_LOG_ONCE("video discard null resource",
                     "%s: video command list %p: invalid argument: hDrvResource "
                     "is NULL, the discard is ignored",
                     entry, (void *)list);
      return;
   }
   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("video discard resource not created",
                     "%s: video command list %p: resource %p is not a created "
                     "resource, the discard is ignored",
                     entry, (void *)list, (void *)resource);
      return;
   }
   desc = d3d12_resource_desc(resource);

   /* 子资源个数：缓冲只有一个，纹理按建立时收下的描述算（与 3D 列表的丢弃用
    * 同一个字段）。pArgs 为空是整个资源。个数按 64 位相加，越界（含回绕）写一行
    * 原因、忽略。 */
   count = desc != NULL && desc->ResourceType != D3D12DDI_RT_BUFFER
              ? d3d12_texture_rules_subresource_count(desc)
              : 1u;
   first = pArgs ? pArgs->FirstSubresource : 0u;
   num = pArgs ? pArgs->NumSubresources : count;
   if (pArgs != NULL && first + num > count) {
      D3D12_LOG_ONCE("video discard subresource range",
                     "%s: video command list %p: resource %p: FirstSubresource=%u "
                     "NumSubresources=%u exceeds the %llu subresource(s), the "
                     "discard is ignored",
                     entry, (void *)list, (void *)resource, (unsigned)first,
                     (unsigned)num, (unsigned long long)count);
      return;
   }

   /* 丢弃不改变内容：应用声明这一段的内容变为未定义，本驱动的视频列表不依赖
    * 这些内容，保留原内容与"未定义"同样可用，因此不录命令。每张列表第一次写
    * 一行关键行，之后只在详细开关下写。 */
   d3d12_log_first(entry, "video no effect",
                   "%s: video command list %p: resource %p: %u subresource(s) "
                   "from %u are discarded, the contents are not changed and no "
                   "command is recorded",
                   entry, (void *)list, (void *)resource, (unsigned)num,
                   (unsigned)first);
}

void APIENTRY
d3d12_video_list_cmd_set_marker(D3D12DDI_HCOMMANDLIST hCommandList,
                                UINT64 marker)
{
   struct d3d12_video_list *list = NULL;

   if (!d3d12_video_list_record(hCommandList, "pfnSetMarker", &list))
      return;

   /* 标记功能不实现，与 3D 列表的现行处理相同：每张列表第一次写一行、之后
    * 只在详细开关下写。 */
   d3d12_log_first("pfnSetMarker", "video ignored",
                   "pfnSetMarker: video command list %p: marker 0x%llx ignored",
                   (void *)list, (unsigned long long)marker);
}

/* ---- 传统屏障：只核对状态位 ------------------------------------------------ */

void APIENTRY
d3d12_video_list_cmd_resource_barrier(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
   const D3D12DDIARG_RESOURCE_BARRIER_0022 *pBarriers)
{
   const char *entry = "pfnResourceBarrier";
   struct d3d12_video_list *list = NULL;
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_type;
   uint32_t allowed;
   UINT i;

   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;

   queue_type = d3d12_video_list_queue_type(list);
   allowed = video_list_resource_states(queue_type);

   if (Count == 0) {
      d3d12_log_verbose("%s: video command list %p: count 0, nothing checked",
                        entry, (void *)list);
      return;
   }
   if (pBarriers == NULL) {
      D3D12_LOG_ONCE("video resource barrier null array",
                     "%s: video command list %p: invalid argument: pBarriers is "
                     "NULL but Count=%u, the call is skipped",
                     entry, (void *)list, (unsigned)Count);
      return;
   }

   for (i = 0; i < Count; i++) {
      const D3D12DDIARG_RESOURCE_BARRIER_0022 *barrier = &pBarriers[i];
      /* err 只在判定返回 REJECT 之后读，判定先填后读，不用清零。 */
      struct d3d12_cmd_rules_error err;
      enum d3d12_barrier_item_action action;

      /* 标志先行，与 3D 列表的同一入口同一份判定：表外位与两位拆分标志同置时
       * 置列表错误，BEGIN_ONLY 的拆分前半不收状态位、只记详细行。 */
      action = d3d12_barrier_flags_plan(barrier->Flags, &err);
      if (action == D3D12_BARRIER_ITEM_REJECT) {
         d3d12_video_list_fail(list, err.hr,
                               "%s: pBarriers[%u] %s=0x%x %s", entry,
                               (unsigned)i, err.field, (unsigned)err.value,
                               err.reason);
         continue;
      }
      if (action == D3D12_BARRIER_ITEM_SKIP) {
         d3d12_log_verbose("%s: video command list %p: pBarriers[%u] is "
                           "BEGIN_ONLY, no state is checked",
                           entry, (void *)list, (unsigned)i);
         continue;
      }

      switch ((unsigned)barrier->Type) {
      case D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION: {
         const D3D12DDI_RESOURCE_TRANSITION_BARRIER_0003 *transition =
            &barrier->Transition;
         uint32_t before = (uint32_t)transition->StateBefore;
         uint32_t after = (uint32_t)transition->StateAfter;

         /* 前后两个状态各核一次：只收 COMMON（0）与这类队列自己的两个视频
          * 状态位。越界的项写一行原因并置列表错误，同一张列表只报第一次。 */
         if ((before & ~allowed) != 0) {
            d3d12_video_list_fail(
               list, E_INVALIDARG,
               "%s: pBarriers[%u] Transition.StateBefore=0x%x is not a resource "
               "state of this video command list", entry, (unsigned)i,
               (unsigned)before);
            continue;
         }
         if ((after & ~allowed) != 0) {
            d3d12_video_list_fail(
               list, E_INVALIDARG,
               "%s: pBarriers[%u] Transition.StateAfter=0x%x is not a resource "
               "state of this video command list", entry, (unsigned)i,
               (unsigned)after);
            continue;
         }
         d3d12_log_verbose("%s: video command list %p: pBarriers[%u] "
                           "transition resource %p states 0x%x->0x%x accepted, "
                           "no command is recorded",
                           entry, (void *)list, (unsigned)i,
                           transition->hResource.pDrvPrivate, (unsigned)before,
                           (unsigned)after);
         break;
      }
      case D3D12DDI_RESOURCE_BARRIER_TYPE_UAV:
      case D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING:
      case D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED:
         /* 三类不带资源状态位：UAV 屏障冲刷着色器写到着色器读写，别名与区间
          * 按整段内存处理，都不需要按状态位核对。 */
         d3d12_log_verbose("%s: video command list %p: pBarriers[%u] Type=%u "
                           "accepted, no command is recorded",
                           entry, (void *)list, (unsigned)i,
                           (unsigned)barrier->Type);
         break;
      default:
         d3d12_video_list_fail(list, E_INVALIDARG,
                               "%s: pBarriers[%u] Type=%u is not one of "
                               "D3D12DDI_RESOURCE_BARRIER_TYPE (0..3)", entry,
                               (unsigned)i, (unsigned)barrier->Type);
         continue;
      }
   }

   /* 核对之后的关键行（每类列表第一次一行）：说明这一类列表上的屏障只核对、
    * 不录命令，避免后来者按"漏实现"补录命令。 */
   d3d12_log_first(entry, video_list_kind_name(queue_type),
                   "%s: video command list %p (%s): %u barrier item(s) checked, "
                   "no command is recorded: the work of one video queue runs in "
                   "order on one video context, cross-queue ordering is the "
                   "application's fences", entry, (void *)list,
                   video_list_kind_name(queue_type), (unsigned)Count);
}

/* ---- 增强屏障：只核对位与布局 ---------------------------------------------- */

void APIENTRY
d3d12_video_list_cmd_barrier(D3D12DDI_HCOMMANDLIST hCommandList,
                             UINT32 NumBarriers,
                             const D3D12DDIARG_BARRIER_0094 *pBarriers)
{
   const char *entry = "pfnBarrier";
   struct d3d12_video_list *list = NULL;
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_type;
   uint32_t sync_allowed, access_allowed;
   uint8_t layout_queue;
   UINT32 i;

   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;

   queue_type = d3d12_video_list_queue_type(list);
   sync_allowed = video_list_sync_bits(queue_type);
   access_allowed = video_list_access_bits(queue_type);
   layout_queue = video_list_layout_queue(queue_type);

   if (NumBarriers == 0) {
      d3d12_log_verbose("%s: video command list %p: count 0, nothing checked",
                        entry, (void *)list);
      return;
   }
   if (pBarriers == NULL) {
      D3D12_LOG_ONCE("video enhanced barrier null array",
                     "%s: video command list %p: invalid argument: pBarriers is "
                     "NULL but NumBarriers=%u, the call is skipped",
                     entry, (void *)list, (unsigned)NumBarriers);
      return;
   }

   for (i = 0; i < NumBarriers; i++) {
      const D3D12DDIARG_BARRIER_0094 *barrier = &pBarriers[i];
      uint32_t sync_before = 0;
      uint32_t sync_after = 0;
      uint32_t access_before = 0;
      uint32_t access_after = 0;
      uint32_t layout_before = 0;
      uint32_t layout_after = 0;
      enum d3d12_ebar_split split;

      switch ((unsigned)barrier->Type) {
      case D3D12DDI_BARRIER_TYPE_GLOBAL: {
         const D3D12DDI_GLOBAL_BARRIER_0088 *global = &barrier->GlobalBarrier;

         sync_before = (uint32_t)global->SyncBefore;
         sync_after = (uint32_t)global->SyncAfter;
         access_before = (uint32_t)global->AccessBefore;
         access_after = (uint32_t)global->AccessAfter;
         break;
      }
      case D3D12DDI_BARRIER_TYPE_TEXTURE: {
         const D3D12DDI_TEXTURE_BARRIER_0088 *texture = &barrier->TextureBarrier;

         sync_before = (uint32_t)texture->SyncBefore;
         sync_after = (uint32_t)texture->SyncAfter;
         access_before = (uint32_t)texture->AccessBefore;
         access_after = (uint32_t)texture->AccessAfter;
         layout_before = (uint32_t)texture->LayoutBefore;
         layout_after = (uint32_t)texture->LayoutAfter;
         break;
      }
      case D3D12DDI_BARRIER_TYPE_BUFFER: {
         const D3D12DDI_BUFFER_BARRIER_0088 *buffer = &barrier->BufferBarrier;

         sync_before = (uint32_t)buffer->SyncBefore;
         sync_after = (uint32_t)buffer->SyncAfter;
         access_before = (uint32_t)buffer->AccessBefore;
         access_after = (uint32_t)buffer->AccessAfter;
         break;
      }
      case D3D12DDI_BARRIER_TYPE_RANGED: {
         const D3D12DDI_RANGED_BARRIER_0094 *ranged = &barrier->RangedBarrier;
         const uint32_t known =
            (uint32_t)(D3D12DDI_RANGED_BARRIER_FLAG_ATOMIC_COPY_0094 |
                       D3D12DDI_RANGED_BARRIER_FLAG_ACQUIRE_0094 |
                       D3D12DDI_RANGED_BARRIER_FLAG_RELEASE_0094);
         const uint32_t flags = (uint32_t)ranged->Flags;

         /* 区间屏障在 _0094 的 DDI 里没有同步与访问字段（只有 Flags、资源、
          * 子资源与字节区间）：同步与访问保持 0（COMMON），只核 Flags 的已知
          * 位。 */
         if ((flags & ~known) != 0) {
            d3d12_video_list_fail(list, E_INVALIDARG,
                                  "%s: pBarriers[%u] RangedBarrier.Flags=0x%x "
                                  "has unknown bits", entry, (unsigned)i,
                                  (unsigned)flags);
            continue;
         }
         break;
      }
      default:
         d3d12_video_list_fail(list, E_INVALIDARG,
                               "%s: pBarriers[%u] Type=%u is not one of "
                               "D3D12DDI_BARRIER_TYPE (0..3)", entry,
                               (unsigned)i, (unsigned)barrier->Type);
         continue;
      }

      /* 拆分：两侧都是 SPLIT 的项互相矛盾，置列表错误；其余拆分两侧仍然核对
       * 同步位（SPLIT 本身不算同步位）。判定用 d3d12_ebar_rules.h 的同一份
       * 计划。 */
      split = d3d12_ebar_split_plan(sync_before, sync_after);
      if (split == D3D12_EBAR_SPLIT_INVALID) {
         d3d12_video_list_fail(list, E_INVALIDARG,
                               "%s: pBarriers[%u] SyncBefore=0x%x and "
                               "SyncAfter=0x%x both use SPLIT", entry,
                               (unsigned)i, (unsigned)sync_before,
                               (unsigned)sync_after);
         continue;
      }

      /* 同步与访问各核两侧：同步的允许集合是 SYNC_NONE（0，与 COMMON 同值）、
       * SYNC_ALL 与本类型的视频位（video_list_sync_bits）、SYNC_SPLIT——SPLIT
       * 是拆分屏障的标记位，上面的拆分判定把它当作拆分对的一半放行（两侧都是
       * SPLIT 拒绝），这里去掉标记位再核其余位；访问另收 NO_ACCESS。 */
      sync_before &= ~(uint32_t)D3D12DDI_BARRIER_SYNC_SPLIT;
      sync_after &= ~(uint32_t)D3D12DDI_BARRIER_SYNC_SPLIT;
      if ((sync_before & ~sync_allowed) != 0 ||
          (sync_after & ~sync_allowed) != 0) {
         d3d12_video_list_fail(list, E_INVALIDARG,
                               "%s: pBarriers[%u] SyncBefore=0x%x "
                               "SyncAfter=0x%x has sync bits outside this video "
                               "command list (video 0x%x, ALL 0x%x, SPLIT 0x%x, "
                               "COMMON 0)", entry,
                               (unsigned)i, (unsigned)sync_before,
                               (unsigned)sync_after,
                               (unsigned)(sync_allowed &
                                          (uint32_t)D3D12_EBAR_SYNC_VIDEO),
                               (unsigned)D3D12DDI_BARRIER_SYNC_ALL,
                               (unsigned)D3D12DDI_BARRIER_SYNC_SPLIT);
         continue;
      }
      if (((access_before & ~access_allowed) != 0 &&
           access_before != (uint32_t)D3D12DDI_BARRIER_ACCESS_NO_ACCESS) ||
          ((access_after & ~access_allowed) != 0 &&
           access_after != (uint32_t)D3D12DDI_BARRIER_ACCESS_NO_ACCESS)) {
         d3d12_video_list_fail(list, E_INVALIDARG,
                               "%s: pBarriers[%u] AccessBefore=0x%x "
                               "AccessAfter=0x%x has access bits outside this "
                               "video command list (video 0x%x, COMMON 0, "
                               "NO_ACCESS 0x%x)", entry, (unsigned)i,
                               (unsigned)access_before, (unsigned)access_after,
                               (unsigned)access_allowed,
                               (unsigned)D3D12DDI_BARRIER_ACCESS_NO_ACCESS);
         continue;
      }

      /* 纹理的两个布局按规则头的归类核一次：认识的布局并且队列位含这类视频
       * 队列才收（COMMON、UNDEFINED 与 VIDEO_QUEUE_COMMON 的队列位含全部视频
       * 队列）。 */
      if (barrier->Type == D3D12DDI_BARRIER_TYPE_TEXTURE) {
         struct d3d12_ebar_layout_info info;

         d3d12_ebar_layout_info(layout_before, &info);
         if (!info.known || (info.queue_mask & layout_queue) == 0) {
            d3d12_video_list_fail(list, E_INVALIDARG,
                                  "%s: pBarriers[%u] LayoutBefore=0x%x is not a "
                                  "layout of this video command list", entry,
                                  (unsigned)i, (unsigned)layout_before);
            continue;
         }
         d3d12_ebar_layout_info(layout_after, &info);
         if (!info.known || (info.queue_mask & layout_queue) == 0) {
            d3d12_video_list_fail(list, E_INVALIDARG,
                                  "%s: pBarriers[%u] LayoutAfter=0x%x is not a "
                                  "layout of this video command list", entry,
                                  (unsigned)i, (unsigned)layout_after);
            continue;
         }
      }

      d3d12_log_verbose("%s: video command list %p: pBarriers[%u] Type=%u "
                        "sync 0x%x->0x%x access 0x%x->0x%x layouts 0x%x->0x%x "
                        "accepted, no command is recorded",
                        entry, (void *)list, (unsigned)i,
                        (unsigned)barrier->Type, (unsigned)sync_before,
                        (unsigned)sync_after, (unsigned)access_before,
                        (unsigned)access_after, (unsigned)layout_before,
                        (unsigned)layout_after);
   }

   /* 与 pfnResourceBarrier 同一条关键行与同一个理由（每类列表第一次一行）。 */
   d3d12_log_first(entry, video_list_kind_name(queue_type),
                   "%s: video command list %p (%s): %u barrier item(s) checked, "
                   "no command is recorded: the work of one video queue runs in "
                   "order on one video context, cross-queue ordering is the "
                   "application's fences", entry, (void *)list,
                   video_list_kind_name(queue_type), (unsigned)NumBarriers);
}

/* ---- 受保护会话 ------------------------------------------------------------ */

void APIENTRY
d3d12_video_list_cmd_set_protected_resource_session(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HPROTECTEDRESOURCESESSION_0030 hProtectedResourceSession)
{
   const char *entry = "pfnSetProtectedResourceSession";
   struct video_list_cmd_target target;

   if (!video_list_cmd_target_record(hCommandList, entry, &target))
      return;

   /* 空句柄是规范要求的"写非受保护资源之前"的调用（[参考: DirectX-Specs/d3d/D3D12_Video_ProtectedResourceSupport.md]）：本驱动不报内容保护特性，非受
    * 保护资源本来就写得到，接受且不写日志、不改列表状态。 */
   if (hProtectedResourceSession.pDrvPrivate == NULL)
      return;

   /* 非空会话没有可设置的内容保护：写一行原因（带句柄值）并置列表错误，同一
    * 张列表只报第一次。 */
   video_list_cmd_target_fail(
      hCommandList, &target, E_NOTIMPL,
      "%s: hProtectedResourceSession=%p is not supported: this driver reports no "
      "content protection", entry, hProtectedResourceSession.pDrvPrivate);
}

/* ---- 视频扩展命令与运动估计（列表一级的永久桩） ---------------------------- */

HRESULT APIENTRY
d3d12_video_list_cmd_initialize_video_extension_command(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOEXTENSIONCOMMAND_0063 hDrvVideoExtensionCommand,
   const void *pInitializationParameters,
   SIZE_T InitializationParametersSizeInBytes)
{
   /* 参数不用：视频扩展命令不实现，置列表错误即返回。 */
   (void)hDrvVideoExtensionCommand;
   (void)pInitializationParameters;
   (void)InitializationParametersSizeInBytes;
   return video_list_not_implemented(
      hCommandList, "pfnInitializeVideoExtensionCommand");
}

HRESULT APIENTRY
d3d12_video_list_cmd_execute_video_extension_command(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOEXTENSIONCOMMAND_0063 hDrvVideoExtensionCommand,
   const void *pExecutionParameters,
   SIZE_T ExecutionParametersSizeInBytes)
{
   (void)hDrvVideoExtensionCommand;
   (void)pExecutionParameters;
   (void)ExecutionParametersSizeInBytes;
   return video_list_not_implemented(hCommandList,
                                     "pfnExecuteVideoExtensionCommand");
}

void APIENTRY
d3d12_video_list_cmd_estimate_motion(
   D3D12DDI_HCOMMANDLIST hCommandList,
   D3D12DDI_HVIDEOMOTIONESTIMATOR_0053 hDrvMotionEstimator,
   const D3D12DDI_VIDEO_MOTION_ESTIMATOR_OUTPUT_0053 *pOutputArguments,
   const D3D12DDI_VIDEO_MOTION_ESTIMATOR_INPUT_0053 *pInputArguments)
{
   (void)hDrvMotionEstimator;
   (void)pOutputArguments;
   (void)pInputArguments;
   (void)video_list_not_implemented(hCommandList, "pfnEstimateMotion");
}

void APIENTRY
d3d12_video_list_cmd_resolve_video_motion_vector_heap(
   D3D12DDI_HCOMMANDLIST hCommandList,
   const D3D12DDI_RESOLVE_VIDEO_MOTION_VECTOR_HEAP_OUTPUT_0060 *pOutputArguments,
   const D3D12DDI_RESOLVE_VIDEO_MOTION_VECTOR_HEAP_INPUT_0053 *pInputArguments)
{
   (void)pOutputArguments;
   (void)pInputArguments;
   (void)video_list_not_implemented(hCommandList,
                                    "pfnResolveVideoMotionVectorHeap");
}
