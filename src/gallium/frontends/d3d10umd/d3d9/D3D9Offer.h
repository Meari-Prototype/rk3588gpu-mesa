/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Offer.h --
 *    D3D9 显存让出与收回（pfnOfferResources /
 *    pfnReclaimResources）与 CreateResource2（pfnCreateResource2）的纯判定
 *    （D3D9Resource.cpp 调用，单测 D3D9Offer_test.cpp）。三块内容：
 *      1. 让出的优先级区间：D3DDDI_OFFER_PRIORITY 有 0～4 五个值，只有
 *         LOW(1)～AUTO(4) 能传给 VidMm。NONE(0) 表示"不让出"，5 起未定义；
 *         越界时 VidMm 返回 0xC000000D，前端提前挡下并写原因，不惊动内核
 *         （与 D3D10/11 前端 DxgiOffer.h 同一区间）。
 *      2. 让出请求里逐个句柄的遍历：空句柄按无效记（入口返回 E_INVALIDARG，
 *         其余句柄照处理）；句柄有效但没有 gallium 资源（纯 CPU 资源，例如
 *         SYSTEMMEM 的普通表面）按"没有 GPU 分配可让"计——不是错误，也不进
 *         资源级让出；有 gallium 资源的交给 panfrost 的资源级让出（共享 BO
 *         与 BO 级拒绝由它判）。
 *      3. CreateResource2 的 Flags2（D3DDDI_RESOURCEFLAGS2）：本驱动收全 0
 *         与 UserMemory（用户内存资源，形态另由 D3D9UserMem.h 判）。
 *         VideoEncoder、CrossAdapter 两位各自拒绝，0x8（IsDisplayable 只在
 *         WDDM2_0 档定义）与更高位按保留位拒绝。位值与拒绝原因的次序写在
 *         这里，D3D9Resource.cpp 按次序判并写一行原因（对象、字段、取值）。
 *
 *    这里不依赖 windows.h / WDK 头 / gallium。位值统一取 D3D9FuncTable.h
 *    第 4 块（按 SDK 头写死、单测逐值核对），本头不重复写数。
 * 文档：D9-RES-SHR
 */

#ifndef D3D10UMD_D3D9_OFFER_H
#define D3D10UMD_D3D9_OFFER_H

#include "D3D9FuncTable.h"

