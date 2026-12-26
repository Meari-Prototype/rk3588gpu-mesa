/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9SharedDesc.h --
 *    D3D9 用户态驱动打开 D3D12 用户态驱动建的共享资源时，资源级私有数据里
 *    D3D12 描述块一段中 D3D9 自己的几条判定（纯逻辑，PC 单测见
 *    D3D9SharedDesc_test.cpp；不依赖 windows.h、D3D DDI 头与 gallium）。
 *
 *    描述块逐字段的核对、"D3D11 能不能按描述块打开"与绑定换算都在
 *    SharedDesc.h（d3d10umd_shared_desc），这里只调用，不复制任何一条判定。
 *    本头加的是 D3D9 特有的四件事：
 *      1. 来源判定里的视频格式例外：描述块一路、头部魔数有效、描述块的格式是
 *         D3D9 的四种视频格式时退回头部（SourceOfOpen）。SharedDesc.h 只把两平面
 *         视频判给头部，YUY2 与 AYUV 是单平面，会被它判给描述块，而 D3D9 的视频
 *         表面只有头部一路的视频路线（D3D9VideoState.h 的 VfmtInfo 平面别名）
 *         建得出。
 *      2. 四条 D3D9 拒绝，次序固定，第一处不合格即返回（PlanOf）：层数不为 1
 *         （D3D9 没有纹理数组，运行时也只放过 +0x14 不大于 1）、视频格式、
 *         打开一侧的格式对照解不出、换出的 D3D9 格式是深度格式。
 *      3. 格式换算（FormatOf）：DXGI_FORMAT 到 D3DDDIFORMAT 走 D3D9Alloc.h 的
 *         dxgi_to_format（打开一侧的格式对照；建资源一侧写 RKG_SURF_PRIV.Format
 *         的是同一张表的 format_to_dxgi）。三个 `_SRGB` 值解回对应的 UNORM
 *         D3D9 格式（29 → A8B8G8R8、91 → A8R8G8B8、93 → X8R8G8B8）。导入时按
 *         这个 UNORM 的 pipe 格式重算布局：sRGB 只改解释、不改像素格式，AFBC
 *         按 pan_afbc.h 的 pan_afbc_format 归到同一个模式，线性与 16x16 交错
 *         只看每像素字节数，所以算出的布局与创建方按 sRGB 写的描述块相同。
 *      4. 各级子资源的自然几何（LevelOf）：宽高按级右移、最小 1，行距按 4 字节
 *         取整，片距为行距乘高，与打开后挂到子资源上的那一组值同一口径。
 *
 *    依赖：stdint.h、stddef.h、SharedDesc.h（它带进两个前端共用的描述块头
 *    pan_wddm_shared_desc.h）、D3D9Alloc.h，以及 rockchip/vcore/VideoFormat.h
 *    （四种视频格式的同一张表）。不包含 D3D9VideoState.h 的原因：它经
 *    D3D9VideoCaps.h、D3D9Caps.h 带进 util/format/u_formats.h（gallium）与一串
 *    视频状态头；视频格式的判定在那边是 FormatOfDxgi，与 VideoFormat.h 的
 *    vfmtGetInfo 同一张表（NV12、P010、YUY2、AYUV 四个值），本头取后者。
 *
 *    本头只做换算与判定，不查设备：描述块记的布局能不能按本进程的布局打开，由
 *    gallium 侧的 pan_resource.c 用三个打开方共用的纯函数
 *    pan_wddm_shared_layout_check 核（src/panfrost/lib/pan_wddm_shared_layout.h）。
 * 文档：D9-RES-SHR
 */

#ifndef D3D10UMD_D3D9_SHARED_DESC_H
#define D3D10UMD_D3D9_SHARED_DESC_H

#include <stddef.h>
#include <stdint.h>

/* 四种视频格式（NV12、P010、YUY2、AYUV）的元信息表，只引标准头。按相对路径
 * 包含：本头也被只把 d3d10umd 目录作包含目录的纯逻辑单测包含。 */
