/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令池、命令录制器与命令列表参数纯函数的单测（meson test，套件 d3d12，名称
 * 按被测模块的文档号；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_cmd_rules.h（header-only，不链接实现文件）。用例与模块文档
 * rk3588gpu-win/docs/d3d12/commands/allocators/design.md、command-lists/design.md 逐条对应：
 *   1. 建命令池参数：PoolFlags 取 0（NONE）与 1，参数指针为空。
 *   2. 建命令录制器参数：QueueFlags 取 3D、COMPUTE、COPY 各一次与 0、3、8、
 *      0x10、0x18、0x80、0xFFFFFFFF，RecorderFlags 取 0 与 1。
 *   3. 建命令列表参数：Type 取 DIRECT、BUNDLE、2、0xFFFFFFFF（前两者收下）；
 *      QueueFlags 同录制器；CommandListFlags 取 0、1、2、3、4；NodeMask 取
 *      0、1、2。
 *   4. 复位参数：只查 CommandListFlags，取 0～3 收下，4、5、0x80000000、
 *      0xFFFFFFFF 拒绝；录制器与列表的 QueueFlags 不作比对。
 *   5. 状态转换表：四个状态与四个事件的全部组合，接受组核对下一状态（出错态
 *      的关闭进入已关闭态），拒绝组核对下一状态不被写入（录制态与出错态的
 *      复位被拒）。
 *   6. 阶段与访问掩码：每个常量的取值用编译期断言核对，运行期再核对组合掩码。
 *
 * 输入说明：命令池、录制器与命令列表按枚举的"未定/未指定"取值逐个输入：PoolFlags
 * 与 RecorderFlags 的 0 与 1、Type 的 2 与 0xFFFFFFFF、QueueFlags 的混合位与
 * 已知但不支持的位、CommandListFlags 的 4、NodeMask 的 2。阶段与访问常量的
 * 取值等于 Vulkan 头文件里对应位的取值（vulkan_core.h）。
 */
// 文档：D12-CMD-ALLOC、D12-CMD-LIST

#include "d3d12_cmd_rules.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 本头文件的常量与头文件里枚举的取值。数值不对时先在这里失败。 */
_Static_assert((unsigned)D3D12DDI_COMMAND_POOL_FLAG_NONE == 0,
               "the empty command pool flag set is 0");
_Static_assert((unsigned)D3D12DDI_COMMAND_RECORDER_FLAG_NONE == 0,
               "the empty command recorder flag set is 0");
_Static_assert((unsigned)D3D12DDI_COMMAND_LIST_TYPE_DIRECT == 0,
               "the direct command list type is 0");
_Static_assert((unsigned)D3D12DDI_COMMAND_LIST_TYPE_BUNDLE == 1,
               "the bundle command list type is 1");
_Static_assert((unsigned)D3D12DDI_COMMAND_LIST_FLAG_NONE == 0,
               "the empty command list flag set is 0");
_Static_assert((unsigned)D3D12DDI_COMMAND_LIST_FLAG_ENABLE_MARKERS == 0x1,
               "the markers command list flag is 0x1");
_Static_assert(
   (unsigned)D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS == 0x2,
   "the full pipeline markers command list flag is 0x2");
_Static_assert(D3D12_QUEUE_FLAGS_TYPES == 0x7,
               "the three queue types are 0x1, 0x2 and 0x4");
_Static_assert(D3D12_CMD_LIST_FLAGS_KNOWN == 0x3,
               "the known command list flags are 0x1 and 0x2");
_Static_assert(D3D12_CMD_RULES_INVALID_ARG == E_INVALIDARG,
               "the rejection HRESULT is E_INVALIDARG");
_Static_assert(D3D12_CMD_RULES_INVALID_ARG == 0x80070057,
               "E_INVALIDARG is 0x80070057");
_Static_assert(D3D12_CMD_RULES_NOT_IMPL == E_NOTIMPL,
               "the not-implemented HRESULT is E_NOTIMPL");
_Static_assert(D3D12_CMD_RULES_NOT_IMPL == 0x80004001,
               "E_NOTIMPL is 0x80004001");
_Static_assert(D3D12_CMD_LIST_STATE_CREATED == 1,
               "the created list state is 1");
_Static_assert(D3D12_CMD_LIST_STATE_RECORDING == 2,
               "the recording list state is 2");
_Static_assert(D3D12_CMD_LIST_STATE_CLOSED == 3,
               "the closed list state is 3");
_Static_assert(D3D12_CMD_LIST_STATE_ERROR == 4,
               "the error list state is 4");
_Static_assert(D3D12_CMD_LIST_EVENT_RESET == 1,
               "the reset list event is 1");
