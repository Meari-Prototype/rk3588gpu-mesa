/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 两段式适配器枚举 pan_wddm_xport_enum_adapters 的 PC 单测（meson test，只
 * x64 host）。假的 D3DKMTEnumAdapters3 与 D3DKMTEnumAdapters2 按用例回给定的
 * NTSTATUS 与个数，并记录每次调用收到的参数；不发真正的 D3DKMT 调用。直接
 * #include 被测 .c，以便读它的原因计数器。
 *
 * 覆盖：
 *   1. EnumAdapters3 为 NULL 时只调 EnumAdapters2。
 *   2. EnumAdapters3 存在且两段都成功时不调 EnumAdapters2，Filter 带计算专用与
 *      显示专用两位，第一段 pAdapters 为 NULL、第二段指向按个数分配的数组。
 *   3. 第一段回 STATUS_BUFFER_TOO_SMALL 或 STATUS_BUFFER_OVERFLOW 时正常分配。
 *   4. EnumAdapters3 第一段失败、第一段没有适配器、第二段失败：改用
 *      EnumAdapters2，各计一次原因。
 *   5. 两段之间个数变化：减少时按第二段的个数截断；增加时第二段回
 *      STATUS_BUFFER_TOO_SMALL，枚举失败。
 *   6. EnumAdapters2 第一段失败、第一段没有适配器、第二段失败：返回 -1，出参
 *      为 NULL 与 0；同一原因第二次只计数。计数器为 1 时被测函数写原因行，
 *      大于 1 时不写；原因行的原文在标准错误输出里，可人工核对只有一行。
 *
 * 输入取开发板实测值：宿主枚举第二段报 2 个适配器、来宾报 3 个，来宾两条本驱动
 * 适配器的 LUID 为 0x1E677 与 0x1E81E；第一段的 3 与 4 按
 * "第一段可能多算一个"推断 [推断]。失败码取开发板见过的
 * STATUS_UNSUCCESSFUL（0xC0000001）。
 *
 * 只输出文本，不建窗口，不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：VRT-LNX-DXG
 */

#include "pan_wddm_xport_enum.c"

#include <stdio.h>

#define NT_OK            ((NTSTATUS)0)
#define NT_UNSUCCESSFUL  ((NTSTATUS)0xC0000001L)
#define NT_TOO_SMALL     ((NTSTATUS)0xC0000023L)
#define NT_OVERFLOW      ((NTSTATUS)0x80000005L)

/* 一种导出的假实现：两段各自的返回值与 NumAdapters，并记录收到的参数。 */
struct fake_enum {
   NTSTATUS sizing_nt;
   ULONG sizing_count;
   NTSTATUS fill_nt;
   ULONG fill_count;
   /* 记录 */
   unsigned calls;
   bool sizing_had_null_array;
   ULONG fill_seen_count;
   bool fill_had_array;
   ULONGLONG filter_value;
};

static struct fake_enum fake3, fake2;
static unsigned fails;

/* 来宾两条本驱动适配器与第三条的 LUID 低 32 位（第三条按设想值） */
static const ULONG board_luids[] = { 0x1E677u, 0x1E81Eu, 0x1E900u };

static NTSTATUS
fake_call(struct fake_enum *f, ULONG *num, D3DKMT_ADAPTERINFO *array)
{
   f->calls++;
   if (array == NULL) {
      f->sizing_had_null_array = true;
      *num = f->sizing_count;
      return f->sizing_nt;
   }
   f->fill_had_array = true;
   f->fill_seen_count = *num;
   if (f->fill_nt == NT_OK) {
      ULONG n = f->fill_count < *num ? f->fill_count : *num;

      for (ULONG i = 0; i < n; i++) {
         array[i].hAdapter = 0x40000180u + i;
         array[i].AdapterLuid.LowPart = board_luids[i % 3];
      }
   }
   *num = f->fill_count;
   return f->fill_nt;
}

