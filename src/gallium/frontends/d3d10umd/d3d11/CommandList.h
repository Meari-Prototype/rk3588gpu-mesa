/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * CommandList.h --
 *    命令列表对象、执行、嵌套与回收。
 *
 *    一、命令列表句柄的形态
 *    本驱动按"命令列表句柄一律是立即上下文的句柄"理解：创建、销毁、回收与执行收到的
 *    hCommandList 都是立即上下文为命令列表分配的私有区（大小由
 *    CalcPrivateCommandListSize 报）。依据：WDK 的 FinishCommandList 伪代码用
 *    IC::pfnCreateCommandList 建列表 [参考:
 *    ext-src/windows-driver-docs/windows-driver-docs-pr/display/
 *    supporting-command-lists.md:86-105]；RecycleCommandList 页写明参数是"An
 *    immediate-context handle to the driver's private data for the command list to
 *    recycle"（延迟上下文表里也没有任何命令列表的 open/create 入口，
 *    D3D11DDIARG_CREATECOMMANDLIST 只有 hDeferredContext 一项）。
 *    上下文本地的命令列表句柄（D3D11DDI_HT_COMMANDLIST，大小由
 *    CalcDeferredContextHandleSize 报）仍按 20 类各报 sizeof(void*)，但驱动不使用那块
 *    区：运行时若真把本地句柄交给执行入口，登记表里查不到，见第三节。
 *
 *    二、命令列表对象与共享体
 *    命令列表对象就地建在运行时给的私有区上（CalcPrivateCommandListSize 报
 *    sizeof(CommandList)）。录制流（DcRecord.h）在交出时从延迟上下文移进一个堆上的
 *    共享体（ListBody）：命令列表对象自己持一份引用，嵌套它的每个命令列表在录制流
 *    的引用表里再持一份。引用归零时放掉块链与 pipe 引用并释放共享体。
 *    pfnDestroyCommandList 与 pfnRecycleDestroyCommandList 去掉句柄区里的对象自己那
 *    一份引用；子列表仍被别的命令列表持有时共享体活着，父列表的重放仍然读它。
 *
 *    三、登记表
 *    进程内一张表：命令列表句柄区指针 → 命令列表对象，另记能否执行。创建时登记、
 *    交出后可执行；轻量销毁与回收只把项标成不可执行，句柄区留着等回收重建或销毁；
 *    销毁时删项。执行入口先用它核对：
 *    - 查得到：立即上下文上按录制流重放；延迟上下文上录一条"执行子列表"记录并持住
 *      子列表的共享体，重放时递归；
 *    - 查不到：写一行原因（句柄值、登记条数、"not a command list created on this
 *      immediate context"），按空列表执行、不报错。CommandListExecute 只允许
 *      E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED，别的码被运行时当作致命错误；因此
 *      运行时若真传上下文本地句柄，也只是嵌套执行无效并在日志与探针上显现，不会读
 *      野指针。
 *    登记表用 SRWLOCK 保护，只在查表与增删项时取锁；不碰 pipe、不调运行时回调。
 *    创建与销毁是自由线程入口 [参考: supporting-command-lists.md:73]。
 *
 *    四、清空状态
 *    D3D11 的 ClearState 在驱动接口上没有单独入口（D3D11_1DDI_DEVICEFUNCS 里没有
 *    ClearState，本构建的 WDK 头 d3d10umddi.h 里也找不到该名），驱动自己把各槽位
 *    设回缺省。ClearStateEquivalent 按立即上下文的原实现表逐项设空：各阶段的着色器、
 *    资源、采样器与常量缓冲，输入布局、顶点与索引缓冲与拓扑，流输出目标，渲染目标与
 *    深度模板视图，UAV，状态对象，视口与裁剪矩形，谓词，文本过滤尺寸。槽数取 D3D11
 *    的上限 [SDK: um/d3d11.h 的 D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT = 128、
 *    D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT = 16、
 *    D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT = 14、
 *    D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT = 32、D3D11_SO_BUFFER_SLOT_COUNT = 4、
 *    D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT = 8、
 *    D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE = 16]。可读写资源的
 *    槽数随设备的功能等级不同，由调用方按设备给出：11_0 及以下为 8
 *    [SDK: um/d3d11.h 的 D3D11_PS_CS_UAV_REGISTER_COUNT]，11_1 为 64
 *    [SDK: um/d3d11.h 的 D3D11_1_UAV_SLOT_COUNT]（UavBindPolicy.h 的
 *    SlotsForPipelineLevel）。按 8 清时 11_1 设备上 8～63 号槽留着命令列表里绑的
 *    视图，执行之后的绘制与派发仍会写它们；按 64 清时 11_0 设备上的两个绑定入口
 *    会把个数钳到 8 并写一行钳位日志。
 *    立即上下文执行命令列表时前后各做一次（运行时实测：执行前运行时自己在立即上下文
 *    上逐项设空，执行后 FALSE 停空、TRUE 设回）。延迟上下文上执行子列表时在子列表的
 *    记录前后各做一次（功能规格 6.3.7 节：与立即上下文上执行一样有隐式清状态）。
 *
 *    五、内存不足
 *    pfnCreateCommandList 只经延迟上下文自己的 pfnSetErrorCb 报 E_OUTOFMEMORY
 *    （该入口没有返回值）；pfnRecycleCreateCommandList 以返回值报 [参考:
 *    supporting-command-lists.md:67]。报错时句柄不登记，运行时不再调销毁入口。
 *
 *    六、单测
 *    本头的逻辑不碰 Device 的成员：日志、报错与从 hDevice 取上下文由模板参数 Access
 *    给出，驱动用 DcRecord.h 的 DriverAccess，单测用假的。单测见 CommandList_test.cpp。
 * 文档：D11-OPT-THRD
 */

#ifndef D3D10UMD_COMMAND_LIST_H
#define D3D10UMD_COMMAND_LIST_H

/* D3D10DDI_H* 与 D3D11DDI_H* 句柄、D3D11DDIARG_CREATECOMMANDLIST。 */
#include <windows.h>
#include <winddk_compat.h>
#include <d3d10_1.h>
#include <d3d10umddi.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <type_traits>

