/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 命令队列参数纯函数的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_queue_rules.h（header-only，不链接 d3d12_queue.c）。用例与
 * 模块文档 docs/d3d12/queues/command-queues/ 的 design.md、reference.md 逐条
 * 对应：
 *   1. 建队列参数的接受：QueueFlags 取 3D、COMPUTE、COPY 各一次，NodeMask 取
 *      0、1，QueueCreationFlags 取 0、1，SchedulingGroup 为空。
 *   2. 拒绝：QueueFlags 取 0、8、0x10、0x20、0x40、3、0x80 与混合位；NodeMask
 *      取 2、3、UINT32_MAX；QueueCreationFlags 取 2、3、UINT32_MAX；
 *      SchedulingGroup 非空；参数指针为空。每次核对字段名、原值与原因短语。
 *   3. 队列类型名：三类各一次，其余取值回 "unknown"。
 *   4. 命令列表与队列的配对：列表类型取 DIRECT 与 BUNDLE，列表的 QueueFlags 取
 *      与队列相同和不同的值，另取头文件没有的类型值。
 *   5. 优先级映射：QueueCreationFlags 取 0 与 1，前者映射到 MEDIUM 且不退回，
 *      后者映射到 MEDIUM 且退回；另取 2、3 与全 1，映射只看全局实时位。
 *   6. 优先级的日志名：LOW、MEDIUM、HIGH 三档各一次，其余取值回 "unknown"。
 *   7. 视频位：三类各一次，与 3D、计算、复制位同时出现时按视频类；两个视频位时
 *      类型为 0，原因由 d3d12_queue_flags_video_reject_reason 给出；类型名、同
 *      类的判定与建成行的键各核对一遍。
 *
 * 输入说明：枚举按边界与"未定/未指定"取值逐个输入，不取开发板上建队列的实收参数：
 * QueueFlags 的 0（NONE）、PAGING、三类视频与未知位，QueueCreationFlags 的 0（NONE）
 * 与未知位，SchedulingGroup 的 NULL。
 * 文档：D12-QUE-QUEUE
 */

#include "d3d12_queue_rules.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 本头文件的常量与头文件里枚举的取值。数值不对时先在这里失败。 */
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_NONE == 0,
               "the empty queue flag set is 0");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_3D == 0x1,
               "the 3D queue flag is 0x1");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE == 0x2,
               "the compute queue flag is 0x2");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_COPY == 0x4,
               "the copy queue flag is 0x4");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_PAGING == 0x8,
               "the paging queue flag is 0x8");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE == 0x10,
               "the video decode queue flag is 0x10");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS == 0x20,
               "the video process queue flag is 0x20");
_Static_assert((unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE == 0x40,
               "the video encode queue flag is 0x40");
_Static_assert(
   (unsigned)D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY ==
      0x1,
   "the global realtime creation flag is 0x1");
_Static_assert((unsigned)D3D12DDI_COMMAND_LIST_TYPE_DIRECT == 0,
               "the direct command list type is 0");
_Static_assert((unsigned)D3D12DDI_COMMAND_LIST_TYPE_BUNDLE == 1,
               "the bundle command list type is 1");
_Static_assert(D3D12_QUEUE_FLAGS_TYPES == 0x7,
               "the three queue types are 0x1, 0x2 and 0x4");
_Static_assert(D3D12_QUEUE_FLAGS_KNOWN == 0x7F,
               "the known queue flags are 0x7F");
_Static_assert(D3D12_QUEUE_CREATION_FLAGS_KNOWN == 0x1,
               "the known creation flags are 0x1");
_Static_assert(D3D12_QUEUE_RULES_PRIORITY_LOW == 128u,
               "the low priority value is 128");
_Static_assert(D3D12_QUEUE_RULES_PRIORITY_MEDIUM == 256u,
               "the medium priority value is 256");
_Static_assert(D3D12_QUEUE_RULES_PRIORITY_HIGH == 512u,
               "the high priority value is 512");
_Static_assert(D3D12_QUEUE_RULES_INVALID_ARG == E_INVALIDARG,
               "the rejection HRESULT is E_INVALIDARG");
_Static_assert(D3D12_QUEUE_RULES_INVALID_ARG == 0x80070057,
               "E_INVALIDARG is 0x80070057");
_Static_assert(offsetof(D3D12DDIARG_CREATECOMMANDQUEUE_0050, QueueFlags) == 0,
               "QueueFlags is the first field");
_Static_assert(offsetof(D3D12DDIARG_CREATECOMMANDQUEUE_0050, NodeMask) == 4,
               "NodeMask at offset 4");
_Static_assert(
   offsetof(D3D12DDIARG_CREATECOMMANDQUEUE_0050, QueueCreationFlags) == 8,
   "QueueCreationFlags at offset 8");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 构造一份全部字段都合法的建队列参数，再按参数替换。 */
static D3D12DDIARG_CREATECOMMANDQUEUE_0050
make_args(D3D12DDI_COMMAND_QUEUE_FLAGS flags, UINT node_mask,
          D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS creation_flags,
          void *scheduling_group)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;

   memset(&args, 0, sizeof(args));
   args.QueueFlags = flags;
   args.NodeMask = node_mask;
   args.QueueCreationFlags = creation_flags;
   args.SchedulingGroup.pDrvPrivate = scheduling_group;
   return args;
}

