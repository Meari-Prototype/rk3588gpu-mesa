/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 命令池、命令录制器与命令列表参数的纯函数（模块文档
 * rk3588gpu-win/docs/d3d12/commands/allocators/ 与 command-lists/）。
 *
 * 三种建立参数与复位参数的校验、命令列表四个状态的转换表、命令后端项的阶段与
 * 访问掩码都不做系统调用、不读模块状态，只用参数算出结果，全收在本头文件
 * （header-only，static inline）。命令池与命令列表的实现使用本头文件，单测直接
 * include 本文件逐个输入边界取值。
 *
 * 只依赖 D3D12 DDI 头：经 d3d12_adapter.h 一并引入 windows.h、NTSTATUS 与四个
 * const 守卫；QueueFlags 的判定复用 d3d12_queue_rules.h（命令池、录制器与列表
 * 只服务三类队列，收哪些取值、怎样定类型都与建队列相同）。不含 PanVK 与 kmod 的头文件，x64 档在
 * 电脑上单测。
 *
 * 文档：D12-CMD-ALLOC
 */

#ifndef D3D12_CMD_RULES_H
#define D3D12_CMD_RULES_H

#include "d3d12_queue_rules.h"

#include <stdbool.h>
#include <stdint.h>

/* 校验失败时调用方返回的 HRESULT。本驱动没有实现的项返回 E_NOTIMPL（光线追踪、
 * 网格派发与查询的一种方式等）；参数不合格返回 E_INVALIDARG。签名里改列表状态的
 * 参数仍然收下并按根签名校验，不走本常量。本头文件不写日志，调用方按错误结构写
 * 一行后返回 hr 字段。 */
#define D3D12_CMD_RULES_INVALID_ARG E_INVALIDARG
#define D3D12_CMD_RULES_NOT_IMPL E_NOTIMPL

/* CommandListFlags 收 ENABLE_MARKERS 与 ENABLE_FULLPIPELINE_MARKERS 两位：
 * 记下、忽略（design.md"校验规则"）。 */
#define D3D12_CMD_LIST_FLAGS_KNOWN                                          \
   ((unsigned)(D3D12DDI_COMMAND_LIST_FLAG_ENABLE_MARKERS |                  \
               D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS))

/* 校验失败时的对象：字段名、该字段的原值、原因短语与调用方返回的 HRESULT。
 * 原因短语是英文，调用方直接写进日志行。 */
struct d3d12_cmd_rules_error {
   const char *field;
   unsigned long long value;
   const char *reason;
   HRESULT hr;
};

/* 记一次拒绝。err 可以为空：只需要判定、不写日志的调用方传空。 */
static inline void
d3d12_cmd_rules_reject(struct d3d12_cmd_rules_error *err, const char *field,
                       unsigned long long value, const char *reason, HRESULT hr)
{
   if (err != NULL) {
      err->field = field;
      err->value = value;
      err->reason = reason;
      err->hr = hr;
   }
}

/* 录制器与命令列表的 QueueFlags 校验，与建队列用同一个判定
 * （d3d12_queue_rules.h 的 d3d12_queue_flags_reject_reason）：QueueFlags 是
 * 能力集，3D、COMPUTE、COPY 三位的任意组合都收下；视频位恰有一个时按该视频类
 * 收下（与三类位同时出现也算视频类）；头文件里没有的位、PAGING、视频位多于一个
 * 与没有类型位按这个次序拒绝。 */
static inline int
d3d12_cmd_rules_queue_flags_valid(D3D12DDI_COMMAND_QUEUE_FLAGS flags,
                                  struct d3d12_cmd_rules_error *err)
{
   const char *reason = d3d12_queue_flags_reject_reason(flags);

