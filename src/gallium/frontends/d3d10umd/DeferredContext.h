/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DeferredContext.h --
 *    延迟上下文与上下文本地句柄。
 *
 *    一、运行时怎样建延迟上下文
 *    应用的 ID3D11Device::CreateDeferredContext 进来以后，运行时先问两个大小，再
 *    两次调用建上下文：
 *    - pfnCheckDeferredContextHandleSizes（立即上下文的表）两次轮询：第一次只要
 *      个数（pHandleSizes 为 NULL），第二次给一块数组要每一项；驱动一次报全
 *      20 种句柄类型 [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/
 *      using-context-local-ddi-handles.md]；
 *    - pfnCalcPrivateDeferredContextSize 报本上下文对象的大小；
 *    - pfnCreateDeferredContext 在 pCreateDeferredContext->hDrvContext.pDrvPrivate
 *      指向的内存里建 DeferredContext，并把函数表填进 p11ContextFuncs 一类的
 *      union 成员（成员按接口档选，与立即上下文同一档）。
 *    每个立即上下文对象（资源、视图、状态对象、着色器、查询 …）建好之后，运行时
 *    为每个延迟上下文各调一次 pfnCalcDeferredContextHandleSize，得到该对象的本地
 *    句柄区大小；延迟上下文第一次用到某个对象时调本地句柄的 pfnCreate*，把立即
 *    上下文对象与本地句柄连起来。
 *
 *    二、本地句柄里放什么
 *    本驱动的本地句柄区只有 sizeof(void*) 字节，放立即上下文对象的指针。建本地
 *    句柄时不碰 pipe、不加锁、不增引用：对象的生命周期由运行时按 API 的引用规则
 *    保证，条款见 using-context-local-ddi-handles.md 第 3 段。视图一类有依赖的
 *    对象，建立时参数结构里只有依赖的资源句柄有效，其余成员为 0；本驱动核对它
 *    指向本上下文建过的本地资源，取不到时写一行原因（不拒绝：运行时保证建本地
 *    句柄的次序，登记只用于核对与诊断）。
 *
 *    三、延迟上下文的表
 *    表的成员与分类来自生成的 DdiTable26.h。生成表按 WDK 头的文本数出 178 项；
 *    本构建的 2.6 表实际是 176 项：pfnResetPrimitiveID 与 pfnSetVertexPipelineOutput
 *    在 WDK 头的 `#ifdef D3D10PSGP` 里，本构建没有定义该宏，成员表的 traits 跳过
 *    这两项（11.1 表的 157 项同理按 155 项填）。填法：
 *    - EXCLUDE（33 项）：空槽。pfnCalcPrivate* 与 pfnCheck* 按 WDK 页规定不在延迟
 *      上下文的表里用；QueryGetData、Flush、ResourceIsStagingBusy 一类只在立即
 *      上下文上用 [参考: excluding-ddi-functions-for-deferred-contexts.md]；
 *    - LOCAL（32 项）：本地句柄的建立与销毁。建立时写立即上下文对象的指针，
 *      销毁不做事；
 *    - CMDLIST（9 项）：本层实现 pfnDestroyDevice（销毁本上下文）与
 *      pfnRecycleCreateDeferredContext（清状态后重新录制），其余 7 项是占位；
 *    - RECORD（92 项）：录制入口的占位，调用时写一行 "not recorded yet" 并经本
 *      上下文报 E_NOTIMPL；
 *    - DEVICE（12 项）：设备级入口在延迟上下文上不可用 [参考:
 *      ext-src/windows-driver-docs/windows-driver-docs-pr/display/
 *      introduction-to-deferred-contexts.md]，填原因桩，写一行原因并经本上下文报
 *      E_INVALIDARG，返回值类型非 void 的返回失败值。
 *    错误一律经本延迟上下文的 pfnSetErrorCb（p11UMCallbacks 的
 *    pfnSetErrorCb + hRTCoreLayer），不经立即上下文的回调。
 *
 *    四、错误与失败值
 *    占位与原因桩的日志写对象（本上下文地址）、字段（成员名）与原因；返回值按该类
 *    约定：命令列表一类报 E_OUTOFMEMORY（CreateCommandList 只允许这个码与
 *    D3DDDIERR_DEVICEREMOVED，其它码被运行时当作致命错误），设备级报
 *    E_INVALIDARG，录制占位报 E_NOTIMPL。
 *
 *    五、接口档与表版本
 *    本驱动只收 11.1 及其后的接口，所以延迟上下文的表只可能是
 *    D3D11_1DDI_DEVICEFUNCS、D3DWDDM1_3DDI_DEVICEFUNCS 与
 *    D3DWDDM2_0/2_1/2_2/2_6DDI_DEVICEFUNCS 六种；union 里对应的成员与立即上下文
 *    的填表选择相同。较短的表是 2.6 表的前缀，成员表里多出来的项用 traits 跳过，
 *    不写越界。
 *
 *    六、单测
 *    本头的逻辑不碰 Device 的成员，也不写日志与回调：这些经模板参数 Access 交给
 *    驱动（DebugPrintf 与本上下文的回调）与单测（假设备与假回调）各给一份。单测
 *    见 DeferredContext_test.cpp。
 * 文档：D11-OPT-THRD
 */

