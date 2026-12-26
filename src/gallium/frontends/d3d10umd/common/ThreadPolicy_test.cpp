/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ThreadPolicy_test.cpp --
 *    ThreadPolicy.h 纯逻辑的 PC 单测：能力字、开关的两处来源（环境变量与关闭
 *    文件）、上下文本地句柄的大小表、录制流的块分配、延迟上下文上 Map 的切片
 *    规则与延迟上下文的状态机。
 *
 *    "单测要使用真实输入"：能力字的两位、句柄类型 0～19、映射类型 1～5 与单线程
 *    位 0x10 都取 SDK 头的枚举值（每个取值各传入一遍）；块分配的边界取共用块
 *    65536 字节与对齐 16；句柄大小取 x64 与 ARM64 的指针 8、x86 的指针 4。延迟
 *    上下文的 Map 与状态机要传入的三组组合（映射类型 × 动态 × 上一切片、状态 ×
 *    事件）各自穷举。本测试的输入都是 SDK 枚举与算术边界，没有系统或硬件传入的
 *    结构。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 登记（仅 x64 host，原因同那里的
 *    d3d10umd_* 纯逻辑单测）。
 * 文档：D11-OPT-THRD
 */

#include "ThreadPolicy.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_thread;

static int g_failures;
static unsigned g_checks;