_Static_assert(D3D12_CMD_LIST_EVENT_RECORD == 2,
               "the record list event is 2");
_Static_assert(D3D12_CMD_LIST_EVENT_CLOSE == 3,
               "the close list event is 3");
_Static_assert(D3D12_CMD_LIST_EVENT_FAIL == 4,
               "the fail list event is 4");

/* 阶段与访问掩码的取值：与 Vulkan 的 VkPipelineStageFlagBits2、
 * VkAccessFlagBits2（include/vulkan/vulkan_core.h）逐位相同。 */
_Static_assert(D3D12_CMD_STAGE_NONE == 0ull, "stage none is 0");
_Static_assert(D3D12_CMD_STAGE_TOP_OF_PIPE == 0x1ull, "top of pipe is 0x1");
_Static_assert(D3D12_CMD_STAGE_DRAW_INDIRECT == 0x2ull,
               "draw indirect is 0x2");
_Static_assert(D3D12_CMD_STAGE_VERTEX_INPUT == 0x4ull, "vertex input is 0x4");
_Static_assert(D3D12_CMD_STAGE_VERTEX_SHADER == 0x8ull,
               "vertex shader is 0x8");
_Static_assert(D3D12_CMD_STAGE_TESSELLATION_CONTROL_SHADER == 0x10ull,
               "tessellation control shader is 0x10");
_Static_assert(D3D12_CMD_STAGE_TESSELLATION_EVALUATION_SHADER == 0x20ull,
               "tessellation evaluation shader is 0x20");
_Static_assert(D3D12_CMD_STAGE_GEOMETRY_SHADER == 0x40ull,
               "geometry shader is 0x40");
_Static_assert(D3D12_CMD_STAGE_FRAGMENT_SHADER == 0x80ull,
               "fragment shader is 0x80");
_Static_assert(D3D12_CMD_STAGE_EARLY_FRAGMENT_TESTS == 0x100ull,
               "early fragment tests is 0x100");
_Static_assert(D3D12_CMD_STAGE_LATE_FRAGMENT_TESTS == 0x200ull,
               "late fragment tests is 0x200");
_Static_assert(D3D12_CMD_STAGE_COLOR_ATTACHMENT_OUTPUT == 0x400ull,
               "color attachment output is 0x400");
_Static_assert(D3D12_CMD_STAGE_COMPUTE_SHADER == 0x800ull,
               "compute shader is 0x800");
_Static_assert(D3D12_CMD_STAGE_ALL_TRANSFER == 0x1000ull,
               "all transfer is 0x1000");
_Static_assert(D3D12_CMD_STAGE_BOTTOM_OF_PIPE == 0x2000ull,
               "bottom of pipe is 0x2000");
_Static_assert(D3D12_CMD_STAGE_HOST == 0x4000ull, "host is 0x4000");
_Static_assert(D3D12_CMD_STAGE_ALL_GRAPHICS == 0x8000ull,
               "all graphics is 0x8000");
_Static_assert(D3D12_CMD_STAGE_ALL_COMMANDS == 0x10000ull,
               "all commands is 0x10000");
_Static_assert(D3D12_CMD_STAGE_COPY == 0x100000000ull, "copy is 1<<32");
_Static_assert(D3D12_CMD_STAGE_RESOLVE == 0x200000000ull,
               "resolve is 1<<33");
_Static_assert(D3D12_CMD_STAGE_BLIT == 0x400000000ull, "blit is 1<<34");
_Static_assert(D3D12_CMD_STAGE_CLEAR == 0x800000000ull, "clear is 1<<35");
_Static_assert(D3D12_CMD_STAGE_INDEX_INPUT == 0x1000000000ull,
               "index input is 1<<36");
_Static_assert(D3D12_CMD_STAGE_VERTEX_ATTRIBUTE_INPUT == 0x2000000000ull,
               "vertex attribute input is 1<<37");
_Static_assert(D3D12_CMD_STAGE_PRE_RASTERIZATION_SHADERS == 0x4000000000ull,
               "pre-rasterization shaders is 1<<38");
_Static_assert(D3D12_CMD_STAGE_TRANSFORM_FEEDBACK == 0x1000000ull,
               "transform feedback is 1<<24");
_Static_assert(D3D12_CMD_ACCESS_NONE == 0ull, "access none is 0");
_Static_assert(D3D12_CMD_ACCESS_INDIRECT_COMMAND_READ == 0x1ull,
               "indirect command read is 0x1");
_Static_assert(D3D12_CMD_ACCESS_INDEX_READ == 0x2ull, "index read is 0x2");
_Static_assert(D3D12_CMD_ACCESS_VERTEX_ATTRIBUTE_READ == 0x4ull,
               "vertex attribute read is 0x4");
