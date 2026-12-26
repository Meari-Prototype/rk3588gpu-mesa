/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VID-D12V-AUX
 */

/*
 * 视频列表的辅助命令（模块文档 rk3588gpu-win/docs/video/d3d12-video/aux-commands/）。
 *
 * 解码与编码列表的立即写入、时间戳的结束查询与汇集查询数据在这里录制：入口都先
 * 核对参数，再把命令录进伴随段的 PanVK 命令缓冲（d3d12_video_list_companion_cmdbuf），
 * 最后追加一条记录。伴随段执行时在段起点之后做这一段里的命令，所以三种立即写入模式
 * 在这里都满足"写入发生在前面的工作完成之后、后面的工作开始之前"；时间戳写的也是
 * 节点 0 的时间基（伴随队列在节点 0）；汇集查询数据的复制因此排在此前各段（含延后
 * 段的完成）之后。
 *
 * 核对次序与 3D 列表的同名入口一致：立即写入先看模式、4 字节对齐、地址所在缓冲
 * 与越界（d3d12_va_map.h 的查找表），MARKER_OUT 先录全局屏障；结束查询先看堆
 * 建出、堆的类型收这种查询、下标在范围内，再按查询类型分派：时间戳录后端的时间戳，
 * 视频解码统计记下本列表上最后一帧 DecodeFrame 并追加一条延后段的记录；汇集先看
 * 堆、堆的类型、区间、目的缓冲与目的区间，再按查询类型录复制。参数不合法写一行
 * 原因、忽略这一次调用（同一原因只写第一次），不进入出错态；后端缺失与后端失败
 * 按录制中的失败处理（进入出错态并经 pfnSetCommandListErrorCb 报一次）。
 *
 * 查询堆的初始化：两类查询都不需要（d3d12_query_heap_needs_init 回假）。时间戳与
 * 3D 列表同一做法（d3d12_cmd_query.h 的 d3d12_cmd_query_timestamp_end 与
 * _resolve）：结束查询在伴随段里写堆的查询池的这一个下标（后端先复位再写），随即
 * 复制进堆的内联缓冲的这一项并录一道传输屏障；解析从内联缓冲复制、再录一道屏障。
 * 同一个时间戳堆可以在视频列表上结束、在 3D 列表上解析，反过来也一样，两边读写的
 * 都是这块内联缓冲；没有结束过的下标解析为 0（建堆时清零）。统计堆的缓冲建堆时
 * 清零、延后段写完一项才被复制。
 *
 * 视频解码统计的执行：执行器把这一条交延后段的工作线程。工作线程读那一帧记录的执行
 * 结果（提交时的用户序号与所在角色），CPU 等那一帧的作业栅栏，按角色从上下文组取
 * 内核上下文句柄，经 kmod 的 0xE0B 取回内核判定，再按判定条件把
 * 32 字节写进统计堆的那一项（CPU 映射）。结果不可得时写一行原因，并按失败写一项。
 *
 * 追加的记录按执行器表的行报出：立即写入每一项的地址、值与模式，结束查询的堆与
 * 下标，汇集查询数据的堆、区间、目的缓冲与偏移。命令本身不在执行时提出，已经录在
 * 伴随段里；记录让执行时的详细行写出录制时之后仍可查的取值。
 *
 * 开始查询入口只写一行原因并忽略这一次调用（时间戳没有开始阶段）。
 *
 * 设谓词入口：资源为空是清除谓词，只清列表上的状态、不录命令；资源非空时核对它是
 * 建出的缓冲、偏移按 8 字节对齐、偏移加 8 字节不越过缓冲、操作是枚举内的两个值。
 * 参数合格时从命令池的临时缓冲取一格 8 字节，录一段伴随段把应用缓冲里那 8 字节拷进
 * 这一格（执行到这一小段时取值，此后应用改写原缓冲不影响已设的谓词），追加一条
 * SET_PREDICATION 记录，并把这一格的地址与操作记进列表；此后录的工作命令带这一份
 * 快照。工作线程按快照判定：跳过就不提交作业（解码统计按"作业不存在"写全 0）。
 * 受谓词管的缓冲拷贝不在伴随段录，由工作线程在判定之后经 video_copy_words（本单元
 * 提供字数换算与派发）在 W 专用队列上做；判定用的 8 字节也经同一个着色器拷进 W 的
 * 暂存格，CPU 读回之后按操作判。
 */

#include "d3d12_video_aux.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_query.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_internal_shader.h"
#include "d3d12_log.h"
#include "d3d12_query_heap.h"
#include "d3d12_query_rules.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_cmd.h"
#include "d3d12_video_dec.h"
#include "d3d12_video_dec_rules.h"
#include "d3d12_video_deferred.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_list.h"

#include "panfrost/lib/kmod/pan_wddm_kmod_video.h"

#include "rk3588gpu_wddm.h"

/* 立即写入的模式（D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032）：DEFAULT=0、
 * MARKER_IN=1、MARKER_OUT=2；取值在此之外的参数跳过。 */