#define CHECK(cond)                                                            \
   do {                                                                        \
      ++g_checks;                                                              \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 能力字：开关开 × 单线程位真/假、开关关 × 单线程位真/假。单线程位不改变能力字
 * ——GetCaps 在建设备之前询问，那时还没有设备。 */
static void
test_caps(void)
{
   CHECK(ThreadingCaps(true, false) == 0x5u);
   CHECK(ThreadingCaps(true, true) == 0x5u);
   CHECK(ThreadingCaps(false, false) == 0u);
   CHECK(ThreadingCaps(false, true) == 0u);

   /* 两位的取值与 SDK 头相同；旧的 COMMANDLISTS 位（0x2）不报。 */
   CHECK(CAPS_FREETHREADED == 0x1u);
   CHECK(CAPS_COMMANDLISTS == 0x2u);
   CHECK(CAPS_COMMANDLISTS_BUILD_2 == 0x4u);
   CHECK(CREATEDEVICE_FLAG_SINGLETHREADED == 0x10u);
   CHECK(ThreadingCaps(true, false) ==
         (CAPS_FREETHREADED | CAPS_COMMANDLISTS_BUILD_2));
}

/* 开关的三处来源与优先次序：环境变量恰好为 "0" → 固定路径的文件 → DLL 同目录的
 * 文件。写错的环境变量（"00"、带空格、其它字符）按没设处理，落到文件或缺省。 */
static void
test_switch(void)
{
   const ThreadingSwitchSpec &spec = THREADING_SWITCH;

   CHECK(strcmp(spec.name, "threading") == 0);
   CHECK(strcmp(spec.env, "RK_UMD_THREADING") == 0);
   CHECK(spec.env_value == '0');
   CHECK(strcmp(spec.fixed_path, "C:\\rock5t\\rk_umd_threading_off.txt") == 0);
   CHECK(strcmp(spec.dll_name, "rk_umd_threading_off.txt") == 0);
   CHECK(spec.default_on);

   /* 三处都没设：缺省开。 */
   ThreadingSwitchSource source =
      EvaluateThreadingSwitch(spec, NULL, false, false);
   CHECK(source == THREADING_SWITCH_DEFAULT);
   CHECK(ThreadingSwitchIsOn(spec, source));

   /* 环境变量写 "0"：关；写错的取值不命中，仍按没设处理。 */
   source = EvaluateThreadingSwitch(spec, "0", false, false);
   CHECK(source == THREADING_SWITCH_ENV);
   CHECK(!ThreadingSwitchIsOn(spec, source));
   source = EvaluateThreadingSwitch(spec, "00", false, false);
   CHECK(source == THREADING_SWITCH_DEFAULT);
   CHECK(ThreadingSwitchIsOn(spec, source));
   source = EvaluateThreadingSwitch(spec, " 0", false, false);
   CHECK(source == THREADING_SWITCH_DEFAULT);
   source = EvaluateThreadingSwitch(spec, "1", false, false);
   CHECK(source == THREADING_SWITCH_DEFAULT);
   source = EvaluateThreadingSwitch(spec, "", false, false);
   CHECK(source == THREADING_SWITCH_DEFAULT);

   /* 两处关闭文件：固定路径先于 DLL 同目录；都在时记固定路径那一处。 */
   source = EvaluateThreadingSwitch(spec, NULL, true, false);
   CHECK(source == THREADING_SWITCH_FIXED_FILE);
   CHECK(!ThreadingSwitchIsOn(spec, source));
   source = EvaluateThreadingSwitch(spec, NULL, false, true);
   CHECK(source == THREADING_SWITCH_DLL_FILE);
   CHECK(!ThreadingSwitchIsOn(spec, source));
   source = EvaluateThreadingSwitch(spec, NULL, true, true);
   CHECK(source == THREADING_SWITCH_FIXED_FILE);

   /* 环境变量命中时不再看文件。 */
   source = EvaluateThreadingSwitch(spec, "0", true, true);
   CHECK(source == THREADING_SWITCH_ENV);

   /* 日志里写的来源名。 */
   CHECK(strcmp(ThreadingSwitchSourceName(THREADING_SWITCH_DEFAULT), "default") == 0);
   CHECK(strcmp(ThreadingSwitchSourceName(THREADING_SWITCH_ENV), "env") == 0);
   CHECK(strcmp(ThreadingSwitchSourceName(THREADING_SWITCH_FIXED_FILE),
                "fixed-file") == 0);
   CHECK(strcmp(ThreadingSwitchSourceName(THREADING_SWITCH_DLL_FILE),
                "dll-file") == 0);
}

/* 句柄大小表：20 项的类型号依次为 0～19（SDK 的 D3D11DDI_HANDLETYPE，从资源到
 * 着色器缓存会话），大小等于指针大小；表外类型不回答。 */
static void
test_handle_sizes(void)
{
   HandleSize table[HANDLE_TYPE_COUNT];

   /* ARM64 与 x64：指针 8 字节。 */
   CHECK(HandleSizeTable(8u, table) == HANDLE_TYPE_COUNT);
   CHECK(HANDLE_TYPE_COUNT == 20u);
   for (unsigned i = 0; i < HANDLE_TYPE_COUNT; ++i) {
      CHECK(table[i].type == i);
      CHECK(table[i].size == 8u);
   }

   /* x86：指针 4 字节。 */
   memset(table, 0, sizeof table);
   CHECK(HandleSizeTable(4u, table) == HANDLE_TYPE_COUNT);
   for (unsigned i = 0; i < HANDLE_TYPE_COUNT; ++i) {
      CHECK(table[i].type == i);
      CHECK(table[i].size == 4u);
   }

   /* 逐个回答：0～19 回指针大小，19 是最后一项。 */
   for (unsigned i = 0; i < HANDLE_TYPE_COUNT; ++i) {
      HandleSizeAnswer answer = CalcDcHandleSize(i, 8u);
      CHECK(answer.size == 8u);
      CHECK(strcmp(answer.reason, "ok") == 0);
      answer = CalcDcHandleSize(i, 4u);
      CHECK(answer.size == 4u);
   }

   /* 表外类型：20 与 0xFFFFFFFF 回 0 并给原因。 */
   HandleSizeAnswer answer = CalcDcHandleSize(20u, 8u);
   CHECK(answer.size == 0u);
   CHECK(strcmp(answer.reason, "unknown deferred-context handle type") == 0);
   answer = CalcDcHandleSize(0xFFFFFFFFu, 8u);
   CHECK(answer.size == 0u);
   CHECK(strcmp(answer.reason, "unknown deferred-context handle type") == 0);
}

/* 块分配：共用块 65536 字节，对齐 16。 */
static void
test_arena(void)
{
   /* 空块放一条 16 字节的记录：不开新块，记录在偏移 0。 */
   ArenaPlan plan = PlanArena(0ull, 16ull);
   CHECK(!plan.open_block);
   CHECK(!plan.call_amortized);
   CHECK(plan.block_bytes == 0ull);
   CHECK(plan.offset == 0ull);

   /* 已用 65520、请求 16：刚好用满，不开新块。 */
   plan = PlanArena(65520ull, 16ull);
   CHECK(!plan.open_block);
   CHECK(!plan.call_amortized);
   CHECK(plan.offset == 65520ull);

   /* 已用 65520、请求 32：开新块并调一次分摊回调。 */
   plan = PlanArena(65520ull, 32ull);
   CHECK(plan.open_block);
   CHECK(plan.call_amortized);
   CHECK(plan.block_bytes == (unsigned long long)ARENA_BLOCK_BYTES);
   CHECK(plan.offset == 0ull);

   /* 空块放一整块：正好用满，不开新块。 */
   plan = PlanArena(0ull, (unsigned long long)ARENA_BLOCK_BYTES);
   CHECK(!plan.open_block);
   CHECK(!plan.call_amortized);
   CHECK(plan.offset == 0ull);

   /* 请求 200000 大于共用块：单独开一块，长度按请求对齐 16；空块没有可分摊的
    * 内容，不调回调。 */
   plan = PlanArena(0ull, 200000ull);
   CHECK(plan.open_block);
   CHECK(!plan.call_amortized);
   CHECK(plan.block_bytes == 200000ull);
   CHECK(plan.offset == 0ull);

   /* 不是 16 的倍数时向上对齐：200001 → 200016。 */
   plan = PlanArena(0ull, 200001ull);
   CHECK(plan.open_block);
   CHECK(plan.block_bytes == 200016ull);

   /* 单开的大块按"写完即用完"计：下一请求按已用 200000 处理，另开共用块并调
    * 一次分摊回调。 */
   plan = PlanArena(200000ull, 16ull);
   CHECK(plan.open_block);
   CHECK(plan.call_amortized);
   CHECK(plan.block_bytes == (unsigned long long)ARENA_BLOCK_BYTES);
   CHECK(plan.offset == 0ull);

   /* 一块已有内容时换块：一定调分摊回调。 */
   plan = PlanArena(65536ull, 16ull);
   CHECK(plan.open_block);
   CHECK(plan.call_amortized);

   /* 对齐与块大小的常量。 */
   CHECK(ARENA_BLOCK_BYTES == 65536u);
   CHECK(ARENA_ALIGN == 16u);
}

/* 延迟上下文上的 Map：映射类型 1～5 × 动态真/假 × 有上一切片真/假，共 20 组，
 * 期望写成表。判定次序：非动态 → 映射类型 → 首次 NO_OVERWRITE。 */
static void
test_map_rules(void)
{
   struct MapCase {
      unsigned map_type;
      bool is_dynamic;
      bool has_previous_slice;
      DcMapAction action;
      const char *reason;
   };

   static const MapCase cases[] = {
      /* READ */
      { MAP_READ, false, false, DC_MAP_REJECT, "not-dynamic" },
      { MAP_READ, false, true, DC_MAP_REJECT, "not-dynamic" },
      { MAP_READ, true, false, DC_MAP_REJECT, "map-type" },
      { MAP_READ, true, true, DC_MAP_REJECT, "map-type" },
      /* WRITE */
      { MAP_WRITE, false, false, DC_MAP_REJECT, "not-dynamic" },
      { MAP_WRITE, false, true, DC_MAP_REJECT, "not-dynamic" },
      { MAP_WRITE, true, false, DC_MAP_REJECT, "map-type" },
      { MAP_WRITE, true, true, DC_MAP_REJECT, "map-type" },
      /* READWRITE */
      { MAP_READWRITE, false, false, DC_MAP_REJECT, "not-dynamic" },
      { MAP_READWRITE, false, true, DC_MAP_REJECT, "not-dynamic" },
      { MAP_READWRITE, true, false, DC_MAP_REJECT, "map-type" },
      { MAP_READWRITE, true, true, DC_MAP_REJECT, "map-type" },
      /* WRITE_DISCARD：动态资源上新切片，有无上一切片都一样。 */
      { MAP_WRITE_DISCARD, false, false, DC_MAP_REJECT, "not-dynamic" },
      { MAP_WRITE_DISCARD, false, true, DC_MAP_REJECT, "not-dynamic" },
      { MAP_WRITE_DISCARD, true, false, DC_MAP_NEW_SLICE, "ok" },
      { MAP_WRITE_DISCARD, true, true, DC_MAP_NEW_SLICE, "ok" },
      /* WRITE_NOOVERWRITE：有上一切片才复用，没有时拒绝。 */
      { MAP_WRITE_NOOVERWRITE, false, false, DC_MAP_REJECT, "not-dynamic" },
      { MAP_WRITE_NOOVERWRITE, false, true, DC_MAP_REJECT, "not-dynamic" },
      { MAP_WRITE_NOOVERWRITE, true, false, DC_MAP_REJECT,
        "no-overwrite-before-discard" },
      { MAP_WRITE_NOOVERWRITE, true, true, DC_MAP_REUSE_SLICE, "ok" },
   };

   /* 表覆盖全部组合：5 × 2 × 2。 */
   CHECK(sizeof cases / sizeof cases[0] == 20u);
   for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      DcMapAnswer answer = DcMapRule(cases[i].map_type, cases[i].is_dynamic,
                                     cases[i].has_previous_slice);
      CHECK(answer.action == cases[i].action);
      CHECK(strcmp(answer.reason, cases[i].reason) == 0);
   }

   /* 映射类型的取值与 SDK 头相同。 */
   CHECK(MAP_READ == 1u);
   CHECK(MAP_WRITE == 2u);
   CHECK(MAP_READWRITE == 3u);
   CHECK(MAP_WRITE_DISCARD == 4u);
   CHECK(MAP_WRITE_NOOVERWRITE == 5u);
}

