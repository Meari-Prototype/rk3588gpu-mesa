/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UavPolicy.h --
 *    rk3588gpu-win D11-UAV-BUF：结构化与原始缓冲的资源侧判定。
 *    纯逻辑：不依赖 WDK / D3D / gallium 头、不读全局状态。PC 单测直接
 *    #include（src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_uav_policy）。
 *
 *    三件事：
 *      1. 11.0 的 CreateResource 收哪些 MiscFlags 位。收下的集合 = 10.x 已转发
 *         的位 + SHARED_KEYEDMUTEX（折成 SHARED）+ D11-UAV-BUF 新增的
 *         DRAWINDIRECT_ARGS / BUFFER_ALLOW_RAW_VIEWS / BUFFER_STRUCTURED。
 *         其余位照旧拒绝（TILED / TILE_POOL 一类仍走旧的 E_OUTOFMEMORY 口径）。
 *      2. ByteStride（结构步长）：0 是普通缓冲；非 0 只对 buffer 维度成立，
 *         且必须是 4 的倍数（D3D11 的结构步长以 32 位字对齐）。
 *      3. SRV 的原始 / 结构化视图折算成 10.x BUFFER 视图的 32 位字下标：按
 *         rk3588gpu-win/docs/d3d11/sm5/uav-load/README.md 第 2 条，两者都建成 R32_UINT 的
 *         缓冲采样视图。原始视图的元素本来就是 32 位字；结构化视图按
 *         ByteStride 折算。
 *
 *    位值 [SDK: um/d3d10umddi.h 的 D3D10DDIRESOURCE_TYPE 与 D3D10_DDI_RESOURCE_MISC_FLAG]；Resource.cpp 用 static_assert 对齐
 *    WDK 头（单测不引 WDK）。
 * 文档：D11-UAV-BUF
 */

#ifndef D3D10UMD_UAV_POLICY_H
#define D3D10UMD_UAV_POLICY_H

#include <stdint.h>

