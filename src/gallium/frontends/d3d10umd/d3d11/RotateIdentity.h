/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * RotateIdentity.h --
 *    RotateResourceIdentities 真轮换的纯逻辑——身份在"槽"之间的循环前移，以及
 *    前移之后每块分配按哪个运行时资源句柄销毁。不依赖 D3D / gallium，PC 单测
 *    直接 #include（src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_rotate_identity
 *    测试）。
 *
 * 术语：
 *   槽（slot）   = 运行时的一个资源句柄在驱动里的私有区（Resource）。DDI 句柄
 *                  不动，动的是它背后的东西。
 *   身份（id）   = 槽里随轮换移动的那部分：resource（pipe_resource 指针）、
 *                  hAllocation（KMT 分配句柄）、video（视频格式资源的私有区指针，
 *                  含平面别名与全宽取样别名；非视频资源为空）和 vp_hw（普通纹理
 *                  为视频处理硬件 RGA3 建的 32 位映射与作业跟踪；映射的是这块分配，
 *                  所以跟着分配走；没用过 RGA3 时为空）。[参考：
 *                  DXGI_DDI_BASE_FUNCTIONS 的 pfnRotateResourceIdentities 段，转述：
 *                  驱动交换对应资源的 kernel 句柄，不交换运行时（RT）句柄——RT
 *                  句柄、共享标记、格式等是槽的属性，不在这里]
 *
 * 销毁句柄跟着运行时的轮换走：
 *   共享 BO 最后一次放时按 BO 里记的运行时资源句柄发 Deallocate2（hResource 非空，
 *   运行时销毁"该句柄关联的分配"，[SDK: um/d3dumddi.h 的 D3DDDICB_DEALLOCATE2]）。
 *   运行时每次调 pfnRotateResourceIdentities 都把各槽句柄关联的分配按同一方向前移
 *   （RT 句柄 i 改关联原来 RT 句柄 i+1 关联的那块）：开发板实测，离开独占全屏时
 *   运行时把应用缓冲与临时缓冲互换身份后销毁临时缓冲，内核关掉的是临时缓冲当时
 *   持有的那块（原来的全屏缓冲），不是临时缓冲建出来的那块。运行时不知道驱动换没
 *   换身份，拷贝式回退时同样前移。所以：
 *     - 每次轮换之后，原来按句柄 i+1 销毁的 BO 改按句柄 i 销毁（FollowRuntimeRotation），
 *       只看运行时的前移，与驱动换不换身份无关。换身份时这块 BO 正好到了槽 i，
 *       销毁句柄就是所在槽的句柄；拷贝式时 BO 留在原槽，销毁句柄是别的槽的句柄，
 *       运行时仍销毁这块 BO 背后的分配；
 *     - 槽销毁时忘掉句柄：运行时在槽的 DestroyResource 返回后回收它的句柄，之后
 *       可能把同一个值交给新资源（句柄是运行时对象的指针）。拷贝式轮换之后，或槽
 *       持有的 BO 还有别处引用、最后一次放晚于槽的销毁时，别的 BO 仍以这个句柄为
 *       销毁句柄；返回前把它们改为按分配句柄表销毁（kmod 的
 *       pan_wddm_kmod_dev_forget_rt_resource），不再拿回收后的句柄发 Deallocate2；
 *     - 销毁一个槽时放掉它当前持有的身份，不再换回别的身份。若换回"出生"身份，
 *       运行时照样销毁该槽当前关联的分配，换出去的那份身份留在存活的槽里，背后的
 *       分配已经销毁、GPU 地址已经解映射，之后写它的作业页错误。
 *
 * Slot 需要的成员（鸭子类型）：resource、hAllocation、video、vp_hw、hRTResource。
 * 文档：D3D-PRES-FLIP
 */

#ifndef D3D10UMD_ROTATE_IDENTITY_H
#define D3D10UMD_ROTATE_IDENTITY_H