#define D3D12_VIDEO_AUX_WBI_MODE_LAST                                         \
   ((uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT)

/* 一项立即写入的核对。返回 1 表示这一项可以写，*out_buffer 与 *out_offset 是目的
 * 地址所在的后端缓冲与其中的偏移，*out_reserved 是目的所在的保留缓冲（落在堆里
 * 时为 NULL）。返回 0 表示这一项要跳过：log 为真时写一行原因（同一原因只写第一次），
 * 为假时只判不写（同一次调用的后两个循环用它，避免同一项重复写原因）。 */
static int
video_aux_wbi_check(const char *entry,
                    D3D12DDI_HCOMMANDLIST hCommandList,
                    const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *param,
                    uint32_t mode, unsigned index, struct d3d12_device *dev,
                    bool log, void **out_buffer, uint64_t *out_offset,
                    const struct d3d12_resource **out_reserved)
{
   uint64_t address = param->Dst;
   const struct d3d12_resource *reserved = NULL;
   void *buffer = NULL;
   uint64_t offset = 0;
   uint64_t size = 0;

   if (mode > D3D12_VIDEO_AUX_WBI_MODE_LAST) {
      if (log) {
         D3D12_LOG_ONCE("video wbi mode",
                        "%s: video command list %p: pParams[%u] mode=%u is not "
                        "one of D3D12DDI_WRITEBUFFERIMMEDIATE_MODE (0..2), the "
                        "parameter is skipped",
                        entry, hCommandList.pDrvPrivate, index, (unsigned)mode);
      }
      return 0;
   }

   /* 目的地址按 4 字节对齐（一次写 4 字节）。 */
   if ((address & 3) != 0) {
      if (log) {
         D3D12_LOG_ONCE("video wbi unaligned",
                        "%s: video command list %p: pParams[%u] Dst=0x%016llx "
                        "is not 4-byte aligned, the parameter is skipped",
                        entry, hCommandList.pDrvPrivate, index,
                        (unsigned long long)address);
      }
      return 0;
   }

   /* 经查找表找所在缓冲：地址不在任何建出的缓冲里时跳过（模块文档
    * memory/gpu-va/ 的"查找表"）。保留缓冲也登记在表里，命中时一并交出资源。 */
   if (!d3d12_va_map_lookup_reserved(&dev->va_map, address, &buffer, &offset,
                                     &size, &reserved)) {
      if (log) {
         D3D12_LOG_ONCE("video wbi no buffer",
                        "%s: video command list %p: pParams[%u] Dst=0x%016llx "
                        "is not inside any created buffer, the parameter is "
                        "skipped",
                        entry, hCommandList.pDrvPrivate, index,
                        (unsigned long long)address);
      }
      return 0;
   }

   /* 地址命中之后 4 字节仍不得越过缓冲末尾。 */
   if (size < 4 || offset > size - 4) {
      if (log) {
         D3D12_LOG_ONCE("video wbi range",
                        "%s: video command list %p: pParams[%u] Dst=0x%016llx: "
                        "the 4-byte write crosses the end of the buffer "
                        "(offset=%llu, buffer size=%llu), the parameter is "
                        "skipped",
                        entry, hCommandList.pDrvPrivate, index,
                        (unsigned long long)address,
                        (unsigned long long)offset,
                        (unsigned long long)size);
      }
      return 0;
   }

   *out_buffer = buffer;
   *out_offset = offset;
   *out_reserved = reserved;
   return 1;
}

/* 一次调用里命中的保留缓冲，至多记这么多份再录一次清零（见
 * d3d12_video_aux_write_buffer_immediate 第二遍之后的注释）。 */
#define D3D12_VIDEO_AUX_WBI_RESERVED_MAX 8u

/* 在伴随段里录 reserved 前 *inout_count 份资源的零页清零，录完把个数清零。失败时
 * 列表进入出错态（原因行写出写入的项数与返回码），回假。 */
static bool
video_aux_wbi_clear_reserved(struct d3d12_video_list *list,
                             struct d3d12_device *dev, void *cmdbuf,
                             const struct d3d12_resource **reserved,
                             uint32_t *inout_count, const char *entry)
{
   HRESULT hr;

   if (*inout_count == 0u)
      return true;
   hr = d3d12_reserved_record_zero_page_clear(dev, cmdbuf, reserved,
                                              *inout_count, entry);
   if (FAILED(hr)) {
      d3d12_video_list_fail(
         list, hr,
         "pfnWriteBufferImmediate: the zero-page clear after the write(s) to %u "
         "reserved buffer(s) is not recorded: HRESULT 0x%08lx",
         (unsigned)*inout_count, (unsigned long)hr);
      return false;
   }
   *inout_count = 0u;
   return true;
}

/* MARKER_OUT 的全局屏障：这一项之前的命令全部完成，写对后续命令与 CPU 可见
 * （常量与 3D 列表的同名入口相同）。 */
static HRESULT
video_aux_marker_barrier(struct d3d12_device *dev, void *cmdbuf)
{
   return dev->backend->cmd->cmd_barrier(
      dev, cmdbuf, D3D12_CMD_STAGE_ALL_COMMANDS, D3D12_CMD_ACCESS_MEMORY_WRITE,
      D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST,
      D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE |
         D3D12_CMD_ACCESS_HOST_READ);
}

/* 本列表上录制到现在为止最后一条 D3D12_VIDEO_CMD_DECODE_FRAME 记录的载荷；没有
 * 时返回 NULL。视频解码统计的结束查询记下它，执行时按它读那一帧的结果。 */
static const void *
video_aux_last_decode_record(const struct d3d12_video_list *list)
{
   const struct d3d12_video_cmd_record *record =
      d3d12_video_list_first_record(list);
   const void *last = NULL;

   while (record != NULL) {
      if (record->kind == D3D12_VIDEO_CMD_DECODE_FRAME)
         last = d3d12_video_cmd_payload(record);
      record = record->next;
   }
   return last;
}

/* 一帧的整帧块数，按编码格式的块大小取整：H.264 是 16×16 宏块，HEVC 是 64×64
 * CTB，VP9 与 AV1 是 64×64 超级块。解码统计在作业失败时把宏块数写整帧的同一数
 * 。 */
static uint64_t
video_aux_frame_blocks(uint32_t codec, uint32_t width, uint32_t height)
{
   uint32_t block = 16u;

   switch (codec) {
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN:
   case D3D12_VIDEO_DEC_CODEC_HEVC_MAIN10:
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE0:
   case D3D12_VIDEO_DEC_CODEC_VP9_PROFILE2:
   case D3D12_VIDEO_DEC_CODEC_AV1_MAIN:
      block = 64u;
      break;
   default:
      break;
   }
   if (width == 0u || height == 0u)
      return 0u;
   return (uint64_t)((width + block - 1u) / block) *
          (uint64_t)((height + block - 1u) / block);
}

void APIENTRY
d3d12_video_aux_write_buffer_immediate(
   D3D12DDI_HCOMMANDLIST hCommandList, UINT Count,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *pParams,
   const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *pModes)
{
   const char *entry = "pfnWriteBufferImmediate";
   struct d3d12_video_list *list;
   struct d3d12_device *dev;
   struct d3d12_video_aux_wbi_cmd *record;
   void *cmdbuf;
   void *buffer = NULL;
   const struct d3d12_resource *hit = NULL;
   const struct d3d12_resource *reserved[D3D12_VIDEO_AUX_WBI_RESERVED_MAX];
   uint32_t reserved_count = 0;
   uint64_t offset = 0;
   uint64_t bytes;
   uint32_t accepted = 0;
   uint32_t written;
   uint32_t i;
   HRESULT hr;

   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;
   dev = d3d12_video_list_device(list);
   if (dev == NULL) {
      D3D12_LOG_ONCE("video wbi without device",
                     "%s: video command list %p has no device, the %u "
                     "parameter(s) are not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned)Count);
      return;
   }

   if (Count == 0) {
      d3d12_log_verbose("%s: video command list %p: count 0, nothing recorded",
                        entry, hCommandList.pDrvPrivate);
      return;
   }
   if (pParams == NULL) {
      D3D12_LOG_ONCE("video wbi null params",
                     "%s: video command list %p: invalid argument: pParams is "
                     "NULL but Count=%u, the call is skipped",
                     entry, hCommandList.pDrvPrivate, (unsigned)Count);
      return;
   }

   /* 第一遍：核对每一项。全都不合法时不取伴随段、不追加记录。 */
   for (i = 0; i < Count; ++i) {
      const uint32_t mode =
         pModes != NULL ? (uint32_t)pModes[i]
                        : (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;

      if (video_aux_wbi_check(entry, hCommandList, &pParams[i], mode, i, dev,
                              true, &buffer, &offset, &hit))
         ++accepted;
   }
   if (accepted == 0)
      return;

   if (dev->backend == NULL || dev->backend->cmd->cmd_update_buffer == NULL) {
      d3d12_video_list_fail(
         list, E_FAIL,
         "pfnWriteBufferImmediate: the %u write(s) are not recorded: this build "
         "has no command update backend (cmd_update_buffer is missing)",
         accepted);
      return;
   }

   /* 伴随段的命令缓冲。第一遍历数时不取，二次的写入录在同一段里：这一段执行时
    * 在段起点之后，写入因此排在前面的工作之后。 */
   cmdbuf = d3d12_video_list_companion_cmdbuf(list);
   if (cmdbuf == NULL)
      return;

   /* 第二遍：录屏障与写入，静默地判同一组条件（一次调用里条件不变）。 */
   for (i = 0; i < Count; ++i) {
      const uint32_t mode =
         pModes != NULL ? (uint32_t)pModes[i]
                        : (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;
      const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *param = &pParams[i];

      if (!video_aux_wbi_check(entry, hCommandList, param, mode, i, dev, false,
                               &buffer, &offset, &hit))
         continue;

      if (mode == (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT) {
         if (dev->backend->cmd->cmd_barrier == NULL) {
            d3d12_video_list_fail(
               list, E_FAIL,
               "pfnWriteBufferImmediate: the write of pParams[%u] Dst=0x%016llx "
               "is not recorded: this build has no command barrier backend, the "
               "MARKER_OUT barrier is missing",
               i, (unsigned long long)param->Dst);
            return;
         }
         hr = video_aux_marker_barrier(dev, cmdbuf);
         if (FAILED(hr)) {
            d3d12_video_list_fail(
               list, hr,
               "pfnWriteBufferImmediate: the write of pParams[%u] Dst=0x%016llx "
               "is not recorded: backend cmd_barrier (MARKER_OUT) returned "
               "HRESULT 0x%08lx",
               i, (unsigned long long)param->Dst, (unsigned long)hr);
            return;
         }
      }

      /* 数据指针指向调用方的参数数组：后端在录制时同步复制。 */
      hr = dev->backend->cmd->cmd_update_buffer(dev, cmdbuf, buffer, offset,
                                           sizeof(param->Value), &param->Value);
      if (FAILED(hr)) {
         d3d12_video_list_fail(
            list, hr,
            "pfnWriteBufferImmediate: the write of pParams[%u] Dst=0x%016llx is "
            "not recorded: backend cmd_update_buffer returned HRESULT 0x%08lx "
            "(buffer %p, offset=%llu, size=4, value=0x%08x)",
            i, (unsigned long long)param->Dst, (unsigned long)hr, buffer,
            (unsigned long long)offset, (unsigned)param->Value);
         return;
      }

      /* 命中保留缓冲：记下这份资源（同一调用里只记一次），写完之后清它的零页。
       * 记满时先把已记的清掉再记：清零排在已录的写入之后，此后的写入再记一次。 */
      if (hit != NULL) {
         uint32_t j = 0;

         while (j < reserved_count && reserved[j] != hit)
            j++;
         if (j == reserved_count) {
            if (reserved_count == D3D12_VIDEO_AUX_WBI_RESERVED_MAX &&
                !video_aux_wbi_clear_reserved(list, dev, cmdbuf, reserved,
                                              &reserved_count, entry))
               return;
            reserved[reserved_count++] = hit;
         }
      }
   }

   /* 层级 2 的零页清零：写到保留缓冲 NULL 块的值落在那份资源的零页上，规范要求它
    * 被丢弃（"Writes to NULL-mapped tiles are discarded."
    * [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/ne-d3d12-d3d12_tiled_resources_tier.md:95-96]）。清零录在写入的同一段
    * 伴随段里、排在全部写入之后（d3d12_reserved_record_zero_page_clear），这一段
    * 此后的命令与此后的各段都读到 0；层级低于 2 时不录。 */
   if (!video_aux_wbi_clear_reserved(list, dev, cmdbuf, reserved,
                                     &reserved_count, entry))
      return;

   /* 记录：载荷是录下的各项，执行器的这一行按它写详细行。 */
   bytes = sizeof(*record) + (uint64_t)accepted * sizeof(record->items[0]);
   record = d3d12_video_list_append(list, D3D12_VIDEO_CMD_WRITE_BUFFER_IMMEDIATE,
                                    (size_t)bytes);
   if (record == NULL)
      return;
   memset(record, 0, (size_t)bytes);
   record->count = accepted;
   written = 0;
   for (i = 0; i < Count; ++i) {
      const uint32_t mode =
         pModes != NULL ? (uint32_t)pModes[i]
                        : (uint32_t)D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT;

      if (!video_aux_wbi_check(entry, hCommandList, &pParams[i], mode, i, dev,
                               false, &buffer, &offset, &hit))
         continue;
      record->items[written].dst = pParams[i].Dst;
      record->items[written].value = pParams[i].Value;
      record->items[written].mode = mode;
      ++written;
   }

   d3d12_log_verbose("%s: video command list %p: %u write(s) recorded into the "
                     "companion segment (%u parameter(s) skipped)",
                     entry, hCommandList.pDrvPrivate, (unsigned)written,
                     (unsigned)(Count - accepted));
}

void APIENTRY
d3d12_video_aux_begin_query(D3D12DDI_HCOMMANDLIST hCommandList,
                            D3D12DDI_HQUERYHEAP hQueryHeap,
                            D3D12DDI_QUERY_TYPE QueryType, UINT Index)
{
   struct d3d12_video_list *list;

   (void)hQueryHeap;
   if (!d3d12_video_list_record(hCommandList, "pfnBeginQuery", &list))
      return;
   (void)list;

   if (QueryType == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
      D3D12_LOG_ONCE("video timestamp begin",
                     "pfnBeginQuery: video command list %p: QueryType=%u "
                     "(TIMESTAMP), Index=%u: a timestamp query has no begin "
                     "phase, the call is ignored",
                     hCommandList.pDrvPrivate, (unsigned)QueryType,
                     (unsigned)Index);
      return;
   }
   D3D12_LOG_ONCE("video begin query not implemented",
                  "pfnBeginQuery: video command list %p: QueryType=%u, Index=%u "
                  "is not implemented yet on a video command list, the call is "
                  "ignored",
                  hCommandList.pDrvPrivate, (unsigned)QueryType, (unsigned)Index);
}

void APIENTRY
d3d12_video_aux_end_query(D3D12DDI_HCOMMANDLIST hCommandList,
                          D3D12DDI_HQUERYHEAP hQueryHeap,
                          D3D12DDI_QUERY_TYPE QueryType, UINT EndIndex)
{
   const char *entry = "pfnEndQuery";
   struct d3d12_video_list *list;
   struct d3d12_device *dev;
   struct d3d12_query_heap *heap =
      (struct d3d12_query_heap *)hQueryHeap.pDrvPrivate;
   struct d3d12_video_aux_query_cmd *record;
   D3D12DDI_QUERY_HEAP_TYPE heap_type;
   const void *decode_record;
   void *stats_cpu;
   void *cmdbuf;
   void *pool;
   uint32_t count;
   HRESULT hr;

   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;
   dev = d3d12_video_list_device(list);
   if (dev == NULL) {
      D3D12_LOG_ONCE("video end query without device",
                     "%s: video command list %p has no device, the QueryType=%u "
                     "query is not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned)QueryType);
      return;
   }

   if (heap == NULL) {
      D3D12_LOG_ONCE("video end query heap null",
                     "%s: video command list %p: query heap handle is NULL but "
                     "QueryType=%u EndIndex=%u, the call is ignored",
                     entry, hCommandList.pDrvPrivate, (unsigned)QueryType,
                     (unsigned)EndIndex);
      return;
   }
   if (!d3d12_query_heap_is_created(heap)) {
      D3D12_LOG_ONCE("video end query heap not created",
                     "%s: video command list %p: query heap %p is not a created "
                     "query heap (QueryType=%u, EndIndex=%u), the call is "
                     "ignored",
                     entry, hCommandList.pDrvPrivate, (void *)heap,
                     (unsigned)QueryType, (unsigned)EndIndex);
      return;
   }

   /* 时间戳照规范的规则在结束处写（伴随段，节点 0 的时间基）；视频解码统计进延后
    * 段（工作线程等这一帧的作业、读内核结果、写统计堆的一项）；其余类型写原因
    * 忽略。 */
   if (QueryType != D3D12DDI_QUERY_TYPE_TIMESTAMP &&
       QueryType != D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS) {
      D3D12_LOG_ONCE("video end query type",
                     "%s: video command list %p: QueryType=%u (heap %p, "
                     "EndIndex=%u) is not accepted on a video command list, the "
                     "call is ignored",
                     entry, hCommandList.pDrvPrivate, (unsigned)QueryType,
                     (void *)heap, (unsigned)EndIndex);
      return;
   }

   heap_type = d3d12_query_heap_type(heap);
   if (!d3d12_query_type_matches_heap(heap_type, QueryType)) {
      D3D12_LOG_ONCE("video end query heap type",
                     "%s: video command list %p: query heap %p was created with "
                     "Type=%u (0x%x) and does not accept QueryType=%u, the call "
                     "is ignored",
                     entry, hCommandList.pDrvPrivate, (void *)heap,
                     (unsigned)heap_type, (unsigned)heap_type, (unsigned)QueryType);
      return;
   }

   count = d3d12_query_heap_query_count(heap);
   if (EndIndex >= count) {
      D3D12_LOG_ONCE("video end query index",
                     "%s: video command list %p: EndIndex=%u is outside the "
                     "query heap %p (count=%u), the call is ignored",
                     entry, hCommandList.pDrvPrivate, (unsigned)EndIndex,
                     (void *)heap, (unsigned)count);
      return;
   }

   if (QueryType == D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS) {
      /* 只有解码列表收这一类查询：编码列表的结束查询走同一个入口，写原因忽略
       * （处理列表的结束查询装 3D 列表的实现，在那里按堆类型拒绝）。 */
      if (d3d12_video_list_queue_type(list) !=
          D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) {
         D3D12_LOG_ONCE("video decode statistics list type",
                        "%s: video command list %p: QueryType=%u (heap %p, "
                        "EndIndex=%u) is recorded only on a video decode command "
                        "list; this list has QueueFlags=0x%x, the call is "
                        "ignored",
                        entry, hCommandList.pDrvPrivate, (unsigned)QueryType,
                        (void *)heap, (unsigned)EndIndex,
                        (unsigned)d3d12_video_list_queue_type(list));
         return;
      }
      stats_cpu = d3d12_query_heap_video_decode_stats_cpu(heap);
      if (stats_cpu == NULL) {
         D3D12_LOG_ONCE("video decode statistics no mapping",
                        "%s: video command list %p: query heap %p (EndIndex=%u) "
                        "has no CPU mapping of its statistics buffer; the call "
                        "is ignored",
                        entry, hCommandList.pDrvPrivate, (void *)heap,
                        (unsigned)EndIndex);
         return;
      }

      /* 本列表上这条结束查询之前的那一帧。没有时这一项写全 0 并写一行原因：
       * 执行时也就没有可等的作业，不再录一条延后段。 */
      decode_record = video_aux_last_decode_record(list);
      if (decode_record == NULL) {
         memset((uint8_t *)stats_cpu + (size_t)EndIndex * 32u, 0, 32u);
         D3D12_LOG_ONCE("video decode statistics without frame",
                        "pfnEndQuery: video command list %p: no DecodeFrame record "
                        "precedes the video decode statistics query of heap %p "
                        "index=%u; the 32 bytes of this index are written as zero",
                        hCommandList.pDrvPrivate, (void *)heap,
                        (unsigned)EndIndex);
         return;
      }

      record = d3d12_video_list_append(list, D3D12_VIDEO_CMD_END_QUERY,
                                       sizeof(*record));
      if (record == NULL)
         return;
      memset(record, 0, sizeof(*record));
      record->heap = heap;
      record->decode_record = decode_record;
      record->pool = NULL;
      record->index = (uint32_t)EndIndex;
      record->query_type = (uint32_t)QueryType;
      d3d12_log_verbose("%s: video command list %p: video decode statistics "
                        "recorded: heap %p index=%u frame %p",
                        entry, hCommandList.pDrvPrivate, (void *)heap,
                        (unsigned)EndIndex, decode_record);
      return;
   }

   if (!d3d12_cmd_query_timestamp_backend_ready(dev, false)) {
      d3d12_video_list_fail(
         list, E_FAIL,
         "pfnEndQuery: the timestamp of heap %p index %u is not recorded: this "
         "build has no timestamp command backend (write timestamp, copy query "
         "results and barrier are needed)",
         (void *)heap, (unsigned)EndIndex);
      return;
   }
   pool = d3d12_query_heap_backend_pool(heap);

   /* 伴随段的命令缓冲：时间戳写的是节点 0 的时间基（伴随队列在节点 0），与
    * 节点 0 的队列、运行时的标定同一个时间基。 */
   cmdbuf = d3d12_video_list_companion_cmdbuf(list);
   if (cmdbuf == NULL)
      return;

   /* 写进查询池、复制进内联缓冲、录屏障，与 3D 列表同一个函数。 */
   {
      const char *step;

      hr = d3d12_cmd_query_timestamp_end(dev, cmdbuf, heap, (uint32_t)EndIndex,
                                         &step);
      if (FAILED(hr)) {
         d3d12_video_list_fail(
            list, hr,
            "pfnEndQuery: the timestamp is not recorded: %s failed with HRESULT "
            "0x%08lx (heap %p, pool %p, index=%u)",
            step, (unsigned long)hr, (void *)heap, pool, (unsigned)EndIndex);
         return;
      }
   }

   record = d3d12_video_list_append(list, D3D12_VIDEO_CMD_END_QUERY,
                                    sizeof(*record));
   if (record == NULL)
      return;
   memset(record, 0, sizeof(*record));
   record->heap = heap;
   record->pool = pool;
   record->decode_record = NULL;
   record->index = (uint32_t)EndIndex;
   record->query_type = (uint32_t)QueryType;

   d3d12_log_verbose("%s: video command list %p: timestamp recorded into the "
                     "companion segment: heap %p index=%u",
                     entry, hCommandList.pDrvPrivate, (void *)heap,
                     (unsigned)EndIndex);
}

/* 一条汇集查询数据记录的载荷：读哪一段、写到哪、一项多少字节。命令已经录在
 * 这条记录之前的伴随段命令缓冲里，本结构让执行器写一行详细行。 */
struct d3d12_video_aux_resolve_cmd {
   void *heap;
   void *pool;           /* 恒为 NULL：两类查询都从缓冲复制 */
   void *dest_buffer;    /* 目的缓冲（后端句柄） */
   void *src_buffer;     /* 源：时间戳堆的内联缓冲或统计堆的内部缓冲 */
   uint64_t dest_offset; /* 目的缓冲里的偏移（含缓冲在堆里的放置偏移） */
   uint64_t src_offset;  /* 源缓冲里的偏移 */
   uint64_t bytes;       /* 复制的字节数 */
   uint64_t stride;      /* 一项结果的字节数 */
   uint32_t start;
   uint32_t count;
   uint32_t query_type;
};

void APIENTRY
d3d12_video_aux_resolve_query_data(D3D12DDI_HCOMMANDLIST hCommandList,
                                   D3D12DDI_HQUERYHEAP hQueryHeap,
                                   D3D12DDI_QUERY_TYPE QueryType,
                                   UINT StartElement, UINT ElementCount,
                                   D3D12DDI_HRESOURCE hDrvDestinationBuffer,
                                   UINT64 DestinationOffset)
{
   const char *entry = "pfnResolveQueryData";
   struct d3d12_video_list *list;
   struct d3d12_device *dev;
   struct d3d12_query_heap *heap =
      (struct d3d12_query_heap *)hQueryHeap.pDrvPrivate;
   const struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   struct d3d12_video_aux_resolve_cmd *record;
   D3D12DDI_QUERY_HEAP_TYPE heap_type;
   void *buffer = NULL;
   void *src_buffer = NULL;
   void *pool = NULL;
   void *cmdbuf;
   uint64_t buffer_base = 0;
   uint64_t src_offset = 0;
   uint64_t result_size;
   uint64_t num_bytes;
   UINT64 dest_size;
   uint32_t count;
   const char *step = NULL;
   HRESULT hr;

   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;
   dev = d3d12_video_list_device(list);
   if (dev == NULL) {
      D3D12_LOG_ONCE("video resolve without device",
                     "%s: video command list %p has no device, the QueryType=%u "
                     "resolve is not recorded",
                     entry, hCommandList.pDrvPrivate, (unsigned)QueryType);
      return;
   }

   if (heap == NULL) {
      D3D12_LOG_ONCE("video resolve heap null",
                     "%s: video command list %p: query heap handle is NULL but "
                     "QueryType=%u StartElement=%u ElementCount=%u, the call is "
                     "ignored",
                     entry, hCommandList.pDrvPrivate, (unsigned)QueryType,
                     (unsigned)StartElement, (unsigned)ElementCount);
      return;
   }
   if (!d3d12_query_heap_is_created(heap)) {
      D3D12_LOG_ONCE("video resolve heap not created",
                     "%s: video command list %p: query heap %p is not a created "
                     "query heap (QueryType=%u, StartElement=%u, ElementCount=%u), "
                     "the call is ignored",
                     entry, hCommandList.pDrvPrivate, (void *)heap,
                     (unsigned)QueryType, (unsigned)StartElement,
                     (unsigned)ElementCount);
      return;
   }

   /* 视频列表只汇集时间戳与视频解码统计两种；其余类型由 3D 列表一侧处理。 */
   if (QueryType != D3D12DDI_QUERY_TYPE_TIMESTAMP &&
       QueryType != D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS) {
      D3D12_LOG_ONCE("video resolve query type",
                     "%s: video command list %p: QueryType=%u (heap %p, "
                     "StartElement=%u, ElementCount=%u) is not accepted on a video "
                     "command list, the call is ignored",
                     entry, hCommandList.pDrvPrivate, (unsigned)QueryType,
                     (void *)heap, (unsigned)StartElement,
                     (unsigned)ElementCount);
      return;
   }

   heap_type = d3d12_query_heap_type(heap);
   if (!d3d12_query_type_matches_heap(heap_type, QueryType)) {
      D3D12_LOG_ONCE("video resolve heap type",
                     "%s: video command list %p: query heap %p was created with "
                     "Type=%u (0x%x) and does not accept QueryType=%u, the call "
                     "is ignored",
                     entry, hCommandList.pDrvPrivate, (void *)heap,
                     (unsigned)heap_type, (unsigned)heap_type, (unsigned)QueryType);
      return;
   }

   /* 视频解码统计只有解码列表写得出（编码列表的结束查询按同一规则拒绝），汇集
    * 同样只在解码列表上收；处理列表的汇集装 3D 列表的实现，不经本入口。 */
   if (QueryType == D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS &&
       d3d12_video_list_queue_type(list) !=
          D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) {
      D3D12_LOG_ONCE("video decode statistics resolve list type",
                     "%s: video command list %p: QueryType=%u (heap %p, "
                     "StartElement=%u, ElementCount=%u) is resolved only on a "
                     "video decode command list; this list has QueueFlags=0x%x, "
                     "the call is ignored",
                     entry, hCommandList.pDrvPrivate, (unsigned)QueryType,
                     (void *)heap, (unsigned)StartElement,
                     (unsigned)ElementCount,
                     (unsigned)d3d12_video_list_queue_type(list));
      return;
   }

   /* 0 个什么也不做（不是拒绝）。 */
   if (ElementCount == 0) {
      d3d12_log_verbose("%s: video command list %p: element count 0, nothing "
                        "recorded", entry, hCommandList.pDrvPrivate);
      return;
   }

   count = d3d12_query_heap_query_count(heap);
   /* 起始下标加个数越过堆的查询个数：三个量都按 64 位算，和不可能回绕。 */
   if ((UINT64)StartElement + (UINT64)ElementCount > count) {
      D3D12_LOG_ONCE("video resolve range out of heap",
                     "%s: video command list %p: StartElement=%u plus "
                     "ElementCount=%u exceeds the query heap %p (count=%u), the "
                     "call is ignored",
                     entry, hCommandList.pDrvPrivate, (unsigned)StartElement,
                     (unsigned)ElementCount, (void *)heap, (unsigned)count);
      return;
   }

   /* 目的必须是建出的缓冲（与 3D 列表的汇集同一写法）。 */
   resource = (const struct d3d12_resource *)hDrvDestinationBuffer.pDrvPrivate;
   if (resource == NULL) {
      D3D12_LOG_ONCE("video resolve dest handle is NULL",
                     "%s: video command list %p: hDrvDestinationBuffer handle is "
                     "NULL (heap %p, StartElement=%u, ElementCount=%u), the call "
                     "is ignored",
                     entry, hCommandList.pDrvPrivate, (void *)heap,
                     (unsigned)StartElement, (unsigned)ElementCount);
      return;
   }
   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("video resolve dest not created",
                     "%s: video command list %p: hDrvDestinationBuffer %p is not "
                     "a created buffer, the call is ignored",
                     entry, hCommandList.pDrvPrivate, (const void *)resource);
      return;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      D3D12_LOG_ONCE("video resolve dest not a buffer",
                     "%s: video command list %p: hDrvDestinationBuffer %p "
                     "ResourceType=%u is not BUFFER (%u), the call is ignored",
                     entry, hCommandList.pDrvPrivate, (const void *)resource,
                     desc == NULL ? 0u : (unsigned)desc->ResourceType,
                     (unsigned)D3D12DDI_RT_BUFFER);
      return;
   }
   buffer = d3d12_resource_backend_buffer(resource, &buffer_base);
   if (buffer == NULL) {
      D3D12_LOG_ONCE("video resolve dest no backend buffer",
                     "%s: video command list %p: hDrvDestinationBuffer %p has no "
                     "backend buffer, the call is ignored",
                     entry, hCommandList.pDrvPrivate, (const void *)resource);
      return;
   }

   /* 目的偏移按 8 字节对齐：两种查询一项结果都是 8 的倍数。 */
   if ((DestinationOffset & 7) != 0) {
      D3D12_LOG_ONCE("video resolve dest unaligned",
                     "%s: video command list %p: DestinationOffset=%llu is not "
                     "8-byte aligned, the call is ignored",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned long long)DestinationOffset);
      return;
   }

   /* 目的区间：偏移不超过大小、一项结果的字节数 × 个数不超过剩余空间。三个量都
    * 是 64 位，两个比较都不可能溢出。 */
   result_size = d3d12_query_result_size(QueryType);
   num_bytes = (UINT64)ElementCount * result_size;
   dest_size = d3d12_resource_size(resource);
   if (DestinationOffset > dest_size ||
       num_bytes > dest_size - DestinationOffset) {
      D3D12_LOG_ONCE("video resolve dest range rejected",
                     "%s: video command list %p: DestinationOffset=%llu plus "
                     "%llu bytes (%u results) exceeds the destination buffer %p "
                     "size=%llu, the call is ignored",
                     entry, hCommandList.pDrvPrivate,
                     (unsigned long long)DestinationOffset,
                     (unsigned long long)num_bytes, (unsigned)ElementCount,
                     (const void *)resource, (unsigned long long)dest_size);
      return;
   }

   /* 每类查询要用的后端项：时间戳把堆的内联缓冲整段复制（一项 8 字节）并录屏障，
    * 视频解码统计把堆的内部缓冲整段复制（一项 32 字节）。缺项时按录制中的失败
    * 处理。 */
   if (dev->backend == NULL) {
      D3D12_LOG_ONCE("no video resolve backend",
                     "%s: video command list %p: this build has no command "
                     "backend, the resolve of heap %p is not recorded",
                     entry, hCommandList.pDrvPrivate, (void *)heap);
      d3d12_video_list_fail(list, E_FAIL,
                            "pfnResolveQueryData: the %u result(s) of heap %p are "
                            "not recorded: this build has no command backend",
                            (unsigned)ElementCount, (void *)heap);
      return;
   }
   if (QueryType == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
      if (!d3d12_cmd_query_timestamp_backend_ready(dev, true)) {
         D3D12_LOG_ONCE("no timestamp resolve backend",
                        "%s: video command list %p: this build has no buffer copy "
                        "or barrier backend, the timestamp resolve of heap %p is "
                        "not recorded",
                        entry, hCommandList.pDrvPrivate, (void *)heap);
         d3d12_video_list_fail(list, E_FAIL,
                               "pfnResolveQueryData: the %u timestamp(s) of heap "
                               "%p are not recorded: this build has no buffer "
                               "copy or barrier backend",
                               (unsigned)ElementCount, (void *)heap);
         return;
      }
      src_buffer = d3d12_query_heap_inline_buffer(heap);
      if (src_buffer == NULL) {
         D3D12_LOG_ONCE("timestamp heap without an inline buffer",
                        "%s: video command list %p: query heap %p has no inline "
                        "buffer, the timestamp resolve is not recorded",
                        entry, hCommandList.pDrvPrivate, (void *)heap);
         d3d12_video_list_fail(list, E_FAIL,
                               "pfnResolveQueryData: the %u timestamp(s) of heap "
                               "%p are not recorded: the heap has no inline "
                               "buffer",
                               (unsigned)ElementCount, (void *)heap);
         return;
      }
      /* 源是堆的内联缓冲里的第 StartElement 项（一项 8 字节）。 */
      src_offset = (uint64_t)StartElement * result_size;
   } else {
      if (dev->backend->cmd->cmd_copy_buffer == NULL) {
         D3D12_LOG_ONCE("no query copy buffer backend",
                        "%s: video command list %p: this build has no buffer copy "
                        "backend, the video decode statistics resolve of heap %p "
                        "is not recorded",
                        entry, hCommandList.pDrvPrivate, (void *)heap);
         d3d12_video_list_fail(list, E_FAIL,
                               "pfnResolveQueryData: the %u video decode "
                               "statistics item(s) of heap %p are not recorded: "
                               "this build has no buffer copy backend",
                               (unsigned)ElementCount, (void *)heap);
         return;
      }
      src_buffer = d3d12_query_heap_video_decode_stats_buffer(heap);
      if (src_buffer == NULL) {
         D3D12_LOG_ONCE("video decode statistics heap without a buffer",
                        "%s: video command list %p: query heap %p has no "
                        "statistics buffer, the resolve is not recorded",
                        entry, hCommandList.pDrvPrivate, (void *)heap);
         d3d12_video_list_fail(list, E_FAIL,
                               "pfnResolveQueryData: the %u video decode "
                               "statistics item(s) of heap %p are not recorded: "
                               "the heap has no statistics buffer",
                               (unsigned)ElementCount, (void *)heap);
         return;
      }
      /* 源是堆的内部缓冲里的第 StartElement 项（一项 32 字节）。 */
      src_offset = (uint64_t)StartElement * result_size;
   }

   /* 伴随段的命令缓冲：这一段排在它之前录的各条之后，因此也排在上一段延后段的
    * 完成之后（主上下文的段起点 P 只在此前各等待满足之后才发出）。 */
   cmdbuf = d3d12_video_list_companion_cmdbuf(list);
   if (cmdbuf == NULL)
      return;

   if (QueryType == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
      /* 与 3D 列表同一个函数：复制内联缓冲的一段、再录一道屏障。 */
      hr = d3d12_cmd_query_timestamp_resolve(
         dev, cmdbuf, heap, (uint32_t)StartElement, (uint32_t)ElementCount,
         buffer, buffer_base + DestinationOffset, entry, hCommandList.pDrvPrivate,
         &step);
   } else {
      step = "backend cmd_copy_buffer";
      hr = dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, buffer,
                                         buffer_base + DestinationOffset,
                                         src_buffer, src_offset, num_bytes);
   }
   if (FAILED(hr)) {
      d3d12_video_list_fail(
         list, hr,
         "pfnResolveQueryData: the %u result(s) of heap %p are not recorded: "
         "%s failed with HRESULT 0x%08lx (buffer %p, offset=%llu, source %p, "
         "source offset=%llu, %llu byte(s))",
         (unsigned)ElementCount, (void *)heap, step,
         (unsigned long)hr, buffer,
         (unsigned long long)(buffer_base + DestinationOffset), src_buffer,
         (unsigned long long)src_offset, (unsigned long long)num_bytes);
      return;
   }

   record = d3d12_video_list_append(list, D3D12_VIDEO_CMD_RESOLVE_QUERY_DATA,
                                    sizeof(*record));
   if (record == NULL)
      return;
   memset(record, 0, sizeof(*record));
   record->heap = heap;
   record->pool = pool;
   record->dest_buffer = buffer;
   record->src_buffer = src_buffer;
   record->dest_offset = buffer_base + DestinationOffset;
   record->src_offset = src_offset;
   record->bytes = num_bytes;
   record->stride = result_size;
   record->start = (uint32_t)StartElement;
   record->count = (uint32_t)ElementCount;
   record->query_type = (uint32_t)QueryType;
   d3d12_log_verbose("%s: video command list %p: resolved %u result(s) into the "
                     "companion segment: heap %p first=%u, buffer %p offset=%llu, "
                     "source %p offset=%llu, %llu byte(s)",
                     entry, hCommandList.pDrvPrivate, (unsigned)ElementCount,
                     (void *)heap, (unsigned)StartElement, buffer,
                     (unsigned long long)(buffer_base + DestinationOffset),
                     src_buffer, (unsigned long long)src_offset,
                     (unsigned long long)num_bytes);
}

void APIENTRY
d3d12_video_aux_set_predication(D3D12DDI_HCOMMANDLIST hCommandList,
                                D3D12DDI_HRESOURCE hResource,
                                UINT64 AlignedBufferOffset,
                                D3D12DDI_PREDICATION_OP Operation)
{
   const char *entry = "pfnSetPredication";
   struct d3d12_video_list *list;
   struct d3d12_device *dev;
   struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   struct d3d12_cmd_pool *pool;
   struct d3d12_video_aux_predicate_cmd *record;
   void *src_buffer = NULL, *slot_buffer = NULL, *cmdbuf;
   uint64_t src_base = 0, slot_offset = 0, slot_va = 0, value_va;
   uint32_t op = (uint32_t)Operation;
   HRESULT hr;

   if (!d3d12_video_list_record(hCommandList, entry, &list))
      return;

   /* 资源为空是清除谓词：此后录的工作命令不再受管，不录命令。 */
   if (hResource.pDrvPrivate == NULL) {
      d3d12_video_list_clear_predicate(list);
      d3d12_log_verbose("%s: video command list %p: predication cleared",
                        entry, (void *)list);
      return;
   }

   resource = (struct d3d12_resource *)hResource.pDrvPrivate;
   if (!d3d12_resource_is_created(resource)) {
      D3D12_LOG_ONCE("video predication resource",
                     "%s: video command list %p: predication buffer %p was not "
                     "created, the call is ignored", entry, (void *)list,
                     (void *)resource);
      return;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      D3D12_LOG_ONCE("video predication not a buffer",
                     "%s: video command list %p: predication resource %p "
                     "ResourceType=%u is not a buffer, the call is ignored",
                     entry, (void *)list, (void *)resource,
                     desc != NULL ? (unsigned)desc->ResourceType : 0u);
      return;
   }
   if ((AlignedBufferOffset & 7u) != 0u) {
      D3D12_LOG_ONCE("video predication offset alignment",
                     "%s: video command list %p: buffer %p "
                     "AlignedBufferOffset=%llu is not a multiple of 8 bytes, the "
                     "call is ignored", entry, (void *)list, (void *)resource,
                     (unsigned long long)AlignedBufferOffset);
      return;
   }
   if (AlignedBufferOffset + 8u < AlignedBufferOffset ||
       AlignedBufferOffset + 8u > desc->Width) {
      D3D12_LOG_ONCE("video predication range",
                     "%s: video command list %p: buffer %p "
                     "AlignedBufferOffset=%llu plus 8 bytes does not fit the "
                     "%llu byte buffer, the call is ignored", entry,
                     (void *)list, (void *)resource,
                     (unsigned long long)AlignedBufferOffset,
                     (unsigned long long)desc->Width);
      return;
   }
   if (op != (uint32_t)D3D12DDI_PREDICATION_OP_EQUAL_ZERO &&
       op != (uint32_t)D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO) {
      D3D12_LOG_ONCE("video predication operation",
                     "%s: video command list %p: Operation=%u is not one of "
                     "D3D12DDI_PREDICATION_OP (EQUAL_ZERO 0, NOT_EQUAL_ZERO 1), "
                     "the call is ignored", entry, (void *)list, (unsigned)op);
      return;
   }
   dev = d3d12_video_list_device(list);
   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_copy_buffer == NULL) {
      d3d12_video_list_fail(list, E_FAIL,
                            "%s: video command list %p: the predication value "
                            "copy is not recorded: device %p, backend %s, buffer "
                            "copy %s", entry, (void *)list, (void *)dev,
                            dev != NULL && dev->backend != NULL ? "present"
                                                               : "NULL",
                            dev != NULL && dev->backend != NULL &&
                                  dev->backend->cmd->cmd_copy_buffer != NULL
                               ? "present"
                               : "NULL");
      return;
   }
   src_buffer = d3d12_resource_backend_buffer(resource, &src_base);
   if (src_buffer == NULL) {
      d3d12_video_list_fail(list, E_INVALIDARG,
                            "%s: video command list %p: predication buffer %p "
                            "has no backend buffer, the predication value copy "
                            "is not recorded", entry, (void *)list,
                            (void *)resource);
      return;
   }

   /* 快照格：命令池临时缓冲里的一格 8 字节，地址在录制时就已知。它由 SetPredication
    * 自己那一小段伴随段拷入，此后只要不清除谓词就一直有效（池复位之前不回收）。 */
   pool = d3d12_video_list_pool(list);
   if (pool == NULL) {
      d3d12_video_list_fail(list, E_FAIL,
                            "%s: video command list %p has no command pool, the "
                            "predication snapshot cannot be allocated", entry,
                            (void *)list);
      return;
   }
   hr = d3d12_cmd_pool_scratch(pool, 8u, 8u, &slot_buffer, &slot_offset,
                               &slot_va);
   if (FAILED(hr) || slot_buffer == NULL || slot_va == 0u) {
      d3d12_video_list_fail(list, FAILED(hr) ? hr : E_FAIL,
                            "%s: video command list %p: the command pool did not "
                            "serve an 8 byte snapshot: buffer %p, GPU address "
                            "0x%llx", entry, (void *)list, slot_buffer,
                            (unsigned long long)slot_va);
      return;
   }

   cmdbuf = d3d12_video_list_companion_cmdbuf(list);
   if (cmdbuf == NULL)
      return;
   hr = dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, slot_buffer, slot_offset,
                                      src_buffer, src_base + AlignedBufferOffset,
                                      8u);
   if (FAILED(hr)) {
      d3d12_video_list_fail(list, hr,
                            "%s: video command list %p: the predication value "
                            "copy is not recorded: buffer %p offset %llu -> slot "
                            "%p offset %llu, backend returned HRESULT 0x%08lx",
                            entry, (void *)list, (void *)resource,
                            (unsigned long long)AlignedBufferOffset, slot_buffer,
                            (unsigned long long)slot_offset, (unsigned long)hr);
      return;
   }

   record = d3d12_video_list_append(list, D3D12_VIDEO_CMD_SET_PREDICATION,
                                    sizeof(*record));
   if (record == NULL)
      return;
   value_va = d3d12_resource_address(resource) + AlignedBufferOffset;
   memset(record, 0, sizeof(*record));
   record->value_va = value_va;
   record->slot_va = slot_va;
   record->op = op;

   d3d12_video_list_set_predicate(list, op, slot_va);
   d3d12_log_verbose("%s: video command list %p: predication set: buffer %p "
                     "offset %llu (GPU address 0x%llx), operation %u, the 8 byte "
                     "value is snapshotted into the command pool temporary buffer "
                     "at 0x%llx", entry, (void *)list, (void *)resource,
                     (unsigned long long)AlignedBufferOffset,
                     (unsigned long long)value_va, (unsigned)op,
                     (unsigned long long)slot_va);
}

HRESULT
d3d12_video_aux_exec_set_predication(struct d3d12_video_exec *ex,
                                     const void *payload)
{
   const struct d3d12_video_aux_predicate_cmd *cmd = payload;

   (void)ex;
   if (cmd == NULL) {
      D3D12_LOG_ONCE("video predication record shape",
                     "pfnExecuteCommandLists: a SET_PREDICATION record is "
                     "invalid: payload is NULL, the record is not executed");
      return E_INVALIDARG;
   }
   /* 快照已经录在它前面的伴随段命令缓冲里：这一段执行时取值，此后应用改写原缓冲
    * 不影响已设的谓词。本行只写一行详细行。 */
   d3d12_log_verbose("pfnExecuteCommandLists: predication of the companion segment: "
                     "value 0x%llx (buffer GPU address 0x%llx), operation %u",
                     (unsigned long long)cmd->slot_va,
                     (unsigned long long)cmd->value_va, (unsigned)cmd->op);
   return S_OK;
}

uint32_t
d3d12_video_aux_copy_words(uint64_t bytes)
{
   return (uint32_t)((bytes + 3u) / 4u);
}

HRESULT
d3d12_video_aux_copy_words_dispatch(struct d3d12_device *dev, void *cmdbuf,
                                     uint64_t src, uint64_t dst, uint64_t bytes,
                                     const char *what)
{
   struct d3d12_internal_video_copy_push push;
   uint32_t words = d3d12_video_aux_copy_words(bytes);
   HRESULT hr;

   if (dev == NULL || cmdbuf == NULL || what == NULL) {
      D3D12_LOG_ONCE("video copy words arguments",
                     "d3d12_video_aux_copy_words_dispatch: invalid argument: "
                     "device %p, command buffer %p, name %s, the copy is not "
                     "recorded", (void *)dev, cmdbuf, what != NULL ? what : "NULL");
      return E_INVALIDARG;
   }
   if (words == 0u) {
      d3d12_log_verbose("d3d12_video_aux_copy_words_dispatch: %s: 0 byte(s), no "
                        "dispatch", what);
      return S_OK;
   }
   if ((src & 3u) != 0u || (dst & 3u) != 0u || src == 0u || dst == 0u) {
      D3D12_LOG_ONCE("video copy words alignment",
                     "d3d12_video_aux_copy_words_dispatch: invalid argument: %s: "
                     "source 0x%llx, destination 0x%llx, %llu byte(s): both "
                     "addresses are 4-byte aligned and not 0, the copy is not "
                     "recorded", what, (unsigned long long)src,
                     (unsigned long long)dst, (unsigned long long)bytes);
      return E_INVALIDARG;
   }

   memset(&push, 0, sizeof(push));
   push.src = src;
   push.dst = dst;
   push.words = words;
   /* 一个字一组：着色器每组一个线程。 */
   hr = d3d12_internal_shader_dispatch_cmdbuf(
      dev, cmdbuf, D3D12_INTERNAL_SHADER_VIDEO_COPY_WORDS, &push,
      (uint32_t)sizeof(push), words, 1u);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("video copy words dispatch",
                     "d3d12_video_aux_copy_words_dispatch: %s: the copy of %llu "
                     "byte(s) (%u word(s)) from 0x%llx to 0x%llx is not recorded: "
                     "HRESULT 0x%08lx", what, (unsigned long long)bytes,
                     (unsigned)words, (unsigned long long)src,
                     (unsigned long long)dst, (unsigned long)hr);
      return hr;
   }
   d3d12_log_verbose("d3d12_video_aux_copy_words_dispatch: %s: %llu byte(s) (%u "
                     "word(s)) from 0x%llx to 0x%llx",
                     what, (unsigned long long)bytes, (unsigned)words,
                     (unsigned long long)src, (unsigned long long)dst);
   return S_OK;
}