_Static_assert(D3D12_CMD_ACCESS_UNIFORM_READ == 0x8ull,
               "uniform read is 0x8");
_Static_assert(D3D12_CMD_ACCESS_INPUT_ATTACHMENT_READ == 0x10ull,
               "input attachment read is 0x10");
_Static_assert(D3D12_CMD_ACCESS_SHADER_READ == 0x20ull,
               "shader read is 0x20");
_Static_assert(D3D12_CMD_ACCESS_SHADER_WRITE == 0x40ull,
               "shader write is 0x40");
_Static_assert(D3D12_CMD_ACCESS_COLOR_ATTACHMENT_READ == 0x80ull,
               "color attachment read is 0x80");
_Static_assert(D3D12_CMD_ACCESS_COLOR_ATTACHMENT_WRITE == 0x100ull,
               "color attachment write is 0x100");
_Static_assert(D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ == 0x200ull,
               "depth stencil attachment read is 0x200");
_Static_assert(D3D12_CMD_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE == 0x400ull,
               "depth stencil attachment write is 0x400");
_Static_assert(D3D12_CMD_ACCESS_TRANSFER_READ == 0x800ull,
               "transfer read is 0x800");
_Static_assert(D3D12_CMD_ACCESS_TRANSFER_WRITE == 0x1000ull,
               "transfer write is 0x1000");
_Static_assert(D3D12_CMD_ACCESS_HOST_READ == 0x2000ull,
               "host read is 0x2000");
_Static_assert(D3D12_CMD_ACCESS_HOST_WRITE == 0x4000ull,
               "host write is 0x4000");
_Static_assert(D3D12_CMD_ACCESS_MEMORY_READ == 0x8000ull,
               "memory read is 0x8000");
_Static_assert(D3D12_CMD_ACCESS_MEMORY_WRITE == 0x10000ull,
               "memory write is 0x10000");
_Static_assert(D3D12_CMD_ACCESS_SHADER_SAMPLED_READ == 0x100000000ull,
               "shader sampled read is 1<<32");
_Static_assert(D3D12_CMD_ACCESS_SHADER_STORAGE_READ == 0x200000000ull,
               "shader storage read is 1<<33");
_Static_assert(D3D12_CMD_ACCESS_SHADER_STORAGE_WRITE == 0x400000000ull,
               "shader storage write is 1<<34");
_Static_assert(D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE == 0x02000000ull,
               "transform feedback write is 1<<25");
_Static_assert(D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ == 0x04000000ull,
               "transform feedback counter read is 1<<26");
_Static_assert(D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE == 0x08000000ull,
               "transform feedback counter write is 1<<27");

/* 参数结构的字段次序（64 位编译档）。 */
_Static_assert(offsetof(D3D12DDIARG_CREATE_COMMAND_POOL_0040, PoolFlags) == 0,
               "PoolFlags is the first field");
_Static_assert(
   offsetof(D3D12DDIARG_CREATE_COMMAND_RECORDER_0040, QueueFlags) == 0,
   "QueueFlags is the first field");
_Static_assert(
   offsetof(D3D12DDIARG_CREATE_COMMAND_RECORDER_0040, RecorderFlags) == 4,
   "RecorderFlags at offset 4");
_Static_assert(offsetof(D3D12DDIARG_CREATE_COMMAND_LIST_0040, Type) == 0,
               "Type is the first field");
_Static_assert(offsetof(D3D12DDIARG_CREATE_COMMAND_LIST_0040, QueueFlags) == 4,
               "QueueFlags at offset 4");
_Static_assert(offsetof(D3D12DDIARG_CREATE_COMMAND_LIST_0040, ID) == 8,
               "ID at offset 8");
_Static_assert(
   offsetof(D3D12DDIARG_CREATE_COMMAND_LIST_0040, CommandListFlags) == 16,
   "CommandListFlags at offset 16");
_Static_assert(offsetof(D3D12DDIARG_CREATE_COMMAND_LIST_0040, NodeMask) == 20,
               "NodeMask at offset 20");
_Static_assert(
   offsetof(D3D12DDIARG_RESETCOMMANDLIST_0040, hDrvCommandRecorder) == 0,
   "hDrvCommandRecorder is the first field");
_Static_assert(offsetof(D3D12DDIARG_RESETCOMMANDLIST_0040, ID) == 8,
               "ID at offset 8");
_Static_assert(
   offsetof(D3D12DDIARG_RESETCOMMANDLIST_0040, CommandListFlags) == 16,
   "CommandListFlags at offset 16");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 构造一份合法的建命令池参数，再按参数替换。 */
static D3D12DDIARG_CREATE_COMMAND_POOL_0040
make_pool_args(D3D12DDI_COMMAND_POOL_FLAGS pool_flags)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;

   memset(&args, 0, sizeof(args));
   args.PoolFlags = pool_flags;
   return args;
}

