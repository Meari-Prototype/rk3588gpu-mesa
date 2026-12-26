/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DeviceLock_test.cpp --
 *    DeviceLock.h 与生成的 DdiTable26.h 的 PC 单测：成员表的项数与分类、按表装
 *    加锁的转发、不加锁的入口与空槽保持原样、单线程标志或开关关时不装、锁可
 *    重入，两个线程各调 10000 次转发，以及 DXGI 表与视频表的装转发、提交类入口
 *    持锁调原实现并在放锁之后调一次分摊处理回调。
 *
 *    "单测要使用真实输入"：
 *    - 生成头的成员数与分类计数取 D3D10UMDDI.h 的 D3DWDDM2_6DDI_DEVICEFUNCS
 *      （178 项，EXCLUDE 33、LOCAL 32、CMDLIST 9、RECORD 92、DEVICE 12）；
 *      成员的加锁判定逐项用表里的真实成员名传入（不加锁的四类与几个加锁的入口）。
 *    - 单线程标志取 SDK 的 D3D11DDI_CREATEDEVICE_FLAG_SINGLETHREADED = 0x10
 *      [SDK: um/d3d10umddi.h]，打开与关闭两种取值各传入一遍。
 *    - 表与设备是假的：本文件不依赖 WDK 头、D3D 与 gallium，转发只按成员的声明
 *      类型推导，假成员用与真成员同名同签名的假类型（第一个参数是假句柄结构）。
 *      设备侧的锁、原表副本与"从第一个参数取设备"用假设备实现，与驱动一侧
 *      （DeviceLock.cpp 的 DriverDeviceAccess）同形。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 登记（仅 x64 host，原因同那里的
 *    d3d10umd_* 纯逻辑单测）。
 * 文档：D11-OPT-THRD
 */

#include <stdio.h>
#include <string.h>

#include <windows.h>

#include "DeviceLock.h"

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

/* ---- 生成头：成员数与分类 ---------------------------------------------------- */

/* 生成头的分类记号在这里落成枚举，兼核对每行只有三种参数。 */
enum EntryKind {
   KIND_EXCLUDE = 0,
   KIND_LOCAL,
   KIND_CMDLIST,
   KIND_RECORD,
   KIND_DEVICE,
};

struct Entry {
   const char *name;
   EntryKind kind;
};

static const Entry kEntries[] = {
#define ENTRY(Name, Pfn, Kind) { #Name, KIND_##Kind },
   D3D10UMD_DDI_TABLE26(ENTRY)
#undef ENTRY
};

static const Entry *
FindEntry(const char *name)
{
   for (unsigned i = 0; i < sizeof kEntries / sizeof kEntries[0]; ++i) {
      if (strcmp(kEntries[i].name, name) == 0)
         return &kEntries[i];
   }
   return NULL;
}

