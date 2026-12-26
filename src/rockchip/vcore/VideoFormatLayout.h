/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoFormatLayout.h --
 *    视频格式的布局公式：四个布局函数（vfmtFillLayout、vfmtComputeLayout、
 *    vfmtComputeD3d12Layout、vfmtLayoutWithPitch）。两平面与紧凑区的公式取主
 *    仓库 driver/rk_yuv420_layout.h（与内核 surfdesc.h 同一份），创建行距取契约头
 *    的 RKG_SURF_PITCH_ALIGN；只被调这四个函数的文件包含（它们都带主仓库 driver/
 *    的 -I），VideoFormat.h 本身不含 driver/ 的头。
 *
 *    依赖：VideoFormat.h（格式元信息、布局结果、取整与紧凑区判定）、主仓库
 *    driver/ 的契约头 rk3588gpu_wddm.h 与 rk_yuv420_layout.h（纯计算头）。
 *    单测：VideoFormat_test.cpp 用 driver/rk_yuv420_vectors.h 的共享向量表与内核
 *    的 test/core/test_mem.c 对同一张表。
 */
// 文档：VID-D11V-FMT
#pragma once

#include "VideoFormat.h"
#include "rk3588gpu_wddm.h"     /* RKG_SURF_PITCH_ALIGN：创建方的行距口径 */
#include "rk_yuv420_layout.h"   /* 两平面与紧凑区的公式，与内核 surfdesc.h 共用 */

/* 计算布局。
 * is_decoder: 按解码布局排时为 true（判定见 vfmtDecoderLayout），对齐高度取
 *             align(Height, 64)；
 *             否则对齐高度 = Height。64 行对齐是 VDPU381 的色度起点与 VP9
 *             输出表面的共同要求（H.264 同样适用，见
 *             rk3588gpu-win/docs/video/d3d11-video/formats/reference.md）。
 * 行距 = align(平面宽 × bpp, 256)（契约头的创建口径 RKG_SURF_PITCH_ALIGN）。
 * 层 = 亮度(行距×对齐高) + 色度(行距×对齐高/2)，向上取整 4096；
 *     打包格式只有亮度（层 = 行距×对齐高，取整 4096）。
 * 平面偏移：0 与 行距×对齐高。
 * 带 BIND_DECODER 的 P010 在两个平面之后另有紧凑区（vfmtHasCompact）：
 *     紧凑行距 = align(ceil(宽 × 10 / 8), 256)，紧凑亮度 = 紧凑行距 × 对齐高、
 *     紧凑色度 = 紧凑行距 × 对齐高 / 2，依次接在 P010 色度之后，再一起取整 4096。
 *     对齐高度与 P010 相同。紧凑区在同一份分配的每一层里，32 位映射、驻留与
 *     共享两侧的布局都随资源走，不另建分配。
 * 层距 = 层大小（单层时写 0）。
 * 总大小 = 层距 × ArraySize（单层 = 层大小）。
 *
 * 布局的公式只在 vfmtFillLayout 一处：自算行距（vfmtComputeLayout）与按创建方
 * 的行距重排（vfmtLayoutWithPitch）都调它，两者只在行距的来源上不同。
 * vfmtFillLayout 的平面偏移、紧凑区偏移与原长取主仓库 driver/rk_yuv420_layout.h
 * 的 RkgYuv420Planes，对齐高度与紧凑行距取同一头的 RkgYuv420AlignedHeight、
 * RkgYuv420CompactPitch：与内核 surfdesc.h 的 RkgSurfYuvLayout 是同一份公式；
 * 按 4 KiB 取整、层距与总大小是用户态独有的，留在这里。 */

/* 按给定的行距、对齐高度与紧凑行距填平面偏移、紧凑区偏移、层大小、层距与总
 * 大小。compact_pitch 为 0 表示没有紧凑区。 */
static inline void vfmtFillLayout(const struct VfmtInfo *info, uint64_t row_pitch,
                                  uint32_t aligned_height, uint64_t compact_pitch,
                                  uint32_t array_size, struct VfmtLayout *out)
{
   RKG_YUV420_PLANES p;

   out->row_pitch = row_pitch;
   out->aligned_height = aligned_height;

   /* 两平面格式的色度接在亮度之后，打包格式只有亮度；紧凑区接在 P010 色度
    * 之后，两个紧凑平面共用一个行距。公式在 rk_yuv420_layout.h。 */
   RkgYuv420Planes(row_pitch, aligned_height, info->num_planes, compact_pitch, &p);
   out->plane_offset[0] = 0;
   out->plane_offset[1] = p.ChromaOffset;

   out->compact_pitch = compact_pitch;
   out->compact_offset[0] = p.CompactOffset0;
   out->compact_offset[1] = p.CompactOffset1;
   out->slice_size = vfmtAlignUp(p.RawTotal, 4096);

   if (array_size > 1) {
      out->array_stride = out->slice_size;
      out->total_size = out->array_stride * array_size;
   } else {
      out->array_stride = 0;
      out->total_size = out->slice_size;
   }
}