#include "../../../../rockchip/vcore/VideoFormat.h"

#include "D3D9Alloc.h"
#include "SharedDesc.h"

namespace d3d10umd_d9shared {

/* 一个打开的 D3D12 资源共享资源在 D3D9 一侧的模板：描述块换算出的模板
 * （d3d10umd_shared_desc::Plan）加 D3D9 的格式值。d3d9_format 是 D3DDDIFORMAT
 * 原值，打开方按它建 D3D9 纹理与管子资源。 */
struct Plan {
   uint32_t d3d9_format;
   d3d10umd_shared_desc::Plan desc;
};

/* D3D9 部分的格式判定。次序（第一处不合格即返回）：
 *   1. 四种视频格式（vfmtGetInfo 非空）：D3D9 的视频表面只有头部一路的视频路线
 *      建得出平面别名，描述块一路建不了；
 *   2. 打开一侧的格式对照解不出（D3D9Alloc.h 的 dxgi_to_format 返回 0）；
 *   3. 换出的 D3D9 格式是深度格式（D24S8、D16、D32F_LOCKABLE）：D3D9 建资源一侧
 *      对共享深度模板按 depth-stencil 拒绝，打开一侧对称。
 *
 * 拒绝时写字段（恒为描述块的 format）、DXGI 原值与英文原因，回假；合格时写出
 * D3DDDIFORMAT 值、清空 reject，回真。 */
inline bool
FormatOf(uint32_t dxgi, uint32_t *d3d9_format,
         d3d10umd_shared_desc::Reject *reject)
{
   uint32_t format;

   reject->field = NULL;
   reject->value = 0;
   reject->reason = NULL;

   if (vfmtGetInfo(dxgi) != NULL) {
      reject->field = "format";
      reject->value = dxgi;
      reject->reason = "is a D3D9 video format, which opens through the "
                       "RKG_SURF_PRIV head only";
      return false;
   }
   format = d3d10umd_d9alloc::dxgi_to_format(dxgi);
   if (format == 0) {
      reject->field = "format";
      reject->value = dxgi;
      reject->reason = "is not a format the D3D9 driver translates";
      return false;
   }
   if (format == d3d10umd_d9alloc::FMT_D24S8 ||
       format == d3d10umd_d9alloc::FMT_D16 ||
       format == d3d10umd_d9alloc::FMT_D32F_LOCKABLE) {
      reject->field = "format";
      reject->value = dxgi;
      reject->reason = "is a depth format, D3D9 does not share depth-stencil "
                       "surfaces";
      return false;
   }
   *d3d9_format = format;
   return true;
}

/* 打开入口用的来源判定：先按 d3d10umd_shared_desc::SourceOfOpen（描述块优先，
 * 呈现用途的表面与描述块不合格而头部有效的分配走头部），再补一条 D3D9 的例外
 * ——描述块一路、头部魔数有效、描述块的格式是 D3D9 视频格式时退回头部。
 *
 * fallback 是退回头部的原因：描述块按 SharedDesc.h 不合格时它写那一路的第一处
 * 不合格；视频格式例外时它写 format、DXGI 原值与原因；其余情形 field 为空。 */
inline d3d10umd_shared_desc::Source
SourceOfOpen(const void *priv, size_t priv_size, bool have_alloc_size,
             uint64_t alloc_size, d3d10umd_shared_desc::Reject *fallback)
{
   const struct pan_wddm_shared_head *head =
      (const struct pan_wddm_shared_head *)priv;
   const struct pan_wddm_shared_desc *desc;
   d3d10umd_shared_desc::Source source;

   source = d3d10umd_shared_desc::SourceOfOpen(priv, priv_size, have_alloc_size,
                                               alloc_size, fallback);
   if (source != d3d10umd_shared_desc::SOURCE_DESCRIPTION)
      return source;

   /* 走到这里 priv 非空且长度够"头部 + 描述块"（SourceOf 的前提），头部可读。 */
   desc = (const struct pan_wddm_shared_desc *)((const unsigned char *)priv +
                                                PAN_WDDM_SHARED_HEAD_BYTES);
   if (head->magic == PAN_WDDM_SHARED_HEAD_MAGIC &&
       vfmtGetInfo(desc->format) != NULL) {
      fallback->field = "format";
      fallback->value = desc->format;
      fallback->reason = "is a D3D9 video format, which opens through the "
                         "RKG_SURF_PRIV head only";
      return d3d10umd_shared_desc::SOURCE_HEAD;
   }
   return d3d10umd_shared_desc::SOURCE_DESCRIPTION;
}

/* 描述块到 D3D9 模板的换算与核对。alloc_size 是打开分配的分配级私有数据
 * （RKG_ALLOC_PRIV2）里记的 Size。判定次序（第一处不合格即返回）：
 *   1. d3d10umd_shared_desc::PlanOf（描述块自身的核对、"D3D11 能不能按描述块
 *      打开"、AFBC 带 UAV 的拒绝、绑定换算）；
 *   2. 层数为 1：D3D9 没有纹理数组；
 *   3～5. FormatOf（视频格式、打开一侧的格式对照解不出、深度格式）；
 *   6. 写 Plan。
 *
 * 成功返回 true 并写 plan；失败返回 false 并写 reject（字段、取值、英文原因）。 */
inline bool
PlanOf(const void *priv, size_t priv_size, uint64_t alloc_size, Plan *plan,
       d3d10umd_shared_desc::Reject *reject)
{
   d3d10umd_shared_desc::Plan desc;
   uint32_t d3d9_format = 0;

   if (!d3d10umd_shared_desc::PlanOf(priv, priv_size, alloc_size, &desc, reject))
      return false;

   /* D3D9 没有共享缓冲：描述块的缓冲一路只有 D3D11 的打开入口收。 */
   if (desc.buffer) {
      reject->field = "resource_type";
      reject->value = PAN_WDDM_SHARED_RT_BUFFER;
      reject->reason = "is not a 2D texture, D3D9 shares no buffers";
      return false;
   }

   if (desc.layers != 1) {
      reject->field = "depth_or_array_size";
      reject->value = desc.layers;
      reject->reason = "is not 1, D3D9 has no texture arrays";
      return false;
   }

   if (!FormatOf(desc.format, &d3d9_format, reject))
      return false;

   plan->d3d9_format = d3d9_format;
   plan->desc = desc;
   return true;
}

/* 第 level 级子资源的自然几何（打开后挂到 D3D9SubResource 上的那一组值）：宽高
 * 按级右移、最小 1；行距为"宽 × 每像素字节数"按 4 字节向上取整，与
 * D3D9Resource.cpp 的 D3D9AlignPitch(D3D9FormatRowPitch(…)) 同一口径（打开一侧的
 * 格式对照里没有块压缩格式，行字节数就是宽乘每像素字节数）；片距为行距乘高。每
 * 像素字节数由调用方按格式给（A16B16G16R16 是 8、A8 是 1，其余见 D3D9Alloc.h 的
 * 格式对照表）。 */
inline void
LevelOf(const Plan *plan, unsigned level, unsigned bytes_per_pixel,
        unsigned *width, unsigned *height, unsigned *pitch,
        unsigned *slice_pitch)
{
   unsigned w = plan->desc.width >> level;
   unsigned h = plan->desc.height >> level;
   unsigned row;

   if (w == 0)
      w = 1;
   if (h == 0)
      h = 1;
   row = (w * bytes_per_pixel + 3u) & ~3u;
   *width = w;
   *height = h;
   *pitch = row;
   *slice_pitch = row * h;
}

} /* namespace d3d10umd_d9shared */

#endif /* D3D10UMD_D3D9_SHARED_DESC_H */