static void
test_table_counts(void)
/* 生成头里的项数与分类计数；每个成员名只出现一次。 */
{
   const unsigned count = sizeof kEntries / sizeof kEntries[0];
   unsigned kinds[5] = { 0, 0, 0, 0, 0 };

   CHECK(count == 178u);
   CHECK(count == D3D10UMD_DDI_TABLE26_MEMBERS);

   for (unsigned i = 0; i < count; ++i) {
      CHECK(kEntries[i].kind >= KIND_EXCLUDE && kEntries[i].kind <= KIND_DEVICE);
      ++kinds[kEntries[i].kind];
   }

   CHECK(kinds[KIND_EXCLUDE] == 33u);
   CHECK(kinds[KIND_LOCAL] == 32u);
   CHECK(kinds[KIND_CMDLIST] == 9u);
   CHECK(kinds[KIND_RECORD] == 92u);
   CHECK(kinds[KIND_DEVICE] == 12u);
   CHECK(kinds[KIND_EXCLUDE] + kinds[KIND_LOCAL] + kinds[KIND_CMDLIST] +
            kinds[KIND_RECORD] + kinds[KIND_DEVICE] == count);

   CHECK(D3D10UMD_DDI_TABLE26_EXCLUDE == 33u);
   CHECK(D3D10UMD_DDI_TABLE26_LOCAL == 32u);
   CHECK(D3D10UMD_DDI_TABLE26_CMDLIST == 9u);
   CHECK(D3D10UMD_DDI_TABLE26_RECORD == 92u);
   CHECK(D3D10UMD_DDI_TABLE26_DEVICE == 12u);

   /* 名字不重复（两个成员同名时按名字装着会漏掉一个）。 */
   for (unsigned i = 0; i < count; ++i)
      for (unsigned j = i + 1; j < count; ++j)
         CHECK(strcmp(kEntries[i].name, kEntries[j].name) != 0);

   /* 延迟上下文表的五类里，设备级 12 项来自"背景知识"的清单：逐项在表里。 */
   static const char *const device_level[] = {
      "pfnRelocateDeviceFuncs", "pfnGetMipPacking", "pfnGetResourceLayout",
      "pfnRetrieveShaderComment", "pfnAssignDebugBinary",
      "pfnSetHardwareProtection", "pfnSetHardwareProtectionState",
      "pfnAcquireResource", "pfnReleaseResource", "pfnSetShaderCacheSession",
      "pfnQueryScanoutCaps", "pfnPrepareScanoutTransformation",
   };
   CHECK(sizeof device_level / sizeof device_level[0] == 12u);
   for (unsigned i = 0; i < sizeof device_level / sizeof device_level[0]; ++i) {
      const Entry *e = FindEntry(device_level[i]);
      CHECK(e != NULL);
      if (e)
         CHECK(e->kind == KIND_DEVICE);
   }

   /* 不加锁的四类里，CalcPrivate 一类是前缀，其余三个按全名。 */
   CHECK(!d3d10umd_lock::LocksEntryByName("pfnCalcPrivateResourceSize"));
   CHECK(!d3d10umd_lock::LocksEntryByName("pfnCalcDeferredContextHandleSize"));
   CHECK(!d3d10umd_lock::LocksEntryByName("pfnCheckDeferredContextHandleSizes"));
   CHECK(!d3d10umd_lock::LocksEntryByName("pfnDestroyDevice"));
   /* 其余入口一律加锁：Check 里只有 CheckDeferredContextHandleSizes 不加锁。 */
   CHECK(d3d10umd_lock::LocksEntryByName("pfnCheckFormatSupport"));
   CHECK(d3d10umd_lock::LocksEntryByName("pfnDraw"));
   CHECK(d3d10umd_lock::LocksEntryByName("pfnFlush"));
   CHECK(d3d10umd_lock::LocksEntryByName("pfnCreateDeferredContext"));
   CHECK(d3d10umd_lock::LocksEntryByName("pfnCommandListExecute"));
   /* 传入的名字都在生成的表里：判定没有问题名。 */
   CHECK(FindEntry("pfnCalcPrivateResourceSize") != NULL);
   CHECK(FindEntry("pfnCalcDeferredContextHandleSize") != NULL);
   CHECK(FindEntry("pfnCheckDeferredContextHandleSizes") != NULL);
   CHECK(FindEntry("pfnDestroyDevice") != NULL);
   CHECK(FindEntry("pfnCheckFormatSupport") != NULL);
   CHECK(FindEntry("pfnDraw") != NULL);
   CHECK(FindEntry("pfnFlush") != NULL);
   CHECK(FindEntry("pfnCreateDeferredContext") != NULL);
   CHECK(FindEntry("pfnCommandListExecute") != NULL);
}

/* ---- 装不装的条件 ------------------------------------------------------------ */

