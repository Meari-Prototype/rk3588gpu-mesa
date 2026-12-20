/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * DxgiOffer.h --
 *    DXGI 1.2 表里资源级让出与收回两个入口的纯逻辑
 *    （_OfferResources / _ReclaimResources）：按 hResource 逐个找资源、逐个
 *    让出或收回，收回的结果逐项写返回 pDiscarded。
 *
 *    这里只管个数与次序，不依赖 D3D 头与 gallium：按句柄找资源、调资源级入口
 *    由 DxgiFns.cpp 用下面这张操作表传进来（真实现调 panfrost 的
 *    panfrost_resource_offer / _reclaim），单测传假的（DxgiOffer_test.cpp）。
 *    写法同 pan_resource.h 的 pan_resource_offer_ops。
 *
 *    资源在每次操作之前当场按句柄解析：交换链缓冲经 RotateResourceIdentities
 *    轮换过身份之后，解析到的是当前那份 pipe_resource，让出与收回都打在它上面。
 * 文档：D3D-RES-OFFER
 */

#ifndef D3D10UMD_DXGI_OFFER_H
#define D3D10UMD_DXGI_OFFER_H

namespace d3d10umd_offer {

/* 优先级合法区间：DXGI_DDI_ARG_OFFERRESOURCES.Priority 的取值是
 * D3DDDI_OFFER_PRIORITY：LOW = 1、NORMAL = 2、HIGH = 3、AUTO = 4（由 VidMm 按逐出
 * 优先级决定），NONE = 0 表示不让出 [SDK: shared/d3dukmdt.h]。区间外的值
 * VidMm 返回 0xC000000D，前端提前挡下，不惊动内核。 */
static const unsigned MIN_PRIORITY = 1;
static const unsigned MAX_PRIORITY = 4;

inline bool
PriorityAccepted(unsigned priority)
{
   return priority >= MIN_PRIORITY && priority <= MAX_PRIORITY;
}

/* 一个资源句柄解析到的结果。resource 是资源现在的身份（轮换后就是新身份的
 * pipe_resource）；bos 是这块资源当前的 BO 块数，只进日志。 */
struct Resolved {
   const void *resource;
   unsigned bos;
};

/* 入口用的三个动作。opaque 由调用方定（真实现传设备，单测传假状态）。 */
struct Ops {
   /* 按句柄找资源；返回 false = 句柄为空，或资源还没建好 */
   bool (*resolve)(void *opaque, const void *handle, Resolved *out);
   /* 让出一块资源；返回 true = 资源的全部 BO 都让出 */
   bool (*offer)(void *opaque, const void *resource, unsigned priority);
   /* 收回一块资源；返回 true = 内容已丢弃 */
   bool (*reclaim)(void *opaque, const void *resource);
};

struct OfferOutcome {
   unsigned requested;        /* 请求里的资源数 */
   unsigned offered;          /* 全部 BO 都让出的资源数 */
   unsigned refused;          /* 有 BO 没让出、或整单被拒的资源数 */
   unsigned bos;              /* 交给资源级让出的 BO 块数（含随后被拒的） */
   unsigned unresolved;       /* 句柄为空或资源还没建好的个数 */
   unsigned first_unresolved; /* 第一个这样的句柄在请求里的下标 */
};

struct ReclaimOutcome {
   unsigned requested;        /* 请求里的资源数 */
   unsigned discarded;        /* 报"内容已丢弃"的资源数 */
   unsigned unresolved;       /* 句柄为空或资源还没建好的个数 */
   unsigned first_unresolved; /* 第一个这样的句柄在请求里的下标 */
};

/* 先解析全部句柄，结果存进 resolved（调用方给 count 项的暂存数组；count 为 0 时
 * 可以为 NULL）：有一个解析不到就一个都不让出（unresolved 非 0，调用方回
 * E_INVALIDARG）。应用看到让出失败就不会对这批资源调 ReclaimResources，已让出的
 * 资源会一直停在可丢弃的状态。全部解析成功后再逐个让出：让出是尽力而为，一个
 * 资源没让出不影响其余的资源。 */
inline OfferOutcome
OfferAll(const void *const *handles, unsigned count, unsigned priority,
         const Ops *ops, void *opaque, Resolved *resolved)
{
   OfferOutcome out = { 0, 0, 0, 0, 0, 0 };

   out.requested = count;

   for (unsigned i = 0; i < count; i++) {
      resolved[i].resource = 0;
      resolved[i].bos = 0;
      if (!ops->resolve(opaque, handles ? handles[i] : 0, &resolved[i])) {
         if (out.unresolved == 0)
            out.first_unresolved = i;
         out.unresolved++;
      }
   }
   if (out.unresolved)
      return out;

   for (unsigned i = 0; i < count; i++) {
      out.bos += resolved[i].bos;
      if (ops->offer(opaque, resolved[i].resource, priority))
         out.offered++;
      else
         out.refused++;
   }

   return out;
}

/* 逐个收回。discarded 可以给 NULL（运行时不问内容是否丢弃）：为 NULL 时不写，
 * 但每个资源照样收回——不收回，分配就一直停在已让出的状态。
 * 句柄解析不到时那一项写 0（没让出过，内容不会被丢）。 */
inline ReclaimOutcome
ReclaimAll(const void *const *handles, int *discarded, unsigned count,
           const Ops *ops, void *opaque)
{
   ReclaimOutcome out = { 0, 0, 0, 0 };

   out.requested = count;

   for (unsigned i = 0; i < count; i++) {
      struct Resolved res = { 0, 0 };
      bool was_discarded;

      if (!ops->resolve(opaque, handles ? handles[i] : 0, &res)) {
         if (out.unresolved == 0)
            out.first_unresolved = i;
         out.unresolved++;
         if (discarded)
            discarded[i] = 0;
         continue;
      }

      was_discarded = ops->reclaim(opaque, res.resource);

      if (discarded)
         discarded[i] = was_discarded ? 1 : 0;
      if (was_discarded)
         out.discarded++;
   }

   return out;
}

} /* namespace d3d10umd_offer */

#endif /* D3D10UMD_DXGI_OFFER_H */