static void
check_accept(const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *args)
{
   struct d3d12_queue_rules_error err = {"unchanged", 0x1234, "unchanged"};

   CHECK(d3d12_queue_desc_valid(args, &err) == 1);
   CHECK(strcmp(err.field, "unchanged") == 0);
   CHECK(err.value == 0x1234);
   CHECK(strcmp(err.reason, "unchanged") == 0);
}

static void
check_reject(const D3D12DDIARG_CREATECOMMANDQUEUE_0050 *args,
             const char *field, unsigned long long value, const char *reason)
{
   struct d3d12_queue_rules_error err = {"", 0, ""};

   CHECK(d3d12_queue_desc_valid(args, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, field) == 0);
   CHECK(err.value == value);
   CHECK(err.reason != NULL && strcmp(err.reason, reason) == 0);
}

/* 组 1：三类队列、两个节点掩码与两个创建标志的合法组合。 */
static void
case_desc_accept(void)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_COPY, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);

   /* 节点掩码 1 与全局实时优先级标志都收下：优先级由建队列的一方退回普通。 */
   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 1,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY,
                    NULL);
   check_accept(&args);

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, 1,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY,
                    NULL);
   check_accept(&args);

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_COPY, 1,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);

   /* 开发板实测：计算队列的 QueueFlags 是 0x6（COMPUTE 加 COPY）。 */
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);

   /* [推断] 直接队列是 0x7（三位都置），复制队列是 0x4。 */
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x7, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x4, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);

   /* 三类位其余的组合：3D 加 COMPUTE、3D 加 COPY。 */
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x3, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x5, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);

   /* 视频队列：恰有一个视频位时收下，与 3D、计算、复制位同时出现也按视频类
    * 收下（类型由 d3d12_queue_flags_type 取那一位）。两个及以上视频位没有唯一
    * 的类型，由拒绝的组核对。 */
   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);
   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);
   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x16, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x47, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);
}

/* 组 1b：队列类型取三类位中最高的一位；判定收下与否的原因短语；两份
 * QueueFlags 是不是同一类；能力集是否含另一份的队列类型。 */