namespace d3d10umd_d9offer {

/* ------------------------------------------------------------------ */
/* 1. 让出的优先级                                                      */
/* ------------------------------------------------------------------ */

/* 区间与 D3D10/11 前端 DxgiOffer.h 相同：只收 LOW～AUTO。D3DDDI_OFFER_PRIORITY
 * 的枚举与 SDK 出处见 D3D9FuncTable.h [SDK: shared/d3dukmdt.h 的
 * D3DDDI_OFFER_PRIORITY]。 */
static const unsigned MIN_PRIORITY = d3d10umd_d9funcs::OFFER_PRIORITY_LOW;
static const unsigned MAX_PRIORITY = d3d10umd_d9funcs::OFFER_PRIORITY_AUTO;

inline bool
PriorityAccepted(unsigned priority)
{
   return priority >= MIN_PRIORITY && priority <= MAX_PRIORITY;
}

/* ------------------------------------------------------------------ */
/* 2. CreateResource2 的 Flags2                                         */
/* ------------------------------------------------------------------ */

/* 位值与 SDK 出处见 D3D9FuncTable.h 第 4 块
 * [SDK: shared/d3dukmdt.h 的 D3DDDI_RESOURCEFLAGS2]。本驱动（WDDM1_3 档，0x4002）的处理：
 *   VideoEncoder  拒：视频编码器的表面，视频解码与编码都暂缓；
 *   UserMemory    收：资源的存储就是程序给出的内存，形态与每个子资源的
 *                 指针、行距由 D3D9UserMem.h 判，不合时另有原因名；
 *   CrossAdapter  拒：跨适配器共享，本驱动只有一个适配器；
 *   0x8 起        拒：IsDisplayable 只在高档定义，本档是保留位，运行时不送。
 * 拒绝原因的次序 = 下面 Flags2ReasonFor 的判定次序，日志只写排在前面的那条。 */
static const unsigned FLAGS2_VIDEO_ENCODER =
   d3d10umd_d9funcs::RESFLAGS2_VIDEO_ENCODER;
static const unsigned FLAGS2_USER_MEMORY =
   d3d10umd_d9funcs::RESFLAGS2_USER_MEMORY;
static const unsigned FLAGS2_CROSS_ADAPTER =
   d3d10umd_d9funcs::RESFLAGS2_CROSS_ADAPTER;

enum Flags2Reason {
   FLAGS2_OK = 0,
   FLAGS2_VIDEO_ENCODER_BIT,
   FLAGS2_CROSS_ADAPTER_BIT,
   FLAGS2_RESERVED_BIT,
   FLAGS2_REASON_COUNT
};

/* UserMemory 位本身不是拒绝的理由：它与其余位同时出现时按其余位判。 */
inline Flags2Reason
Flags2ReasonFor(unsigned flags2)
{
   if (flags2 & FLAGS2_VIDEO_ENCODER)
      return FLAGS2_VIDEO_ENCODER_BIT;
   if (flags2 & FLAGS2_CROSS_ADAPTER)
      return FLAGS2_CROSS_ADAPTER_BIT;
   if (flags2 & ~(FLAGS2_VIDEO_ENCODER | FLAGS2_USER_MEMORY |
                  FLAGS2_CROSS_ADAPTER))
      return FLAGS2_RESERVED_BIT;
   return FLAGS2_OK;
}

/* 日志用的原因名（程序输出用英文）。 */
inline const char *
Flags2ReasonName(Flags2Reason reason)
{
   switch (reason) {
   case FLAGS2_OK:
      return "ok";
   case FLAGS2_VIDEO_ENCODER_BIT:
      return "video-encoder";
   case FLAGS2_CROSS_ADAPTER_BIT:
      return "cross-adapter";
   case FLAGS2_RESERVED_BIT:
      return "reserved-bit";
   default:
      return "unknown";
   }
}

/* ------------------------------------------------------------------ */
/* 3. 让出与收回的逐个句柄遍历                                          */
/* ------------------------------------------------------------------ */

/* 一个句柄的解析结果。INVALID = 空句柄（入口按参数无效回，其余句柄照处理）；
 * NO_GPU = 资源有效但没有 gallium 资源（纯 CPU 资源），没有分配可让、内容
 * 也不会被丢；GPU = 有 gallium 资源，进资源级让出与收回。 */
enum ResolveKind {
   RESOLVE_INVALID = 0,
   RESOLVE_NO_GPU,
   RESOLVE_GPU
};

struct Resolved {
   const void *resource;   /* RESOLVE_GPU 时是 pipe_resource */
   unsigned bos;           /* 这块资源的 BO 块数，只进日志 */
};

/* 入口用的三个动作。opaque 由调用方定（真实现传设备，单测传假状态）。
 * resolve 不写 *out 时调用方不看它；offer 返回 true = 资源的全部 BO 都让出；
 * reclaim 返回 true = 内容已丢弃。 */
struct Ops {
   ResolveKind (*resolve)(void *opaque, const void *handle, Resolved *out);
   bool (*offer)(void *opaque, const void *resource, unsigned priority);
   bool (*reclaim)(void *opaque, const void *resource);
};

struct OfferOutcome {
   unsigned requested;        /* 请求里的资源数 */
   unsigned offered;          /* 进资源级让出且全部 BO 让出的资源数 */
   unsigned no_gpu;           /* 没有 gallium 资源、无分配可让的资源数 */
   unsigned refused;          /* 有 BO 没让出、或整块被资源级入口拒的资源数 */
   unsigned bos;              /* 交给资源级让出的 BO 块数（含随后被拒的） */
   unsigned unresolved;       /* 空句柄的个数 */
   unsigned first_unresolved; /* 第一个空句柄在请求里的下标 */
};

struct ReclaimOutcome {
   unsigned requested;        /* 请求里的资源数 */
   unsigned discarded;        /* 报"内容已丢弃"的资源数 */
   unsigned no_gpu;           /* 没有 gallium 资源、内容不可能被丢的资源数 */
   unsigned unresolved;       /* 空句柄的个数 */
   unsigned first_unresolved; /* 第一个空句柄在请求里的下标 */
};

/* 逐个让出。让出是尽力而为：一块资源没让出不影响其余的资源；空句柄只记数，
 * 由入口决定是否回错（D3D9 的 DDI 与 DXGI 同口径，返回 E_INVALIDARG）。 */
inline OfferOutcome
OfferAll(const void *const *handles, unsigned count, unsigned priority,
         const Ops *ops, void *opaque)
{
   OfferOutcome out = { 0, 0, 0, 0, 0, 0, 0 };

   out.requested = count;

   for (unsigned i = 0; i < count; i++) {
      struct Resolved res = { 0, 0 };

      switch (ops->resolve(opaque, handles ? handles[i] : 0, &res)) {
      case RESOLVE_NO_GPU:
         out.no_gpu++;
         continue;
      case RESOLVE_GPU:
         break;
      default:
         if (out.unresolved == 0)
            out.first_unresolved = i;
         out.unresolved++;
         continue;
      }

      out.bos += res.bos;
      if (ops->offer(opaque, res.resource, priority))
         out.offered++;
      else
         out.refused++;
   }

   return out;
}

/* 逐个收回。discarded 可以给 NULL（运行时不问内容是否丢弃）：为 NULL 时不写，
 * 但每块有 GPU 分配的资源照样收回——不收回，分配就一直停在已让出的状态。
 * 空句柄与纯 CPU 资源那一项写 0（没让出过，内容不会被丢）。 */
inline ReclaimOutcome
ReclaimAll(const void *const *handles, int *discarded, unsigned count,
           const Ops *ops, void *opaque)
{
   ReclaimOutcome out = { 0, 0, 0, 0, 0 };

   out.requested = count;

   for (unsigned i = 0; i < count; i++) {
      struct Resolved res = { 0, 0 };
      bool was_discarded = false;

      switch (ops->resolve(opaque, handles ? handles[i] : 0, &res)) {
      case RESOLVE_NO_GPU:
         out.no_gpu++;
         break;
      case RESOLVE_GPU:
         was_discarded = ops->reclaim(opaque, res.resource);
         if (was_discarded)
            out.discarded++;
         break;
      default:
         if (out.unresolved == 0)
            out.first_unresolved = i;
         out.unresolved++;
         break;
      }

      if (discarded)
         discarded[i] = was_discarded ? 1 : 0;
   }

   return out;
}

} /* namespace d3d10umd_d9offer */

#endif /* D3D10UMD_D3D9_OFFER_H */