static void
test_install_wanted(void)
/* 开关 × 单线程标志。单线程位的取值取 SDK 头。 */
{
   CHECK(d3d10umd_thread::CREATEDEVICE_FLAG_SINGLETHREADED == 0x10u);

   CHECK(d3d10umd_lock::InstallWanted(true, 0u));
   CHECK(!d3d10umd_lock::InstallWanted(true, 0x10u));
   CHECK(!d3d10umd_lock::InstallWanted(false, 0u));
   CHECK(!d3d10umd_lock::InstallWanted(false, 0x10u));

   /* Flags 的其余位不影响判定：0xCE 上的功能等级与单线程位同在一个字里。 */
   CHECK(d3d10umd_lock::InstallWanted(true, 0x2u));
   CHECK(d3d10umd_lock::InstallWanted(true, 0xCEu));
   CHECK(!d3d10umd_lock::InstallWanted(true, 0x2u | 0x10u));
   CHECK(!d3d10umd_lock::InstallWanted(true, 0xCEu | 0x10u));
}

/* ---- 假的表与假的设备 -------------------------------------------------------- */

struct FakeDevice;

/* 另一个线程取同一把锁：取到写 1，取不到写 0。用来判“实现在锁内”与“分摊回调
 * 在锁外”——CRITICAL_SECTION 能被持有它的线程重入，只能换一个线程试。 */
struct LockProbe {
   CRITICAL_SECTION *cs;
   HANDLE done;
   LONG acquired;
};

static DWORD WINAPI
LockProbeThread(void *param)
{
   LockProbe *probe = static_cast<LockProbe *>(param);

   if (TryEnterCriticalSection(probe->cs)) {
      InterlockedExchange(&probe->acquired, 1);
      LeaveCriticalSection(probe->cs);
   }
   SetEvent(probe->done);
   return 0;
}

static LONG
ProbeLock(CRITICAL_SECTION *cs)
{
   LockProbe probe = { cs, CreateEvent(NULL, FALSE, FALSE, NULL), 0 };
   HANDLE thread = NULL;

   if (probe.done != NULL)
      thread = CreateThread(NULL, 0, LockProbeThread, &probe, 0, NULL);
   if (thread != NULL) {
      WaitForSingleObject(probe.done, 5000);
      WaitForSingleObject(thread, INFINITE);
      CloseHandle(thread);
   }
   if (probe.done != NULL)
      CloseHandle(probe.done);
   return probe.acquired;
}

/* 假句柄：与 D3D10DDI_HDEVICE 同形（只有一个驱动私有区的指针）。 */
struct FakeHandle {
   FakeDevice *pDevice;
};

typedef void (APIENTRY *FakePfn)(FakeHandle, UINT);

/* 三个成员取生成的表里真实存在的名字：
 *   pfnDraw 加锁，装成功；
 *   pfnCalcPrivateSamplerSize 不加锁（CalcPrivate 一类），保持原样；
 *   pfnFlush 加锁，但表里留空，保持为空。 */
struct FakeFuncs {
   FakePfn pfnDraw;
   FakePfn pfnCalcPrivateSamplerSize;
   FakePfn pfnFlush;
};

struct FakeDevice {
   d3d10umd_lock::DeviceLock lock;
   alignas(16) unsigned char inner[sizeof(FakeFuncs)];
   unsigned calls;
   unsigned recursion_ok;
   /* 提交类入口与分摊回调的观测值（新用例用，旧用例不访问）。 */
   unsigned amortized_calls;
   unsigned flush_calls;
   LONG flush_under_lock;
   LONG amortized_lock_free;
   /* DXGI 与视频假表的观测值。 */
   unsigned present_calls;
   LONG present_under_lock;
   unsigned blt_calls;
   unsigned video_calls;
   LONG video_under_lock;
   unsigned calc_calls;
};

struct FakeAccess {
   typedef FakeDevice Dev;

   static FakeDevice *
   FromHandle(FakeHandle h)
   {
      return h.pDevice;
   }

   static d3d10umd_lock::DeviceLock *
   LockOf(FakeDevice *pDevice)
   {
      return &pDevice->lock;
   }

   template <class Funcs>
   static Funcs *
   InnerOf(FakeDevice *pDevice)
   {
      return reinterpret_cast<Funcs *>(pDevice->inner);
   }

