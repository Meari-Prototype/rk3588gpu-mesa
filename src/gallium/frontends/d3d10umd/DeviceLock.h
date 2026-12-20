/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DeviceLock.h --
 *    设备锁与加锁的转发。
 *
 *    一、为什么一把锁
 *    适配器报自由线程与命令列表之后，运行时在应用的多个线程上同时调创建、打开与
 *    销毁入口，同时另有一个线程在立即上下文上绘制。本前端的创建（着色器、状态
 *    对象、带初值的资源）都走同一个 pipe_context，而 pipe_context 不是线程安全的，
 *    所以每个立即上下文设备一把可重入锁（CRITICAL_SECTION）：立即上下文的入口都在
 *    锁内执行，录制线程完全并行。锁可重入，入口内调运行时回调、回调再进入驱动的
 *    情形不死锁。持锁期间可以调运行时回调，但不调分摊处理回调（它在锁外调，见
 *    本包的设计）。
 *
 *    二、哪些入口不加锁
 *    pfnCalcPrivate*、pfnCalcDeferredContextHandleSize 与 pfnCheckDeferredContext-
 *    HandleSizes 规定为自由线程，且只读建设备时定下的不变数据；pfnDestroyDevice
 *    由运行时保证此时没有别的调用（设备拆除的其余部分都在锁内）。这四类除外的
 *    入口全部加锁。延迟上下文的入口不取这把锁（录制不碰立即上下文的 pipe）。
 *
 *    三、转发怎么装
 *    填表函数把实现填进运行时的表之后，把整表拷一份到设备里的原表副本
 *    （Device::inner_funcs），再按 DdiTable26.h 的成员表逐项把运行时的表改成转发：
 *    转发从第一个参数取设备、取锁、调原表里的同一个成员、放锁。为空的槽位保持
 *    为空；较短的表里不存在的成员跳过（2.6 表里的成员比 1.3、11.1 等表多）。
 *    转发的签名由成员的声明类型推导（LockedThunk 按函数指针类型部分特化），
 *    所以每张表用自己的成员类型，不需要为每张表手写转发，也不需要把别的版本的
 *    签名强推进槽位。
 *
 *    四、搬表
 *    运行时把函数表搬到新位置后调 pfnRelocateDeviceFuncs：新位置上可能是旧表的
 *    副本（含转发），所以重填时先把原表副本拷到新位置，再逐项装一次转发。没装
 *    转发的设备无事可做（驱动不存表指针）。
 *
 *    五、装不装
 *    建设备时开关关着，或 Flags 带 D3D11DDI_CREATEDEVICE_FLAG_SINGLETHREADED
 *    （运行时保证不并发、也不建延迟上下文）时不装，运行时的表与没有这套能力时
 *    逐项相同（直接是原实现）。开关的来源与取值见 ThreadPolicy.h。
 *
 *    六、单测
 *    本文件不依赖 WDK 头与 gallium：表类型与句柄类型都由模板参数给出，单测用假的
 *    表与假的设备（DeviceLock_test.cpp）。
 *
 *    七、非设备表（DXGI 与视频）
 *    DXGI 基础函数表与视频子对象的函数表不随设备保存在 Device 里，转发调用的原
 *    实现放在进程内每版一份的副本（DeviceLock.cpp 的文件头说明）。两张表的成员
 *    清单由各自的 .cpp 在调用点给出，装转发用本文件的两组清单宏；DXGI 表项的
 *    第一个参数是结构指针（结构首字段是 hDevice），视频表项的第一个参数是
 *    D3D10DDI_HDEVICE。
 *
 *    八、提交类入口与分摊处理回调
 *    Flush 与四个呈现入口换成“持锁调原实现、放锁后调一次 pfnPerform-
 *    AmortizedProcessingCb”的转发。回调里运行时可能处理延迟销毁并回调进驱动
 *    的销毁入口，所以只能在锁外调；只在装了转发时调，10.x 设备没有这一项。
 * 文档：D11-OPT-THRD
 */

#ifndef D3D10UMD_DEVICE_LOCK_H
#define D3D10UMD_DEVICE_LOCK_H

/* CRITICAL_SECTION 与 GetEnvironmentVariable 一类入口。 */
#include <windows.h>

#include <stddef.h>
#include <string.h>
#include <type_traits>

#include "DdiTable26.h"
#include "ThreadPolicy.h"

namespace d3d10umd_lock {

/* ---- 锁 -------------------------------------------------------------------- */

struct DeviceLock
{
   CRITICAL_SECTION cs;