/* 只供单测：接下来各次谓词判定按次序取用这里的值，代替"GPU 把快照格拷进来"之后
 * CPU 读回的那一步（假后端的缓冲拷贝不搬字节）。工作线程读，用例在提交之前写、
 * 等到这一段的 X 之后再核对；读写之间隔着延后段的排队。 */
#define D3D12_VIDEO_AUX_TEST_PREDICATES 16u
static SRWLOCK video_aux_test_predicate_lock = SRWLOCK_INIT;
static uint64_t video_aux_test_predicates[D3D12_VIDEO_AUX_TEST_PREDICATES];
static unsigned video_aux_test_predicate_count;
static unsigned video_aux_test_predicate_taken;

void
d3d12_video_aux_set_test_predicate_value(const uint64_t *values, unsigned count)
{
   unsigned n = count;

   if (values == NULL)
      n = 0u;
   if (n > D3D12_VIDEO_AUX_TEST_PREDICATES)
      n = D3D12_VIDEO_AUX_TEST_PREDICATES;
   AcquireSRWLockExclusive(&video_aux_test_predicate_lock);
   if (n != 0u)
      memcpy(video_aux_test_predicates, values, n * sizeof(values[0]));
   video_aux_test_predicate_count = n;
   video_aux_test_predicate_taken = 0u;
   ReleaseSRWLockExclusive(&video_aux_test_predicate_lock);
}