/* 构造一份合法的建命令录制器参数，再按参数替换。 */
static D3D12DDIARG_CREATE_COMMAND_RECORDER_0040
make_recorder_args(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                   D3D12DDI_COMMAND_RECORDER_FLAGS recorder_flags)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;

   memset(&args, 0, sizeof(args));
   args.QueueFlags = queue_flags;
   args.RecorderFlags = recorder_flags;
   return args;
}

/* 构造一份合法的建命令列表参数，再按参数替换。 */
static D3D12DDIARG_CREATE_COMMAND_LIST_0040
make_list_args(D3D12DDI_COMMAND_LIST_TYPE type,
               D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags, UINT64 id,
               D3D12DDI_COMMAND_LIST_FLAGS command_list_flags, UINT node_mask)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.Type = type;
   args.QueueFlags = queue_flags;
   args.ID = id;
   args.CommandListFlags = command_list_flags;
   args.NodeMask = node_mask;
   return args;
}

/* 构造一份合法的复位参数，再按参数替换。 */
static D3D12DDIARG_RESETCOMMANDLIST_0040
make_reset_args(D3D12DDI_COMMAND_LIST_FLAGS command_list_flags)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;

   memset(&args, 0, sizeof(args));
   args.CommandListFlags = command_list_flags;
   return args;
}

static void
check_accept(struct d3d12_cmd_rules_error *err)
{
   CHECK(strcmp(err->field, "unchanged") == 0);
   CHECK(err->value == 0x1234);
   CHECK(strcmp(err->reason, "unchanged") == 0);
   CHECK(err->hr == (HRESULT)0x1234);
}

static void
check_reject(struct d3d12_cmd_rules_error *err, const char *field,
             unsigned long long value, const char *reason, HRESULT hr)
{
   CHECK(err->field != NULL && strcmp(err->field, field) == 0);
   CHECK(err->value == value);
   CHECK(err->reason != NULL && strcmp(err->reason, reason) == 0);
   CHECK(err->hr == hr);
}