static void
case_flags_type(void)
{
   static const struct {
      unsigned flags;
      unsigned type;
   } types[] = {
      { 0x1, D3D12DDI_COMMAND_QUEUE_FLAG_3D },
      { 0x2, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE },
      { 0x3, D3D12DDI_COMMAND_QUEUE_FLAG_3D },
      { 0x4, D3D12DDI_COMMAND_QUEUE_FLAG_COPY },      /* [推断] 复制队列 */
      { 0x5, D3D12DDI_COMMAND_QUEUE_FLAG_3D },
      { 0x6, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE },   /* 开发板实测：计算队列 */
      { 0x7, D3D12DDI_COMMAND_QUEUE_FLAG_3D },        /* [推断] 直接队列 */
      /* 视频位是类型位：恰有一个时回那一位，与三类位同时出现时仍回视频位。 */
      { 0x10, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE },
      { 0x12, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE },
      { 0x20, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS },
      { 0x40, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE },
      { 0x47, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE },
      /* 没有类型位：空集、PAGING、两个及以上视频位、头文件没有的位。 */
      { 0x0, 0 },
      { 0x8, 0 },
      { 0x30, 0 },
      { 0x70, 0 },
      { 0x80, 0 },
      /* 类型只看类型位，别的位不影响结果（能否收下由校验判定）。 */
      { 0x81, D3D12DDI_COMMAND_QUEUE_FLAG_3D },
      { 0xE, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE },
      { 0x18, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE },
      /* 高位的全 1 里有解码、处理与编码三个视频位：类型为 0。 */
      { 0xFFFFFFFE, 0 },
      { 0xFFFFFFFC, 0 },
   };
   static const struct {
      unsigned flags;
      const char *reason;
   } reasons[] = {
      { 0x1, NULL }, { 0x2, NULL }, { 0x3, NULL }, { 0x4, NULL },
      { 0x5, NULL }, { 0x6, NULL }, { 0x7, NULL },
      { 0x0, "has no queue type" },
      { 0x8, "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING" },
      { 0xE, "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING" },
      /* 恰有一个视频位是收下的类型（与附带位同时出现也收下）。 */
      { 0x10, NULL },
      { 0x12, NULL },
      { 0x16, NULL },
      { 0x20, NULL },
      { 0x40, NULL },
      { 0x18, "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING" },
      /* 两个及以上视频位没有唯一的类型。 */
      { 0x30, "has more than one video type bit" },
      { 0x70, "has more than one video type bit" },
      { 0x81, "has unknown bits" },
      { 0x86, "has unknown bits" },
   };
   unsigned i;

   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      unsigned got = (unsigned)d3d12_queue_flags_type(
         (D3D12DDI_COMMAND_QUEUE_FLAGS)types[i].flags);

      if (got != types[i].type)
         fprintf(stderr, "flags 0x%x: type 0x%x, want 0x%x\n", types[i].flags,
                 got, types[i].type);
      CHECK(got == types[i].type);
   }

   for (i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++) {
      const char *got = d3d12_queue_flags_reject_reason(
         (D3D12DDI_COMMAND_QUEUE_FLAGS)reasons[i].flags);

      if (reasons[i].reason == NULL)
         CHECK(got == NULL);
      else
         CHECK(got != NULL && strcmp(got, reasons[i].reason) == 0);
   }

   /* 同一类：原值相同，或只有附带位不同。 */
   CHECK(d3d12_queue_flags_same_type((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6,
                                     (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6) == 1);
   CHECK(d3d12_queue_flags_same_type((D3D12DDI_COMMAND_QUEUE_FLAGS)0x2,
                                     (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6) == 1);
   CHECK(d3d12_queue_flags_same_type((D3D12DDI_COMMAND_QUEUE_FLAGS)0x7,
                                     (D3D12DDI_COMMAND_QUEUE_FLAGS)0x1) == 1);
   /* 不同类：计算与复制、直接与计算。 */
   CHECK(d3d12_queue_flags_same_type((D3D12DDI_COMMAND_QUEUE_FLAGS)0x4,
                                     (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6) == 0);
   CHECK(d3d12_queue_flags_same_type((D3D12DDI_COMMAND_QUEUE_FLAGS)0x7,
                                     (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6) == 0);
   /* 两边都没有类型位不算同一类。 */
   CHECK(d3d12_queue_flags_same_type((D3D12DDI_COMMAND_QUEUE_FLAGS)0,
                                     (D3D12DDI_COMMAND_QUEUE_FLAGS)0) == 0);
   CHECK(d3d12_queue_flags_same_type((D3D12DDI_COMMAND_QUEUE_FLAGS)0x8,
                                     (D3D12DDI_COMMAND_QUEUE_FLAGS)0x10) == 0);
}

/* 组 2：QueueFlags 的拒绝。原值是整份标志值，不只不合格的那一位。 */
static void
case_desc_reject_queue_flags(void)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_NONE, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "QueueFlags", 0, "has no queue type");

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_PAGING, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "QueueFlags", 0x8,
                "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING");

   /* 视频位只有一个时收下（组 1 已核对）；两个视频位没有唯一的类型。 */
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x30, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "QueueFlags", 0x30,
                "has more than one video type bit");

   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x70, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "QueueFlags", 0x70,
                "has more than one video type bit");

   /* PAGING 先于视频位判定：0x18 报 PAGING。 */
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x18, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "QueueFlags", 0x18,
                "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING");

   /* 类型位齐全也不抵消 PAGING（0xE 是计算队列加 PAGING）；0x16（计算位加
    * 解码位）按视频类收下。 */
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0xE, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "QueueFlags", 0xE,
                "is D3D12DDI_COMMAND_QUEUE_FLAG_PAGING");

   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x16, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_accept(&args);

   /* 头文件没有的位先于类型判定：0x80、0x81 与全 1。 */
   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x80, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "QueueFlags", 0x80, "has unknown bits");

   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0x81, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "QueueFlags", 0x81, "has unknown bits");

   args = make_args((D3D12DDI_COMMAND_QUEUE_FLAGS)0xFFFFFFFF, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "QueueFlags", 0xFFFFFFFF, "has unknown bits");
}