/* 取下一份注入的谓词值；钩子没设或已取完时返回 0。 */
static int
video_aux_test_take_predicate(uint64_t *out)
{
   int taken = 0;

   AcquireSRWLockExclusive(&video_aux_test_predicate_lock);
   if (video_aux_test_predicate_taken < video_aux_test_predicate_count) {
      *out = video_aux_test_predicates[video_aux_test_predicate_taken++];
      taken = 1;
   }
   ReleaseSRWLockExclusive(&video_aux_test_predicate_lock);
   return taken;
}

int
d3d12_video_aux_predicate_skip(struct d3d12_video_worker *w,
                               struct d3d12_device *dev,
                               const struct d3d12_video_predicate_snapshot *snap,
                               const char *what)
{
   void *cpu = NULL, *cmdbuf = NULL;
   uint64_t gpu_va = 0, value = 0, injected = 0;
   int skip = 0;
   HRESULT hr;

   if (snap == NULL || snap->active == 0u)
      return 0;
   if (w == NULL || dev == NULL || snap->value_va == 0u) {
      D3D12_LOG_ONCE("video predication without worker",
                     "video: %s: cannot resolve the predication value: worker %p, "
                     "device %p, snapshot 0x%llx; the command executes as if it "
                     "were not predicated", what != NULL ? what : "(none)",
                     (void *)w, (void *)dev,
                     (unsigned long long)snap->value_va);
      return 0;
   }

   /* 本段的暂存格：CPU 可见、GPU 地址已知，快照拷进来之后 CPU 读回。格按段号
    * 循环分配，上一轮的拷贝早已完成（见 d3d12_video_deferred.h）。 */
   hr = d3d12_video_worker_scratch(w, &cpu, &gpu_va);
   if (FAILED(hr) || cpu == NULL || gpu_va == 0u) {
      D3D12_LOG_ONCE("video predication scratch",
                     "video: %s: the predication value is not resolved: the worker "
                     "scratch slot is not available (HRESULT 0x%08lx, CPU %p, GPU "
                     "0x%llx); the command executes as if it were not predicated",
                     what != NULL ? what : "(none)", (unsigned long)hr, cpu,
                     (unsigned long long)gpu_va);
      return 0;
   }
   hr = d3d12_video_worker_cmdbuf_begin(w, &cmdbuf);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("video predication cmdbuf",
                     "video: %s: the predication value is not resolved: no "
                     "command buffer on the worker queue (HRESULT 0x%08lx); the "
                     "command executes as if it were not predicated",
                     what != NULL ? what : "(none)", (unsigned long)hr);
      return 0;
   }
   /* 只供单测：假后端的缓冲拷贝不搬字节，用例用这个钩子把这一次的 64 位谓词值直接
    * 写进暂存格；设备上真运行时钩子为空，值由下面这次拷贝搬进来。拷贝本身照录、照等。 */
   if (video_aux_test_take_predicate(&injected))
      *(uint64_t *)cpu = injected;
   hr = d3d12_video_aux_copy_words_dispatch(dev, cmdbuf, snap->value_va, gpu_va,
                                            8u, "predicate value");
   if (FAILED(hr)) {
      d3d12_video_worker_cmdbuf_cancel(w, cmdbuf);
      d3d12_log_once("video predication copy", "video predication copy failed",
                     "video: %s: the 8 byte predication value is not copied from "
                     "0x%llx: HRESULT 0x%08lx; the command executes as if it were "
                     "not predicated", what != NULL ? what : "(none)",
                     (unsigned long long)snap->value_va, (unsigned long)hr);
      return 0;
   }
   hr = d3d12_video_worker_cmdbuf_submit_wait(w, cmdbuf);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("video predication submit",
                     "video: %s: the predication value copy is not submitted or "
                     "did not complete: HRESULT 0x%08lx; the command executes as "
                     "if it were not predicated", what != NULL ? what : "(none)",
                     (unsigned long)hr);
      return 0;
   }

   value = *(const uint64_t *)cpu;
   /* 跳过 = 值等于操作数（D3D12 的规则：谓词数据等于该操作时不执行其后的命令）。 */
   skip = snap->op == (uint32_t)D3D12DDI_PREDICATION_OP_EQUAL_ZERO ? value == 0u
                                                                  : value != 0u;
   d3d12_log_verbose("video: %s: predication value 0x%llx, operation %u: %s",
                    what != NULL ? what : "(none)", (unsigned long long)value,
                    (unsigned)snap->op,
                    skip ? "the command is skipped" : "the command executes");
   return skip;
}