static NTSTATUS PAN_WDDM_XPORT_ENUM_CALL
fake_enum3(D3DKMT_ENUMADAPTERS3 *args)
{
   fake3.filter_value = args->Filter.Value;
   return fake_call(&fake3, &args->NumAdapters, args->pAdapters);
}

static NTSTATUS PAN_WDDM_XPORT_ENUM_CALL
fake_enum2(const D3DKMT_ENUMADAPTERS2 *args)
{
   /* SDK 原型带 CONST，但系统入口按 pAdapters 写数组并回填 NumAdapters；
    * 假实现照做 */
   D3DKMT_ENUMADAPTERS2 *rw = (D3DKMT_ENUMADAPTERS2 *)args;

   return fake_call(&fake2, &rw->NumAdapters, rw->pAdapters);
}

static void
fake_set(struct fake_enum *f, NTSTATUS sizing_nt, ULONG sizing_count,
         NTSTATUS fill_nt, ULONG fill_count)
{
   memset(f, 0, sizeof(*f));
   f->sizing_nt = sizing_nt;
   f->sizing_count = sizing_count;
   f->fill_nt = fill_nt;
   f->fill_count = fill_count;
}

static void
check_u(const char *name, const char *what, unsigned got, unsigned want)
{
   if (got != want) {
      printf("FAIL %s: %s = %u, want %u\n", name, what, got, want);
      fails++;
   }
}

/* 运行一次枚举并核对返回值、个数与出参；返回的数组在这里释放。 */
static void
run(const char *name, bool with_enum3, int want_ret, ULONG want_count)
{
   D3DKMT_ADAPTERINFO *adapters = (D3DKMT_ADAPTERINFO *)(uintptr_t)1;
   ULONG count = 99;
   int ret = pan_wddm_xport_enum_adapters("test",
                                          with_enum3 ? fake_enum3 : NULL,
                                          fake_enum2, &adapters, &count);

   check_u(name, "ret", (unsigned)ret, (unsigned)want_ret);
   check_u(name, "count", count, want_count);
   if (want_ret != 0) {
      check_u(name, "adapters is NULL", adapters == NULL, 1);
   } else {
      check_u(name, "adapters non-NULL", adapters != NULL, 1);
      if (adapters != NULL && count > 0)
         check_u(name, "first LUID", adapters[0].AdapterLuid.LowPart,
                 board_luids[0]);
   }
   if (ret == 0)
      free(adapters);
   printf("ran %s: ret=%d count=%u\n", name, ret, (unsigned)count);
}

static unsigned
reason(enum enum_reason r)
{
   return enum_reason_logs[r];
}