/* 组 1：建命令池参数。 */
static void
case_pool_desc(void)
{
   D3D12DDIARG_CREATE_COMMAND_POOL_0040 args;
   struct d3d12_cmd_rules_error err;

   err = (struct d3d12_cmd_rules_error){"unchanged", 0x1234, "unchanged",
                                        (HRESULT)0x1234};
   args = make_pool_args(D3D12DDI_COMMAND_POOL_FLAG_NONE);
   CHECK(d3d12_cmd_pool_desc_valid(&args, &err) == 1);
   check_accept(&err);

   /* 错误结构可以为空。 */
   CHECK(d3d12_cmd_pool_desc_valid(&args, NULL) == 1);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_pool_args((D3D12DDI_COMMAND_POOL_FLAGS)1);
   CHECK(d3d12_cmd_pool_desc_valid(&args, &err) == 0);
   check_reject(&err, "PoolFlags", 1,
                "is not D3D12DDI_COMMAND_POOL_FLAG_NONE",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_pool_args((D3D12DDI_COMMAND_POOL_FLAGS)0xFFFFFFFF);
   CHECK(d3d12_cmd_pool_desc_valid(&args, &err) == 0);
   check_reject(&err, "PoolFlags", 0xFFFFFFFF,
                "is not D3D12DDI_COMMAND_POOL_FLAG_NONE",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   CHECK(d3d12_cmd_pool_desc_valid(NULL, &err) == 0);
   check_reject(&err, "args", 0, "is NULL", D3D12_CMD_RULES_INVALID_ARG);
}

/* 组 2：建命令录制器参数。 */
static void
case_recorder_desc(void)
{
   D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 args;
   struct d3d12_cmd_rules_error err;

   err = (struct d3d12_cmd_rules_error){"unchanged", 0x1234, "unchanged",
                                        (HRESULT)0x1234};
   args = make_recorder_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 1);
   check_accept(&err);

   args = make_recorder_args(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 1);

   args = make_recorder_args(D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 1);

   /* 录制器与列表的 QueueFlags 各取同一类也收下，错误结构可以为空。 */
   CHECK(d3d12_cmd_recorder_desc_valid(&args, NULL) == 1);

   /* QueueFlags 的拒绝。原值是整份标志值。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_recorder_args(D3D12DDI_COMMAND_QUEUE_FLAG_NONE,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0, "has no queue type",
                D3D12_CMD_RULES_INVALID_ARG);

   /* QueueFlags 是能力集，三类位的组合都收下。0x6 是开发板实测的计算队列
    * 取值，录制器 [推断] 同为 0x6；0x7 与 0x4 是 [推断] 的直接与复制；0x3、
    * 0x5 是其余的组合。 */
   {
      static const unsigned sets[] = { 0x6, 0x7, 0x4, 0x1, 0x2, 0x3, 0x5 };
      unsigned i;

      for (i = 0; i < sizeof(sets) / sizeof(sets[0]); i++) {
         err = (struct d3d12_cmd_rules_error){"unchanged", 0x1234,
                                              "unchanged", (HRESULT)0x1234};
         args = make_recorder_args((D3D12DDI_COMMAND_QUEUE_FLAGS)sets[i],
                                   D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
         CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 1);
         check_accept(&err);
      }
   }

   /* 视频位恰有一个时收下（与建队列同一规则）：三类各一次；视频位与 COMPUTE、
    * COPY 同时出现时仍按视频类收下（0x16 是解码位加计算与复制）。0x10、0x20、
    * 0x40 是头文件的三个视频位原值。 */
   {
      static const unsigned video_sets[] = { 0x10, 0x20, 0x40, 0x16, 0x21, 0x41 };
      unsigned i;

      for (i = 0; i < sizeof(video_sets) / sizeof(video_sets[0]); i++) {
         err = (struct d3d12_cmd_rules_error){"unchanged", 0x1234,
                                              "unchanged", (HRESULT)0x1234};
         args = make_recorder_args((D3D12DDI_COMMAND_QUEUE_FLAGS)video_sets[i],
                                   D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
         CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 1);
         check_accept(&err);
      }
   }

   /* 类型位齐全也不抵消 PAGING 与头文件没有的位。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_recorder_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0xE,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0xE,
                "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING",
                D3D12_CMD_RULES_INVALID_ARG);

   /* 视频位多于一个时没有唯一的类型：拒绝并写出原值。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_recorder_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x30,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0x30, "has more than one video type bit",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_recorder_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x81,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0x81, "has unknown bits",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_recorder_args(D3D12DDI_COMMAND_QUEUE_FLAG_PAGING,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0x8,
                "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_recorder_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x18,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0x18,
                "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_recorder_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x80,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0x80, "has unknown bits",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_recorder_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0xFFFFFFFF,
                             D3D12DDI_COMMAND_RECORDER_FLAG_NONE);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0xFFFFFFFF, "has unknown bits",
                D3D12_CMD_RULES_INVALID_ARG);

   /* RecorderFlags 的拒绝。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_recorder_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                             (D3D12DDI_COMMAND_RECORDER_FLAGS)1);
   CHECK(d3d12_cmd_recorder_desc_valid(&args, &err) == 0);
   check_reject(&err, "RecorderFlags", 1,
                "is not D3D12DDI_COMMAND_RECORDER_FLAG_NONE",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   CHECK(d3d12_cmd_recorder_desc_valid(NULL, &err) == 0);
   check_reject(&err, "args", 0, "is NULL", D3D12_CMD_RULES_INVALID_ARG);
}

/* 组 3：建命令列表参数。 */
static void
case_list_desc_accept(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   struct d3d12_cmd_rules_error err;

   err = (struct d3d12_cmd_rules_error){"unchanged", 0x1234, "unchanged",
                                        (HRESULT)0x1234};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);
   check_accept(&err);

   /* Bundle 列表与直接列表一样收下：命令包存在列表自己的内存里。三类队列的
    * 能力集与它无关，运行时给 Bundle 分配器的队列类型照收。 */
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_BUNDLE,
                         D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);
   check_accept(&err);

   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_BUNDLE,
                         D3D12DDI_COMMAND_QUEUE_FLAG_COPY, UINT64_MAX,
                         (D3D12DDI_COMMAND_LIST_FLAGS)0x3, 1);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);

   /* 计算与复制队列各一次；ID 是运行时的标识，不参与校验。 */
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, 0x1234,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);

   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_COPY, UINT64_MAX,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 1);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);

   /* 视频位恰有一个时收下（与建队列同一规则），Type 只收 DIRECT。0x10、0x20、
    * 0x40 是头文件的三个视频位原值；0x16 是解码位加计算与复制（能力集的附带
    * 位），按视频类收下。 */
   {
      static const unsigned video_sets[] = { 0x10, 0x20, 0x40, 0x16, 0x21, 0x41 };
      unsigned i;

      for (i = 0; i < sizeof(video_sets) / sizeof(video_sets[0]); i++) {
         args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                               (D3D12DDI_COMMAND_QUEUE_FLAGS)video_sets[i], 0,
                               D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
         CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);
      }
   }

   /* CommandListFlags 的两位逐个与同时置位：记下、忽略。 */
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_ENABLE_MARKERS, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);

   args = make_list_args(
      D3D12DDI_COMMAND_LIST_TYPE_DIRECT, D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
      D3D12DDI_COMMAND_LIST_FLAG_0010_ENABLE_FULLPIPELINE_MARKERS, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);

   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                         (D3D12DDI_COMMAND_LIST_FLAGS)0x3, 1);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);

   /* 错误结构可以为空。 */
   CHECK(d3d12_cmd_list_desc_valid(&args, NULL) == 1);
}