/* 组 3：NodeMask 与 QueueCreationFlags 的拒绝。 */
static void
case_desc_reject_node_and_creation(void)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 2,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "NodeMask", 2, "is not 0 or 1");

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 3,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "NodeMask", 3, "is not 0 or 1");

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0xFFFFFFFF,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   check_reject(&args, "NodeMask", 0xFFFFFFFF, "is not 0 or 1");

   /* 创建标志只有 GLOBAL_REALTIME_PRIORITY 一位；2、3 与全 1 都是未知位。 */
   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                    (D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS)0x2, NULL);
   check_reject(&args, "QueueCreationFlags", 0x2, "has unknown bits");

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                    (D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS)0x3, NULL);
   check_reject(&args, "QueueCreationFlags", 0x3, "has unknown bits");

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                    (D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS)0xFFFFFFFF, NULL);
   check_reject(&args, "QueueCreationFlags", 0xFFFFFFFF, "has unknown bits");
}

/* 组 4：调度组必须为空，参数指针为空。 */
static void
case_desc_reject_scheduling_group_and_null(void)
{
   D3D12DDIARG_CREATECOMMANDQUEUE_0050 args;
   struct d3d12_queue_rules_error err = {"", 0, ""};

   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE,
                    (void *)(uintptr_t)0x1234);
   check_reject(&args, "SchedulingGroup", 0x1234,
                "1067 reports no scheduling groups");

   CHECK(d3d12_queue_desc_valid(NULL, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, "args") == 0);
   CHECK(err.value == 0);
   CHECK(err.reason != NULL && strcmp(err.reason, "is NULL") == 0);

   /* 错误结构可以为空：只要判定、不写日志的调用方传空。 */
   CHECK(d3d12_queue_desc_valid(NULL, NULL) == 0);
   args = make_args(D3D12DDI_COMMAND_QUEUE_FLAG_3D, 0,
                    D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE, NULL);
   CHECK(d3d12_queue_desc_valid(&args, NULL) == 1);
}