#ifndef D3D10UMD_DEFERRED_CONTEXT_H
#define D3D10UMD_DEFERRED_CONTEXT_H

/* D3D10DDI_H* 一类句柄、D3D11DDIARG_CREATEDEFERREDCONTEXT 与各版设备函数表。 */
#include <windows.h>
#include <winddk_compat.h>
#include <d3d10_1.h>
#include <d3d10umddi.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <type_traits>
#include <utility>

#include "DdiTable26.h"
#include "ThreadPolicy.h"

/* 立即上下文的设备（State.h）。本头只存它的指针，不读成员，所以不包含 State.h。 */
struct Device;

namespace d3d10umd_dc {

/* ---- 延迟上下文对象 --------------------------------------------------------- */

/* 本上下文建过的本地资源句柄的登记项。只登记 pfnCreateResource 建的句柄：视图
 * 的依赖句柄核对只认资源。一项 24 字节（x64），随上下文建立与清空。 */
struct LocalResource
{
   LocalResource *next;
   const void *region;   /* 本地句柄的驱动私有区（句柄身份） */
   void *object;         /* 立即上下文的 Resource 对象（句柄区里存的就是它） */
};

/* 延迟上下文。由运行时按 CalcPrivateDeferredContextSize 报的大小给内存，本驱动
 * 在这块内存上就地建对象；不另分配对象本身。 */
struct DeferredContext
{
   Device *device;                /* 立即上下文的设备，只读它的接口档与录制重放用的表 */
   D3D10DDI_HDEVICE hSelf;        /* 本上下文的 hDevice（建上下文时的 hDrvContext） */
   D3D10DDI_HRTCORELAYER hRTCoreLayer;   /* 本上下文自己的核心层句柄 */
   const D3D11DDI_CORELAYER_DEVICECALLBACKS *um_callbacks;  /* 本上下文的核心层回调 */
   unsigned ddi_interface;            /* 建上下文时运行时的接口档（选表版本用） */
   d3d10umd_thread::DcState state;   /* 录制中 / 已结束 */
   LocalResource *local_resources;
   unsigned local_resources_count;
};

/* 本地句柄区里存的就是立即上下文对象的指针。region 是句柄的 pDrvPrivate。 */
inline void *
LocalContents(const void *region)
{
   return region != NULL ? *(void *const *)region : NULL;
}

/* 本上下文登记过的本地资源句柄 region 对应的立即上下文对象；没登记返回 NULL。 */
inline void *
LocalResourceObject(const DeferredContext *pCtx, const void *region)
{
   for (const LocalResource *entry = pCtx->local_resources; entry != NULL;
        entry = entry->next) {
      if (entry->region == region)
         return entry->object;
   }
   return NULL;
}

/* 登记一个本地资源句柄。分配失败返回 false：调用点写一行原因后仍然把句柄写下去，
 * 登记只用于核对与诊断，缺一项不影响录制与重放。 */
inline bool
LocalResourceRegister(DeferredContext *pCtx, const void *region, void *object)
{
   LocalResource *entry = (LocalResource *)calloc(1, sizeof *entry);

   if (entry == NULL)
      return false;
   entry->region = region;
   entry->object = object;
   entry->next = pCtx->local_resources;
   pCtx->local_resources = entry;
   ++pCtx->local_resources_count;
   return true;
}

inline void
LocalResourceFreeAll(DeferredContext *pCtx)
{
   LocalResource *entry = pCtx->local_resources;

   while (entry != NULL) {
      LocalResource *next = entry->next;
      free(entry);
      entry = next;
   }
   pCtx->local_resources = NULL;
   pCtx->local_resources_count = 0;
}

/* 丢掉本上下文对象的内容。运行时的 DestroyDevice（延迟上下文的表）与
 * RecycleCreateDeferredContext 调它。 */
inline void
ResetContext(DeferredContext *pCtx)
{
   LocalResourceFreeAll(pCtx);
   pCtx->device = NULL;
   pCtx->hSelf.pDrvPrivate = NULL;
   pCtx->hRTCoreLayer.handle = NULL;
   pCtx->um_callbacks = NULL;
}

/* 延迟上下文的错误经它自己的 pfnSetErrorCb [参考: using-context-local-ddi-handles.md
 * 的 "Issues with pfnSetErrorCb" 一节]。回调为空时不报。 */
inline void
ReportContextError(DeferredContext *pCtx, HRESULT hr)
{
   if (pCtx != NULL && pCtx->um_callbacks != NULL &&
       pCtx->um_callbacks->pfnSetErrorCb != NULL)
      pCtx->um_callbacks->pfnSetErrorCb(pCtx->hRTCoreLayer, hr);
}

/* ---- 句柄大小的两次轮询 ----------------------------------------------------- */

/* pHandleSizes 为 NULL 时只报个数（*pHSizes 写个数）；否则按运行时给的个数填数组，
 * 返回时 *pHSizes 写实际填的项数。ptr_size 是驱动所在架构的指针大小。 */
inline unsigned
CheckHandleSizes(unsigned *pHSizes, D3D11DDI_HANDLESIZE *pHandleSizes,
                 unsigned ptr_size)
{
   d3d10umd_thread::HandleSize table[d3d10umd_thread::HANDLE_TYPE_COUNT];
   const unsigned count =
      d3d10umd_thread::HandleSizeTable(ptr_size, table);

   if (pHandleSizes == NULL) {
      *pHSizes = count;
      return count;
   }

   unsigned fill = *pHSizes;
   if (fill > count)
      fill = count;
   for (unsigned i = 0; i < fill; ++i) {
      pHandleSizes[i].HandleType = (D3D11DDI_HANDLETYPE)table[i].type;
      pHandleSizes[i].DriverPrivateSize = (SIZE_T)table[i].size;
   }
   *pHSizes = fill;
   return fill;
}

/* ---- 分类与成员名 ----------------------------------------------------------- */

/* X 宏给出的分类记号（EXCLUDE、LOCAL、CMDLIST、RECORD、DEVICE）在这里各成一个
 * 空类型，槽模板按它选填法。 */
struct Tag_EXCLUDE {};
struct Tag_LOCAL {};
struct Tag_CMDLIST {};
struct Tag_RECORD {};
struct Tag_DEVICE {};

/* 成员名。函数模板的非类型参数不能取字符串字面量，所以每个成员带一个小类型，
 * 由 X 宏生成；占位与原因桩的日志行用它写出成员名。 */
#define D3D10UMD_DC_NAME_TAG(Name, Pfn, Kind)                                  \
   struct NameTag_##Name {                                                     \
      static const char *Get() { return #Name; }                              \
   };
D3D10UMD_DDI_TABLE26(D3D10UMD_DC_NAME_TAG)
#undef D3D10UMD_DC_NAME_TAG

/* 成员是否在这张表里：各版接口的表都是 2.6 表的前缀，短表里没有的成员跳过。 */
#define D3D10UMD_DC_HAS_MEMBER(Name, Pfn, Kind)                                \
   template <class F, class = void>                                            \
   struct Has_##Name : std::false_type {};                                     \
   template <class F>                                                          \
   struct Has_##Name<F, std::void_t<decltype(&F::Name)>> : std::true_type {};
D3D10UMD_DDI_TABLE26(D3D10UMD_DC_HAS_MEMBER)
#undef D3D10UMD_DC_HAS_MEMBER

/* 成员的声明类型（函数指针类型）。各版表里同名成员可能用不同的 PFN 类型，
 * 槽模板按这张表自己的成员类型推导签名。 */
template <class MemberPointer>
struct MemberPfn;

template <class PfnType, class Class>
struct MemberPfn<PfnType Class::*>
{
   typedef PfnType type;
};

/* 建的是不是资源句柄：只有 pfnCreateResource 建的要登记（视图的依赖核对只认它）。 */
template <class NameTag>
struct IsResourceCreate : std::false_type {};

template <>
struct IsResourceCreate<NameTag_pfnCreateResource> : std::true_type {};

/* 参数结构里有没有依赖的资源句柄（视图的建法参数只有 hDrvResource 一项有效）。 */
template <class Args, class = void>
struct HasResourceDependency : std::false_type {};

template <class Args>
struct HasResourceDependency<
   Args, std::void_t<decltype(std::declval<const Args &>().hDrvResource)>>
   : std::true_type {};

/* 取参数表的第一个参数（DDI 入口的第一个参数一律是 D3D10DDI_HDEVICE）。 */
template <class First, class... Rest>
First
FirstArg(First first, Rest...)
{
   return first;
}

/* ---- 本地句柄的建立与核对 --------------------------------------------------- */

/* 把立即上下文对象写进本地句柄区；资源句柄再登记一项（见 LocalResourceRegister）。 */
template <class Access, class HLocal, class HRt>
void
WriteLocalHandle(DeferredContext *pCtx, const char *member, HLocal hLocal,
                 HRt hRt, bool is_resource, unsigned *log_count)
{
   void **region = (void **)hLocal.pDrvPrivate;

   /* hRT 参数在延迟上下文的建法里是立即上下文对象的驱动句柄（WDK 页：
    * "the D3D10DDI_HRT* handle is a D3D10DDI_H* handle to the corresponding
    * immediate context object"），两个结构都是开头一个指针，所以读 .handle 得到的
    * 就是那个对象的 pDrvPrivate。 */
   if (region == NULL || hRt.handle == NULL) {
      Access::Log(pCtx, member,
                  "local handle or immediate-context object is missing "
                  "(local region or hRT handle is NULL)", log_count);
      return;
   }

   region[0] = hRt.handle;
   if (is_resource && !LocalResourceRegister(pCtx, region, region[0])) {
      char why[160];
      snprintf(why, sizeof why,
               "local resource handle region=%p object=%p could not be registered "
               "(out of memory)", (void *)region, region[0]);
      Access::Log(pCtx, member, why, log_count);
   }
}

/* 视图的依赖句柄核对：句柄区里要有立即上下文对象，且该句柄是本上下文建过的
 * 本地资源。不满足时只写原因，仍然建视图（次序由运行时保证）。 */
template <class Access, class HResource>
void
CheckLocalDependency(DeferredContext *pCtx, const char *member, HResource hDependency,
                     unsigned *log_count)
{
   const void *region = hDependency.pDrvPrivate;
   void *object = LocalContents(region);
   char why[192];

   if (region == NULL || object == NULL) {
      snprintf(why, sizeof why,
               "dependency handle region=%p has no immediate-context object",
               region);
      Access::Log(pCtx, member, why, log_count);
      return;
   }
   if (LocalResourceObject(pCtx, region) == NULL) {
      snprintf(why, sizeof why,
               "dependency handle region=%p object=%p is not a local resource "
               "handle created by this deferred context", region, object);
      Access::Log(pCtx, member, why, log_count);
   }
}

/* ---- 表的填写 --------------------------------------------------------------- */

/* 槽：每个成员按分类与其接口类型选一个静态函数。Access 给出三件事：从 hDevice
 * 取本上下文、写一行日志（带调用点的限频计数器）、经本上下文报错。函数指针放在
 * Value 上，填表处直接取。 */
template <class Tag, class Access, class Funcs, auto Member, class NameTag, class Pfn>
struct Slot;

/* 排除类：空槽。 */
template <class Access, class Funcs, auto Member, class NameTag, class R, class... A>
struct Slot<Tag_EXCLUDE, Access, Funcs, Member, NameTag, R (APIENTRY *)(A...)>
{
   static constexpr R (APIENTRY *Value)(A...) = nullptr;
};

/* 本地句柄的建立，四种签名形态：
 *   A (hDevice, [const 参数结构*], hLocal, hRt)
 *   B (hDevice, [const 参数结构*], hLocal, hRt, [const 签名*])（着色器一类
 *     的建法把签名结构放在句柄之后）
 *   C (hDevice, hLocal, hRt)
 * 本地句柄的销毁：D (hDevice, hLocal)。 */
template <class Access, class Funcs, auto Member, class NameTag, class Dev,
          class P1, class HLocal, class HRt>
struct Slot<Tag_LOCAL, Access, Funcs, Member, NameTag,
            void (APIENTRY *)(Dev, const P1 *, HLocal, HRt)>
{
   static void APIENTRY Call(Dev hDevice, const P1 *pArgs, HLocal hLocal, HRt hRt)
   {
      static unsigned log_count;
      DeferredContext *pCtx = Access::FromHandle(hDevice);

      WriteLocalHandle<Access>(pCtx, NameTag::Get(), hLocal, hRt,
                               IsResourceCreate<NameTag>::value, &log_count);
      if constexpr (HasResourceDependency<P1>::value) {
         if (pArgs != NULL)
            CheckLocalDependency<Access>(pCtx, NameTag::Get(), pArgs->hDrvResource,
                                         &log_count);
      }
   }

   static constexpr void (APIENTRY *Value)(Dev, const P1 *, HLocal, HRt) = &Call;
};

template <class Access, class Funcs, auto Member, class NameTag, class Dev,
          class P1, class HLocal, class HRt, class P2>
struct Slot<Tag_LOCAL, Access, Funcs, Member, NameTag,
            void (APIENTRY *)(Dev, const P1 *, HLocal, HRt, const P2 *)>
{
   static void APIENTRY Call(Dev hDevice, const P1 *pArgs, HLocal hLocal, HRt hRt,
                             const P2 *pTrailing)
   {
      static unsigned log_count;
      (void)pArgs;
      (void)pTrailing;
      WriteLocalHandle<Access>(Access::FromHandle(hDevice), NameTag::Get(), hLocal,
                               hRt, IsResourceCreate<NameTag>::value, &log_count);
   }

   static constexpr void (APIENTRY *Value)(Dev, const P1 *, HLocal, HRt,
                                           const P2 *) = &Call;
};

template <class Access, class Funcs, auto Member, class NameTag, class Dev,
          class HLocal, class HRt>
struct Slot<Tag_LOCAL, Access, Funcs, Member, NameTag,
            void (APIENTRY *)(Dev, HLocal, HRt)>
{
   static void APIENTRY Call(Dev hDevice, HLocal hLocal, HRt hRt)
   {
      static unsigned log_count;
      WriteLocalHandle<Access>(Access::FromHandle(hDevice), NameTag::Get(), hLocal,
                               hRt, IsResourceCreate<NameTag>::value, &log_count);
   }

   static constexpr void (APIENTRY *Value)(Dev, HLocal, HRt) = &Call;
};

template <class Access, class Funcs, auto Member, class NameTag, class Dev,
          class HLocal>
struct Slot<Tag_LOCAL, Access, Funcs, Member, NameTag,
            void (APIENTRY *)(Dev, HLocal)>
{
   static void APIENTRY Call(Dev hDevice, HLocal hLocal)
   {
      /* 本地句柄的销毁不碰立即上下文对象，也不释放句柄区（内存由运行时回收）；
       * 登记项随上下文一起放。 */
      (void)hDevice;
      (void)hLocal;
   }

   static constexpr void (APIENTRY *Value)(Dev, HLocal) = &Call;
};

/* 占位与原因桩的三类：写一行原因，经本上下文报错，按返回值类型给失败值。 */
template <class Tag>
inline const char *StubReason();

template <>
inline const char *
StubReason<Tag_CMDLIST>()
{
   return "command lists are not recorded or replayed yet";
}

template <>
inline const char *
StubReason<Tag_DEVICE>()
{
   return "device-level entry is not available on a deferred context";
}

template <>
inline const char *
StubReason<Tag_RECORD>()
{
   return "this entry is not recorded yet";
}

template <class Tag>
inline HRESULT StubError();

template <>
inline HRESULT
StubError<Tag_CMDLIST>()
{
   /* CreateCommandList 与 CommandListExecute 只允许 E_OUTOFMEMORY 与
    * D3DDDIERR_DEVICEREMOVED，别的码被运行时当作致命错误。 */
   return E_OUTOFMEMORY;
}

template <>
inline HRESULT
StubError<Tag_DEVICE>()
{
   return E_INVALIDARG;
}

template <>
inline HRESULT
StubError<Tag_RECORD>()
{
   return E_NOTIMPL;
}

template <class Tag, class R>
struct StubResult
{
   static R Get()
   {
      if constexpr (std::is_same<R, HRESULT>::value)
         return StubError<Tag>();
      else
         return R();
   }
};

template <class Tag, class Access, class Funcs, auto Member, class NameTag,
          class R, class... A>
struct StubSlot
{
   static R APIENTRY Call(A... args)
   {
      static unsigned log_count;
      DeferredContext *pCtx = Access::FromHandle(FirstArg(args...));

      Access::Log(pCtx, NameTag::Get(), StubReason<Tag>(), &log_count);
      Access::ReportError(pCtx, StubError<Tag>());
      return StubResult<Tag, R>::Get();
   }