#include "DcRecord.h"
#include "DeferredContext.h"

/* 立即上下文的设备（State.h）。本头只存它的指针，不读成员。 */
struct Device;

namespace d3d10umd_cl {

using d3d10umd_dc::DeferredContext;

/* ---- 命令列表对象与共享体 --------------------------------------------------- */

/* 一条已经结束的录制流。命令列表对象持一份引用，嵌套它的每个命令列表各持一份
 * （记在各自的录制流引用表里，释放函数是 ReleaseBodyRef）。refs 可能被几个线程
 * 同时增减（父列表在另一个线程上放引用），所以只经 Interlocked* 访问。 */
struct ListBody
{
   LONG refs;
   d3d10umd_record::RecordStream stream;
};

/* 命令列表对象。body 是共享体；轻量销毁后本对象仍指向保留下来的块链（recycled
 * 为真），等回收重建或销毁时再放。 */
struct CommandList
{
   Device *device;
   D3D11DDI_HRTCOMMANDLIST hRt;   /* 建列表时运行时给的回调句柄，只记录在日志里 */
   ListBody *body;
   unsigned region_bytes;
   bool recycled;
};

/* 新建的共享体自带本对象那一份引用。刚分配、还没有别人看到，仍按互锁写，免去
 * 这份文件里两种访问混用。 */
inline ListBody *
BodyAlloc()
{
   ListBody *body = (ListBody *)calloc(1, sizeof *body);

   if (body != NULL)
      InterlockedExchange(&body->refs, 1);
   return body;
}

inline void
BodyAddRef(ListBody *body)
{
   InterlockedIncrement(&body->refs);
}

/* 引用归零时放掉录制流（块链、pipe 引用与切片表）并释放共享体。 */
inline void
BodyDropRef(ListBody *body)
{
   if (InterlockedDecrement(&body->refs) == 0) {
      d3d10umd_record::StreamClear(&body->stream);
      free(body);
   }
}

/* 录制流引用表里的释放函数（嵌套记录持子列表的共享体）。 */
inline void
ReleaseBodyRef(void *object)
{
   BodyDropRef((ListBody *)object);
}

/* 只放引用、保留块链：轻量销毁的路径。调用前共享体的引用必须只剩本对象那一份，
 * 调用方（DropBody）已经用比较交换把它降到 0，这里不再动 refs，也不释放共享体。 */
inline void
ReleaseHoldsKeepBlocks(ListBody *body)
{
   d3d10umd_record::RecordStream &stream = body->stream;
   d3d10umd_record::RecordBlock *block;

   for (unsigned i = 0; i < stream.holds_count; ++i)
      stream.holds[i].release(stream.holds[i].object);
   stream.holds_count = 0;

   free(stream.slices);
   stream.slices = NULL;
   stream.slices_count = 0;
   stream.slices_capacity = 0;

   for (block = stream.first; block != NULL; block = block->next)
      block->used = 0;
   stream.used = 0;
   stream.records = 0;
   stream.last = stream.first;
}

/* 回收重建与销毁时放掉轻量销毁留下的块链（引用已在轻量销毁时放完）。共享体仍被
 * 父列表持有时只减本对象那一份引用。 */
inline void
FreeKeptBody(CommandList *list)
{
   ListBody *body = list->body;

   if (body == NULL)
      return;
   /* 原子读：父列表那一份可能正在另一个线程上增删。 */
   if (InterlockedCompareExchange(&body->refs, 0, 0) == 0) {
      d3d10umd_record::StreamClear(&body->stream);
      free(body);
   } else {
      BodyDropRef(body);
   }
   list->body = NULL;
   list->recycled = false;
}

/* 放掉本对象的那一份引用与块链。keep_blocks 为真时只放引用（共享体的引用只剩本
 * 对象那一份时保留块链）；为假时放掉引用，归零的共享体连同块链一起释放。
 * 共享体仍被父列表持有时只减引用，块链与 pipe 引用由最后一个持有人放。
 * 轻量销毁保留下的块链（recycled）直接释放：引用已在轻量销毁时放完。
 *
 * 保留的判定用一次比较交换：refs 为 1 时同时把它清成 0，本对象即独占共享体。
 * 判定与清零分成两步时，父列表在另一个线程上的减引用可以插在中间，两个线程都
 * 以为自己该收尾。比较失败说明还有别人持着，走减引用的路。 */
inline void
DropBody(CommandList *list, bool keep_blocks)
{
   ListBody *body = list->body;

   if (body == NULL)
      return;
   if (list->recycled) {
      FreeKeptBody(list);
      return;
   }
   if (keep_blocks && InterlockedCompareExchange(&body->refs, 0, 1) == 1) {
      ReleaseHoldsKeepBlocks(body);
      list->body = body;
      list->recycled = true;
      return;
   }
   BodyDropRef(body);
   list->body = NULL;
   list->recycled = false;
}

/* ---- 登记表 ----------------------------------------------------------------- */

/* 一项：命令列表句柄区指针、命令列表对象、能否执行（交出后为真；轻量销毁与回收
 * 之后为假，句柄区留着等回收重建或销毁）。 */
struct ListEntry
{
   const void *region;
   CommandList *list;
   bool executable;
};

/* 进程内一张表，SRWLOCK 保护。静态对象的构造在第一次使用时完成（取锁与建表都在
 * 构造里做，之后只增删项）。 */
struct Registry
{
   SRWLOCK lock;
   ListEntry *entries;
   unsigned count;
   unsigned capacity;

   Registry() : lock(), entries(NULL), count(0), capacity(0)
   {
      InitializeSRWLock(&lock);
   }
};

inline Registry &
RegistryOf()
{
   static Registry registry;

   return registry;
}

struct RegistryGuard
{
   RegistryGuard() { AcquireSRWLockExclusive(&RegistryOf().lock); }
   ~RegistryGuard() { ReleaseSRWLockExclusive(&RegistryOf().lock); }