/* 状态机：录制中、已结束两种状态 × 三种事件，共 6 组。合法的五条是录制中 →
 * 已结束（建命令列表）、任一状态 → 录制中（放弃、回收重建）；唯一非法的是已结束时
 * 再建命令列表，状态不变。 */
static void
test_state_machine(void)
{
   struct StateCase {
      DcState state;
      DcEvent event;
      bool legal;
      DcState next;
      const char *reason;
   };

   static const StateCase cases[] = {
      { DC_STATE_RECORDING, DC_EVENT_CREATE_COMMAND_LIST, true,
        DC_STATE_FINISHED, "ok" },
      { DC_STATE_RECORDING, DC_EVENT_ABANDON_COMMAND_LIST, true,
        DC_STATE_RECORDING, "ok" },
      { DC_STATE_RECORDING, DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT, true,
        DC_STATE_RECORDING, "ok" },
      { DC_STATE_FINISHED, DC_EVENT_CREATE_COMMAND_LIST, false,
        DC_STATE_FINISHED, "create-command-list-needs-recording" },
      { DC_STATE_FINISHED, DC_EVENT_ABANDON_COMMAND_LIST, true,
        DC_STATE_RECORDING, "ok" },
      { DC_STATE_FINISHED, DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT, true,
        DC_STATE_RECORDING, "ok" },
   };

   CHECK(sizeof cases / sizeof cases[0] == 6u);
   unsigned legal_count = 0;
   for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      DcStateAnswer answer = DcStateTransition(cases[i].state, cases[i].event);
      CHECK(answer.legal == cases[i].legal);
      CHECK(answer.next == cases[i].next);
      CHECK(strcmp(answer.reason, cases[i].reason) == 0);
      if (answer.legal)
         ++legal_count;
   }
   CHECK(legal_count == 5u);

   /* 状态与事件的名字（日志行用）。 */
   CHECK(strcmp(DcStateName(DC_STATE_RECORDING), "recording") == 0);
   CHECK(strcmp(DcStateName(DC_STATE_FINISHED), "finished") == 0);
   CHECK(strcmp(DcEventName(DC_EVENT_CREATE_COMMAND_LIST),
                "CreateCommandList") == 0);
   CHECK(strcmp(DcEventName(DC_EVENT_ABANDON_COMMAND_LIST),
                "AbandonCommandList") == 0);
   CHECK(strcmp(DcEventName(DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT),
                "RecycleCreateDeferredContext") == 0);

   /* 表外的状态与事件不前进。 */
   DcStateAnswer answer =
      DcStateTransition((DcState)99, DC_EVENT_CREATE_COMMAND_LIST);
   CHECK(!answer.legal);
   CHECK(answer.next == (DcState)99);
   CHECK(strcmp(answer.reason, "unknown-state") == 0);

   answer = DcStateTransition(DC_STATE_RECORDING, DC_EVENT_COUNT);
   CHECK(!answer.legal);
   CHECK(answer.next == DC_STATE_RECORDING);
   CHECK(strcmp(answer.reason, "unknown-event") == 0);
}