   /* 提交类入口的转发在放锁之后调它：计数，并核对锁已被放开。 */
   static void
   CallAmortized(FakeDevice *pDevice)
   {
      ++pDevice->amortized_calls;
      pDevice->amortized_lock_free = ProbeLock(&pDevice->lock.cs);
   }
};

static unsigned g_last_value;

static void APIENTRY
FakeDraw(FakeHandle h, UINT value)
{
   ++h.pDevice->calls;
   g_last_value = value;
}

/* 换成这个之后，转发若仍会走到它，说明转发调的是原表副本而不是装之前的指针。 */
static void APIENTRY
FakeDrawReplaced(FakeHandle h, UINT value)
{
   h.pDevice->calls += 1000u;
   g_last_value = value;
}

static void APIENTRY
FakeCalcPrivate(FakeHandle h, UINT value)
{
   ++h.pDevice->calls;
   g_last_value = value;
}

static void
InitFake(FakeFuncs *table, FakeDevice *device)
{
   memset(device, 0, sizeof *device);
   device->lock.Init();

   table->pfnDraw = FakeDraw;
   table->pfnCalcPrivateSamplerSize = FakeCalcPrivate;
   table->pfnFlush = NULL;
}

static void
test_install(void)
/* 装转发之后：加锁的入口换成转发、不加锁的入口与空槽保持原样；转发调的是原表
 * 副本，参数原样交给实现。 */
{
   FakeFuncs table;
   FakeDevice device;
   InitFake(&table, &device);

   const FakePfn draw_before = table.pfnDraw;
   FakeFuncs table_before = table;

   CHECK((!d3d10umd_lock::InstallLockedTableIfWanted<FakeAccess, FakeFuncs>(
      &table, &device, false, 0u)));
   CHECK((!d3d10umd_lock::InstallLockedTableIfWanted<FakeAccess, FakeFuncs>(
      &table, &device, true, 0x10u)));

   /* 开关关与单线程标志两处都不装：表逐项与装之前相同（一个字节都不变）。 */
   CHECK(memcmp(&table_before, &table, sizeof table) == 0);
   CHECK(table.pfnDraw == draw_before);

   CHECK((d3d10umd_lock::InstallLockedTableIfWanted<FakeAccess, FakeFuncs>(
      &table, &device, true, 0u)));

   /* 原表副本里是装之前的实现。 */
   const FakeFuncs *inner = FakeAccess::InnerOf<FakeFuncs>(&device);
   CHECK(inner->pfnDraw == draw_before);
   CHECK(inner->pfnCalcPrivateSamplerSize == FakeCalcPrivate);
   CHECK(inner->pfnFlush == NULL);

   /* 加锁的入口换成转发；不加锁的入口与空槽不变。 */
   CHECK(table.pfnDraw != draw_before);
   CHECK(table.pfnCalcPrivateSamplerSize == FakeCalcPrivate);
   CHECK(table.pfnFlush == NULL);

   /* 经转发调用：取锁、调原表副本里的实现、参数原样。 */
   device.calls = 0;
   g_last_value = 0;
   table.pfnDraw(FakeHandle{ &device }, 7u);
   CHECK(device.calls == 1u);
   CHECK(g_last_value == 7u);

   /* 换掉原表副本里的实现：转发跟着它，不再看装之前的指针。 */
   FakeFuncs *inner_mut = FakeAccess::InnerOf<FakeFuncs>(&device);
   inner_mut->pfnDraw = FakeDrawReplaced;
   device.calls = 0;
   table.pfnDraw(FakeHandle{ &device }, 9u);
   CHECK(device.calls == 1000u);
   CHECK(g_last_value == 9u);

   /* 不加锁的入口直接是原实现：不被转发包住。 */
   device.calls = 0;
   table.pfnCalcPrivateSamplerSize(FakeHandle{ &device }, 11u);
   CHECK(device.calls == 1u);
   CHECK(g_last_value == 11u);

   device.lock.Fini();
}

/* ---- 锁可重入 ---------------------------------------------------------------- */