/* 组 4：建命令列表参数的拒绝。 */
static void
case_list_desc_reject(void)
{
   D3D12DDIARG_CREATE_COMMAND_LIST_0040 args;
   struct d3d12_cmd_rules_error err;

   /* 头文件没有的类型值返回 E_INVALIDARG；Type 的拒绝不再看后面的字段。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args((D3D12DDI_COMMAND_LIST_TYPE)2,
                         (D3D12DDI_COMMAND_QUEUE_FLAGS)0x30,
                         0, (D3D12DDI_COMMAND_LIST_FLAGS)0x30, 5);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "Type", 2, "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args((D3D12DDI_COMMAND_LIST_TYPE)0xFFFFFFFF,
                         D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "Type", 0xFFFFFFFF,
                "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT",
                D3D12_CMD_RULES_INVALID_ARG);

   /* QueueFlags 的拒绝。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_NONE, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0, "has no queue type",
                D3D12_CMD_RULES_INVALID_ARG);

   /* QueueFlags 是能力集，三类位的组合都收下。0x6 是开发板实测的计算队列
    * 取值，计算列表 [推断] 同为 0x6；0x7 与 0x4 是 [推断] 的直接与复制；
    * 0x3、0x5 是其余的组合。 */
   {
      static const unsigned sets[] = { 0x6, 0x7, 0x4, 0x1, 0x2, 0x3, 0x5 };
      unsigned i;

      for (i = 0; i < sizeof(sets) / sizeof(sets[0]); i++) {
         err = (struct d3d12_cmd_rules_error){"unchanged", 0x1234,
                                              "unchanged", (HRESULT)0x1234};
         args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                               (D3D12DDI_COMMAND_QUEUE_FLAGS)sets[i], 0,
                               D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
         CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 1);
         check_accept(&err);
      }
   }

   /* 视频列表只收 DIRECT：Bundle 的视频列表被拒，原因写 Type 的取值。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_BUNDLE,
                         D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "Type", 1,
                "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT for a video queue",
                D3D12_CMD_RULES_INVALID_ARG);

   /* 视频位多于一个时没有唯一的类型：拒绝并写出原值。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         (D3D12DDI_COMMAND_QUEUE_FLAGS)0x30, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0x30, "has more than one video type bit",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         (D3D12DDI_COMMAND_QUEUE_FLAGS)0x81, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0x81, "has unknown bits",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_PAGING, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0x8,
                "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         (D3D12DDI_COMMAND_QUEUE_FLAGS)0x80, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "QueueFlags", 0x80, "has unknown bits",
                D3D12_CMD_RULES_INVALID_ARG);

   /* CommandListFlags 的拒绝。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                         (D3D12DDI_COMMAND_LIST_FLAGS)0x4, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "CommandListFlags", 0x4, "has unknown bits",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                         (D3D12DDI_COMMAND_LIST_FLAGS)0xFFFFFFFF, 0);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "CommandListFlags", 0xFFFFFFFF, "has unknown bits",
                D3D12_CMD_RULES_INVALID_ARG);

   /* NodeMask 的拒绝。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 2);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "NodeMask", 2, "is not 0 or 1",
                D3D12_CMD_RULES_INVALID_ARG);

   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   args = make_list_args(D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
                         D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                         D3D12DDI_COMMAND_LIST_FLAG_NONE, 0xFFFFFFFF);
   CHECK(d3d12_cmd_list_desc_valid(&args, &err) == 0);
   check_reject(&err, "NodeMask", 0xFFFFFFFF, "is not 0 or 1",
                D3D12_CMD_RULES_INVALID_ARG);

   /* 参数指针为空。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   CHECK(d3d12_cmd_list_desc_valid(NULL, &err) == 0);
   check_reject(&err, "args", 0, "is NULL", D3D12_CMD_RULES_INVALID_ARG);
}

/* 组 5：复位命令列表参数。只查 CommandListFlags：录制器与列表的 QueueFlags
 * 不作比对（微软示例驱动的 Reset 不读录制器的 QueueFlags），入口不再收这两个
 * 取值。 */