HRESULT
d3d12_video_aux_exec_write_buffer_immediate(struct d3d12_video_exec *ex,
                                            const void *payload)
{
   const struct d3d12_video_aux_wbi_cmd *cmd = payload;
   uint32_t i;

   (void)ex;
   if (cmd == NULL || cmd->count == 0) {
      D3D12_LOG_ONCE("video wbi record shape",
                     "pfnExecuteCommandLists: a WRITE_BUFFER_IMMEDIATE record is "
                     "invalid: payload %p, count %u, the record is not executed",
                     payload, cmd != NULL ? (unsigned)cmd->count : 0u);
      return E_INVALIDARG;
   }

   for (i = 0; i < cmd->count; ++i) {
      d3d12_log_verbose("pfnExecuteCommandLists: write %u/%u of the companion "
                        "segment: Dst=0x%016llx value=0x%08x mode=%u",
                        i + 1u, (unsigned)cmd->count,
                        (unsigned long long)cmd->items[i].dst,
                        (unsigned)cmd->items[i].value,
                        (unsigned)cmd->items[i].mode);
   }
   return S_OK;
}

/* 统计堆一项的 32 字节（D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022）：
 * Status 与 NumMacroblocksAffected 由判定给，FrameRate 与 BitRate 为 0（API 页：
 * BitRate 在所有非 0 的 Status 下为 0，"作业完成"的 Status 0 下两者也取 0）。 */
