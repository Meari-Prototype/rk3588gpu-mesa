/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9HeapCheck_test.cpp --
 *   RK_UMD_HEAPCHECK=1 的 D3D9 堆校验：入口已损坏、出口损坏（写坏堆的就是
 *   这次调用）、正常调用不误报、开关关时不校验、失败只写一次，以及填表点
 *   在开关打开时给每个非保留成员装上包装。
 *   同一张函数表上的失败码包装（D3D9DdiResult.h）也在这里测：成功码不报、
 *   失败码按第 1、2、4、8……次报并原样返回，填表后真实入口返回失败码时
 *   报出入口名（堆校验开与关两种填法）。
 *
 *   越界写用私有堆（HeapCreate）真做一次前向越界写：在 64 字节块的末尾之后
 *   写一个字节，落进下一个块的块头。x64 的块头 16 字节、x86 的 8 字节，按
 *   指针宽取块头最后一字节（HeapValidate 对这个字段报 FALSE 且不会在遍历块
 *   头时走飞，电脑实测）。写坏的私有堆不释放，进程结束时也不再访问它。
 *
 *   构建：src/gallium/frontends/d3d10umd/meson.build，只在 with_tests 与
 *   with_gallium_panfrost 打开时注册（与同目录其它单测同一条件）。运行时
 *   只在本机 x64 档运行。
 * 文档：D9-DEV-CREAT
 */

#include "D3D9Private.h"
#include "D3D9DdiResult.h"
#include "D3D9HeapCheck.h"

#include <stdio.h>
#include <string.h>

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

static char g_line[1024];
static int g_reports;
static int g_aborts;
static int g_impl_calls;
static HANDLE g_corrupt_heap;

static void
ReportHook(const char *line, void *user)
{
   (void)user;
   ++g_reports;
   strncpy(g_line, line, sizeof g_line - 1);
   g_line[sizeof g_line - 1] = '\0';
}

static void
AbortHook(void *user)
{
   (void)user;
   ++g_aborts;
}

static HANDLE
NewPrivateHeap(void)
{
   HANDLE heap = HeapCreate(0, 64 * 1024, 0);
   if (!heap)
      fprintf(stderr, "FAIL HeapCreate: %lu\n", (unsigned long)GetLastError());
   return heap;
}

/* 在 64 字节块的末尾之后写一个字节（前向越界写），返回 HeapValidate 是否
 * 报了损坏。块头长度按指针宽取（x64 16 字节、x86 8 字节）。 */
static bool
CorruptPastBlock(HANDLE heap)
{
   unsigned char *block = (unsigned char *)HeapAlloc(heap, 0, 64);
   unsigned char *next = (unsigned char *)HeapAlloc(heap, 0, 64);
   const unsigned header = 2u * (unsigned)sizeof(void *);

   if (!block || !next)
      return false;

   block[64 + header - 2] = 0xA5;
   return HeapValidate(heap, 0, NULL) == FALSE;
}

static HRESULT APIENTRY
GoodDdi(HANDLE hDevice, void *arg)
{
   (void)hDevice;
   (void)arg;
   ++g_impl_calls;
   return S_OK;
}

static HRESULT APIENTRY
CorruptingDdi(HANDLE hDevice, void *arg)
{
   (void)hDevice;
   (void)arg;
   ++g_impl_calls;
   CorruptPastBlock(g_corrupt_heap);
   return S_OK;
}

/* DDI 名字取设备函数表里的真实成员名。 */
static const char DdiNameGood[] = "SetRenderState";
static const char DdiNameCorrupt[] = "DrawIndexedPrimitive";
static const char DdiNameScripted[] = "Lock";

/* 失败码包装的被测实现：按 g_next_hr 返回，调用次数计入 g_impl_calls。 */
static HRESULT g_next_hr;

static HRESULT APIENTRY
ScriptedDdi(HANDLE hDevice, void *arg)
{
   (void)hDevice;
   (void)arg;
   ++g_impl_calls;
   return g_next_hr;
}

