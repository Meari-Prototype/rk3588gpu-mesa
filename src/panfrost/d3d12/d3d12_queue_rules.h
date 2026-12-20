/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 命令队列参数的纯函数（模块文档 rk3588gpu-win/docs/d3d12/queues/command-queues/）。
 *
 * 建队列参数的校验、创建标志到优先级的映射、队列类型（含视频位）与优先级的
 * 日志名、命令列表能否交给队列的判定都不做系统调用、不读模块状态，只用参数算
 * 出结果，全收在本头文件（header-only，static inline）。建队列的实现使用本头
 * 文件，单测直接 include 本文件逐个输入边界取值。
 *
 * 只依赖 D3D12 DDI 头：经 d3d12_adapter.h 一并引入 windows.h、NTSTATUS 与四个
 * const 守卫。不含 PanVK 与 kmod 的头文件，x64 档在电脑上单测。
 *
 * 文档：D12-QUE-QUEUE
 */

#ifndef D3D12_QUEUE_RULES_H
#define D3D12_QUEUE_RULES_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

/* 三类 3D 队列的 QueueFlags 位。QueueFlags 是能力集：运行时按"这类队列要支持
 * 的操作"置位，一个取值里可以同时有几位（开发板实测：计算队列是 COMPUTE 加
 * COPY，即 0x6）。队列的类型取其中最高的一位，见 d3d12_queue_flags_type
 * （design.md"队列类型"）。视频位是另一组类型位，见 D3D12_QUEUE_FLAGS_VIDEO。 */
#define D3D12_QUEUE_FLAGS_TYPES                                              \
   ((unsigned)(D3D12DDI_COMMAND_QUEUE_FLAG_3D |                              \
               D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE |                         \
               D3D12DDI_COMMAND_QUEUE_FLAG_COPY))

/* 头文件里定义过的 QueueFlags 位。未出现的位一律拒绝，不静默丢弃运行时要求的
 * 行为。视频的三位也是类型位：恰有一个时为该视频类，多于一个时没有类型；PAGING
 * 是已知但不支持的位。视频队列的收下由建队列按类型分派
 * （d3d12_queue_flags_reject_reason，design.md"校验规则"）。 */
#define D3D12_QUEUE_FLAGS_VIDEO                                              \
   ((unsigned)(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE |               \
               D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS |              \
               D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE))

#define D3D12_QUEUE_FLAGS_KNOWN                                              \
   ((unsigned)(D3D12_QUEUE_FLAGS_TYPES |                                     \
               D3D12DDI_COMMAND_QUEUE_FLAG_PAGING |                          \
               D3D12_QUEUE_FLAGS_VIDEO))

/* 头文件里定义过的 QueueCreationFlags 位：只有 GLOBAL_REALTIME_PRIORITY。
 * 置位时仍然建队列，优先级退回普通（design.md"设计选择"）。 */
#define D3D12_QUEUE_CREATION_FLAGS_KNOWN                                     \
   ((unsigned)D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY)

/* 建队列时交给后端的优先级，取值同 VkQueueGlobalPriorityKHR：LOW=128、
 * MEDIUM=256、HIGH=512。DDI 的创建标志只有全局实时一位，没有普通与高优先级的
 * 字段；API 的普通与高优先级由运行时经内核按上下文设置，驱动一律按 MEDIUM 建
 * （design.md"优先级映射"），前端交给后端的就是 MEDIUM。 */
#define D3D12_QUEUE_RULES_PRIORITY_LOW 128u
#define D3D12_QUEUE_RULES_PRIORITY_MEDIUM 256u
#define D3D12_QUEUE_RULES_PRIORITY_HIGH 512u

/* 校验失败时调用方返回的 HRESULT。本头文件不写日志，调用方按错误结构写一行后
 * 返回这个值（reference.md"拒绝的字段与原因"）。 */
#define D3D12_QUEUE_RULES_INVALID_ARG E_INVALIDARG

/* 校验失败时的对象：字段名、该字段的原值与原因短语。原因短语是英文，调用方
 * 直接写进日志行。 */
struct d3d12_queue_rules_error {
   const char *field;
   unsigned long long value;
   const char *reason;
};

/* 记一次拒绝。err 可以为空：只需要判定、不写日志的调用方传空。 */
static inline void
d3d12_queue_rules_reject(struct d3d12_queue_rules_error *err,
                         const char *field, unsigned long long value,
                         const char *reason)
{
   if (err != NULL) {
      err->field = field;
      err->value = value;
      err->reason = reason;
   }
}

/* QueueFlags 的队列类型。视频位优先：恰有一个视频位时回那一位，视频位与 3D、
 * COMPUTE、COPY 同时出现时仍按视频类收下；视频位多于一个时没有唯一的类型，回
 * 0（原因由 d3d12_queue_flags_video_reject_reason 给）。没有视频位时取 3D、
 * COMPUTE、COPY 三位中最高的一位（3D 高于 COMPUTE 高于 COPY），三位都没有时
 * 返回 0。其余两类位是这类队列附带的操作：直接队列也能计算与复制，计算队列也能
 * 复制。本驱动判断队列与命令列表的类型只经过本函数，不比 QueueFlags 的原值。 */