_Static_assert(sizeof(D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022) == 32u,
               "a video decode statistics item is 32 bytes");

static void
video_aux_stats_write(const struct d3d12_query_heap *heap, uint32_t index,
                      uint64_t status, uint64_t mb_count)
{
   D3D12DDI_QUERY_DATA_VIDEO_DECODE_STATISTICS_0022 data;
   void *cpu = d3d12_query_heap_video_decode_stats_cpu(heap);

   if (cpu == NULL)
      return;
   memset(&data, 0, sizeof(data));
   data.Status = status;
   data.NumMacroblocksAffected = mb_count;
   memcpy((uint8_t *)cpu + (size_t)index * 32u, &data, sizeof(data));
}

/* 一段解码统计延后段的载荷：本批的设备与上下文组（读那一帧实际所在上下文的
 * 句柄）、统计堆、下标与那一帧的记录。延后段入队时按字节拷一份，指针在队列存
 * 续期内有效（拆队列先排空工作线程）。 */
struct d3d12_video_aux_stats_job {
   struct d3d12_device *dev;
   void *group;
   void *heap;
   const void *decode_record;
   uint32_t index;
};

/* 只供单测：接下来按次序各交回视频辅助命令包给的 count 项结果。工作线程读，用例
 * 在提交之前写、等到这一段的 X 之后再核对，读写之间隔着延后段的排队。 */