namespace d3d10umd_rot {

/* DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES 的方向：「0 <= 1, 1 <= 2, etc.」
 * [SDK: um/dxgiddi.h；learn：资源 X、Y、Z 轮换后依次指向 Y、Z、X]，
 * 即 slots[i] 拿走原 slots[i+1] 的身份，最后一个槽拿原 slots[0] 的。
 * 调用方保证 slots 互不相同、n >= 2。 */
template <class Slot>
inline void
ShiftIdentities(Slot *const *slots, unsigned n)
{
   if (n < 2)
      return;

   auto first_res = slots[0]->resource;
   auto first_alloc = slots[0]->hAllocation;
   auto first_video = slots[0]->video;
   auto first_vp_hw = slots[0]->vp_hw;

   for (unsigned i = 0; i + 1 < n; ++i) {
      slots[i]->resource = slots[i + 1]->resource;
      slots[i]->hAllocation = slots[i + 1]->hAllocation;
      slots[i]->video = slots[i + 1]->video;
      slots[i]->vp_hw = slots[i + 1]->vp_hw;
   }
   slots[n - 1]->resource = first_res;
   slots[n - 1]->hAllocation = first_alloc;
   slots[n - 1]->video = first_video;
   slots[n - 1]->vp_hw = first_vp_hw;
}

/* 运行时完成一次轮换之后（驱动换了身份或拷了内容，都在动作之后调）改各槽现在
 * 持有的 BO 的销毁句柄：销毁句柄是 slots[m] 的句柄的，改为 slots[m-1]（m 为 0
 * 时改为最后一个）的句柄；销毁句柄不是本组句柄的不改（运行时没有前移它）。
 * get(resource) 读一份身份的销毁句柄（不是带句柄的自有导入回空），
 * set(resource, h) 设置它（返回 false 表示未修改）。先全部读出再改，同一组里修改过的
 * 不会被再读一次。读出空句柄的不改（句柄已被忘掉、按分配句柄表销毁，见下文
 * "槽销毁时忘掉句柄"）。回值的第 i 位为 1 表示 slots[i] 持有的 BO 没改成：句柄
 * 不在本组里，或 set 返回 false。n 不超过 32。 */
template <class Slot, class GetFn, class SetFn>
inline unsigned
FollowRuntimeRotation(Slot *const *slots, unsigned n, GetFn get, SetFn set)
{
   void *old_rt[32];
   unsigned failed = 0;

   if (n < 2 || n > 32)
      return 0;
   for (unsigned i = 0; i < n; ++i)
      old_rt[i] = get(slots[i]->resource);
   for (unsigned i = 0; i < n; ++i) {
      if (old_rt[i] == nullptr)
         continue;
      unsigned m = n;
      for (unsigned k = 0; k < n; ++k) {
         if (old_rt[i] == (void *)slots[k]->hRTResource) {
            m = k;
            break;
         }
      }
      if (m == n || !set(slots[i]->resource, slots[(m + n - 1) % n]->hRTResource))
         failed |= 1u << i;
   }
   return failed;
}

/* 身份轮换做不了的原因（Rotate.cpp 的 RotateCheckSlots 按此次序判，第一个命中的
 * 进日志）。ROT_OK = 已换身份。 */
enum RotateRefusal {
   ROT_OK = 0,
   ROT_SOFTWARE_SCREEN,
   ROT_TOO_MANY,
   ROT_NULL_RESOURCE,
   ROT_DUPLICATE,
   ROT_BUFFER,
   ROT_SO_TARGET,
   ROT_NO_TRANSFERS,
   ROT_MAPPED,
   ROT_DESC_DIFFER,
   ROT_BORROWED_SHARED,
   ROT_SHARED_INCONSISTENT,
   ROT_MIXED_SHARED,
   ROT_SRV_FAILED,
   ROT_REFUSAL_COUNT
};

inline const char *
RotateRefusalName(RotateRefusal r)
{
   switch (r) {
   case ROT_OK: return "ok";
   case ROT_SOFTWARE_SCREEN: return "software screen";
   case ROT_TOO_MANY: return "too many resources";
   case ROT_NULL_RESOURCE: return "null resource";
   case ROT_DUPLICATE: return "duplicate resource handle";
   case ROT_BUFFER: return "buffer resource";
   case ROT_SO_TARGET: return "stream-output target";
   case ROT_NO_TRANSFERS: return "no transfer table";
   case ROT_MAPPED: return "subresource still mapped";
   case ROT_DESC_DIFFER: return "resource descriptions differ";
   case ROT_BORROWED_SHARED: return "borrowed (opened) shared resource";
   case ROT_SHARED_INCONSISTENT: return "inconsistent shared bookkeeping";
   case ROT_MIXED_SHARED: return "mixed shared / non-shared resources";
   case ROT_SRV_FAILED: return "SRV re-creation failed";
   case ROT_REFUSAL_COUNT: break;
   }
   return "?";
}

/* 身份轮换做不了时能不能退回拷贝式轮换。空槽（句柄为空或资源还没建好）违反 DDI，
 * 拷贝式轮换同样拷不了：调用方写下标与句柄后返回 E_INVALIDARG。其余原因都退回
 * 拷贝式。 */
inline bool
RotateRefusalAllowsCopy(RotateRefusal r)
{
   return r != ROT_OK && r != ROT_NULL_RESOURCE;
}

} /* namespace d3d10umd_rot */

#endif /* D3D10UMD_ROTATE_IDENTITY_H */