namespace d3d10umd_uav {

/* D3D11DDIARG_CREATERESOURCE.MiscFlags 的位值（D3D10_DDI_RESOURCE_MISC_FLAG，
 * 11.x 头把 11.0 / WDDM 的位并进同一个枚举）[SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_MISC_FLAG]。 */
enum DdiMiscFlag {
   DDI_MISC_AUTO_GEN_MIP_MAP              = 0x00000001u,
   DDI_MISC_SHARED                        = 0x00000002u,
   DDI_MISC_TEXTURECUBE                   = 0x00000004u,  /* 枚举保留位 */
   DDI_MISC_DISCARD_ON_PRESENT            = 0x00000008u,
   DDI_MISC_DRAWINDIRECT_ARGS             = 0x00000010u,
   DDI_MISC_BUFFER_ALLOW_RAW_VIEWS        = 0x00000020u,
   DDI_MISC_BUFFER_STRUCTURED             = 0x00000040u,
   DDI_MISC_RESOURCE_CLAMP                = 0x00000080u,
   DDI_MISC_SHARED_KEYEDMUTEX             = 0x00000100u,  /* 枚举保留位 */
   DDI_MISC_GDI_COMPATIBLE                = 0x00000200u,  /* 枚举保留位 */
   DDI_MISC_REMOTE                        = 0x00000400u,
   DDI_MISC_RESTRICTED_CONTENT            = 0x00000800u,
   DDI_MISC_RESTRICT_SHARED_RESOURCE_DRIVER = 0x00001000u,
   DDI_MISC_CROSS_ADAPTER                 = 0x00002000u,
   DDI_MISC_TILED                         = 0x00004000u,
   DDI_MISC_TILE_POOL                     = 0x00008000u,
   DDI_MISC_HW_PROTECTED                  = 0x00010000u,
   DDI_MISC_DISPLAYABLE_SURFACE           = 0x00020000u,
   DDI_MISC_CONTAINS_HW_PROTECTED         = 0x00040000u,
   DDI_MISC_NO_SHADER_ACCESS              = 0x00080000u,  /* WDDM 3.2 */
   DDI_MISC_PHYSICALLY_CONTIGUOUS         = 0x01000000u,
};

/* D3D11_DDI_BIND_UNORDERED_ACCESS 与 D3D10DDIRESOURCE_BUFFER 的值。 */
enum DdiValue {
   DDI_BIND_UNORDERED_ACCESS = 0x00000100u,
   DDI_BUFFEREx_RAW          = 0x00000001u,
   DDI_DIMENSION_BUFFER      = 1u,
};

/* 收下的位。除基础位外还有 DRAWINDIRECT_ARGS / BUFFER_ALLOW_RAW_VIEWS /
 * BUFFER_STRUCTURED 三位；TEXTURECUBE / GDI_COMPATIBLE / 受保护内容 / TILED /
 * TILE_POOL / NO_SHADER_ACCESS / PHYSICALLY_CONTIGUOUS 仍拒绝。
 * SHARED_KEYEDMUTEX 收下后在转 10.x 结构时折成 SHARED（keyed mutex 的获取释放
 * 全在 DXGI 层）。RESOURCE_CLAMP 有意不在这张表里：11.x 入口查表之前先掩掉这一
 * 位，由 CreateResource11 自己收下（它不往 10.x 结构转，列进本表就会被
 * MiscFlagsForwarded 带过去）。 */
inline unsigned
MiscFlagsAccepted(void)
{
   return DDI_MISC_AUTO_GEN_MIP_MAP | DDI_MISC_SHARED |
          DDI_MISC_DISCARD_ON_PRESENT | DDI_MISC_DRAWINDIRECT_ARGS |
          DDI_MISC_BUFFER_ALLOW_RAW_VIEWS | DDI_MISC_BUFFER_STRUCTURED |
          DDI_MISC_SHARED_KEYEDMUTEX | DDI_MISC_REMOTE |
          DDI_MISC_DISPLAYABLE_SURFACE;
}

/* 原样转发给 10.x CreateResource 的位：收下的位里去掉 SHARED_KEYEDMUTEX
 *（它单独折成 SHARED）。 */
inline unsigned
MiscFlagsForwarded(void)
{
   return MiscFlagsAccepted() & ~(unsigned)DDI_MISC_SHARED_KEYEDMUTEX;
}

/* 收不下的位；0 表示可以继续建。CreateResource11 把它写进拒绝日志。 */
inline unsigned
UnsupportedMiscFlags(unsigned misc_flags)
{
   return misc_flags & ~MiscFlagsAccepted();
}

/* 受保护内容的四位（RESTRICTED_CONTENT、RESTRICT_SHARED_RESOURCE_DRIVER、
 * HW_PROTECTED、CONTAINS_HW_PROTECTED）。本驱动没有硬件内容保护，这四位一律
 * 拒绝；拒绝行按本函数与被拒的位有无交集写明原因。DDI 页写明 RESTRICTED_CONTENT
 * 只在驱动与硬件支持内容保护时使用 [参考: ext-src/windows-driver-docs-ddi/wdk-ddi-src/content/d3d10umddi/ne-d3d10umddi-d3d10_ddi_resource_misc_flag.md:95-97]。 */
inline unsigned
ProtectedContentMiscFlags(void)
{
   return DDI_MISC_RESTRICTED_CONTENT | DDI_MISC_RESTRICT_SHARED_RESOURCE_DRIVER |
          DDI_MISC_HW_PROTECTED | DDI_MISC_CONTAINS_HW_PROTECTED;
}

/* ByteStride 的判定 [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATERESOURCE 的 ByteStride]。
 *   0       普通缓冲，收下。
 *   非 0    只对 buffer 维度成立，且必须是 4 的倍数（32 位字对齐）。
 * 步长与 MISC_BUFFER_STRUCTURED 是否成对由运行时保证（D3D11 的调试层在 API
 * 层拦），驱动只看步长本身能不能落成 gallium 缓冲。 */
enum StrideVerdict {
   STRIDE_OK = 0,
   STRIDE_REJECT_NOT_BUFFER,
   STRIDE_REJECT_NOT_DWORD_ALIGNED,
};

inline StrideVerdict
StructuredStrideVerdict(unsigned dimension, unsigned byte_stride)
{
   if (byte_stride == 0)
      return STRIDE_OK;
   if (dimension != DDI_DIMENSION_BUFFER)
      return STRIDE_REJECT_NOT_BUFFER;
   if ((byte_stride & 3u) != 0)
      return STRIDE_REJECT_NOT_DWORD_ALIGNED;
   return STRIDE_OK;
}

inline const char *
StrideVerdictText(StrideVerdict v)
{
   switch (v) {
   case STRIDE_REJECT_NOT_BUFFER:
      return "ByteStride is only valid for buffer resources";
   case STRIDE_REJECT_NOT_DWORD_ALIGNED:
      return "ByteStride must be a multiple of 4";
   default:
      return "ok";
   }
}

/* ---- SRV 的原始 / 结构化视图 → R32_UINT 缓冲采样视图的字下标 -------------- */

struct SrvDwordRange {
   unsigned first;
   unsigned num;
};

enum SrvRangeVerdict {
   SRV_RANGE_OK = 0,
   SRV_RANGE_BAD_STRIDE,      /* 步长为 0 或不是 4 的倍数 */
   SRV_RANGE_OUT_OF_BUFFER,   /* 首元素越过缓冲末尾 */
   SRV_RANGE_TOO_LONG,        /* 元素数越过缓冲末尾 */
};

inline const char *
SrvRangeVerdictText(SrvRangeVerdict v)
{
   switch (v) {
   case SRV_RANGE_BAD_STRIDE:
      return "structured views need a buffer with a stride that is a multiple of 4";
   case SRV_RANGE_OUT_OF_BUFFER:
      return "FirstElement is beyond the buffer";
   case SRV_RANGE_TOO_LONG:
      return "the view extends beyond the buffer";
   default:
      return "ok";
   }
}

/* 原始视图：FirstElement / NumElements 是 32 位字。NumElements = ~0u 表示到
 * 缓冲末尾（D3D11 的约定，运行时也可能先折算；两种都按末尾处理）。 */
inline SrvRangeVerdict
RawSrvDwordRange(unsigned first, unsigned num, unsigned buffer_bytes,
                 SrvDwordRange *out)
{
   const uint64_t words = buffer_bytes / 4u;

   if (first > words)
      return SRV_RANGE_OUT_OF_BUFFER;
   const uint64_t avail = words - first;
   uint64_t n = num == 0xffffffffu ? avail : num;
   if (n > avail)
      return SRV_RANGE_TOO_LONG;

   out->first = first;
   out->num = (unsigned)n;
   return SRV_RANGE_OK;
}

/* 结构化视图：FirstElement / NumElements 是结构数，按 ByteStride 折算成 32 位
 * 字。首元素与结构数都按缓冲字节数核（结构可能只占缓冲的一部分）。 */
inline SrvRangeVerdict
StructuredSrvDwordRange(unsigned first, unsigned num, unsigned byte_stride,
                        unsigned buffer_bytes, SrvDwordRange *out)
{
   if (byte_stride == 0 || (byte_stride & 3u) != 0)
      return SRV_RANGE_BAD_STRIDE;

   const uint64_t first_bytes = (uint64_t)first * byte_stride;
   if (first_bytes > buffer_bytes)
      return SRV_RANGE_OUT_OF_BUFFER;

   const uint64_t avail_bytes = buffer_bytes - first_bytes;
   uint64_t bytes = num == 0xffffffffu ? avail_bytes
                                       : (uint64_t)num * byte_stride;
   if (bytes > avail_bytes)
      return SRV_RANGE_TOO_LONG;

   const uint64_t first_words = first_bytes / 4u;
   const uint64_t num_words = bytes / 4u;

   out->first = (unsigned)first_words;
   out->num = (unsigned)num_words;
   return SRV_RANGE_OK;
}

} /* namespace d3d10umd_uav */

#endif /* D3D10UMD_UAV_POLICY_H */