/* 组 5：队列类型的日志名。 */
static void
case_type_name(void)
{
   CHECK(strcmp(d3d12_queue_type_name(D3D12DDI_COMMAND_QUEUE_FLAG_3D),
                "3D") == 0);
   CHECK(strcmp(d3d12_queue_type_name(D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE),
                "COMPUTE") == 0);
   CHECK(strcmp(d3d12_queue_type_name(D3D12DDI_COMMAND_QUEUE_FLAG_COPY),
                "COPY") == 0);
   CHECK(strcmp(d3d12_queue_type_name(D3D12DDI_COMMAND_QUEUE_FLAG_NONE),
                "unknown") == 0);
   /* 能力集按最高的类型位取名。0x6 是开发板实测的计算队列；0x7 与 0x4 是
    * [推断] 的直接队列与复制队列。 */
   CHECK(strcmp(d3d12_queue_type_name((D3D12DDI_COMMAND_QUEUE_FLAGS)0x6),
                "COMPUTE") == 0);
   CHECK(strcmp(d3d12_queue_type_name((D3D12DDI_COMMAND_QUEUE_FLAGS)0x7),
                "3D") == 0);
   CHECK(strcmp(d3d12_queue_type_name((D3D12DDI_COMMAND_QUEUE_FLAGS)0x4),
                "COPY") == 0);
   CHECK(strcmp(d3d12_queue_type_name((D3D12DDI_COMMAND_QUEUE_FLAGS)0x3),
                "3D") == 0);
   CHECK(strcmp(d3d12_queue_type_name((D3D12DDI_COMMAND_QUEUE_FLAGS)0x5),
                "3D") == 0);
   CHECK(strcmp(d3d12_queue_type_name(D3D12DDI_COMMAND_QUEUE_FLAG_PAGING),
                "unknown") == 0);
   CHECK(strcmp(d3d12_queue_type_name(
                   D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE),
                "video_decode") == 0);
   CHECK(strcmp(d3d12_queue_type_name(
                   D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS),
                "video_process") == 0);
   CHECK(strcmp(d3d12_queue_type_name(
                   D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE),
                "video_encode") == 0);
   /* 带附带位时仍按视频类取名；两个视频位没有唯一的类型。 */
   CHECK(strcmp(d3d12_queue_type_name((D3D12DDI_COMMAND_QUEUE_FLAGS)0x12),
                "video_decode") == 0);
   CHECK(strcmp(d3d12_queue_type_name((D3D12DDI_COMMAND_QUEUE_FLAGS)0x30),
                "unknown") == 0);
   CHECK(strcmp(d3d12_queue_type_name((D3D12DDI_COMMAND_QUEUE_FLAGS)0x80),
                "unknown") == 0);
   /* 取名只看类型位：全 1 里有两个视频位，回 "unknown"。这样的取值由校验先
    * 拒绝，不会走到取名。 */
   CHECK(strcmp(d3d12_queue_type_name(
                   (D3D12DDI_COMMAND_QUEUE_FLAGS)0xFFFFFFFF),
                "unknown") == 0);
   CHECK(strcmp(d3d12_queue_type_name(
                   (D3D12DDI_COMMAND_QUEUE_FLAGS)0xFFFFFFF8),
                "unknown") == 0);
}

/* 组 5b：视频位的类型、多位的拒绝原因、名字与同类判定。 */
static void
case_video_flags(void)
{
   static const struct {
      unsigned flags;
      unsigned type;
   } types[] = {
      { 0x10, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE },
      { 0x20, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS },
      { 0x40, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE },
      /* 视频位与 3D、计算、复制位同时出现：仍回视频位。 */
      { 0x12, D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE },
      { 0x47, D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE },
      /* 两个视频位：没有唯一的类型。 */
      { 0x30, 0 },
      { 0x50, 0 },
      { 0x70, 0 },
      /* 没有视频位时与原来相同。 */
      { 0x1, D3D12DDI_COMMAND_QUEUE_FLAG_3D },
      { 0x6, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE },
   };
   unsigned i;

   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
      unsigned got = (unsigned)d3d12_queue_flags_type(
         (D3D12DDI_COMMAND_QUEUE_FLAGS)types[i].flags);

      if (got != types[i].type)
         fprintf(stderr, "video flags 0x%x: type 0x%x, want 0x%x\n",
                 types[i].flags, got, types[i].type);
      CHECK(got == types[i].type);
   }

   /* 是不是视频类：恰有一个视频位才算。 */
   CHECK(d3d12_queue_flags_is_video(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) == 1);
   CHECK(d3d12_queue_flags_is_video(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS) == 1);
   CHECK(d3d12_queue_flags_is_video(
            D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE) == 1);
   CHECK(d3d12_queue_flags_is_video((D3D12DDI_COMMAND_QUEUE_FLAGS)0x12) == 1);
   CHECK(d3d12_queue_flags_is_video((D3D12DDI_COMMAND_QUEUE_FLAGS)0x30) == 0);
   CHECK(d3d12_queue_flags_is_video(D3D12DDI_COMMAND_QUEUE_FLAG_3D) == 0);
   CHECK(d3d12_queue_flags_is_video(D3D12DDI_COMMAND_QUEUE_FLAG_NONE) == 0);

   /* 两个及以上视频位的原因：三个组合各一次，单个视频位没有原因。 */
   CHECK(strcmp(d3d12_queue_flags_video_reject_reason(
                   (D3D12DDI_COMMAND_QUEUE_FLAGS)0x30),
                "has more than one video type bit") == 0);
   CHECK(strcmp(d3d12_queue_flags_video_reject_reason(
                   (D3D12DDI_COMMAND_QUEUE_FLAGS)0x50),
                "has more than one video type bit") == 0);
   CHECK(strcmp(d3d12_queue_flags_video_reject_reason(
                   (D3D12DDI_COMMAND_QUEUE_FLAGS)0x70),
                "has more than one video type bit") == 0);
   CHECK(d3d12_queue_flags_video_reject_reason(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) == NULL);
   CHECK(d3d12_queue_flags_video_reject_reason(
            D3D12DDI_COMMAND_QUEUE_FLAG_3D) == NULL);

   /* 同类的判定：视频位按类型比，不比原值。 */
   CHECK(d3d12_queue_flags_same_type(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE) == 1);
   CHECK(d3d12_queue_flags_same_type(
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x10,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x12) == 1);
   CHECK(d3d12_queue_flags_same_type(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS) == 0);
   CHECK(d3d12_queue_flags_same_type(
            D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS,
            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE) == 0);

   /* 建成行的键：三类视频各一个键。 */
   CHECK(strcmp(d3d12_queue_created_key(
                   D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE),
                "created video_decode") == 0);
   CHECK(strcmp(d3d12_queue_created_key(
                   D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_PROCESS),
                "created video_process") == 0);
   CHECK(strcmp(d3d12_queue_created_key(
                   D3D12DDI_COMMAND_QUEUE_FLAG_0053_VIDEO_ENCODE),
                "created video_encode") == 0);
}

