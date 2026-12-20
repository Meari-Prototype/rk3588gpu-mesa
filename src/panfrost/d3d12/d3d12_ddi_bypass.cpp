/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 0114 档命令列表表的应用句柄入口（模块文档
 * rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 的"应用句柄入口"一节）。
 *
 * 运行时把交给应用的命令列表等对象的指针改成"表指针 + 驱动对象指针"的头
 * （D3D12DDI_RUNTIME_BYPASS_HEADER），应用直接调用驱动时入口收到的是应用对象
 * 的句柄，不是驱动句柄。39 个换型项（D3D12_DDI_COMMAND_LIST_0114_CHANGED，名
 * 单由 gen_ddi_members.py 按 0114 版与基表 0108 版逐项比较算出）各由模板
 * ddi_bypass_entry 生成一个入口：先把命令列表句柄与参数里的三个对象句柄换成
 * 驱动句柄，再调用快照里同一槽位的现有函数。
 *
 * 句柄换算直接调用头文件的四个 inline 函数（GetDriverCommandListHandle 等，
 * [SDK: d3d12umddi.h 的 0114 一节]）。C++ 下 inline 函数是外部链接的 COMDAT，多个
 * 翻译单元各包含一份不冲突；单测另做同样的换算来核对入口。根签名的换算对空头
 * 交空句柄（头文件的算法），管线状态与状态对象遇到空头会解引用空指针，运行时不
 * 会这样调用，本文件不加防御（[参考: DirectX-Specs/d3d/D3D12RuntimeBypass.md:275-277]行）。
 *
 * pfnOMSetDepthBounds 单独特化：应用直接调用时运行时不做 NaN 到 0 的换算，入口
 * 自己把 NaN 的 Min、Max 各自换成 0（[参考: DirectX-Specs/d3d/D3D12RuntimeBypass.md:187-189]* 行）。
 *
 * 基表同一槽位的函数从进程内的快照 ddi_bypass_base 取。区函数装的函数在各自
 * 文件里是 static，按名调用不到；快照由 d3d12_ddi_bypass_snapshot 写入，填
 * 0114 档的命令列表表时每次写入同一组值，运行时拿到表之前入口不会被调用。
 *
 * 日志：每个入口第一次被调用时写一行 "runtime bypass entry first used: <成员
 * 名>"，之后只读一个原子标志，不再计时也不计数（录制是热路径，不查"只写一次"
 * 登记表，也不进汇总行）。
 *
 * 文档：D12-LOAD-DDI
 */

#include "d3d12_ddi_bypass.h"

#include "d3d12_ddi_members.h"
#include "d3d12_log.h"

#include <atomic>
#include <cmath>
#include <string.h>

namespace {

/* 进程内的命令列表基表快照：0114 版的前 36 项与基表 0108 版同型（成员名与
 * 函数指针类型都相同），39 个换型项的入口从本快照的同一槽位调用现有函数。 */
D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 ddi_bypass_base;

/* 生成脚本算出的三类名单各有几项：换型项 39 个、同型项 36 个、新增项 0 个，
 * 合计即基表的 75 项。名单与结构不一致时编译失败。 */
#define DDI_COUNT(member, index) +1
constexpr unsigned ddi_bypass_same_count =
   0 D3D12_DDI_COMMAND_LIST_0114_SAME(DDI_COUNT);
constexpr unsigned ddi_bypass_changed_count =
   0 D3D12_DDI_COMMAND_LIST_0114_CHANGED(DDI_COUNT);
constexpr unsigned ddi_bypass_new_count =
   0 D3D12_DDI_COMMAND_LIST_0114_NEW(DDI_COUNT);
#undef DDI_COUNT

static_assert(ddi_bypass_changed_count == 39,
              "the 0114 command list table has 39 application handle entries");
static_assert(ddi_bypass_same_count == 36,
              "the 0114 command list table has 36 entries of the same type");
static_assert(ddi_bypass_new_count == 0,
              "the 0114 command list table adds no entry");
static_assert(ddi_bypass_same_count + ddi_bypass_changed_count +
                 ddi_bypass_new_count == D3D12_DDI_COMMAND_LIST_MEMBER_COUNT,
              "the 0114 member lists do not cover the base table");
static_assert(sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114) ==
                 sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108),
              "the 0114 command list table has a different size than 0108");

/* 入口日志里的成员名。名单的序号即表内下标，也是基表同一项的下标。 */
const char *
ddi_bypass_member_name(unsigned slot)
{
   switch (slot) {
#define DDI_NAME(member, index)                                              \
   case index:                                                               \
      return #member;
      D3D12_DDI_COMMAND_LIST_0114_CHANGED(DDI_NAME)
#undef DDI_NAME
   default:
      return "unknown";
   }
}

/* 入口第一次被调用时写一行。标志按入口各一个（函数模板的静态局部变量按实例
 * 区分），之后每次只读它一次；两次调用可能来自不同命令列表的线程，用原子操作
 * 读写，并发晚到的一次仍可能写出第二行，但不会读到半写的值。 */