/* 在转发自己的实现里再取一次同一把锁（运行时回调进入驱动的情形）。锁不可重入
 * 时这里会停住，由测试的超时判失败。 */
static void APIENTRY
FakeDrawReentrant(FakeHandle h, UINT value)
{
   d3d10umd_lock::DeviceLockGuard outer(&h.pDevice->lock);
   d3d10umd_lock::DeviceLockGuard inner(&h.pDevice->lock);

   ++h.pDevice->recursion_ok;
   ++h.pDevice->calls;
   g_last_value = value;
}

static void
test_reentrant(void)
{
   FakeFuncs table;
   FakeDevice device;
   InitFake(&table, &device);

   CHECK((d3d10umd_lock::InstallLockedTableIfWanted<FakeAccess, FakeFuncs>(
      &table, &device, true, 0u)));

   FakeFuncs *inner = FakeAccess::InnerOf<FakeFuncs>(&device);
   inner->pfnDraw = FakeDrawReentrant;

   /* 守卫内再取一次。 */
   {
      d3d10umd_lock::DeviceLockGuard first(&device.lock);
      d3d10umd_lock::DeviceLockGuard second(&device.lock);
      CHECK(device.recursion_ok == 0u);
      ++device.recursion_ok;
   }
   CHECK(device.recursion_ok == 1u);

   /* 转发内再取一次（转发的那次取锁还没放）。 */
   device.recursion_ok = 0;
   device.calls = 0;
   table.pfnDraw(FakeHandle{ &device }, 13u);
   CHECK(device.recursion_ok == 1u);
   CHECK(device.calls == 1u);

   device.lock.Fini();
}

/* ---- 两个线程各调 10000 次转发 ------------------------------------------------ */

struct WorkerArg {
   FakeFuncs *table;
   FakeDevice *device;
   unsigned iterations;
};

static DWORD WINAPI
WorkerThread(void *param)
{
   WorkerArg *arg = static_cast<WorkerArg *>(param);

   for (unsigned i = 0; i < arg->iterations; ++i)
      arg->table->pfnDraw(FakeHandle{ arg->device }, i);

   return 0;
}

static void
test_two_threads(void)
/* 实现里对一个非原子的计数器加一；没有锁时两个线程的加法会丢，结果小于 20000。 */
{
   FakeFuncs table;
   FakeDevice device;
   InitFake(&table, &device);

   CHECK((d3d10umd_lock::InstallLockedTableIfWanted<FakeAccess, FakeFuncs>(
      &table, &device, true, 0u)));

   WorkerArg args[2] = {
      { &table, &device, 10000u },
      { &table, &device, 10000u },
   };
   HANDLE threads[2];

   threads[0] = CreateThread(NULL, 0, WorkerThread, &args[0], 0, NULL);
   threads[1] = CreateThread(NULL, 0, WorkerThread, &args[1], 0, NULL);
   CHECK(threads[0] != NULL);
   CHECK(threads[1] != NULL);

   if (threads[0] && threads[1])
      WaitForMultipleObjects(2, threads, TRUE, INFINITE);
   for (unsigned i = 0; i < 2; ++i) {
      if (threads[i])
         CloseHandle(threads[i]);
   }

   CHECK(device.calls == 20000u);

   device.lock.Fini();
}

/* ---- 提交类入口与分摊处理回调 ------------------------------------------------ */

static void
test_submit_names(void)
/* 按名字分出的两类：提交点是 Flush 与四个呈现入口，其余不是。名字取真实成员名。 */
{
   CHECK(d3d10umd_lock::SubmitEntryName("pfnFlush"));
   CHECK(!d3d10umd_lock::SubmitEntryName("pfnDraw"));
   CHECK(!d3d10umd_lock::SubmitEntryName("pfnBlt"));

   CHECK(d3d10umd_lock::PresentEntryName("pfnPresent"));
   CHECK(d3d10umd_lock::PresentEntryName("pfnPresent1"));
   CHECK(d3d10umd_lock::PresentEntryName("pfnPresentMultiplaneOverlay"));
   CHECK(d3d10umd_lock::PresentEntryName("pfnPresentMultiplaneOverlay1"));
   CHECK(!d3d10umd_lock::PresentEntryName("pfnBlt"));
   CHECK(!d3d10umd_lock::PresentEntryName("pfnFlush"));

   /* 这些名字都在真实的表里（Flush 在生成的设备表里；呈现与 Blt 在 DXGI 表里，
    * 由 DxgiFns.cpp 的成员清单按同一组名字展开）。 */
   CHECK(FindEntry("pfnFlush") != NULL);
}

