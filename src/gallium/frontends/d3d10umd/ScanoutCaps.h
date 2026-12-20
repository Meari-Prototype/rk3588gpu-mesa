/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ScanoutCaps.h --
 *    pfnQueryScanoutCaps 与 pfnPrepareScanoutTransformation 的判定与原因串
 *    （纯逻辑，PC 单测见 ScanoutCaps_test.cpp；只依赖 AfbcPrimary.h 与标准头，
 *    不依赖 WDK、D3D DDI 与 gallium）。
 *
 *    本驱动建的可显示资源只有两种布局：线性与 16x16 SPARSE YTR 的 AFBC，两种都
 *    能直接扫描；建资源时已按内核报告的窗口类别选好布局，不存在"必须先变换才能
 *    扫描"的资源。因此查询从不置 TRANSFORMATION_REQUIRED 与 TRANSFORMATION_DESIRED，
 *    只按布局回答扫描时序是否可预测：AFBC 由解码器按 16 行一排的超级块先读头部、
 *    再读数据区，一行像素何时被读出不随扫描行线性推进，置 UNPREDICTABLE_TIMING；
 *    线性由 VOP2 逐行自上而下读，不置位。运行时不置位即认为时序可预测，
 *    用来安排前缓冲渲染的安全余量，所以两种布局必须区分。
 *
 *    不能扫描的组合（线性 10 位、AFBC 落到 Esmart 窗口）不在这里改判：翻页的
 *    询问与内核核对会拒绝，运行时退回合成。查询仍按标志 0 回答，原因写第 4 条。
 *
 *    判定次序固定，第一个命中的决定结果；VidPnSourceId 与 PlaneIdx 只写进日志，
 *    不参与判定（同一个资源在任何源与平面上布局相同）。
 * 文档：D3D-PRES-SCANX
 */
#ifndef D3D10UMD_SCANOUT_CAPS_H
#define D3D10UMD_SCANOUT_CAPS_H

#include <stdint.h>

#include "AfbcPrimary.h"

namespace d3d10umd_scanout_caps {

/* D3DWDDM2_6DDI_SCANOUT_FLAGS 的位 [SDK: um/d3d10umddi.h]。写死避免
 * 纯逻辑单测要 WDK 头；带系统头的编译单元按同名枚举填表，数值由调用方的
 * static_assert 与这里的断言对齐。 */
static const unsigned FLAG_NONE = 0u;
static const unsigned FLAG_TRANSFORMATION_REQUIRED = 1u;
static const unsigned FLAG_TRANSFORMATION_DESIRED = 2u;
static const unsigned FLAG_UNPREDICTABLE_TIMING = 4u;

/* 一份资源按扫描时序分成四类：不能扫描、可扫描且时序可预测、可扫描但时序不可
 * 预测，以及三个"问不到布局"的前置情形。枚举值即判定次序，值小的先命中。 */
enum Reason {
   /* pFlags 为空：入口没有落点，只写原因 */
   REASON_NO_FLAGS = 0,
   /* 资源句柄为空 */
   REASON_NO_RESOURCE,
   /* 子资源号越出 mip 数 × 层数 */
   REASON_SUBRESOURCE_OUT_OF_RANGE,
   /* 资源没有 KMT 分配，不会被翻页 */
   REASON_NO_ALLOCATION,
   /* 格式在这种布局下不能扫描 */
   REASON_NOT_SCANNABLE,
   /* AFBC：时序不可预测 */
   REASON_AFBC_UNPREDICTABLE,
   /* 线性：时序可预测 */
   REASON_LINEAR_PREDICTABLE,
   REASON_COUNT,
};

/* 判定用的输入，全部是资源上与 DDI 参数里的原值：句柄在不在、子资源号、资源的
 * mip 数与层数（pipe_resource 的 last_level + 1 与 array_size）、有没有 KMT 分配
 * （Resource 的 hAllocation）、DXGI 格式与 DRM 修饰符。后两项判可扫描的格式与
 * 是否 AFBC 族，规则与 UmdPolicy.h 的 FormatScanoutOkFor 同一份
 * （ScannableWithAfbcFormat）。 */
struct Input {
   bool resource_handle;
   unsigned subresource;
   unsigned mip_levels;
   unsigned array_size;
   bool has_allocation;
   unsigned format;      /* DXGI_FORMAT */
   uint64_t modifier;    /* DRM 格式修饰符 */
   /* 只写进日志 */
   unsigned vidpn_source;
   unsigned plane;
};

struct Answer {
   unsigned flags;
   Reason reason;
};

/* 日志与单测用的英文原因串。程序输出的字符串一律英文。 */
inline const char *
ReasonName(Reason r)
{
   switch (r) {
   case REASON_NO_FLAGS: return "pFlags is NULL";
   case REASON_NO_RESOURCE: return "no resource";
   case REASON_SUBRESOURCE_OUT_OF_RANGE: return "subresource out of range";
   case REASON_NO_ALLOCATION:
      return "not a scanout resource (no KMT allocation)";
   case REASON_NOT_SCANNABLE:
      return "not scannable in this layout; no scanout transformation (flip is "
             "rejected and composed)";
   case REASON_AFBC_UNPREDICTABLE:
      return "afbc: superblock rows are fetched ahead of the scan line";
   case REASON_LINEAR_PREDICTABLE:
      return "linear: predictable top-to-bottom scan";
   default: return "unknown scanout answer";
   }
}

/* 回答里有没有要求变换的位。DDI 规定两位不得同时置；本驱动一位都不置。 */
inline bool
FlagsRequestNoTransformation(unsigned flags)
{
   return (flags & (FLAG_TRANSFORMATION_REQUIRED |
                    FLAG_TRANSFORMATION_DESIRED)) == 0;
}

/* 子资源号的上界：mip 数 × 层数。层数为 0 按 1 算（DDI 的 ArraySize 未指定时
 * 是 0，建资源时按单层处理）。按 64 位算，mip 数与层数取自 8 位与 16 位字段，
 * 不会溢出。 */
inline uint64_t
SubresourceCount(const Input &in)
{
   return (uint64_t)in.mip_levels * (in.array_size ? in.array_size : 1u);
}

/* 判定入口。out 为 DDI 的 pFlags 落点：空时不写任何标志，只返回 REASON_NO_FLAGS；
 * 非空时写入标志并以同一份回答作为返回值，供日志用。 */
inline Answer
ScanoutCapsFor(const Input &in, Answer *out)
{
   Answer answer = {};

   if (!out) {
      answer.reason = REASON_NO_FLAGS;
      return answer;
   }

   if (!in.resource_handle) {
      answer.reason = REASON_NO_RESOURCE;
   } else if ((uint64_t)in.subresource >= SubresourceCount(in)) {
      answer.reason = REASON_SUBRESOURCE_OUT_OF_RANGE;
   } else if (!in.has_allocation) {
      answer.reason = REASON_NO_ALLOCATION;
   } else {
      const bool afbc = d3d10umd_afbc_primary::ModifierIsAfbcFamily(in.modifier);

      if (!d3d10umd_afbc_primary::ScannableWithAfbcFormat(in.format, afbc)) {
         answer.reason = REASON_NOT_SCANNABLE;
      } else if (afbc) {
         answer.flags = FLAG_UNPREDICTABLE_TIMING;
         answer.reason = REASON_AFBC_UNPREDICTABLE;
      } else {
         answer.reason = REASON_LINEAR_PREDICTABLE;
      }
   }

   *out = answer;
   return answer;
}

}  /* namespace d3d10umd_scanout_caps */

#endif /* D3D10UMD_SCANOUT_CAPS_H */
