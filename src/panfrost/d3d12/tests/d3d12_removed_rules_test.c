/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备移除判定纯函数的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_removed_rules.h（header-only，不链接驱动源文件）。用例与模块
 * 文档 docs/d3d12/integration/device-removed/platform.md 逐条对应：
 *   1. D3DDDIERR_DEVICEREMOVED 判真，名字与其宏名相同。
 *   2. 四个 DXGI 移除码判真，名字依次为四个宏名。
 *   3. 非移除码判假：S_OK、E_OUTOFMEMORY、E_FAIL、E_INVALIDARG、
 *      DXGI_ERROR_WAIT_TIMEOUT、DXGI_ERROR_NOT_CURRENTLY_AVAILABLE；名字为 NULL。
 *   4. 两个易错值判假：facility 截成 11 位的 0x80760870、NTSTATUS 当 HRESULT 传入的
 *      0xC00002B6。
 *   5. 后端提交成功：折算回 S_OK 且不置位。
 *   6. 后端提交内存不足：折算回 E_OUTOFMEMORY 且不置位。
 *   7. 其余提交失败（E_FAIL、DXGI_ERROR_DEVICE_REMOVED、DXGI_ERROR_WAIT_TIMEOUT、
 *      D3DDDIERR_DEVICEREMOVED）：折算回 D3DDDIERR_DEVICEREMOVED 且置位。
 *   8. 拆队列的结果：DXGI_ERROR_DEVICE_REMOVED 与 DXGI_ERROR_WAIT_TIMEOUT 置位，
 *      成功、E_FAIL、E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED 不置位。
 *   9. 认领：同一个变量单线程连调 4 次，只有第一次回真。
 *   10. 认领：两个线程各对同一个变量调 10000 次，得真的次数之和为 1。
 *
 * 输入说明：限制：开发板尚无 D3D12 的移除返回码（docs/d3d12/backend/transport/platform.md
 * 的"已确认与未确认"最后一行），用例按五个码的原值与"未定"一侧的取值逐个输入。
 * 各码的十六进制原值由 SDK 的 shared/winerror.h 与 WDK 的 um/d3dumddi.h 的标识符推出。
 * 文档：D12-INTG-RMVD
 */

#include "d3d12_removed_rules.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 本头文件的判定依赖于头文件里这几个宏的原值。数值不对时先在这里失败。 */
_Static_assert((unsigned long)D3DDDIERR_DEVICEREMOVED == 0x88760870UL,
               "D3DDDIERR_DEVICEREMOVED is 0x88760870");
_Static_assert((unsigned long)DXGI_ERROR_DEVICE_REMOVED == 0x887A0005UL,
               "DXGI_ERROR_DEVICE_REMOVED is 0x887A0005");
_Static_assert((unsigned long)DXGI_ERROR_DEVICE_HUNG == 0x887A0006UL,
               "DXGI_ERROR_DEVICE_HUNG is 0x887A0006");
_Static_assert((unsigned long)DXGI_ERROR_DEVICE_RESET == 0x887A0007UL,
               "DXGI_ERROR_DEVICE_RESET is 0x887A0007");
_Static_assert((unsigned long)DXGI_ERROR_DRIVER_INTERNAL_ERROR == 0x887A0020UL,
               "DXGI_ERROR_DRIVER_INTERNAL_ERROR is 0x887A0020");
_Static_assert((unsigned long)DXGI_ERROR_NOT_CURRENTLY_AVAILABLE == 0x887A0022UL,
               "DXGI_ERROR_NOT_CURRENTLY_AVAILABLE is 0x887A0022");
_Static_assert((unsigned long)DXGI_ERROR_WAIT_TIMEOUT == 0x887A0027UL,
               "DXGI_ERROR_WAIT_TIMEOUT is 0x887A0027");
_Static_assert((unsigned long)E_OUTOFMEMORY == 0x8007000EUL,
               "E_OUTOFMEMORY is 0x8007000E");
_Static_assert((unsigned long)E_FAIL == 0x80004005UL, "E_FAIL is 0x80004005");
_Static_assert((unsigned long)E_INVALIDARG == 0x80070057UL,
               "E_INVALIDARG is 0x80070057");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 组 1：D3DDDIERR_DEVICEREMOVED 判真，名字是它的宏名。 */