   static constexpr R (APIENTRY *Value)(A...) = &Call;
};

template <class Access, class Funcs, auto Member, class NameTag, class R, class... A>
struct Slot<Tag_CMDLIST, Access, Funcs, Member, NameTag, R (APIENTRY *)(A...)>
   : StubSlot<Tag_CMDLIST, Access, Funcs, Member, NameTag, R, A...>
{
};

template <class Access, class Funcs, auto Member, class NameTag, class R, class... A>
struct Slot<Tag_RECORD, Access, Funcs, Member, NameTag, R (APIENTRY *)(A...)>
   : StubSlot<Tag_RECORD, Access, Funcs, Member, NameTag, R, A...>
{
};

/* 设备级一类里运行时确实会在延迟上下文上调的两项：照收、不报错。
 * - pfnRelocateDeviceFuncs 通知驱动函数表搬到了新位置 [参考: ext-src/
 *   windows-driver-docs-ddi/wdk-ddi-src/content/d3d10umddi/
 *   nc-d3d10umddi-pfnd3d10ddi_relocatedevicefuncs.md]。延迟上下文的表由运行时
 *   持有，本驱动建表之后不再改写它，也不记表的地址，所以没有要跟着搬的东西。
 * - pfnSetShaderCacheSession 把着色器缓存会话交给上下文 [参考: 同目录
 *   nc-d3d10umddi-pfnd3dwddm2_2ddi_set_shadercache_session.md]。延迟上下文上的
 *   着色器建法只开本地句柄、不编译，会话用不上。
 * 开发板实测：运行时建好延迟上下文后先调 pfnSetShaderCacheSession、再调
 * pfnRelocateDeviceFuncs。报 E_INVALIDARG 不是延迟上下文允许的码（只允许
 * E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED [参考: ext-src/windows-driver-docs/
 * windows-driver-docs-pr/display/using-context-local-ddi-handles.md:71]），
 * 运行时随即放弃这个上下文，FinishCommandList 失败（0x887A0020）并移除设备。 */
template <class NameTag>
struct AcceptedOnDeferred : std::false_type {};

template <>
struct AcceptedOnDeferred<NameTag_pfnRelocateDeviceFuncs> : std::true_type {};

template <>
struct AcceptedOnDeferred<NameTag_pfnSetShaderCacheSession> : std::true_type {};

template <class Access, class Funcs, auto Member, class NameTag, class... A>
struct AcceptSlot
{
   static void APIENTRY Call(A... args)
   {
      static unsigned log_count;
      DeferredContext *pCtx = Access::FromHandle(FirstArg(args...));

      Access::Log(pCtx, NameTag::Get(),
                  "accepted on a deferred context; nothing to do", &log_count);
   }