static inline void vfmtComputeLayout(const struct VfmtInfo *info,
                                     uint32_t width, uint32_t height,
                                     uint32_t array_size, int is_decoder,
                                     struct VfmtLayout *out)
{
   const uint64_t row_pitch = vfmtAlignUp(
      (uint64_t)(width / info->planes[0].width_div) *
         info->planes[0].bytes_per_pixel, RKG_SURF_PITCH_ALIGN);
   const uint32_t aligned_height =
      (uint32_t)RkgYuv420AlignedHeight(height, is_decoder);
   const uint64_t compact_pitch =
      vfmtHasCompact(info->dxgi_format, is_decoder)
         ? RkgYuv420CompactPitch(width) : 0;
   vfmtFillLayout(info, row_pitch, aligned_height, compact_pitch, array_size, out);
}

/* D3D12 视频纹理的布局。
 *
 * 状态：D3D12 一侧的 NV12 与 P010 一律按解码布局排——对齐高度取
 * align(Height, 64)，不带紧凑区。原因：D3D12 建资源时没有解码输出的绑定标志，
 * 看不出同一张纹理以后会不会作解码输出或参考帧，而视频单元要求色度起点按 64 行
 * 对齐；D3D11 为 Map 只交行距做的"按 Height 排"的例外在 D3D12 不出现，CPU 读写
 * 走驱动交出的子资源偏移，拷贝按平面进行。
 * 结果：行距 = align(平面宽 × bpp, 256)（与 vfmtComputeLayout 相同），对齐高度 =
 * align(Height, 64)，层 = 亮度 + 色度，向上取整 4096，层距 = 层大小（单层写 0），
 * 总大小 = 层距 × 层数。
 * 做法：紧凑行距传 0，经 vfmtFillLayout 一处公式算；本函数不另写行距、平面偏移
 * 与对齐。紧凑参考面由解码包另按 vfmtCompactRowBytes 排，不进这份布局。 */
static inline void vfmtComputeD3d12Layout(const struct VfmtInfo *info,
                                          uint32_t width, uint32_t height,
                                          uint32_t array_size,
                                          struct VfmtLayout *out)
{
   const uint64_t row_pitch = vfmtAlignUp(
      (uint64_t)(width / info->planes[0].width_div) *
         info->planes[0].bytes_per_pixel, RKG_SURF_PITCH_ALIGN);
   const uint32_t aligned_height = (uint32_t)RkgYuv420AlignedHeight(height, 1);

   vfmtFillLayout(info, row_pitch, aligned_height, 0, array_size, out);
}

/* 共享打开时按创建方写进 RKG_SURF_PRIV.Pitch 的行距重排布局。
 * 两平面格式的色度起点 = 行距 × 对齐高度，打开方必须用创建方的行距，否则色度
 * 平面落在别处（颜色错乱、亮度正常）。本驱动建的视频格式资源写的行距就是
 * vfmtComputeLayout 的 row_pitch，此时布局不变；创建方的行距不同（别的组件按
 * 自己的规则建的共享表面）时按它重算平面偏移、层大小、层距与总大小，对齐高度
 * 不变。带 BIND_DECODER 的 P010 的紧凑区只由本驱动读写，紧凑行距不变，两个
 * 紧凑平面接在按新行距排好的色度平面之后。内核描述共享 NV12 与 P010 表面用同一
 * 条公式（driver/surfdesc.h 的 RkgSurfYuvLayout，与本头同调
 * driver/rk_yuv420_layout.h），两端的单测共用 driver/rk_yuv420_vectors.h 的向量表。
 * 行距须是 16 的倍数且不小于平面 0 一行的字节数，否则回 0（调用方拒绝打开并写
 * 原因）；通过回 1。 */
static inline int vfmtLayoutWithPitch(const struct VfmtInfo *info,
                                      uint32_t width, uint32_t array_size,
                                      uint64_t pitch, struct VfmtLayout *io)
{
   const uint64_t min_pitch =
      (uint64_t)(width / info->planes[0].width_div) * info->planes[0].bytes_per_pixel;
   if (pitch < min_pitch || (pitch % 16u) != 0u)
      return 0;
   if (pitch == io->row_pitch)
      return 1;
   vfmtFillLayout(info, pitch, io->aligned_height, io->compact_pitch, array_size,
                  io);
   return 1;
}