int
main(void)
{
   /* 1. EnumAdapters3 不存在：宿主第一段 3、第二段 2 */
   fake_set(&fake2, NT_OK, 3, NT_OK, 2);
   run("enum3 NULL, host 3 -> 2", false, 0, 2);
   check_u("enum3 NULL", "enum2 calls", fake2.calls, 2);
   check_u("enum3 NULL", "sizing array NULL", fake2.sizing_had_null_array, 1);
   check_u("enum3 NULL", "fill saw count", fake2.fill_seen_count, 3);

   /* 2. EnumAdapters3 两段都成功：来宾第一段 4、第二段 3，不调 EnumAdapters2 */
   fake_set(&fake3, NT_OK, 4, NT_OK, 3);
   fake_set(&fake2, NT_OK, 3, NT_OK, 2);
   run("enum3 ok, guest 4 -> 3", true, 0, 3);
   check_u("enum3 ok", "enum3 calls", fake3.calls, 2);
   check_u("enum3 ok", "enum2 calls", fake2.calls, 0);
   check_u("enum3 ok", "filter compute|display",
           (unsigned)fake3.filter_value, 3);
   check_u("enum3 ok", "sizing array NULL", fake3.sizing_had_null_array, 1);
   check_u("enum3 ok", "fill saw count", fake3.fill_seen_count, 4);

   /* 3. 第一段回 STATUS_BUFFER_TOO_SMALL 与 STATUS_BUFFER_OVERFLOW 正常分配 */
   fake_set(&fake3, NT_TOO_SMALL, 3, NT_OK, 3);
   run("enum3 sizing BUFFER_TOO_SMALL", true, 0, 3);
   fake_set(&fake3, NT_OVERFLOW, 3, NT_OK, 3);
   run("enum3 sizing BUFFER_OVERFLOW", true, 0, 3);
   check_u("enum3 sizing accepted", "E3 reasons",
           reason(ENUM_REASON_E3_SIZING) + reason(ENUM_REASON_E3_FILL), 0);

   /* 4. EnumAdapters3 失败的三种情况都改用 EnumAdapters2 */
   fake_set(&fake3, NT_UNSUCCESSFUL, 0, NT_OK, 0);
   fake_set(&fake2, NT_OK, 3, NT_OK, 2);
   run("enum3 sizing fails -> enum2", true, 0, 2);
   check_u("enum3 sizing fails", "enum3 calls", fake3.calls, 1);
   check_u("enum3 sizing fails", "enum2 calls", fake2.calls, 2);
   check_u("enum3 sizing fails", "E3 sizing reason",
           reason(ENUM_REASON_E3_SIZING), 1);

   fake_set(&fake3, NT_OK, 0, NT_OK, 0);
   fake_set(&fake2, NT_OK, 3, NT_OK, 2);
   run("enum3 no adapters -> enum2", true, 0, 2);
   check_u("enum3 no adapters", "E3 sizing reason",
           reason(ENUM_REASON_E3_SIZING), 2);

   fake_set(&fake3, NT_OK, 4, NT_UNSUCCESSFUL, 0);
   fake_set(&fake2, NT_OK, 3, NT_OK, 2);
   run("enum3 fill fails -> enum2", true, 0, 2);
   check_u("enum3 fill fails", "enum3 calls", fake3.calls, 2);
   check_u("enum3 fill fails", "enum2 calls", fake2.calls, 2);
   check_u("enum3 fill fails", "E3 fill reason",
           reason(ENUM_REASON_E3_FILL), 1);

   /* 5. 两段之间个数变化 */
   fake_set(&fake2, NT_OK, 3, NT_OK, 1);
   run("count shrinks 3 -> 1", false, 0, 1);
   fake_set(&fake2, NT_OK, 2, NT_TOO_SMALL, 3);
   run("count grows 2 -> 3", false, -1, 0);
   check_u("count grows", "E2 fill reason", reason(ENUM_REASON_E2_FILL), 1);

   /* 6. EnumAdapters2 失败：返回 -1，同一原因第二次只计数 */
   fake_set(&fake2, NT_UNSUCCESSFUL, 0, NT_OK, 0);
   run("enum2 sizing fails", false, -1, 0);
   check_u("enum2 sizing fails", "enum2 calls", fake2.calls, 1);
   check_u("enum2 sizing fails", "E2 sizing reason",
           reason(ENUM_REASON_E2_SIZING), 1);
   fake_set(&fake2, NT_UNSUCCESSFUL, 0, NT_OK, 0);
   run("enum2 sizing fails again", false, -1, 0);
   check_u("enum2 sizing fails again", "E2 sizing reason",
           reason(ENUM_REASON_E2_SIZING), 2);

   fake_set(&fake2, NT_OK, 0, NT_OK, 0);
   run("enum2 no adapters", false, -1, 0);
   check_u("enum2 no adapters", "E2 sizing reason",
           reason(ENUM_REASON_E2_SIZING), 3);

   fake_set(&fake3, NT_UNSUCCESSFUL, 0, NT_OK, 0);
   fake_set(&fake2, NT_OK, 3, NT_UNSUCCESSFUL, 0);
   run("both fail, enum2 fill fails", true, -1, 0);
   check_u("both fail", "E2 fill reason", reason(ENUM_REASON_E2_FILL), 2);
   check_u("both fail", "E3 sizing reason", reason(ENUM_REASON_E3_SIZING), 3);
   check_u("both fail", "alloc reason", reason(ENUM_REASON_ALLOC), 0);

   printf("pan_wddm_xport_enum_test: %u check(s) failed\n", fails);
   printf("RESULT %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
