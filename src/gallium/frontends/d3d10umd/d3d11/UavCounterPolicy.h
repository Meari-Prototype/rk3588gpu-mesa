/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavCounterPolicy.h --
 *    rk3588gpu-win D11-UAV-CNT：计数拷贝的范围判定。
 *    纯逻辑：不依赖 WDK / D3D / gallium 头、不读全局状态。PC 单测直接
 *    #include（src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_counter）。
 *
 *    CopyStructureCount 把视图隐藏计数缓冲里的 4 字节拷到目的缓冲的
 *    DstAlignedByteOffset 处 [SDK: um/d3d10umddi.h 的 pfnCopyStructureCount；rk3588gpu-win/docs/d3d11/uav/views/
 *    README.md 的"隐藏计数缓冲"一节]。两条规则：
 *      1. 偏移必须是 4 的倍数（一个 32 位计数的对齐）；
 *      2. 目的缓冲从该偏移起要有完整的 4 字节，否则越界。
 *
 *    对齐先于范围判：一个既不对齐又越界的偏移按对齐拒绝，日志里给出的是最容易
 *    改的那条原因。判定只看数值，句柄是否活着由调用方（Uav.cpp）先核。
 * 文档：D11-UAV-CNT
 */

#ifndef D3D10UMD_UAV_COUNTER_POLICY_H
#define D3D10UMD_UAV_COUNTER_POLICY_H

namespace d3d10umd_uavcount {

/* 计数缓冲的布局：隐藏计数缓冲只有一个 32 位计数，在偏移 0；拷出来的长度也是
 * 4 字节。两个数与 rk3588gpu-win/docs/d3d11/uav/views/ 的"隐藏计数缓冲"表一致。 */
enum CounterGeometry {
   COUNTER_BYTES = 4u,      /* 一个 32 位无符号计数 */
   COUNTER_ALIGNMENT = 4u,  /* DstAlignedByteOffset 的粒度 */
};

enum CopyVerdict {
   COPY_OK = 0,
   COPY_REJECT_ALIGN,   /* 偏移不是 4 的倍数 */
   COPY_REJECT_RANGE,   /* 偏移 + 4 越过目的缓冲 */
};

inline const char *
CopyVerdictText(CopyVerdict v)
{
   switch (v) {
   case COPY_REJECT_ALIGN:
      return "DstAlignedByteOffset is not a multiple of 4";
   case COPY_REJECT_RANGE:
      return "DstAlignedByteOffset + 4 extends beyond the destination buffer";
   default:
      return "ok";
   }
}

/* dst_bytes 是目的缓冲的字节数（pipe_resource 的 width0），offset 是 DDI 的
 * DstAlignedByteOffset。 */
inline CopyVerdict
CheckCopyRange(unsigned dst_bytes, unsigned offset)
{
   if ((offset & (unsigned)(COUNTER_ALIGNMENT - 1u)) != 0)
      return COPY_REJECT_ALIGN;

   /* 先比 offset 再相减：offset 接近 0xFFFFFFFF 时相加会回绕，减法不会。 */
   if (offset > dst_bytes || dst_bytes - offset < (unsigned)COUNTER_BYTES)
      return COPY_REJECT_RANGE;

   return COPY_OK;
}

/* 源侧读的范围：隐藏计数缓冲的偏移 0 起 4 字节，固定。 */
struct CounterRange {
   unsigned offset;
   unsigned size;
};

inline CounterRange
CounterSourceRange()
{
   CounterRange r = { 0u, (unsigned)COUNTER_BYTES };
   return r;
}

} /* namespace d3d10umd_uavcount */

#endif /* D3D10UMD_UAV_COUNTER_POLICY_H */