/* 失败码包装的报告钩子：记次数与最后一次的入口名、返回码、序号。 */
static int g_result_reports;
static char g_result_ddi[64];
static HRESULT g_result_hr;
static unsigned g_result_count;

static void
ResultHook(const char *ddi, HRESULT hr, unsigned count)
{
   ++g_result_reports;
   strncpy(g_result_ddi, ddi, sizeof g_result_ddi - 1);
   g_result_ddi[sizeof g_result_ddi - 1] = '\0';
   g_result_hr = hr;
   g_result_count = count;
}

static void
ResetResultCase(void)
{
   d3d10umd_d9result::Reporter() = ResultHook;
   g_result_reports = 0;
   g_result_ddi[0] = '\0';
   g_result_hr = S_OK;
   g_result_count = 0;
   g_impl_calls = 0;
}

static void
ResetCase(bool enabled, HANDLE heap)
{
   d3d10umd_d9heap::ResetForTest();
   d3d10umd_d9heap::SetEnabledForTest(enabled);
   d3d10umd_d9heap::SetHeapForTest(heap);
   d3d10umd_d9heap::SetTestHooks(ReportHook, AbortHook, NULL);
   g_line[0] = '\0';
   g_reports = 0;
   g_aborts = 0;
   g_impl_calls = 0;
}