static void APIENTRY
FakeFlush(FakeHandle h, UINT value)
{
   ++h.pDevice->flush_calls;
   h.pDevice->flush_under_lock = ProbeLock(&h.pDevice->lock.cs);
   g_last_value = value;
}

static void
test_submit_thunk(void)
/* pfnFlush 换成“持锁调原实现、放锁后调一次分摊处理回调”的转发；其它入口不调。 */
{
   {
      FakeFuncs table;
      FakeDevice device;
      InitFake(&table, &device);
      CHECK((d3d10umd_lock::InstallLockedTableIfWanted<FakeAccess, FakeFuncs>(
         &table, &device, true, 0u)));
      CHECK(table.pfnFlush == NULL);   /* 空槽保持为空 */
      device.lock.Fini();
   }

   {
      FakeFuncs table;
      FakeDevice device;
      InitFake(&table, &device);
      table.pfnFlush = FakeFlush;

      CHECK((d3d10umd_lock::InstallLockedTableIfWanted<FakeAccess, FakeFuncs>(
         &table, &device, true, 0u)));
      CHECK(table.pfnFlush != FakeFlush);

      device.flush_calls = 0;
      device.amortized_calls = 0;
      table.pfnFlush(FakeHandle{ &device }, 21u);
      CHECK(device.flush_calls == 1u);
      CHECK(g_last_value == 21u);
      CHECK(device.flush_under_lock == 0L);       /* 原实现在锁内 */
      CHECK(device.amortized_calls == 1u);
      CHECK(device.amortized_lock_free == 1L);    /* 回调在锁外 */

      /* 非提交类入口不调分摊处理回调。 */
      device.calls = 0;
      device.amortized_calls = 0;
      table.pfnDraw(FakeHandle{ &device }, 22u);
      CHECK(device.calls == 1u);
      CHECK(device.amortized_calls == 0u);

      device.lock.Fini();
   }

   {
      /* 单线程标志：不装，pfnFlush 直接是原实现。 */
      FakeFuncs table;
      FakeDevice device;
      InitFake(&table, &device);
      table.pfnFlush = FakeFlush;
      const FakeFuncs before = table;

      CHECK((!d3d10umd_lock::InstallLockedTableIfWanted<FakeAccess, FakeFuncs>(
         &table, &device, true, 0x10u)));
      CHECK(memcmp(&before, &table, sizeof table) == 0);
      CHECK(table.pfnFlush == FakeFlush);

      device.flush_calls = 0;
      device.amortized_calls = 0;
      table.pfnFlush(FakeHandle{ &device }, 23u);
      CHECK(device.flush_calls == 1u);
      CHECK(device.amortized_calls == 0u);

      device.lock.Fini();
   }
}

/* ---- DXGI 表：第一个参数是结构指针 ------------------------------------------ */

/* 首字段与 DXGI_DDI_HDEVICE 同形（取值就是设备指针），后面跟该项自己的字段。 */
struct FakePresentArgs {
   FakeDevice *hDevice;
   UINT value;
};

typedef HRESULT (APIENTRY *FakePresentPfn)(FakePresentArgs *);
typedef HRESULT (APIENTRY *FakeBltPfn)(FakePresentArgs *);

struct FakeDxgiFuncs {
   FakePresentPfn pfnPresent;
   FakeBltPfn pfnBlt;
   FakePresentPfn pfnPresent1;
};

struct FakeDxgiAccess {
   typedef FakeDevice Dev;