   /* 分摊处理回调（pfnPerformAmortizedProcessingCb）与其核心层句柄：装转发时由
    * 建设备一侧从 11.x 的核心层回调记下，提交类入口的转发在放锁之后用它。
    * 本头不依赖 WDK 类型，按 void * 存函数与句柄，调用时由 DeviceLock.cpp 还原
    * 类型（见该文件）。10.x 设备没有这一项，指针为空，不调。 */
   void *amortized_cb;
   void *amortized_core_layer;

   void Init()
   {
      InitializeCriticalSection(&cs);
      amortized_cb = NULL;
      amortized_core_layer = NULL;
   }
   void Fini() { DeleteCriticalSection(&cs); }
   void Enter() { EnterCriticalSection(&cs); }
   void Leave() { LeaveCriticalSection(&cs); }
};

/* 守卫：构造取锁，析构放锁。转发与需要独占设备的调用点用它。 */
struct DeviceLockGuard
{
   DeviceLock *lock;

   explicit DeviceLockGuard(DeviceLock *l) : lock(l) { lock->Enter(); }
   ~DeviceLockGuard() { lock->Leave(); }

   DeviceLockGuard(const DeviceLockGuard &) = delete;
   DeviceLockGuard &operator=(const DeviceLockGuard &) = delete;
};

/* 进程内的一次性初始化锁。给“实现与设备无关、每版一份的原实现副本”用
 * （DXGI 与视频表，见 DeviceLock.cpp 的文件头说明）：第一个取表的线程在锁内
 * 填副本、拷到运行时的表、装转发，别的线程不会看到填了一半的表。
 * 静态对象按零初始化即可（INIT_ONCE_STATIC_INIT 也是零），临界区在第一次
 * 取锁时建。 */
struct InitLock
{
   INIT_ONCE once;
   CRITICAL_SECTION cs;
};

inline BOOL CALLBACK
InitLockOpen(PINIT_ONCE once, PVOID param, PVOID *context)
{
   (void)once; (void)context;
   InitializeCriticalSection(&static_cast<InitLock *>(param)->cs);
   return TRUE;
}

struct InitLockGuard
{
   InitLock *lock;

   explicit InitLockGuard(InitLock *l) : lock(l)
   {
      InitOnceExecuteOnce(&lock->once, InitLockOpen, lock, NULL);
      EnterCriticalSection(&lock->cs);
   }
   ~InitLockGuard() { LeaveCriticalSection(&lock->cs); }