int
main(void)
{
   typedef decltype(&GoodDdi) GoodFn;
   typedef decltype(&CorruptingDdi) CorruptFn;
   GoodFn good =
      d3d10umd_d9heap::Wrapped<DdiNameGood, GoodFn, &GoodDdi>();
   CorruptFn corrupt =
      d3d10umd_d9heap::Wrapped<DdiNameCorrupt, CorruptFn, &CorruptingDdi>();

   /* 1. 正常调用不误报：三次调用 = 六次校验（入口、出口各一次）。 */
   {
      HANDLE heap = NewPrivateHeap();
      ResetCase(true, heap);
      for (unsigned i = 0; i < 3; ++i)
         good((HANDLE)(uintptr_t)1, NULL);
      CHECK(g_reports == 0);
      CHECK(g_aborts == 0);
      CHECK(g_impl_calls == 3);
      CHECK(d3d10umd_d9heap::ChecksDone() == 6);
      if (heap)
         CHECK(HeapValidate(heap, 0, NULL) != FALSE);
   }

   /* 2. 出口损坏：第一次调用正常通过；第二次的实现里越界写一次，本次调用
    *    的出口检查报出这次调用（DDI 名、序号、阶段）与上一次通过的调用。 */
   {
      HANDLE heap = NewPrivateHeap();
      ResetCase(true, heap);
      g_corrupt_heap = heap;
      good((HANDLE)(uintptr_t)1, NULL);
      corrupt((HANDLE)(uintptr_t)1, NULL);
      CHECK(g_reports == 1);
      CHECK(g_aborts == 1);
      CHECK(g_impl_calls == 2);
      CHECK(d3d10umd_d9heap::ChecksDone() == 4);
      CHECK(strstr(g_line, "ddi=DrawIndexedPrimitive") != NULL);
      CHECK(strstr(g_line, "call#2") != NULL);
      CHECK(strstr(g_line, "(exit)") != NULL);
      CHECK(strstr(g_line, "last passed ddi=DrawIndexedPrimitive call#2 (entry)") != NULL);

      /* 第一次失败之后不再重复写、也不再重复 abort。 */
      corrupt((HANDLE)(uintptr_t)1, NULL);
      CHECK(g_reports == 1);
      CHECK(g_aborts == 1);
      CHECK(g_impl_calls == 2);
      CHECK(d3d10umd_d9heap::ChecksDone() == 5);
   }

   /* 3. 入口即已损坏：外部的越界写在两次调用之间，下一次调用的入口检查报出
    *    这次调用，且实现没有被调用。 */
   {
      HANDLE heap = NewPrivateHeap();
      ResetCase(true, heap);
      good((HANDLE)(uintptr_t)1, NULL);
      CHECK(CorruptPastBlock(heap));
      g_reports = 0;
      g_aborts = 0;
      g_impl_calls = 0;
      good((HANDLE)(uintptr_t)1, NULL);
      CHECK(g_reports == 1);
      CHECK(g_aborts == 1);
      CHECK(g_impl_calls == 0);
      CHECK(d3d10umd_d9heap::ChecksDone() == 3);
      CHECK(strstr(g_line, "ddi=SetRenderState") != NULL);
      CHECK(strstr(g_line, "call#2") != NULL);
      CHECK(strstr(g_line, "(entry)") != NULL);
      CHECK(strstr(g_line, "last passed ddi=SetRenderState call#1 (exit)") != NULL);
   }

   /* 4. 开关关时不校验：堆已经损坏也照样调实现，没有校验次数、没有报告。 */
   {
      HANDLE heap = NewPrivateHeap();
      ResetCase(false, heap);
      CHECK(CorruptPastBlock(heap));
      g_reports = 0;
      g_aborts = 0;
      g_impl_calls = 0;
      good((HANDLE)(uintptr_t)1, NULL);
      CHECK(g_reports == 0);
      CHECK(g_aborts == 0);
      CHECK(g_impl_calls == 1);
      CHECK(d3d10umd_d9heap::ChecksDone() == 0);
   }

   /* 5. 开关读法：只认 RK_UMD_HEAPCHECK=1，读一次后固定。 */
   {
      d3d10umd_d9heap::ResetForTest();
      SetEnvironmentVariableA("RK_UMD_HEAPCHECK", "1");
      d3d10umd_d9heap::InitFromEnv();
      CHECK(d3d10umd_d9heap::Enabled());

      d3d10umd_d9heap::ResetForTest();
      SetEnvironmentVariableA("RK_UMD_HEAPCHECK", "0");
      d3d10umd_d9heap::InitFromEnv();
      CHECK(!d3d10umd_d9heap::Enabled());

      d3d10umd_d9heap::ResetForTest();
      SetEnvironmentVariableA("RK_UMD_HEAPCHECK", NULL);
      d3d10umd_d9heap::InitFromEnv();
      CHECK(!d3d10umd_d9heap::Enabled());
   }

   /* 6. 填表覆盖：开关打开时设备函数表每个非保留成员都装包装（140 项里
    *    pfnReserved1 是保留槽，不装）；关着时装原函数、包装数为 0。 */
   {
      d3d10umd_d9heap::ResetForTest();
      d3d10umd_d9heap::SetEnabledForTest(true);
      D3DDDI_DEVICEFUNCS funcs;
      d3d10umd_d9heap::ResetThunkInstalled();
      D3D9FillDeviceFuncs(&funcs, 0x4002);
      CHECK(d3d10umd_d9heap::InstalledThunks() ==
            d3d10umd_d9funcs::FUNC_COUNT - 1);
      CHECK(funcs.pfnReserved1 == NULL);
      CHECK(funcs.pfnSetRenderState != NULL);
      CHECK(funcs.pfnVolBlt == NULL);   /* WDDM1_3 档旧入口留空 */

      d3d10umd_d9heap::SetEnabledForTest(false);
      d3d10umd_d9heap::ResetThunkInstalled();
      D3D9FillDeviceFuncs(&funcs, 0x4002);
      CHECK(d3d10umd_d9heap::InstalledThunks() == 0);
      CHECK(funcs.pfnSetRenderState != NULL);
   }

   /* 7. 失败码包装：成功码（S_OK、S_FALSE）不报；失败码原样返回，第 1、2、4
    *    次报、第 3、5 次只计数；没有钩子时只计数。 */
   {
      typedef decltype(&ScriptedDdi) ScriptedFn;
      ScriptedFn scripted =
         d3d10umd_d9result::Wrapped<DdiNameScripted, ScriptedFn, &ScriptedDdi>();
      ResetResultCase();
      g_next_hr = S_OK;
      CHECK(scripted((HANDLE)(uintptr_t)1, NULL) == S_OK);
      g_next_hr = S_FALSE;
      CHECK(scripted((HANDLE)(uintptr_t)1, NULL) == S_FALSE);
      CHECK(g_result_reports == 0);

      g_next_hr = E_INVALIDARG;
      for (unsigned i = 0; i < 5; ++i)
         CHECK(scripted((HANDLE)(uintptr_t)1, NULL) == E_INVALIDARG);
      CHECK(g_impl_calls == 7);
      CHECK(g_result_reports == 3);
      CHECK(g_result_count == 4);
      CHECK(g_result_hr == E_INVALIDARG);
      CHECK(strcmp(g_result_ddi, "Lock") == 0);

      d3d10umd_d9result::Reporter() = nullptr;
      g_result_reports = 0;
      CHECK(scripted((HANDLE)(uintptr_t)1, NULL) == E_INVALIDARG);
      CHECK(g_result_reports == 0);

      CHECK(d3d10umd_d9result::ShouldReport(1));
      CHECK(d3d10umd_d9result::ShouldReport(8));
      CHECK(!d3d10umd_d9result::ShouldReport(0));
      CHECK(!d3d10umd_d9result::ShouldReport(6));
   }

   /* 8. 填表后的真实入口：SetRenderState 的参数核对返回 E_INVALIDARG，改前
    *    这条路径不写原因。入参取开发板 TrackMania 逐调用日志里的一笔
    *    （state=7 value=0x00000001，即 ZENABLE = TRUE），设备句柄给空，走
    *    入口第一步的核对。堆校验关着时只装失败码包装；开着时失败码包装套在
    *    堆校验包装外面，两者都生效（一次调用两次堆校验、一次报告）。 */
   {
      D3DDDIARG_RENDERSTATE rs;
      rs.State = (D3DDDIRENDERSTATETYPE)7;
      rs.Value = 0x00000001;
      D3DDDI_DEVICEFUNCS funcs;

      d3d10umd_d9heap::ResetForTest();
      d3d10umd_d9heap::SetEnabledForTest(false);
      ResetResultCase();
      D3D9FillDeviceFuncs(&funcs, 0x4002);
      CHECK(d3d10umd_d9result::Reporter() == ResultHook);   /* 已装的钩子不被覆盖 */
      CHECK(funcs.pfnSetRenderState(NULL, &rs) == E_INVALIDARG);
      CHECK(g_result_reports == 1);
      CHECK(strcmp(g_result_ddi, "SetRenderState") == 0);
      CHECK(g_result_hr == E_INVALIDARG);
      CHECK(g_result_count == 1);
      CHECK(d3d10umd_d9heap::ChecksDone() == 0);

      d3d10umd_d9heap::ResetForTest();
      d3d10umd_d9heap::SetEnabledForTest(true);
      d3d10umd_d9heap::SetTestHooks(ReportHook, AbortHook, NULL);
      g_reports = 0;
      g_aborts = 0;
      ResetResultCase();
      D3D9FillDeviceFuncs(&funcs, 0x4002);
      CHECK(funcs.pfnSetRenderState(NULL, &rs) == E_INVALIDARG);
      CHECK(d3d10umd_d9heap::ChecksDone() == 2);
      CHECK(g_reports == 0);
      CHECK(g_aborts == 0);
      CHECK(g_result_reports == 1);
      CHECK(strcmp(g_result_ddi, "SetRenderState") == 0);
      CHECK(g_result_count == 1);
   }

   d3d10umd_d9result::Reporter() = nullptr;
   d3d10umd_d9heap::ResetForTest();

   if (g_failures) {
      fprintf(stderr, "D3D9HeapCheck_test: %d failure(s)\n", g_failures);
      return 1;
   }
   puts("D3D9HeapCheck_test: ok");
   return 0;
}