static void
case_d3dddi_removed(void)
{
   CHECK(d3d12_removed_hr_means_removed(D3DDDIERR_DEVICEREMOVED));
   CHECK(d3d12_removed_hr_means_removed((HRESULT)0x88760870UL));

   const char *name = d3d12_removed_hr_name(D3DDDIERR_DEVICEREMOVED);

   CHECK(name != NULL && strcmp(name, "D3DDDIERR_DEVICEREMOVED") == 0);
}

/* 组 2：四个 DXGI 移除码判真，名字依次为四个宏名。 */
static void
case_dxgi_removed(void)
{
   static const struct {
      HRESULT hr;
      const char *name;
   } removed[] = {
      { (HRESULT)0x887A0005UL, "DXGI_ERROR_DEVICE_REMOVED" },
      { (HRESULT)0x887A0006UL, "DXGI_ERROR_DEVICE_HUNG" },
      { (HRESULT)0x887A0007UL, "DXGI_ERROR_DEVICE_RESET" },
      { (HRESULT)0x887A0020UL, "DXGI_ERROR_DRIVER_INTERNAL_ERROR" },
   };
   unsigned i;

   for (i = 0; i < sizeof(removed) / sizeof(removed[0]); i++) {
      const char *name;

      CHECK(d3d12_removed_hr_means_removed(removed[i].hr));
      name = d3d12_removed_hr_name(removed[i].hr);
      CHECK(name != NULL && strcmp(name, removed[i].name) == 0);
   }

   /* 开发板实测的移除原因是 0x887A0006（D3D10 用户态驱动读到的
    * GetDeviceRemovedReason），与第二个用例同一个值。 */
   CHECK(d3d12_removed_hr_means_removed((HRESULT)0x887A0006UL));
}

/* 组 3：非移除码判假，名字为 NULL。 */
static void
case_not_removed(void)
{
   static const HRESULT not_removed[] = {
      S_OK,
      E_OUTOFMEMORY,
      E_FAIL,
      E_INVALIDARG,
      (HRESULT)0x887A0027UL,   /* DXGI_ERROR_WAIT_TIMEOUT */
      (HRESULT)0x887A0022UL,   /* DXGI_ERROR_NOT_CURRENTLY_AVAILABLE */
      (HRESULT)0x887A0004UL,   /* DXGI_ERROR_UNSUPPORTED */
   };
   unsigned i;

   for (i = 0; i < sizeof(not_removed) / sizeof(not_removed[0]); i++) {
      CHECK(!d3d12_removed_hr_means_removed(not_removed[i]));
      CHECK(d3d12_removed_hr_name(not_removed[i]) == NULL);
   }

   CHECK(d3d12_removed_hr_name(E_PENDING) == NULL);
}

/* 组 4：两个易错值判假。facility 截成 11 位得出 0x80760870；0xC00002B6 是
 * NTSTATUS，不是 HRESULT。 */
static void
case_wrong_values(void)
{
   CHECK(!d3d12_removed_hr_means_removed((HRESULT)0x80760870UL));
   CHECK(d3d12_removed_hr_name((HRESULT)0x80760870UL) == NULL);

   CHECK(!d3d12_removed_hr_means_removed((HRESULT)0xC00002B6UL));
   CHECK(d3d12_removed_hr_name((HRESULT)0xC00002B6UL) == NULL);
}

/* 组 5：后端提交成功，折算回 S_OK 且不置位。 */
static void
case_submit_ok(void)
{
   bool mark = true;
   HRESULT reported = d3d12_removed_submit_report(S_OK, &mark);

   CHECK(reported == S_OK);
   CHECK(mark == false);
}

/* 组 6：后端提交内存不足，折算回 E_OUTOFMEMORY 且不置位。 */
static void
case_submit_out_of_memory(void)
{
   bool mark = true;
   HRESULT reported = d3d12_removed_submit_report(E_OUTOFMEMORY, &mark);

   CHECK(reported == E_OUTOFMEMORY);
   CHECK((unsigned long)reported == 0x8007000EUL);
   CHECK(mark == false);
}

