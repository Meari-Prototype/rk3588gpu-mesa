/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * OpenAllocPriv.h --
 *    打开共享资源时，运行时随打开的分配交回的分配级私有数据（D3D10/11 的
 *    D3DDDI_OPENALLOCATIONINFO2、D3D9 的 D3DDDI_OPENALLOCATIONINFO 里的
 *    pPrivateDriverData 与 PrivateDriverDataSize）是不是一份完整的
 *    RKG_ALLOC_PRIV2。D3D10/11 与 D3D9 的通用打开、两侧的视频打开都调这一处，
 *    判定与拒绝日志里的魔数、版本不各写一份。
 *
 *    内核建分配只收版本 2 的完整私有数据（主仓库 driver/alloc.c 的
 *    RkgAllocParsePriv），所以经本驱动建的分配打开时都应是完整的；不完整只可能
 *    是别的驱动建的分配或运行时没有交回，由调用方按各自的口径处理。
 * 文档：D3D-RES-SHR
 */

#ifndef D3D10UMD_OPEN_ALLOC_PRIV_H
#define D3D10UMD_OPEN_ALLOC_PRIV_H

#include <stddef.h>
#include <stdint.h>

#include "rk3588gpu_wddm.h"

namespace d3d10umd_openpriv {

/* priv2 在长度够 RKG_ALLOC_PRIV2、魔数与版本都对时指向数据，否则为空。
 * magic、version 是长度够 RKG_ALLOC_PRIV 时读到的取值，不够时为 0，供拒绝日志
 * 写出对方交来的是什么。 */
struct OpenedAllocPriv2 {
   const RKG_ALLOC_PRIV2 *priv2;
   uint32_t               magic;
   uint32_t               version;
};

static inline OpenedAllocPriv2
OpenedAllocPriv2Of(const void *data, uint32_t size)
{
   OpenedAllocPriv2 out = { NULL, 0u, 0u };
   const RKG_ALLOC_PRIV2 *ap = (const RKG_ALLOC_PRIV2 *)data;
   if (!ap || size < (uint32_t)sizeof(ap->Base))
      return out;
   out.magic = ap->Base.Magic;
   out.version = ap->Base.Version;
   if (size >= (uint32_t)sizeof(RKG_ALLOC_PRIV2) &&
       ap->Base.Magic == RKG_ALLOC_PRIV_MAGIC &&
       ap->Base.Version == RKG_ALLOC_PRIV_VERSION_2)
      out.priv2 = ap;
   return out;
}

} /* namespace d3d10umd_openpriv */

#endif /* D3D10UMD_OPEN_ALLOC_PRIV_H */