   InitLockGuard(const InitLockGuard &) = delete;
   InitLockGuard &operator=(const InitLockGuard &) = delete;
};

/* ---- 装不装 ---------------------------------------------------------------- */

/* switch_on 是自由线程与命令列表的开关，create_flags 是建设备时运行时的 Flags。
 * 单线程标志在时运行时不并发调用、也不建延迟上下文 [SDK: um/d3d10umddi.h 的
 * D3D11DDI_CREATEDEVICE_FLAG_SINGLETHREADED]，装转发只会多一次取放锁。 */
inline bool
InstallWanted(bool switch_on, unsigned create_flags)
{
   if (!switch_on)
      return false;
   return (create_flags & d3d10umd_thread::CREATEDEVICE_FLAG_SINGLETHREADED) == 0;
}

/* 逐个成员的加锁判定：按名字（见文件头第二节）。表里的成员名与 DdiTable26.h 的
 * 相同，逐个比较只在建设备时做一次。 */
inline bool
LocksEntryByName(const char *name)
{
   static const char *const unlocked[] = {
      "pfnCalcDeferredContextHandleSize",
      "pfnCheckDeferredContextHandleSizes",
      "pfnDestroyDevice",
   };

   for (unsigned i = 0; i < sizeof unlocked / sizeof unlocked[0]; ++i) {
      if (strcmp(name, unlocked[i]) == 0)
         return false;
   }
   return strncmp(name, "pfnCalcPrivate", 14) != 0;
}

/* 编译期的成员名比较。装表时成员名来自 DdiTable26.h 或调用点清单的 #Name
 * 字面量，按名字分出的两类都要在编译期定下，避免在每张表里都生成用不到的
 * 转发。 */
constexpr bool
NameEquals(const char *a, const char *b)
{
   return (*a == *b) && (*a == '\0' || NameEquals(a + 1, b + 1));
}

/* 提交类入口：持锁调原实现，放锁之后再调一次分摊处理回调。设备表里是
 * pfnFlush（Flush11_1 与 FlushWddm2_0 都填在这个槽上）。 */
constexpr bool
SubmitEntryName(const char *name)
{
   return NameEquals(name, "pfnFlush");
}

/* 呈现入口。放锁之后要调分摊处理回调：呈现会提交批次，运行时要在这里处理
 * 延迟销毁。 */
constexpr bool
PresentEntryName(const char *name)
{
   return NameEquals(name, "pfnPresent") ||
          NameEquals(name, "pfnPresent1") ||
          NameEquals(name, "pfnPresentMultiplaneOverlay") ||
          NameEquals(name, "pfnPresentMultiplaneOverlay1");
}

/* 放锁后调一次分摊处理回调（DeviceLock.cpp 实现）。device 为空或回调为空时不调。
 * 转发与需要独占设备的调用点在守卫析构之后用它。 */
void
CallAmortizedProcessing(void *device);

/* ---- 转发 ------------------------------------------------------------------ */

/* 成员在较短的表里不存在时跳过：各版接口的表都是 2.6 表的前缀，但不含 2.6 表
 * 尾部的成员。每项一个 traits，由 DdiTable26.h 的成员表展开。 */
#define D3D10UMD_LOCK_HAS_MEMBER(Name, Pfn, Kind)                              \
   template <class F, class = void>                                            \
   struct Has_##Name : std::false_type {};                                     \
   template <class F>                                                          \
   struct Has_##Name<F, std::void_t<decltype(&F::Name)>> : std::true_type {};

D3D10UMD_DDI_TABLE26(D3D10UMD_LOCK_HAS_MEMBER)
#undef D3D10UMD_LOCK_HAS_MEMBER

/* 取参数表的第一个参数（DDI 入口的第一个参数一律是 D3D10DDI_HDEVICE）。 */
template <class First, class... Rest>
First
FirstArg(First first, Rest...)
{
   return first;
}

/* 成员的声明类型（函数指针类型）。各版接口的表里同名成员可能用不同的 PFN 类型
 * （例如 pfnCreateResource 在 10.x 表与 2.0 表里的参数不同），所以转发的签名按
 * 这张表自己的成员类型推导，不用 DdiTable26.h 里的 2.6 类型名。 */
template <class MemberPointer>
struct MemberPfn;

template <class PfnType, class Class>
struct MemberPfn<PfnType Class::*>
{
   typedef PfnType type;
};

/* Access 给出设备一侧的三件事：从第一个参数取设备、设备的锁、设备的原表副本。
 * 驱动用 DriverDeviceAccess（DeviceLock.cpp），单测用假设备。Funcs 是这张表的
 * 结构体类型，Member 是成员的指针，Pfn 是成员的声明类型。 */
template <class Access, class Funcs, auto Member, class Pfn>
struct LockedThunk;

template <class Access, class Funcs, auto Member, class Result, class... Args>
struct LockedThunk<Access, Funcs, Member, Result (APIENTRY *)(Args...)>
{
   static Result APIENTRY
   Call(Args... args)
   {
      typename Access::Dev *dev = Access::FromHandle(FirstArg(args...));
      DeviceLockGuard guard(Access::LockOf(dev));
      Funcs *inner = Access::template InnerOf<Funcs>(dev);

      return (inner->*Member)(args...);
   }
};

/* 提交类入口的转发：持锁调原实现，放锁之后调一次分摊处理回调。回调里运行时
 * 可能处理延迟销毁并回调进驱动的销毁入口，所以不能在锁内调。
 * 返回值类型与 void 各一份。 */
template <class Access, class Funcs, auto Member, class Pfn>
struct SubmitThunk;

template <class Access, class Funcs, auto Member, class Result, class... Args>
struct SubmitThunk<Access, Funcs, Member, Result (APIENTRY *)(Args...)>
{
   static Result APIENTRY
   Call(Args... args)
   {
      typename Access::Dev *dev = Access::FromHandle(FirstArg(args...));
      Result result;

      {
         DeviceLockGuard guard(Access::LockOf(dev));
         Funcs *inner = Access::template InnerOf<Funcs>(dev);
         result = (inner->*Member)(args...);
      }
      Access::CallAmortized(dev);
      return result;
   }
};

template <class Access, class Funcs, auto Member, class... Args>
struct SubmitThunk<Access, Funcs, Member, void (APIENTRY *)(Args...)>
{
   static void APIENTRY
   Call(Args... args)
   {
      typename Access::Dev *dev = Access::FromHandle(FirstArg(args...));

      {
         DeviceLockGuard guard(Access::LockOf(dev));
         Funcs *inner = Access::template InnerOf<Funcs>(dev);
         (inner->*Member)(args...);
      }
      Access::CallAmortized(dev);
   }
};

/* 第一个参数是“结构指针、结构的首字段是 hDevice”的表（DXGI 表的每一项都是
 * 这样）：设备由 Access::FromStructArg 从结构的首字段取。 */
template <class Access, class Funcs, auto Member, class Pfn>
struct StructLockedThunk;

template <class Access, class Funcs, auto Member, class Result, class... Args>
struct StructLockedThunk<Access, Funcs, Member, Result (APIENTRY *)(Args...)>
{
   static Result APIENTRY
   Call(Args... args)
   {
      typename Access::Dev *dev = Access::FromStructArg(FirstArg(args...));

      /* 结构指针为空时取不到设备（运行时不该这样调，原实现各自拒绝）。这时仍按
       * 原实现走一遍，让拒绝行为与没有转发时相同：原实现副本不需要设备。 */
      if (dev == NULL) {
         Funcs *inner = Access::template InnerOf<Funcs>(dev);
         return (inner->*Member)(args...);
      }

      DeviceLockGuard guard(Access::LockOf(dev));
      Funcs *inner = Access::template InnerOf<Funcs>(dev);

      return (inner->*Member)(args...);
   }
};

/* 呈现入口的转发：与提交类入口相同，放锁之后调一次分摊处理回调。 */
template <class Access, class Funcs, auto Member, class Pfn>
struct StructSubmitThunk;

template <class Access, class Funcs, auto Member, class Result, class... Args>
struct StructSubmitThunk<Access, Funcs, Member, Result (APIENTRY *)(Args...)>
{
   static Result APIENTRY
   Call(Args... args)
   {
      typename Access::Dev *dev = Access::FromStructArg(FirstArg(args...));

      if (dev == NULL) {
         Funcs *inner = Access::template InnerOf<Funcs>(dev);
         return (inner->*Member)(args...);
      }

      Result result;
      {
         DeviceLockGuard guard(Access::LockOf(dev));
         Funcs *inner = Access::template InnerOf<Funcs>(dev);
         result = (inner->*Member)(args...);
      }
      Access::CallAmortized(dev);
      return result;
   }
};

template <class Access, class Funcs, auto Member, class... Args>
struct StructSubmitThunk<Access, Funcs, Member, void (APIENTRY *)(Args...)>
{
   static void APIENTRY
   Call(Args... args)
   {
      typename Access::Dev *dev = Access::FromStructArg(FirstArg(args...));

      if (dev == NULL) {
         Funcs *inner = Access::template InnerOf<Funcs>(dev);
         (inner->*Member)(args...);
         return;
      }

      {
         DeviceLockGuard guard(Access::LockOf(dev));
         Funcs *inner = Access::template InnerOf<Funcs>(dev);
         (inner->*Member)(args...);
      }
      Access::CallAmortized(dev);
   }
};

/* 把表里为空的槽位以外、需要加锁的成员换成转发。提交类入口另用 SubmitThunk。 */
template <class Access, class Funcs>
void
WrapLockedTable(Funcs *table)
{
#define D3D10UMD_LOCK_WRAP_MEMBER(Name, Pfn, Kind)                             \
   if constexpr (Has_##Name<Funcs>::value) {                                    \
      if (table->Name != nullptr && LocksEntryByName(#Name)) {                  \
         if constexpr (SubmitEntryName(#Name))                                  \
            table->Name = &SubmitThunk<                                        \
               Access, Funcs, &Funcs::Name,                                    \
               typename MemberPfn<decltype(&Funcs::Name)>::type>::Call;         \
         else                                                                   \
            table->Name = &LockedThunk<                                        \
               Access, Funcs, &Funcs::Name,                                    \
               typename MemberPfn<decltype(&Funcs::Name)>::type>::Call;         \
      }                                                                         \
   }

   D3D10UMD_DDI_TABLE26(D3D10UMD_LOCK_WRAP_MEMBER)
#undef D3D10UMD_LOCK_WRAP_MEMBER
}

/* 2.6 设备表之外的成员清单（DXGI 表与视频表）在调用点用下面两个宏展开：清单
 * 形如 X(成员名)，先展开成成员存在的判定，再在装转发的函数里逐个使用。
 * 清单里不含第一个参数不是设备的结构（DXGI 的两个占位槽与
 * pfnGetMultiplaneOverlayFilterRange 收 void *，运行时不会调，不装）。 */
#define D3D10UMD_LOCK_MEMBER_HAS(Name)                                         \
   template <class F, class = void>                                            \
   struct Has_##Name : std::false_type {};                                     \
   template <class F>                                                          \
   struct Has_##Name<F, std::void_t<decltype(&F::Name)>> : std::true_type {};

/* 第一个参数是 D3D10DDI_HDEVICE 的成员（视频表）：与 2.6 设备表同一套转发，
 * 原实现由 Access 给出（视频表在进程内的副本，见 DeviceLock.cpp）。 */
#define D3D10UMD_LOCK_WRAP_DEVICE_MEMBER(Name)                                 \
   if constexpr (Has_##Name<Funcs>::value) {                                    \
      if (table->Name != nullptr &&                                             \
          d3d10umd_lock::LocksEntryByName(#Name)) {                             \
         if constexpr (d3d10umd_lock::SubmitEntryName(#Name))                   \
            table->Name = &d3d10umd_lock::SubmitThunk<                          \
               Access, Funcs, &Funcs::Name,                                     \
               typename d3d10umd_lock::MemberPfn<                               \
                  decltype(&Funcs::Name)>::type>::Call;                         \
         else                                                                   \
            table->Name = &d3d10umd_lock::LockedThunk<                          \
               Access, Funcs, &Funcs::Name,                                     \
               typename d3d10umd_lock::MemberPfn<                               \
                  decltype(&Funcs::Name)>::type>::Call;                         \
      }                                                                         \
   }

/* 第一个参数是“结构指针、结构首字段是 hDevice”的成员（DXGI 表）。呈现入口另用
 * StructSubmitThunk，放锁后调分摊处理回调。 */
#define D3D10UMD_LOCK_WRAP_STRUCT_MEMBER(Name)                                 \
   if constexpr (Has_##Name<Funcs>::value) {                                    \
      if (table->Name != nullptr &&                                             \
          d3d10umd_lock::LocksEntryByName(#Name)) {                             \
         if constexpr (d3d10umd_lock::PresentEntryName(#Name))                  \
            table->Name = &d3d10umd_lock::StructSubmitThunk<                    \
               Access, Funcs, &Funcs::Name,                                     \
               typename d3d10umd_lock::MemberPfn<                               \
                  decltype(&Funcs::Name)>::type>::Call;                         \
         else                                                                   \
            table->Name = &d3d10umd_lock::StructLockedThunk<                    \
               Access, Funcs, &Funcs::Name,                                     \
               typename d3d10umd_lock::MemberPfn<                               \
                  decltype(&Funcs::Name)>::type>::Call;                         \
      }                                                                         \
   }


/* 装转发：先把已填好的运行时表拷一份到设备里的原表副本，再逐项换成转发。
 * 返回是否装了（开关关或带单线程标志时不装，表保持不变）。 */
template <class Access, class Funcs>
bool
InstallLockedTableIfWanted(Funcs *table, typename Access::Dev *dev, bool switch_on,
                           unsigned create_flags)
{
   if (!InstallWanted(switch_on, create_flags))
      return false;

   Funcs *inner = Access::template InnerOf<Funcs>(dev);

   memcpy(inner, table, sizeof(Funcs));
   WrapLockedTable<Access, Funcs>(table);
   return true;
}

/* 搬表：新位置上放原实现，再逐项装一次转发。 */
template <class Access, class Funcs>
void
RelocateLockedTable(Funcs *table, typename Access::Dev *dev)
{
   Funcs *inner = Access::template InnerOf<Funcs>(dev);

   memcpy(table, inner, sizeof(Funcs));
   WrapLockedTable<Access, Funcs>(table);
}

/* ---- 开关 ------------------------------------------------------------------ */

/* 自由线程与命令列表的开关：环境变量 RK_UMD_THREADING 恰好为 "0"、固定路径的
 * 关闭文件、DLL 同目录的关闭文件，任一命中即关（取值与来源判定见 ThreadPolicy.h）。
 * 取值在每次建设备时重算，进程内第一次读到结果时写一行日志（读取在
 * DeviceLock.cpp）。 */
bool
ThreadingEnabled(const char *where);

} /* namespace d3d10umd_lock */

#endif /* D3D10UMD_DEVICE_LOCK_H */