static inline D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_queue_flags_type(D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
   unsigned bits = (unsigned)flags;
   unsigned video = bits & D3D12_QUEUE_FLAGS_VIDEO;

   if (video != 0) {
      if ((video & (video - 1)) != 0)
         return (D3D12DDI_COMMAND_QUEUE_FLAGS)0;
      return (D3D12DDI_COMMAND_QUEUE_FLAGS)video;
   }
   if ((bits & D3D12DDI_COMMAND_QUEUE_FLAG_3D) != 0)
      return D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   if ((bits & D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) != 0)
      return D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;
   if ((bits & D3D12DDI_COMMAND_QUEUE_FLAG_COPY) != 0)
      return D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
   return (D3D12DDI_COMMAND_QUEUE_FLAGS)0;
}

/* QueueFlags 的类型是否视频类：恰有一个视频位。视频位多于一个时类型为 0，
 * 返回 0；没有视频位时也返回 0。 */
static inline int
d3d12_queue_flags_is_video(D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
   return ((unsigned)d3d12_queue_flags_type(flags) &
           D3D12_QUEUE_FLAGS_VIDEO) != 0;
}

/* 视频位多于一个时的原因短语；没有视频位或恰有一个时返回 NULL。恰有一个视频位
 * 属于视频队列，由 d3d12_queue_flags_is_video 判定。 */
static inline const char *
d3d12_queue_flags_video_reject_reason(D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
   unsigned video = (unsigned)flags & D3D12_QUEUE_FLAGS_VIDEO;

   if (video != 0 && (video & (video - 1)) != 0)
      return "has more than one video type bit";
   return NULL;
}

/* 两份 QueueFlags 是不是同一类队列：两边的类型相同，并且都有类型位。队列与
 * 命令列表的配对用这一处。同一类的两个对象，运行时给的附带位可以不同，所以
 * 不比原值。 */
static inline int
d3d12_queue_flags_same_type(D3D12DDI_COMMAND_QUEUE_FLAGS a,
                            D3D12DDI_COMMAND_QUEUE_FLAGS b)
{
   unsigned type = (unsigned)d3d12_queue_flags_type(a);

   return type != 0 && type == (unsigned)d3d12_queue_flags_type(b);
}

/* QueueFlags 不能收下时的原因短语；能收下时返回 NULL。建队列、建录制器与建命令
 * 列表共用这一处。次序固定：头文件里没有的位、PAGING、视频位多于一个、没有类型
 * 位。三类位的任意组合都收下；视频位按 T1 的规则判（恰有一个时为该视频类，与
 * 3D、COMPUTE、COPY 位同时出现时仍按视频类收下），这一类由建队列按类型分派
 * （design.md"校验规则"）。 */
static inline const char *
d3d12_queue_flags_reject_reason(D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
   unsigned bits = (unsigned)flags;
   const char *video_reason;

   if ((bits & ~D3D12_QUEUE_FLAGS_KNOWN) != 0)
      return "has unknown bits";
   if ((bits & D3D12DDI_COMMAND_QUEUE_FLAG_PAGING) != 0)
      return "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING";
   video_reason = d3d12_queue_flags_video_reject_reason(flags);
   if (video_reason != NULL)
      return video_reason;
   if ((unsigned)d3d12_queue_flags_type(flags) == 0)
      return "has no queue type";
   return NULL;
}

/* 建队列参数的校验。收下返回 1；拒绝返回 0，并（err 非空时）写出第一个不合格的
 * 字段、它的原值与原因。校验次序固定：QueueFlags、NodeMask、
 * QueueCreationFlags、SchedulingGroup（design.md"校验规则"）。 */
static inline int
d3d12_queue_desc_valid(const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *args,
                       struct d3d12_queue_rules_error *err)
{
   unsigned creation_flags;
   const char *reason;

   if (args == NULL) {
      d3d12_queue_rules_reject(err, "args", 0, "is NULL");
      return 0;
   }

   reason = d3d12_queue_flags_reject_reason(args->QueueFlags);
   if (reason != NULL) {
      d3d12_queue_rules_reject(err, "QueueFlags", (unsigned)args->QueueFlags,
                               reason);
      return 0;
   }

   if (args->NodeMask != 0 && args->NodeMask != 1) {
      d3d12_queue_rules_reject(err, "NodeMask", args->NodeMask,
                               "is not 0 or 1");
      return 0;
   }

   creation_flags = (unsigned)args->QueueCreationFlags;
   if ((creation_flags & ~D3D12_QUEUE_CREATION_FLAGS_KNOWN) != 0) {
      d3d12_queue_rules_reject(err, "QueueCreationFlags", creation_flags,
                               "has unknown bits");
      return 0;
   }

