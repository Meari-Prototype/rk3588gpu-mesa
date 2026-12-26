/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoResourceSlot.h --
 *    视频格式资源的槽与平面别名的引用管理（纯逻辑）。建资源与打开共享资源
 *    两条路径都经 SlotAttach 把导入的平面别名挂到槽上，销毁经 SlotDetach
 *    放掉；两条路径不各写一份。不依赖 D3D 与 gallium，电脑上的单测
 *    VideoResourceSlot_test.cpp 直接包含本头。
 *
 * 术语：
 *   槽       = 运行时的一个资源句柄在驱动里的私有区（Resource）。内存由运行时
 *              按 CalcPrivateResourceSize / CalcPrivateOpenedResourceSize 的
 *              字节数分配，交来时内容未定，不保证为零。
 *   平面别名 = 整份分配里一个平面对应的 pipe 资源（亮度一个，NV12 与 P010
 *              另有色度一个）。导入（resource_from_handle）回来时各带一次引用。
 *
 * 失败收尾时整份分配由谁收回，由 UnwindReleaseOf 一处判定，D3D11 与 D3D9 的
 * 建资源、打开与 Lock 暂存都调它。
 *
 * 引用规则（每个指针持有一次引用，增减成对）：
 *   - SlotAttach：video->alias[p] 接管导入回来的那一次；槽的 resource 指向
 *     亮度别名，另加一次。挂好之后亮度别名计数 2，色度别名计数 1。
 *   - SlotDetach：放掉 video->alias[] 的每一次。槽的 resource 那一次由
 *     DestroyResource 的通用路径放，那是亮度别名的最后一次。
 *   - 解码输出视图只记槽的指针与层范围，不加引用。
 *
 * 槽的清零：DestroyResource 的通用路径不分资源种类，读槽里的 so_target、
 * views、tiled、tile_pool 等字段。槽不清零时这些字段是运行时内存里的旧内容：
 * so_target 非空会被当成流输出目标减一次引用，views 非空会被当成视图链逐项
 * 摘除。所以 SlotAttach 先把整个槽清零。
 *
 * Slot 需要的成员（鸭子类型）：resource（Plane *）、video（Video *）；Slot 必须
 *   可以按字节清零。
 * Video 需要的成员：alias（Plane * 的数组）。
 * RefFn：void ref(Plane **dst, Plane *src)，语义同 pipe_resource_reference
 *   （*dst 与 src 相同时什么都不做；否则 src 加一次、*dst 已指向的对象减一次，
 *   再把 *dst 写成 src）。
 * 文档：VID-D11V-FMT
 */

#ifndef D3D10UMD_VIDEO_RESOURCE_SLOT_H
#define D3D10UMD_VIDEO_RESOURCE_SLOT_H

#include <string.h>

namespace d3d10umd_vidres {

/* 把导入的平面别名挂到槽上。planes[0 .. num_planes) 是刚导入的别名，各带一次
 * 引用；调用之后这些引用归 video->alias[] 所有，调用方不再放。num_planes 不
 * 超过 video->alias 的项数，planes[0] 不为空。槽里原有的内容全部丢弃。 */
template <class Slot, class Video, class Plane, class RefFn>
inline void
SlotAttach(Slot *slot, Video *video, Plane *const *planes, unsigned num_planes,
           RefFn ref)
{
   const unsigned capacity =
      (unsigned)(sizeof video->alias / sizeof video->alias[0]);

   memset((void *)slot, 0, sizeof *slot);

   for (unsigned p = 0; p < capacity; p++)
      video->alias[p] = p < num_planes ? planes[p] : nullptr;

   ref(&slot->resource, video->alias[0]);
   slot->video = video;
}

/* 放掉 video->alias[] 持有的引用并把槽与视频私有区断开。槽的 resource 不动：
 * 它那一次引用由调用方随后放。槽没有视频私有区时什么都不做。返回断开的视频
 * 私有区，由调用方释放其内存。 */
template <class Slot, class RefFn>
inline auto
SlotDetach(Slot *slot, RefFn ref) -> decltype(slot->video)
{
   auto video = slot->video;
   if (!video)
      return video;

   const unsigned capacity =
      (unsigned)(sizeof video->alias / sizeof video->alias[0]);
   for (unsigned p = 0; p < capacity; p++)
      ref(&video->alias[p], nullptr);

   slot->video = nullptr;
   return video;
}

/* 建资源或打开在挂槽之前失败、已导入的别名放掉之后，整份分配由谁收回。
 *   UNWIND_FRONTEND_RELEASES  前端显式收回：建方一个别名都没导入成功，没有 BO
 *                             会收回它（D3D11 发 pfnDeallocate2Cb，D3D9 发
 *                             pfnDeallocateCb；D3D9 的 Lock 暂存没有运行时资源，
 *                             按分配句柄）；
 *   UNWIND_KMOD_RELEASES      建方已有别名导入成功：别名按自有导入，最后一次放时
 *                             kmod 按归属销毁分配，前端再收回就是第二次；
 *   UNWIND_NOT_OURS           打开方：分配借自运行时与创建方，两边都不收回。
 * owned 为真表示本进程建的分配（建资源与暂存）；imported 是导入成功、仍持有
 * 引用的别名个数（平面、紧凑区与全宽取样别名都算）。导入失败的那一次不算：
 * gallium 在导入失败时已把那次的归属交还（pan_wddm_kmod.h 的
 * pan_kmod_bo_disown_wddm），kmod 不会因它销毁分配。 */
enum UnwindRelease {
   UNWIND_FRONTEND_RELEASES = 0,
   UNWIND_KMOD_RELEASES,
   UNWIND_NOT_OURS,
};

inline UnwindRelease
UnwindReleaseOf(bool owned, unsigned imported)
{
   if (!owned)
      return UNWIND_NOT_OURS;
   return imported == 0 ? UNWIND_FRONTEND_RELEASES : UNWIND_KMOD_RELEASES;
}

} /* namespace d3d10umd_vidres */

#endif /* D3D10UMD_VIDEO_RESOURCE_SLOT_H */