static void
case_reset(void)
{
   D3D12DDIARG_RESETCOMMANDLIST_0040 args;
   struct d3d12_cmd_rules_error err;
   unsigned i;

   /* CommandListFlags 的两位与它们的组合都收下（记下、忽略）。 */
   {
      static const unsigned accepted[] = { 0x0, 0x1, 0x2, 0x3 };

      for (i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
         err = (struct d3d12_cmd_rules_error){"unchanged", 0x1234,
                                              "unchanged", (HRESULT)0x1234};
         args = make_reset_args((D3D12DDI_COMMAND_LIST_FLAGS)accepted[i]);
         CHECK(d3d12_cmd_list_reset_valid(&args, &err) == 1);
         check_accept(&err);
      }
   }

   /* 错误结构可以为空。 */
   args = make_reset_args((D3D12DDI_COMMAND_LIST_FLAGS)0x3);
   CHECK(d3d12_cmd_list_reset_valid(&args, NULL) == 1);

   /* CommandListFlags 的"未定"取值：头文件之外的位逐个拒绝。 */
   {
      static const unsigned rejected[] = { 0x4, 0x5, 0x80000000u,
                                           0xFFFFFFFFu };

      for (i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
         err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
         args = make_reset_args((D3D12DDI_COMMAND_LIST_FLAGS)rejected[i]);
         CHECK(d3d12_cmd_list_reset_valid(&args, &err) == 0);
         check_reject(&err, "CommandListFlags", rejected[i],
                      "has unknown bits", D3D12_CMD_RULES_INVALID_ARG);
      }
   }

   /* 参数指针为空。 */
   err = (struct d3d12_cmd_rules_error){"", 0, "", S_OK};
   CHECK(d3d12_cmd_list_reset_valid(NULL, &err) == 0);
   check_reject(&err, "args", 0, "is NULL", D3D12_CMD_RULES_INVALID_ARG);
}

/* 组 6：状态转换表。accept 组核对下一状态，reject 组核对下一状态不被写入。 */
static void
case_transition_accept(void)
{
   static const struct {
      enum d3d12_cmd_list_state state;
      enum d3d12_cmd_list_event event;
      enum d3d12_cmd_list_state next;
   } table[] = {
      {D3D12_CMD_LIST_STATE_CREATED, D3D12_CMD_LIST_EVENT_RESET,
       D3D12_CMD_LIST_STATE_RECORDING},
      {D3D12_CMD_LIST_STATE_RECORDING, D3D12_CMD_LIST_EVENT_RECORD,
       D3D12_CMD_LIST_STATE_RECORDING},
      {D3D12_CMD_LIST_STATE_RECORDING, D3D12_CMD_LIST_EVENT_CLOSE,
       D3D12_CMD_LIST_STATE_CLOSED},
      {D3D12_CMD_LIST_STATE_RECORDING, D3D12_CMD_LIST_EVENT_FAIL,
       D3D12_CMD_LIST_STATE_ERROR},
      {D3D12_CMD_LIST_STATE_CLOSED, D3D12_CMD_LIST_EVENT_RESET,
       D3D12_CMD_LIST_STATE_RECORDING},
      /* 出错态的录制入口按"忽略"接受：状态不变。出错态的关闭进入已关闭态
       * （照 vkd3d-proton 的 Close），之后可以复位。 */
      {D3D12_CMD_LIST_STATE_ERROR, D3D12_CMD_LIST_EVENT_RECORD,
       D3D12_CMD_LIST_STATE_ERROR},
      {D3D12_CMD_LIST_STATE_ERROR, D3D12_CMD_LIST_EVENT_CLOSE,
       D3D12_CMD_LIST_STATE_CLOSED},
   };
   size_t i;
   enum d3d12_cmd_list_state next;

   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      next = D3D12_CMD_LIST_STATE_CREATED;
      CHECK(d3d12_cmd_list_transition(table[i].state, table[i].event,
                                      &next) == 1);
      CHECK(next == table[i].next);
   }
}