#define D3D12_VIDEO_AUX_TEST_RESULTS 32u
static SRWLOCK video_aux_test_lock = SRWLOCK_INIT;
static rkgpu_video_dec_result video_aux_test_results[D3D12_VIDEO_AUX_TEST_RESULTS];
static unsigned video_aux_test_count;
static unsigned video_aux_test_taken;

void
d3d12_video_aux_set_test_dec_result(const struct rkgpu_video_dec_result *result,
                                    unsigned count)
{
   unsigned n = count;

   if (result == NULL)
      n = 0u;
   if (n > D3D12_VIDEO_AUX_TEST_RESULTS)
      n = D3D12_VIDEO_AUX_TEST_RESULTS;
   AcquireSRWLockExclusive(&video_aux_test_lock);
   if (n != 0u)
      memcpy(video_aux_test_results, result, n * sizeof(result[0]));
   video_aux_test_count = n;
   video_aux_test_taken = 0u;
   ReleaseSRWLockExclusive(&video_aux_test_lock);
}

/* 取下一份注入的结果；没有时返回 0。 */
static int
video_aux_test_take(rkgpu_video_dec_result *out)
{
   int taken = 0;

   AcquireSRWLockExclusive(&video_aux_test_lock);
   if (video_aux_test_taken < video_aux_test_count) {
      *out = video_aux_test_results[video_aux_test_taken++];
      taken = 1;
   }
   ReleaseSRWLockExclusive(&video_aux_test_lock);
   return taken;
}

/* 上下文组里某个角色的内核上下文句柄（取结果用它实际所在的上下文）。组里没有
 * 这个角色或后端没有只读查询时返回 0。 */
static int
video_aux_group_context(struct d3d12_device *dev, void *group, uint32_t role,
                        uint64_t *out_hcontext)
{
   const struct d3d12_video_backend *video;
   struct d3d12_video_group_info info;
   uint32_t i;

   *out_hcontext = 0;
   video = dev != NULL && dev->backend != NULL ? dev->backend->video : NULL;
   if (video == NULL || video->group_info == NULL || group == NULL ||
       !video->group_info(group, &info))
      return 0;
   for (i = 0; i < info.role_count; ++i) {
      if ((uint32_t)info.role[i].role == role) {
         *out_hcontext = (uint64_t)(uintptr_t)info.role[i].context;
         return *out_hcontext != 0;
      }
   }
   return 0;
}

/* 作业完成（判定 1）时的回答。返回 1 表示这一帧有错，*status 与 *mb_count 已写；返回 0
 * 表示没有查出错误。两个来源：
 * - 解码核报告的码流错误（结果项 ErrRead 1、StreamErr 的 RKGPU_VDEC_SERR_* 位，由
 *   内核从出错状态字归出，这里只按位作答）；
 * - 提交前片头核对查出的错误（frame 的 slice_errors）。
 * 整帧出错、码流在帧解完之前耗尽、有整片解不出或有宏块没有片数据，都说明这一帧有
 * 大片没有解出，Status 2（CONTINUE_SKIP_DISPLAY：码流有严重问题，继续解码但不显示
 * 这一帧）；其余 Status 1（CONTINUE：码流有轻微问题，继续解码）。
 * 宏块数取解码核报告的出错宏块数与已知没有片数据的宏块数中较大的一个，不超过整帧的
 * 块数；都没有时，整帧出错取整帧的块数，其余取"不知道"
 * （D3D12DDI_VIDEO_DECODE_MACROBLOCKS_AFFECTED_UNKNOWN_0032）。
 * API 页 ne-d3d12video-d3d12_video_decode_status.md 与
 * ns-d3d12video-d3d12_query_data_video_decode_statistics.md。 */
static int
video_aux_done_answer(const rkgpu_video_dec_result *res,
                      const struct d3d12_video_dec_result *frame,
                      uint64_t blocks, uint64_t *status, uint64_t *mb_count)
{
   const uint32_t severe = RKGPU_VDEC_SERR_FRAME | RKGPU_VDEC_SERR_BUFEMPTY;
   const uint32_t stream_err = res->ErrRead != 0u ? res->StreamErr : 0u;
   uint64_t mbs = stream_err != 0u ? res->ErrMbs : 0u;

   if (stream_err == 0u && frame->slice_errors == 0u)
      return 0;

   *status = (stream_err & severe) != 0u || frame->slice_severe != 0u
                ? (uint64_t)D3D12DDI_VIDEO_DECODE_STATUS_0020_CONTINUE_SKIP_DISPLAY
                : (uint64_t)D3D12DDI_VIDEO_DECODE_STATUS_0020_CONTINUE;
   if (mbs < frame->missing_mbs)
      mbs = frame->missing_mbs;
   if (mbs != 0u)
      *mb_count = (blocks != 0u && mbs > blocks) ? blocks : mbs;
   else if ((stream_err & RKGPU_VDEC_SERR_FRAME) != 0u && blocks != 0u)
      *mb_count = blocks;
   else
      *mb_count = (uint64_t)D3D12DDI_VIDEO_DECODE_MACROBLOCKS_AFFECTED_UNKNOWN_0032;
   return 1;
}

/* 一段解码统计延后段的任务（只在工作线程上执行）：读这一帧记录的执行结果 →
 * CPU 等那一帧的作业栅栏 → 按它实际所在的上下文与用户序号经 0xE0B 取内核的
 * 判定 → 按判定条件写统计堆的一项。任何一步失败都写一个项（按
 * 结果不可得处理）并写一行原因，不置列表错误：这一段仍然信号 X。 */