/* 按次序走一串事件，返回最后的状态；任一步非法时 *all_legal 置假。 */
static DcState
RunEvents(DcState state, const DcEvent *events, unsigned count, bool *all_legal)
{
   *all_legal = true;
   for (unsigned i = 0; i < count; ++i) {
      DcStateAnswer answer = DcStateTransition(state, events[i]);
      if (!answer.legal)
         *all_legal = false;
      state = answer.next;
   }
   return state;
}

/* 整条命令列表的事件序列。 */
static void
test_state_sequences(void)
{
   bool all_legal;

   /* 开发板实测：建好延迟上下文后运行时先调一次 AbandonCommandList，随后的录制
    * 正常进行，FinishCommandList 时调 CreateCommandList，再回收重建。 */
   static const DcEvent board[] = {
      DC_EVENT_ABANDON_COMMAND_LIST,
      DC_EVENT_CREATE_COMMAND_LIST,
      DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT,
   };
   CHECK(RunEvents(DC_STATE_RECORDING, board, 2, &all_legal) == DC_STATE_FINISHED);
   CHECK(all_legal);
   CHECK(RunEvents(DC_STATE_RECORDING, board, 3, &all_legal) == DC_STATE_RECORDING);
   CHECK(all_legal);

   /* 录一半放弃、重新录、交出：放弃之后还能建命令列表。 */
   static const DcEvent redo[] = {
      DC_EVENT_ABANDON_COMMAND_LIST,
      DC_EVENT_ABANDON_COMMAND_LIST,
      DC_EVENT_CREATE_COMMAND_LIST,
   };
   CHECK(RunEvents(DC_STATE_RECORDING, redo, 3, &all_legal) == DC_STATE_FINISHED);
   CHECK(all_legal);

   /* 放弃之后直接回收重建（supporting-command-lists.md 的放弃序列第 4 步）。 */
   static const DcEvent abandon_recycle[] = {
      DC_EVENT_ABANDON_COMMAND_LIST,
      DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT,
      DC_EVENT_CREATE_COMMAND_LIST,
   };
   CHECK(RunEvents(DC_STATE_RECORDING, abandon_recycle, 3, &all_legal) ==
         DC_STATE_FINISHED);
   CHECK(all_legal);

   /* 连续两次交出而中间没有回收：第二次非法，状态停在已结束。 */
   static const DcEvent twice[] = {
      DC_EVENT_CREATE_COMMAND_LIST,
      DC_EVENT_CREATE_COMMAND_LIST,
   };
   CHECK(RunEvents(DC_STATE_RECORDING, twice, 2, &all_legal) == DC_STATE_FINISHED);
   CHECK(!all_legal);
}

int
main(void)
{
   test_caps();
   test_switch();
   test_handle_sizes();
   test_arena();
   test_map_rules();
   test_state_machine();
   test_state_sequences();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_thread_policy_test: FAIL (%d checks failed)\n",
              g_failures);
      return 1;
   }
   printf("d3d10umd_thread_policy_test: PASS (0 checks failed)\n");
   return 0;
}