   static FakeDevice *
   FromStructArg(const void *arg)
   {
      if (arg == NULL)
         return NULL;
      return *(FakeDevice *const *)arg;
   }

   static d3d10umd_lock::DeviceLock *
   LockOf(FakeDevice *pDevice)
   {
      return &pDevice->lock;
   }

   template <class Funcs>
   static Funcs *
   InnerOf(FakeDevice *pDevice)
   {
      return reinterpret_cast<Funcs *>(pDevice->inner);
   }

   static void
   CallAmortized(FakeDevice *pDevice)
   {
      ++pDevice->amortized_calls;
      pDevice->amortized_lock_free = ProbeLock(&pDevice->lock.cs);
   }
};

/* 成员清单用真实的 DXGI 成员名（三个占位槽收 void *，不在清单里，与驱动一侧
 * 相同）。 */
#define FAKE_DXGI_TABLE(X)                                                     \
   X(pfnPresent)                                                             \
   X(pfnBlt)                                                                 \
   X(pfnPresent1)

FAKE_DXGI_TABLE(D3D10UMD_LOCK_MEMBER_HAS)

template <class Access, class Funcs>
static void
WrapFakeDxgiTable(Funcs *table)
{
#define WRAP(Name) D3D10UMD_LOCK_WRAP_STRUCT_MEMBER(Name)
   FAKE_DXGI_TABLE(WRAP)
#undef WRAP
}

static HRESULT APIENTRY
FakePresent(FakePresentArgs *args)
{
   ++args->hDevice->present_calls;
   args->hDevice->present_under_lock = ProbeLock(&args->hDevice->lock.cs);
   return S_OK;
}

static HRESULT APIENTRY
FakeBlt(FakePresentArgs *args)
{
   ++args->hDevice->blt_calls;
   return E_FAIL;
}

static void
test_dxgi_table(void)
/* 结构指针首字段取设备；呈现入口在放锁后调分摊回调，其它入口只加锁。 */
{
   FakeDxgiFuncs table;
   FakeDevice device;

   memset(&device, 0, sizeof device);
   device.lock.Init();
   table.pfnPresent = FakePresent;
   table.pfnBlt = FakeBlt;
   table.pfnPresent1 = FakePresent;

   /* 原实现副本（驱动一侧由 FillDxgiTable 拷进去）。 */
   FakeDxgiFuncs *inner = FakeDxgiAccess::InnerOf<FakeDxgiFuncs>(&device);
   *inner = table;

   const FakeDxgiFuncs before = table;
   WrapFakeDxgiTable<FakeDxgiAccess>(&table);
   CHECK(table.pfnPresent != before.pfnPresent);
   CHECK(table.pfnBlt != before.pfnBlt);
   CHECK(table.pfnPresent1 != before.pfnPresent1);

   FakePresentArgs args = { &device, 31u };
   device.amortized_calls = 0;
   CHECK(table.pfnPresent(&args) == S_OK);
   CHECK(device.present_calls == 1u);
   CHECK(device.present_under_lock == 0L);        /* 原实现在锁内 */
   CHECK(device.amortized_calls == 1u);
   CHECK(device.amortized_lock_free == 1L);       /* 回调在锁外 */

   /* 非呈现入口不调回调；返回值原样交回。 */
   device.amortized_calls = 0;
   CHECK(table.pfnBlt(&args) == E_FAIL);
   CHECK(device.blt_calls == 1u);
   CHECK(device.amortized_calls == 0u);

   device.amortized_calls = 0;
   CHECK(table.pfnPresent1(&args) == S_OK);
   CHECK(device.amortized_calls == 1u);

   device.lock.Fini();
}

/* ---- 视频表：第一个参数是 D3D10DDI_HDEVICE ---------------------------------- */

typedef void (APIENTRY *FakeVideoPfn)(FakeHandle, UINT);
typedef SIZE_T (APIENTRY *FakeVideoCalcPfn)(FakeHandle, UINT);