   if (args->SchedulingGroup.pDrvPrivate != NULL) {
      d3d12_queue_rules_reject(
         err, "SchedulingGroup",
         (unsigned long long)(uintptr_t)args->SchedulingGroup.pDrvPrivate,
         "1067 reports no scheduling groups");
      return 0;
   }

   return 1;
}

/* 创建标志到优先级的映射结果：交给后端的优先级，以及是否从全局实时退回普通。
 * fallback 为真时调用方写一次退回行（第一次，design.md"退回行"）。 */
struct d3d12_queue_priority {
   uint32_t priority;
   bool fallback;
};

/* 建队列的创建标志映射到优先级。DDI 的创建标志只有 GLOBAL_REALTIME_PRIORITY
 * 一位：置位时按 MEDIUM 建并标出退回，其余按 MEDIUM 建（design.md"优先级映射"）。
 * 只读创建标志，不看别的字段；未知位由 d3d12_queue_desc_valid 先拒绝。 */
static inline struct d3d12_queue_priority
d3d12_queue_priority_from_creation_flags(
   D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS creation_flags)
{
   struct d3d12_queue_priority result = {
      D3D12_QUEUE_RULES_PRIORITY_MEDIUM,
      false,
   };

   if (((unsigned)creation_flags &
        (unsigned)D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY) !=
       0)
      result.fallback = true;
   return result;
}

/* 优先级的日志名，与 design.md"优先级映射"表的日志名相同。不是三档之一时回
 * "unknown"，调用方先映射再取名。 */
static inline const char *
d3d12_queue_priority_name(uint32_t priority)
{
   switch (priority) {
   case D3D12_QUEUE_RULES_PRIORITY_LOW:
      return "LOW";
   case D3D12_QUEUE_RULES_PRIORITY_MEDIUM:
      return "MEDIUM";
   case D3D12_QUEUE_RULES_PRIORITY_HIGH:
      return "HIGH";
   default:
      return "unknown";
   }
}

/* 队列类型的日志名，与 design.md"队列类型"表的日志名相同。入参是 QueueFlags
 * 的原值，函数内先取类型（d3d12_queue_flags_type）。没有类型位时回
 * "unknown"，调用方先校验再取名。三类视频的写法与视频探针的行相同。 */
static inline const char *
d3d12_queue_type_name(D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
   switch ((unsigned)d3d12_queue_flags_type(flags)) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_3D:
      return "3D";
   case D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE:
      return "COMPUTE";
   case D3D12DDI_COMMAND_QUEUE_FLAG_COPY:
      return "COPY";
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE:
      return "video_decode";
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS:
      return "video_process";
   case D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE:
      return "video_encode";
   default:
      return "unknown";
   }
}

/* 命令录制器与命令列表建成行的计数键：每类各用一个键。这两种对象的建成行在
 * 每个键上只写第一次、之后只在详细开关下写；按类型分键，一个进程里每类对象
 * 各留下一行带 QueueFlags 原值的建成行，不被别的类先建的对象盖掉。 */
static inline const char *
d3d12_queue_created_key(D3D12DDI_COMMAND_QUEUE_FLAGS flags)
{
   switch ((unsigned)d3d12_queue_flags_type(flags)) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_3D:
      return "created 3D";
   case D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE:
      return "created COMPUTE";
   case D3D12DDI_COMMAND_QUEUE_FLAG_COPY:
      return "created COPY";
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE:
      return "created video_decode";
   case D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS:
      return "created video_process";
   case D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE:
      return "created video_encode";
   default:
      return "created";
   }
}

/* 命令列表能否交给这个队列：列表类型须为 DIRECT，列表的队列类型须与队列的
 * 相同（d3d12_queue_flags_same_type，不比 QueueFlags 的原值）。收下返回 1；拒绝返回 0，并（err 非空
 * 时）写出字段、列表一方的原值与原因，队列一方的原值由调用方写进同一行
 * （design.md"命令列表与队列的配对"）。 */
static inline int
d3d12_queue_accepts_command_list(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                                 D3D12DDI_COMMAND_LIST_TYPE list_type,
                                 D3D12DDI_COMMAND_QUEUE_FLAGS list_queue_flags,
                                 struct d3d12_queue_rules_error *err)
{
   if (list_type != D3D12DDI_COMMAND_LIST_TYPE_DIRECT) {
      d3d12_queue_rules_reject(err, "type", (unsigned)list_type,
                               "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT");
      return 0;
   }

   if (!d3d12_queue_flags_same_type(list_queue_flags, queue_flags)) {
      d3d12_queue_rules_reject(err, "queue_flags",
                               (unsigned)list_queue_flags,
                               "does not match the queue's QueueFlags");
      return 0;
   }

   return 1;
}

#endif /* D3D12_QUEUE_RULES_H */