/* 组 6：命令列表与队列的配对。 */
static void
case_accepts_command_list(void)
{
   struct d3d12_queue_rules_error err = {"unchanged", 0x1234, "unchanged"};

   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_3D,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            D3D12DDI_COMMAND_QUEUE_FLAG_3D, &err) == 1);
   CHECK(strcmp(err.field, "unchanged") == 0);
   CHECK(err.value == 0x1234);
   CHECK(strcmp(err.reason, "unchanged") == 0);

   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, &err) == 1);
   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            D3D12DDI_COMMAND_QUEUE_FLAG_COPY, &err) == 1);

   /* 配对按类型比，不比原值。队列 0x6 是开发板实测的计算队列：列表同为 0x6
    * 收下，列表只有 COMPUTE 位（0x2）也收下。 */
   CHECK(d3d12_queue_accepts_command_list(
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6, &err) == 1);
   CHECK(d3d12_queue_accepts_command_list(
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x2, &err) == 1);
   /* [推断] 直接队列 0x7：列表 0x7 与 0x1 都收下。 */
   CHECK(d3d12_queue_accepts_command_list(
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7, &err) == 1);
   CHECK(d3d12_queue_accepts_command_list(
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x1, &err) == 1);
   CHECK(strcmp(err.field, "unchanged") == 0);

   /* 复制列表（0x4）不能交给计算队列（0x6）：0x4 是 0x6 的子集，但类型不同。 */
   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x4, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, "queue_flags") == 0);
   CHECK(err.value == 0x4);
   CHECK(err.reason != NULL &&
         strcmp(err.reason, "does not match the queue's QueueFlags") == 0);

   /* 计算列表（0x6）不能交给直接队列（0x7），反过来也不能。 */
   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6, &err) == 0);
   CHECK(err.value == 0x6);
   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x6,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x7, &err) == 0);
   CHECK(err.value == 0x7);

   /* BUNDLE 不能直接交给队列。 */
   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_3D,
            D3D12DDI_COMMAND_LIST_TYPE_BUNDLE,
            D3D12DDI_COMMAND_QUEUE_FLAG_3D, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, "type") == 0);
   CHECK(err.value == 1);
   CHECK(err.reason != NULL &&
         strcmp(err.reason, "is not D3D12DDI_COMMAND_LIST_TYPE_DIRECT") == 0);

   /* 列表的 QueueFlags 与队列不同：两个方向各一次。 */
   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_3D,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, "queue_flags") == 0);
   CHECK(err.value == 0x2);
   CHECK(err.reason != NULL &&
         strcmp(err.reason, "does not match the queue's QueueFlags") == 0);

   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            D3D12DDI_COMMAND_QUEUE_FLAG_3D, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, "queue_flags") == 0);
   CHECK(err.value == 0x1);

   /* 列表的 QueueFlags 为空或带未知位也按不同处理。 */
   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            D3D12DDI_COMMAND_QUEUE_FLAG_NONE, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, "queue_flags") == 0);
   CHECK(err.value == 0);

   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_COPY,
            D3D12DDI_COMMAND_LIST_TYPE_DIRECT,
            (D3D12DDI_COMMAND_QUEUE_FLAGS)0x80, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, "queue_flags") == 0);
   CHECK(err.value == 0x80);

   /* 头文件没有的列表类型值。 */
   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_3D,
            (D3D12DDI_COMMAND_LIST_TYPE)2,
            D3D12DDI_COMMAND_QUEUE_FLAG_3D, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, "type") == 0);
   CHECK(err.value == 2);

   err = (struct d3d12_queue_rules_error){"", 0, ""};
   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_3D,
            (D3D12DDI_COMMAND_LIST_TYPE)0xFFFFFFFF,
            D3D12DDI_COMMAND_QUEUE_FLAG_3D, &err) == 0);
   CHECK(err.field != NULL && strcmp(err.field, "type") == 0);
   CHECK(err.value == 0xFFFFFFFF);

   /* 错误结构可以为空。 */
   CHECK(d3d12_queue_accepts_command_list(
            D3D12DDI_COMMAND_QUEUE_FLAG_3D,
            D3D12DDI_COMMAND_LIST_TYPE_BUNDLE,
            D3D12DDI_COMMAND_QUEUE_FLAG_3D, NULL) == 0);
}