/* 组 7：其余提交失败，折算回 D3DDDIERR_DEVICEREMOVED 且置位。 */
static void
case_submit_failed(void)
{
   static const HRESULT failures[] = {
      (HRESULT)0x80004005UL,   /* E_FAIL */
      (HRESULT)0x887A0005UL,   /* DXGI_ERROR_DEVICE_REMOVED */
      (HRESULT)0x887A0027UL,   /* DXGI_ERROR_WAIT_TIMEOUT */
      (HRESULT)0x88760870UL,   /* D3DDDIERR_DEVICEREMOVED */
   };
   unsigned i;

   for (i = 0; i < sizeof(failures) / sizeof(failures[0]); i++) {
      bool mark = false;
      HRESULT reported = d3d12_removed_submit_report(failures[i], &mark);

      CHECK((unsigned long)reported == 0x88760870UL);
      CHECK(mark == true);
   }

   /* 不取置位结果时也可以调用：只取要报的码。 */
   CHECK((unsigned long)d3d12_removed_submit_report(E_FAIL, NULL) ==
         0x88760870UL);
}

/* 组 8：拆队列的结果是否说明设备已移除。 */
static void
case_destroy(void)
{
   CHECK(!d3d12_removed_destroy_marks(S_OK));
   CHECK(!d3d12_removed_destroy_marks(E_FAIL));
   CHECK(!d3d12_removed_destroy_marks(E_OUTOFMEMORY));
   CHECK(d3d12_removed_destroy_marks((HRESULT)0x887A0005UL));
   CHECK(d3d12_removed_destroy_marks((HRESULT)0x887A0027UL));
   CHECK(!d3d12_removed_destroy_marks((HRESULT)0x88760870UL));
   /* 另外两个 DXGI 移除码不在这条判定的表里：拆队列的后端只回成功、
    * DXGI_ERROR_DEVICE_REMOVED 与 DXGI_ERROR_WAIT_TIMEOUT。 */
   CHECK(!d3d12_removed_destroy_marks((HRESULT)0x887A0006UL));
   CHECK(!d3d12_removed_destroy_marks((HRESULT)0x887A0007UL));
   CHECK(!d3d12_removed_destroy_marks((HRESULT)0x887A0022UL));
}

/* 组 9：认领：同一个变量单线程连调 4 次，只有第一次回真，变量为 1。 */
static void
case_claim_serial(void)
{
   volatile LONG flag = 0;

   CHECK(d3d12_removed_claim(&flag));
   CHECK(!d3d12_removed_claim(&flag));
   CHECK(!d3d12_removed_claim(&flag));
   CHECK(!d3d12_removed_claim(&flag));
   CHECK(flag == 1);

   /* 变量已经置过时不再认领；标志为空时回假。 */
   CHECK(!d3d12_removed_claim(&flag));
   CHECK(!d3d12_removed_claim(NULL));
}

/* 组 10：认领：两个线程各对同一个变量调 10000 次，得真的次数之和为 1。 */
struct claim_thread {
   volatile LONG *flag;
   LONG true_count;
};

static DWORD WINAPI
claim_thread_main(void *param)
{
   struct claim_thread *thread = (struct claim_thread *)param;
   int i;

   for (i = 0; i < 10000; i++) {
      if (d3d12_removed_claim(thread->flag))
         InterlockedIncrement(&thread->true_count);
   }
   return 0;
}

static void
case_claim_threads(void)
{
   volatile LONG flag = 0;
   struct claim_thread threads[2];
   HANDLE handles[2];
   unsigned i;

   for (i = 0; i < 2; i++) {
      threads[i].flag = &flag;
      threads[i].true_count = 0;
      handles[i] = CreateThread(NULL, 0, claim_thread_main, &threads[i], 0,
                                NULL);
      CHECK(handles[i] != NULL);
   }
   for (i = 0; i < 2; i++) {
      if (handles[i] != NULL)
         CHECK(WaitForSingleObject(handles[i], 60000) == WAIT_OBJECT_0);
      if (handles[i] != NULL)
         CloseHandle(handles[i]);
   }

   CHECK(threads[0].true_count + threads[1].true_count == 1);
   CHECK(flag == 1);
}

int
main(void)
{
   case_d3dddi_removed();
   case_dxgi_removed();
   case_not_removed();
   case_wrong_values();
   case_submit_ok();
   case_submit_out_of_memory();
   case_submit_failed();
   case_destroy();
   case_claim_serial();
   case_claim_threads();

   printf("d3d12_removed_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