struct FakeVideoFuncs {
   FakeVideoPfn pfnVideoProcessorBlt;
   FakeVideoCalcPfn pfnCalcPrivateVideoDecoderSize;
   FakeVideoPfn pfnDestroyVideoDecoder;
};

struct FakeVideoAccess {
   typedef FakeDevice Dev;

   static FakeDevice *
   FromHandle(FakeHandle h)
   {
      return h.pDevice;
   }

   static d3d10umd_lock::DeviceLock *
   LockOf(FakeDevice *pDevice)
   {
      return &pDevice->lock;
   }

   template <class Funcs>
   static Funcs *
   InnerOf(FakeDevice *pDevice)
   {
      return reinterpret_cast<Funcs *>(pDevice->inner);
   }
};

/* 成员清单用真实的视频成员名：一个录制项、一个 CalcPrivate 项（不加锁）、一个销毁项。 */
#define FAKE_VIDEO_TABLE(X)                                                    \
   X(pfnVideoProcessorBlt)                                                   \
   X(pfnCalcPrivateVideoDecoderSize)                                         \
   X(pfnDestroyVideoDecoder)

FAKE_VIDEO_TABLE(D3D10UMD_LOCK_MEMBER_HAS)

template <class Access, class Funcs>
static void
WrapFakeVideoTable(Funcs *table)
{
#define WRAP(Name) D3D10UMD_LOCK_WRAP_DEVICE_MEMBER(Name)
   FAKE_VIDEO_TABLE(WRAP)
#undef WRAP
}

static void APIENTRY
FakeVideoBlt(FakeHandle h, UINT value)
{
   ++h.pDevice->video_calls;
   h.pDevice->video_under_lock = ProbeLock(&h.pDevice->lock.cs);
   g_last_value = value;
}

static SIZE_T APIENTRY
FakeVideoCalc(FakeHandle h, UINT value)
{
   ++h.pDevice->calc_calls;
   return (SIZE_T)value;
}

static void
test_video_table(void)
/* 视频表走同一把设备锁；CalcPrivate 一类保持原实现（规定自由线程）。 */
{
   FakeVideoFuncs table;
   FakeDevice device;

   memset(&device, 0, sizeof device);
   device.lock.Init();
   table.pfnVideoProcessorBlt = FakeVideoBlt;
   table.pfnCalcPrivateVideoDecoderSize = FakeVideoCalc;
   table.pfnDestroyVideoDecoder = FakeVideoBlt;

   /* 原实现副本（驱动一侧由 FillVideoTable 拷进去）。 */
   FakeVideoFuncs *inner = FakeVideoAccess::InnerOf<FakeVideoFuncs>(&device);
   *inner = table;

   const FakeVideoFuncs before = table;
   WrapFakeVideoTable<FakeVideoAccess>(&table);
   CHECK(table.pfnVideoProcessorBlt != before.pfnVideoProcessorBlt);
   CHECK(table.pfnDestroyVideoDecoder != before.pfnDestroyVideoDecoder);
   CHECK(table.pfnCalcPrivateVideoDecoderSize == FakeVideoCalc);

   device.video_calls = 0;
   table.pfnVideoProcessorBlt(FakeHandle{ &device }, 41u);
   CHECK(device.video_calls == 1u);
   CHECK(device.video_under_lock == 0L);
   CHECK(g_last_value == 41u);

   device.calc_calls = 0;
   CHECK(table.pfnCalcPrivateVideoDecoderSize(FakeHandle{ &device }, 42u) == 42u);
   CHECK(device.calc_calls == 1u);

   device.lock.Fini();
}

int
main(void)
{
   test_table_counts();
   test_install_wanted();
   test_install();
   test_reentrant();
   test_two_threads();
   test_submit_names();
   test_submit_thunk();
   test_dxgi_table();
   test_video_table();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_device_lock_test: FAIL (%d checks failed)\n",
              g_failures);
      return 1;
   }
   printf("d3d10umd_device_lock_test: PASS (0 checks failed)\n");
   return 0;
}