/* 组 7：创建标志到优先级的映射。 */
static void
case_priority_mapping(void)
{
   struct d3d12_queue_priority priority;

   priority = d3d12_queue_priority_from_creation_flags(
      D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_NONE);
   CHECK(priority.priority == D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
   CHECK(priority.fallback == false);

   priority = d3d12_queue_priority_from_creation_flags(
      D3D12DDI_COMMAND_QUEUE_CREATION_FLAG_GLOBAL_REALTIME_PRIORITY);
   CHECK(priority.priority == D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
   CHECK(priority.fallback == true);

   /* 未知位由校验先拒绝；映射本身只看全局实时位。 */
   priority = d3d12_queue_priority_from_creation_flags(
      (D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS)0x2);
   CHECK(priority.priority == D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
   CHECK(priority.fallback == false);

   priority = d3d12_queue_priority_from_creation_flags(
      (D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS)0x3);
   CHECK(priority.priority == D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
   CHECK(priority.fallback == true);

   priority = d3d12_queue_priority_from_creation_flags(
      (D3D12DDI_COMMAND_QUEUE_CREATION_FLAGS)0xFFFFFFFF);
   CHECK(priority.priority == D3D12_QUEUE_RULES_PRIORITY_MEDIUM);
   CHECK(priority.fallback == true);
}

/* 组 8：优先级的日志名。 */
static void
case_priority_name(void)
{
   CHECK(strcmp(d3d12_queue_priority_name(D3D12_QUEUE_RULES_PRIORITY_LOW),
                "LOW") == 0);
   CHECK(strcmp(d3d12_queue_priority_name(D3D12_QUEUE_RULES_PRIORITY_MEDIUM),
                "MEDIUM") == 0);
   CHECK(strcmp(d3d12_queue_priority_name(D3D12_QUEUE_RULES_PRIORITY_HIGH),
                "HIGH") == 0);
   CHECK(strcmp(d3d12_queue_priority_name(0), "unknown") == 0);
   CHECK(strcmp(d3d12_queue_priority_name(1024), "unknown") == 0);
   CHECK(strcmp(d3d12_queue_priority_name(0xFFFFFFFF), "unknown") == 0);
}

int
main(void)
{
   case_desc_accept();
   case_desc_reject_queue_flags();
   case_desc_reject_node_and_creation();
   case_desc_reject_scheduling_group_and_null();
   case_flags_type();
   case_type_name();
   case_video_flags();
   case_accepts_command_list();
   case_priority_mapping();
   case_priority_name();

   printf("d3d12_queue_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