template <int Slot>
void
ddi_bypass_log_first()
{
   static std::atomic<bool> logged{false};

   if (logged.load(std::memory_order_relaxed))
      return;
   logged.store(true, std::memory_order_relaxed);
   d3d12_log("runtime bypass entry first used: %s",
             ddi_bypass_member_name(Slot));
}

/* 参数的换算：应用对象句柄换成头文件同一算法给出的驱动句柄，其余原样。四个
 * 具体重载写在通用模板之前，重载决议会先选中它们。 */
inline D3D12DDI_HCOMMANDLIST
ddi_bypass_arg(D3D12DDI_API_HCOMMANDLIST handle)
{
   return GetDriverCommandListHandle(handle);
}

inline D3D12DDI_HPIPELINESTATE
ddi_bypass_arg(D3D12DDI_API_HPIPELINESTATE handle)
{
   return GetDriverPipelineStateHandle(handle);
}

inline D3D12DDI_HSTATEOBJECT_0054
ddi_bypass_arg(D3D12DDI_API_HSTATEOBJECT handle)
{
   return GetDriverStateObjectHandle(handle);
}

inline D3D12DDI_HROOTSIGNATURE
ddi_bypass_arg(D3D12DDI_API_HROOTSIGNATURE handle)
{
   return GetDriverRootSignatureHandle(handle);
}

template <typename T>
inline T
ddi_bypass_arg(T value)
{
   return value;
}

/* 入口：对 0114 版成员的函数指针类型做偏特化。BaseMember 是基表同一槽位的成
 * 员指针，换型入口经它调用现有函数；换算后的实参类型与基表原型不合时编译失
 * 败。 */
template <typename Fn, int Slot, auto BaseMember>
struct ddi_bypass_entry;

template <int Slot, auto BaseMember, typename... Args>
struct ddi_bypass_entry<VOID (APIENTRY *)(D3D12DDI_API_HCOMMANDLIST, Args...),
                        Slot, BaseMember> {
   static VOID APIENTRY
   run(D3D12DDI_API_HCOMMANDLIST hCommandList, Args... args)
   {
      ddi_bypass_log_first<Slot>();
      (ddi_bypass_base.*BaseMember)(ddi_bypass_arg(hCommandList),
                                    ddi_bypass_arg(args)...);
   }

   static constexpr VOID (APIENTRY *value)(D3D12DDI_API_HCOMMANDLIST,
                                           Args...) = &run;
};

/* pfnOMSetDepthBounds：NaN 的 Min、Max 各自换成 0 再转调。这一形状比通用的
 * 函数指针形状更特殊，匹配时优先选中。 */
template <int Slot, auto BaseMember>
struct ddi_bypass_entry<VOID (APIENTRY *)(D3D12DDI_API_HCOMMANDLIST, FLOAT,
                                          FLOAT), Slot, BaseMember> {
   static VOID APIENTRY
   run(D3D12DDI_API_HCOMMANDLIST hCommandList, FLOAT min, FLOAT max)
   {
      ddi_bypass_log_first<Slot>();
      if (std::isnan(min))
         min = 0.0f;
      if (std::isnan(max))
         max = 0.0f;
      (ddi_bypass_base.*BaseMember)(ddi_bypass_arg(hCommandList), min, max);
   }

   static constexpr VOID (APIENTRY *value)(D3D12DDI_API_HCOMMANDLIST, FLOAT,
                                           FLOAT) = &run;
};

} /* namespace */

extern "C" void
d3d12_ddi_bypass_snapshot(const D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *base)
{
   if (base == nullptr)
      return;
   memcpy(&ddi_bypass_base, base, sizeof(ddi_bypass_base));
}

extern "C" void
d3d12_ddi_bypass_fill_0114(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114 *target,
                           const D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *base)
{
   if (target == nullptr || base == nullptr)
      return;
   /* 同型项：成员名与函数指针类型都与基表同一下标相同，逐项赋值。 */
#define DDI_SAME(member, index) target->member = base->member;
   D3D12_DDI_COMMAND_LIST_0114_SAME(DDI_SAME)
#undef DDI_SAME
   /* 换型项：装本文件的入口，入口从快照调用基表同一槽位。 */
#define DDI_CHANGED(member, index)                                           \
   target->member =                                                          \
      ddi_bypass_entry<decltype(target->member), index,                      \
                       &D3D12DDI_COMMAND_LIST_FUNCS_3D_0108::member>::value;
   D3D12_DDI_COMMAND_LIST_0114_CHANGED(DDI_CHANGED)
#undef DDI_CHANGED
   /* 新增项：0114 版没有。 */
#define DDI_NEW(member, index) target->member = nullptr;
   D3D12_DDI_COMMAND_LIST_0114_NEW(DDI_NEW)
#undef DDI_NEW
}