   if (reason != NULL) {
      d3d12_cmd_rules_reject(err, "QueueFlags", (unsigned)flags, reason,
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   return 1;
}

/* 建命令池参数的校验。收下返回 1；拒绝返回 0，并（err 非空时）写出第一个不合格的
 * 字段、它的原值、原因与 HRESULT。DDI 的 PoolFlags 只有 NONE=0 一个值
 * （design.md"校验规则"）。 */
static inline int
d3d12_cmd_pool_desc_valid(const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *args,
                          struct d3d12_cmd_rules_error *err)
{
   if (args == NULL) {
      d3d12_cmd_rules_reject(err, "args", 0, "is NULL",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if ((unsigned)args->PoolFlags != 0) {
      d3d12_cmd_rules_reject(err, "PoolFlags", (unsigned)args->PoolFlags,
                             "is not D3D12DDI_COMMAND_POOL_FLAG_NONE",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   return 1;
}

/* 建命令录制器参数的校验。QueueFlags 是录制器服务的队列类型；RecorderFlags
 * 只有 NONE=0 一个值（design.md"校验规则"）。 */
static inline int
d3d12_cmd_recorder_desc_valid(
   const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *args,
   struct d3d12_cmd_rules_error *err)
{
   if (args == NULL) {
      d3d12_cmd_rules_reject(err, "args", 0, "is NULL",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if (!d3d12_cmd_rules_queue_flags_valid(args->QueueFlags, err))
      return 0;

   if ((unsigned)args->RecorderFlags != 0) {
      d3d12_cmd_rules_reject(err, "RecorderFlags",
                             (unsigned)args->RecorderFlags,
                             "is not D3D12DDI_COMMAND_RECORDER_FLAG_NONE",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   return 1;
}

/* 建命令列表参数的校验。校验次序固定：Type、QueueFlags、CommandListFlags、
 * NodeMask；一处的拒绝不再看后面的字段。ID 是运行时的标识，不校验
 * （design.md"校验规则"）。 */
static inline int
d3d12_cmd_list_desc_valid(const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *args,
                          struct d3d12_cmd_rules_error *err)
{
   unsigned flags;

   if (args == NULL) {
      d3d12_cmd_rules_reject(err, "args", 0, "is NULL",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   /* Type 收 DIRECT 与 BUNDLE：Bundle 的命令包存在列表自己的内存里
    * （d3d12_cmd_bundle.h），由直接列表的 ExecuteBundle 重放；计算列表与复制列
    * 表由 QueueFlags 区分，不是单独的 Type。其它取值头文件没有。视频解码与编码
    * 列表只收 DIRECT：两类列表的命令包格式是驱动自己定的记录（d3d12_video_cmd.h），
    * 没有录进 Bundle 的重放口，头文件的两张视频列表表也没有 ExecuteBundle
    * [SDK: d3d12umddi.h]。 */
   switch ((unsigned)args->Type) {
   case D3D12DDI_COMMAND_LIST_TYPE_DIRECT:
   case D3D12DDI_COMMAND_LIST_TYPE_BUNDLE:
      break;
   default:
      d3d12_cmd_rules_reject(err, "Type", (unsigned)args->Type,
                             "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if (args->Type == D3D12DDI_COMMAND_LIST_TYPE_BUNDLE &&
       d3d12_queue_flags_is_video(args->QueueFlags)) {
      d3d12_cmd_rules_reject(err, "Type", (unsigned)args->Type,
                             "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT for a "
                             "video queue",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if (!d3d12_cmd_rules_queue_flags_valid(args->QueueFlags, err))
      return 0;

   flags = (unsigned)args->CommandListFlags;
   if ((flags & ~D3D12_CMD_LIST_FLAGS_KNOWN) != 0) {
      d3d12_cmd_rules_reject(err, "CommandListFlags", flags,
                             "has unknown bits", D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   if (args->NodeMask != 0 && args->NodeMask != 1) {
      d3d12_cmd_rules_reject(err, "NodeMask", args->NodeMask, "is not 0 or 1",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   return 1;
}

/* 复位命令列表参数的校验：只查 CommandListFlags，规则与建列表相同。录制器与
 * 列表的 QueueFlags 不作比对：微软示例驱动的 Reset 只从录制器取目标池，命令
 * 缓冲按列表自己的 QueueFlags 取
 * [参考: ext-src/graphics-driver-samples/compute-only-sample/cosumd12/CosUmd12CommandList.cpp:51-86]，
 * 分配器与列表类型的配对由运行时在 API 层核对（vkd3d-proton 在 API 层查
 * allocator_impl->type != list->type
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:7256-7260]）。录制器当前没有
 * 目标池是对象状态，由命令列表一方拒绝，不在这里（design.md"复位参数的校验
 * 规则"）。 */
static inline int
d3d12_cmd_list_reset_valid(const D3D12DDIARG_RESETCOMMANDLIST_0040 *args,
                           struct d3d12_cmd_rules_error *err)
{
   unsigned flags;

   if (args == NULL) {
      d3d12_cmd_rules_reject(err, "args", 0, "is NULL",
                             D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   flags = (unsigned)args->CommandListFlags;
   if ((flags & ~D3D12_CMD_LIST_FLAGS_KNOWN) != 0) {
      d3d12_cmd_rules_reject(err, "CommandListFlags", flags,
                             "has unknown bits", D3D12_CMD_RULES_INVALID_ARG);
      return 0;
   }

   return 1;
}

/* 命令列表的四个状态。已建指列表对象建成、还没有命令缓冲；出错指录制中后端
 * 失败、错误已经报告一次，列表仍在录制中（命令缓冲可能还没有结束）。已关闭
 * 指命令缓冲已经结束；这一次录制有没有出错记在可提交对象的 closed 上（无错
 * 关闭才为真）。 */
enum d3d12_cmd_list_state {
   D3D12_CMD_LIST_STATE_CREATED = 1,
   D3D12_CMD_LIST_STATE_RECORDING = 2,
   D3D12_CMD_LIST_STATE_CLOSED = 3,
   D3D12_CMD_LIST_STATE_ERROR = 4,
};

/* 命令列表上的四个事件。录制入口指命令列表表里向命令缓冲写入的各项
 * （派发、拷贝、屏障等）；后端失败只在录制入口执行期间发生。 */
enum d3d12_cmd_list_event {
   D3D12_CMD_LIST_EVENT_RESET = 1,
   D3D12_CMD_LIST_EVENT_RECORD = 2,
   D3D12_CMD_LIST_EVENT_CLOSE = 3,
   D3D12_CMD_LIST_EVENT_FAIL = 4,
};

/* 状态转换表：当前状态下发生事件时是否接受。接受返回 1 并把下一状态写进
 * *next；拒绝返回 0，调用方写一行原因，状态不变，*next 不写。规则照
 * vkd3d-proton：开始录制只看"是否在录制中"，Close 无论录制中有没有出错都结束
 * 命令缓冲、离开录制
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:6880-6911、7262-7266]。
 * 出错态的录制入口按"忽略"接受：下一状态仍是出错态，调用方看下一状态不是
 * 录制态就知道这一次调用没有产生效果。出错态的关闭进入已关闭态（closed 保持
 * 假，提交据此整批拒绝），之后仍然复位、重新录制。录制态与出错态都还在录制
 * 中，复位被拒。转换表见 command-lists/design.md 的"状态转换"。 */
static inline int
d3d12_cmd_list_transition(enum d3d12_cmd_list_state state,
                          enum d3d12_cmd_list_event event,
                          enum d3d12_cmd_list_state *next)
{
   switch (state) {
   case D3D12_CMD_LIST_STATE_CREATED:
      /* 已建的列表没有命令缓冲，只有复位才取用第一个命令缓冲并开始录制。 */
      if (event == D3D12_CMD_LIST_EVENT_RESET) {
         *next = D3D12_CMD_LIST_STATE_RECORDING;
         return 1;
      }
      return 0;
   case D3D12_CMD_LIST_STATE_RECORDING:
      switch (event) {
      case D3D12_CMD_LIST_EVENT_RECORD:
         *next = D3D12_CMD_LIST_STATE_RECORDING;
         return 1;
      case D3D12_CMD_LIST_EVENT_CLOSE:
         *next = D3D12_CMD_LIST_STATE_CLOSED;
         return 1;
      case D3D12_CMD_LIST_EVENT_FAIL:
         *next = D3D12_CMD_LIST_STATE_ERROR;
         return 1;
      default:
         /* 录制中的列表不能再次复位。 */
         return 0;
      }
   case D3D12_CMD_LIST_STATE_CLOSED:
      /* 关闭后旧命令缓冲留在池里，复位取用新的命令缓冲重新开始录制。 */
      if (event == D3D12_CMD_LIST_EVENT_RESET) {
         *next = D3D12_CMD_LIST_STATE_RECORDING;
         return 1;
      }
      return 0;
   case D3D12_CMD_LIST_STATE_ERROR:
      /* 错误只报告一次，此后的录制入口按"忽略"接受，状态不变；关闭结束命令
       * 缓冲、进入已关闭态。还在录制中，复位被拒；重复的失败被拒即无事。 */
      if (event == D3D12_CMD_LIST_EVENT_RECORD) {
         *next = D3D12_CMD_LIST_STATE_ERROR;
         return 1;
      }
      if (event == D3D12_CMD_LIST_EVENT_CLOSE) {
         *next = D3D12_CMD_LIST_STATE_CLOSED;
         return 1;
      }
      return 0;
   }

   return 0;
}

/*
 * 命令后端项的阶段与访问掩码（后端表的 cmd_barrier 等各项的 64 位掩码参数）。
 * 取值与 Vulkan 的 VkPipelineStageFlagBits2、VkAccessFlagBits2 逐位相同；
 * PanVK 一侧的实现以编译期断言核对相等。掩码按原样交给 Vulkan 的屏障入口，
 * 不经过换算。加速结构的两阶段与两访问供光线追踪的构建、拷贝与着色器读用
 * （d3d12_barrier_rules.h 的 UAV 屏障与 d3d12_ebar_rules.h 的同步换算）；
 * 网格着色、视频等其余扩展位本驱动用不到，没有定义；条件渲染的一位用于
 * SetPredication 之后的屏障，变换反馈的一位阶段与三位访问用于流输出缓冲与
 * 计数缓冲的屏障（d3d12_barrier_rules.h 与 d3d12_ebar_rules.h 的换算）。
 */

#define D3D12_CMD_STAGE_NONE 0ull
#define D3D12_CMD_STAGE_TOP_OF_PIPE 0x00000001ull
#define D3D12_CMD_STAGE_DRAW_INDIRECT 0x00000002ull
#define D3D12_CMD_STAGE_VERTEX_INPUT 0x00000004ull
#define D3D12_CMD_STAGE_VERTEX_SHADER 0x00000008ull
#define D3D12_CMD_STAGE_TESSELLATION_CONTROL_SHADER 0x00000010ull
#define D3D12_CMD_STAGE_TESSELLATION_EVALUATION_SHADER 0x00000020ull
#define D3D12_CMD_STAGE_GEOMETRY_SHADER 0x00000040ull
#define D3D12_CMD_STAGE_FRAGMENT_SHADER 0x00000080ull
#define D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS 0x00000100ull
#define D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS 0x00000200ull
#define D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT 0x00000400ull
#define D3D12_CMD_STAGE_COMPUTE_SHADER 0x00000800ull
#define D3D12_CMD_STAGE_ALL_TRANSFER 0x00001000ull
#define D3D12_CMD_STAGE_BOTTOM_OF_PIPE 0x00002000ull
#define D3D12_CMD_STAGE_HOST 0x00004000ull
#define D3D12_CMD_STAGE_ALL_GRAPHICS 0x00008000ull
#define D3D12_CMD_STAGE_ALL_COMMANDS 0x00010000ull
#define D3D12_CMD_STAGE_CONDITIONAL_RENDERING 0x00040000ull
#define D3D12_CMD_STAGE_TRANSFORM_FEEDBACK 0x01000000ull
#define D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_BUILD 0x0000000002000000ull
#define D3D12_CMD_STAGE_ACCELERATION_STRUCTURE_COPY 0x0000000010000000ull
#define D3D12_CMD_STAGE_COPY 0x0000000100000000ull
#define D3D12_CMD_STAGE_RESOLVE 0x0000000200000000ull
#define D3D12_CMD_STAGE_BLIT 0x0000000400000000ull
#define D3D12_CMD_STAGE_CLEAR 0x0000000800000000ull
#define D3D12_CMD_STAGE_INDEX_INPUT 0x0000001000000000ull
#define D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT 0x0000002000000000ull
#define D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS 0x0000004000000000ull

#define D3D12_CMD_ACCESS_NONE 0ull
#define D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ 0x00000001ull
#define D3D12_CMD_ACCESS_INDEX_READ 0x00000002ull
#define D3D12_CMD_ACCESS_VERTEX_ATTRIBUTE_READ 0x00000004ull
#define D3D12_CMD_ACCESS_UNIFORM_READ 0x00000008ull
#define D3D12_CMD_ACCESS_INPUT_ATTACHMENT_READ 0x00000010ull
#define D3D12_CMD_ACCESS_SHADER_READ 0x00000020ull
#define D3D12_CMD_ACCESS_SHADER_WRITE 0x00000040ull
#define D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ 0x00000080ull
#define D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE 0x00000100ull
#define D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ 0x00000200ull
#define D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE 0x00000400ull
#define D3D12_CMD_ACCESS_TRANSFER_READ 0x00000800ull
#define D3D12_CMD_ACCESS_TRANSFER_WRITE 0x00001000ull
#define D3D12_CMD_ACCESS_HOST_READ 0x00002000ull
#define D3D12_CMD_ACCESS_HOST_WRITE 0x00004000ull
#define D3D12_CMD_ACCESS_MEMORY_READ 0x00008000ull
#define D3D12_CMD_ACCESS_MEMORY_WRITE 0x00010000ull
#define D3D12_CMD_ACCESS_CONDITIONAL_RENDERING_READ 0x00100000ull
#define D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_READ 0x0000000000200000ull
#define D3D12_CMD_ACCESS_ACCELERATION_STRUCTURE_WRITE 0x0000000000400000ull
#define D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE 0x02000000ull
#define D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ 0x04000000ull
#define D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE 0x08000000ull
#define D3D12_CMD_ACCESS_SHADER_SAMPLED_READ 0x0000000100000000ull
#define D3D12_CMD_ACCESS_SHADER_STORAGE_READ 0x0000000200000000ull
#define D3D12_CMD_ACCESS_SHADER_STORAGE_WRITE 0x0000000400000000ull

#endif /* D3D12_CMD_RULES_H */