   static constexpr void (APIENTRY *Value)(A...) = &Call;
};

template <class Access, class Funcs, auto Member, class NameTag, class R, class... A>
struct DeviceSlot : StubSlot<Tag_DEVICE, Access, Funcs, Member, NameTag, R, A...>
{
};

template <class Access, class Funcs, auto Member, class NameTag, class... A>
struct DeviceSlot<Access, Funcs, Member, NameTag, void, A...>
   : std::conditional_t<AcceptedOnDeferred<NameTag>::value,
                        AcceptSlot<Access, Funcs, Member, NameTag, A...>,
                        StubSlot<Tag_DEVICE, Access, Funcs, Member, NameTag, void,
                                 A...>>
{
};

template <class Access, class Funcs, auto Member, class NameTag, class R, class... A>
struct Slot<Tag_DEVICE, Access, Funcs, Member, NameTag, R (APIENTRY *)(A...)>
   : DeviceSlot<Access, Funcs, Member, NameTag, R, A...>
{
};

/* 各版接口的表在 D3D11DDIARG_CREATEDEFERREDCONTEXT 的同一个 union 里，按表类型取
 * 对应的成员（union 里的名字与接口档一一对应）。 */
inline D3D11_1DDI_DEVICEFUNCS *
ContextTable(D3D11_1DDI_DEVICEFUNCS *, const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   return pArgs->p11_1ContextFuncs;
}

inline D3DWDDM1_3DDI_DEVICEFUNCS *
ContextTable(D3DWDDM1_3DDI_DEVICEFUNCS *, const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   return pArgs->pWDDM1_3ContextFuncs;
}

inline D3DWDDM2_0DDI_DEVICEFUNCS *
ContextTable(D3DWDDM2_0DDI_DEVICEFUNCS *, const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   return pArgs->pWDDM2_0ContextFuncs;
}

inline D3DWDDM2_1DDI_DEVICEFUNCS *
ContextTable(D3DWDDM2_1DDI_DEVICEFUNCS *, const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   return pArgs->pWDDM2_1ContextFuncs;
}

inline D3DWDDM2_2DDI_DEVICEFUNCS *
ContextTable(D3DWDDM2_2DDI_DEVICEFUNCS *, const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   return pArgs->pWDDM2_2ContextFuncs;
}

inline D3DWDDM2_6DDI_DEVICEFUNCS *
ContextTable(D3DWDDM2_6DDI_DEVICEFUNCS *, const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
{
   return pArgs->pWDDM2_6ContextFuncs;
}

template <class Access, class Funcs>
inline void
FillContextTable(Funcs *pTable, DeferredContext *pCtx);

/* 本层实现的两项命令列表入口：销毁本上下文、清状态后重新录制。本层不认识录制
 * 流，驱动的整张表里这两项由上层换掉：pfnDestroyDevice 换成 CommandList.h 的
 * DestroyContext（连录制流一起放），pfnRecycleCreateDeferredContext 换成
 * DeferredContext.cpp 里重填整张表的版本。 */
template <class Access, class Funcs>
struct ContextControl
{
   static void APIENTRY Destroy(D3D10DDI_HDEVICE hDevice)
   {
      static unsigned log_count;
      DeferredContext *pCtx = Access::FromHandle(hDevice);

      if (pCtx == NULL)
         return;
      Access::Log(pCtx, "pfnDestroyDevice", "destroying the deferred context",
                  &log_count);
      ResetContext(pCtx);
   }

   static HRESULT APIENTRY RecycleCreate(
      D3D10DDI_HDEVICE hDevice,
      const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs)
   {
      DeferredContext *pCtx = Access::FromHandle(hDevice);
      static unsigned log_count;

      if (pCtx == NULL || pArgs == NULL) {
         char why[128];
         snprintf(why, sizeof why, "context=%p args=%p: missing deferred context "
                  "or arguments", (void *)pCtx, (const void *)pArgs);
         Access::Log(pCtx, "pfnRecycleCreateDeferredContext", why, &log_count);
         return E_OUTOFMEMORY;
      }

      /* 回收重建在任何状态下都合法，DcStateTransition
       * 只对表外的状态回非法。 */
      d3d10umd_thread::DcStateAnswer answer = d3d10umd_thread::DcStateTransition(
         pCtx->state, d3d10umd_thread::DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT);

      if (!answer.legal) {
         char why[192];
         snprintf(why, sizeof why, "state=%d event=%s: %s; the context is reset "
                  "anyway", (int)pCtx->state,
                  d3d10umd_thread::DcEventName(
                     d3d10umd_thread::DC_EVENT_RECYCLE_CREATE_DEFERRED_CONTEXT),
                  answer.reason);
         Access::Log(pCtx, "pfnRecycleCreateDeferredContext", why, &log_count);
      }

      /* 运行时在回收之前已经关闭全部本地句柄，登记表可以清空。 */
      LocalResourceFreeAll(pCtx);
      pCtx->state = d3d10umd_thread::DC_STATE_RECORDING;
      pCtx->hRTCoreLayer = pArgs->hRTCoreLayer;
      pCtx->um_callbacks = pArgs->p11UMCallbacks;
      FillContextTable<Access, Funcs>(ContextTable((Funcs *)nullptr, pArgs), pCtx);
      return S_OK;
   }
};

/* 按分类填满一张表。先整表清零（排除类是空槽），再按 DdiTable26.h 的成员表逐项
 * 填；短表里没有的成员跳过。表指针由运行时给，本层只写不换。 */
template <class Access, class Funcs>
inline void
FillContextTable(Funcs *pTable, DeferredContext *pCtx)
{   if (pTable == NULL)
      return;

   memset(pTable, 0, sizeof *pTable);

#define D3D10UMD_DC_FILL(Name, Pfn, Kind)                                      \
   if constexpr (Has_##Name<Funcs>::value) {                                    \
      pTable->Name = Slot<Tag_##Kind, Access, Funcs, &Funcs::Name,              \
                          NameTag_##Name,                                      \
                          typename MemberPfn<decltype(&Funcs::Name)>::type>::Value; \
   }
   D3D10UMD_DDI_TABLE26(D3D10UMD_DC_FILL)
#undef D3D10UMD_DC_FILL

   /* 命令列表一类里的这两项由本层实现（hDevice 是延迟上下文的句柄）；其余七项
    * 是上面的占位。 */
   if constexpr (Has_pfnDestroyDevice<Funcs>::value)
      pTable->pfnDestroyDevice = &ContextControl<Access, Funcs>::Destroy;
   if constexpr (Has_pfnRecycleCreateDeferredContext<Funcs>::value)
      pTable->pfnRecycleCreateDeferredContext =
         &ContextControl<Access, Funcs>::RecycleCreate;
}

/* ---- 立即上下文的入口 ------------------------------------------------------- */

/* 这五个入口由立即上下文的表调（hDevice 是立即上下文）。由 Device.cpp 填表时接
 * 进对应的槽；CalcPrivate 与 Check 两类按 WDK 页的规定不取设备锁。 */
SIZE_T APIENTRY DcCalcPrivateDeferredContextSize(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CALCPRIVATEDEFERREDCONTEXTSIZE *pArgs);

void APIENTRY DcCreateDeferredContext(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs);

HRESULT APIENTRY DcRecycleCreateDeferredContext(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATEDEFERREDCONTEXT *pArgs);

void APIENTRY DcCheckDeferredContextHandleSizes(
   D3D10DDI_HDEVICE hDevice,
   UINT *pHSizes,
   D3D11DDI_HANDLESIZE *pHandleSizes);

SIZE_T APIENTRY DcCalcDeferredContextHandleSize(
   D3D10DDI_HDEVICE hDevice,
   D3D11DDI_HANDLETYPE HandleType,
   void *pHandle);

} /* namespace d3d10umd_dc */

#endif /* D3D10UMD_DEFERRED_CONTEXT_H */