   RegistryGuard(const RegistryGuard &) = delete;
   RegistryGuard &operator=(const RegistryGuard &) = delete;
};

/* 取一项；executable_only 为真时只返回可以执行的。返回的指针在放锁之后使用：
 * 运行时保证执行期间应用不释放同一个命令列表（API 对执行中的列表持引用）。 */
inline CommandList *
ListFind(const void *region, bool executable_only)
{
   Registry &registry = RegistryOf();
   RegistryGuard guard;

   for (unsigned i = 0; i < registry.count; ++i) {
      if (registry.entries[i].region != region)
         continue;
      if (executable_only && !registry.entries[i].executable)
         return NULL;
      return registry.entries[i].list;
   }
   return NULL;
}

/* 登记一项（同一个句柄区有一项时就地改写）。返回 false 表示登记表分配不出来。 */
inline bool
ListPut(const void *region, CommandList *list)
{
   Registry &registry = RegistryOf();
   RegistryGuard guard;

   for (unsigned i = 0; i < registry.count; ++i) {
      if (registry.entries[i].region == region) {
         registry.entries[i].list = list;
         registry.entries[i].executable = true;
         return true;
      }
   }

   if (registry.count == registry.capacity) {
      unsigned capacity = registry.capacity * 2u;
      ListEntry *entries;

      if (capacity == 0)
         capacity = 16u;
      entries = (ListEntry *)realloc(registry.entries,
                                     (size_t)capacity * sizeof(ListEntry));
      if (entries == NULL)
         return false;
      registry.entries = entries;
      registry.capacity = capacity;
   }
   registry.entries[registry.count].region = region;
   registry.entries[registry.count].list = list;
   registry.entries[registry.count].executable = true;
   ++registry.count;
   return true;
}

/* 把一项标成不可执行（轻量销毁与回收之后）。 */
inline void
ListMarkUnexecutable(const void *region)
{
   Registry &registry = RegistryOf();
   RegistryGuard guard;

   for (unsigned i = 0; i < registry.count; ++i) {
      if (registry.entries[i].region == region) {
         registry.entries[i].executable = false;
         return;
      }
   }
}

/* 删一项（销毁之后）。 */
inline void
ListErase(const void *region)
{
   Registry &registry = RegistryOf();
   RegistryGuard guard;

   for (unsigned i = 0; i < registry.count; ++i) {
      if (registry.entries[i].region != region)
         continue;
      registry.entries[i] = registry.entries[registry.count - 1u];
      --registry.count;
      return;
   }
}

/* 登记条数，只用于日志与作为最后的处理判定的原因行。 */
inline unsigned
ListCount()
{
   Registry &registry = RegistryOf();
   RegistryGuard guard;

   return registry.count;
}

/* ---- 立即上下文的清空状态 --------------------------------------------------- */

/* 槽位上限取 D3D11 的取值（见文件头第四节）。可读写资源的槽数按设备给出，
 * kUnorderedAccessSlotsMax 是它的上限（11_1 的 64），只用来开全零数组。 */
static const unsigned kSrvSlots = 128u;
static const unsigned kSamplerSlots = 16u;
static const unsigned kConstantBufferSlots = 14u;
static const unsigned kIAVertexBufferSlots = 32u;
static const unsigned kStreamOutputSlots = 4u;
static const unsigned kUnorderedAccessSlotsMax = 64u;
static const unsigned kViewportSlots = 16u;

/* 把立即上下文的原实现表（设备接口那一版的类型）上的绑定设回缺省。空句柄与全零的
 * 数组按各入口的约定表示"没有"；数组的项数取 D3D11 的上限，各入口按设备支持的槽数
 * 自行钳制。可读写资源的槽数 uav_slots 由调用方按设备的功能等级给出（8 或 64），
 * 输出合并与计算两侧都清这么多槽；超过 64 时按 64 清。为空的槽位跳过（表没有填全
 * 时不清它）。 */
template <class Table>
inline void
ClearStateEquivalent(Table *inner, D3D10DDI_HDEVICE hDevice, unsigned uav_slots)
{
   static const D3D10DDI_HSHADERRESOURCEVIEW no_views[kSrvSlots] = {};
   static const D3D10DDI_HSAMPLER no_samplers[kSamplerSlots] = {};
   static const D3D10DDI_HRESOURCE no_buffers[kConstantBufferSlots] = {};
   static const D3D10DDI_HRESOURCE no_vertex_buffers[kIAVertexBufferSlots] = {};
   static const UINT no_vertex_numbers[kIAVertexBufferSlots] = {};
   static const D3D11DDI_HUNORDEREDACCESSVIEW no_uavs[kUnorderedAccessSlotsMax] = {};
   static const FLOAT default_blend_factor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

   if (inner == NULL)
      return;
   if (uav_slots > kUnorderedAccessSlotsMax)
      uav_slots = kUnorderedAccessSlotsMax;

   /* 着色器：空句柄。 */
   if (inner->pfnVsSetShader)
      inner->pfnVsSetShader(hDevice, D3D10DDI_HSHADER{});
   if (inner->pfnPsSetShader)
      inner->pfnPsSetShader(hDevice, D3D10DDI_HSHADER{});
   if (inner->pfnGsSetShader)
      inner->pfnGsSetShader(hDevice, D3D10DDI_HSHADER{});
   if (inner->pfnHsSetShader)
      inner->pfnHsSetShader(hDevice, D3D10DDI_HSHADER{});
   if (inner->pfnDsSetShader)
      inner->pfnDsSetShader(hDevice, D3D10DDI_HSHADER{});
   if (inner->pfnCsSetShader)
      inner->pfnCsSetShader(hDevice, D3D10DDI_HSHADER{});

   /* 各阶段的资源、采样器与常量缓冲。 */
#define D3D10UMD_CL_CLEAR_STAGE(Stage)                                         \
   if (inner->pfn##Stage##SetShaderResources)                                  \
      inner->pfn##Stage##SetShaderResources(hDevice, 0, kSrvSlots, no_views);  \
   if (inner->pfn##Stage##SetSamplers)                                         \
      inner->pfn##Stage##SetSamplers(hDevice, 0, kSamplerSlots, no_samplers);   \
   if (inner->pfn##Stage##SetConstantBuffers)                                  \
      inner->pfn##Stage##SetConstantBuffers(hDevice, 0, kConstantBufferSlots,  \
                                            no_buffers, NULL, NULL);
   D3D10UMD_CL_CLEAR_STAGE(Vs)
   D3D10UMD_CL_CLEAR_STAGE(Ps)
   D3D10UMD_CL_CLEAR_STAGE(Gs)
   D3D10UMD_CL_CLEAR_STAGE(Hs)
   D3D10UMD_CL_CLEAR_STAGE(Ds)
   D3D10UMD_CL_CLEAR_STAGE(Cs)
#undef D3D10UMD_CL_CLEAR_STAGE

   /* 输入装配：输入布局、顶点与索引缓冲、拓扑。 */
   if (inner->pfnIaSetInputLayout)
      inner->pfnIaSetInputLayout(hDevice, D3D10DDI_HELEMENTLAYOUT{});
   if (inner->pfnIaSetVertexBuffers)
      inner->pfnIaSetVertexBuffers(hDevice, 0, kIAVertexBufferSlots,
                                   no_vertex_buffers, no_vertex_numbers,
                                   no_vertex_numbers);
   if (inner->pfnIaSetIndexBuffer)
      inner->pfnIaSetIndexBuffer(hDevice, D3D10DDI_HRESOURCE{},
                                 DXGI_FORMAT_UNKNOWN, 0);
   if (inner->pfnIaSetTopology)
      inner->pfnIaSetTopology(hDevice, D3D10_DDI_PRIMITIVE_TOPOLOGY_UNDEFINED);

   /* 流输出：清掉全部目标。 */
   if (inner->pfnSoSetTargets)
      inner->pfnSoSetTargets(hDevice, 0, kStreamOutputSlots, NULL, NULL);

   /* 渲染目标、深度模板视图与 UAV：清掉全部颜色槽、解绑深度模板视图、清掉全部
    * 可读写资源槽。 */
   if (inner->pfnSetRenderTargets)
      inner->pfnSetRenderTargets(hDevice, NULL, 0, 0,
                                 D3D10DDI_HDEPTHSTENCILVIEW{}, NULL, NULL,
                                 0, 0, 0, uav_slots);
   if (inner->pfnCsSetUnorderedAccessViews)
      inner->pfnCsSetUnorderedAccessViews(hDevice, 0, uav_slots, no_uavs, NULL);

   /* 状态对象。 */
   if (inner->pfnSetBlendState)
      inner->pfnSetBlendState(hDevice, D3D10DDI_HBLENDSTATE{},
                              default_blend_factor, 0xFFFFFFFFu);
   if (inner->pfnSetDepthStencilState)
      inner->pfnSetDepthStencilState(hDevice, D3D10DDI_HDEPTHSTENCILSTATE{}, 0);
   if (inner->pfnSetRasterizerState)
      inner->pfnSetRasterizerState(hDevice, D3D10DDI_HRASTERIZERSTATE{});

   /* 视口与裁剪矩形，谓词，文本过滤尺寸（驱动只支持 1×1）。 */
   if (inner->pfnSetViewports)
      inner->pfnSetViewports(hDevice, 0, kViewportSlots, NULL);
   if (inner->pfnSetScissorRects)
      inner->pfnSetScissorRects(hDevice, 0, kViewportSlots, NULL);
   if (inner->pfnSetPredication)
      inner->pfnSetPredication(hDevice, D3D10DDI_HQUERY{}, FALSE);
   if (inner->pfnSetTextFilterSize)
      inner->pfnSetTextFilterSize(hDevice, 1, 1);
}

/* ---- 重放 ------------------------------------------------------------------- */

/* 嵌套重放：执行子列表的记录在这一位置前后各清一次状态，再递归重放子列表的录制流。
 * 子列表的记录里还有嵌套时，递归用同一个处理者（层数没有上限，见功能规格 6.3.7 节）。
 * uav_slots 是执行它的立即上下文所在设备的可读写资源槽数。 */
template <class Table>
struct SubListReplay
{
   unsigned uav_slots;

   bool
   ReplaySubList(Table *inner, D3D10DDI_HDEVICE hDevice,
                 const d3d10umd_record::RecordStream *child)
   {
      /* 查不到登记句柄时记录是空载荷（按空列表执行）：只做前后两次清空。 */
      ClearStateEquivalent(inner, hDevice, uav_slots);
      if (child != NULL)
         d3d10umd_record::ReplayStream(*child, inner, hDevice, NULL, this);
      ClearStateEquivalent(inner, hDevice, uav_slots);
      return true;
   }
};

/* 立即上下文上执行一条命令列表：清空、按序重放、清空。查不到登记的句柄按空列表
 * 执行（只有前后两次清空），并写一行原因。uav_slots 是设备的可读写资源槽数（按
 * 功能等级取，见 ClearStateEquivalent）。 */
template <class Access, class Table>
inline void
ExecuteList(Table *inner, D3D10DDI_HDEVICE hDevice,
            D3D11DDI_HCOMMANDLIST hCommandList, unsigned uav_slots)
{
   static unsigned log_count;
   char why[224];

   ClearStateEquivalent(inner, hDevice, uav_slots);

   CommandList *list = ListFind(hCommandList.pDrvPrivate, true);

   if (list != NULL && list->body != NULL) {
      bool ok = true;
      SubListReplay<Table> nested = { uav_slots };

      d3d10umd_record::ReplayStream(list->body->stream, inner, hDevice, &ok,
                                    &nested);
      if (!ok) {
         snprintf(why, sizeof why,
                  "hCommandList=%p: the recorded stream holds a record that "
                  "could not be replayed (length or member id)", 
                  hCommandList.pDrvPrivate);
         Access::Log(NULL, "pfnCommandListExecute", why, &log_count);
      }
   } else {
      snprintf(why, sizeof why,
               "hCommandList=%p is not a command list created on this immediate "
               "context (%u registered); executed as an empty list",
               hCommandList.pDrvPrivate, ListCount());
      Access::Log(NULL, "pfnCommandListExecute", why, &log_count);
   }

   ClearStateEquivalent(inner, hDevice, uav_slots);
}

/* ---- 延迟上下文表的命令列表入口 --------------------------------------------- */

/* 七个命令列表成员与延迟上下文的 pfnDestroyDevice（pfnRecycleCreateDeferredContext
 * 由 DeferredContext.cpp 填）。create 与 recycle-create 从
 * pCreateCommandList->hDeferredContext 取延迟上下文：伪代码用立即上下文的表调
 * create，正文说在延迟上下文上调 [参考: supporting-command-lists.md:37、95-97]，
 * 两种调用方用同一个 hDeferredContext 都能定位录制流。销毁与回收只用句柄区，
 * hDevice 是立即上下文还是延迟上下文都不影响。 */
template <class Access>
struct CommandListEntries
{
   static void
   FailList(DeferredContext *pCtx, const char *member, const char *why,
            unsigned *log_count)
   {
      Access::Log(pCtx, member, why, log_count);
      Access::ReportError(pCtx, E_OUTOFMEMORY);
   }

   static void APIENTRY
   Create(D3D10DDI_HDEVICE hDevice,
          const D3D11DDIARG_CREATECOMMANDLIST *pArgs,
          D3D11DDI_HCOMMANDLIST hCommandList,
          D3D11DDI_HRTCOMMANDLIST hRTCommandList)
   {
      static unsigned log_count;
      char why[224];
      DeferredContext *pCtx =
         pArgs != NULL ? Access::FromHandle(pArgs->hDeferredContext) : NULL;
      CommandList *list = (CommandList *)hCommandList.pDrvPrivate;

      (void)hDevice;
      if (pCtx == NULL || list == NULL) {
         snprintf(why, sizeof why,
                  "context=%p region=%p: missing deferred context or command "
                  "list private storage", (void *)pCtx,
                  hCommandList.pDrvPrivate);
         if (pCtx != NULL) {
            FailList(pCtx, "pfnCreateCommandList", why, &log_count);
         } else {
            Access::Log(NULL, "pfnCreateCommandList", why, &log_count);
         }
         return;
      }

      d3d10umd_record::RecordStream *stream =
         d3d10umd_record::StreamOf(pCtx);
      d3d10umd_thread::DcStateAnswer answer = d3d10umd_thread::DcStateTransition(
         pCtx->state, d3d10umd_thread::DC_EVENT_CREATE_COMMAND_LIST);

      if (!answer.legal) {
         snprintf(why, sizeof why,
                  "context=%p state=%s event=%s: %s (the list is created from the "
                  "stream as it is)", (void *)pCtx,
                  d3d10umd_thread::DcStateName(pCtx->state),
                  d3d10umd_thread::DcEventName(
                     d3d10umd_thread::DC_EVENT_CREATE_COMMAND_LIST),
                  answer.reason);
         Access::Log(pCtx, "pfnCreateCommandList", why, &log_count);
      }

      /* 这个句柄区若是回收过的，先用掉保留的块链。 */
      CommandList *previous = ListFind(list, false);

      if (previous == list)
         FreeKeptBody(list);

      if (stream->failed) {
         snprintf(why, sizeof why,
                  "context=%p region=%p: a recording could not be written "
                  "(out of memory); the command list handle stays invalid",
                  (void *)pCtx, hCommandList.pDrvPrivate);
         FailList(pCtx, "pfnCreateCommandList", why, &log_count);
         ListErase(hCommandList.pDrvPrivate);
         return;
      }

      ListBody *body = BodyAlloc();

      if (body == NULL) {
         snprintf(why, sizeof why,
                  "context=%p region=%p: could not allocate the shared body "
                  "(out of memory); the command list handle stays invalid",
                  (void *)pCtx, hCommandList.pDrvPrivate);
         FailList(pCtx, "pfnCreateCommandList", why, &log_count);
         ListErase(hCommandList.pDrvPrivate);
         return;
      }

      memset(list, 0, sizeof *list);
      list->device = pCtx->device;
      list->hRt = hRTCommandList;
      list->region_bytes = (unsigned)sizeof *list;
      list->body = body;
      d3d10umd_record::StreamMove(&body->stream, stream);

      /* 运行时在交出列表之后关闭全部本地句柄，登记表只用于依赖核对，可以清空。 */
      d3d10umd_dc::LocalResourceFreeAll(pCtx);
      pCtx->state = d3d10umd_thread::DC_STATE_FINISHED;

      if (!ListPut(list, list)) {
         /* 登记表分配不出来：块链放掉，句柄不登记（执行时按空列表）。 */
         d3d10umd_record::StreamClear(&body->stream);
         free(body);
         memset(list, 0, sizeof *list);
         snprintf(why, sizeof why,
                  "context=%p region=%p: the command list registry could not "
                  "grow (out of memory); the handle is not registered",
                  (void *)pCtx, hCommandList.pDrvPrivate);
         FailList(pCtx, "pfnCreateCommandList", why, &log_count);
         return;
      }

      snprintf(why, sizeof why,
               "context=%p region=%p: %u records, rt-handle=%p, state=%s",
               (void *)pCtx, hCommandList.pDrvPrivate,
               body->stream.records, hRTCommandList.handle,
               d3d10umd_thread::DcStateName(pCtx->state));
      Access::Log(pCtx, "pfnCreateCommandList", why, &log_count);
   }

   static HRESULT APIENTRY
   RecycleCreate(D3D10DDI_HDEVICE hDevice,
                 const D3D11DDIARG_CREATECOMMANDLIST *pArgs,
                 D3D11DDI_HCOMMANDLIST hCommandList,
                 D3D11DDI_HRTCOMMANDLIST hRTCommandList)
   {
      static unsigned log_count;
      char why[224];
      DeferredContext *pCtx =
         pArgs != NULL ? Access::FromHandle(pArgs->hDeferredContext) : NULL;
      CommandList *list = (CommandList *)hCommandList.pDrvPrivate;

      (void)hDevice;
      if (pCtx == NULL || list == NULL) {
         snprintf(why, sizeof why,
                  "context=%p region=%p: missing deferred context or command "
                  "list private storage", (void *)pCtx,
                  hCommandList.pDrvPrivate);
         Access::Log(pCtx, "pfnRecycleCreateCommandList", why, &log_count);
         return E_OUTOFMEMORY;
      }

      d3d10umd_record::RecordStream *stream =
         d3d10umd_record::StreamOf(pCtx);
      d3d10umd_thread::DcStateAnswer answer = d3d10umd_thread::DcStateTransition(
         pCtx->state, d3d10umd_thread::DC_EVENT_CREATE_COMMAND_LIST);

      if (!answer.legal) {
         snprintf(why, sizeof why,
                  "context=%p state=%s event=%s: %s (the list is created from the "
                  "stream as it is)", (void *)pCtx,
                  d3d10umd_thread::DcStateName(pCtx->state),
                  d3d10umd_thread::DcEventName(
                     d3d10umd_thread::DC_EVENT_CREATE_COMMAND_LIST),
                  answer.reason);
         Access::Log(pCtx, "pfnRecycleCreateCommandList", why, &log_count);
      }

      if (stream->failed) {
         snprintf(why, sizeof why,
                  "context=%p region=%p: a recording could not be written (out "
                  "of memory); the recycled handle stays invalid",
                  (void *)pCtx, hCommandList.pDrvPrivate);
         Access::Log(pCtx, "pfnRecycleCreateCommandList", why, &log_count);
         ListErase(hCommandList.pDrvPrivate);
         return E_OUTOFMEMORY;
      }

      /* 句柄区若是轻量销毁过的，保留的块链在这里放掉：新记录的块链在延迟上下文的
       * 私有区里，搬不进旧链；本步复用句柄区本身（运行时不重新分配这块内存）。
       * 子列表仍被别的命令列表持有时共享体归父列表，这里只去掉本对象的引用。 */
      CommandList *previous = ListFind(list, false);

      if (previous == list)
         FreeKeptBody(list);

      ListBody *body = BodyAlloc();
      if (body == NULL) {
         snprintf(why, sizeof why,
                  "context=%p region=%p: could not allocate the shared body "
                  "(out of memory); the recycled handle stays invalid",
                  (void *)pCtx, hCommandList.pDrvPrivate);
         Access::Log(pCtx, "pfnRecycleCreateCommandList", why, &log_count);
         ListErase(hCommandList.pDrvPrivate);
         return E_OUTOFMEMORY;
      }

      memset(list, 0, sizeof *list);
      list->device = pCtx->device;
      list->hRt = hRTCommandList;
      list->region_bytes = (unsigned)sizeof *list;
      list->body = body;
      d3d10umd_record::StreamMove(&body->stream, stream);

      d3d10umd_dc::LocalResourceFreeAll(pCtx);
      pCtx->state = d3d10umd_thread::DC_STATE_FINISHED;

      if (!ListPut(list, list)) {
         d3d10umd_record::StreamClear(&body->stream);
         free(body);
         memset(list, 0, sizeof *list);
         snprintf(why, sizeof why,
                  "context=%p region=%p: the command list registry could not "
                  "grow (out of memory); the handle is not registered",
                  (void *)pCtx, hCommandList.pDrvPrivate);
         Access::Log(pCtx, "pfnRecycleCreateCommandList", why, &log_count);
         ListErase(hCommandList.pDrvPrivate);
         return E_OUTOFMEMORY;
      }

      snprintf(why, sizeof why,
               "context=%p region=%p: recycled, %u records, rt-handle=%p, "
               "state=%s", (void *)pCtx, hCommandList.pDrvPrivate,
               body->stream.records, hRTCommandList.handle,
               d3d10umd_thread::DcStateName(pCtx->state));
      Access::Log(pCtx, "pfnRecycleCreateCommandList", why, &log_count);
      return S_OK;
   }

   static void APIENTRY
   Destroy(D3D10DDI_HDEVICE hDevice, D3D11DDI_HCOMMANDLIST hCommandList)
   {
      static unsigned log_count;
      char why[192];
      CommandList *list = ListFind(hCommandList.pDrvPrivate, false);

      (void)hDevice;
      if (list == NULL) {
         snprintf(why, sizeof why,
                  "region=%p is not a command list created on this immediate "
                  "context (%u registered); nothing is released",
                  hCommandList.pDrvPrivate, ListCount());
         Access::Log(NULL, "pfnDestroyCommandList", why, &log_count);
         return;
      }

      ListErase(hCommandList.pDrvPrivate);
      DropBody(list, false);
      memset(list, 0, sizeof *list);
   }

   static void APIENTRY
   RecycleDestroy(D3D10DDI_HDEVICE hDevice, D3D11DDI_HCOMMANDLIST hCommandList)
   {
      static unsigned log_count;
      char why[192];
      CommandList *list = ListFind(hCommandList.pDrvPrivate, false);

      (void)hDevice;
      if (list == NULL) {
         snprintf(why, sizeof why,
                  "region=%p is not a command list created on this immediate "
                  "context (%u registered); nothing is released",
                  hCommandList.pDrvPrivate, ListCount());
         Access::Log(NULL, "pfnRecycleDestroyCommandList", why, &log_count);
         return;
      }

      ListMarkUnexecutable(hCommandList.pDrvPrivate);
      DropBody(list, true);
      snprintf(why, sizeof why,
               "region=%p: references released, the block chain is kept for the "
               "next recycle-create", hCommandList.pDrvPrivate);
      Access::Log(NULL, "pfnRecycleDestroyCommandList", why, &log_count);
   }

   static void APIENTRY
   Recycle(D3D10DDI_HDEVICE hDevice, D3D11DDI_HCOMMANDLIST hCommandList)
   {
      static unsigned log_count;
      char why[192];
      CommandList *list = ListFind(hCommandList.pDrvPrivate, false);

      (void)hDevice;
      if (list == NULL) {
         snprintf(why, sizeof why,
                  "region=%p is not a command list created on this immediate "
                  "context (%u registered); nothing is released",
                  hCommandList.pDrvPrivate, ListCount());
         Access::Log(NULL, "pfnRecycleCommandList", why, &log_count);
         return;
      }

      ListMarkUnexecutable(hCommandList.pDrvPrivate);
      DropBody(list, false);
      snprintf(why, sizeof why,
               "region=%p: the handle is integrated into the deferred-context "
               "cache, the recorded stream is released", 
               hCommandList.pDrvPrivate);
      Access::Log(NULL, "pfnRecycleCommandList", why, &log_count);
   }

   /* 延迟上下文上的放弃：丢掉录制流，上下文回到录制中。
    * 放弃之后运行时还要经状态设置入口逐个解绑，再关闭本地句柄、回收或销毁上下文
    * [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/
    * supporting-command-lists.md:45-55]；驱动报错引起的放弃之后应用还在继续录制
    * [参考: 同目录 using-context-local-ddi-handles.md:71]。开发板实测：运行时建好
    * 上下文后立即调一次放弃，随后仍然录制。所以这里只清空录制流（连同它持有的
    * pipe 引用与 Map 切片），不改表、不报错；本地资源的登记表也保留，因为放弃前
    * 打开的本地句柄要等运行时关闭，之后建的视图还会拿它们作依赖。只由延迟上下文
    * 的表调用（hDevice 是延迟上下文）。 */
   static void APIENTRY
   Abandon(D3D10DDI_HDEVICE hDevice)
   {
      static unsigned log_count;
      char why[192];
      DeferredContext *pCtx = Access::FromHandle(hDevice);

      if (pCtx == NULL) {
         Access::Log(NULL, "pfnAbandonCommandList",
                     "hDevice has no deferred context", &log_count);
         return;
      }

      const d3d10umd_thread::DcState before = pCtx->state;
      d3d10umd_record::RecordStream *stream = d3d10umd_record::StreamOf(pCtx);
      const unsigned dropped = stream->records;
      d3d10umd_thread::DcStateAnswer answer = d3d10umd_thread::DcStateTransition(
         before, d3d10umd_thread::DC_EVENT_ABANDON_COMMAND_LIST);

      d3d10umd_record::StreamClear(stream);
      pCtx->state = answer.legal ? answer.next : d3d10umd_thread::DC_STATE_RECORDING;
      snprintf(why, sizeof why,
               "context=%p: %u recorded records dropped, state %s -> %s (%s); "
               "recording continues from an empty stream",
               (void *)pCtx, dropped, d3d10umd_thread::DcStateName(before),
               d3d10umd_thread::DcStateName(pCtx->state), answer.reason);
      Access::Log(pCtx, "pfnAbandonCommandList", why, &log_count);
   }

   /* 延迟上下文的 DestroyDevice：先放掉录制流（块与 pipe 引用），再清对象。上下文
    * 可能在录制到一半时销毁（应用直接释放延迟上下文，或放弃之后运行时解绑录下的
    * 几条），录制流不放掉会漏内存与引用。 */
   static void APIENTRY
   DestroyContext(D3D10DDI_HDEVICE hDevice)
   {
      static unsigned log_count;
      char why[160];
      DeferredContext *pCtx = Access::FromHandle(hDevice);

      if (pCtx == NULL) {
         Access::Log(NULL, "pfnDestroyDevice", "hDevice has no deferred context",
                     &log_count);
         return;
      }

      d3d10umd_record::RecordStream *stream = d3d10umd_record::StreamOf(pCtx);
      snprintf(why, sizeof why,
               "context=%p state=%s: destroying, %u recorded records dropped",
               (void *)pCtx, d3d10umd_thread::DcStateName(pCtx->state),
               stream->records);
      Access::Log(pCtx, "pfnDestroyDevice", why, &log_count);
      d3d10umd_record::StreamClear(stream);
      d3d10umd_dc::ResetContext(pCtx);
   }

   /* 延迟上下文上执行子命令列表：录一条"执行子列表"记录并持住子列表的共享体，
    * 重放时递归。查不到登记的句柄时录一条空载荷（重放只做状态清空）。 */
   static void APIENTRY
   Execute(D3D10DDI_HDEVICE hDevice, D3D11DDI_HCOMMANDLIST hCommandList)
   {
      static unsigned log_count;
      char why[224];
      DeferredContext *pCtx = Access::FromHandle(hDevice);

      if (pCtx == NULL) {
         Access::Log(NULL, "pfnCommandListExecute",
                     "hDevice has no deferred context", &log_count);
         return;
      }
      if (pCtx->state != d3d10umd_thread::DC_STATE_RECORDING) {
         snprintf(why, sizeof why,
                  "context=%p state=%s: only a recording deferred context "
                  "records an execution", (void *)pCtx,
                  d3d10umd_thread::DcStateName(pCtx->state));
         Access::Log(pCtx, "pfnCommandListExecute", why, &log_count);
         return;
      }

      d3d10umd_record::RecordFrame frame =
         d3d10umd_record::BeginRecord<Access,
                                      d3d10umd_record::ExecSubListArgs>(
            d3d10umd_record::StreamOf(pCtx), pCtx, "pfnCommandListExecute",
            d3d10umd_record::EXEC_SUBLIST_MEMBER, 0, &log_count);

      if (!frame.ok) {
         snprintf(why, sizeof why,
                  "context=%p child=%p: could not record the execution (out of "
                  "memory)", (void *)pCtx, hCommandList.pDrvPrivate);
         Access::Log(pCtx, "pfnCommandListExecute", why, &log_count);
         Access::ReportError(pCtx, E_OUTOFMEMORY);
         return;
      }

      d3d10umd_record::ExecSubListArgs *args =
         (d3d10umd_record::ExecSubListArgs *)frame.args;
      CommandList *child = ListFind(hCommandList.pDrvPrivate, true);

      if (child != NULL && child->body != NULL) {
         d3d10umd_record::HoldState hold = d3d10umd_record::HoldAdd(
            d3d10umd_record::StreamOf(pCtx), child->body,
            &d3d10umd_cl::ReleaseBodyRef);

         if (hold == d3d10umd_record::HOLD_ADDED) {
            BodyAddRef(child->body);
            args->stream = &child->body->stream;
         } else if (hold == d3d10umd_record::HOLD_PRESENT) {
            args->stream = &child->body->stream;
         } else {
            /* 引用表分配不出来：这条记录按空列表（重放只清状态）。 */
            args->stream = NULL;
            snprintf(why, sizeof why,
                     "context=%p child=%p: could not hold the sub list (out of "
                     "memory); the execution is recorded empty", (void *)pCtx,
                     hCommandList.pDrvPrivate);
            Access::Log(pCtx, "pfnCommandListExecute", why, &log_count);
            Access::ReportError(pCtx, E_OUTOFMEMORY);
         }
      } else {
         args->stream = NULL;
         snprintf(why, sizeof why,
                  "hCommandList=%p is not a command list created on this "
                  "immediate context (%u registered); recorded as an empty list",
                  hCommandList.pDrvPrivate, ListCount());
         Access::Log(pCtx, "pfnCommandListExecute", why, &log_count);
      }

      snprintf(why, sizeof why,
               "context=%p child=%p: execution recorded at record %u", 
               (void *)pCtx, hCommandList.pDrvPrivate,
               d3d10umd_record::StreamOf(pCtx)->records - 1u);
      Access::Log(pCtx, "pfnCommandListExecute", why, &log_count);
   }
};

/* 把七个命令列表成员接进延迟上下文的表（覆盖 DeferredContext.h 的 FillContextTable
 * 填的占位），pfnDestroyDevice 换成连录制流一起放掉的 DestroyContext。较短的表里
 * 没有的成员跳过；成员声明类型与 WDK 的 PFN 不一致时编译期报错。
 * pfnRecycleCreateDeferredContext 要重填整张表，由 DeferredContext.cpp 在全部填完
 * 之后换上；pfnCalcPrivateCommandListSize 只在立即上下文的表里用（延迟上下文的表
 * 排除它）。 */
template <class Access, class Funcs>
inline void
FillCommandListTable(Funcs *pTable)
{
   typedef CommandListEntries<Access> Entries;

   if (pTable == NULL)
      return;

#define D3D10UMD_CL_CHECK(Genre, Pfn)                                          \
   static_assert(std::is_same<                                                 \
                    typename d3d10umd_dc::MemberPfn<                          \
                       decltype(&Funcs::Genre)>::type,                        \
                    Pfn>::value,                                           \
                 "deferred-context command list member type drift");

   if constexpr (d3d10umd_dc::Has_pfnCreateCommandList<Funcs>::value) {
      D3D10UMD_CL_CHECK(pfnCreateCommandList, PFND3D11DDI_CREATECOMMANDLIST)
      pTable->pfnCreateCommandList = &Entries::Create;
   }
   if constexpr (d3d10umd_dc::Has_pfnRecycleCreateCommandList<Funcs>::value) {
      D3D10UMD_CL_CHECK(pfnRecycleCreateCommandList,
                        PFND3D11DDI_RECYCLECREATECOMMANDLIST)
      pTable->pfnRecycleCreateCommandList = &Entries::RecycleCreate;
   }
   if constexpr (d3d10umd_dc::Has_pfnDestroyCommandList<Funcs>::value) {
      D3D10UMD_CL_CHECK(pfnDestroyCommandList, PFND3D11DDI_DESTROYCOMMANDLIST)
      pTable->pfnDestroyCommandList = &Entries::Destroy;
   }
   if constexpr (d3d10umd_dc::Has_pfnRecycleDestroyCommandList<Funcs>::value) {
      D3D10UMD_CL_CHECK(pfnRecycleDestroyCommandList,
                        PFND3D11DDI_DESTROYCOMMANDLIST)
      pTable->pfnRecycleDestroyCommandList = &Entries::RecycleDestroy;
   }
   if constexpr (d3d10umd_dc::Has_pfnRecycleCommandList<Funcs>::value) {
      D3D10UMD_CL_CHECK(pfnRecycleCommandList, PFND3D11DDI_RECYCLECOMMANDLIST)
      pTable->pfnRecycleCommandList = &Entries::Recycle;
   }
   if constexpr (d3d10umd_dc::Has_pfnAbandonCommandList<Funcs>::value) {
      D3D10UMD_CL_CHECK(pfnAbandonCommandList, PFND3D11DDI_ABANDONCOMMANDLIST)
      pTable->pfnAbandonCommandList = &Entries::Abandon;
   }
   if constexpr (d3d10umd_dc::Has_pfnCommandListExecute<Funcs>::value) {
      D3D10UMD_CL_CHECK(pfnCommandListExecute, PFND3D11DDI_COMMANDLISTEXECUTE)
      pTable->pfnCommandListExecute = &Entries::Execute;
   }
   if constexpr (d3d10umd_dc::Has_pfnDestroyDevice<Funcs>::value) {
      D3D10UMD_CL_CHECK(pfnDestroyDevice, PFND3D10DDI_DESTROYDEVICE)
      pTable->pfnDestroyDevice = &Entries::DestroyContext;
   }
#undef D3D10UMD_CL_CHECK
}

/* ---- 立即上下文的两项入口（实现见 CommandList.cpp） ------------------------ */

/* 命令列表私有区的大小：命令列表对象本身。录制流在交出时移进堆上的共享体。 */
SIZE_T APIENTRY CalcPrivateCommandListSize(
   D3D10DDI_HDEVICE hDevice,
   const D3D11DDIARG_CREATECOMMANDLIST *pArgs);

/* 立即上下文上执行命令列表（设备锁已由转发取好）：清空、重放、清空。 */
void APIENTRY ImmediateCommandListExecute(
   D3D10DDI_HDEVICE hDevice, D3D11DDI_HCOMMANDLIST hCommandList);

} /* namespace d3d10umd_cl */

#endif /* D3D10UMD_COMMAND_LIST_H */