static void
case_transition_reject(void)
{
   static const struct {
      enum d3d12_cmd_list_state state;
      enum d3d12_cmd_list_event event;
   } table[] = {
      {D3D12_CMD_LIST_STATE_CREATED, D3D12_CMD_LIST_EVENT_RECORD},
      {D3D12_CMD_LIST_STATE_CREATED, D3D12_CMD_LIST_EVENT_CLOSE},
      {D3D12_CMD_LIST_STATE_CREATED, D3D12_CMD_LIST_EVENT_FAIL},
      {D3D12_CMD_LIST_STATE_RECORDING, D3D12_CMD_LIST_EVENT_RESET},
      {D3D12_CMD_LIST_STATE_CLOSED, D3D12_CMD_LIST_EVENT_RECORD},
      {D3D12_CMD_LIST_STATE_CLOSED, D3D12_CMD_LIST_EVENT_CLOSE},
      {D3D12_CMD_LIST_STATE_CLOSED, D3D12_CMD_LIST_EVENT_FAIL},
      /* 出错态仍在录制中：复位被拒。 */
      {D3D12_CMD_LIST_STATE_ERROR, D3D12_CMD_LIST_EVENT_RESET},
      {D3D12_CMD_LIST_STATE_ERROR, D3D12_CMD_LIST_EVENT_FAIL},
   };
   size_t i;
   enum d3d12_cmd_list_state next;

   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      next = D3D12_CMD_LIST_STATE_CLOSED;
      CHECK(d3d12_cmd_list_transition(table[i].state, table[i].event,
                                      &next) == 0);
      /* 拒绝时不写下一状态。 */
      CHECK(next == D3D12_CMD_LIST_STATE_CLOSED);
   }

   /* 表外的状态与事件值（"未定/未指定"的取值）一律拒绝。 */
   CHECK(d3d12_cmd_list_transition((enum d3d12_cmd_list_state)0,
                                   D3D12_CMD_LIST_EVENT_RESET,
                                   &next) == 0);
   CHECK(d3d12_cmd_list_transition((enum d3d12_cmd_list_state)5,
                                   D3D12_CMD_LIST_EVENT_RESET,
                                   &next) == 0);
   CHECK(d3d12_cmd_list_transition((enum d3d12_cmd_list_state)0x7F,
                                   D3D12_CMD_LIST_EVENT_RESET,
                                   &next) == 0);
   CHECK(d3d12_cmd_list_transition(D3D12_CMD_LIST_STATE_CREATED,
                                   (enum d3d12_cmd_list_event)0,
                                   &next) == 0);
   CHECK(d3d12_cmd_list_transition(D3D12_CMD_LIST_STATE_CREATED,
                                   (enum d3d12_cmd_list_event)5,
                                   &next) == 0);
   CHECK(d3d12_cmd_list_transition(D3D12_CMD_LIST_STATE_CREATED,
                                   (enum d3d12_cmd_list_event)0x7F,
                                   &next) == 0);
}

/* 组 7：阶段与访问掩码的组合。 */
static void
case_stage_access_masks(void)
{
   uint64_t src_stages, src_access, dst_stages, dst_access;

   /* 全屏障的组合掩码：源为全部命令与内存写，目的为全部命令与主机、内存
    * 读写与主机读（关闭列表时在命令缓冲末尾录这样一条屏障）。 */
   src_stages = D3D12_CMD_STAGE_ALL_COMMANDS;
   src_access = D3D12_CMD_ACCESS_MEMORY_WRITE;
   dst_stages = D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST;
   dst_access = D3D12_CMD_ACCESS_MEMORY_READ | D3D12_CMD_ACCESS_MEMORY_WRITE |
                D3D12_CMD_ACCESS_HOST_READ;

   CHECK(src_stages == 0x10000ull);
   CHECK(src_access == 0x10000ull);
   CHECK(dst_stages == (0x10000ull | 0x4000ull));
   CHECK(dst_access == (0x8000ull | 0x10000ull | 0x2000ull));
   CHECK((src_stages | dst_stages) ==
         (D3D12_CMD_STAGE_ALL_COMMANDS | D3D12_CMD_STAGE_HOST));
   CHECK(((src_stages | dst_stages) & D3D12_CMD_STAGE_ALL_COMMANDS) != 0);

   /* 掩码是 64 位：拷贝与清除两类阶段在 32 位之上。 */
   CHECK((D3D12_CMD_STAGE_COPY | D3D12_CMD_STAGE_CLEAR) ==
         (0x100000000ull | 0x800000000ull));
   CHECK(((D3D12_CMD_STAGE_COPY | D3D12_CMD_STAGE_CLEAR) >> 32) ==
         0x9ull);

   /* 变换反馈的一位阶段与三位访问（流输出缓冲与计数缓冲的屏障用），取值是
    * Vulkan 的同名位。 */
   CHECK(D3D12_CMD_STAGE_TRANSFORM_FEEDBACK == 0x1000000ull);
   CHECK((D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_WRITE |
          D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_READ |
          D3D12_CMD_ACCESS_TRANSFORM_FEEDBACK_COUNTER_WRITE) == 0x0E000000ull);
   CHECK((D3D12_CMD_STAGE_DRAW_INDIRECT |
          D3D12_CMD_STAGE_TRANSFORM_FEEDBACK) == 0x01000002ull);
}

int
main(void)
{
   case_pool_desc();
   case_recorder_desc();
   case_list_desc_accept();
   case_list_desc_reject();
   case_reset();
   case_transition_accept();
   case_transition_reject();
   case_stage_access_masks();

   printf("d3d12_cmd_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