static HRESULT
video_aux_stats_run(struct d3d12_video_worker *w, void *payload)
{
   const struct d3d12_video_aux_stats_job *job = payload;
   struct d3d12_video_dec_result frame;
   struct d3d12_video_decoder_heap *dec_heap = NULL;
   enum d3d12_video_role role;
   rkgpu_video_dec_result res;
   const char *why = NULL;
   uint64_t hcontext = 0u;
   uint64_t blocks = 0u;
   uint64_t status = 3u;
   uint64_t mb_count = 0u;
   int32_t nt = 0;
   int rc;
   HRESULT hr;

   if (job == NULL || job->heap == NULL || job->decode_record == NULL) {
      D3D12_LOG_ONCE("video decode statistics job shape",
                     "pfnExecuteCommandLists: a video decode statistics job is "
                     "invalid: job %p, heap %p, record %p, the item is not written",
                     (void *)job, job != NULL ? job->heap : NULL,
                     job != NULL ? job->decode_record : NULL);
      if (job != NULL)
         video_aux_stats_write(job->heap, job->index, 3u, 0u);
      return S_OK;
   }
   role = D3D12_VIDEO_ROLE_SHADOW_MAIN;
   memset(&frame, 0, sizeof(frame));
   memset(&res, 0, sizeof(res));
   if (d3d12_video_dec_record_result(job->decode_record, &frame, &dec_heap)) {
      if (dec_heap != NULL &&
          dec_heap->magic == D3D12_VIDEO_DECODER_HEAP_MAGIC)
         blocks = video_aux_frame_blocks(dec_heap->codec, dec_heap->width,
                                         dec_heap->height);
      role = (enum d3d12_video_role)frame.role;
   }
   /* 谓词判为跳过的一帧没有作业：按"作业不存在"写全 0 并写一行原因，不报成
    * 完成、也不报成失败（解码根本没有发生）。 */
   if (frame.skipped != 0u) {
      D3D12_LOG_ONCE("video decode statistics skipped",
                     "pfnExecuteCommandLists: video decode statistics: heap %p "
                     "index=%u: the frame was predicated off (skipped=1), there is "
                     "no job; the item is written as all zeros",
                     job->heap, job->index);
      video_aux_stats_write(job->heap, job->index, 0u, 0u);
      return S_OK;
   }
   /* 失败与超时按"作业失败"写（Status 3 = RESTART：公共层在失败之后等下一个
    * IDR、IRAP 或关键帧才继续），宏块数取整帧的块数。 */
   mb_count = blocks;

   if (frame.seq == 0u) {
      why = "notSubmitted";
      goto unavailable;
   }
   if (frame.fence != 0u) {
      hr = d3d12_video_worker_cpu_wait(w, d3d12_video_fence_job_of(role),
                                       frame.fence,
                                       D3D12_VIDEO_CPU_WAIT_INFINITE);
      if (FAILED(hr)) {
         why = "wait";
         D3D12_LOG_ONCE("video decode statistics wait",
                        "pfnExecuteCommandLists: video decode statistics: heap %p "
                        "index=%u: the CPU wait of the frame's job fence failed: "
                        "HRESULT 0x%08lx, role=%s fence=%llu seq=%llu; the item is "
                        "written as Status 3 (RESTART) with %llu block(s)",
                        job->heap, job->index, (unsigned long)hr,
                        d3d12_video_role_name(role),
                        (unsigned long long)frame.fence,
                        (unsigned long long)frame.seq,
                        (unsigned long long)blocks);
         goto write;
      }
   }
   if (!video_aux_group_context(job->dev, job->group, (uint32_t)role,
                                &hcontext)) {
      why = "noContext";
      goto unavailable;
   }

   /* 单测注入的结果与内核写回的同样核对布局。读内核的结果按本设备的 kmod 设备
    * 发转义：上下文句柄只在一台设备内唯一，同一进程另一台设备的视频上下文可能
    * 同号，按句柄反查设备会无法判定而拒绝。 */
   if (video_aux_test_take(&res)) {
      rc = pan_wddm_kmod_video_dec_result_check(&res, frame.seq, NULL, NULL)
              ? 0
              : PAN_WDDM_KMOD_VIDEO_DEC_RESULT_LAYOUT;
   } else {
      /* 内核设备经后端表的 kmod_device_get 取（d3d12_device.h）；表项为空与取不到
       * 同样走 noDevice 一支。 */
      struct pan_kmod_dev *kmod =
         job->dev != NULL && job->dev->backend != NULL &&
               job->dev->backend->kmod_device_get != NULL
            ? job->dev->backend->kmod_device_get(job->dev)
            : NULL;

      if (kmod == NULL) {
         why = "noDevice";
         goto unavailable;
      }
      rc = pan_wddm_kmod_video_dec_result_dev(kmod, hcontext, frame.seq, &res,
                                              &nt);
   }
   if (rc == PAN_WDDM_KMOD_VIDEO_DEC_RESULT_LAYOUT) {
      /* 内核驱动写回的结果项与本驱动读的布局不同（两者不是同一个驱动包里的）：
       * 写出不符的字段与取值，以及三个布局字段的读数与期望值 */
      const char *field = NULL;
      uint64_t value = 0u;

      (void)pan_wddm_kmod_video_dec_result_check(&res, frame.seq, &field, &value);
      why = "layout";
      D3D12_LOG_ONCE("video decode statistics layout",
                     "pfnExecuteCommandLists: video decode statistics: heap %p "
                     "index=%u: the kernel result of context 0x%llx user sequence "
                     "%llu does not have the result layout this driver reads "
                     "(field=%s value=%llu; Size=%u expected %u, Version=%u "
                     "expected %u, UserSeq=%llu expected %llu); the kernel driver "
                     "and the user-mode driver are not from the same package; the "
                     "item is written as Status 3 (RESTART) with %llu block(s)",
                     job->heap, job->index, (unsigned long long)hcontext,
                     (unsigned long long)frame.seq,
                     field != NULL ? field : "result",
                     (unsigned long long)value, (unsigned)res.Size,
                     (unsigned)sizeof(res), (unsigned)res.Version,
                     (unsigned)RKGPU_VIDEO_DEC_RESULT_VERSION,
                     (unsigned long long)res.UserSeq,
                     (unsigned long long)frame.seq,
                     (unsigned long long)blocks);
      goto write;
   }
   if (rc != 0) {
      why = "escape";
      D3D12_LOG_ONCE("video decode statistics escape",
                     "pfnExecuteCommandLists: video decode statistics: heap %p "
                     "index=%u: the kernel result of context 0x%llx user sequence "
                     "%llu is not read: NT 0x%08lx; the item is written as Status "
                     "3 (RESTART) with %llu block(s)",
                     job->heap, job->index, (unsigned long long)hcontext,
                     (unsigned long long)frame.seq, (unsigned long)nt,
                     (unsigned long long)blocks);
      goto write;
   }

   if (res.Found == 0u) {
      why = "notFound";
      D3D12_LOG_ONCE("video decode statistics not found",
                     "pfnExecuteCommandLists: video decode statistics: heap %p "
                     "index=%u: the kernel result ring of context 0x%llx has no "
                     "user sequence %llu (Found 0); the item is written as Status "
                     "3 (RESTART) with %llu block(s)",
                     job->heap, job->index, (unsigned long long)hcontext,
                     (unsigned long long)frame.seq,
                     (unsigned long long)blocks);
      goto write;
   }
   if (res.Verdict == (uint32_t)RKGPU_VID_DEC_RD_DONE &&
       video_aux_done_answer(&res, &frame, blocks, &status, &mb_count)) {
      /* 两个来源的组合各写第一次 */
      char key[64];

      snprintf(key, sizeof(key), "video decode statistics errors %u%u",
               res.ErrRead != 0u && res.StreamErr != 0u,
               frame.slice_errors != 0u);
      d3d12_log_once(
         "pfnExecuteCommandLists", key,
         "pfnExecuteCommandLists: video decode statistics: heap %p index=%u: "
         "context 0x%llx user sequence %llu completed with errors: "
         "stream-error=0x%02x error-mbs=%u status-read=0x%08x slice-errors=0x%02x "
         "missing-mbs=%u; the item is written as Status %llu with %llu block(s)",
         job->heap, job->index, (unsigned long long)hcontext,
         (unsigned long long)frame.seq, (unsigned)res.StreamErr,
         (unsigned)res.ErrMbs, (unsigned)res.Status,
         (unsigned)frame.slice_errors, (unsigned)frame.missing_mbs,
         (unsigned long long)status, (unsigned long long)mb_count);
      goto write;
   }
   if (res.Verdict == (uint32_t)RKGPU_VID_DEC_RD_DONE) {
      status = 0u;
      mb_count = 0u;
      d3d12_log_verbose("pfnExecuteCommandLists: video decode statistics: heap %p "
                        "index=%u seq=%llu: the job completed, Status 0",
                        job->heap, job->index, (unsigned long long)frame.seq);
      goto write;
   }

   /* 判定是失败（2）、超时（3）、页错误（4），或是枚举外的 0 与 5：都按作业失败
    * 写，原因里带判定与内核的读数。键按判定取值区分（同类判定只写第一次）；8 与
    * 更大的值共用一个键，异常时日志不会被逐个取值占满。 */
   {
      char key[40];
      unsigned key_value = res.Verdict <= 7u ? (unsigned)res.Verdict : 8u;

      snprintf(key, sizeof(key), "video decode statistics verdict %u", key_value);
      d3d12_log_once(
         "pfnExecuteCommandLists", key,
         "pfnExecuteCommandLists: video decode statistics: heap %p index=%u: "
         "context 0x%llx user sequence %llu verdict=%u (1 is done; 0, 2, 3, 4 and "
         "5 are failures), status-read=0x%08x mmu=0x%08x read-ok=%u; the item is "
         "written as Status 3 (RESTART) with %llu block(s)",
         job->heap, job->index, (unsigned long long)hcontext,
         (unsigned long long)frame.seq, (unsigned)res.Verdict,
         (unsigned)res.Status, (unsigned)res.MmuStatus, (unsigned)res.ReadOk,
         (unsigned long long)blocks);
   }

write:
   video_aux_stats_write(job->heap, job->index, status, mb_count);
   return S_OK;

unavailable:
   /* 作业结果不可得（没有提交、组里没有那个上下文、设备没有 kmod 设备）：写一行
    * 原因，并按失败写一项，不报成 "完成"。原因键按 why 区分：各种原因各自第一次
    * 出现时都写一行，先出现的一种不会挡住另一种。 */
   {
      char key[64];

      snprintf(key, sizeof(key), "video decode statistics unavailable %s",
               why != NULL ? why : "unknown");
      D3D12_LOG_ONCE(key,
                     "pfnExecuteCommandLists: video decode statistics: heap %p "
                     "index=%u: the frame's job result is not available "
                     "(reason=%s, seq=%llu, fence=%llu, role=%s); the item is "
                     "written as Status 3 (RESTART) with %llu block(s)",
                     job->heap, job->index, why != NULL ? why : "unknown",
                     (unsigned long long)frame.seq,
                     (unsigned long long)frame.fence,
                     d3d12_video_role_name(role),
                     (unsigned long long)blocks);
   }
   mb_count = blocks;
   status = 3u;
   goto write;
}

HRESULT
d3d12_video_aux_exec_end_query(struct d3d12_video_exec *ex,
                               const void *payload)
{
   const struct d3d12_video_aux_query_cmd *cmd = payload;
   struct d3d12_video_aux_stats_job job;
   struct d3d12_video_job desc;

   if (cmd == NULL) {
      D3D12_LOG_ONCE("video end query record shape",
                     "pfnExecuteCommandLists: an END_QUERY record is invalid: "
                     "payload is NULL, the record is not executed");
      return E_INVALIDARG;
   }
   if (cmd->query_type == (uint32_t)D3D12DDI_QUERY_TYPE_TIMESTAMP) {
      d3d12_log_verbose("pfnExecuteCommandLists: timestamp of the companion "
                        "segment: heap %p pool %p index=%u",
                        cmd->heap, cmd->pool, cmd->index);
      return S_OK;
   }
   if (cmd->query_type !=
       (uint32_t)D3D12DDI_QUERY_TYPE_0020_VIDEO_DECODE_STATISTICS) {
      D3D12_LOG_ONCE("video end query record type",
                     "pfnExecuteCommandLists: an END_QUERY record of QueryType=%u "
                     "(heap %p, index %u) is not accepted, the record is not "
                     "executed, return E_NOTIMPL (0x80004001)",
                     cmd->query_type, cmd->heap, cmd->index);
      return E_NOTIMPL;
   }
   if (ex == NULL || ex->dev == NULL || cmd->heap == NULL ||
       cmd->decode_record == NULL) {
      D3D12_LOG_ONCE("video decode statistics record shape",
                     "pfnExecuteCommandLists: a video decode statistics record is "
                     "invalid: executor %p, device %p, heap %p, frame record %p, "
                     "the record is not executed",
                     (void *)ex, ex != NULL ? (void *)ex->dev : NULL, cmd->heap,
                     cmd->decode_record);
      return E_INVALIDARG;
   }

   /* 交延后段：工作线程读这一帧的结果、写统计堆的那一项，这一段的 X 排在它
    * 之前的各段之后（同一个工作线程按段号先进先出）。统计堆是 CPU 写的内部
    * 缓冲，伴随段按 GPU 地址读它，不需要本段再录命令。 */
   memset(&job, 0, sizeof(job));
   job.dev = ex->dev;
   job.group = ex->group;
   job.heap = cmd->heap;
   job.index = cmd->index;
   job.decode_record = cmd->decode_record;
   memset(&desc, 0, sizeof(desc));
   desc.name = "decode statistics query";
   desc.run = video_aux_stats_run;
   desc.payload = &job;
   desc.payload_bytes = sizeof(job);
   return d3d12_video_exec_defer(ex, &desc);
}

HRESULT
d3d12_video_aux_exec_resolve_query_data(struct d3d12_video_exec *ex,
                                        const void *payload)
{
   const struct d3d12_video_aux_resolve_cmd *cmd = payload;

   (void)ex;
   if (cmd == NULL) {
      D3D12_LOG_ONCE("video resolve record shape",
                     "pfnExecuteCommandLists: a RESOLVE_QUERY_DATA record is "
                     "invalid: payload is NULL, the record is not executed");
      return E_INVALIDARG;
   }

   /* 复制已经录在它前面的伴随段命令缓冲里：这一段执行时排在此前的各段（含延后段
    * 的完成）之后，所以延后段写下的统计项已经可见。本行只写一行详细行。 */
   d3d12_log_verbose("pfnExecuteCommandLists: resolve of the companion segment: "
                     "heap %p first=%u count=%u, buffer %p offset=%llu, source %p "
                     "offset=%llu, %llu byte(s), stride=%llu",
                     cmd->heap, cmd->start, cmd->count, cmd->dest_buffer,
                     (unsigned long long)cmd->dest_offset, cmd->src_buffer,
                     (unsigned long long)cmd->src_offset,
                     (unsigned long long)cmd->bytes,
                     (unsigned long long)cmd->stride);
   return S_OK;
}
